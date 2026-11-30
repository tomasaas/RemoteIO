#include "crash_rules.h"

#include <string.h>

bool reset_is_crash(esp_reset_reason_t reason)
{
    switch (reason) {
    case ESP_RST_PANIC:
    case ESP_RST_INT_WDT:
    case ESP_RST_TASK_WDT:
    case ESP_RST_WDT:
    case ESP_RST_CPU_LOCKUP:
        return true;
    default:
        return false;
    }
}

uint32_t crash_count_after_boot(uint32_t previous_count, esp_reset_reason_t reason)
{
    return reset_is_crash(reason) ? previous_count + 1 : previous_count;
}

const char *rollback_reset_code(esp_reset_reason_t reason)
{
    switch (reason) {
    case ESP_RST_POWERON:
        return "ROLLBACK_RESET_POWERON";
    case ESP_RST_EXT:
        return "ROLLBACK_RESET_EXT";
    case ESP_RST_SW:
        return "ROLLBACK_RESET_SW";
    case ESP_RST_PANIC:
        return "ROLLBACK_RESET_PANIC";
    case ESP_RST_INT_WDT:
        return "ROLLBACK_RESET_INT_WDT";
    case ESP_RST_TASK_WDT:
        return "ROLLBACK_RESET_TASK_WDT";
    case ESP_RST_WDT:
        return "ROLLBACK_RESET_WDT";
    case ESP_RST_DEEPSLEEP:
        return "ROLLBACK_RESET_DEEPSLEEP";
    case ESP_RST_BROWNOUT:
        return "ROLLBACK_RESET_BROWNOUT";
    case ESP_RST_SDIO:
        return "ROLLBACK_RESET_SDIO";
    case ESP_RST_USB:
        return "ROLLBACK_RESET_USB";
    case ESP_RST_JTAG:
        return "ROLLBACK_RESET_JTAG";
    case ESP_RST_EFUSE:
        return "ROLLBACK_RESET_EFUSE";
    case ESP_RST_PWR_GLITCH:
        return "ROLLBACK_RESET_PWR_GLITCH";
    case ESP_RST_CPU_LOCKUP:
        return "ROLLBACK_RESET_CPU_LOCKUP";
    default:
        return "ROLLBACK_RESET_UNKNOWN";
    }
}

const char *reset_reason_name(esp_reset_reason_t reason)
{
    return rollback_reset_code(reason) + strlen("ROLLBACK_RESET_");
}
