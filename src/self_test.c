#include "self_test.h"

#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "esp_http_client.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "event_time.h"
#include "http_auth.h"
#include "measurements.h"
#include "ota_upload.h"
#include "remote_io_limits.h"

// Selvtesten skriver, og hovedløkken leser.
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static call_result_t s_last_result;
static event_time_t s_passed_time;

// Svaret må komme fra denne oppstarten og være gyldig JSON.
static esp_err_t check_response(const char *text)
{
    cJSON *json = cJSON_Parse(text);
    const char *boot_id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, "boot_id"));
    bool is_valid = boot_id != NULL && strcmp(boot_id, measurements_boot_id()) == 0;
    cJSON_Delete(json);
    return is_valid ? ESP_OK : ESP_ERR_INVALID_RESPONSE;
}

static esp_err_t read_response(esp_http_client_handle_t client, char *buffer)
{
    esp_err_t error = esp_http_client_set_header(client, "Authorization", http_auth_value());
    if (error != ESP_OK) {
        return error;
    }
    error = esp_http_client_open(client, 0);
    if (error != ESP_OK) {
        return error;
    }
    if (esp_http_client_fetch_headers(client) < 0) {
        return ESP_ERR_TIMEOUT;
    }
    if (esp_http_client_get_status_code(client) != 200) {
        return ESP_ERR_INVALID_RESPONSE;
    }
    int length = esp_http_client_read_response(client, buffer, SELF_TEST_RESPONSE_MAX_BYTES);
    if (length <= 0) {
        return ESP_ERR_TIMEOUT;
    }
    if (length == SELF_TEST_RESPONSE_MAX_BYTES) {
        return ESP_ERR_INVALID_SIZE;  // Svaret kan være kuttet
    }
    buffer[length] = '\0';
    return check_response(buffer);
}

static esp_err_t run_self_test(void)
{
    char *buffer = malloc(SELF_TEST_RESPONSE_MAX_BYTES + 1);
    if (buffer == NULL) {
        return ESP_ERR_NO_MEM;
    }
    const esp_http_client_config_t config = {
        .url = "http://127.0.0.1/api/v1/status",
        .timeout_ms = SELF_TEST_TIMEOUT_S * 1000,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    esp_err_t error = client != NULL ? read_response(client, buffer) : ESP_ERR_NO_MEM;
    if (client != NULL) {
        esp_http_client_cleanup(client);
    }
    free(buffer);
    return error;
}

static void self_test_task(void *arg)
{
    while (true) {
        // Webserveren har bare én task og kan ikke svare mens firmware lastes opp.
        if (!ota_upload_is_active()) {
            esp_err_t error = run_self_test();
            event_time_t now = event_now();
            portENTER_CRITICAL(&s_lock);
            s_last_result = (call_result_t){.attempted = true, .error = error};
            if (error == ESP_OK) {
                s_passed_time = now;
            }
            portEXIT_CRITICAL(&s_lock);
        }
        vTaskDelay(pdMS_TO_TICKS(SELF_TEST_INTERVAL_S * 1000));
    }
}

esp_err_t self_test_start(void)
{
    BaseType_t created = xTaskCreate(self_test_task, "self_test", SELF_TEST_STACK_BYTES, NULL,
                                     SELF_TEST_TASK_PRIORITY, NULL);
    return created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

void self_test_update(device_facts_t *facts)
{
    portENTER_CRITICAL(&s_lock);
    facts->last_self_test = s_last_result;
    event_time_t passed_time = s_passed_time;
    portEXIT_CRITICAL(&s_lock);
    facts->self_test_passed_age = age_of(passed_time);
}
