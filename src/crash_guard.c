#include "crash_guard.h"

#include <string.h>

#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "nvs_flash.h"

#include "crash_rules.h"
#include "interlocks.h"
#include "ota_info.h"
#include "remote_io_limits.h"

// Viser at minnet inneholder en teller, og ikke tilfeldige data etter strømbrudd.
#define CRASH_RECORD_MAGIC 0x43524153  // "CRAS"

typedef struct {
    uint32_t magic;
    uint8_t elf_sha256[32];  // Telleren gjelder bare denne firmwaren
    uint32_t crash_count;
} crash_record_t;

static const char *TAG = "crash_guard";

// RTC-minnet beholdes ved krasj og omstart, men ikke ved strømbrudd.
static RTC_NOINIT_ATTR crash_record_t s_record;

// BESKYTTER MOT: Tilfeldige data etter strømbrudd, eller en teller fra en annen firmware.
// UTEN DETTE:    Kortet kan gå tilbake uten at denne firmwaren har krasjet.
static uint32_t read_previous_count(const uint8_t *elf_sha256)
{
    bool is_valid = s_record.magic == CRASH_RECORD_MAGIC &&
                    memcmp(s_record.elf_sha256, elf_sha256, sizeof(s_record.elf_sha256)) == 0;
    return is_valid ? s_record.crash_count : 0;
}

// BESKYTTER MOT: NVS kan være årsaken til krasjene, så det kan krasje igjen mens årsaken lagres.
// UTEN DETTE:    Kortet kan krasje her hver gang og aldri gå tilbake.
// Derfor prøves lagringen bare første gang grensen er nådd.
static void save_rollback_reason(system_facts_t *facts)
{
    if (facts->firmware.crash_count != CRASH_LIMIT) {
        ESP_LOGW(TAG, "Årsaken lagres ikke, siden et tidligere forsøk kan ha krasjet");
        return;
    }
    esp_err_t error = nvs_flash_init();  // Innstillingene starter NVS senere, og det er trygt å gjøre to ganger
    if (error == ESP_OK) {
        interlock_result_t result = interlocks_evaluate(ROLLBACK_CRASH_LOOP, SENSOR_NONE, facts);
        cJSON *reasons = cJSON_CreateArray();
        cJSON *reason = interlock_result_to_json(&result);
        if (!cJSON_AddItemToArray(reasons, reason)) {
            cJSON_Delete(reason);
        }
        error = ota_info_save_rollback_reason("ROLLBACK_CRASH_LOOP", reasons);
        cJSON_Delete(reasons);
    }
    facts->firmware.rollback_reason_save = (call_result_t){.attempted = true, .error = error};
    interlock_report(ROLLBACK_REASON_SAVE_FAILED, SENSOR_NONE, facts, NULL);
}

static void roll_back(system_facts_t *facts)
{
    // BESKYTTER MOT: Forrige firmware mangler eller er ødelagt.
    // UTEN DETTE:    Kortet kan stå uten noen firmware som starter. Derfor fortsetter det her.
    facts->firmware.rollback_requested = true;
    facts->firmware.rollback_possible = esp_ota_check_rollback_is_possible();
    if (interlock_report(ROLLBACK_UNAVAILABLE, SENSOR_NONE, facts, NULL)) {
        return;
    }

    save_rollback_reason(facts);

    // Starter kortet på nytt hvis det lykkes, og returnerer bare ved feil.
    esp_err_t error = esp_ota_mark_app_invalid_rollback_and_reboot();

    // BESKYTTER MOT: Valget av forrige firmware ble ikke lagret.
    // UTEN DETTE:    Kortet fortsetter å krasje uten at noen ser at rollback feilet.
    facts->firmware.rollback_save = (call_result_t){.attempted = true, .error = error};
    interlock_report(ROLLBACK_SAVE_FAILED, SENSOR_NONE, facts, NULL);
}

void crash_guard_start(system_facts_t *facts)
{
    const uint8_t *elf_sha256 = esp_app_get_description()->app_elf_sha256;
    esp_reset_reason_t reason = esp_reset_reason();

    uint32_t crash_count = crash_count_after_boot(read_previous_count(elf_sha256), reason);
    s_record.magic = CRASH_RECORD_MAGIC;
    memcpy(s_record.elf_sha256, elf_sha256, sizeof(s_record.elf_sha256));
    s_record.crash_count = crash_count;
    facts->firmware.crash_count = crash_count;
    ESP_LOGI(TAG, "Omstartsårsak: %s. Krasj på rad: %lu", reset_reason_name(reason), (unsigned long)crash_count);

    if (interlock_report(ROLLBACK_CRASH_LOOP, SENSOR_NONE, facts, NULL)) {
        roll_back(facts);
        // Kommer koden hit, skjedde ikke rollback. Forsøket er ferdig, så blokkeringen
        // skal ikke bli stående. Siste avvisning huskes fortsatt.
        facts->firmware.rollback_requested = false;
    }
}

void crash_guard_update(system_facts_t *facts)
{
    if (facts->firmware.crash_count == 0 || facts->uptime_s < CRASH_STABLE_S) {
        return;
    }
    s_record.crash_count = 0;
    facts->firmware.crash_count = 0;
    ESP_LOGI(TAG, "%d s uten krasj. Krasjtelleren er nullstilt.", CRASH_STABLE_S);
}
