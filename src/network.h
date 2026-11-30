// Ethernet med fast IP, og ping som viser om nettet virker.
// esp_eth følger linken selv, så det er ingen egen reconnect her.

#pragma once

#include "cJSON.h"
#include "esp_err.h"
#include "system_facts.h"

typedef enum {
    PING_GATEWAY_PC,       // PC-en som sender ack
    PING_UPLOADER,         // PC-en som sist lastet opp firmware
    PING_NETWORK_GATEWAY,  // Bare når en av PC-ene er i et annet subnett
    PING_TARGET_COUNT,
} ping_target_id_t;

/** Starter TCP/IP. Webserveren trenger dette, men ikke W5500. */
esp_err_t network_start_tcpip(void);

/** Starter W5500 med fast IP. */
esp_err_t network_start_ethernet(const network_settings_t *settings);

/** Kalles i hovedløkken. Starter ping og kontrollerer W5500 når det er tid, og fyller ut fakta. */
void network_update(network_facts_t *facts);

/** Noen utenfra har logget inn. Skal ikke kalles for selvtesten. */
void network_note_outside_login(void);

/** Adressen som skal pinges, i vertens byterekkefølge. 0 betyr ingen. */
void network_set_ping_target(ping_target_id_t target, uint32_t address);
uint32_t network_get_ping_target(ping_target_id_t target);

/** Legger resultatet for hver ping-adresse i listen. */
void network_add_ping_status(cJSON *list);
