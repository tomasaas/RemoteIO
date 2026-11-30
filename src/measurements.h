// boot_id, complete_seq og kvitteringer fra gatewayen.
// ADS1115 og RS485/OXYnor er ikke lagt til ennå. Til da finnes det ingen måleverdier.

#pragma once

#include "system_facts.h"

/** Lager boot_id. Kalles én gang, før webserveren starter. */
void measurements_start(void);

/** Kalles i hovedløkken. Øker complete_seq og fyller ut gateway-fakta, unntatt before_ota. */
void measurements_update(system_facts_t *facts);

/** 8 tegn som er nye ved hver oppstart. */
const char *measurements_boot_id(void);

/** Nummeret i neste svar. Etter kallet kan gatewayen kvittere for det. */
uint32_t measurements_take_seq(void);

/** Fyller ut det forriglingene trenger for å kontrollere ack, unntatt selve ack. */
void measurements_get_ack_facts(ack_request_facts_t *facts);

/** Gatewayen prøvde å hente målinger. Gjelder også når innloggingen er feil. */
void measurements_note_gateway_try(void);

/** Kalles bare når forriglingene har godtatt ack. */
void measurements_accept_ack(uint32_t seq);
