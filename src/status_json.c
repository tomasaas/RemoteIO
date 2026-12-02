#include "status_json.h"

#include <stdio.h>

#include "esp_app_desc.h"
#include "esp_heap_caps.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "crash_rules.h"
#include "git_version.h"
#include "interlocks.h"
#include "measurements.h"
#include "network.h"
#include "ota_decide.h"
#include "ota_info.h"
#include "oxynor.h"
#include "remote_io_limits.h"
#include "settings.h"
#include "waveshare_esp32_s3_eth.h"

static void sha256_as_text(char text[65], const uint8_t sha256[32])
{
    for (int i = 0; i < 32; i++) {
        snprintf(&text[i * 2], 3, "%02x", sha256[i]);
    }
}

static const char *ota_state_name(firmware_state_t state)
{
    switch (state) {
    case FIRMWARE_ON_TRIAL:
        return "pending_verify";
    case FIRMWARE_APPROVED:
        return "valid";
    default:
        return "unknown";
    }
}

// Viser bare en årsak når ESP-IDF oppgir at en firmware er avvist.
static void add_rollback(cJSON *fw, const firmware_facts_t *firmware)
{
    if (!firmware->has_rejected_firmware) {
        cJSON_AddNullToObject(fw, "rejected_fw");
        cJSON_AddNullToObject(fw, "rollback_reason");
        return;
    }
    char rejected[65];
    sha256_as_text(rejected, firmware->rejected_elf_sha256);
    cJSON_AddStringToObject(fw, "rejected_fw", rejected);

    cJSON *reason = ota_info_read_rollback_reason();
    cJSON_AddItemToObject(fw, "rollback_reason", reason != NULL ? reason : cJSON_CreateNull());
}

void status_json_add_firmware(cJSON *parent, const system_facts_t *facts)
{
    const esp_app_desc_t *app = esp_app_get_description();
    char elf_sha256[65];
    sha256_as_text(elf_sha256, app->app_elf_sha256);

    cJSON *fw = cJSON_AddObjectToObject(parent, "fw");
    cJSON_AddStringToObject(fw, "project", app->project_name);
    cJSON_AddStringToObject(fw, "version", app->version);
    cJSON_AddStringToObject(fw, "git", GIT_VERSION);
    cJSON_AddStringToObject(fw, "elf_sha256", elf_sha256);
    cJSON_AddStringToObject(fw, "ota_state", ota_state_name(facts->firmware.state));
    add_rollback(fw, &facts->firmware);
}

void status_json_add_network(cJSON *parent, const char *prefix, const network_settings_t *network)
{
    const struct {
        const char *name;
        uint32_t address;
    } fields[] = {
        {"ip", network->ip},
        {"netmask", network->netmask},
        {"gateway", network->gateway},
    };
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
        char key[32];
        char address[16];
        snprintf(key, sizeof(key), "%s_%s", prefix, fields[i].name);
        address_as_text(address, fields[i].address);
        cJSON_AddStringToObject(parent, key, address);
    }
}

// Vises bare før OTA. Samme funksjon brukes til å lagre before_ota, så siden og kortet er enige.
static void add_sensors_not_working(cJSON *ota, const system_facts_t *facts)
{
    cJSON *names = cJSON_AddArrayToObject(ota, "sensors_not_working");
    for (int sensor = 0; sensor < SENSOR_COUNT; sensor++) {
        if (!facts->sensors[sensor].in_use || sensor_worked_recently(facts, sensor)) {
            continue;
        }
        cJSON *name = cJSON_CreateString(sensor_name(sensor));
        if (!cJSON_AddItemToArray(names, name)) {
            cJSON_Delete(name);  // For lite minne. web_server.c merker det og sender en feil.
        }
    }
}

static void add_ota(cJSON *json, const system_facts_t *facts)
{
    const esp_partition_t *partition = esp_ota_get_running_partition();
    cJSON *ota = cJSON_AddObjectToObject(json, "ota");
    cJSON_AddStringToObject(ota, "partition", partition != NULL ? partition->label : "ukjent");
    cJSON_AddBoolToObject(ota, "rollback_possible", ota_info_rollback_possible());
    add_sensors_not_working(ota, facts);

    if (facts->firmware.state != FIRMWARE_ON_TRIAL) {
        cJSON_AddNullToObject(ota, "deadline_remaining_ms");
        cJSON_AddBoolToObject(ota, "deadline_is_renewed", false);
        return;
    }
    int64_t remaining_ms = facts->firmware.deadline_at_ms - esp_timer_get_time() / 1000;
    cJSON_AddNumberToObject(ota, "deadline_remaining_ms", remaining_ms > 0 ? remaining_ms : 0);

    // Samme beslutning som i ota_trial.c, så siden kan forklare hvorfor fristen ikke teller ned.
    ota_evidence_t evidence = ota_collect_evidence(facts);
    cJSON_AddBoolToObject(ota, "deadline_is_renewed", ota_decide(&evidence) == KEEP_WAITING);
}

static void add_network_status(cJSON *json, const network_facts_t *facts)
{
    cJSON *network = cJSON_AddObjectToObject(json, "network");
    cJSON_AddBoolToObject(network, "w5500_responds", facts->w5500_responds);
    cJSON_AddBoolToObject(network, "link_up", facts->link_up);
    cJSON_AddBoolToObject(network, "has_ip", facts->has_ip);
    status_json_add_network(network, "network", &settings_get()->network);
    status_json_add_network(network, "factory", &FACTORY_NETWORK);
    network_add_ping_status(cJSON_AddArrayToObject(network, "ping"));
}

// Laveste ledige stack siden oppstart, i byte.
static void add_stack(cJSON *health, const char *task_name)
{
    TaskHandle_t task = xTaskGetHandle(task_name);
    if (task == NULL) {
        cJSON_AddNullToObject(health, task_name);
        return;
    }
    cJSON_AddNumberToObject(health, task_name, uxTaskGetStackHighWaterMark(task));
}

static void add_health(cJSON *json, const system_facts_t *facts)
{
    cJSON *health = cJSON_AddObjectToObject(json, "health");
    cJSON_AddStringToObject(health, "reset_reason", reset_reason_name(esp_reset_reason()));
    cJSON_AddNumberToObject(health, "crash_count", facts->firmware.crash_count);
    // Bare internt minne. PSRAM er så stort at det kunne skjult at det interne minnet var fullt.
    cJSON_AddNumberToObject(health, "heap_free", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(health, "heap_lowest", heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL));

    cJSON *stack = cJSON_AddObjectToObject(health, "stack_lowest");
    add_stack(stack, "main");
    add_stack(stack, "httpd");
    add_stack(stack, "self_test");
    add_stack(stack, "oxynor");
}

// Pinnene firmwaren er bygget med. De viser ikke om ledningene er riktig koblet.
static void add_pins(cJSON *json)
{
    const struct {
        const char *name;
        int pin;
    } pins[] = {
        {"W5500 MOSI", BOARD_ETH_SPI_MOSI}, {"W5500 MISO", BOARD_ETH_SPI_MISO},
        {"W5500 SCLK", BOARD_ETH_SPI_SCLK}, {"W5500 CS", BOARD_ETH_SPI_CS},
        {"W5500 INT", BOARD_ETH_INT},       {"W5500 RST", BOARD_ETH_RST},
        {"ADS1115 SDA", BOARD_I2C_SDA},     {"ADS1115 SCL", BOARD_I2C_SCL},
        {"RS485 TX", BOARD_RS485_TX},       {"RS485 RX", BOARD_RS485_RX},
        {"RGB-LED", BOARD_RGB_LED},         {"BOOT", BOARD_BOOT_BUTTON},
    };
    cJSON *list = cJSON_AddObjectToObject(json, "pins");
    for (size_t i = 0; i < sizeof(pins) / sizeof(pins[0]); i++) {
        cJSON_AddNumberToObject(list, pins[i].name, pins[i].pin);
    }
}

// Alle årsakene til at sensoren ikke har ferske data. Loggen lager interlock_log_changes() i hovedløkken.
static bool add_measurement_reasons(cJSON *reasons, sensor_id_t sensor, const system_facts_t *facts)
{
    bool any_blocking = false;
    for (int id = 0; id < INTERLOCK_COUNT; id++) {
        if (interlocks_group(id) != GROUP_MEASUREMENT) {
            continue;
        }
        interlock_result_t result = interlocks_evaluate(id, sensor, facts);
        if (result.state != INTERLOCK_BLOCKING) {
            continue;
        }
        any_blocking = true;
        cJSON_AddItemToArray(reasons, interlock_result_to_json(&result));
    }
    return any_blocking;
}

// BESKYTTER MOT: En gammel eller mislykket avlesning sendes som en ny måling.
// UTEN DETTE:    Node-RED kan lagre gamle registre som ferske data.
// Stopper en forrigling i GROUP_MEASUREMENT, er registers null. Aldri 0 eller gamle data.
// Registrene er rå verdier (0–65535). Node-RED setter sammen flyttallene (CDAB).
static void add_oxynor(cJSON *sensors, const system_facts_t *facts)
{
    const sensor_facts_t *sensor = &facts->sensors[SENSOR_OXYNOR];
    if (!sensor->in_use) {
        return;
    }
    cJSON *json = cJSON_AddObjectToObject(sensors, sensor_name(SENSOR_OXYNOR));
    cJSON *reasons = cJSON_AddArrayToObject(json, "reasons");
    bool is_blocked = add_measurement_reasons(reasons, SENSOR_OXYNOR, facts);
    oxynor_registers_t data = oxynor_get_registers();
    bool can_send = !is_blocked && data.has_registers;

    cJSON_AddBoolToObject(json, "ok", can_send);
    cJSON_AddNumberToObject(json, "read_count", sensor->read_count);
    cJSON_AddNumberToObject(json, "first_register", OXYNOR_FIRST_REGISTER);
    if (!can_send) {
        cJSON_AddNullToObject(json, "age_ms");
        cJSON_AddNullToObject(json, "registers");
        return;
    }
    cJSON_AddNumberToObject(json, "age_ms", data.age_ms);
    cJSON *registers = cJSON_AddArrayToObject(json, "registers");
    for (int i = 0; i < OXYNOR_REGISTER_COUNT; i++) {
        cJSON_AddItemToArray(registers, cJSON_CreateNumber(data.registers[i]));
    }
}

void status_json_add_sensors(cJSON *parent, const system_facts_t *facts)
{
    add_oxynor(cJSON_AddObjectToObject(parent, "sensors"), facts);  // ADS1115 er ikke lagt til ennå
}

cJSON *status_json_create(const system_facts_t *facts)
{
    cJSON *json = cJSON_CreateObject();
    cJSON_AddStringToObject(json, "boot_id", measurements_boot_id());
    cJSON_AddNumberToObject(json, "uptime_ms", esp_timer_get_time() / 1000);
    cJSON_AddNumberToObject(json, "refresh_ms", WEB_REFRESH_MS);
    status_json_add_firmware(json, facts);
    add_ota(json, facts);
    add_network_status(json, &facts->network);
    status_json_add_sensors(json, facts);
    add_health(json, facts);
    add_pins(json);
    return json;
}
