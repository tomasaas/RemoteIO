// Tar imot ny firmware fra nettleseren med ESP-IDFs esp_ota_ops.

#pragma once

#include "cJSON.h"
#include "esp_http_server.h"
#include "ota_info.h"
#include "system_facts.h"

typedef enum {
    OTA_UPLOAD_READY,            // Ny firmware starter ved neste omstart
    OTA_UPLOAD_REFUSED,          // Årsakene ligger i reasons
    OTA_UPLOAD_CONNECTION_LOST,  // Årsakene ligger i reasons. Forbindelsen må lukkes.
} ota_upload_result_t;

/**
 * Kontrollerer alle kravene før noe slettes, og skriver deretter firmwaren til flash.
 * force overstyrer bare når alle årsakene kan overstyres. Kalleren starter kortet på nytt.
 */
ota_upload_result_t ota_upload_run(httpd_req_t *req, system_facts_t *facts, bool force,
                                   const ota_addresses_t *addresses, cJSON *reasons);

/** Webserveren er opptatt med en opplasting. */
bool ota_upload_is_active(void);
