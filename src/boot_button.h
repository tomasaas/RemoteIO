// BOOT-knappen endrer IP uten nettverk:
//   Under 5 s: ingen endring (svakt blått lys)
//   5–15 s:    lagret IP for BOOT 5 s (sterkt blått lys)
//   Fra 15 s:  fast fabrikk-IP (hvitt lys)
// Kortet må ha startet før knappen holdes inne. Ved reset gir den nedlastingsmodus.

#pragma once

#include "esp_err.h"
#include "system_facts.h"

esp_err_t boot_button_start(void);

/** Kalles i hver runde i hovedløkken. Starter kortet på nytt når IP-en er endret. */
void boot_button_update(system_facts_t *facts);
