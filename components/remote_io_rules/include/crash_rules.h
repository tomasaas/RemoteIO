// Reglene for å telle krasj. Selve telleren ligger i src/crash_guard.c.
// Grensen er forriglingen ROLLBACK_CRASH_LOOP i interlocks.c.

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_system.h"

/**
 * Koden for en rollback uten lagret årsak, for eksempel "ROLLBACK_RESET_POWERON".
 * Den forklarer hva som skjedde, men stopper ingenting.
 */
const char *rollback_reset_code(esp_reset_reason_t reason);

/** Omstartsårsaken uten "ROLLBACK_RESET_", for eksempel "POWERON". */
const char *reset_reason_name(esp_reset_reason_t reason);

/** Om omstarten skyldtes krasj. Strømbrudd, brownout og planlagt omstart er ikke krasj. */
bool reset_is_crash(esp_reset_reason_t reason);

/**
 * Antall krasj på rad etter denne oppstarten.
 * previous_count er 0 hvis telleren mangler eller gjelder en annen firmware.
 * Andre omstarter endrer ikke tallet. Bare CRASH_STABLE_S uten krasj nullstiller det.
 */
uint32_t crash_count_after_boot(uint32_t previous_count, esp_reset_reason_t reason);
