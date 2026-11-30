// Innstillinger i NVS.
//
// Nøklene og formatet er LÅST, siden en eldre firmware må kunne lese dem etter rollback:
//   net_v1    network_settings_t   IP i bruk
//   recov_v1  network_settings_t   IP for BOOT 5 s
//   login_v1  login_settings_t     Brukernavn og passord
// Nye felt må få nye nøkler. Hver nøkkel lagres samlet, så et strømbrudd ikke kan
// blande gamle og nye verdier i samme nøkkel.

#pragma once

#include "esp_err.h"
#include "settings_request.h"
#include "system_facts.h"

/** Den faste fabrikk-IP-en. Brukes ved første oppstart og etter BOOT i 15 s. */
extern const network_settings_t FACTORY_NETWORK;

/** Starter NVS og leser innstillingene. Ved feil brukes standardverdier, og NVS slettes aldri. */
void settings_start(system_facts_t *facts);

/** Innstillingene fra oppstart. De endres ikke før kortet starter på nytt. */
const remote_io_settings_t *settings_get(void);

recovery_ip_state_t settings_recovery_ip_state(void);

/** Lagrer alt. Kortet må startes på nytt før det brukes. */
esp_err_t settings_save(const remote_io_settings_t *settings);

/** BOOT 5 s: bruk den lagrede IP-en. Mangler den eller kan den ikke leses, brukes fabrikk-IP-en. */
esp_err_t settings_use_recovery_network(void);

/** BOOT 15 s: bruk fabrikk-IP-en og slett IP-en for BOOT 5 s. */
esp_err_t settings_use_factory_network(void);

/** Viser et generert passord på USB i det første minuttet. Kalles i hovedløkken. */
void settings_print_generated_password(uint32_t uptime_s);
