// =============================================================================
// FAKTA SOM FORRIGLINGENE BRUKER
// =============================================================================
// Resten av firmwaren fyller ut system_facts_t. Forriglingene leser bare herfra,
// og henter aldri noe fra maskinvaren selv. Derfor kan alle reglene testes uten
// gateway, sensorer eller nett.
//
// TO REGLER:
// 1. Nullstilte fakta skal gi det strengeste resultatet. Er en verdi glemt, skal
//    den være ukjent, aldri fersk eller godkjent.
// 2. Passord og Authorization skal aldri ligge her. Bare lengden på passordet og
//    resultatet av innloggingen. Da kan de heller ikke havne i logg eller svar.
// =============================================================================

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"

// ---- Felles typer ----

// Hvor lenge det er siden noe skjedde. Nullstilt betyr at det aldri har skjedd.
// Sekundene rundes OPP, så avrunding aldri får noe til å se ferskere ut.
typedef struct {
    bool known;
    uint32_t seconds;
} age_t;

// Selve grensen er tillatt. En ukjent alder er aldri innenfor.
static inline bool age_is_within(age_t age, uint32_t max_age_s)
{
    return age.known && age.seconds <= max_age_s;
}

// Resultatet av et kall som kan feile. Nullstilt betyr at det ikke er prøvd.
typedef struct {
    bool attempted;
    esp_err_t error;
} call_result_t;

// Om noe virket de siste 60 sekundene før OTA. Den gamle firmwaren lagrer dette.
// Ukjent behandles som at det virket. Det gir den strengeste regelen.
typedef enum {
    BEFORE_OTA_UNKNOWN = 0,
    BEFORE_OTA_WORKED,
    BEFORE_OTA_FAILED,
} before_ota_t;

// ---- Firmware ----

typedef enum {
    FIRMWARE_STATE_UNKNOWN = 0,
    FIRMWARE_ON_TRIAL,
    FIRMWARE_APPROVED,
} firmware_state_t;

typedef struct {
    firmware_state_t state;
    char project_name[32];              // Fra appen som kjører
    uint32_t own_side_stable_s;         // Hvor lenge egen side har vært i orden. 0 = ikke i orden nå. Rundes ned.
    uint32_t since_deadline_renewed_s;  // Tid siden fristen startet eller sist ble fornyet. Rundes ned.
    int64_t deadline_at_ms;             // Oppetiden når fristen utløper. Bare til visning.
    uint32_t crash_count;               // Krasj på rad uten CRASH_STABLE_S mellom
    bool rollback_possible;             // Forrige firmware finnes og er gyldig
    bool rollback_requested;            // Noen prøver rollback nå. Settes før ROLLBACK_UNAVAILABLE sjekkes.
    bool has_rejected_firmware;         // En firmware er rullet tilbake
    uint8_t rejected_elf_sha256[32];
    call_result_t approval_save;
    call_result_t deadline_renewal;
    call_result_t rollback_save;
    call_result_t rollback_reason_save;
} firmware_facts_t;

// ---- Kortet ----

typedef struct {
    bool all_parts_started;    // Alle drivere og nødvendige tasker er startet
    const char *failed_part;   // Siste del som ikke startet, eller NULL
    esp_err_t failed_error;
    age_t self_test_passed_age;
    call_result_t last_self_test;
    bool nvs_available;
    call_result_t settings_load;
} device_facts_t;

// ---- Nettverk og gateway ----

typedef struct {
    bool w5500_responds;
    bool link_up;
    bool has_ip;
    age_t outside_login_age;   // Innlogget forespørsel utenfra. Selvtest og feil innlogging teller ikke.
    age_t ping_reply_age;
    call_result_t last_ping;
} network_facts_t;

typedef struct {
    age_t ack_age;               // Siste gyldige kvittering etter oppstart
    bool complete_ack_received;  // Har kvittert for en komplett måling fra denne oppstarten
    bool tried_since_boot;       // Har sendt ack eller ack=none, også med feil innlogging
    before_ota_t before_ota;
} gateway_facts_t;

// ---- Sensorer ----

typedef enum {
    SENSOR_NONE = -1,  // Forriglingen gjelder ikke en bestemt sensor
    SENSOR_OXYNOR = 0,
    SENSOR_IO_CH0,
    SENSOR_IO_CH1,
    SENSOR_IO_CH2,
    SENSOR_IO_CH3,     // ADS1115 har fire kanaler
    SENSOR_COUNT,
} sensor_id_t;

// En gyldig avlesning handler bare om kommunikasjon, ikke om verdien. Node-RED tolker verdien.
//   ADS1115: Et vellykket I2C-svar med en ny måling fra riktig kanal.
//            Kabelbrudd eller en uvanlig strømverdi er ikke en feil på kortet.
//   Modbus:  Et vanlig svar med riktig adresse, funksjonskode, CRC og antall registre.
//            Timeout og Modbus-feilsvar (exception) er ikke gyldige avlesninger.
// Derfor ligger ingen måleverdier eller grenser for dem her.
typedef struct {
    bool in_use;                   // Slått på i innstillingene
    before_ota_t before_ota;
    age_t valid_reading_age;       // Siste gyldige avlesning etter oppstart
    uint32_t read_count;           // Antall leseforsøk (seq i målesvaret), også de som feilet
    bool last_read_ok;             // Siste forsøk ga en gyldig avlesning
    const char *last_read_error;   // For eksempel "timeout", eller NULL
    uint32_t last_read_age_ms;     // Tid siden siste forsøk, også når det feilet
    uint32_t read_interval_ms;
} sensor_facts_t;

// ---- Én opplasting ----

typedef struct {
    bool size_known;              // Content-Length er lest, så opplastingen har startet
    uint32_t file_size_bytes;
    uint32_t partition_size_bytes;

    bool header_read;             // Første datablokk er lest. Feltene under er fra filen.
    uint8_t image_magic;
    bool hash_appended;
    uint32_t app_desc_magic;
    char project_name[32];        // Kan mangle avsluttende null, siden filen er ukjent
    uint8_t elf_sha256[32];

    uint32_t since_last_data_s;
    bool receive_ended;           // Alt er mottatt, eller forbindelsen er brutt
    uint32_t received_bytes;

    call_result_t flash_write;    // esp_ota_begin() og esp_ota_write()
    call_result_t image_check;    // esp_ota_end()
    call_result_t state_save;     // before_ota i NVS
    call_result_t boot_select;    // esp_ota_set_boot_partition()
} ota_request_facts_t;

// ---- Én lagring av innstillinger ----

// Adressene er i vertens byterekkefølge: 192.168.50.2 = 0xC0A83202.
typedef struct {
    uint32_t ip;
    uint32_t netmask;
    uint32_t gateway;
} network_settings_t;

// Det første feltet med ugyldig verdi for en sensor. field = NULL betyr at alle er gyldige.
typedef struct {
    const char *field;
    double value;
    double min;
    double max;
    const char *limit_name;  // Navnet på grensen i remote_io_limits.h
} sensor_setting_error_t;

typedef struct {
    bool received;
    bool json_valid;                  // Uten gyldig JSON kan ikke feltene under kontrolleres
    const char *unknown_field;        // Første ukjente felt, eller NULL
    const char *missing_field;        // Første felt som mangler eller ikke er tekst, eller NULL
    network_settings_t network;       // IP i bruk
    network_settings_t recovery;      // IP for BOOT 5 s
    uint32_t username_length;
    bool username_has_colon;
    bool login_has_unsupported_character;  // I brukernavnet eller det nye passordet
    bool password_changed;            // false = behold det gamle passordet
    uint32_t password_length;
    sensor_setting_error_t sensor_errors[SENSOR_COUNT];
    call_result_t save;
} settings_request_facts_t;

// ---- Ett BOOT-trykk ----

typedef enum {
    RECOVERY_IP_MISSING = 0,
    RECOVERY_IP_INVALID,  // Finnes, men kan ikke leses eller har feil størrelse
    RECOVERY_IP_VALID,    // Lest uten feil. Adressen ble kontrollert før den ble lagret.
} recovery_ip_state_t;

typedef struct {
    bool released;
    uint32_t held_ms;
    recovery_ip_state_t recovery_ip;
    call_result_t save;
} boot_button_facts_t;

// ---- Én HTTP-forespørsel ----

typedef enum {
    AUTH_MISSING = 0,
    AUTH_INVALID,
    AUTH_VALID,
} auth_state_t;

typedef struct {
    bool received;
    auth_state_t auth;
    bool is_post;
    bool has_csrf_header;
    int error_status;     // HTTP-feilen som stoppet forespørselen, for eksempel 404. 0 = ingen feil.
    const char *detail;   // Hva som ble målt, for eksempel "GET /feil". Aldri query eller headere.
} http_request_facts_t;

typedef struct {
    const char *received_ack;    // Teksten fra ?ack=, eller NULL når den mangler
    const char *boot_id;         // Denne oppstarten, eller NULL før den er laget
    bool any_sent;               // Minst ett målesvar er sendt etter oppstart
    uint32_t highest_sent_seq;
} ack_request_facts_t;

// ---- Alt samlet ----

typedef struct {
    uint32_t uptime_s;
    firmware_facts_t firmware;
    device_facts_t device;
    network_facts_t network;
    gateway_facts_t gateway;
    sensor_facts_t sensors[SENSOR_COUNT];
    ota_request_facts_t ota_request;
    settings_request_facts_t settings_request;
    boot_button_facts_t boot_button;
    http_request_facts_t http_request;
    ack_request_facts_t ack_request;
} system_facts_t;
