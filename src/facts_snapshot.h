// En kopi av fakta som flere tasker kan lese.
// Bare hovedløkken lager fakta og publiserer dem. Andre tasker får sin egen kopi,
// så de ikke ser halvferdige verdier eller endrer noe hovedløkken bruker.

#pragma once

#include "system_facts.h"

void facts_publish(const system_facts_t *facts);
void facts_read(system_facts_t *copy);
