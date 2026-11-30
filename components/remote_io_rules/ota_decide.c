#include "ota_decide.h"

#include "interlocks.h"

ota_evidence_t ota_collect_evidence(const system_facts_t *facts)
{
    // BESKYTTER MOT: Alle kravene er INACTIVE når ingen firmware er på prøve, så ingen av dem stopper.
    // UTEN DETTE:    Det kan se ut som om alle kravene er oppfylt.
    if (facts->firmware.state != FIRMWARE_ON_TRIAL) {
        return (ota_evidence_t){0};
    }

    return (ota_evidence_t){
        .approval_requirements_met = !interlocks_any_blocking(GROUP_APPROVAL, facts),
        .device_is_stable          = !interlock_is_blocking(DEADLINE_STOPPED_DEVICE, facts),
        .network_is_explained      = !interlock_is_blocking(DEADLINE_STOPPED_NETWORK, facts),
        .gateway_is_explained      = !interlock_is_blocking(DEADLINE_STOPPED_GATEWAY, facts),
        .sensors_are_explained     = !interlock_is_blocking(DEADLINE_STOPPED_SENSOR, facts),
        .contact_is_recent         = !interlock_is_blocking(DEADLINE_STOPPED_NO_CONTACT, facts),
    };
}

// Velger mellom tre utfall for firmwaren som er på prøve:
//
//   APPROVE           Firmwaren godkjennes. Etterpå går ikke bootloaderen automatisk tilbake.
//   KEEP_WAITING      Fristen fornyes. Kortet får mer tid.
//   SUSPECT_FIRMWARE  Fristen fornyes ikke. Utløper den, går kortet tilbake.
//
// BESKYTTER MOT: En dårlig firmware godkjennes, eller en god rulles tilbake på grunn av en miljøfeil.
// UTEN DETTE:    Kortet kan bli utilgjengelig, eller OTA kan feile hver gang kabelen er frakoblet.
ota_decision_t ota_decide(const ota_evidence_t *evidence)
{
    if (evidence->approval_requirements_met) {
        return APPROVE;
    }

    // Alt som mangler, må kunne forklares. Én forklart feil kan ikke skjule en annen.
    bool everything_missing_is_explained = evidence->device_is_stable &&
                                           evidence->network_is_explained &&
                                           evidence->gateway_is_explained &&
                                           evidence->sensors_are_explained;
    if (everything_missing_is_explained && evidence->contact_is_recent) {
        return KEEP_WAITING;
    }

    return SUSPECT_FIRMWARE;  // Også når noe er uklart
}
