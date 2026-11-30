// =============================================================================
// FORRIGLINGER – grensesnitt
// =============================================================================
// En forrigling er en regel som kan stoppe noe, for eksempel en OTA.
// Alle radene og sjekkene ligger i interlocks.c. Der står det også hvordan man
// legger til en ny. Logg og JSON-svar ligger i interlock_report.c.
// =============================================================================

#pragma once

#include "cJSON.h"
#include "system_facts.h"

typedef enum {
    INTERLOCK_OK = 0,       // Kravet er oppfylt
    INTERLOCK_BLOCKING,     // Stopper noe nå
    INTERLOCK_INACTIVE,     // Gjelder ikke nå
    INTERLOCK_PER_REQUEST,  // Sjekkes bare når noen prøver
} interlock_state_t;

// Gruppen sier hva forriglingen stopper. Hele gruppen sjekkes samlet, så en ny
// rad i for eksempel GROUP_APPROVAL blir et godkjenningskrav med en gang.
typedef enum {
    GROUP_MISSING = 0,   // Raden mangler gruppe. test_rules feiler.
    GROUP_OTA_START,     // Start av OTA
    GROUP_APPROVAL,      // Krav for å godkjenne ny firmware
    GROUP_DEADLINE,      // Krav for å fornye fristen i prøvetiden
    GROUP_TRIAL_ACTION,  // Lagre godkjenningen og fornye fristen. Dette er ikke godkjenningskrav.
    GROUP_RESTART,       // Omstart og rollback
    GROUP_SETTINGS,      // Lagring av innstillinger
    GROUP_BOOT,          // BOOT-knappen
    GROUP_HTTP,          // HTTP-forespørsler
    GROUP_ACK,           // Kvittering fra gatewayen. Stopper ikke målingene.
    GROUP_MEASUREMENT,   // Om sensoren er lest og dataene er ferske, per sensor. Verdien tolkes i Node-RED.
    GROUP_DEVICE,        // Oppstart og drift
} interlock_group_t;

// Samme rekkefølge som i tabellen i interlocks.c.
typedef enum {
    // Start OTA
    OTA_REFUSED_TRIAL_ACTIVE,
    OTA_REFUSED_GATEWAY_ACK_OLD,
    OTA_REFUSED_SAME_AS_ROLLED_BACK,
    OTA_REFUSED_FILE_TOO_SMALL,
    OTA_REFUSED_FILE_TOO_LARGE,
    OTA_REFUSED_BAD_HEADER,
    OTA_REFUSED_WRONG_PROJECT,
    OTA_REFUSED_UPLOAD_TIMEOUT,
    OTA_REFUSED_UPLOAD_ABORTED,
    OTA_REFUSED_FLASH_ERROR,
    OTA_REFUSED_IMAGE_INVALID,
    OTA_REFUSED_STATE_NOT_SAVED,
    OTA_REFUSED_BOOT_SELECT,

    // Godkjenning
    APPROVAL_WAIT_NETWORK,
    APPROVAL_WAIT_GATEWAY_ACK,
    APPROVAL_WAIT_COMPLETE_ACK,
    APPROVAL_WAIT_SENSOR,
    APPROVAL_WAIT_DEVICE,
    APPROVAL_WAIT_SELF_TEST,
    APPROVAL_WAIT_STABLE,
    APPROVAL_SAVE_FAILED,

    // Fornye fristen
    DEADLINE_STOPPED_DEVICE,
    DEADLINE_STOPPED_NETWORK,
    DEADLINE_STOPPED_GATEWAY,
    DEADLINE_STOPPED_SENSOR,
    DEADLINE_STOPPED_NO_CONTACT,
    DEADLINE_RENEW_FAILED,

    // Omstart og rollback
    ROLLBACK_DEADLINE_EXPIRED,
    ROLLBACK_CRASH_LOOP,
    ROLLBACK_UNAVAILABLE,
    ROLLBACK_SAVE_FAILED,
    ROLLBACK_REASON_SAVE_FAILED,
    RESTART_NO_CONTACT,

    // Innstillinger
    SETTINGS_REFUSED_TRIAL_ACTIVE,
    SETTINGS_REFUSED_NVS_UNAVAILABLE,
    SETTINGS_REFUSED_BAD_JSON,
    SETTINGS_REFUSED_UNKNOWN_FIELD,
    SETTINGS_REFUSED_MISSING_FIELD,
    SETTINGS_REFUSED_IP,
    SETTINGS_REFUSED_NETMASK,
    SETTINGS_REFUSED_GATEWAY,
    SETTINGS_REFUSED_USERNAME,
    SETTINGS_REFUSED_PASSWORD_LONG,
    SETTINGS_REFUSED_LOGIN_CHARACTERS,
    SETTINGS_REFUSED_SENSOR,
    SETTINGS_REFUSED_SAVE_FAILED,
    SETTINGS_LOAD_FAILED,

    // BOOT
    BOOT_RELEASED_TOO_EARLY,
    BOOT_RECOVERY_IP_INVALID,
    BOOT_SAVE_FAILED,

    // HTTP
    HTTP_AUTH_FAILED,
    HTTP_CSRF_HEADER_MISSING,
    HTTP_BAD_REQUEST,
    HTTP_NOT_FOUND,
    HTTP_METHOD_NOT_ALLOWED,
    HTTP_TIMEOUT,
    HTTP_LENGTH_REQUIRED,
    HTTP_CONTENT_TOO_LARGE,
    HTTP_URI_TOO_LONG,
    HTTP_HEADERS_TOO_LARGE,
    HTTP_VERSION_NOT_SUPPORTED,
    HTTP_NOT_IMPLEMENTED,
    HTTP_INTERNAL_ERROR,

    // ack
    ACK_REJECTED_BAD_FORMAT,
    ACK_REJECTED_OLD_BOOT,
    ACK_REJECTED_NOT_SENT,

    // Målinger
    SENSOR_NOT_READY,
    SENSOR_READ_FAILED,
    SENSOR_STALE,

    // Oppstart og drift
    DEVICE_START_FAILED,
    SELF_TEST_FAILED,
    PING_NO_REPLY,

    INTERLOCK_COUNT,
} interlock_id_t;

// Resultatet av én forrigling, med alt som trengs for å forklare det.
typedef struct {
    interlock_id_t id;
    sensor_id_t sensor;  // SENSOR_NONE når raden ikke gjelder en sensor
    interlock_state_t state;
    bool force_allowed;
    const char *code;
    const char *checks;
    const char *why;
    char measured[96];
    char required[96];
    char defined_in[112];
} interlock_result_t;

// Første og siste sensor en rad skal sjekkes for. Begge er SENSOR_NONE når raden
// ikke gjelder sensorer, så en løkke fra first til last alltid går minst én gang.
typedef struct {
    sensor_id_t first;
    sensor_id_t last;
} sensor_range_t;

sensor_range_t interlocks_sensors(interlock_id_t id);

interlock_group_t interlocks_group(interlock_id_t id);

/** Om alle feltene i raden er fylt ut, og den har nøyaktig én sjekk. Brukes av test_rules. */
bool interlocks_row_is_complete(interlock_id_t id);

/** Navnet på sensoren i logg og JSON, for eksempel "ads1115_ch0". NULL for SENSOR_NONE. */
const char *sensor_name(sensor_id_t sensor);

/** Kjører sjekken for én rad. Både beslutninger og visning bruker denne. */
interlock_result_t interlocks_evaluate(interlock_id_t id, sensor_id_t sensor, const system_facts_t *facts);

/** Om raden stopper noe nå, for minst én sensor hvis den gjelder sensorer. */
bool interlock_is_blocking(interlock_id_t id, const system_facts_t *facts);

/** Om minst én rad i gruppen stopper noe nå. */
bool interlocks_any_blocking(interlock_group_t group, const system_facts_t *facts);

/** Om alle radene som stopper i gruppen, kan overstyres med force=1. */
bool interlocks_can_force(interlock_group_t group, const system_facts_t *facts);

/** Om minst én rad i gruppen stopper noe nå for denne sensoren. */
bool interlocks_any_blocking_for_sensor(interlock_group_t group, sensor_id_t sensor, const system_facts_t *facts);

/**
 * Om sensoren er i bruk og har en gyldig avlesning som er høyst SENSOR_BEFORE_OTA_MAX_AGE_S gammel.
 * Lagres før OTA (before_ota), og vises på siden før opplasting.
 */
bool sensor_worked_recently(const system_facts_t *facts, sensor_id_t sensor);

/**
 * Om sensoren må virke for at en måling skal være komplett og ny firmware kan godkjennes.
 * Alle sensorer i bruk kreves, unntatt i prøvetiden når sensoren ikke virket før OTA.
 * Godkjenningen, fristen og complete_seq må bruke denne, så de alltid er enige.
 */
bool sensor_is_required(const system_facts_t *facts, sensor_id_t sensor);

/** Skriver for eksempel 192.168.50.2. Adressen er i vertens byterekkefølge. */
void address_as_text(char text[16], uint32_t address);

/** Navnet på tilstanden i JSON, for eksempel "BLOCKING". */
const char *interlock_state_name(interlock_state_t state);

// ---- Rapportering (interlock_report.c) ----

/** Sist gang en rad stoppet noe. Ligger bare i RAM og forsvinner ved omstart. */
typedef struct {
    bool has_blocked;
    int64_t uptime_ms;
    sensor_id_t sensor;
    char measured[96];
} interlock_last_block_t;

/** Lager årsaken som JSON, med samme felt som loggen. Kalleren frigir den. NULL hvis minnet er fullt. */
cJSON *interlock_result_to_json(const interlock_result_t *result);

/** Lager {"error": ..., "reasons": []}. Kalleren frigir svaret med cJSON_Delete(). NULL hvis minnet er fullt. */
cJSON *interlock_create_error(const char *error);

/**
 * Skal brukes hver gang noe kan bli stoppet. Sjekker raden, og hvis den stopper:
 * logger årsaken, husker den og legger den i reasons.
 * reasons er NULL når det ikke finnes noe HTTP-svar. Returnerer true hvis raden stopper.
 */
bool interlock_report(interlock_id_t id, sensor_id_t sensor, const system_facts_t *facts, cJSON *reasons);

/** Som interlock_report(), men for hele gruppen. Tar med alle årsakene, ikke bare den første. */
bool interlock_report_group(interlock_group_t group, const system_facts_t *facts, cJSON *reasons);

/** For tilstander som varer: logger bare når en rad begynner eller slutter å stoppe. Bare for hovedløkken. */
void interlock_log_changes(interlock_group_t group, const system_facts_t *facts);

/** Melder at en driver, task eller tjeneste ikke startet (DEVICE_START_FAILED). */
void interlock_report_start_failure(system_facts_t *facts, const char *part, esp_err_t error);

interlock_last_block_t interlock_get_last_block(interlock_id_t id);
