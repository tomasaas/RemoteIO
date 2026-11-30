#include "ota_info.h"

#include <stdlib.h>
#include <string.h>

#include "esp_log.h"
#include "esp_netif.h"
#include "esp_ota_ops.h"
#include "nvs.h"

#include "crash_rules.h"
#include "interlocks.h"

#define NVS_NAMESPACE        "ota_info"
#define KEY_BEFORE_OTA       "before_ota"
#define KEY_ROLLBACK_REASON  "rollback_reason"  // 15 tegn, som er det meste NVS tillater

static const char *TAG = "ota_info";

// Webserveren skriver, og hovedløkken leser. En bool kan ikke bli halvskrevet.
static volatile bool s_rollback_possible;

// =============================================================================
// JSON i NVS
// =============================================================================

static esp_err_t read_text(const char *key, char **text)
{
    *text = NULL;
    nvs_handle_t nvs;
    esp_err_t error = nvs_open(NVS_NAMESPACE, NVS_READONLY, &nvs);
    if (error != ESP_OK) {
        return error;
    }
    size_t size = 0;
    error = nvs_get_str(nvs, key, NULL, &size);
    if (error == ESP_OK) {
        *text = malloc(size);
        error = *text != NULL ? nvs_get_str(nvs, key, *text, &size) : ESP_ERR_NO_MEM;
    }
    nvs_close(nvs);
    return error;
}

// Returnerer NULL når nøkkelen mangler eller ikke kan leses.
static cJSON *read_json(const char *key)
{
    char *text = NULL;
    esp_err_t error = read_text(key, &text);
    cJSON *json = error == ESP_OK ? cJSON_Parse(text) : NULL;
    free(text);

    // BESKYTTER MOT: Lagret JSON er ødelagt, eller minnet er fullt.
    // UTEN DETTE:    Det ser ut som om opplysningene aldri ble lagret.
    if (json == NULL && error != ESP_ERR_NVS_NOT_FOUND) {
        ESP_LOGE(TAG, "%s kunne ikke leses (%s)", key, esp_err_to_name(error));
    }
    return json;
}

static esp_err_t write_json(nvs_handle_t nvs, const char *key, const cJSON *json)
{
    char *text = cJSON_PrintUnformatted(json);
    if (text == NULL) {
        return ESP_ERR_NO_MEM;
    }
    esp_err_t error = nvs_set_str(nvs, key, text);
    cJSON_free(text);
    return error;
}

// En nøkkel som allerede mangler, er det samme som at den er slettet.
static esp_err_t erase_key(nvs_handle_t nvs, const char *key)
{
    esp_err_t error = nvs_erase_key(nvs, key);
    return error == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : error;
}

// =============================================================================
// before_ota
// =============================================================================

static uint32_t read_address(const cJSON *json, const char *name)
{
    const char *text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, name));
    return text != NULL ? esp_netif_htonl(esp_ip4addr_aton(text)) : 0;
}

// Mangler verdien, er den ukjent. Det gir den strengeste regelen.
static before_ota_t read_status(const cJSON *json, const char *name)
{
    const cJSON *value = cJSON_GetObjectItemCaseSensitive(json, name);
    if (!cJSON_IsBool(value)) {
        return BEFORE_OTA_UNKNOWN;
    }
    return cJSON_IsTrue(value) ? BEFORE_OTA_WORKED : BEFORE_OTA_FAILED;
}

static ota_addresses_t load_before_ota(system_facts_t *facts)
{
    cJSON *json = read_json(KEY_BEFORE_OTA);
    const cJSON *sensors = cJSON_GetObjectItemCaseSensitive(json, "sensors");
    facts->gateway.before_ota = read_status(json, "gateway_acked");
    for (int sensor = 0; sensor < SENSOR_COUNT; sensor++) {
        facts->sensors[sensor].before_ota = read_status(sensors, sensor_name(sensor));
    }
    ota_addresses_t addresses = {
        .gateway_pc = read_address(json, "gateway_pc"),
        .uploader = read_address(json, "uploader"),
    };
    cJSON_Delete(json);
    return addresses;
}

// Gatewayen bruker samme grense som for å starte OTA. Startes OTA med force=1, lagres det
// derfor at gatewayen ikke virket. En sensor som er nede, stopper ikke OTA. Det lagres bare
// at den ikke virket, så den nye firmwaren ikke krever den. Sensorer som ikke er i bruk, utelates.
static cJSON *create_before_ota(const system_facts_t *facts, const ota_addresses_t *addresses)
{
    char gateway_pc[16];
    char uploader[16];
    address_as_text(gateway_pc, addresses->gateway_pc);
    address_as_text(uploader, addresses->uploader);

    bool gateway_acked = !interlock_is_blocking(OTA_REFUSED_GATEWAY_ACK_OLD, facts);
    cJSON *json = cJSON_CreateObject();
    cJSON *sensors = cJSON_AddObjectToObject(json, "sensors");
    bool is_complete = sensors != NULL &&
                       cJSON_AddBoolToObject(json, "gateway_acked", gateway_acked) != NULL &&
                       cJSON_AddStringToObject(json, "gateway_pc", gateway_pc) != NULL &&
                       cJSON_AddStringToObject(json, "uploader", uploader) != NULL;

    for (int sensor = 0; sensor < SENSOR_COUNT && is_complete; sensor++) {
        if (!facts->sensors[sensor].in_use) {
            continue;
        }
        bool sensor_worked = sensor_worked_recently(facts, sensor);
        is_complete = cJSON_AddBoolToObject(sensors, sensor_name(sensor), sensor_worked) != NULL;
    }
    if (!is_complete) {
        cJSON_Delete(json);
        return NULL;
    }
    return json;
}

esp_err_t ota_info_save_before_ota(const system_facts_t *facts, const ota_addresses_t *addresses)
{
    cJSON *json = create_before_ota(facts, addresses);
    if (json == NULL) {
        return ESP_ERR_NO_MEM;
    }
    nvs_handle_t nvs;
    esp_err_t error = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
    if (error == ESP_OK) {
        error = write_json(nvs, KEY_BEFORE_OTA, json);
        if (error == ESP_OK) {
            error = erase_key(nvs, KEY_ROLLBACK_REASON);
        }
        if (error == ESP_OK) {
            error = nvs_commit(nvs);
        }
        nvs_close(nvs);
    }
    cJSON_Delete(json);
    return error;
}

// =============================================================================
// rollback_reason
// =============================================================================

static esp_err_t write_rollback_reason(const cJSON *json)
{
    nvs_handle_t nvs;
    esp_err_t error = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
    if (error != ESP_OK) {
        return error;
    }
    error = write_json(nvs, KEY_ROLLBACK_REASON, json);
    if (error == ESP_OK) {
        error = nvs_commit(nvs);
    }
    nvs_close(nvs);
    return error;
}

esp_err_t ota_info_save_rollback_reason(const char *trigger, const cJSON *reasons)
{
    cJSON *json = cJSON_CreateObject();
    cJSON *reasons_copy = reasons != NULL ? cJSON_Duplicate(reasons, true) : cJSON_CreateArray();
    bool has_trigger = cJSON_AddStringToObject(json, "trigger", trigger) != NULL;
    if (!has_trigger || !cJSON_AddItemToObject(json, "reasons", reasons_copy)) {
        cJSON_Delete(reasons_copy);
        cJSON_Delete(json);
        return ESP_ERR_NO_MEM;
    }
    esp_err_t error = write_rollback_reason(json);
    cJSON_Delete(json);
    return error;
}

esp_err_t ota_info_clear_rollback_reason(void)
{
    nvs_handle_t nvs;
    esp_err_t error = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
    if (error != ESP_OK) {
        return error;
    }
    error = erase_key(nvs, KEY_ROLLBACK_REASON);
    if (error == ESP_OK) {
        error = nvs_commit(nvs);
    }
    nvs_close(nvs);
    return error;
}

cJSON *ota_info_read_rollback_reason(void)
{
    return read_json(KEY_ROLLBACK_REASON);
}

// Den gamle firmwaren lagrer én gang hvorfor kortet startet på nytt ved rollback.
// Feltet "reset" viser at det er gjort, så senere omstarter ikke endrer årsaken.
static esp_err_t add_reset_reason(void)
{
    cJSON *json = read_json(KEY_ROLLBACK_REASON);
    if (json == NULL) {
        json = cJSON_CreateObject();
    }
    if (cJSON_HasObjectItem(json, "reset")) {
        cJSON_Delete(json);
        return ESP_OK;
    }

    // Årsaken lagres ett minutt før fristen. Kommer for eksempel et strømbrudd i mellomtiden,
    // var det strømbruddet og ikke fristen som utløste rollbacken.
    const char *reset_code = rollback_reset_code(esp_reset_reason());
    const char *trigger = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, "trigger"));
    bool was_deadline = trigger != NULL && strcmp(trigger, "ROLLBACK_DEADLINE_EXPIRED") == 0;
    bool use_reset_as_trigger = trigger == NULL || (was_deadline && esp_reset_reason() != ESP_RST_SW);

    bool is_complete = cJSON_AddStringToObject(json, "reset", reset_code) != NULL;
    if (is_complete && use_reset_as_trigger) {
        cJSON_DeleteItemFromObjectCaseSensitive(json, "trigger");
        is_complete = cJSON_AddStringToObject(json, "trigger", reset_code) != NULL;
    }
    esp_err_t error = is_complete ? write_rollback_reason(json) : ESP_ERR_NO_MEM;
    cJSON_Delete(json);
    return error;
}

// =============================================================================
// otadata
// =============================================================================

static void load_rejected_firmware(firmware_facts_t *firmware)
{
    const esp_partition_t *rejected = esp_ota_get_last_invalid_partition();
    esp_app_desc_t description;
    if (rejected == NULL || esp_ota_get_partition_description(rejected, &description) != ESP_OK) {
        return;
    }
    firmware->has_rejected_firmware = true;
    memcpy(firmware->rejected_elf_sha256, description.app_elf_sha256, sizeof(firmware->rejected_elf_sha256));
}

ota_addresses_t ota_info_start(system_facts_t *facts)
{
    s_rollback_possible = esp_ota_check_rollback_is_possible();
    facts->firmware.rollback_possible = s_rollback_possible;
    load_rejected_firmware(&facts->firmware);

    if (facts->firmware.state == FIRMWARE_ON_TRIAL) {
        return load_before_ota(facts);
    }
    if (facts->firmware.has_rejected_firmware) {
        // BESKYTTER MOT: Årsaken til omstarten kan ikke lagres.
        // UTEN DETTE:    Den mangler uten at noen ser hvorfor.
        esp_err_t error = add_reset_reason();
        facts->firmware.rollback_reason_save = (call_result_t){.attempted = true, .error = error};
        interlock_report(ROLLBACK_REASON_SAVE_FAILED, SENSOR_NONE, facts, NULL);
    }
    return (ota_addresses_t){0};
}

void ota_info_note_previous_overwritten(void)
{
    s_rollback_possible = false;
}

bool ota_info_rollback_possible(void)
{
    return s_rollback_possible;
}
