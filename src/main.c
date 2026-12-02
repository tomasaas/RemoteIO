// Oppstart og hovedløkke for remote-IO.
// Pinner og hjelpefunksjoner for kortet: components/waveshare_esp32_s3_eth/include/waveshare_esp32_s3_eth.h
// Regler og grenser: components/remote_io_rules/
// Tester: tests/ (se CLAUDE.md)

#include <string.h>

#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "boot_button.h"
#include "crash_guard.h"
#include "facts_snapshot.h"
#include "git_version.h"
#include "http_auth.h"
#include "interlocks.h"
#include "measurements.h"
#include "network.h"
#include "ota_info.h"
#include "ota_trial.h"
#include "oxynor.h"
#include "remote_io_limits.h"
#include "self_test.h"
#include "settings.h"
#include "web_server.h"

static const char *TAG = "main";

// Statisk, siden strukturen er for stor for stacken. Bare hovedløkken bruker den.
// Andre tasker får en kopi fra facts_snapshot.
static system_facts_t s_facts;

// BESKYTTER MOT: En del av kortet starter ikke.
// UTEN DETTE:    ESP_ERROR_CHECK ville startet kortet på nytt om og om igjen, og BOOT ville ikke virket.
// Resten fortsetter, og feilen vises. En firmware på prøve blir ikke godkjent og går tilbake.
static bool start_part(const char *name, esp_err_t error)
{
    if (error != ESP_OK) {
        interlock_report_start_failure(&s_facts, name, error);
        return false;
    }
    return true;
}

static esp_err_t start_watchdog(void)
{
    const esp_task_wdt_config_t config = {
        .timeout_ms = WATCHDOG_TIMEOUT_S * 1000,
        .idle_core_mask = (1 << CONFIG_FREERTOS_NUMBER_OF_CORES) - 1,  // Alle kjerner, som i sdkconfig
        .trigger_panic = true,
    };
    esp_err_t error = esp_task_wdt_reconfigure(&config);
    if (error != ESP_OK) {
        return error;
    }
    return esp_task_wdt_add(NULL);
}

static void set_firmware_name(void)
{
    const esp_app_desc_t *app = esp_app_get_description();
    strlcpy(s_facts.firmware.project_name, app->project_name, sizeof(s_facts.firmware.project_name));
    ESP_LOGI(TAG, "%s %s (git %s)", app->project_name, app->version, GIT_VERSION);
}

// Ethernet kan feile uten at webserveren gjør det. Da virker selvtesten fortsatt, og den viser hva som er i orden.
static void start_network_and_web(void)
{
    const remote_io_settings_t *settings = settings_get();
    if (!start_part("TCP/IP", network_start_tcpip())) {
        return;  // Uten TCP/IP kan verken Ethernet eller webserveren starte
    }
    start_part("Ethernet", network_start_ethernet(&settings->network));
    if (!start_part("innlogging", http_auth_start(&settings->login))) {
        return;  // Uten innlogging skal webserveren ikke starte
    }
    if (!start_part("webserver", web_server_start())) {
        return;
    }
    start_part("selvtest", self_test_start());
}

static void update_facts(void)
{
    s_facts.uptime_s = esp_timer_get_time() / 1000000;
    s_facts.firmware.rollback_possible = ota_info_rollback_possible();
    network_update(&s_facts.network);
    measurements_update(&s_facts);
    self_test_update(&s_facts.device);
}

void app_main(void)
{
    // Rekkefølgen er viktig. Fristen må starte først, så den også virker hvis noe annet henger.
    // BOOT må starte før alt som kan feile, så IP-en alltid kan gjenopprettes.
    ota_trial_start(&s_facts);
    crash_guard_start(&s_facts);
    start_part("watchdog", start_watchdog());
    set_firmware_name();
    start_part("BOOT-knapp", boot_button_start());

    settings_start(&s_facts);
    ota_addresses_t saved_addresses = ota_info_start(&s_facts);
    network_set_ping_target(PING_GATEWAY_PC, saved_addresses.gateway_pc);
    network_set_ping_target(PING_UPLOADER, saved_addresses.uploader);

    // Sensorene leses uavhengig av nettverket. ADS1115 er ikke lagt til ennå.
    start_part("OXYnor (RS485)", oxynor_start());
    measurements_start();
    update_facts();
    facts_publish(&s_facts);  // Webserveren må ha gyldige fakta fra første forespørsel
    esp_task_wdt_reset();
    start_network_and_web();
    s_facts.device.all_parts_started = s_facts.device.failed_part == NULL;

    while (true) {
        update_facts();
        crash_guard_update(&s_facts);
        ota_trial_update(&s_facts);
        boot_button_update(&s_facts);
        interlock_log_changes(GROUP_DEVICE, &s_facts);
        interlock_log_changes(GROUP_MEASUREMENT, &s_facts);
        settings_print_generated_password(s_facts.uptime_s);
        facts_publish(&s_facts);

        // Siste utvei hvis nettverket henger. Gjelder bare godkjent firmware og gir ikke rollback.
        if (interlock_report(RESTART_NO_CONTACT, SENSOR_NONE, &s_facts, NULL)) {
            esp_restart();
        }

        // Meld fra til watchdogen først når hele runden er ferdig.
        esp_task_wdt_reset();
        vTaskDelay(pdMS_TO_TICKS(MAIN_LOOP_INTERVAL_MS));
    }
}
