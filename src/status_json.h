// Lager JSON om firmwaren og kortet.
// Får ikke alt plass i minnet, merker web_server.c det og sender en feil i stedet.

#pragma once

#include "cJSON.h"
#include "system_facts.h"

/** Legger til "fw" med versjon, OTA-tilstand, avvist firmware og rollback-årsak. */
void status_json_add_firmware(cJSON *parent, const system_facts_t *facts);

/** Legger til "sensors". Samme innhold i målesvaret og på websiden. */
void status_json_add_sensors(cJSON *parent, const system_facts_t *facts);

/** Alt som vises i GET /api/v1/status. */
cJSON *status_json_create(const system_facts_t *facts);

/** Legger til <prefix>_ip, <prefix>_netmask og <prefix>_gateway. */
void status_json_add_network(cJSON *parent, const char *prefix, const network_settings_t *network);
