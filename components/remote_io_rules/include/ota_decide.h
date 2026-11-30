// =============================================================================
// BESLUTNING I PRØVETIDEN
// =============================================================================
// Fakta -> forriglinger -> bevis -> beslutning
//
// ota_collect_evidence() gjør forriglingene om til seks ja/nei-svar.
// ota_decide() bruker bare disse svarene. Derfor kan ikke beslutningen bli
// forskjellig fra det statussiden viser.
// =============================================================================

#pragma once

#include <stdbool.h>

#include "system_facts.h"

// Nullstilt beslutning er SUSPECT_FIRMWARE, så en glemt verdi aldri godkjenner noe.
typedef enum {
    SUSPECT_FIRMWARE = 0,  // Ikke forny fristen. Utløper den, går kortet tilbake.
    KEEP_WAITING,          // Forny fristen. Det som mangler, skyldes trolig miljøet.
    APPROVE,               // Godkjenn firmwaren. Etterpå går ikke bootloaderen automatisk tilbake.
} ota_decision_t;

// false betyr alltid "nei" eller "uklart", aldri "i orden".
typedef struct {
    bool approval_requirements_met;  // Alle kravene APPROVAL_WAIT_* er oppfylt
    bool device_is_stable;           // Egen side har vært i orden i TRIAL_STABLE_S
    bool network_is_explained;       // Nettverket virker, eller feilen skyldes trolig miljøet
    bool gateway_is_explained;       // Gatewayen kvitterer, eller mangelen skyldes trolig miljøet
    bool sensors_are_explained;      // Sensorene virker, eller mangelen skyldes trolig miljøet
    bool contact_is_recent;          // Kortet har ikke vært uten kontakt lenger enn TRIAL_NO_CONTACT_MAX_S
} ota_evidence_t;

/** Henter bevisene fra forriglingene. Er ingen firmware på prøve, er alle svarene false. */
ota_evidence_t ota_collect_evidence(const system_facts_t *facts);

/** Velger hva som skal skje med firmwaren som er på prøve. */
ota_decision_t ota_decide(const ota_evidence_t *evidence);
