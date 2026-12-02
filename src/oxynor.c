#include "oxynor.h"

#include <string.h>

#include "driver/uart.h"
#include "esp_modbus_master.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "event_time.h"
#include "remote_io_limits.h"
#include "waveshare_esp32_s3_eth.h"

static void *s_master;  // Endres bare i oxynor_start()

// Lesetasken skriver, og hovedløkken og webserveren leser.
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static uint32_t s_read_count;
static bool s_last_read_ok;
static const char *s_last_read_error;
static event_time_t s_last_read_time;
static event_time_t s_valid_reading_time;
static uint16_t s_registers[OXYNOR_REGISTER_COUNT];

// Teksten vises som «målt» i SENSOR_READ_FAILED. Den sier hvor i kjeden det stopper.
static const char *error_text(esp_err_t error)
{
    switch (error) {
    case ESP_ERR_TIMEOUT:
        return "timeout: sensoren svarte ikke (strøm, A/B, 19200 8N2?)";
    case ESP_ERR_INVALID_RESPONSE:
        return "ugyldig svar: feil CRC, adresse eller lengde";
    case ESP_ERR_NOT_SUPPORTED:
        return "sensoren støtter ikke funksjon 03";
    case ESP_FAIL:
        return "feilsvar fra sensoren (Modbus exception)";
    default:
        return esp_err_to_name(error);
    }
}

static esp_err_t read_registers(uint16_t *registers)
{
    mb_param_request_t request = {
        .slave_addr = OXYNOR_SLAVE_ADDRESS,
        .command = MB_FUNC_READ_HOLDING_REGISTER,
        .reg_start = OXYNOR_FIRST_REGISTER,
        .reg_size = OXYNOR_REGISTER_COUNT,
    };
    return mbc_master_send_request(s_master, &request, registers);
}

// BESKYTTER MOT: Ett svar går tapt, for eksempel på grunn av støy på RS485.
// UTEN DETTE:    En enkelt feil gir lesefeil i et helt leseintervall.
static esp_err_t read_with_retries(uint16_t *registers)
{
    esp_err_t error = ESP_FAIL;
    for (int attempt = 0; attempt < MODBUS_READ_ATTEMPTS; attempt++) {
        error = read_registers(registers);
        if (error == ESP_OK) {
            return ESP_OK;
        }
    }
    return error;
}

// BESKYTTER MOT: Et mislykket svar blir sendt som en ny måling.
// UTEN DETTE:    Gatewayen kan lagre halve eller gamle registre som ferske data.
// Registrene kopieres bare når lesingen lyktes.
static void save_result(esp_err_t error, const uint16_t *registers)
{
    event_time_t now = event_now();
    portENTER_CRITICAL(&s_lock);
    s_read_count++;
    s_last_read_time = now;
    s_last_read_ok = error == ESP_OK;
    s_last_read_error = error == ESP_OK ? NULL : error_text(error);
    if (error == ESP_OK) {
        memcpy(s_registers, registers, sizeof(s_registers));
        s_valid_reading_time = now;
    }
    portEXIT_CRITICAL(&s_lock);
}

// Stopper tasken, viser SENSOR_STALE at verdien ikke lenger oppdateres.
static void read_task(void *arg)
{
    TickType_t last_wake = xTaskGetTickCount();
    while (true) {
        uint16_t registers[OXYNOR_REGISTER_COUNT];
        esp_err_t error = read_with_retries(registers);
        save_result(error, registers);
        vTaskDelayUntil(&last_wake, pdMS_TO_TICKS(OXYNOR_READ_INTERVAL_MS));
    }
}

static esp_err_t start_master(void)
{
    mb_communication_info_t config = {
        .ser_opts.port = BOARD_RS485_UART,
        .ser_opts.mode = MB_RTU,
        .ser_opts.baudrate = OXYNOR_BAUD_RATE,
        .ser_opts.data_bits = UART_DATA_8_BITS,
        .ser_opts.parity = MB_PARITY_NONE,
        .ser_opts.stop_bits = UART_STOP_BITS_2,
        .ser_opts.response_tout_ms = MODBUS_RESPONSE_TIMEOUT_MS,
    };
    esp_err_t error = mbc_master_create_serial(&config, &s_master);
    if (error != ESP_OK) {
        return error;
    }
    // RS485-modulen styrer retningen selv (ingen DE/RE-pinne), så UART-en står i vanlig modus.
    error = uart_set_pin(BOARD_RS485_UART, BOARD_RS485_TX, BOARD_RS485_RX, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (error != ESP_OK) {
        return error;
    }
    return mbc_master_start(s_master);
}

esp_err_t oxynor_start(void)
{
    if (!OXYNOR_IN_USE) {
        return ESP_OK;
    }
    esp_err_t error = start_master();
    if (error != ESP_OK) {
        return error;
    }
    BaseType_t created = xTaskCreate(read_task, "oxynor", SENSOR_TASK_STACK_BYTES, NULL, SENSOR_TASK_PRIORITY, NULL);
    return created == pdPASS ? ESP_OK : ESP_ERR_NO_MEM;
}

// Rundes opp, så avrunding aldri får noe til å se ferskere ut enn det er.
static uint32_t age_ms(event_time_t event)
{
    return (uint32_t)((esp_timer_get_time() - event.time_us + 999) / 1000);
}

void oxynor_update_facts(sensor_facts_t *facts)
{
    facts->in_use = OXYNOR_IN_USE;
    facts->read_interval_ms = OXYNOR_READ_INTERVAL_MS;

    portENTER_CRITICAL(&s_lock);
    facts->read_count = s_read_count;
    facts->last_read_ok = s_last_read_ok;
    facts->last_read_error = s_last_read_error;
    event_time_t last_read_time = s_last_read_time;
    event_time_t valid_reading_time = s_valid_reading_time;
    portEXIT_CRITICAL(&s_lock);

    facts->last_read_age_ms = last_read_time.has_happened ? age_ms(last_read_time) : 0;
    facts->valid_reading_age = age_of(valid_reading_time);
}

oxynor_registers_t oxynor_get_registers(void)
{
    oxynor_registers_t result = {0};
    portENTER_CRITICAL(&s_lock);
    event_time_t valid_reading_time = s_valid_reading_time;
    memcpy(result.registers, s_registers, sizeof(result.registers));
    portEXIT_CRITICAL(&s_lock);

    result.has_registers = valid_reading_time.has_happened;
    result.age_ms = result.has_registers ? age_ms(valid_reading_time) : 0;
    return result;
}
