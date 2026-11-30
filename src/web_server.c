#include "web_server.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "lwip/inet.h"
#include "lwip/sockets.h"

#include "facts_snapshot.h"
#include "http_auth.h"
#include "interlocks.h"
#include "measurements.h"
#include "network.h"
#include "ota_info.h"
#include "ota_upload.h"
#include "remote_io_limits.h"
#include "settings.h"
#include "settings_request.h"
#include "status_json.h"

// BESKYTTER MOT: Webserveren bruker alle sockets. Den trenger selv 3 i tillegg til klientene.
// UTEN DETTE:    Selvtest og ping (opptil 3 samtidig) får ingen socket, så firmwaren ikke kan godkjennes.
_Static_assert(CONFIG_LWIP_MAX_SOCKETS >= HTTP_MAX_OPEN_SOCKETS + 3 + 1 + PING_TARGET_COUNT,
               "For fa sockets. Sjekk CONFIG_LWIP_MAX_SOCKETS i sdkconfig.defaults");

#define LOOPBACK_ADDRESS 0x7F000001U  // 127.0.0.1, som bare selvtesten bruker

static const char *TAG = "web_server";

extern const char INDEX_HTML[] asm("_binary_index_html_start");

// Webserveren har bare én task. Derfor kan forespørslene dele disse.
static system_facts_t s_facts;       // Kopi av fakta, pluss fakta om forespørselen
static uint32_t s_client_address;    // I vertens byterekkefølge. 0 hvis den er ukjent.
static char s_query[CONFIG_HTTPD_MAX_URI_LEN + 1];
static char s_ack[64];
static char s_detail[64];
static char s_chunk[4096];

// =============================================================================
// JSON og svar
// =============================================================================

// BESKYTTER MOT: Minnet blir fullt mens cJSON lager et svar. cJSON hopper da over felt.
// UTEN DETTE:    Klienten får et ufullstendig svar som ser riktig ut.
static volatile bool s_json_out_of_memory;

static void *json_malloc(size_t size)
{
    void *memory = malloc(size);
    if (memory == NULL) {
        s_json_out_of_memory = true;
    }
    return memory;
}

static esp_err_t send_text(httpd_req_t *req, const char *status, const char *text)
{
    httpd_resp_set_status(req, status);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, text);
}

static esp_err_t send_json(httpd_req_t *req, const char *status, cJSON *json)
{
    char *text = cJSON_PrintUnformatted(json);
    cJSON_Delete(json);
    if (text == NULL || s_json_out_of_memory) {
        cJSON_free(text);
        s_facts.http_request.error_status = 500;
        s_facts.http_request.detail = "for lite minne til svaret";
        interlock_report(HTTP_INTERNAL_ERROR, SENSOR_NONE, &s_facts, NULL);
        // Ferdig tekst, siden det ikke er nok minne til å lage svaret med cJSON.
        return send_text(req, "500 Internal Server Error",
                         "{\"error\":\"Kortet kunne ikke lage svaret\",\"reasons\":[{"
                         "\"code\":\"HTTP_INTERNAL_ERROR\","
                         "\"message\":\"Det oppstod en feil på kortet, for eksempel for lite minne.\","
                         "\"measured\":\"for lite minne til svaret\",\"required\":\"ingen intern feil (ellers 500)\","
                         "\"defined_in\":\"components/remote_io_rules/interlocks.c: HTTP_INTERNAL_ERROR\","
                         "\"force_allowed\":false}]}");
    }
    esp_err_t error = send_text(req, status, text);
    cJSON_free(text);
    return error;
}

static cJSON *get_reasons(cJSON *response)
{
    return cJSON_GetObjectItemCaseSensitive(response, "reasons");
}

// Svaret når én rad stopper forespørselen.
static esp_err_t send_refusal(httpd_req_t *req, const char *status, const char *error, interlock_id_t id)
{
    cJSON *response = interlock_create_error(error);
    interlock_report(id, SENSOR_NONE, &s_facts, get_reasons(response));
    return send_json(req, status, response);
}

// =============================================================================
// HTTP-feil
// =============================================================================

typedef struct {
    httpd_err_code_t code;
    int status;
    const char *status_text;
    interlock_id_t id;
} http_error_t;

static const http_error_t HTTP_ERRORS[] = {
    {HTTPD_400_BAD_REQUEST, 400, "400 Bad Request", HTTP_BAD_REQUEST},
    {HTTPD_404_NOT_FOUND, 404, "404 Not Found", HTTP_NOT_FOUND},
    {HTTPD_405_METHOD_NOT_ALLOWED, 405, "405 Method Not Allowed", HTTP_METHOD_NOT_ALLOWED},
    {HTTPD_408_REQ_TIMEOUT, 408, "408 Request Timeout", HTTP_TIMEOUT},
    {HTTPD_411_LENGTH_REQUIRED, 411, "411 Length Required", HTTP_LENGTH_REQUIRED},
    {HTTPD_413_CONTENT_TOO_LARGE, 413, "413 Content Too Large", HTTP_CONTENT_TOO_LARGE},
    {HTTPD_414_URI_TOO_LONG, 414, "414 URI Too Long", HTTP_URI_TOO_LONG},
    {HTTPD_431_REQ_HDR_FIELDS_TOO_LARGE, 431, "431 Request Header Fields Too Large", HTTP_HEADERS_TOO_LARGE},
    {HTTPD_500_INTERNAL_SERVER_ERROR, 500, "500 Internal Server Error", HTTP_INTERNAL_ERROR},
    {HTTPD_501_METHOD_NOT_IMPLEMENTED, 501, "501 Not Implemented", HTTP_NOT_IMPLEMENTED},
    {HTTPD_505_VERSION_NOT_SUPPORTED, 505, "505 Version Not Supported", HTTP_VERSION_NOT_SUPPORTED},
};
#define HTTP_ERROR_COUNT (sizeof(HTTP_ERRORS) / sizeof(HTTP_ERRORS[0]))

static const http_error_t *find_http_error(httpd_err_code_t code)
{
    for (size_t i = 0; i < HTTP_ERROR_COUNT; i++) {
        if (HTTP_ERRORS[i].code == code) {
            return &HTTP_ERRORS[i];
        }
    }
    return find_http_error(HTTPD_500_INTERNAL_SERVER_ERROR);
}

static esp_err_t send_http_error(httpd_req_t *req, httpd_err_code_t code, const char *detail)
{
    const http_error_t *error = find_http_error(code);
    s_facts.http_request.received = true;
    s_facts.http_request.error_status = error->status;
    s_facts.http_request.detail = detail;
    return send_refusal(req, error->status_text, "Forespørselen ble avvist", error->id);
}

// Kalles av ESP-IDF før forespørselen når handle_request().
static esp_err_t on_httpd_error(httpd_req_t *req, httpd_err_code_t code)
{
    s_json_out_of_memory = false;
    facts_read(&s_facts);

    // Bare ved 404 og 405 er hele adressen lest. Alt etter "?" utelates, siden det kan være hemmelig.
    bool address_is_read = code == HTTPD_404_NOT_FOUND || code == HTTPD_405_METHOD_NOT_ALLOWED;
    if (!address_is_read) {
        send_http_error(req, code, "forespørselen kunne ikke leses");
        return ESP_FAIL;  // Lukk forbindelsen, siden resten av dataene ikke kan tolkes
    }
    snprintf(s_detail, sizeof(s_detail), "%s %.*s", http_method_str(req->method), (int)strcspn(req->uri, "?"),
             req->uri);
    return send_http_error(req, code, s_detail);
}

// =============================================================================
// Opplysninger om forespørselen
// =============================================================================

// Returnerer 0 hvis adressen er ukjent.
static uint32_t read_client_address(httpd_req_t *req)
{
    struct sockaddr_storage address;
    socklen_t length = sizeof(address);
    if (getpeername(httpd_req_to_sockfd(req), (struct sockaddr *)&address, &length) != 0) {
        return 0;
    }
    if (address.ss_family == AF_INET) {
        return ntohl(((struct sockaddr_in *)&address)->sin_addr.s_addr);
    }
#if CONFIG_LWIP_IPV6
    // Webserveren lytter på IPv6, så en IPv4-klient vises som ::ffff:192.168.50.1.
    if (address.ss_family == AF_INET6) {
        const struct in6_addr *ipv6 = &((struct sockaddr_in6 *)&address)->sin6_addr;
        if (ipv6->un.u32_addr[0] == 0 && ipv6->un.u32_addr[1] == 0 && ipv6->un.u32_addr[2] == htonl(0xFFFF)) {
            return ntohl(ipv6->un.u32_addr[3]);
        }
    }
#endif
    return 0;
}

static bool read_query_value(const char *name, char *value, size_t size)
{
    value[0] = '\0';
    esp_err_t error = httpd_query_key_value(s_query, name, value, size);
    // En kuttet verdi er også oppgitt. For ack gir den feil format.
    return error == ESP_OK || error == ESP_ERR_HTTPD_RESULT_TRUNC;
}

// Nettleseren sender aldri ack, så ack viser at forespørselen kommer fra gatewayen.
static void read_ack(httpd_req_t *req)
{
    if (httpd_req_get_url_query_str(req, s_query, sizeof(s_query)) != ESP_OK) {
        s_query[0] = '\0';
    }
    bool has_ack = read_query_value("ack", s_ack, sizeof(s_ack));
    s_facts.ack_request.received_ack = has_ack ? s_ack : NULL;
}

static bool has_csrf_header(httpd_req_t *req)
{
    char value[4];
    return httpd_req_get_hdr_value_str(req, "X-Remote-IO", value, sizeof(value)) == ESP_OK &&
           strcmp(value, "1") == 0;
}

// I prøvetiden beholdes adressene som ble lagret før OTA.
static void update_ping_target(ping_target_id_t target)
{
    bool keep_saved_address = s_facts.firmware.state == FIRMWARE_ON_TRIAL && network_get_ping_target(target) != 0;
    if (!keep_saved_address && s_client_address != 0) {
        network_set_ping_target(target, s_client_address);
    }
}

// =============================================================================
// GET
// =============================================================================

static esp_err_t handle_index(httpd_req_t *req)
{
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, INDEX_HTML);
}

// En avvist ack stopper ikke målingene. Resultatet vises i ack_result.
static void add_ack_result(cJSON *json)
{
    cJSON *ack_result = cJSON_AddObjectToObject(json, "ack_result");
    cJSON *reasons = cJSON_AddArrayToObject(ack_result, "reasons");
    const char *ack = s_facts.ack_request.received_ack;

    if (ack == NULL) {
        cJSON_AddStringToObject(ack_result, "status", "missing");
        return;
    }
    measurements_get_ack_facts(&s_facts.ack_request);
    if (interlock_report_group(GROUP_ACK, &s_facts, reasons)) {
        cJSON_AddStringToObject(ack_result, "status", "rejected");
        return;
    }
    if (strcmp(ack, "none") == 0) {
        cJSON_AddStringToObject(ack_result, "status", "none");
        return;
    }
    // Forriglingene har kontrollert formatet, så det er alltid et gyldig nummer etter bindestreken.
    measurements_accept_ack(strtoul(strchr(ack, '-') + 1, NULL, 10));
    cJSON_AddStringToObject(ack_result, "status", "accepted");
}

static esp_err_t handle_measurements(httpd_req_t *req)
{
    cJSON *json = cJSON_CreateObject();
    add_ack_result(json);  // Før take_seq(), så ack bare kan gjelde et tidligere svar

    char next_ack[24];
    snprintf(next_ack, sizeof(next_ack), "%s-%lu", measurements_boot_id(), (unsigned long)measurements_take_seq());
    cJSON_AddStringToObject(json, "boot_id", measurements_boot_id());
    cJSON_AddStringToObject(json, "ack", next_ack);
    cJSON_AddNumberToObject(json, "uptime_ms", esp_timer_get_time() / 1000);
    status_json_add_firmware(json, &s_facts);
    cJSON_AddObjectToObject(json, "sensors");  // Tom til sensorene legges til
    return send_json(req, "200 OK", json);
}

static esp_err_t handle_status(httpd_req_t *req)
{
    return send_json(req, "200 OK", status_json_create(&s_facts));
}

static cJSON *create_interlock_row(interlock_id_t id, sensor_id_t sensor)
{
    interlock_result_t result = interlocks_evaluate(id, sensor, &s_facts);
    cJSON *row = interlock_result_to_json(&result);
    cJSON_AddStringToObject(row, "state", interlock_state_name(result.state));
    cJSON_AddStringToObject(row, "checks", result.checks);

    interlock_last_block_t last_block = interlock_get_last_block(id);
    if (!last_block.has_blocked || last_block.sensor != result.sensor) {
        cJSON_AddNullToObject(row, "last_block");
        return row;
    }
    cJSON *last = cJSON_AddObjectToObject(row, "last_block");
    cJSON_AddNumberToObject(last, "age_ms", esp_timer_get_time() / 1000 - last_block.uptime_ms);
    cJSON_AddStringToObject(last, "measured", last_block.measured);
    return row;
}

// Samler korte tekster i større biter, siden mange små TCP-pakker er trege.
static esp_err_t add_to_chunk(httpd_req_t *req, size_t *length, const char *text)
{
    size_t text_length = strlen(text);
    if (*length + text_length > sizeof(s_chunk)) {
        esp_err_t error = httpd_resp_send_chunk(req, s_chunk, *length);
        if (error != ESP_OK) {
            return error;
        }
        *length = 0;
    }
    if (text_length > sizeof(s_chunk)) {
        return ESP_ERR_INVALID_SIZE;
    }
    memcpy(s_chunk + *length, text, text_length);
    *length += text_length;
    return ESP_OK;
}

static esp_err_t add_row_to_chunk(httpd_req_t *req, size_t *length, interlock_id_t id, sensor_id_t sensor)
{
    cJSON *row = create_interlock_row(id, sensor);
    char *text = cJSON_PrintUnformatted(row);
    cJSON_Delete(row);

    esp_err_t error = text != NULL && !s_json_out_of_memory ? ESP_OK : ESP_ERR_NO_MEM;
    bool is_first_row = id == 0 && sensor <= 0;
    if (error == ESP_OK) {
        error = add_to_chunk(req, length, is_first_row ? "" : ",");
    }
    if (error == ESP_OK) {
        error = add_to_chunk(req, length, text);
    }
    cJSON_free(text);
    return error;
}

// Alle radene samlet ville brukt for mye minne. Derfor lages og sendes de etter tur.
// BESKYTTER MOT: En feil etter at svaret er påbegynt. Da kan ikke HTTP-statusen endres.
// UTEN DETTE:    Klienten får en ufullstendig liste som ser riktig ut. Ved feil lukkes forbindelsen i stedet.
static esp_err_t handle_interlocks(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    size_t length = 0;
    esp_err_t error = add_to_chunk(req, &length, "{\"interlocks\":[");
    for (int id = 0; id < INTERLOCK_COUNT && error == ESP_OK; id++) {
        sensor_range_t sensors = interlocks_sensors(id);
        for (int sensor = sensors.first; sensor <= (int)sensors.last && error == ESP_OK; sensor++) {
            error = add_row_to_chunk(req, &length, id, sensor);
        }
    }
    if (error == ESP_OK) {
        error = add_to_chunk(req, &length, "]}");
    }
    if (error == ESP_OK) {
        error = httpd_resp_send_chunk(req, s_chunk, length);
    }
    if (error == ESP_OK) {
        return httpd_resp_send_chunk(req, NULL, 0);  // Viser at hele svaret er sendt
    }
    s_facts.http_request.error_status = 500;
    s_facts.http_request.detail = esp_err_to_name(error);
    interlock_report(HTTP_INTERNAL_ERROR, SENSOR_NONE, &s_facts, NULL);
    return ESP_FAIL;
}

static esp_err_t handle_settings_get(httpd_req_t *req)
{
    const remote_io_settings_t *settings = settings_get();
    cJSON *json = cJSON_CreateObject();
    status_json_add_network(json, "network", &settings->network);
    status_json_add_network(json, "recovery", &settings->recovery);
    cJSON_AddStringToObject(json, "username", settings->login.username);
    cJSON_AddBoolToObject(json, "password_is_generated", settings->login.password_is_generated);
    return send_json(req, "200 OK", json);
}

// =============================================================================
// POST
// =============================================================================

// Svaret er sendt. Vent litt, så det rekker fram før omstarten.
static void restart_after_response(const char *reason)
{
    ESP_LOGW(TAG, "Starter på nytt: %s", reason);
    vTaskDelay(pdMS_TO_TICKS(RESTART_DELAY_MS));
    esp_restart();
}

// Leser hele innholdet. Returnerer false hvis det feilet, og da er svaret allerede sendt.
static bool read_settings_body(httpd_req_t *req, char body[SETTINGS_BODY_MAX_BYTES + 1], esp_err_t *send_result)
{
    if (req->content_len > SETTINGS_BODY_MAX_BYTES) {
        snprintf(s_detail, sizeof(s_detail), "%u B", (unsigned)req->content_len);
        *send_result = send_http_error(req, HTTPD_413_CONTENT_TOO_LARGE, s_detail);
        return false;
    }
    size_t length = 0;
    while (length < req->content_len) {
        int received = httpd_req_recv(req, body + length, req->content_len - length);
        // BESKYTTER MOT: Klienten stopper før hele innholdet er sendt.
        // UTEN DETTE:    Bare en del av innstillingene blir lest.
        if (received <= 0) {
            snprintf(s_detail, sizeof(s_detail), "%u av %u B", (unsigned)length, (unsigned)req->content_len);
            send_http_error(req, HTTPD_408_REQ_TIMEOUT, s_detail);
            *send_result = ESP_FAIL;
            return false;
        }
        length += received;
    }
    body[length] = '\0';

    // BESKYTTER MOT: En null-byte i innholdet. JSON-tolkeren stopper der.
    // UTEN DETTE:    Det som kommer etter, blir ignorert uten feilmelding.
    if (strlen(body) != length) {
        *send_result = send_http_error(req, HTTPD_400_BAD_REQUEST, "innholdet har en null-byte");
        return false;
    }
    return true;
}

static esp_err_t handle_settings_post(httpd_req_t *req)
{
    static char s_body[SETTINGS_BODY_MAX_BYTES + 1];
    esp_err_t send_result = ESP_OK;
    if (!read_settings_body(req, s_body, &send_result)) {
        memset(s_body, 0, sizeof(s_body));
        return send_result;
    }

    remote_io_settings_t new_settings = *settings_get();
    settings_request_parse(s_body, &s_facts.settings_request, &new_settings);
    memset(s_body, 0, sizeof(s_body));  // Innholdet kan ha et passord

    cJSON *refusal = interlock_create_error("Innstillingene ble ikke lagret");
    if (interlock_report_group(GROUP_SETTINGS, &s_facts, get_reasons(refusal))) {
        return send_json(req, "409 Conflict", refusal);
    }
    cJSON_Delete(refusal);

    esp_err_t save_error = settings_save(&new_settings);
    s_facts.settings_request.save = (call_result_t){.attempted = true, .error = save_error};
    if (save_error != ESP_OK) {
        return send_refusal(req, "500 Internal Server Error", "Innstillingene ble ikke lagret",
                            SETTINGS_REFUSED_SAVE_FAILED);
    }

    char new_ip[16];
    address_as_text(new_ip, new_settings.network.ip);
    cJSON *json = cJSON_CreateObject();
    cJSON_AddStringToObject(json, "result", "Innstillingene er lagret. Kortet starter på nytt.");
    cJSON_AddStringToObject(json, "network_ip", new_ip);
    send_json(req, "200 OK", json);
    restart_after_response("nye innstillinger");
    return ESP_OK;
}

static esp_err_t handle_ota(httpd_req_t *req)
{
    char force[4];
    bool use_force = read_query_value("force", force, sizeof(force)) && strcmp(force, "1") == 0;
    const ota_addresses_t addresses = {
        .gateway_pc = network_get_ping_target(PING_GATEWAY_PC),
        .uploader = s_client_address,
    };

    cJSON *refusal = interlock_create_error("OTA ble ikke startet");
    ota_upload_result_t result = ota_upload_run(req, &s_facts, use_force, &addresses, get_reasons(refusal));
    if (result != OTA_UPLOAD_READY) {
        esp_err_t send_result = send_json(req, "409 Conflict", refusal);
        return result == OTA_UPLOAD_CONNECTION_LOST ? ESP_FAIL : send_result;
    }
    cJSON_Delete(refusal);

    char elf_sha256[65];
    for (int i = 0; i < 32; i++) {
        snprintf(&elf_sha256[i * 2], 3, "%02x", s_facts.ota_request.elf_sha256[i]);
    }
    cJSON *json = cJSON_CreateObject();
    cJSON_AddStringToObject(json, "result", "Ny firmware er klar. Kortet starter på nytt.");
    cJSON_AddStringToObject(json, "elf_sha256", elf_sha256);
    send_json(req, "200 OK", json);
    restart_after_response("ny firmware");
    return ESP_OK;
}

static esp_err_t handle_rollback(httpd_req_t *req)
{
    // Kontroller på nytt, siden en opplasting kan ha overskrevet forrige firmware.
    s_facts.firmware.rollback_requested = true;
    s_facts.firmware.rollback_possible = esp_ota_check_rollback_is_possible();
    if (interlock_is_blocking(ROLLBACK_UNAVAILABLE, &s_facts)) {
        return send_refusal(req, "409 Conflict", "Rollback ble ikke startet", ROLLBACK_UNAVAILABLE);
    }

    // BESKYTTER MOT: Årsaken kan ikke lagres.
    // UTEN DETTE:    En feil i NVS kan hindre en nødvendig rollback. Derfor fortsetter den.
    esp_err_t reason_error = ota_info_save_rollback_reason("ROLLBACK_MANUAL", NULL);
    s_facts.firmware.rollback_reason_save = (call_result_t){.attempted = true, .error = reason_error};
    interlock_report(ROLLBACK_REASON_SAVE_FAILED, SENSOR_NONE, &s_facts, NULL);

    // BESKYTTER MOT: Rollbacken feiler etter at årsaken er lagret.
    // UTEN DETTE:    Årsaken kan senere bli vist for en annen rollback.
    esp_err_t rollback_error = esp_ota_mark_app_invalid_rollback();
    s_facts.firmware.rollback_save = (call_result_t){.attempted = true, .error = rollback_error};
    if (rollback_error != ESP_OK) {
        ota_info_clear_rollback_reason();
        return send_refusal(req, "500 Internal Server Error", "Rollback ble ikke startet", ROLLBACK_SAVE_FAILED);
    }

    cJSON *json = cJSON_CreateObject();
    cJSON_AddStringToObject(json, "result", "Kortet starter på nytt med forrige firmware.");
    send_json(req, "200 OK", json);
    restart_after_response("manuell rollback");
    return ESP_OK;
}

// =============================================================================
// Felles inngang for alle endepunktene
// =============================================================================

typedef struct {
    const char *uri;
    httpd_method_t method;
    esp_err_t (*handle)(httpd_req_t *req);
} endpoint_t;

static const endpoint_t ENDPOINTS[] = {
    {"/", HTTP_GET, handle_index},
    {"/api/v1/measurements", HTTP_GET, handle_measurements},
    {"/api/v1/interlocks", HTTP_GET, handle_interlocks},
    {"/api/v1/status", HTTP_GET, handle_status},
    {"/api/v1/settings", HTTP_GET, handle_settings_get},
    {"/api/v1/settings", HTTP_POST, handle_settings_post},
    {"/api/v1/ota", HTTP_POST, handle_ota},
    {"/api/v1/rollback", HTTP_POST, handle_rollback},
};
#define ENDPOINT_COUNT (sizeof(ENDPOINTS) / sizeof(ENDPOINTS[0]))

static esp_err_t refuse_login(httpd_req_t *req)
{
    httpd_resp_set_hdr(req, "WWW-Authenticate", "Basic realm=\"remote-io\", charset=\"UTF-8\"");
    return send_refusal(req, "401 Unauthorized", "Innlogging kreves", HTTP_AUTH_FAILED);
}

static void note_valid_login(bool is_gateway)
{
    if (s_client_address == LOOPBACK_ADDRESS) {
        return;  // Selvtesten teller ikke som kontakt utenfra
    }
    network_note_outside_login();
    update_ping_target(is_gateway ? PING_GATEWAY_PC : PING_UPLOADER);
}

static esp_err_t check_and_handle(httpd_req_t *req)
{
    const endpoint_t *endpoint = req->user_ctx;
    s_json_out_of_memory = false;
    facts_read(&s_facts);
    s_client_address = read_client_address(req);
    read_ack(req);
    s_facts.http_request = (http_request_facts_t){
        .received = true,
        .auth = http_auth_check(req),
        .is_post = endpoint->method == HTTP_POST,
        .has_csrf_header = has_csrf_header(req),
    };

    // Telles før innloggingen sjekkes, så en feil i innloggingen også oppdages i prøvetiden.
    bool is_gateway = endpoint->handle == handle_measurements && s_facts.ack_request.received_ack != NULL;
    if (is_gateway) {
        measurements_note_gateway_try();
    }
    if (s_facts.http_request.auth != AUTH_VALID) {
        return refuse_login(req);
    }
    if (interlock_is_blocking(HTTP_CSRF_HEADER_MISSING, &s_facts)) {
        return send_refusal(req, "403 Forbidden", "Forespørselen ble avvist", HTTP_CSRF_HEADER_MISSING);
    }
    note_valid_login(is_gateway);
    return endpoint->handle(req);
}

// BESKYTTER MOT: En veldig stor forespørsel som avvises. ESP-IDF leser normalt resten før neste forespørsel.
// UTEN DETTE:    Den kan blokkere gatewayen lenge. Derfor lukkes forbindelsen.
static esp_err_t handle_request(httpd_req_t *req)
{
    size_t content_length = req->content_len;
    esp_err_t result = check_and_handle(req);
    return content_length > HTTP_DISCARD_MAX_BYTES ? ESP_FAIL : result;
}

// BESKYTTER MOT: TCP venter med små pakker (Nagle) mens PC-en venter med kvitteringen.
// UTEN DETTE:    Hvert svar kan ta flere hundre millisekunder, og gatewayen må vente.
static esp_err_t on_client_connected(httpd_handle_t server, int socket)
{
    int enabled = 1;
    if (setsockopt(socket, IPPROTO_TCP, TCP_NODELAY, &enabled, sizeof(enabled)) != 0) {
        ESP_LOGW(TAG, "TCP_NODELAY kunne ikke slås på. Svarene kan bli trege.");
    }
    return ESP_OK;
}

static esp_err_t register_handlers(httpd_handle_t server)
{
    for (size_t i = 0; i < ENDPOINT_COUNT; i++) {
        const httpd_uri_t uri = {
            .uri = ENDPOINTS[i].uri,
            .method = ENDPOINTS[i].method,
            .handler = handle_request,
            .user_ctx = (void *)&ENDPOINTS[i],
        };
        esp_err_t error = httpd_register_uri_handler(server, &uri);
        if (error != ESP_OK) {
            return error;
        }
    }
    for (size_t i = 0; i < HTTP_ERROR_COUNT; i++) {
        esp_err_t error = httpd_register_err_handler(server, HTTP_ERRORS[i].code, on_httpd_error);
        if (error != ESP_OK) {
            return error;
        }
    }
    return ESP_OK;
}

esp_err_t web_server_start(void)
{
    cJSON_Hooks hooks = {.malloc_fn = json_malloc, .free_fn = free};
    cJSON_InitHooks(&hooks);

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = HTTP_STACK_BYTES;
    config.task_priority = HTTP_TASK_PRIORITY;
    config.max_open_sockets = HTTP_MAX_OPEN_SOCKETS;
    config.max_uri_handlers = ENDPOINT_COUNT;
    config.recv_wait_timeout = HTTP_SOCKET_TIMEOUT_S;
    config.send_wait_timeout = HTTP_SOCKET_TIMEOUT_S;
    config.lru_purge_enable = true;  // Gamle nettleserforbindelser kan ikke stenge gatewayen ute
    config.open_fn = on_client_connected;

    httpd_handle_t server = NULL;
    esp_err_t error = httpd_start(&server, &config);
    if (error != ESP_OK) {
        return error;
    }

    // BESKYTTER MOT: Et endepunkt eller en feilhåndterer kan ikke registreres.
    // UTEN DETTE:    Webserveren virker bare delvis, og ingen ser hvorfor.
    error = register_handlers(server);
    if (error != ESP_OK) {
        httpd_stop(server);
    }
    return error;
}
