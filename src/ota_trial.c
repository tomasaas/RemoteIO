#include "ota_trial.h"

#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "sdkconfig.h"

#include "interlocks.h"
#include "ota_decide.h"
#include "ota_info.h"
#include "remote_io_limits.h"

// BESKYTTER MOT: Firmwaren bygges uten rollback eller uten omstart når en task henger.
// UTEN DETTE:    Prøvetiden ser ut til å virke, men kortet går aldri tilbake.
#if !CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE
#error "Rollback er av (CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE). Sjekk sdkconfig.defaults, slett sdkconfig.waveshare_esp32_s3_eth og bygg pa nytt."
#endif
#if !CONFIG_ESP_TASK_WDT_PANIC
#error "Watchdogen starter ikke kortet pa nytt (CONFIG_ESP_TASK_WDT_PANIC). Sjekk sdkconfig.defaults, slett sdkconfig.waveshare_esp32_s3_eth og bygg pa nytt."
#endif

#define US_PER_S 1000000LL
#define US_PER_MS 1000LL

static const char *TAG = "ota_trial";

static esp_timer_handle_t s_deadline_timer;
static int64_t s_deadline_renewed_us;

static bool s_own_side_is_ok;
static int64_t s_own_side_ok_since_us;

static bool s_approval_tried;
static int64_t s_approval_tried_us;

static bool s_reason_save_tried;  // Siden fristen startet eller sist ble fornyet

// BESKYTTER MOT: En task som henger, holder en lås som vanlig logging også trenger.
// UTEN DETTE:    Fristen kan selv bli hengende, og kortet går aldri tilbake.
// Bruk derfor bare ESP_EARLY_LOG, som ikke bruker låser. Ikke NVS, nettverk eller mutex.
static void on_deadline_expired(void *arg)
{
    ESP_EARLY_LOGE(TAG, "ROLLBACK_DEADLINE_EXPIRED");
    esp_restart();
}

static esp_err_t start_deadline(void)
{
    const esp_timer_create_args_t timer_args = {
        .callback = on_deadline_expired,
        .name = "ota_deadline",
    };
    esp_err_t error = esp_timer_create(&timer_args, &s_deadline_timer);
    if (error != ESP_OK) {
        return error;
    }
    s_deadline_renewed_us = esp_timer_get_time();
    return esp_timer_start_once(s_deadline_timer, TRIAL_DEADLINE_S * US_PER_S);
}

static firmware_state_t read_firmware_state(system_facts_t *facts)
{
    esp_ota_img_states_t ota_state;
    esp_err_t error = esp_ota_get_state_partition(esp_ota_get_running_partition(), &ota_state);

    // Etter USB-flashing er otadata tom. Da har ikke firmwaren prøvetid.
    if (error == ESP_ERR_NOT_FOUND) {
        return FIRMWARE_APPROVED;
    }
    // BESKYTTER MOT: Kortet vet ikke om firmwaren er på prøve.
    // UTEN DETTE:    OTA og innstillinger kan tillates i prøvetiden. Ukjent tilstand sperrer begge.
    // Kortet starter ikke på nytt, siden det kunne gitt en løkke i en godkjent firmware.
    if (error != ESP_OK) {
        interlock_report_start_failure(facts, "OTA-tilstand", error);
        return FIRMWARE_STATE_UNKNOWN;
    }
    return ota_state == ESP_OTA_IMG_PENDING_VERIFY ? FIRMWARE_ON_TRIAL : FIRMWARE_APPROVED;
}

void ota_trial_start(system_facts_t *facts)
{
    esp_err_t deadline_error = start_deadline();
    facts->firmware.state = read_firmware_state(facts);

    // BESKYTTER MOT: Tidtakeren for fristen kunne ikke startes.
    // UTEN DETTE:    En firmware på prøve kan bli kjørende uten noen frist.
    if (deadline_error != ESP_OK) {
        interlock_report_start_failure(facts, "OTA-frist", deadline_error);
        if (facts->firmware.state == FIRMWARE_ON_TRIAL) {
            esp_restart();  // Bootloaderen går tilbake til forrige firmware.
        }
        return;
    }

    if (facts->firmware.state == FIRMWARE_ON_TRIAL) {
        ESP_LOGW(TAG, "Firmwaren er på prøve. Frist: %d s", TRIAL_DEADLINE_S);
        return;
    }

    // BESKYTTER MOT: Fristen fortsetter selv om firmwaren ikke er på prøve.
    // UTEN DETTE:    Kortet starter på nytt hvert 10. minutt uten at noen ser hvorfor.
    esp_err_t stop_error = esp_timer_stop(s_deadline_timer);
    if (stop_error != ESP_OK) {
        interlock_report_start_failure(facts, "stopp av OTA-frist", stop_error);
    }
}

// Egen side er i orden når kortet og selvtesten er i orden. En frakoblet gateway
// eller sensor nullstiller ikke tiden.
static void update_own_side_stability(system_facts_t *facts, int64_t now_us)
{
    bool is_ok = !interlock_is_blocking(APPROVAL_WAIT_DEVICE, facts) &&
                 !interlock_is_blocking(APPROVAL_WAIT_SELF_TEST, facts);
    if (is_ok && !s_own_side_is_ok) {
        s_own_side_ok_since_us = now_us;
    }
    s_own_side_is_ok = is_ok;
    facts->firmware.own_side_stable_s = is_ok ? (now_us - s_own_side_ok_since_us) / US_PER_S : 0;
}

// BESKYTTER MOT: Feil ved lagring eller sletting av rollback-årsaken.
// UTEN DETTE:    Årsaken kan mangle eller være gammel, uten at noen ser hvorfor.
// Feilen påvirker verken godkjenningen eller fristen.
static void report_reason_result(system_facts_t *facts, esp_err_t error)
{
    facts->firmware.rollback_reason_save = (call_result_t){.attempted = true, .error = error};
    interlock_report(ROLLBACK_REASON_SAVE_FAILED, SENSOR_NONE, facts, NULL);
}

// Lagrer hvorfor fristen ikke fornyes, før den utløper. Da kan den gamle firmwaren vise årsaken.
static void save_reason_before_deadline(system_facts_t *facts)
{
    if (s_reason_save_tried || facts->firmware.since_deadline_renewed_s < TRIAL_REASON_SAVE_S) {
        return;
    }
    s_reason_save_tried = true;

    cJSON *reasons = cJSON_CreateArray();
    interlock_report_group(GROUP_DEADLINE, facts, reasons);
    interlock_report_group(GROUP_TRIAL_ACTION, facts, reasons);
    report_reason_result(facts, ota_info_save_rollback_reason("ROLLBACK_DEADLINE_EXPIRED", reasons));
    cJSON_Delete(reasons);
}

// Fristen er fornyet, eller firmwaren er godkjent. Da gjelder ikke den lagrede årsaken lenger.
static void clear_saved_reason(system_facts_t *facts)
{
    if (!s_reason_save_tried) {
        return;
    }
    s_reason_save_tried = false;
    report_reason_result(facts, ota_info_clear_rollback_reason());
}

static void renew_deadline(system_facts_t *facts, int64_t now_us)
{
    esp_err_t error = esp_timer_restart(s_deadline_timer, TRIAL_DEADLINE_S * US_PER_S);
    facts->firmware.deadline_renewal = (call_result_t){.attempted = true, .error = error};

    // BESKYTTER MOT: Fristen ble ikke fornyet, for eksempel fordi den nettopp utløp.
    // UTEN DETTE:    Statussiden viser mer tid enn kortet faktisk har.
    if (interlock_report(DEADLINE_RENEW_FAILED, SENSOR_NONE, facts, NULL)) {
        return;
    }
    s_deadline_renewed_us = now_us;
    facts->firmware.since_deadline_renewed_s = 0;
    clear_saved_reason(facts);
}

static void try_to_approve(system_facts_t *facts, int64_t now_us)
{
    if (s_approval_tried && now_us - s_approval_tried_us < APPROVAL_RETRY_S * US_PER_S) {
        return;
    }
    s_approval_tried = true;
    s_approval_tried_us = now_us;

    esp_err_t error = esp_ota_mark_app_valid_cancel_rollback();
    facts->firmware.approval_save = (call_result_t){.attempted = true, .error = error};

    // BESKYTTER MOT: Godkjenningen ble ikke lagret.
    // UTEN DETTE:    Fristen stoppes, men neste omstart gir likevel rollback.
    if (interlock_report(APPROVAL_SAVE_FAILED, SENSOR_NONE, facts, NULL)) {
        return;
    }

    facts->firmware.state = FIRMWARE_APPROVED;
    ESP_LOGI(TAG, "Firmwaren er godkjent");

    // BESKYTTER MOT: Fristen kan ikke stoppes, for eksempel fordi den nettopp utløp.
    // UTEN DETTE:    Ingen ser hvorfor kortet starter på nytt rett etter godkjenningen.
    esp_err_t stop_error = esp_timer_stop(s_deadline_timer);
    if (stop_error != ESP_OK) {
        interlock_report_start_failure(facts, "stopp av OTA-frist", stop_error);
    }
    clear_saved_reason(facts);  // Etter at fristen er stoppet, siden lagring kan ta tid
}

void ota_trial_update(system_facts_t *facts)
{
    if (facts->firmware.state != FIRMWARE_ON_TRIAL) {
        return;
    }

    int64_t now_us = esp_timer_get_time();
    facts->firmware.since_deadline_renewed_s = (now_us - s_deadline_renewed_us) / US_PER_S;
    facts->firmware.deadline_at_ms = (s_deadline_renewed_us + TRIAL_DEADLINE_S * US_PER_S) / US_PER_MS;
    update_own_side_stability(facts, now_us);

    interlock_log_changes(GROUP_APPROVAL, facts);
    interlock_log_changes(GROUP_DEADLINE, facts);

    ota_evidence_t evidence = ota_collect_evidence(facts);
    switch (ota_decide(&evidence)) {
    case APPROVE:
        try_to_approve(facts, now_us);
        break;
    case KEEP_WAITING:
        renew_deadline(facts, now_us);
        break;
    case SUSPECT_FIRMWARE:
        break;  // Fristen fortsetter. Utløper den, går kortet tilbake.
    }

    if (facts->firmware.state == FIRMWARE_ON_TRIAL) {
        save_reason_before_deadline(facts);
    }
}
