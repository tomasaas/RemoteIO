// Krasjvern for godkjent firmware. I prøvetiden går bootloaderen tilbake ved hver omstart.

#pragma once

#include "system_facts.h"

/** Teller krasj ved oppstart. Er grensen nådd, går kortet tilbake hvis forrige firmware er gyldig. */
void crash_guard_start(system_facts_t *facts);

/** Kalles i hver runde i hovedløkken. Nullstiller telleren etter CRASH_STABLE_S uten krasj. */
void crash_guard_update(system_facts_t *facts);
