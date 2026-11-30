// Prøvetiden for ny firmware: frist, bevis og godkjenning.
// Reglene ligger i components/remote_io_rules/. Denne filen utfører beslutningene.

#pragma once

#include "system_facts.h"

/**
 * Skal kalles først i app_main(). Starter fristen før noe annet kan henge, og
 * stopper den igjen hvis firmwaren ikke er på prøve.
 */
void ota_trial_start(system_facts_t *facts);

/** Kalles i hver runde i hovedløkken, etter at resten av facts er oppdatert. */
void ota_trial_update(system_facts_t *facts);
