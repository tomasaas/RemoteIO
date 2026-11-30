#include "ota_upload.h"

#include <string.h>

#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "esp_log.h"
#include "esp_ota_ops.h"
#include "esp_timer.h"

#include "interlocks.h"

// Filhodet, første segmenthode og appbeskrivelsen ligger først i filen.
#define APP_DESC_OFFSET  (sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t))
#define FILE_HEADER_SIZE (APP_DESC_OFFSET + sizeof(esp_app_desc_t))

static const char *TAG = "ota_upload";

// Webserveren har bare én task, så bare én opplasting kan bruke bufferen.
static char s_buffer[4096];
static volatile bool s_is_active;

bool ota_upload_is_active(void)
{
    return s_is_active;
}

// Mottar minst min_size byte til bufferen. Returnerer antall byte, eller 0 ved feil.
// Da viser fakta om opplastingen stoppet opp eller ble brutt.
static size_t receive(httpd_req_t *req, system_facts_t *facts, size_t min_size)
{
    ota_request_facts_t *ota = &facts->ota_request;
    int64_t last_data_us = esp_timer_get_time();
    size_t length = 0;

    while (length < min_size) {
        int received = httpd_req_recv(req, s_buffer + length, sizeof(s_buffer) - length);
        if (received > 0) {
            length += received;
            ota->received_bytes += received;
            last_data_us = esp_timer_get_time();
            continue;
        }
        if (received != HTTPD_SOCK_ERR_TIMEOUT) {
            ota->receive_ended = true;  // Klienten lukket forbindelsen
            return 0;
        }
        ota->since_last_data_s = (uint32_t)((esp_timer_get_time() - last_data_us) / 1000000);
        if (interlock_is_blocking(OTA_REFUSED_UPLOAD_TIMEOUT, facts)) {
            return 0;
        }
    }
    ota->since_last_data_s = 0;
    return length;
}

static ota_upload_result_t report_connection_lost(const system_facts_t *facts, cJSON *reasons)
{
    interlock_report(OTA_REFUSED_UPLOAD_TIMEOUT, SENSOR_NONE, facts, reasons);
    interlock_report(OTA_REFUSED_UPLOAD_ABORTED, SENSOR_NONE, facts, reasons);
    return OTA_UPLOAD_CONNECTION_LOST;
}

static void read_file_header(ota_request_facts_t *ota)
{
    esp_image_header_t image_header;
    esp_app_desc_t app_desc;
    memcpy(&image_header, s_buffer, sizeof(image_header));
    memcpy(&app_desc, s_buffer + APP_DESC_OFFSET, sizeof(app_desc));

    ota->image_magic = image_header.magic;
    ota->hash_appended = image_header.hash_appended == 1;
    ota->app_desc_magic = app_desc.magic_word;
    memcpy(ota->project_name, app_desc.project_name, sizeof(ota->project_name));
    memcpy(ota->elf_sha256, app_desc.app_elf_sha256, sizeof(ota->elf_sha256));
    ota->header_read = true;
}

// Sjekker alt samlet, så brukeren ser alle årsakene med én gang.
static bool is_allowed_to_start(const system_facts_t *facts, bool force, cJSON *reasons)
{
    if (!interlock_report_group(GROUP_OTA_START, facts, reasons)) {
        return true;
    }
    if (!force || !interlocks_can_force(GROUP_OTA_START, facts)) {
        return false;
    }
    ESP_LOGW(TAG, "force=1 overstyrer årsakene over. Kravene for godkjenning er de samme.");
    while (cJSON_GetArraySize(reasons) > 0) {
        cJSON_DeleteItemFromArray(reasons, 0);  // Vis bare nye feil hvis noe feiler senere
    }
    return true;
}

// Skriver den første blokken og resten av filen. Håndtaket er fortsatt åpent etterpå.
static ota_upload_result_t write_file(httpd_req_t *req, esp_ota_handle_t handle, size_t length,
                                      system_facts_t *facts, cJSON *reasons)
{
    ota_request_facts_t *ota = &facts->ota_request;
    while (true) {
        ota->flash_write = (call_result_t){.attempted = true, .error = esp_ota_write(handle, s_buffer, length)};
        if (interlock_report(OTA_REFUSED_FLASH_ERROR, SENSOR_NONE, facts, reasons)) {
            return OTA_UPLOAD_REFUSED;
        }
        if (ota->received_bytes >= ota->file_size_bytes) {
            return OTA_UPLOAD_READY;
        }
        length = receive(req, facts, 1);
        if (length == 0) {
            return report_connection_lost(facts, reasons);
        }
    }
}

// Alt er mottatt. Oppstartsvalget endres sist, når alt annet er i orden.
static ota_upload_result_t select_new_firmware(const esp_partition_t *partition, system_facts_t *facts,
                                               const ota_addresses_t *addresses, cJSON *reasons)
{
    ota_request_facts_t *ota = &facts->ota_request;

    ota->state_save = (call_result_t){.attempted = true, .error = ota_info_save_before_ota(facts, addresses)};
    if (interlock_report(OTA_REFUSED_STATE_NOT_SAVED, SENSOR_NONE, facts, reasons)) {
        return OTA_UPLOAD_REFUSED;
    }
    ota->boot_select = (call_result_t){.attempted = true, .error = esp_ota_set_boot_partition(partition)};
    if (interlock_report(OTA_REFUSED_BOOT_SELECT, SENSOR_NONE, facts, reasons)) {
        return OTA_UPLOAD_REFUSED;
    }
    return OTA_UPLOAD_READY;
}

static ota_upload_result_t receive_firmware(httpd_req_t *req, system_facts_t *facts, bool force,
                                            const ota_addresses_t *addresses, cJSON *reasons)
{
    ota_request_facts_t *ota = &facts->ota_request;
    const esp_partition_t *partition = esp_ota_get_next_update_partition(NULL);

    // Uten en partisjon er plassen 0, så OTA_REFUSED_FILE_TOO_LARGE stopper.
    *ota = (ota_request_facts_t){
        .size_known = true,
        .file_size_bytes = req->content_len,
        .partition_size_bytes = partition != NULL ? partition->size : 0,
    };

    // Les filhodet først, så alle kravene kan sjekkes samtidig.
    size_t length = 0;
    if (!interlock_is_blocking(OTA_REFUSED_FILE_TOO_SMALL, facts)) {
        length = receive(req, facts, FILE_HEADER_SIZE);
        if (length == 0) {
            return report_connection_lost(facts, reasons);
        }
        read_file_header(ota);
    }
    if (!is_allowed_to_start(facts, force, reasons)) {
        return OTA_UPLOAD_REFUSED;
    }

    // Fra nå av kan forrige firmware være borte, også hvis opplastingen feiler.
    ota_info_note_previous_overwritten();
    esp_ota_handle_t handle = 0;
    ota->flash_write = (call_result_t){
        .attempted = true,
        .error = esp_ota_begin(partition, OTA_WITH_SEQUENTIAL_WRITES, &handle),
    };
    if (interlock_report(OTA_REFUSED_FLASH_ERROR, SENSOR_NONE, facts, reasons)) {
        return OTA_UPLOAD_REFUSED;
    }

    // BESKYTTER MOT: Opplastingen stopper etter esp_ota_begin().
    // UTEN DETTE:    Minnet til OTA-håndtaket blir ikke frigjort.
    ota_upload_result_t result = write_file(req, handle, length, facts, reasons);
    if (result != OTA_UPLOAD_READY) {
        esp_ota_abort(handle);
        return result;
    }

    // esp_ota_end() frigjør håndtaket, også ved feil, så esp_ota_abort() skal ikke kalles etterpå.
    ota->receive_ended = true;
    ota->image_check = (call_result_t){.attempted = true, .error = esp_ota_end(handle)};
    if (interlock_report(OTA_REFUSED_IMAGE_INVALID, SENSOR_NONE, facts, reasons)) {
        return OTA_UPLOAD_REFUSED;
    }
    return select_new_firmware(partition, facts, addresses, reasons);
}

ota_upload_result_t ota_upload_run(httpd_req_t *req, system_facts_t *facts, bool force,
                                   const ota_addresses_t *addresses, cJSON *reasons)
{
    s_is_active = true;
    ota_upload_result_t result = receive_firmware(req, facts, force, addresses, reasons);
    s_is_active = false;
    return result;
}
