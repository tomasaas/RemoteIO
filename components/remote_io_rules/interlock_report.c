// =============================================================================
// RAPPORTERING AV FORRIGLINGER
// =============================================================================
// Logg og JSON lages fra samme interlock_result_t, så de alltid viser det samme.
// =============================================================================

#include "interlocks.h"

#include <string.h>

#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"

static const char *TAG = "interlock";

// BESKYTTER MOT: Flere tasker bruker listen samtidig, for eksempel webserveren og hovedløkken.
// UTEN DETTE:    Statussiden kan vise en blanding av to årsaker.
static portMUX_TYPE s_last_block_lock = portMUX_INITIALIZER_UNLOCKED;
static interlock_last_block_t s_last_block[INTERLOCK_COUNT];

static void remember_block(const interlock_result_t *result)
{
    interlock_last_block_t block = {
        .has_blocked = true,
        .uptime_ms = esp_timer_get_time() / 1000,
        .sensor = result->sensor,
    };
    memcpy(block.measured, result->measured, sizeof(block.measured));

    portENTER_CRITICAL(&s_last_block_lock);
    s_last_block[result->id] = block;
    portEXIT_CRITICAL(&s_last_block_lock);
}

interlock_last_block_t interlock_get_last_block(interlock_id_t id)
{
    portENTER_CRITICAL(&s_last_block_lock);
    interlock_last_block_t block = s_last_block[id];
    portEXIT_CRITICAL(&s_last_block_lock);
    return block;
}

static void log_block(const interlock_result_t *result)
{
    const char *sensor = sensor_name(result->sensor);
    ESP_LOGW(TAG, "%s%s%s målt=%s krav=%s definert=%s", result->code, sensor != NULL ? " sensor=" : "",
             sensor != NULL ? sensor : "", result->measured, result->required, result->defined_in);
}

cJSON *interlock_result_to_json(const interlock_result_t *result)
{
    cJSON *json = cJSON_CreateObject();
    const char *sensor = sensor_name(result->sensor);
    bool is_complete = json != NULL &&
                       cJSON_AddStringToObject(json, "code", result->code) != NULL &&
                       (sensor == NULL || cJSON_AddStringToObject(json, "sensor", sensor) != NULL) &&
                       cJSON_AddStringToObject(json, "message", result->why) != NULL &&
                       cJSON_AddStringToObject(json, "measured", result->measured) != NULL &&
                       cJSON_AddStringToObject(json, "required", result->required) != NULL &&
                       cJSON_AddStringToObject(json, "defined_in", result->defined_in) != NULL &&
                       cJSON_AddBoolToObject(json, "force_allowed", result->force_allowed) != NULL;
    if (!is_complete) {
        cJSON_Delete(json);
        return NULL;
    }
    return json;
}

// BESKYTTER MOT: For lite minne til å lage JSON-svaret.
// UTEN DETTE:    Årsaken mangler i svaret uten at noen ser det. Den logges uansett først.
static void add_reason(cJSON *reasons, const interlock_result_t *result)
{
    cJSON *reason = interlock_result_to_json(result);
    if (reason == NULL || !cJSON_AddItemToArray(reasons, reason)) {
        ESP_LOGE(TAG, "For lite minne. %s mangler i svaret.", result->code);
        cJSON_Delete(reason);
    }
}

cJSON *interlock_create_error(const char *error)
{
    cJSON *response = cJSON_CreateObject();
    if (cJSON_AddStringToObject(response, "error", error) == NULL ||
        cJSON_AddArrayToObject(response, "reasons") == NULL) {
        // BESKYTTER MOT: For lite minne til å lage feilsvaret.
        // UTEN DETTE:    Kalleren kan sende et feilsvar uten årsaker.
        ESP_LOGE(TAG, "For lite minne til feilsvaret: %s", error);
        cJSON_Delete(response);
        return NULL;
    }
    return response;
}

bool interlock_report(interlock_id_t id, sensor_id_t sensor, const system_facts_t *facts, cJSON *reasons)
{
    interlock_result_t result = interlocks_evaluate(id, sensor, facts);
    if (result.state != INTERLOCK_BLOCKING) {
        return false;
    }
    log_block(&result);
    remember_block(&result);
    if (reasons != NULL) {
        add_reason(reasons, &result);
    }
    return true;
}

bool interlock_report_group(interlock_group_t group, const system_facts_t *facts, cJSON *reasons)
{
    bool any_blocking = false;
    for (int id = 0; id < INTERLOCK_COUNT; id++) {
        if (interlocks_group(id) != group) {
            continue;
        }
        sensor_range_t sensors = interlocks_sensors(id);
        for (int sensor = sensors.first; sensor <= (int)sensors.last; sensor++) {
            // Fortsett etter første treff. Brukeren skal se alle årsakene samtidig.
            if (interlock_report(id, sensor, facts, reasons)) {
                any_blocking = true;
            }
        }
    }
    return any_blocking;
}

void interlock_log_changes(interlock_group_t group, const system_facts_t *facts)
{
    // Plass 0 er for rader uten sensor (SENSOR_NONE = -1), og resten er for hver sensor.
    static bool s_was_blocking[INTERLOCK_COUNT][SENSOR_COUNT + 1];

    for (int id = 0; id < INTERLOCK_COUNT; id++) {
        if (interlocks_group(id) != group) {
            continue;
        }
        sensor_range_t sensors = interlocks_sensors(id);
        for (int sensor = sensors.first; sensor <= (int)sensors.last; sensor++) {
            interlock_result_t result = interlocks_evaluate(id, sensor, facts);
            bool *was_blocking = &s_was_blocking[id][sensor + 1];
            bool is_blocking = result.state == INTERLOCK_BLOCKING;
            if (is_blocking) {
                remember_block(&result);
            }
            if (is_blocking && !*was_blocking) {
                log_block(&result);
            } else if (!is_blocking && *was_blocking) {
                const char *name = sensor_name(result.sensor);
                ESP_LOGI(TAG, "%s%s%s stopper ikke lenger. målt=%s", result.code, name != NULL ? " sensor=" : "",
                         name != NULL ? name : "", result.measured);
            }
            *was_blocking = is_blocking;
        }
    }
}

void interlock_report_start_failure(system_facts_t *facts, const char *part, esp_err_t error)
{
    facts->device.failed_part = part;
    facts->device.failed_error = error;
    interlock_report(DEVICE_START_FAILED, SENSOR_NONE, facts, NULL);
}
