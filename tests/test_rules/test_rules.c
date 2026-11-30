// =============================================================================
// REGELTEST – grenser, forriglinger og beslutninger
// =============================================================================
// HVA:  Tester reglene i components/remote_io_rules/. Testen lager alle fakta selv,
//       så den trenger ikke nett, gateway eller sensorer. Den kjører på kortet.
//
// KJØR: pio test -f test_rules -v
//       Testen ERSTATTER appen på kortet. Flash appen på nytt med: pio run -t upload
//       Bare bygge, uten å flashe:
//       pio test -f test_rules --without-uploading --without-testing
//
// NY FORRIGLING: Test den med expect() både som OK og blokkerende. Den siste testen
//       (test_every_interlock_is_tested) viser radene som mangler en av dem.
//
// Hver test begynner med setUp(), der alt virker. Deretter endres bare det testen gjelder.
// =============================================================================

#include <stdio.h>
#include <string.h>

#include <unity.h>

#include "cJSON.h"
#include "crash_rules.h"
#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "interlocks.h"
#include "ota_decide.h"
#include "remote_io_limits.h"
#include "settings_request.h"

static system_facts_t s_facts;

// Hvilke rader expect() har testet som OK og blokkerende.
static bool s_tested_ok[INTERLOCK_COUNT];
static bool s_tested_blocking[INTERLOCK_COUNT];

// =============================================================================
// Hjelpefunksjoner
// =============================================================================

static age_t age(uint32_t seconds)
{
    return (age_t){.known = true, .seconds = seconds};
}

static const age_t NEVER = {.known = false};

static call_result_t call(esp_err_t error)
{
    return (call_result_t){.attempted = true, .error = error};
}

// En godkjent firmware der alt virker, og alle sensorene er i bruk.
void setUp(void)
{
    memset(&s_facts, 0, sizeof(s_facts));
    s_facts.uptime_s = 1000;

    s_facts.firmware.state = FIRMWARE_APPROVED;
    strcpy(s_facts.firmware.project_name, "remote-io");
    s_facts.firmware.own_side_stable_s = 900;
    s_facts.firmware.rollback_possible = true;

    s_facts.device.all_parts_started = true;
    s_facts.device.self_test_passed_age = age(10);
    s_facts.device.nvs_available = true;

    s_facts.network.w5500_responds = true;
    s_facts.network.link_up = true;
    s_facts.network.has_ip = true;
    s_facts.network.outside_login_age = age(5);
    s_facts.network.ping_reply_age = age(5);

    s_facts.gateway.ack_age = age(5);
    s_facts.gateway.complete_ack_received = true;
    s_facts.gateway.tried_since_boot = true;
    s_facts.gateway.before_ota = BEFORE_OTA_WORKED;

    for (int i = 0; i < SENSOR_COUNT; i++) {
        s_facts.sensors[i] = (sensor_facts_t){
            .in_use = true,
            .before_ota = BEFORE_OTA_WORKED,
            .valid_reading_age = age(1),
            .read_count = 100,
            .last_read_ok = true,
            .last_read_age_ms = 500,
            .read_interval_ms = 1000,
        };
    }
}

void tearDown(void)
{
}

static void start_trial(void)
{
    s_facts.firmware.state = FIRMWARE_ON_TRIAL;
}

// Ny firmware har ikke fått noen kvittering, og gatewayen har ikke prøvd.
static void gateway_has_never_contacted_us(void)
{
    s_facts.gateway.ack_age = NEVER;
    s_facts.gateway.complete_ack_received = false;
    s_facts.gateway.tried_since_boot = false;
}

static void sensor_has_never_worked(sensor_id_t sensor)
{
    s_facts.sensors[sensor].valid_reading_age = NEVER;
    s_facts.sensors[sensor].last_read_ok = false;
    s_facts.sensors[sensor].last_read_error = "timeout";
    s_facts.gateway.complete_ack_received = false;
}

static void use_only_sensor(sensor_id_t sensor)
{
    for (int i = 0; i < SENSOR_COUNT; i++) {
        s_facts.sensors[i].in_use = i == (int)sensor;
    }
}

static void fail_if_missing(const char *code, const char *field, const char *text, const char *expected_part)
{
    if (strstr(text, expected_part) == NULL) {
        char message[320];
        snprintf(message, sizeof(message), "%s: %s er \"%s\", men skal inneholde \"%s\"", code, field, text,
                 expected_part);
        TEST_FAIL_MESSAGE(message);
    }
}

// Kontrollerer tilstanden og at målt verdi inneholder measured_part.
static void expect_sensor(interlock_id_t id, sensor_id_t sensor, interlock_state_t state, const char *measured_part)
{
    interlock_result_t result = interlocks_evaluate(id, sensor, &s_facts);
    if (result.state != state) {
        char message[256];
        snprintf(message, sizeof(message), "%s er %s, men skal være %s (målt: %s)", result.code,
                 interlock_state_name(result.state), interlock_state_name(state), result.measured);
        TEST_FAIL_MESSAGE(message);
    }
    fail_if_missing(result.code, "målt verdi", result.measured, measured_part);
    s_tested_ok[id] |= state == INTERLOCK_OK;
    s_tested_blocking[id] |= state == INTERLOCK_BLOCKING;
}

static void expect(interlock_id_t id, interlock_state_t state, const char *measured_part)
{
    expect_sensor(id, SENSOR_NONE, state, measured_part);
}

static void expect_requirement(interlock_id_t id, sensor_id_t sensor, const char *required_part,
                               const char *defined_in_part)
{
    interlock_result_t result = interlocks_evaluate(id, sensor, &s_facts);
    fail_if_missing(result.code, "krav", result.required, required_part);
    fail_if_missing(result.code, "definert i", result.defined_in, defined_in_part);
}

// Tester et kall som er et krav: ikke prøvd, lyktes og feilet.
static void expect_call(interlock_id_t id, call_result_t *fact, interlock_state_t state_before_call)
{
    *fact = (call_result_t){0};
    expect(id, state_before_call, "ikke målt");
    *fact = call(ESP_OK);
    expect(id, INTERLOCK_OK, "ESP_OK");
    *fact = call(ESP_ERR_TIMEOUT);
    expect(id, INTERLOCK_BLOCKING, "ESP_ERR_TIMEOUT");
    expect_requirement(id, SENSOR_NONE, "", "components/remote_io_rules/");
}

// =============================================================================
// Tabellen
// =============================================================================

static void test_table_is_complete(void)
{
    for (int id = 0; id < INTERLOCK_COUNT; id++) {
        char message[64];
        snprintf(message, sizeof(message), "Rad %d i tabellen er ufullstendig", id);
        TEST_ASSERT_TRUE_MESSAGE(interlocks_row_is_complete(id), message);
    }
}

static void test_codes_are_unique(void)
{
    for (int a = 0; a < INTERLOCK_COUNT; a++) {
        const char *code_a = interlocks_evaluate(a, interlocks_sensors(a).first, &s_facts).code;
        for (int b = a + 1; b < INTERLOCK_COUNT; b++) {
            const char *code_b = interlocks_evaluate(b, interlocks_sensors(b).first, &s_facts).code;
            TEST_ASSERT_TRUE_MESSAGE(strcmp(code_a, code_b) != 0, code_a);
        }
    }
}

// Alle feltene skal forklare noe, også med tomme fakta.
static void test_every_result_explains_itself(void)
{
    memset(&s_facts, 0, sizeof(s_facts));
    for (int id = 0; id < INTERLOCK_COUNT; id++) {
        sensor_range_t sensors = interlocks_sensors(id);
        for (int sensor = sensors.first; sensor <= (int)sensors.last; sensor++) {
            interlock_result_t result = interlocks_evaluate(id, sensor, &s_facts);
            TEST_ASSERT_TRUE_MESSAGE(result.measured[0] != '\0', result.code);
            TEST_ASSERT_TRUE_MESSAGE(result.required[0] != '\0', result.code);
            TEST_ASSERT_TRUE_MESSAGE(result.defined_in[0] != '\0', result.code);
        }
    }
}

static void expect_limit(interlock_id_t id, const char *word, double limit, const char *limit_name)
{
    char required[48];
    char defined_in[112];
    snprintf(required, sizeof(required), "%s %g ", word, limit);
    snprintf(defined_in, sizeof(defined_in), "components/remote_io_rules/include/remote_io_limits.h: %s", limit_name);
    expect_requirement(id, interlocks_sensors(id).first, required, defined_in);
}

static void test_limit_shows_same_number_as_constant(void)
{
    expect_limit(OTA_REFUSED_GATEWAY_ACK_OLD, "maks", GATEWAY_ACK_MAX_AGE_S, "GATEWAY_ACK_MAX_AGE_S");
    expect_limit(OTA_REFUSED_UPLOAD_TIMEOUT, "under", OTA_RECEIVE_TIMEOUT_S, "OTA_RECEIVE_TIMEOUT_S");
    expect_limit(APPROVAL_WAIT_GATEWAY_ACK, "maks", GATEWAY_ACK_MAX_AGE_S, "GATEWAY_ACK_MAX_AGE_S");
    expect_limit(APPROVAL_WAIT_SELF_TEST, "maks", SELF_TEST_MAX_AGE_S, "SELF_TEST_MAX_AGE_S");
    expect_limit(APPROVAL_WAIT_STABLE, "minst", TRIAL_STABLE_S, "TRIAL_STABLE_S");
    expect_limit(DEADLINE_STOPPED_DEVICE, "minst", TRIAL_STABLE_S, "TRIAL_STABLE_S");
    expect_limit(DEADLINE_STOPPED_NETWORK, "maks", PING_MAX_AGE_S, "PING_MAX_AGE_S");
    expect_limit(DEADLINE_STOPPED_NO_CONTACT, "maks", TRIAL_NO_CONTACT_MAX_S, "TRIAL_NO_CONTACT_MAX_S");
    expect_limit(ROLLBACK_DEADLINE_EXPIRED, "under", TRIAL_DEADLINE_S, "TRIAL_DEADLINE_S");
    expect_limit(ROLLBACK_CRASH_LOOP, "under", CRASH_LIMIT, "CRASH_LIMIT");
    expect_limit(RESTART_NO_CONTACT, "under", NO_CONTACT_RESTART_S, "NO_CONTACT_RESTART_S");
    expect_limit(SETTINGS_REFUSED_PASSWORD_LONG, "maks", PASSWORD_MAX_LENGTH, "PASSWORD_MAX_LENGTH");
    expect_limit(BOOT_RELEASED_TOO_EARLY, "minst", BOOT_RECOVERY_HOLD_MS, "BOOT_RECOVERY_HOLD_MS");
    expect_limit(SENSOR_STALE, "maks", SENSOR_STALE_INTERVALS, "SENSOR_STALE_INTERVALS");
    expect_limit(SELF_TEST_FAILED, "innen", SELF_TEST_TIMEOUT_S, "SELF_TEST_TIMEOUT_S");
    expect_limit(PING_NO_REPLY, "innen", PING_TIMEOUT_MS, "PING_TIMEOUT_MS");

    char stable_time[32];
    snprintf(stable_time, sizeof(stable_time), "uten %d s stabil drift", CRASH_STABLE_S);
    interlock_result_t crash_loop = interlocks_evaluate(ROLLBACK_CRASH_LOOP, SENSOR_NONE, &s_facts);
    fail_if_missing(crash_loop.code, "hva som sjekkes", crash_loop.checks, stable_time);
}

// Glemte verdier skal aldri få noe til å se ferskt eller godkjent ut.
static void test_empty_facts_give_strictest_result(void)
{
    memset(&s_facts, 0, sizeof(s_facts));
    expect(OTA_REFUSED_TRIAL_ACTIVE, INTERLOCK_BLOCKING, "ikke målt");
    expect(OTA_REFUSED_GATEWAY_ACK_OLD, INTERLOCK_BLOCKING, "ikke målt");
    expect(SETTINGS_REFUSED_TRIAL_ACTIVE, INTERLOCK_BLOCKING, "ikke målt");
    expect(SETTINGS_REFUSED_NVS_UNAVAILABLE, INTERLOCK_BLOCKING, "ikke tilgjengelig");
    s_facts.firmware.rollback_requested = true;
    expect(ROLLBACK_UNAVAILABLE, INTERLOCK_BLOCKING, "ingen gyldig");

    s_facts.firmware.state = FIRMWARE_ON_TRIAL;
    s_facts.sensors[SENSOR_OXYNOR].in_use = true;
    expect(APPROVAL_WAIT_NETWORK, INTERLOCK_BLOCKING, "nede");
    expect(APPROVAL_WAIT_GATEWAY_ACK, INTERLOCK_BLOCKING, "ikke målt");
    expect(APPROVAL_WAIT_COMPLETE_ACK, INTERLOCK_BLOCKING, "ikke kvittert");
    expect_sensor(APPROVAL_WAIT_SENSOR, SENSOR_OXYNOR, INTERLOCK_BLOCKING, "ingen");
    expect(APPROVAL_WAIT_DEVICE, INTERLOCK_BLOCKING, "ikke startet");
    expect(APPROVAL_WAIT_SELF_TEST, INTERLOCK_BLOCKING, "ikke målt");
    expect(APPROVAL_WAIT_STABLE, INTERLOCK_BLOCKING, "0 s");
    expect(DEADLINE_STOPPED_DEVICE, INTERLOCK_BLOCKING, "0 s");
    expect(DEADLINE_STOPPED_NETWORK, INTERLOCK_BLOCKING, "W5500");
    expect_sensor(DEADLINE_STOPPED_SENSOR, SENSOR_OXYNOR, INTERLOCK_BLOCKING, "ukjent");
}

static void test_invalid_sensor_is_blocked(void)
{
    expect_sensor(SENSOR_NOT_READY, SENSOR_NONE, INTERLOCK_BLOCKING, "ugyldig sensor");
    expect_sensor(SENSOR_NOT_READY, SENSOR_COUNT, INTERLOCK_BLOCKING, "ugyldig sensor");
}

// =============================================================================
// Start OTA
// =============================================================================

static void test_ota_trial_active(void)
{
    expect(OTA_REFUSED_TRIAL_ACTIVE, INTERLOCK_OK, "godkjent");
    start_trial();
    expect(OTA_REFUSED_TRIAL_ACTIVE, INTERLOCK_BLOCKING, "på prøve");
    expect_requirement(OTA_REFUSED_TRIAL_ACTIVE, SENSOR_NONE, "godkjent firmware",
                       "components/remote_io_rules/interlocks.c: OTA_REFUSED_TRIAL_ACTIVE");
}

static void test_ota_gateway_ack_old(void)
{
    s_facts.gateway.ack_age = age(GATEWAY_ACK_MAX_AGE_S - 1);
    expect(OTA_REFUSED_GATEWAY_ACK_OLD, INTERLOCK_OK, "59 s");
    s_facts.gateway.ack_age = age(GATEWAY_ACK_MAX_AGE_S);
    expect(OTA_REFUSED_GATEWAY_ACK_OLD, INTERLOCK_OK, "60 s");
    s_facts.gateway.ack_age = age(GATEWAY_ACK_MAX_AGE_S + 1);
    expect(OTA_REFUSED_GATEWAY_ACK_OLD, INTERLOCK_BLOCKING, "61 s");
}

// Dette lagres i before_ota og vises på siden før OTA.
static void test_sensor_worked_recently(void)
{
    sensor_facts_t *sensor = &s_facts.sensors[SENSOR_IO_CH1];
    sensor->valid_reading_age = age(59);
    TEST_ASSERT_TRUE(sensor_worked_recently(&s_facts, SENSOR_IO_CH1));
    sensor->valid_reading_age = age(60);
    TEST_ASSERT_TRUE(sensor_worked_recently(&s_facts, SENSOR_IO_CH1));
    sensor->valid_reading_age = age(61);
    TEST_ASSERT_FALSE(sensor_worked_recently(&s_facts, SENSOR_IO_CH1));
    sensor->valid_reading_age = NEVER;
    TEST_ASSERT_FALSE(sensor_worked_recently(&s_facts, SENSOR_IO_CH1));
    TEST_ASSERT_TRUE(sensor_worked_recently(&s_facts, SENSOR_IO_CH2));

    sensor->valid_reading_age = age(1);
    sensor->in_use = false;
    TEST_ASSERT_FALSE(sensor_worked_recently(&s_facts, SENSOR_IO_CH1));
}

static void test_broken_sensors_do_not_stop_ota(void)
{
    for (int sensor = 0; sensor < SENSOR_COUNT; sensor++) {
        sensor_has_never_worked(sensor);
    }
    TEST_ASSERT_FALSE(interlocks_any_blocking(GROUP_OTA_START, &s_facts));
}

static void test_ota_same_as_rolled_back(void)
{
    expect(OTA_REFUSED_SAME_AS_ROLLED_BACK, INTERLOCK_PER_REQUEST, "ikke målt");

    ota_request_facts_t *ota = &s_facts.ota_request;
    ota->header_read = true;
    memset(ota->elf_sha256, 0xAB, sizeof(ota->elf_sha256));
    expect(OTA_REFUSED_SAME_AS_ROLLED_BACK, INTERLOCK_OK, "abababababababab");

    s_facts.firmware.has_rejected_firmware = true;
    memset(s_facts.firmware.rejected_elf_sha256, 0xAB, sizeof(s_facts.firmware.rejected_elf_sha256));
    expect(OTA_REFUSED_SAME_AS_ROLLED_BACK, INTERLOCK_BLOCKING, "abababababababab");
    expect_requirement(OTA_REFUSED_SAME_AS_ROLLED_BACK, SENSOR_NONE, "abababababababab", "interlocks.c");

    ota->elf_sha256[31] = 0xAC;  // Bare siste byte er ulik
    expect(OTA_REFUSED_SAME_AS_ROLLED_BACK, INTERLOCK_OK, "abababababababab");
}

static void test_ota_file_size(void)
{
    expect(OTA_REFUSED_FILE_TOO_SMALL, INTERLOCK_PER_REQUEST, "ikke målt");
    expect(OTA_REFUSED_FILE_TOO_LARGE, INTERLOCK_PER_REQUEST, "ikke målt");

    ota_request_facts_t *ota = &s_facts.ota_request;
    const uint32_t min_size = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t);
    ota->size_known = true;
    ota->partition_size_bytes = 6291456;

    ota->file_size_bytes = min_size - 1;
    expect(OTA_REFUSED_FILE_TOO_SMALL, INTERLOCK_BLOCKING, " B");
    expect_requirement(OTA_REFUSED_FILE_TOO_SMALL, SENSOR_NONE, "minst 288 B", "esp_app_desc_t");
    ota->file_size_bytes = min_size;
    expect(OTA_REFUSED_FILE_TOO_SMALL, INTERLOCK_OK, "288 B");
    ota->file_size_bytes = min_size + 1;
    expect(OTA_REFUSED_FILE_TOO_SMALL, INTERLOCK_OK, "289 B");

    ota->file_size_bytes = 6291455;
    expect(OTA_REFUSED_FILE_TOO_LARGE, INTERLOCK_OK, "6291455 B");
    ota->file_size_bytes = 6291456;
    expect(OTA_REFUSED_FILE_TOO_LARGE, INTERLOCK_OK, "6291456 B");
    ota->file_size_bytes = 6291457;
    expect(OTA_REFUSED_FILE_TOO_LARGE, INTERLOCK_BLOCKING, "6291457 B");
    expect_requirement(OTA_REFUSED_FILE_TOO_LARGE, SENSOR_NONE, "maks 6291456 B", "partitions.csv");
}

static void test_ota_bad_header(void)
{
    expect(OTA_REFUSED_BAD_HEADER, INTERLOCK_PER_REQUEST, "ikke målt");

    ota_request_facts_t *ota = &s_facts.ota_request;
    ota->header_read = true;
    ota->image_magic = ESP_IMAGE_HEADER_MAGIC;
    ota->app_desc_magic = ESP_APP_DESC_MAGIC_WORD;
    ota->hash_appended = true;
    expect(OTA_REFUSED_BAD_HEADER, INTERLOCK_OK, "0xe9");
    // Teksten i raden er skrevet for hånd. Den må stemme med verdiene i ESP-IDF.
    expect_requirement(OTA_REFUSED_BAD_HEADER, SENSOR_NONE, "filhode 0xe9, appbeskrivelse 0xabcd5432", "interlocks.c");
    TEST_ASSERT_EQUAL_HEX32(0xE9, ESP_IMAGE_HEADER_MAGIC);
    TEST_ASSERT_EQUAL_HEX32(0xABCD5432, ESP_APP_DESC_MAGIC_WORD);

    ota->hash_appended = false;
    expect(OTA_REFUSED_BAD_HEADER, INTERLOCK_BLOCKING, "hash_appended 0");
    ota->hash_appended = true;
    ota->image_magic = 0x50;
    expect(OTA_REFUSED_BAD_HEADER, INTERLOCK_BLOCKING, "filhode 0x50");
    ota->image_magic = ESP_IMAGE_HEADER_MAGIC;
    ota->app_desc_magic = 0;
    expect(OTA_REFUSED_BAD_HEADER, INTERLOCK_BLOCKING, "appbeskrivelse 0x00000000");
}

static void test_ota_wrong_project(void)
{
    expect(OTA_REFUSED_WRONG_PROJECT, INTERLOCK_PER_REQUEST, "ikke målt");

    ota_request_facts_t *ota = &s_facts.ota_request;
    ota->header_read = true;
    strcpy(ota->project_name, "remote-io");
    expect(OTA_REFUSED_WRONG_PROJECT, INTERLOCK_OK, "remote-io");
    strcpy(ota->project_name, "remote-io-2");
    expect(OTA_REFUSED_WRONG_PROJECT, INTERLOCK_BLOCKING, "remote-io-2");
    expect_requirement(OTA_REFUSED_WRONG_PROJECT, SENSOR_NONE, "remote-io", "CMakeLists.txt");

    // En ukjent fil kan ha et navn uten avsluttende null, og linjeskift som forfalsker loggen.
    memset(ota->project_name, '\n', sizeof(ota->project_name));
    expect(OTA_REFUSED_WRONG_PROJECT, INTERLOCK_BLOCKING, "????????????????????????????????");

    // Er vårt eget navn ukjent, kan heller ikke et tomt navn godtas.
    memset(ota->project_name, 0, sizeof(ota->project_name));
    memset(s_facts.firmware.project_name, 0, sizeof(s_facts.firmware.project_name));
    expect(OTA_REFUSED_WRONG_PROJECT, INTERLOCK_BLOCKING, "tomt navn");
}

static void test_ota_upload(void)
{
    expect(OTA_REFUSED_UPLOAD_TIMEOUT, INTERLOCK_PER_REQUEST, "ikke målt");
    expect(OTA_REFUSED_UPLOAD_ABORTED, INTERLOCK_PER_REQUEST, "ikke målt");

    ota_request_facts_t *ota = &s_facts.ota_request;
    ota->size_known = true;
    ota->since_last_data_s = OTA_RECEIVE_TIMEOUT_S - 1;
    expect(OTA_REFUSED_UPLOAD_TIMEOUT, INTERLOCK_OK, "14 s");
    ota->since_last_data_s = OTA_RECEIVE_TIMEOUT_S;
    expect(OTA_REFUSED_UPLOAD_TIMEOUT, INTERLOCK_BLOCKING, "15 s");
    ota->since_last_data_s = OTA_RECEIVE_TIMEOUT_S + 1;
    expect(OTA_REFUSED_UPLOAD_TIMEOUT, INTERLOCK_BLOCKING, "16 s");

    ota->receive_ended = true;
    ota->file_size_bytes = 1000;
    ota->received_bytes = 999;
    expect(OTA_REFUSED_UPLOAD_ABORTED, INTERLOCK_BLOCKING, "999 av 1000 B");
    ota->received_bytes = 1000;
    expect(OTA_REFUSED_UPLOAD_ABORTED, INTERLOCK_OK, "1000 av 1000 B");
    ota->received_bytes = 1001;
    expect(OTA_REFUSED_UPLOAD_ABORTED, INTERLOCK_BLOCKING, "1001 av 1000 B");
}

static void test_ota_calls(void)
{
    expect_call(OTA_REFUSED_FLASH_ERROR, &s_facts.ota_request.flash_write, INTERLOCK_PER_REQUEST);
    expect_call(OTA_REFUSED_IMAGE_INVALID, &s_facts.ota_request.image_check, INTERLOCK_PER_REQUEST);
    expect_call(OTA_REFUSED_STATE_NOT_SAVED, &s_facts.ota_request.state_save, INTERLOCK_PER_REQUEST);
    expect_call(OTA_REFUSED_BOOT_SELECT, &s_facts.ota_request.boot_select, INTERLOCK_PER_REQUEST);
}

static void test_only_expected_interlocks_can_be_forced(void)
{
    for (int id = 0; id < INTERLOCK_COUNT; id++) {
        bool expected = id == OTA_REFUSED_GATEWAY_ACK_OLD || id == OTA_REFUSED_SAME_AS_ROLLED_BACK;
        interlock_result_t result = interlocks_evaluate(id, interlocks_sensors(id).first, &s_facts);
        TEST_ASSERT_EQUAL_MESSAGE(expected, result.force_allowed, result.code);
    }
}

// force=1 kan bare brukes når ALLE årsakene kan overstyres.
static void test_force_needs_all_reasons_to_allow_it(void)
{
    TEST_ASSERT_TRUE(interlocks_can_force(GROUP_OTA_START, &s_facts));
    s_facts.gateway.ack_age = NEVER;
    TEST_ASSERT_TRUE(interlocks_any_blocking(GROUP_OTA_START, &s_facts));
    TEST_ASSERT_TRUE(interlocks_can_force(GROUP_OTA_START, &s_facts));
    start_trial();
    TEST_ASSERT_FALSE(interlocks_can_force(GROUP_OTA_START, &s_facts));

    // Firmware som er rullet tilbake. Resten av filen er gyldig.
    setUp();
    ota_request_facts_t *ota = &s_facts.ota_request;
    ota->header_read = true;
    ota->image_magic = ESP_IMAGE_HEADER_MAGIC;
    ota->app_desc_magic = ESP_APP_DESC_MAGIC_WORD;
    ota->hash_appended = true;
    strcpy(ota->project_name, "remote-io");
    TEST_ASSERT_FALSE(interlocks_any_blocking(GROUP_OTA_START, &s_facts));
    s_facts.firmware.has_rejected_firmware = true;  // Begge SHA-256 er bare nuller, altså like
    TEST_ASSERT_TRUE(interlock_is_blocking(OTA_REFUSED_SAME_AS_ROLLED_BACK, &s_facts));
    TEST_ASSERT_TRUE(interlocks_can_force(GROUP_OTA_START, &s_facts));

    // Begge årsakene samtidig kan også overstyres, men ikke når filen er fra et annet prosjekt.
    s_facts.gateway.ack_age = NEVER;
    TEST_ASSERT_TRUE(interlocks_can_force(GROUP_OTA_START, &s_facts));
    strcpy(ota->project_name, "annet-prosjekt");
    TEST_ASSERT_FALSE(interlocks_can_force(GROUP_OTA_START, &s_facts));
}

// =============================================================================
// Godkjenning
// =============================================================================

static void test_approval_is_inactive_without_trial(void)
{
    for (int id = 0; id < INTERLOCK_COUNT; id++) {
        interlock_group_t group = interlocks_group(id);
        if (group == GROUP_APPROVAL || group == GROUP_DEADLINE || group == GROUP_TRIAL_ACTION) {
            expect_sensor(id, interlocks_sensors(id).first, INTERLOCK_INACTIVE, "ingen firmware er på prøve");
        }
    }
    expect(ROLLBACK_DEADLINE_EXPIRED, INTERLOCK_INACTIVE, "ingen firmware er på prøve");
}

static void test_approval_network(void)
{
    start_trial();
    expect(APPROVAL_WAIT_NETWORK, INTERLOCK_OK, "link oppe, IP oppe");
    s_facts.network.has_ip = false;
    expect(APPROVAL_WAIT_NETWORK, INTERLOCK_BLOCKING, "IP mangler");
    s_facts.network.has_ip = true;
    s_facts.network.link_up = false;
    expect(APPROVAL_WAIT_NETWORK, INTERLOCK_BLOCKING, "link nede");
}

static void test_approval_gateway(void)
{
    start_trial();
    s_facts.gateway.ack_age = age(GATEWAY_ACK_MAX_AGE_S - 1);
    expect(APPROVAL_WAIT_GATEWAY_ACK, INTERLOCK_OK, "59 s");
    s_facts.gateway.ack_age = age(GATEWAY_ACK_MAX_AGE_S);
    expect(APPROVAL_WAIT_GATEWAY_ACK, INTERLOCK_OK, "60 s");
    s_facts.gateway.ack_age = age(GATEWAY_ACK_MAX_AGE_S + 1);
    expect(APPROVAL_WAIT_GATEWAY_ACK, INTERLOCK_BLOCKING, "61 s");

    expect(APPROVAL_WAIT_COMPLETE_ACK, INTERLOCK_OK, "kvittert");
    s_facts.gateway.complete_ack_received = false;
    expect(APPROVAL_WAIT_COMPLETE_ACK, INTERLOCK_BLOCKING, "ikke kvittert");
}

static void test_approval_sensor(void)
{
    start_trial();
    sensor_facts_t *sensor = &s_facts.sensors[SENSOR_OXYNOR];
    expect_sensor(APPROVAL_WAIT_SENSOR, SENSOR_OXYNOR, INTERLOCK_OK, "gyldig avlesning");
    sensor->valid_reading_age = NEVER;
    expect_sensor(APPROVAL_WAIT_SENSOR, SENSOR_OXYNOR, INTERLOCK_BLOCKING, "ingen gyldig avlesning");
    sensor->before_ota = BEFORE_OTA_UNKNOWN;
    expect_sensor(APPROVAL_WAIT_SENSOR, SENSOR_OXYNOR, INTERLOCK_BLOCKING, "ingen gyldig avlesning");

    // Virket ikke før OTA: kreves ikke, uansett om den virker nå.
    sensor->before_ota = BEFORE_OTA_FAILED;
    expect_sensor(APPROVAL_WAIT_SENSOR, SENSOR_OXYNOR, INTERLOCK_INACTIVE, "virket ikke før OTA, så den kreves ikke");
    sensor->valid_reading_age = age(1);
    expect_sensor(APPROVAL_WAIT_SENSOR, SENSOR_OXYNOR, INTERLOCK_INACTIVE, "virket ikke før OTA, så den kreves ikke");

    sensor->in_use = false;
    expect_sensor(APPROVAL_WAIT_SENSOR, SENSOR_OXYNOR, INTERLOCK_INACTIVE, "ikke i bruk");
}

// Bare i prøvetiden kan en sensor være unntatt, og bare når vi vet at den ikke virket før OTA.
static void test_sensor_is_required(void)
{
    sensor_facts_t *sensor = &s_facts.sensors[SENSOR_OXYNOR];
    start_trial();
    sensor->before_ota = BEFORE_OTA_WORKED;
    TEST_ASSERT_TRUE(sensor_is_required(&s_facts, SENSOR_OXYNOR));
    sensor->before_ota = BEFORE_OTA_UNKNOWN;
    TEST_ASSERT_TRUE(sensor_is_required(&s_facts, SENSOR_OXYNOR));
    sensor->before_ota = BEFORE_OTA_FAILED;
    TEST_ASSERT_FALSE(sensor_is_required(&s_facts, SENSOR_OXYNOR));
    TEST_ASSERT_TRUE(sensor_is_required(&s_facts, SENSOR_IO_CH0));

    s_facts.firmware.state = FIRMWARE_APPROVED;
    TEST_ASSERT_TRUE(sensor_is_required(&s_facts, SENSOR_OXYNOR));
    s_facts.firmware.state = FIRMWARE_STATE_UNKNOWN;
    TEST_ASSERT_TRUE(sensor_is_required(&s_facts, SENSOR_OXYNOR));

    sensor->before_ota = BEFORE_OTA_WORKED;
    sensor->in_use = false;
    TEST_ASSERT_FALSE(sensor_is_required(&s_facts, SENSOR_OXYNOR));
}

static void test_approval_device(void)
{
    start_trial();
    expect(APPROVAL_WAIT_DEVICE, INTERLOCK_OK, "W5500 svarer");
    s_facts.network.w5500_responds = false;
    expect(APPROVAL_WAIT_DEVICE, INTERLOCK_BLOCKING, "W5500 svarer ikke");
    s_facts.network.w5500_responds = true;
    s_facts.device.failed_part = "webserver";
    s_facts.device.failed_error = ESP_ERR_NO_MEM;
    expect(APPROVAL_WAIT_DEVICE, INTERLOCK_BLOCKING, "webserver startet ikke (ESP_ERR_NO_MEM)");
}

static void test_approval_self_test_and_stable(void)
{
    start_trial();
    s_facts.device.self_test_passed_age = age(SELF_TEST_MAX_AGE_S - 1);
    expect(APPROVAL_WAIT_SELF_TEST, INTERLOCK_OK, "89 s");
    s_facts.device.self_test_passed_age = age(SELF_TEST_MAX_AGE_S);
    expect(APPROVAL_WAIT_SELF_TEST, INTERLOCK_OK, "90 s");
    s_facts.device.self_test_passed_age = age(SELF_TEST_MAX_AGE_S + 1);
    expect(APPROVAL_WAIT_SELF_TEST, INTERLOCK_BLOCKING, "91 s");

    s_facts.firmware.own_side_stable_s = TRIAL_STABLE_S - 1;
    expect(APPROVAL_WAIT_STABLE, INTERLOCK_BLOCKING, "179 s");
    expect(DEADLINE_STOPPED_DEVICE, INTERLOCK_BLOCKING, "179 s");
    s_facts.firmware.own_side_stable_s = TRIAL_STABLE_S;
    expect(APPROVAL_WAIT_STABLE, INTERLOCK_OK, "180 s");
    expect(DEADLINE_STOPPED_DEVICE, INTERLOCK_OK, "180 s");
    s_facts.firmware.own_side_stable_s = TRIAL_STABLE_S + 1;
    expect(APPROVAL_WAIT_STABLE, INTERLOCK_OK, "181 s");
    expect(DEADLINE_STOPPED_DEVICE, INTERLOCK_OK, "181 s");
}

static void test_trial_actions(void)
{
    start_trial();
    expect_call(APPROVAL_SAVE_FAILED, &s_facts.firmware.approval_save, INTERLOCK_PER_REQUEST);
    expect_call(DEADLINE_RENEW_FAILED, &s_facts.firmware.deadline_renewal, INTERLOCK_PER_REQUEST);

    // En mislykket lagring er ikke et krav. Ellers ville den hindret et nytt forsøk.
    TEST_ASSERT_TRUE(ota_collect_evidence(&s_facts).approval_requirements_met);
}

// =============================================================================
// Fornye fristen (radene i miljøtabellen)
// =============================================================================

static void test_deadline_network(void)
{
    start_trial();
    gateway_has_never_contacted_us();

    expect(DEADLINE_STOPPED_NETWORK, INTERLOCK_OK, "5 s siden");

    // Innlogging og ping er hver for seg nok. Begge har samme grense.
    s_facts.network.outside_login_age = NEVER;
    s_facts.network.ping_reply_age = age(PING_MAX_AGE_S - 1);
    expect(DEADLINE_STOPPED_NETWORK, INTERLOCK_OK, "89 s siden");
    s_facts.network.ping_reply_age = age(PING_MAX_AGE_S);
    expect(DEADLINE_STOPPED_NETWORK, INTERLOCK_OK, "90 s siden");
    s_facts.network.ping_reply_age = age(PING_MAX_AGE_S + 1);
    expect(DEADLINE_STOPPED_NETWORK, INTERLOCK_BLOCKING, "innlogging utenfra: aldri, ping-svar: 91 s siden");
    s_facts.network.outside_login_age = age(PING_MAX_AGE_S);
    expect(DEADLINE_STOPPED_NETWORK, INTERLOCK_OK, "innlogging utenfra: 90 s siden");
    s_facts.network.outside_login_age = age(PING_MAX_AGE_S + 1);
    expect(DEADLINE_STOPPED_NETWORK, INTERLOCK_BLOCKING, "innlogging utenfra: 91 s siden");

    s_facts.network.has_ip = false;
    expect(DEADLINE_STOPPED_NETWORK, INTERLOCK_BLOCKING, "fast IP mangler");
    s_facts.network.link_up = false;
    expect(DEADLINE_STOPPED_NETWORK, INTERLOCK_OK, "W5500 svarer");
    s_facts.network.w5500_responds = false;
    expect(DEADLINE_STOPPED_NETWORK, INTERLOCK_BLOCKING, "W5500 svarer ikke");
}

static void test_deadline_network_after_gateway_ack(void)
{
    start_trial();
    s_facts.gateway.ack_age = age(5000);
    s_facts.network.outside_login_age = age(5000);
    s_facts.network.ping_reply_age = NEVER;
    expect(DEADLINE_STOPPED_NETWORK, INTERLOCK_OK, "har kvittert");
}

static void test_deadline_gateway(void)
{
    start_trial();
    expect(DEADLINE_STOPPED_GATEWAY, INTERLOCK_OK, "komplette målinger");

    // Kvitterte etter oppstart, men ble borte: alltid miljøet.
    s_facts.gateway.ack_age = age(GATEWAY_ACK_MAX_AGE_S + 1);
    expect(DEADLINE_STOPPED_GATEWAY, INTERLOCK_OK, "61 s siden, men ble borte");

    gateway_has_never_contacted_us();
    expect(DEADLINE_STOPPED_GATEWAY, INTERLOCK_OK, "har ikke prøvd");
    s_facts.gateway.tried_since_boot = true;
    expect(DEADLINE_STOPPED_GATEWAY, INTERLOCK_BLOCKING, "prøver, men kvitterer ikke");
    s_facts.gateway.before_ota = BEFORE_OTA_UNKNOWN;
    expect(DEADLINE_STOPPED_GATEWAY, INTERLOCK_BLOCKING, "prøver, men kvitterer ikke");
    s_facts.gateway.before_ota = BEFORE_OTA_FAILED;
    expect(DEADLINE_STOPPED_GATEWAY, INTERLOCK_OK, "ikke før OTA heller");
}

// Gatewayen får svar, men aldri en komplett måling. Bare feil på en påkrevd sensor kan forklare det.
static void test_deadline_gateway_without_complete_measurement(void)
{
    start_trial();
    s_facts.gateway.complete_ack_received = false;
    expect(DEADLINE_STOPPED_GATEWAY, INTERLOCK_BLOCKING, "Påkrevde sensorer: ingen feil");
    s_facts.sensors[SENSOR_OXYNOR].last_read_ok = false;
    expect(DEADLINE_STOPPED_GATEWAY, INTERLOCK_OK, "Påkrevde sensorer: lesefeil");

    // En unntatt sensor kan ikke forklare det, men en påkrevd sensor med gamle data kan.
    s_facts.sensors[SENSOR_OXYNOR].before_ota = BEFORE_OTA_FAILED;
    expect(DEADLINE_STOPPED_GATEWAY, INTERLOCK_BLOCKING, "Påkrevde sensorer: ingen feil");
    s_facts.sensors[SENSOR_IO_CH3].last_read_age_ms = 3001;
    expect(DEADLINE_STOPPED_GATEWAY, INTERLOCK_OK, "Påkrevde sensorer: lesefeil");
}

static void test_deadline_sensor(void)
{
    start_trial();
    expect_sensor(DEADLINE_STOPPED_SENSOR, SENSOR_OXYNOR, INTERLOCK_OK, "gyldig avlesning etter oppstart");

    sensor_has_never_worked(SENSOR_OXYNOR);
    expect_sensor(DEADLINE_STOPPED_SENSOR, SENSOR_OXYNOR, INTERLOCK_BLOCKING, "virket før OTA");
    s_facts.sensors[SENSOR_OXYNOR].before_ota = BEFORE_OTA_UNKNOWN;
    expect_sensor(DEADLINE_STOPPED_SENSOR, SENSOR_OXYNOR, INTERLOCK_BLOCKING, "ukjent");
    s_facts.sensors[SENSOR_OXYNOR].before_ota = BEFORE_OTA_FAILED;
    expect_sensor(DEADLINE_STOPPED_SENSOR, SENSOR_OXYNOR, INTERLOCK_OK, "ikke før OTA heller");
    s_facts.sensors[SENSOR_OXYNOR].in_use = false;
    expect_sensor(DEADLINE_STOPPED_SENSOR, SENSOR_OXYNOR, INTERLOCK_INACTIVE, "ikke i bruk");
}

static void test_deadline_no_contact(void)
{
    start_trial();
    s_facts.network.outside_login_age = age(TRIAL_NO_CONTACT_MAX_S - 1);
    expect(DEADLINE_STOPPED_NO_CONTACT, INTERLOCK_OK, "86399 s");
    s_facts.network.outside_login_age = age(TRIAL_NO_CONTACT_MAX_S);
    expect(DEADLINE_STOPPED_NO_CONTACT, INTERLOCK_OK, "86400 s");
    s_facts.network.outside_login_age = age(TRIAL_NO_CONTACT_MAX_S + 1);
    expect(DEADLINE_STOPPED_NO_CONTACT, INTERLOCK_BLOCKING, "86401 s");

    // Uten kontakt etter oppstart telles oppetiden. Ping-svar teller ikke som kontakt.
    s_facts.network.outside_login_age = NEVER;
    s_facts.network.ping_reply_age = age(0);
    s_facts.uptime_s = TRIAL_NO_CONTACT_MAX_S;
    expect(DEADLINE_STOPPED_NO_CONTACT, INTERLOCK_OK, "86400 s");
    s_facts.uptime_s = TRIAL_NO_CONTACT_MAX_S + 1;
    expect(DEADLINE_STOPPED_NO_CONTACT, INTERLOCK_BLOCKING, "86401 s");
}

// =============================================================================
// Omstart, rollback og krasj
// =============================================================================

static void test_rollback_deadline(void)
{
    start_trial();
    s_facts.firmware.since_deadline_renewed_s = TRIAL_DEADLINE_S - 1;
    expect(ROLLBACK_DEADLINE_EXPIRED, INTERLOCK_OK, "599 s");
    s_facts.firmware.since_deadline_renewed_s = TRIAL_DEADLINE_S;
    expect(ROLLBACK_DEADLINE_EXPIRED, INTERLOCK_BLOCKING, "600 s");
    s_facts.firmware.since_deadline_renewed_s = TRIAL_DEADLINE_S + 1;
    expect(ROLLBACK_DEADLINE_EXPIRED, INTERLOCK_BLOCKING, "601 s");
}

static void test_rollback_crash_loop(void)
{
    s_facts.firmware.crash_count = CRASH_LIMIT - 1;
    expect(ROLLBACK_CRASH_LOOP, INTERLOCK_OK, "4 krasj");
    s_facts.firmware.crash_count = CRASH_LIMIT;
    expect(ROLLBACK_CRASH_LOOP, INTERLOCK_BLOCKING, "5 krasj");
    s_facts.firmware.crash_count = CRASH_LIMIT + 1;
    expect(ROLLBACK_CRASH_LOOP, INTERLOCK_BLOCKING, "6 krasj");
    start_trial();
    expect(ROLLBACK_CRASH_LOOP, INTERLOCK_INACTIVE, "hver omstart");
}

static void test_crash_counting(void)
{
    const esp_reset_reason_t crashes[] = {ESP_RST_PANIC, ESP_RST_INT_WDT, ESP_RST_TASK_WDT, ESP_RST_WDT,
                                          ESP_RST_CPU_LOCKUP};
    for (size_t i = 0; i < sizeof(crashes) / sizeof(crashes[0]); i++) {
        TEST_ASSERT_EQUAL_UINT32(4, crash_count_after_boot(3, crashes[i]));
    }

    const esp_reset_reason_t not_crashes[] = {ESP_RST_UNKNOWN, ESP_RST_POWERON, ESP_RST_SW, ESP_RST_BROWNOUT,
                                              ESP_RST_USB, ESP_RST_PWR_GLITCH};
    for (size_t i = 0; i < sizeof(not_crashes) / sizeof(not_crashes[0]); i++) {
        TEST_ASSERT_EQUAL_UINT32(3, crash_count_after_boot(3, not_crashes[i]));
    }
}

static void test_reset_codes(void)
{
    TEST_ASSERT_EQUAL_STRING("ROLLBACK_RESET_POWERON", rollback_reset_code(ESP_RST_POWERON));
    TEST_ASSERT_EQUAL_STRING("ROLLBACK_RESET_TASK_WDT", rollback_reset_code(ESP_RST_TASK_WDT));
    TEST_ASSERT_EQUAL_STRING("ROLLBACK_RESET_UNKNOWN", rollback_reset_code(ESP_RST_UNKNOWN));
    TEST_ASSERT_EQUAL_STRING("ROLLBACK_RESET_UNKNOWN", rollback_reset_code((esp_reset_reason_t)999));
    TEST_ASSERT_EQUAL_STRING("POWERON", reset_reason_name(ESP_RST_POWERON));

    // Alle kjente årsaker må ha sin egen kode. CPU_LOCKUP er den siste i ESP-IDF 5.5.
    for (int reason = ESP_RST_POWERON; reason <= ESP_RST_CPU_LOCKUP; reason++) {
        TEST_ASSERT_TRUE(strcmp("ROLLBACK_RESET_UNKNOWN", rollback_reset_code(reason)) != 0);
    }
}

static void test_rollback_unavailable_and_calls(void)
{
    // Uten forsøk stoppes ingenting, heller ikke når forrige firmware mangler etter USB-opplasting.
    s_facts.firmware.rollback_possible = false;
    expect(ROLLBACK_UNAVAILABLE, INTERLOCK_PER_REQUEST, "ikke målt");
    s_facts.firmware.rollback_requested = true;
    expect(ROLLBACK_UNAVAILABLE, INTERLOCK_BLOCKING, "ingen gyldig forrige firmware");
    s_facts.firmware.rollback_possible = true;
    expect(ROLLBACK_UNAVAILABLE, INTERLOCK_OK, "gyldig");
    expect_requirement(ROLLBACK_UNAVAILABLE, SENSOR_NONE, "gyldig forrige firmware",
                       "esp_ota_check_rollback_is_possible");

    expect_call(ROLLBACK_SAVE_FAILED, &s_facts.firmware.rollback_save, INTERLOCK_PER_REQUEST);
    expect_call(ROLLBACK_REASON_SAVE_FAILED, &s_facts.firmware.rollback_reason_save, INTERLOCK_PER_REQUEST);
}

static void test_restart_no_contact(void)
{
    s_facts.network.outside_login_age = age(NO_CONTACT_RESTART_S - 1);
    expect(RESTART_NO_CONTACT, INTERLOCK_OK, "1799 s");
    s_facts.network.outside_login_age = age(NO_CONTACT_RESTART_S);
    expect(RESTART_NO_CONTACT, INTERLOCK_BLOCKING, "1800 s");
    s_facts.network.outside_login_age = age(NO_CONTACT_RESTART_S + 1);
    expect(RESTART_NO_CONTACT, INTERLOCK_BLOCKING, "1801 s");
    start_trial();
    expect(RESTART_NO_CONTACT, INTERLOCK_INACTIVE, "bare godkjent");
}

// =============================================================================
// Innstillinger og BOOT
// =============================================================================

// 192.168.50.2 / 255.255.255.0 / 192.168.50.1
static const network_settings_t VALID_NETWORK = {.ip = 0xC0A83202, .netmask = 0xFFFFFF00, .gateway = 0xC0A83201};

static void receive_valid_settings(void)
{
    s_facts.settings_request.received = true;
    s_facts.settings_request.json_valid = true;
    s_facts.settings_request.network = VALID_NETWORK;
    s_facts.settings_request.recovery = VALID_NETWORK;
    s_facts.settings_request.username_length = 5;
}

static void test_settings_are_checked_per_request(void)
{
    const interlock_id_t ids[] = {SETTINGS_REFUSED_BAD_JSON, SETTINGS_REFUSED_UNKNOWN_FIELD,
                                  SETTINGS_REFUSED_MISSING_FIELD, SETTINGS_REFUSED_IP, SETTINGS_REFUSED_NETMASK,
                                  SETTINGS_REFUSED_GATEWAY, SETTINGS_REFUSED_USERNAME,
                                  SETTINGS_REFUSED_PASSWORD_LONG, SETTINGS_REFUSED_LOGIN_CHARACTERS,
                                  SETTINGS_REFUSED_SENSOR};
    for (size_t i = 0; i < sizeof(ids) / sizeof(ids[0]); i++) {
        expect_sensor(ids[i], interlocks_sensors(ids[i]).first, INTERLOCK_PER_REQUEST, "ikke målt");
    }
}

static void test_settings_trial_and_nvs(void)
{
    expect(SETTINGS_REFUSED_TRIAL_ACTIVE, INTERLOCK_OK, "godkjent");
    start_trial();
    expect(SETTINGS_REFUSED_TRIAL_ACTIVE, INTERLOCK_BLOCKING, "på prøve");

    expect(SETTINGS_REFUSED_NVS_UNAVAILABLE, INTERLOCK_OK, "tilgjengelig");
    s_facts.device.nvs_available = false;
    expect(SETTINGS_REFUSED_NVS_UNAVAILABLE, INTERLOCK_BLOCKING, "ikke tilgjengelig");
}

static void test_settings_json_and_fields(void)
{
    receive_valid_settings();
    expect(SETTINGS_REFUSED_BAD_JSON, INTERLOCK_OK, "gyldig JSON");
    expect(SETTINGS_REFUSED_UNKNOWN_FIELD, INTERLOCK_OK, "ingen");
    expect(SETTINGS_REFUSED_MISSING_FIELD, INTERLOCK_OK, "ingen");

    s_facts.settings_request.unknown_field = "netmaks";
    s_facts.settings_request.missing_field = "netmask";
    expect(SETTINGS_REFUSED_UNKNOWN_FIELD, INTERLOCK_BLOCKING, "netmaks");
    expect(SETTINGS_REFUSED_MISSING_FIELD, INTERLOCK_BLOCKING, "netmask");

    s_facts.settings_request.json_valid = false;
    expect(SETTINGS_REFUSED_BAD_JSON, INTERLOCK_BLOCKING, "ugyldig JSON");
    expect(SETTINGS_REFUSED_UNKNOWN_FIELD, INTERLOCK_PER_REQUEST, "ikke målt");
}

static void expect_ip(uint32_t ip, interlock_state_t state, const char *measured_part)
{
    s_facts.settings_request.network.ip = ip;
    expect(SETTINGS_REFUSED_IP, state, measured_part);
}

static void test_settings_ip(void)
{
    receive_valid_settings();
    expect(SETTINGS_REFUSED_IP, INTERLOCK_OK, "nettverk 192.168.50.2, BOOT 5 s 192.168.50.2");
    expect_ip(0xC0A83200, INTERLOCK_BLOCKING, "192.168.50.0 (ugyldig)");    // nettadresse
    expect_ip(0xC0A83201, INTERLOCK_OK, "192.168.50.1");
    expect_ip(0xC0A832FE, INTERLOCK_OK, "192.168.50.254");
    expect_ip(0xC0A832FF, INTERLOCK_BLOCKING, "192.168.50.255 (ugyldig)");  // broadcast
    expect_ip(0x00000001, INTERLOCK_BLOCKING, "0.0.0.1 (ugyldig)");
    expect_ip(0x7F000001, INTERLOCK_BLOCKING, "127.0.0.1 (ugyldig)");
    expect_ip(0xDF010101, INTERLOCK_OK, "223.1.1.1");
    expect_ip(0xE0010101, INTERLOCK_BLOCKING, "224.1.1.1 (ugyldig)");       // multicast

    receive_valid_settings();
    s_facts.settings_request.recovery.ip = 0xC0A832FF;
    expect(SETTINGS_REFUSED_IP, INTERLOCK_BLOCKING, "nettverk 192.168.50.2, BOOT 5 s 192.168.50.255 (ugyldig)");
}

static void expect_netmask(uint32_t netmask, interlock_state_t state, const char *measured_part)
{
    s_facts.settings_request.network.netmask = netmask;
    expect(SETTINGS_REFUSED_NETMASK, state, measured_part);
}

static void test_settings_netmask(void)
{
    receive_valid_settings();
    expect(SETTINGS_REFUSED_NETMASK, INTERLOCK_OK, "255.255.255.0");
    expect_netmask(0xFFFFFFFC, INTERLOCK_OK, "255.255.255.252");                    // /30
    expect_netmask(0xFFFFFFFE, INTERLOCK_BLOCKING, "255.255.255.254 (ugyldig)");    // /31
    expect_netmask(0xFFFFFFFF, INTERLOCK_BLOCKING, "255.255.255.255 (ugyldig)");    // /32
    expect_netmask(0xFFFF00FF, INTERLOCK_BLOCKING, "255.255.0.255 (ugyldig)");      // hull i masken
    expect_netmask(0x80000000, INTERLOCK_OK, "128.0.0.0");                          // /1
    expect_netmask(0x00000000, INTERLOCK_BLOCKING, "0.0.0.0 (ugyldig)");

    receive_valid_settings();
    s_facts.settings_request.recovery.netmask = 0;
    expect(SETTINGS_REFUSED_NETMASK, INTERLOCK_BLOCKING, "BOOT 5 s 0.0.0.0 (ugyldig)");
}

static void test_settings_gateway(void)
{
    receive_valid_settings();
    expect(SETTINGS_REFUSED_GATEWAY, INTERLOCK_OK, "192.168.50.1");
    s_facts.settings_request.network.gateway = VALID_NETWORK.ip;  // samme som kortet
    expect(SETTINGS_REFUSED_GATEWAY, INTERLOCK_BLOCKING, "192.168.50.2 (ugyldig)");
    s_facts.settings_request.network.gateway = 0xC0A83301;        // 192.168.51.1, et annet subnett
    expect(SETTINGS_REFUSED_GATEWAY, INTERLOCK_BLOCKING, "192.168.51.1 (ugyldig)");
    s_facts.settings_request.network.gateway = 0xC0A832FF;        // broadcast
    expect(SETTINGS_REFUSED_GATEWAY, INTERLOCK_BLOCKING, "192.168.50.255 (ugyldig)");

    // En ugyldig maske har sin egen forrigling og skal ikke også gi feil på gatewayen.
    receive_valid_settings();
    s_facts.settings_request.network.netmask = 0xFFFF00FF;
    expect(SETTINGS_REFUSED_NETMASK, INTERLOCK_BLOCKING, "255.255.0.255 (ugyldig)");
    expect(SETTINGS_REFUSED_IP, INTERLOCK_OK, "192.168.50.2");
    expect(SETTINGS_REFUSED_GATEWAY, INTERLOCK_OK, "192.168.50.1");
}

static void test_settings_username_and_password(void)
{
    receive_valid_settings();
    settings_request_facts_t *settings = &s_facts.settings_request;
    settings->username_length = 1;
    expect(SETTINGS_REFUSED_USERNAME, INTERLOCK_OK, "1 tegn, uten kolon");
    settings->username_length = 0;
    expect(SETTINGS_REFUSED_USERNAME, INTERLOCK_BLOCKING, "0 tegn");
    settings->username_length = USERNAME_MAX_LENGTH;
    expect(SETTINGS_REFUSED_USERNAME, INTERLOCK_OK, "32 tegn");
    expect_requirement(SETTINGS_REFUSED_USERNAME, SENSOR_NONE, "1 til 32 tegn", "USERNAME_MAX_LENGTH");
    settings->username_length = USERNAME_MAX_LENGTH + 1;
    expect(SETTINGS_REFUSED_USERNAME, INTERLOCK_BLOCKING, "33 tegn");
    settings->username_length = 5;
    settings->username_has_colon = true;
    expect(SETTINGS_REFUSED_USERNAME, INTERLOCK_BLOCKING, "med kolon");

    // Et tomt felt beholder det gamle passordet, så det er ikke noe å kontrollere.
    expect(SETTINGS_REFUSED_PASSWORD_LONG, INTERLOCK_PER_REQUEST, "ikke målt");
    settings->password_changed = true;
    settings->password_length = 1;
    expect(SETTINGS_REFUSED_PASSWORD_LONG, INTERLOCK_OK, "1 tegn");
    settings->password_length = PASSWORD_MAX_LENGTH;
    expect(SETTINGS_REFUSED_PASSWORD_LONG, INTERLOCK_OK, "64 tegn");
    settings->password_length = PASSWORD_MAX_LENGTH + 1;
    expect(SETTINGS_REFUSED_PASSWORD_LONG, INTERLOCK_BLOCKING, "65 tegn");

    expect(SETTINGS_REFUSED_LOGIN_CHARACTERS, INTERLOCK_OK, "alle tegn støttes");
    settings->login_has_unsupported_character = true;
    expect(SETTINGS_REFUSED_LOGIN_CHARACTERS, INTERLOCK_BLOCKING, "ikke støttes");
}

// ---- Lesing av JSON fra websiden ----

static const char VALID_SETTINGS_JSON[] =
    "{\"network_ip\":\"10.0.0.5\",\"network_netmask\":\"255.255.0.0\",\"network_gateway\":\"10.0.0.1\","
    "\"recovery_ip\":\"192.168.50.3\",\"recovery_netmask\":\"255.255.255.0\","
    "\"recovery_gateway\":\"192.168.50.1\",\"username\":\"drift\",\"password\":\"\"}";

static remote_io_settings_t s_parsed;

// Leser VALID_SETTINGS_JSON, der old_text er byttet ut med new_text.
static void parse_settings_with(const char *old_text, const char *new_text)
{
    static char s_json[512];
    const char *start = strstr(VALID_SETTINGS_JSON, old_text);
    TEST_ASSERT_NOT_NULL_MESSAGE(start, old_text);
    snprintf(s_json, sizeof(s_json), "%.*s%s%s", (int)(start - VALID_SETTINGS_JSON), VALID_SETTINGS_JSON, new_text,
             start + strlen(old_text));

    s_parsed = (remote_io_settings_t){
        .network = VALID_NETWORK,
        .recovery = VALID_NETWORK,
        .login = {.username = "admin", .password = "gammelt-passord", .password_is_generated = 1},
    };
    settings_request_parse(s_json, &s_facts.settings_request, &s_parsed);
}

static void test_settings_parse_valid(void)
{
    parse_settings_with("drift", "drift");
    TEST_ASSERT_FALSE(interlocks_any_blocking(GROUP_SETTINGS, &s_facts));
    TEST_ASSERT_EQUAL_HEX32(0x0A000005, s_parsed.network.ip);
    TEST_ASSERT_EQUAL_HEX32(0xFFFF0000, s_parsed.network.netmask);
    TEST_ASSERT_EQUAL_HEX32(0x0A000001, s_parsed.network.gateway);
    TEST_ASSERT_EQUAL_HEX32(0xC0A83203, s_parsed.recovery.ip);
    TEST_ASSERT_EQUAL_STRING("drift", s_parsed.login.username);

    // Et tomt passord beholder det gamle.
    TEST_ASSERT_EQUAL_STRING("gammelt-passord", s_parsed.login.password);
    TEST_ASSERT_EQUAL(1, s_parsed.login.password_is_generated);
}

static void test_settings_parse_new_password(void)
{
    parse_settings_with("\"password\":\"\"", "\"password\":\"nytt-passord\"");
    TEST_ASSERT_FALSE(interlocks_any_blocking(GROUP_SETTINGS, &s_facts));
    TEST_ASSERT_EQUAL_STRING("nytt-passord", s_parsed.login.password);
    TEST_ASSERT_EQUAL(0, s_parsed.login.password_is_generated);

    // Ingen rester av det lengre, gamle passordet skal lagres.
    for (size_t i = strlen("nytt-passord"); i < sizeof(s_parsed.login.password); i++) {
        TEST_ASSERT_EQUAL(0, s_parsed.login.password[i]);
    }
}

static void parse_settings_with_password(const char *password)
{
    char field[128];
    snprintf(field, sizeof(field), "\"password\":\"%s\"", password);
    parse_settings_with("\"password\":\"\"", field);
}

// Utvikleren velger lengden. Bare plassen i NVS og tegn som kan kodes ulikt, begrenser passordet.
static void test_settings_parse_password_limits(void)
{
    parse_settings_with_password("a");
    TEST_ASSERT_FALSE(interlocks_any_blocking(GROUP_SETTINGS, &s_facts));
    TEST_ASSERT_EQUAL_STRING("a", s_parsed.login.password);

    char password[PASSWORD_MAX_LENGTH + 2] = {0};
    memset(password, 'x', PASSWORD_MAX_LENGTH);
    parse_settings_with_password(password);
    TEST_ASSERT_FALSE(interlocks_any_blocking(GROUP_SETTINGS, &s_facts));
    TEST_ASSERT_EQUAL_STRING(password, s_parsed.login.password);

    password[PASSWORD_MAX_LENGTH] = 'x';
    parse_settings_with_password(password);
    expect(SETTINGS_REFUSED_PASSWORD_LONG, INTERLOCK_BLOCKING, "65 tegn");

    const char *const unsupported[] = {"æ", "ø", "å"};
    for (size_t i = 0; i < sizeof(unsupported) / sizeof(unsupported[0]); i++) {
        parse_settings_with_password(unsupported[i]);
        expect(SETTINGS_REFUSED_LOGIN_CHARACTERS, INTERLOCK_BLOCKING, "ikke støttes");
    }
}

static void test_settings_parse_rejects_bad_input(void)
{
    parse_settings_with("{", "");
    expect(SETTINGS_REFUSED_BAD_JSON, INTERLOCK_BLOCKING, "ugyldig JSON");
    parse_settings_with("}", "} mer");
    expect(SETTINGS_REFUSED_BAD_JSON, INTERLOCK_BLOCKING, "ugyldig JSON");

    parse_settings_with("{", "{\"nettverk\":\"\",");
    expect(SETTINGS_REFUSED_UNKNOWN_FIELD, INTERLOCK_BLOCKING, "nettverk");

    // Et felt som mangler eller ikke er tekst, skal ikke også gi feil på verdiene.
    parse_settings_with("\"username\":\"drift\",", "");
    expect(SETTINGS_REFUSED_MISSING_FIELD, INTERLOCK_BLOCKING, "username");
    expect(SETTINGS_REFUSED_USERNAME, INTERLOCK_PER_REQUEST, "ikke målt");
    parse_settings_with("\"drift\"", "123");
    expect(SETTINGS_REFUSED_MISSING_FIELD, INTERLOCK_BLOCKING, "username");

    parse_settings_with("drift", "dr:ift");
    expect(SETTINGS_REFUSED_USERNAME, INTERLOCK_BLOCKING, "med kolon");
    parse_settings_with("drift", "kjøkken");
    expect(SETTINGS_REFUSED_LOGIN_CHARACTERS, INTERLOCK_BLOCKING, "ikke støttes");
}

// Adresser som ESP-IDF godtar, men som kan bety noe annet enn det brukeren tror.
static void test_settings_parse_rejects_ambiguous_addresses(void)
{
    const char *const addresses[] = {"10.0.5", "10.0.0.05", "012.0.0.5", "0x0A.0.0.5", "10.0.0.256", "10.0.0.5 ",
                                     " 10.0.0.5", "10.0.0.5.6", "255.255.255.255", "", "abc"};
    for (size_t i = 0; i < sizeof(addresses) / sizeof(addresses[0]); i++) {
        parse_settings_with("10.0.0.5", addresses[i]);
        interlock_result_t result = interlocks_evaluate(SETTINGS_REFUSED_IP, SENSOR_NONE, &s_facts);
        TEST_ASSERT_EQUAL_MESSAGE(INTERLOCK_BLOCKING, result.state, addresses[i]);
    }
}

// Gjelder bare om kortet kan kommunisere med sensoren. Feltet og grensen er bare eksempler.
static void test_settings_sensor(void)
{
    receive_valid_settings();
    expect_sensor(SETTINGS_REFUSED_SENSOR, SENSOR_OXYNOR, INTERLOCK_OK, "alle felt er gyldige");
    s_facts.settings_request.sensor_errors[SENSOR_OXYNOR] = (sensor_setting_error_t){
        .field = "slave_address", .value = 250, .min = 1, .max = 247, .limit_name = "EKSEMPEL_GRENSE",
    };
    expect_sensor(SETTINGS_REFUSED_SENSOR, SENSOR_OXYNOR, INTERLOCK_BLOCKING, "slave_address = 250");
    expect_requirement(SETTINGS_REFUSED_SENSOR, SENSOR_OXYNOR, "1 til 247", "remote_io_limits.h: EKSEMPEL_GRENSE");
    expect_sensor(SETTINGS_REFUSED_SENSOR, SENSOR_IO_CH1, INTERLOCK_OK, "alle felt er gyldige");
}

static void test_settings_calls(void)
{
    expect_call(SETTINGS_REFUSED_SAVE_FAILED, &s_facts.settings_request.save, INTERLOCK_PER_REQUEST);
    expect_call(SETTINGS_LOAD_FAILED, &s_facts.device.settings_load, INTERLOCK_INACTIVE);
}

static void test_boot_button(void)
{
    expect(BOOT_RELEASED_TOO_EARLY, INTERLOCK_PER_REQUEST, "ikke målt");
    expect(BOOT_RECOVERY_IP_INVALID, INTERLOCK_PER_REQUEST, "ikke målt");

    boot_button_facts_t *boot = &s_facts.boot_button;
    boot->released = true;
    boot->held_ms = BOOT_RECOVERY_HOLD_MS - 1;
    expect(BOOT_RELEASED_TOO_EARLY, INTERLOCK_BLOCKING, "4999 ms");
    expect(BOOT_RECOVERY_IP_INVALID, INTERLOCK_PER_REQUEST, "ikke målt");
    boot->held_ms = BOOT_RECOVERY_HOLD_MS;
    expect(BOOT_RELEASED_TOO_EARLY, INTERLOCK_OK, "5000 ms");
    expect(BOOT_RECOVERY_IP_INVALID, INTERLOCK_BLOCKING, "mangler");
    boot->held_ms = BOOT_RECOVERY_HOLD_MS + 1;
    expect(BOOT_RELEASED_TOO_EARLY, INTERLOCK_OK, "5001 ms");

    boot->recovery_ip = RECOVERY_IP_INVALID;
    boot->held_ms = BOOT_FACTORY_HOLD_MS - 1;
    expect(BOOT_RECOVERY_IP_INVALID, INTERLOCK_BLOCKING, "kan ikke leses");
    boot->held_ms = BOOT_FACTORY_HOLD_MS;  // 15 s bruker fabrikk-IP, ikke recov_v1
    expect(BOOT_RECOVERY_IP_INVALID, INTERLOCK_PER_REQUEST, "ikke målt");

    boot->held_ms = BOOT_RECOVERY_HOLD_MS;
    boot->recovery_ip = RECOVERY_IP_VALID;
    expect(BOOT_RECOVERY_IP_INVALID, INTERLOCK_OK, "lest uten feil");

    expect_call(BOOT_SAVE_FAILED, &boot->save, INTERLOCK_PER_REQUEST);
}

// =============================================================================
// HTTP og ack
// =============================================================================

static void test_http_auth_and_csrf(void)
{
    expect(HTTP_AUTH_FAILED, INTERLOCK_PER_REQUEST, "ikke målt");
    expect(HTTP_CSRF_HEADER_MISSING, INTERLOCK_PER_REQUEST, "ikke målt");

    http_request_facts_t *http = &s_facts.http_request;
    http->received = true;
    expect(HTTP_AUTH_FAILED, INTERLOCK_BLOCKING, "mangler");
    http->auth = AUTH_INVALID;
    expect(HTTP_AUTH_FAILED, INTERLOCK_BLOCKING, "ugyldig");
    http->auth = AUTH_VALID;
    expect(HTTP_AUTH_FAILED, INTERLOCK_OK, "gyldig");

    expect(HTTP_CSRF_HEADER_MISSING, INTERLOCK_PER_REQUEST, "ikke målt");  // GET trenger ikke headeren
    http->is_post = true;
    expect(HTTP_CSRF_HEADER_MISSING, INTERLOCK_BLOCKING, "mangler");
    http->has_csrf_header = true;
    expect(HTTP_CSRF_HEADER_MISSING, INTERLOCK_OK, "riktig header");
}

static void test_http_errors(void)
{
    const struct {
        interlock_id_t id;
        int status;
    } errors[] = {
        {HTTP_BAD_REQUEST, 400},        {HTTP_NOT_FOUND, 404},
        {HTTP_METHOD_NOT_ALLOWED, 405}, {HTTP_TIMEOUT, 408},
        {HTTP_LENGTH_REQUIRED, 411},    {HTTP_CONTENT_TOO_LARGE, 413},
        {HTTP_URI_TOO_LONG, 414},       {HTTP_HEADERS_TOO_LARGE, 431},
        {HTTP_INTERNAL_ERROR, 500},     {HTTP_NOT_IMPLEMENTED, 501},
        {HTTP_VERSION_NOT_SUPPORTED, 505},
    };

    http_request_facts_t *http = &s_facts.http_request;
    for (size_t i = 0; i < sizeof(errors) / sizeof(errors[0]); i++) {
        *http = (http_request_facts_t){0};
        expect(errors[i].id, INTERLOCK_PER_REQUEST, "ikke målt");
        http->received = true;
        expect(errors[i].id, INTERLOCK_OK, "ikke denne feilen");
        http->error_status = errors[i].status;
        expect(errors[i].id, INTERLOCK_BLOCKING, "ikke målt");
        http->detail = "GET /feil\nfalsk logglinje";
        expect(errors[i].id, INTERLOCK_BLOCKING, "GET /feil?falsk logglinje");
    }
}

static void expect_ack(const char *ack, interlock_state_t format, interlock_state_t boot, interlock_state_t sent)
{
    s_facts.ack_request.received_ack = ack;
    expect(ACK_REJECTED_BAD_FORMAT, format, "");
    expect(ACK_REJECTED_OLD_BOOT, boot, "");
    expect(ACK_REJECTED_NOT_SENT, sent, "");
}

static void test_ack(void)
{
    const interlock_state_t ok = INTERLOCK_OK;
    const interlock_state_t stop = INTERLOCK_BLOCKING;
    const interlock_state_t skip = INTERLOCK_PER_REQUEST;

    s_facts.ack_request.boot_id = "8f31c2a4";
    s_facts.ack_request.any_sent = true;
    s_facts.ack_request.highest_sent_seq = 17;

    expect_ack(NULL, skip, skip, skip);
    expect_ack("none", ok, skip, skip);
    expect_ack("8f31c2a4-0", ok, ok, ok);
    expect_ack("8f31c2a4-16", ok, ok, ok);
    expect_ack("8f31c2a4-17", ok, ok, ok);
    expect_ack("8f31c2a4-18", ok, ok, stop);
    expect_requirement(ACK_REJECTED_NOT_SENT, SENSOR_NONE, "maks 17", "ACK_REJECTED_NOT_SENT");
    expect_ack("11111111-17", ok, stop, skip);
    expect_requirement(ACK_REJECTED_OLD_BOOT, SENSOR_NONE, "8f31c2a4", "ACK_REJECTED_OLD_BOOT");

    const char *const bad_formats[] = {"", "NONE", "8f31c2a4", "8f31c2a4-", "8F31C2A4-17", "8f31c2a-17",
                                       "8f31c2a44-17", "8f31c2a4--1", "8f31c2a4-+1", "8f31c2a4- 1", "8f31c2a4-17x",
                                       "8f31c2a4-4294967296", "8f31c2a4-00000000001"};
    for (size_t i = 0; i < sizeof(bad_formats) / sizeof(bad_formats[0]); i++) {
        expect_ack(bad_formats[i], stop, skip, skip);
    }
    expect_ack("8f31c2a4-4294967295", ok, ok, stop);  // Største gyldige tall

    s_facts.ack_request.any_sent = false;
    s_facts.ack_request.highest_sent_seq = 0;
    expect_ack("8f31c2a4-0", ok, ok, stop);
    s_facts.ack_request.boot_id = NULL;
    expect_ack("8f31c2a4-0", ok, stop, skip);
}

// =============================================================================
// Målinger, oppstart og drift
// =============================================================================

static void test_sensor_reading(void)
{
    sensor_facts_t *sensor = &s_facts.sensors[SENSOR_OXYNOR];
    expect_sensor(SENSOR_NOT_READY, SENSOR_OXYNOR, INTERLOCK_OK, "100 leseforsøk");
    expect_sensor(SENSOR_READ_FAILED, SENSOR_OXYNOR, INTERLOCK_OK, "gyldig svar");

    sensor->last_read_ok = false;
    expect_sensor(SENSOR_READ_FAILED, SENSOR_OXYNOR, INTERLOCK_BLOCKING, "ikke målt");
    sensor->last_read_error = "timeout";
    expect_sensor(SENSOR_READ_FAILED, SENSOR_OXYNOR, INTERLOCK_BLOCKING, "timeout");

    sensor->read_count = 0;
    expect_sensor(SENSOR_NOT_READY, SENSOR_OXYNOR, INTERLOCK_BLOCKING, "0 leseforsøk");
    expect_sensor(SENSOR_READ_FAILED, SENSOR_OXYNOR, INTERLOCK_INACTIVE, "ikke lest");
    expect_sensor(SENSOR_STALE, SENSOR_OXYNOR, INTERLOCK_INACTIVE, "ikke lest");

    sensor->in_use = false;
    expect_sensor(SENSOR_NOT_READY, SENSOR_OXYNOR, INTERLOCK_INACTIVE, "ikke i bruk");
    expect_sensor(SENSOR_READ_FAILED, SENSOR_OXYNOR, INTERLOCK_INACTIVE, "ikke i bruk");
    expect_sensor(SENSOR_STALE, SENSOR_OXYNOR, INTERLOCK_INACTIVE, "ikke i bruk");
}

static void test_sensor_stale(void)
{
    sensor_facts_t *sensor = &s_facts.sensors[SENSOR_OXYNOR];
    uint32_t max_age_ms = SENSOR_STALE_INTERVALS * sensor->read_interval_ms;
    sensor->last_read_age_ms = max_age_ms - 1;
    expect_sensor(SENSOR_STALE, SENSOR_OXYNOR, INTERLOCK_OK, "2999 ms");
    sensor->last_read_age_ms = max_age_ms;
    expect_sensor(SENSOR_STALE, SENSOR_OXYNOR, INTERLOCK_OK, "3000 ms");
    sensor->last_read_age_ms = max_age_ms + 1;
    expect_sensor(SENSOR_STALE, SENSOR_OXYNOR, INTERLOCK_BLOCKING, "3001 ms (leseintervall 1000 ms)");
}

static void test_device(void)
{
    expect(DEVICE_START_FAILED, INTERLOCK_OK, "ingen startfeil");
    s_facts.device.failed_part = "W5500";
    s_facts.device.failed_error = ESP_ERR_INVALID_VERSION;
    expect(DEVICE_START_FAILED, INTERLOCK_BLOCKING, "W5500: ESP_ERR_INVALID_VERSION");

    expect_call(SELF_TEST_FAILED, &s_facts.device.last_self_test, INTERLOCK_INACTIVE);
    expect_call(PING_NO_REPLY, &s_facts.network.last_ping, INTERLOCK_INACTIVE);
}

// =============================================================================
// Rapportering
// =============================================================================

static const char *json_text(const cJSON *object, const char *name)
{
    const char *text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(object, name));
    return text != NULL ? text : "(mangler)";
}

static void test_report_includes_all_reasons(void)
{
    start_trial();
    s_facts.gateway.ack_age = age(94);

    cJSON *response = interlock_create_error("OTA ble ikke startet");
    TEST_ASSERT_NOT_NULL(response);
    cJSON *reasons = cJSON_GetObjectItemCaseSensitive(response, "reasons");
    bool is_blocked = interlock_report_group(GROUP_OTA_START, &s_facts, reasons);

    TEST_ASSERT_TRUE(is_blocked);
    TEST_ASSERT_EQUAL_STRING("OTA ble ikke startet", json_text(response, "error"));
    TEST_ASSERT_EQUAL(2, cJSON_GetArraySize(reasons));

    TEST_ASSERT_EQUAL_STRING("OTA_REFUSED_TRIAL_ACTIVE", json_text(cJSON_GetArrayItem(reasons, 0), "code"));
    TEST_ASSERT_TRUE(cJSON_IsFalse(cJSON_GetObjectItem(cJSON_GetArrayItem(reasons, 0), "force_allowed")));

    const cJSON *gateway = cJSON_GetArrayItem(reasons, 1);
    TEST_ASSERT_EQUAL_STRING("OTA_REFUSED_GATEWAY_ACK_OLD", json_text(gateway, "code"));
    TEST_ASSERT_EQUAL_STRING("Ny firmware kan ikke godkjennes uten kontakt med gatewayen.",
                             json_text(gateway, "message"));
    TEST_ASSERT_EQUAL_STRING("94 s", json_text(gateway, "measured"));
    TEST_ASSERT_EQUAL_STRING("maks 60 s", json_text(gateway, "required"));
    TEST_ASSERT_EQUAL_STRING("components/remote_io_rules/include/remote_io_limits.h: GATEWAY_ACK_MAX_AGE_S",
                             json_text(gateway, "defined_in"));
    TEST_ASSERT_TRUE(cJSON_IsTrue(cJSON_GetObjectItem(gateway, "force_allowed")));
    cJSON_Delete(response);
}

static void test_report_includes_every_sensor(void)
{
    s_facts.sensors[SENSOR_OXYNOR].last_read_ok = false;
    s_facts.sensors[SENSOR_IO_CH2].last_read_ok = false;

    cJSON *reasons = cJSON_CreateArray();
    TEST_ASSERT_TRUE(interlock_report_group(GROUP_MEASUREMENT, &s_facts, reasons));
    TEST_ASSERT_EQUAL(2, cJSON_GetArraySize(reasons));
    TEST_ASSERT_EQUAL_STRING("SENSOR_READ_FAILED", json_text(cJSON_GetArrayItem(reasons, 0), "code"));
    TEST_ASSERT_EQUAL_STRING("oxynor", json_text(cJSON_GetArrayItem(reasons, 0), "sensor"));
    TEST_ASSERT_EQUAL_STRING("ads1115_ch2", json_text(cJSON_GetArrayItem(reasons, 1), "sensor"));
    cJSON_Delete(reasons);
}

static void test_report_remembers_last_block(void)
{
    TEST_ASSERT_FALSE(interlock_get_last_block(BOOT_RELEASED_TOO_EARLY).has_blocked);

    s_facts.boot_button = (boot_button_facts_t){.released = true, .held_ms = 5000};
    TEST_ASSERT_FALSE(interlock_report(BOOT_RELEASED_TOO_EARLY, SENSOR_NONE, &s_facts, NULL));
    TEST_ASSERT_FALSE(interlock_get_last_block(BOOT_RELEASED_TOO_EARLY).has_blocked);

    s_facts.boot_button.held_ms = 1234;
    TEST_ASSERT_TRUE(interlock_report(BOOT_RELEASED_TOO_EARLY, SENSOR_NONE, &s_facts, NULL));
    interlock_last_block_t block = interlock_get_last_block(BOOT_RELEASED_TOO_EARLY);
    TEST_ASSERT_TRUE(block.has_blocked);
    TEST_ASSERT_EQUAL_STRING("1234 ms", block.measured);
}

static void test_start_failure_is_reported(void)
{
    interlock_report_start_failure(&s_facts, "watchdog", ESP_ERR_INVALID_STATE);
    expect(DEVICE_START_FAILED, INTERLOCK_BLOCKING, "watchdog: ESP_ERR_INVALID_STATE");
    TEST_ASSERT_EQUAL_STRING("watchdog: ESP_ERR_INVALID_STATE",
                             interlock_get_last_block(DEVICE_START_FAILED).measured);
}

// =============================================================================
// Bevis og beslutning
// =============================================================================

static const char *decision_name(ota_decision_t decision)
{
    switch (decision) {
    case SUSPECT_FIRMWARE:
        return "SUSPECT_FIRMWARE";
    case KEEP_WAITING:
        return "KEEP_WAITING";
    case APPROVE:
        return "APPROVE";
    }
    return "ukjent";
}

static void expect_decision_from(const ota_evidence_t *evidence, ota_decision_t expected, const char *situation)
{
    ota_decision_t decision = ota_decide(evidence);
    if (decision != expected) {
        char message[256];
        snprintf(message, sizeof(message), "%s: ota_decide() ga %s, men skal gi %s", situation,
                 decision_name(decision), decision_name(expected));
        TEST_FAIL_MESSAGE(message);
    }
}

static void expect_decision(ota_decision_t expected, const char *situation)
{
    ota_evidence_t evidence = ota_collect_evidence(&s_facts);
    expect_decision_from(&evidence, expected, situation);
}

static void test_evidence_is_empty_without_trial(void)
{
    const ota_evidence_t empty = {0};
    ota_evidence_t evidence = ota_collect_evidence(&s_facts);
    TEST_ASSERT_EQUAL_MEMORY(&empty, &evidence, sizeof(empty));
    s_facts.firmware.state = FIRMWARE_STATE_UNKNOWN;
    evidence = ota_collect_evidence(&s_facts);
    TEST_ASSERT_EQUAL_MEMORY(&empty, &evidence, sizeof(empty));
}

static void test_evidence_includes_every_deadline_row(void)
{
    int row_count = 0;
    for (int id = 0; id < INTERLOCK_COUNT; id++) {
        if (interlocks_group(id) == GROUP_DEADLINE) {
            row_count++;
        }
    }
    TEST_ASSERT_EQUAL_MESSAGE(5, row_count, "Ny DEADLINE-rad? Oppdater ota_collect_evidence() og denne testen.");
}

static void test_decide_unknown_evidence_is_suspect(void)
{
    const ota_evidence_t unknown = {0};
    expect_decision_from(&unknown, SUSPECT_FIRMWARE, "Alle bevisene mangler");
}

static void test_decide_approves_when_everything_works(void)
{
    start_trial();
    s_facts.firmware.own_side_stable_s = TRIAL_STABLE_S;
    expect_decision(APPROVE, "Alt virker, og egen side har vært i orden i 180 s");
    s_facts.firmware.own_side_stable_s = TRIAL_STABLE_S - 1;
    expect_decision(SUSPECT_FIRMWARE, "Alt virker, men egen side har bare vært i orden i 179 s");
}

// Kravene for godkjenning er ikke oppfylt. Da må alle de fem andre svarene være ja.
static void test_decide_waits_only_when_all_is_explained(void)
{
    const ota_evidence_t all_explained = {
        .approval_requirements_met = false,
        .device_is_stable = true,
        .network_is_explained = true,
        .gateway_is_explained = true,
        .sensors_are_explained = true,
        .contact_is_recent = true,
    };
    expect_decision_from(&all_explained, KEEP_WAITING, "Alt som mangler, er forklart");

    ota_evidence_t evidence = all_explained;
    evidence.device_is_stable = false;
    expect_decision_from(&evidence, SUSPECT_FIRMWARE, "Egen side er ikke stabil");
    evidence = all_explained;
    evidence.network_is_explained = false;
    expect_decision_from(&evidence, SUSPECT_FIRMWARE, "Nettverksfeilen er ikke forklart");
    evidence = all_explained;
    evidence.gateway_is_explained = false;
    expect_decision_from(&evidence, SUSPECT_FIRMWARE, "Gatewayfeilen er ikke forklart");
    evidence = all_explained;
    evidence.sensors_are_explained = false;
    expect_decision_from(&evidence, SUSPECT_FIRMWARE, "Sensorfeilen er ikke forklart");
    evidence = all_explained;
    evidence.contact_is_recent = false;
    expect_decision_from(&evidence, SUSPECT_FIRMWARE, "For lenge uten kontakt");
}

static void test_decide_link_rows(void)
{
    start_trial();
    gateway_has_never_contacted_us();
    s_facts.network.link_up = false;
    s_facts.network.has_ip = false;
    s_facts.network.outside_login_age = NEVER;
    s_facts.network.ping_reply_age = NEVER;
    expect_decision(KEEP_WAITING, "Linken er nede, men W5500 svarer");

    s_facts.uptime_s = TRIAL_NO_CONTACT_MAX_S;
    expect_decision(KEEP_WAITING, "Linken har vært nede i nøyaktig 24 timer");
    s_facts.uptime_s = TRIAL_NO_CONTACT_MAX_S + 1;
    expect_decision(SUSPECT_FIRMWARE, "Linken har vært nede i over 24 timer");

    s_facts.uptime_s = 1000;
    s_facts.network.w5500_responds = false;
    expect_decision(SUSPECT_FIRMWARE, "W5500 svarer ikke");
}

static void test_decide_gateway_rows(void)
{
    start_trial();
    gateway_has_never_contacted_us();
    expect_decision(KEEP_WAITING, "Gatewayen har ikke prøvd, og nettet virker");

    s_facts.network.outside_login_age = NEVER;
    s_facts.network.ping_reply_age = NEVER;
    expect_decision(SUSPECT_FIRMWARE, "Gatewayen har ikke prøvd, og ingenting viser at nettet virker");
    s_facts.gateway.before_ota = BEFORE_OTA_FAILED;
    expect_decision(SUSPECT_FIRMWARE, "Gatewayen var nede før OTA, og ingenting viser at nettet virker");

    s_facts.network.ping_reply_age = age(PING_MAX_AGE_S);
    s_facts.gateway.tried_since_boot = true;
    expect_decision(KEEP_WAITING, "Gatewayen kvitterte ikke før OTA heller, og nettet virker");
    s_facts.gateway.before_ota = BEFORE_OTA_WORKED;
    expect_decision(SUSPECT_FIRMWARE, "Gatewayen kvitterte før OTA, men prøver nå uten å kvittere");
    s_facts.gateway.before_ota = BEFORE_OTA_UNKNOWN;
    expect_decision(SUSPECT_FIRMWARE, "Gatewayen prøver uten å kvittere, og status før OTA er ukjent");

    s_facts.gateway.ack_age = age(GATEWAY_ACK_MAX_AGE_S + 1);
    s_facts.network.ping_reply_age = NEVER;
    expect_decision(KEEP_WAITING, "Gatewayen kvitterte etter oppstart, men ble borte");
}

// Radene for sensorer som kreves: virket før OTA, eller ukjent status.
static void test_decide_required_sensor_rows(void)
{
    start_trial();
    expect_decision(APPROVE, "Sensoren virket før OTA og har en gyldig avlesning");

    sensor_has_never_worked(SENSOR_OXYNOR);
    expect_decision(SUSPECT_FIRMWARE, "Sensoren virket før OTA, men ikke etterpå");
    s_facts.sensors[SENSOR_OXYNOR].before_ota = BEFORE_OTA_UNKNOWN;
    expect_decision(SUSPECT_FIRMWARE, "Sensoren virker ikke, og status før OTA er ukjent");

    s_facts.sensors[SENSOR_OXYNOR].before_ota = BEFORE_OTA_WORKED;
    s_facts.sensors[SENSOR_OXYNOR].valid_reading_age = age(300);
    expect_decision(KEEP_WAITING, "Sensoren falt ut etter en gyldig avlesning");
    s_facts.gateway.complete_ack_received = true;
    expect_decision(APPROVE, "Sensoren falt ut etter at en komplett måling ble kvittert");
}

// Radene for sensorer som ikke kreves: virket ikke før OTA, eller er ikke i bruk.
static void test_decide_exempt_sensor_rows(void)
{
    start_trial();
    use_only_sensor(SENSOR_OXYNOR);
    sensor_has_never_worked(SENSOR_OXYNOR);
    s_facts.sensors[SENSOR_OXYNOR].before_ota = BEFORE_OTA_FAILED;
    s_facts.gateway.complete_ack_received = true;
    expect_decision(APPROVE, "Den eneste sensoren var nede før OTA, og en komplett måling er kvittert");
    s_facts.sensors[SENSOR_OXYNOR].valid_reading_age = age(300);
    expect_decision(APPROVE, "Sensoren var nede før OTA, virket litt og falt ut igjen");
    s_facts.sensors[SENSOR_OXYNOR].valid_reading_age = age(1);
    s_facts.sensors[SENSOR_OXYNOR].last_read_ok = true;
    expect_decision(APPROVE, "Sensoren var nede før OTA, men virker nå");

    setUp();
    start_trial();
    sensor_has_never_worked(SENSOR_OXYNOR);
    s_facts.sensors[SENSOR_OXYNOR].in_use = false;
    s_facts.gateway.complete_ack_received = true;
    expect_decision(APPROVE, "Sensoren er ikke i bruk");
}

static void test_decide_exempt_sensor_does_not_hide_other_errors(void)
{
    start_trial();
    sensor_has_never_worked(SENSOR_OXYNOR);
    s_facts.sensors[SENSOR_OXYNOR].before_ota = BEFORE_OTA_FAILED;
    expect_decision(SUSPECT_FIRMWARE, "Ingen komplett måling er kvittert, og bare en unntatt sensor har feil");

    s_facts.sensors[SENSOR_IO_CH0].last_read_ok = false;
    s_facts.sensors[SENSOR_IO_CH0].valid_reading_age = age(300);
    expect_decision(KEEP_WAITING, "En påkrevd sensor falt også ut etter en gyldig avlesning");

    s_facts.sensors[SENSOR_IO_CH0].valid_reading_age = NEVER;
    expect_decision(SUSPECT_FIRMWARE, "Én sensor var nede før OTA, og en annen virket før, men ikke etterpå");
    s_facts.gateway.complete_ack_received = true;
    expect_decision(SUSPECT_FIRMWARE, "Det samme gjelder selv om en komplett måling er kvittert");
}

static void test_decide_own_side_rows(void)
{
    start_trial();
    s_facts.device.self_test_passed_age = age(SELF_TEST_MAX_AGE_S + 1);
    s_facts.firmware.own_side_stable_s = 0;
    expect_decision(SUSPECT_FIRMWARE, "Selvtesten er for gammel");

    setUp();
    start_trial();
    s_facts.device.failed_part = "webserver";
    s_facts.firmware.own_side_stable_s = 0;
    expect_decision(SUSPECT_FIRMWARE, "Webserveren startet ikke");

    setUp();
    start_trial();
    s_facts.gateway.complete_ack_received = false;
    expect_decision(SUSPECT_FIRMWARE, "Sensorene virker, men ingen komplett måling blir kvittert");
}

// =============================================================================
// Må kjøres sist
// =============================================================================

static void test_every_interlock_is_tested(void)
{
    for (int id = 0; id < INTERLOCK_COUNT; id++) {
        const char *code = interlocks_evaluate(id, interlocks_sensors(id).first, &s_facts).code;
        char message[96];
        snprintf(message, sizeof(message), "%s er ikke testet som OK", code);
        TEST_ASSERT_TRUE_MESSAGE(s_tested_ok[id], message);
        snprintf(message, sizeof(message), "%s er ikke testet som blokkerende", code);
        TEST_ASSERT_TRUE_MESSAGE(s_tested_blocking[id], message);
    }
}

void app_main(void)
{
    vTaskDelay(pdMS_TO_TICKS(1500));  // tid til at PlatformIO rekker å åpne serieporten
    UNITY_BEGIN();

    RUN_TEST(test_table_is_complete);
    RUN_TEST(test_codes_are_unique);
    RUN_TEST(test_every_result_explains_itself);
    RUN_TEST(test_limit_shows_same_number_as_constant);
    RUN_TEST(test_empty_facts_give_strictest_result);
    RUN_TEST(test_invalid_sensor_is_blocked);

    RUN_TEST(test_ota_trial_active);
    RUN_TEST(test_ota_gateway_ack_old);
    RUN_TEST(test_sensor_worked_recently);
    RUN_TEST(test_broken_sensors_do_not_stop_ota);
    RUN_TEST(test_ota_same_as_rolled_back);
    RUN_TEST(test_ota_file_size);
    RUN_TEST(test_ota_bad_header);
    RUN_TEST(test_ota_wrong_project);
    RUN_TEST(test_ota_upload);
    RUN_TEST(test_ota_calls);
    RUN_TEST(test_only_expected_interlocks_can_be_forced);
    RUN_TEST(test_force_needs_all_reasons_to_allow_it);

    RUN_TEST(test_approval_is_inactive_without_trial);
    RUN_TEST(test_approval_network);
    RUN_TEST(test_approval_gateway);
    RUN_TEST(test_approval_sensor);
    RUN_TEST(test_sensor_is_required);
    RUN_TEST(test_approval_device);
    RUN_TEST(test_approval_self_test_and_stable);
    RUN_TEST(test_trial_actions);

    RUN_TEST(test_deadline_network);
    RUN_TEST(test_deadline_network_after_gateway_ack);
    RUN_TEST(test_deadline_gateway);
    RUN_TEST(test_deadline_gateway_without_complete_measurement);
    RUN_TEST(test_deadline_sensor);
    RUN_TEST(test_deadline_no_contact);

    RUN_TEST(test_rollback_deadline);
    RUN_TEST(test_rollback_crash_loop);
    RUN_TEST(test_crash_counting);
    RUN_TEST(test_reset_codes);
    RUN_TEST(test_rollback_unavailable_and_calls);
    RUN_TEST(test_restart_no_contact);

    RUN_TEST(test_settings_are_checked_per_request);
    RUN_TEST(test_settings_trial_and_nvs);
    RUN_TEST(test_settings_json_and_fields);
    RUN_TEST(test_settings_ip);
    RUN_TEST(test_settings_netmask);
    RUN_TEST(test_settings_gateway);
    RUN_TEST(test_settings_username_and_password);
    RUN_TEST(test_settings_parse_valid);
    RUN_TEST(test_settings_parse_new_password);
    RUN_TEST(test_settings_parse_password_limits);
    RUN_TEST(test_settings_parse_rejects_bad_input);
    RUN_TEST(test_settings_parse_rejects_ambiguous_addresses);
    RUN_TEST(test_settings_sensor);
    RUN_TEST(test_settings_calls);
    RUN_TEST(test_boot_button);

    RUN_TEST(test_http_auth_and_csrf);
    RUN_TEST(test_http_errors);
    RUN_TEST(test_ack);

    RUN_TEST(test_sensor_reading);
    RUN_TEST(test_sensor_stale);
    RUN_TEST(test_device);

    RUN_TEST(test_report_includes_all_reasons);
    RUN_TEST(test_report_includes_every_sensor);
    RUN_TEST(test_report_remembers_last_block);
    RUN_TEST(test_start_failure_is_reported);

    RUN_TEST(test_evidence_is_empty_without_trial);
    RUN_TEST(test_evidence_includes_every_deadline_row);

    RUN_TEST(test_decide_unknown_evidence_is_suspect);
    RUN_TEST(test_decide_approves_when_everything_works);
    RUN_TEST(test_decide_waits_only_when_all_is_explained);
    RUN_TEST(test_decide_link_rows);
    RUN_TEST(test_decide_gateway_rows);
    RUN_TEST(test_decide_required_sensor_rows);
    RUN_TEST(test_decide_exempt_sensor_rows);
    RUN_TEST(test_decide_exempt_sensor_does_not_hide_other_errors);
    RUN_TEST(test_decide_own_side_rows);

    RUN_TEST(test_every_interlock_is_tested);
    UNITY_END();
}
