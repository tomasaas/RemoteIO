// Opplysninger om OTA og rollback.
// OTA-tilstanden og avvist firmware hentes fra otadata. NVS-området ota_info har bare:
//   before_ota       Hva som virket rett før OTA, og hvilke PC-er som skal pinges
//   rollback_reason  Hvorfor kortet gikk tilbake
// Begge er JSON. Formatet er låst, så bare nye, valgfrie felt kan legges til.

#pragma once

#include "cJSON.h"
#include "esp_err.h"
#include "system_facts.h"

typedef struct {
    uint32_t gateway_pc;
    uint32_t uploader;
} ota_addresses_t;

/**
 * Leser avvist firmware og om rollback er mulig. I prøvetiden leses også before_ota.
 * Kalles én gang etter at NVS er startet, siden ESP-IDF kontrollerer hele firmwaren.
 * Returnerer PC-ene som skal pinges i prøvetiden. Ellers er adressene 0.
 */
ota_addresses_t ota_info_start(system_facts_t *facts);

/** Lagrer hva som virker nå, og sletter den gamle rollback-årsaken. */
esp_err_t ota_info_save_before_ota(const system_facts_t *facts, const ota_addresses_t *addresses);

/** Lagrer årsaken. reasons kan være NULL. Kalleren beholder reasons. */
esp_err_t ota_info_save_rollback_reason(const char *trigger, const cJSON *reasons);

esp_err_t ota_info_clear_rollback_reason(void);

/** Den lagrede årsaken, eller NULL. Kalleren frigir den med cJSON_Delete(). */
cJSON *ota_info_read_rollback_reason(void);

/** En opplasting begynner å overskrive forrige firmware, så rollback er ikke lenger mulig. */
void ota_info_note_previous_overwritten(void);

bool ota_info_rollback_possible(void);
