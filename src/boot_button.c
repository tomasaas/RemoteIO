#include "boot_button.h"

#include "driver/gpio.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"

#include "interlocks.h"
#include "ota_info.h"
#include "remote_io_limits.h"
#include "settings.h"
#include "waveshare_esp32_s3_eth.h"

static const char *TAG = "boot_button";

typedef enum {
    LED_OFF,
    LED_HOLDING,   // Svakt blått
    LED_RECOVERY,  // Sterkt blått
    LED_FACTORY,   // Hvitt
} led_state_t;

static bool s_is_held;
static int64_t s_held_since_us;
static led_state_t s_led_state = LED_OFF;

esp_err_t boot_button_start(void)
{
    // BESKYTTER MOT: LED-en virker ikke.
    // UTEN DETTE:    En LED-feil kan stoppe gjenoppretting av IP-en. Derfor logges den bare.
    esp_err_t led_error = board_rgb_init();
    if (led_error == ESP_OK) {
        led_error = board_rgb_set(0, 0, 0);
    }
    if (led_error != ESP_OK) {
        ESP_LOGW(TAG, "LED-en kan ikke brukes (%s). BOOT virker fortsatt.", esp_err_to_name(led_error));
    }

    const gpio_config_t config = {
        .pin_bit_mask = 1ULL << BOARD_BOOT_BUTTON,
        .mode = GPIO_MODE_INPUT,
        .pull_up_en = GPIO_PULLUP_ENABLE,
    };
    return gpio_config(&config);
}

static void set_led(led_state_t state)
{
    if (state == s_led_state) {
        return;
    }
    s_led_state = state;

    esp_err_t error = ESP_OK;
    switch (state) {
    case LED_OFF:
        error = board_rgb_set(0, 0, 0);
        break;
    case LED_HOLDING:
        error = board_rgb_set(0, 0, 8);
        break;
    case LED_RECOVERY:
        error = board_rgb_set(0, 0, 255);
        break;
    case LED_FACTORY:
        error = board_rgb_set(128, 128, 128);
        break;
    }
    if (error != ESP_OK) {
        ESP_LOGW(TAG, "LED-en kunne ikke endres (%s)", esp_err_to_name(error));
    }
}

static led_state_t led_for_hold(uint32_t held_ms)
{
    if (held_ms >= BOOT_FACTORY_HOLD_MS) {
        return LED_FACTORY;
    }
    if (held_ms >= BOOT_RECOVERY_HOLD_MS) {
        return LED_RECOVERY;
    }
    return LED_HOLDING;
}

// BESKYTTER MOT: Omstarten gir rollback i prøvetiden, uten at årsaken er lagret.
// UTEN DETTE:    Det ser ut som om firmwaren startet på nytt av seg selv.
// Feiler lagringen, meldes det, men kortet starter likevel med den valgte IP-en.
static void save_rollback_reason(system_facts_t *facts)
{
    if (facts->firmware.state != FIRMWARE_ON_TRIAL) {
        return;
    }
    esp_err_t error = ota_info_save_rollback_reason("ROLLBACK_BOOT_BUTTON", NULL);
    facts->firmware.rollback_reason_save = (call_result_t){.attempted = true, .error = error};
    interlock_report(ROLLBACK_REASON_SAVE_FAILED, SENSOR_NONE, facts, NULL);
}

static void on_released(system_facts_t *facts, uint32_t held_ms)
{
    facts->boot_button = (boot_button_facts_t){
        .released = true,
        .held_ms = held_ms,
        .recovery_ip = settings_recovery_ip_state(),
    };
    if (interlock_report(BOOT_RELEASED_TOO_EARLY, SENSOR_NONE, facts, NULL)) {
        return;
    }

    esp_err_t error;
    if (held_ms >= BOOT_FACTORY_HOLD_MS) {
        error = settings_use_factory_network();
    } else {
        // Mangler IP-en eller kan den ikke leses, logges årsaken, og fabrikk-IP-en brukes.
        interlock_report(BOOT_RECOVERY_IP_INVALID, SENSOR_NONE, facts, NULL);
        error = settings_use_recovery_network();
    }

    // BESKYTTER MOT: IP-en ble ikke lagret.
    // UTEN DETTE:    Kortet starter på nytt med den gamle IP-en, og brukeren tror den er endret.
    facts->boot_button.save = (call_result_t){.attempted = true, .error = error};
    if (interlock_report(BOOT_SAVE_FAILED, SENSOR_NONE, facts, NULL)) {
        return;
    }

    save_rollback_reason(facts);
    ESP_LOGW(TAG, "BOOT ble holdt i %lu ms. Starter på nytt med valgt IP.", (unsigned long)held_ms);
    esp_restart();
}

void boot_button_update(system_facts_t *facts)
{
    bool is_pressed = gpio_get_level(BOARD_BOOT_BUTTON) == 0;
    int64_t now_us = esp_timer_get_time();

    if (is_pressed && !s_is_held) {
        s_is_held = true;
        s_held_since_us = now_us;
    }
    if (!s_is_held) {
        return;
    }

    uint32_t held_ms = (uint32_t)((now_us - s_held_since_us) / 1000);
    if (is_pressed) {
        set_led(led_for_hold(held_ms));
        return;
    }

    s_is_held = false;
    set_led(LED_OFF);
    on_released(facts, held_ms);
    facts->boot_button = (boot_button_facts_t){0};  // Trykket er ferdig. Siste avvisning huskes fortsatt.
}
