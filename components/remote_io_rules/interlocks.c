// =============================================================================
// ALLE FORRIGLINGER
// =============================================================================
// Dette er den eneste oversikten over hva som kan stoppe noe, og hvorfor.
// Beslutninger, feilmeldinger, logg og statusendepunkt bruker den samme tabellen.
//
// FINN UT HVORFOR NOE STOPPES:
//   Søk etter koden fra feilmeldingen, for eksempel OTA_REFUSED_GATEWAY_ACK_OLD.
//   Raden i tabellen nederst viser kravet og hvorfor det finnes. Sjekken over
//   tabellen viser nøyaktig når den stopper.
//
// HØRER SJEKKEN HJEMME HER?
//   - Klarte kortet å lese og sende riktige data? Ja, det er kortets jobb.
//     Eksempel: SENSOR_READ_FAILED, når sensoren ikke svarer.
//   - Hva betyr dataene, eller er verdien rimelig? Nei, det avgjør Node-RED.
//     Eksempel: strøm utenfor 4–20 mA. Kortet sender verdien videre, uten
//     sperre eller varsel.
//   - Andre sperrer brukes bare når fortsettelse kan gi ødelagt firmware, uønsket
//     tilgang, ødelagte innstillinger eller at noen stenges ute.
//   Regler for nye innstillinger skal aldri gjøre lagrede innstillinger ugyldige.
//
// LEGG TIL EN FORRIGLING:
//   1. Legg koden i interlock_id_t i interlocks.h.
//   2. Trenger sjekken en ny verdi? Legg den i system_facts.h. Nullstilt verdi
//      skal gi det strengeste resultatet.
//   3. Trenger den en grense? Legg den i remote_io_limits.h med en begrunnelse.
//   4. Skriv sjekken her, med BESKYTTER MOT og UTEN DETTE.
//   5. Legg raden i tabellen nederst.
//   6. Test den som OK og blokkerende i tests/test_rules/. Testen feiler hvis
//      raden, et felt eller en av de to testene mangler.
//   Gjelder den fornying av fristen, må ota_collect_evidence() også oppdateres.
//   Gjelder den om en sensor kreves, må den bruke sensor_is_required().
//   Gjør alt dette FØR koden som bruker forriglingen tas i bruk.
// =============================================================================

#include "interlocks.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_app_desc.h"
#include "esp_app_format.h"
#include "remote_io_limits.h"

#define INTERLOCKS_FILE "components/remote_io_rules/interlocks.c"
#define LIMITS_FILE     "components/remote_io_rules/include/remote_io_limits.h"

// LIMIT() lager kravet OG stedet det er definert, ut fra navnet på grensen:
//   LIMIT("maks", GATEWAY_ACK_MAX_AGE_S, "s")  gir
//   required   = "maks 60 s"
//   defined_in = ".../remote_io_limits.h: GATEWAY_ACK_MAX_AGE_S"
// Derfor kan feilmeldingen aldri vise en gammel grense.
// VALUE_AS_TEXT() trenger to steg. Med bare ett steg gir C navnet på grensen
// ("GATEWAY_ACK_MAX_AGE_S") i stedet for tallet ("60").
//
// Ordet foran tallet sier hva som skjer akkurat på grensen:
//   "maks" og "minst": selve grensen er tillatt.    "under": selve grensen stopper.
#define AS_TEXT(value)       #value
#define VALUE_AS_TEXT(value) AS_TEXT(value)
#define LIMIT(word, limit, unit)                         \
    .required = word " " VALUE_AS_TEXT(limit) " " unit,  \
    .defined_in = LIMITS_FILE ": " #limit

typedef struct {
    interlock_state_t state;
    char measured[96];
    char required[96];      // Tom = bruk teksten i raden
    char defined_in[112];   // Tom = bruk teksten i raden
} check_result_t;

typedef struct {
    const char *code;
    interlock_group_t group;
    const char *checks;
    const char *why;
    const char *required;
    const char *defined_in;  // NULL = denne filen og koden til raden
    bool force_allowed;
    // Raden skal ha nøyaktig én av disse:
    check_result_t (*check)(const system_facts_t *facts);
    check_result_t (*check_sensor)(const system_facts_t *facts, sensor_id_t sensor);
} interlock_row_t;

// =============================================================================
// Felles hjelpefunksjoner
// =============================================================================

__attribute__((format(printf, 2, 3)))
static check_result_t make_result(bool requirement_met, const char *measured_format, ...)
{
    check_result_t result = {.state = requirement_met ? INTERLOCK_OK : INTERLOCK_BLOCKING};
    va_list args;
    va_start(args, measured_format);
    vsnprintf(result.measured, sizeof(result.measured), measured_format, args);
    va_end(args);
    return result;
}

static check_result_t make_inactive(const char *reason)
{
    check_result_t result = {.state = INTERLOCK_INACTIVE};
    snprintf(result.measured, sizeof(result.measured), "ikke målt (%s)", reason);
    return result;
}

static check_result_t make_per_request(void)
{
    check_result_t result = {.state = INTERLOCK_PER_REQUEST};
    snprintf(result.measured, sizeof(result.measured), "ikke målt (sjekkes når noen prøver)");
    return result;
}

static check_result_t make_not_on_trial(void)
{
    return make_inactive("ingen firmware er på prøve");
}

static check_result_t check_max_age(age_t age, uint32_t max_age_s, const char *why_unknown)
{
    if (!age.known) {
        return make_result(false, "ikke målt (%s)", why_unknown);
    }
    return make_result(age.seconds <= max_age_s, "%" PRIu32 " s", age.seconds);
}

static check_result_t check_call(call_result_t call)
{
    if (!call.attempted) {
        return make_per_request();
    }
    return make_result(call.error == ESP_OK, "%s", esp_err_to_name(call.error));
}

static bool is_on_trial(const system_facts_t *facts)
{
    return facts->firmware.state == FIRMWARE_ON_TRIAL;
}

bool sensor_worked_recently(const system_facts_t *facts, sensor_id_t sensor)
{
    const sensor_facts_t *sensor_facts = &facts->sensors[sensor];
    return sensor_facts->in_use && age_is_within(sensor_facts->valid_reading_age, SENSOR_BEFORE_OTA_MAX_AGE_S);
}

// BESKYTTER MOT: En sensor som allerede var nede, hindrer OTA eller godkjenning av en god firmware.
// UTEN DETTE:    Kortet kan ikke oppdateres før noen har reparert sensoren.
// Er status før OTA ukjent, kreves sensoren. Det er den strengeste regelen.
bool sensor_is_required(const system_facts_t *facts, sensor_id_t sensor)
{
    const sensor_facts_t *sensor_facts = &facts->sensors[sensor];
    bool is_exempt = is_on_trial(facts) && sensor_facts->before_ota == BEFORE_OTA_FAILED;
    return sensor_facts->in_use && !is_exempt;
}

// BESKYTTER MOT: Linjeskift og ugyldige tegn i tekst fra nettverket eller en opplastet fil.
// UTEN DETTE:    En ukjent klient kan lage falske logglinjer eller ødelegge JSON-svaret.
static void copy_printable(char *destination, size_t destination_size, const char *source, size_t source_max)
{
    size_t length = 0;
    while (length < destination_size - 1 && length < source_max && source[length] != '\0') {
        char character = source[length];
        bool is_printable = character >= ' ' && character <= '~';
        destination[length] = is_printable ? character : '?';
        length++;
    }
    destination[length] = '\0';
}

// Nok til å skille to bygg fra hverandre, og kort nok til å sammenligne for hånd.
static void sha256_start_as_text(char text[17], const uint8_t sha256[32])
{
    for (int i = 0; i < 8; i++) {
        snprintf(&text[i * 2], 3, "%02x", sha256[i]);
    }
}

static void age_as_text(char text[20], age_t age)
{
    if (age.known) {
        snprintf(text, 20, "%" PRIu32 " s siden", age.seconds);
    } else {
        snprintf(text, 20, "aldri");
    }
}

// Tiden siden noen sist logget inn utenfra. Har ingen gjort det, telles det fra oppstart.
static uint32_t seconds_without_contact(const system_facts_t *facts)
{
    if (facts->network.outside_login_age.known) {
        return facts->network.outside_login_age.seconds;
    }
    return facts->uptime_s;
}

// =============================================================================
// Start OTA
// =============================================================================

// BESKYTTER MOT: Ny OTA mens firmwaren er på prøve eller tilstanden er ukjent.
// UTEN DETTE:    Den forrige, fungerende versjonen kan bli overskrevet.
static check_result_t check_ota_trial(const system_facts_t *facts)
{
    switch (facts->firmware.state) {
    case FIRMWARE_APPROVED:
        return make_result(true, "godkjent");
    case FIRMWARE_ON_TRIAL:
        return make_result(false, "på prøve");
    default:
        return make_result(false, "ikke målt (OTA-tilstanden kunne ikke leses)");
    }
}

// BESKYTTER MOT: Gatewayen er nede når OTA starter, så ny firmware ikke kan godkjennes.
// UTEN DETTE:    Kortet blir stående på prøve, og et strømbrudd gir rollback av en god versjon.
static check_result_t check_ota_gateway_ack(const system_facts_t *facts)
{
    return check_max_age(facts->gateway.ack_age, GATEWAY_ACK_MAX_AGE_S, "ingen gyldig kvittering etter oppstart");
}

// BESKYTTER MOT: Samme firmware lastes opp igjen etter at den ble rullet tilbake.
// UTEN DETTE:    Kortet kan gå i løkke mellom OTA og rollback.
static check_result_t check_ota_same_as_rolled_back(const system_facts_t *facts)
{
    if (!facts->ota_request.header_read) {
        return make_per_request();
    }

    char new_sha256[17];
    sha256_start_as_text(new_sha256, facts->ota_request.elf_sha256);
    if (!facts->firmware.has_rejected_firmware) {
        return make_result(true, "ELF-SHA-256 %s… (ingen firmware er rullet tilbake)", new_sha256);
    }

    bool is_same = memcmp(facts->ota_request.elf_sha256, facts->firmware.rejected_elf_sha256,
                          sizeof(facts->ota_request.elf_sha256)) == 0;
    char rejected_sha256[17];
    sha256_start_as_text(rejected_sha256, facts->firmware.rejected_elf_sha256);

    check_result_t result = make_result(!is_same, "ELF-SHA-256 %s…", new_sha256);
    snprintf(result.required, sizeof(result.required), "ikke ELF-SHA-256 %s…, som ble rullet tilbake",
             rejected_sha256);
    return result;
}

// BESKYTTER MOT: En fil som er for kort til å inneholde filhodet.
// UTEN DETTE:    Sjekkene av filtype, prosjekt og hash ville brukt data som ikke finnes.
static check_result_t check_ota_file_too_small(const system_facts_t *facts)
{
    if (!facts->ota_request.size_known) {
        return make_per_request();
    }
    const uint32_t min_size = sizeof(esp_image_header_t) + sizeof(esp_image_segment_header_t) + sizeof(esp_app_desc_t);
    check_result_t result = make_result(facts->ota_request.file_size_bytes >= min_size, "%" PRIu32 " B",
                                        facts->ota_request.file_size_bytes);
    snprintf(result.required, sizeof(result.required), "minst %" PRIu32 " B", min_size);
    return result;
}

// BESKYTTER MOT: En fil som er større enn app-partisjonen.
// UTEN DETTE:    Forrige versjon slettes for en fil som aldri kan få plass.
static check_result_t check_ota_file_too_large(const system_facts_t *facts)
{
    if (!facts->ota_request.size_known) {
        return make_per_request();
    }
    check_result_t result = make_result(
        facts->ota_request.file_size_bytes <= facts->ota_request.partition_size_bytes, "%" PRIu32 " B",
        facts->ota_request.file_size_bytes);
    snprintf(result.required, sizeof(result.required), "maks %" PRIu32 " B",
             facts->ota_request.partition_size_bytes);
    return result;
}

// BESKYTTER MOT: En fil som ikke er en ESP-IDF-app, eller en app uten SHA-256.
// UTEN DETTE:    Forrige versjon slettes før feilen oppdages, eller en skadet fil godtas.
static check_result_t check_ota_bad_header(const system_facts_t *facts)
{
    const ota_request_facts_t *ota = &facts->ota_request;
    if (!ota->header_read) {
        return make_per_request();
    }
    bool is_valid = ota->image_magic == ESP_IMAGE_HEADER_MAGIC && ota->app_desc_magic == ESP_APP_DESC_MAGIC_WORD &&
                    ota->hash_appended;
    return make_result(is_valid, "filhode 0x%02x, appbeskrivelse 0x%08" PRIx32 ", hash_appended %d",
                       ota->image_magic, ota->app_desc_magic, ota->hash_appended);
}

// BESKYTTER MOT: En gyldig app for samme kort, men fra et annet prosjekt.
// UTEN DETTE:    Den andre appen kan mangle OTA og BOOT, så kortet må hentes og flashes med USB.
static check_result_t check_ota_wrong_project(const system_facts_t *facts)
{
    if (!facts->ota_request.header_read) {
        return make_per_request();
    }

    const size_t name_size = sizeof(facts->ota_request.project_name);
    bool name_is_known = facts->firmware.project_name[0] != '\0';
    bool is_same = strncmp(facts->ota_request.project_name, facts->firmware.project_name, name_size) == 0;

    char new_name[33];
    char running_name[33];
    copy_printable(new_name, sizeof(new_name), facts->ota_request.project_name, name_size);
    copy_printable(running_name, sizeof(running_name), facts->firmware.project_name, name_size);

    check_result_t result = make_result(name_is_known && is_same, "%s", new_name[0] != '\0' ? new_name : "tomt navn");
    snprintf(result.required, sizeof(result.required), "%s", name_is_known ? running_name : "ukjent prosjektnavn");
    return result;
}

// BESKYTTER MOT: En opplasting som stopper uten at forbindelsen lukkes.
// UTEN DETTE:    Webserveren har bare én task, så gatewayen får ikke hentet målinger.
static check_result_t check_ota_upload_timeout(const system_facts_t *facts)
{
    if (!facts->ota_request.size_known) {
        return make_per_request();
    }
    return make_result(facts->ota_request.since_last_data_s < OTA_RECEIVE_TIMEOUT_S, "%" PRIu32 " s uten data",
                       facts->ota_request.since_last_data_s);
}

// BESKYTTER MOT: Forbindelsen brytes før hele filen er mottatt.
// UTEN DETTE:    Kortet kan prøve å starte en ufullstendig firmware.
static check_result_t check_ota_upload_aborted(const system_facts_t *facts)
{
    if (!facts->ota_request.receive_ended) {
        return make_per_request();
    }
    return make_result(facts->ota_request.received_bytes == facts->ota_request.file_size_bytes,
                       "%" PRIu32 " av %" PRIu32 " B", facts->ota_request.received_bytes,
                       facts->ota_request.file_size_bytes);
}

// BESKYTTER MOT: Feil når OTA starter eller skriver til flash.
// UTEN DETTE:    Kortet kan prøve å starte en ufullstendig firmware.
static check_result_t check_ota_flash_error(const system_facts_t *facts)
{
    return check_call(facts->ota_request.flash_write);
}

// BESKYTTER MOT: En ødelagt fil eller en app for feil chip.
// UTEN DETTE:    Kortet bytter til en firmware som ikke kan starte.
static check_result_t check_ota_image_invalid(const system_facts_t *facts)
{
    return check_call(facts->ota_request.image_check);
}

// BESKYTTER MOT: Opplysningene om hva som virket før OTA, blir ikke lagret.
// UTEN DETTE:    Ny firmware kan ikke skille firmwarefeil fra miljøfeil eller forklare en rollback.
static check_result_t check_ota_state_not_saved(const system_facts_t *facts)
{
    return check_call(facts->ota_request.state_save);
}

// BESKYTTER MOT: Valget av ny oppstartspartisjon blir ikke lagret.
// UTEN DETTE:    Siden sier at OTA er klar, men kortet starter den gamle firmwaren.
static check_result_t check_ota_boot_select(const system_facts_t *facts)
{
    return check_call(facts->ota_request.boot_select);
}

// =============================================================================
// Godkjenning av ny firmware
// =============================================================================

// BESKYTTER MOT: Ny firmware godkjennes uten at nettverket virker.
// UTEN DETTE:    Kortet kan bli utilgjengelig uten mulighet for rollback.
static check_result_t check_approval_network(const system_facts_t *facts)
{
    if (!is_on_trial(facts)) {
        return make_not_on_trial();
    }
    return make_result(facts->network.link_up && facts->network.has_ip, "link %s, IP %s",
                       facts->network.link_up ? "oppe" : "nede", facts->network.has_ip ? "oppe" : "mangler");
}

// BESKYTTER MOT: Gatewayen får ikke lenger svar fra den nye firmwaren.
// UTEN DETTE:    En firmware som ikke leverer målinger, kan bli godkjent.
static check_result_t check_approval_gateway_ack(const system_facts_t *facts)
{
    if (!is_on_trial(facts)) {
        return make_not_on_trial();
    }
    return check_max_age(facts->gateway.ack_age, GATEWAY_ACK_MAX_AGE_S, "ingen gyldig kvittering etter oppstart");
}

// BESKYTTER MOT: Gatewayen får svar, men aldri et svar der alle påkrevde sensorer har gyldige data.
// UTEN DETTE:    Kjeden fra de påkrevde sensorene til gatewayen blir ikke testet før godkjenning.
static check_result_t check_approval_complete_ack(const system_facts_t *facts)
{
    if (!is_on_trial(facts)) {
        return make_not_on_trial();
    }
    return make_result(facts->gateway.complete_ack_received, "%s",
                       facts->gateway.complete_ack_received ? "kvittert" : "ikke kvittert");
}

// BESKYTTER MOT: Ny firmware klarer ikke å lese en sensor som virket før OTA.
// UTEN DETTE:    En firmware med for eksempel feil baudrate kan bli godkjent.
// Kjent ulempe: var sensoren allerede nede, oppdages ikke en ny lesefeil for den her.
static check_result_t check_approval_sensor(const system_facts_t *facts, sensor_id_t sensor)
{
    if (!is_on_trial(facts)) {
        return make_not_on_trial();
    }
    if (!facts->sensors[sensor].in_use) {
        return make_inactive("sensoren er ikke i bruk");
    }
    if (!sensor_is_required(facts, sensor)) {
        return make_inactive("virket ikke før OTA, så den kreves ikke");
    }
    bool has_valid_reading = facts->sensors[sensor].valid_reading_age.known;
    return make_result(has_valid_reading, "%s", has_valid_reading ? "gyldig avlesning" : "ingen gyldig avlesning");
}

// BESKYTTER MOT: W5500, en driver eller en task startet ikke.
// UTEN DETTE:    En firmware som bare virker delvis, kan bli godkjent.
static check_result_t check_approval_device(const system_facts_t *facts)
{
    if (!is_on_trial(facts)) {
        return make_not_on_trial();
    }
    if (facts->device.failed_part != NULL) {
        return make_result(false, "%s startet ikke (%s)", facts->device.failed_part,
                           esp_err_to_name(facts->device.failed_error));
    }
    return make_result(facts->device.all_parts_started && facts->network.w5500_responds, "deler %s, W5500 %s",
                       facts->device.all_parts_started ? "startet" : "ikke startet ennå",
                       facts->network.w5500_responds ? "svarer" : "svarer ikke");
}

// BESKYTTER MOT: Webserver, innlogging eller JSON svikter, men nettverket virker.
// UTEN DETTE:    Vi kan ikke stole på at kortet kan brukes eller oppdateres etterpå.
static check_result_t check_approval_self_test(const system_facts_t *facts)
{
    if (!is_on_trial(facts)) {
        return make_not_on_trial();
    }
    return check_max_age(facts->device.self_test_passed_age, SELF_TEST_MAX_AGE_S, "selvtesten er ikke bestått ennå");
}

// BESKYTTER MOT: Firmwaren virker rett etter oppstart, men svikter kort tid etterpå.
// UTEN DETTE:    En ustabil firmware kan bli godkjent, og rollback i prøvetiden er ikke lenger mulig.
static check_result_t check_approval_stable(const system_facts_t *facts)
{
    if (!is_on_trial(facts)) {
        return make_not_on_trial();
    }
    return make_result(facts->firmware.own_side_stable_s >= TRIAL_STABLE_S, "%" PRIu32 " s",
                       facts->firmware.own_side_stable_s);
}

// BESKYTTER MOT: Godkjenningen blir ikke lagret i otadata.
// UTEN DETTE:    Siden sier at firmwaren er godkjent, men neste omstart gir rollback.
static check_result_t check_approval_save_failed(const system_facts_t *facts)
{
    if (!is_on_trial(facts)) {
        return make_not_on_trial();
    }
    return check_call(facts->firmware.approval_save);
}

// =============================================================================
// Fornye fristen
// =============================================================================
// Fristen fornyes bare når alt som mangler, kan forklares med miljøet.
// Er noe uklart, stopper sjekken. Da utløper fristen, og kortet går tilbake.

// BESKYTTER MOT: Fristen fornyes selv om kortet, webserveren eller en task svikter.
// UTEN DETTE:    En firmware som ikke virker, kan bli værende på prøve.
static check_result_t check_deadline_device(const system_facts_t *facts)
{
    if (!is_on_trial(facts)) {
        return make_not_on_trial();
    }
    return make_result(facts->firmware.own_side_stable_s >= TRIAL_STABLE_S, "egen side i orden i %" PRIu32 " s",
                       facts->firmware.own_side_stable_s);
}

// BESKYTTER MOT: En feil i nettverkskoden ser ut som en feil på kabelen eller nettet.
// UTEN DETTE:    Kortet fortsetter å vente på et nett som firmwaren selv har ødelagt.
static check_result_t check_deadline_network(const system_facts_t *facts)
{
    if (!is_on_trial(facts)) {
        return make_not_on_trial();
    }

    const network_facts_t *network = &facts->network;
    if (!network->w5500_responds) {
        return make_result(false, "W5500 svarer ikke");
    }
    if (!network->link_up) {
        return make_result(true, "linken er nede, men W5500 svarer");
    }
    if (!network->has_ip) {
        return make_result(false, "linken er oppe, men fast IP mangler");
    }
    if (facts->gateway.ack_age.known) {
        return make_result(true, "gatewayen har kvittert etter oppstart");
    }

    char login_text[20];
    char ping_text[20];
    age_as_text(login_text, network->outside_login_age);
    age_as_text(ping_text, network->ping_reply_age);
    bool network_works = age_is_within(network->outside_login_age, PING_MAX_AGE_S) ||
                         age_is_within(network->ping_reply_age, PING_MAX_AGE_S);
    return make_result(network_works, "innlogging utenfra: %s, ping-svar: %s", login_text, ping_text);
}

// BESKYTTER MOT: En unntatt sensor brukes som forklaring på at ingen komplett måling er kvittert.
// UTEN DETTE:    Den kan skjule en feil i målesvaret, så kortet venter for alltid.
// Bare påkrevde sensorer påvirker complete_seq, så bare de kan forklare det.
static bool any_required_sensor_has_read_error(const system_facts_t *facts)
{
    for (int sensor = 0; sensor < SENSOR_COUNT; sensor++) {
        if (sensor_is_required(facts, sensor) &&
            interlocks_any_blocking_for_sensor(GROUP_MEASUREMENT, sensor, facts)) {
            return true;
        }
    }
    return false;
}

// BESKYTTER MOT: En feil i API-et, innloggingen eller målesvaret ser ut som en gatewayfeil.
// UTEN DETTE:    Kortet fortsetter å vente på en gateway som firmwaren selv stenger ute.
static check_result_t check_deadline_gateway(const system_facts_t *facts)
{
    if (!is_on_trial(facts)) {
        return make_not_on_trial();
    }

    const gateway_facts_t *gateway = &facts->gateway;
    if (age_is_within(gateway->ack_age, GATEWAY_ACK_MAX_AGE_S)) {
        if (gateway->complete_ack_received) {
            return make_result(true, "kvitterer for komplette målinger");
        }
        // Gatewayen virker. Da er lesefeil på en påkrevd sensor den eneste gode forklaringen.
        // Om sensorfeilen skyldes miljøet, avgjør DEADLINE_STOPPED_SENSOR.
        bool sensor_explains_it = any_required_sensor_has_read_error(facts);
        return make_result(sensor_explains_it, "kvitterer, men ikke for en komplett måling. Påkrevde sensorer: %s",
                           sensor_explains_it ? "lesefeil" : "ingen feil");
    }
    if (gateway->ack_age.known) {
        return make_result(true, "kvitterte for %" PRIu32 " s siden, men ble borte", gateway->ack_age.seconds);
    }
    if (gateway->before_ota == BEFORE_OTA_FAILED) {
        return make_result(true, "kvitterte ikke før OTA heller");
    }
    return make_result(!gateway->tried_since_boot, "%s",
                       gateway->tried_since_boot ? "prøver, men kvitterer ikke" : "har ikke prøvd etter oppstart");
}

// BESKYTTER MOT: En firmwarefeil, for eksempel feil baudrate, ser ut som en sensorfeil.
// UTEN DETTE:    Kortet fortsetter å vente på en sensor som firmwaren ikke klarer å lese.
static check_result_t check_deadline_sensor(const system_facts_t *facts, sensor_id_t sensor)
{
    if (!is_on_trial(facts)) {
        return make_not_on_trial();
    }

    const sensor_facts_t *sensor_facts = &facts->sensors[sensor];
    if (!sensor_facts->in_use) {
        return make_inactive("sensoren er ikke i bruk");
    }
    if (sensor_facts->valid_reading_age.known) {
        return make_result(true, "har gitt en gyldig avlesning etter oppstart");
    }
    switch (sensor_facts->before_ota) {
    case BEFORE_OTA_FAILED:
        return make_result(true, "virket ikke før OTA heller");
    case BEFORE_OTA_WORKED:
        return make_result(false, "virket før OTA, men ikke etterpå");
    default:
        return make_result(false, "virker ikke, og status før OTA er ukjent");
    }
}

// BESKYTTER MOT: En firmwarefeil ser ut som en frakoblet kabel, og kortet venter for alltid.
// UTEN DETTE:    Feilen kan stenge dere ute til noen kommer med USB-kabel.
static check_result_t check_deadline_no_contact(const system_facts_t *facts)
{
    if (!is_on_trial(facts)) {
        return make_not_on_trial();
    }
    uint32_t no_contact_s = seconds_without_contact(facts);
    return make_result(no_contact_s <= TRIAL_NO_CONTACT_MAX_S, "%" PRIu32 " s uten kontakt", no_contact_s);
}

// BESKYTTER MOT: Tidtakeren for fristen godtar ikke en ny frist.
// UTEN DETTE:    Kortet går tilbake uten at noen ser hvorfor fristen ikke ble fornyet.
static check_result_t check_deadline_renew_failed(const system_facts_t *facts)
{
    if (!is_on_trial(facts)) {
        return make_not_on_trial();
    }
    return check_call(facts->firmware.deadline_renewal);
}

// =============================================================================
// Omstart og rollback
// =============================================================================

// BESKYTTER MOT: Firmwaren kjører, men blir aldri godkjent.
// UTEN DETTE:    Bootloaderen går bare tilbake ved omstart, så kortet blir stående med feilen.
static check_result_t check_rollback_deadline(const system_facts_t *facts)
{
    if (!is_on_trial(facts)) {
        return make_not_on_trial();
    }
    return make_result(facts->firmware.since_deadline_renewed_s < TRIAL_DEADLINE_S, "%" PRIu32 " s",
                       facts->firmware.since_deadline_renewed_s);
}

// BESKYTTER MOT: En godkjent firmware som begynner å krasje.
// UTEN DETTE:    Kortet krasjer om og om igjen. Bootloaderen går ikke tilbake etter godkjenning.
static check_result_t check_rollback_crash_loop(const system_facts_t *facts)
{
    if (is_on_trial(facts)) {
        return make_inactive("i prøvetiden gir hver omstart rollback");
    }
    return make_result(facts->firmware.crash_count < CRASH_LIMIT, "%" PRIu32 " krasj på rad",
                       facts->firmware.crash_count);
}

// BESKYTTER MOT: Rollback til en partisjon som er tom eller ødelagt.
// UTEN DETTE:    Kortet kan stå uten noen firmware som starter.
// Sjekkes bare når noen prøver. Etter USB-opplasting finnes det normalt ingen forrige
// firmware, og uten dette ville det sett ut som om noe ble stoppet.
static check_result_t check_rollback_unavailable(const system_facts_t *facts)
{
    if (!facts->firmware.rollback_requested) {
        return make_per_request();
    }
    return make_result(facts->firmware.rollback_possible, "%s",
                       facts->firmware.rollback_possible ? "forrige firmware er gyldig"
                                                         : "ingen gyldig forrige firmware er funnet");
}

// BESKYTTER MOT: Valget av forrige firmware blir ikke lagret.
// UTEN DETTE:    Kortet melder om en rollback som ikke skjedde.
static check_result_t check_rollback_save_failed(const system_facts_t *facts)
{
    return check_call(facts->firmware.rollback_save);
}

// BESKYTTER MOT: Årsaken til en rollback blir ikke lagret.
// UTEN DETTE:    Den mangler etterpå, og ingen ser at lagringen feilet.
static check_result_t check_rollback_reason_save_failed(const system_facts_t *facts)
{
    return check_call(facts->firmware.rollback_reason_save);
}

// BESKYTTER MOT: W5500 eller nettverkskoden henger uten at linken går ned.
// UTEN DETTE:    Kortet er utilgjengelig til noen bryter strømmen.
static check_result_t check_restart_no_contact(const system_facts_t *facts)
{
    if (facts->firmware.state != FIRMWARE_APPROVED) {
        return make_inactive("gjelder bare godkjent firmware");
    }
    uint32_t no_contact_s = seconds_without_contact(facts);
    return make_result(no_contact_s < NO_CONTACT_RESTART_S, "%" PRIu32 " s uten kontakt", no_contact_s);
}

// =============================================================================
// Innstillinger
// =============================================================================

// Feltene kan bare kontrolleres når innstillingene er mottatt som gyldig JSON.
// Ugyldig JSON har sin egen forrigling.
static bool can_check_settings(const system_facts_t *facts)
{
    return facts->settings_request.received && facts->settings_request.json_valid;
}

// Verdiene kan bare kontrolleres når alle feltene er med. Ellers ville et felt som
// mangler, også gitt feilmeldinger om verdier brukeren ikke har skrevet.
static bool can_check_values(const system_facts_t *facts)
{
    return can_check_settings(facts) && facts->settings_request.missing_field == NULL;
}

// Masken må være sammenhengende og ha plass til både kortet og gatewayen (maks /30).
static bool is_valid_netmask(uint32_t netmask)
{
    uint32_t host_bits = ~netmask;
    bool is_contiguous = (host_bits & (host_bits + 1)) == 0;
    return netmask != 0 && is_contiguous && host_bits >= 3;
}

// Om adressen kan brukes av én enhet. Er masken ugyldig, kontrolleres bare første tall.
// Masken har sin egen forrigling, så samme feil ikke meldes to ganger.
static bool is_usable_address(uint32_t address, uint32_t netmask)
{
    uint32_t first_number = address >> 24;
    if (first_number == 0 || first_number == 127 || first_number >= 224) {
        return false;  // "dette nettet", loopback, multicast og reserverte adresser
    }
    if (!is_valid_netmask(netmask)) {
        return true;
    }
    uint32_t host_bits = ~netmask;
    uint32_t host = address & host_bits;
    return host != 0 && host != host_bits;  // verken nettadresse eller broadcast
}

static bool has_valid_ip(const network_settings_t *network)
{
    return is_usable_address(network->ip, network->netmask);
}

static bool has_valid_gateway(const network_settings_t *network)
{
    if (!is_usable_address(network->gateway, network->netmask) || network->gateway == network->ip) {
        return false;
    }
    if (!is_valid_netmask(network->netmask)) {
        return true;
    }
    return (network->ip & network->netmask) == (network->gateway & network->netmask);
}

void address_as_text(char text[16], uint32_t address)
{
    snprintf(text, 16, "%u.%u.%u.%u", (unsigned)(address >> 24) & 0xFF, (unsigned)(address >> 16) & 0xFF,
             (unsigned)(address >> 8) & 0xFF, (unsigned)address & 0xFF);
}

// Viser adressen for begge nettverkene og hvilke som er ugyldige.
static check_result_t check_two_addresses(uint32_t network_address, bool network_ok,
                                          uint32_t recovery_address, bool recovery_ok)
{
    char network_text[16];
    char recovery_text[16];
    address_as_text(network_text, network_address);
    address_as_text(recovery_text, recovery_address);
    return make_result(network_ok && recovery_ok, "nettverk %s%s, BOOT 5 s %s%s",
                       network_text, network_ok ? "" : " (ugyldig)",
                       recovery_text, recovery_ok ? "" : " (ugyldig)");
}

// BESKYTTER MOT: Innstillinger lagres i prøvetiden eller når OTA-tilstanden er ukjent.
// UTEN DETTE:    Lagringen starter kortet på nytt, og omstart i prøvetiden gir rollback.
//                Da kan den gamle firmwaren få innstillinger den ikke kan lese.
static check_result_t check_settings_trial(const system_facts_t *facts)
{
    return check_ota_trial(facts);
}

// BESKYTTER MOT: Innstillinger endres når NVS ikke kan brukes.
// UTEN DETTE:    Endringene ser ut til å virke, men forsvinner ved omstart.
static check_result_t check_settings_nvs(const system_facts_t *facts)
{
    return make_result(facts->device.nvs_available, "%s",
                       facts->device.nvs_available ? "tilgjengelig" : "ikke tilgjengelig");
}

// BESKYTTER MOT: JSON som er ødelagt eller ufullstendig.
// UTEN DETTE:    Bare noen av innstillingene kan bli brukt, uten at noen ser det.
static check_result_t check_settings_json(const system_facts_t *facts)
{
    if (!facts->settings_request.received) {
        return make_per_request();
    }
    return make_result(facts->settings_request.json_valid, "%s",
                       facts->settings_request.json_valid ? "gyldig JSON" : "ugyldig JSON");
}

// Felles for ukjente felt og felt som mangler. field = NULL betyr at alt er i orden.
static check_result_t check_field_problem(const system_facts_t *facts, const char *field)
{
    if (!can_check_settings(facts)) {
        return make_per_request();
    }
    if (field == NULL) {
        return make_result(true, "ingen");
    }
    char field_text[64];
    copy_printable(field_text, sizeof(field_text), field, SIZE_MAX);
    return make_result(false, "%s", field_text);
}

// BESKYTTER MOT: En skrivefeil i et feltnavn.
// UTEN DETTE:    Feltet blir ignorert, og brukeren tror at endringen er lagret.
static check_result_t check_settings_unknown_field(const system_facts_t *facts)
{
    return check_field_problem(facts, facts->settings_request.unknown_field);
}

// BESKYTTER MOT: Et felt mangler i forespørselen.
// UTEN DETTE:    Feltet kan få en standardverdi som brukeren ikke har valgt.
static check_result_t check_settings_missing_field(const system_facts_t *facts)
{
    return check_field_problem(facts, facts->settings_request.missing_field);
}

// BESKYTTER MOT: En IP som ikke kan brukes av kortet, for eksempel en broadcast-adresse.
// UTEN DETTE:    Kortet kan ikke nås etter omstart.
static check_result_t check_settings_ip(const system_facts_t *facts)
{
    if (!can_check_values(facts)) {
        return make_per_request();
    }
    const network_settings_t *network = &facts->settings_request.network;
    const network_settings_t *recovery = &facts->settings_request.recovery;
    return check_two_addresses(network->ip, has_valid_ip(network), recovery->ip, has_valid_ip(recovery));
}

// BESKYTTER MOT: En nettmaske med hull, eller en uten plass til både kortet og gatewayen.
// UTEN DETTE:    Kortet kan ikke nås etter omstart.
static check_result_t check_settings_netmask(const system_facts_t *facts)
{
    if (!can_check_values(facts)) {
        return make_per_request();
    }
    uint32_t network_mask = facts->settings_request.network.netmask;
    uint32_t recovery_mask = facts->settings_request.recovery.netmask;
    return check_two_addresses(network_mask, is_valid_netmask(network_mask),
                               recovery_mask, is_valid_netmask(recovery_mask));
}

// BESKYTTER MOT: En gateway utenfor subnettet, eller med samme adresse som kortet.
// UTEN DETTE:    Kortet kan ikke nås fra andre nett.
static check_result_t check_settings_gateway(const system_facts_t *facts)
{
    if (!can_check_values(facts)) {
        return make_per_request();
    }
    const network_settings_t *network = &facts->settings_request.network;
    const network_settings_t *recovery = &facts->settings_request.recovery;
    return check_two_addresses(network->gateway, has_valid_gateway(network),
                               recovery->gateway, has_valid_gateway(recovery));
}

// BESKYTTER MOT: Et brukernavn som er tomt, for langt eller har kolon.
// UTEN DETTE:    Ingen kan logge inn. Basic Auth bruker kolon foran passordet, og NVS har begrenset plass.
static check_result_t check_settings_username(const system_facts_t *facts)
{
    if (!can_check_values(facts)) {
        return make_per_request();
    }
    const settings_request_facts_t *settings = &facts->settings_request;
    bool length_is_valid = settings->username_length > 0 && settings->username_length <= USERNAME_MAX_LENGTH;
    return make_result(length_is_valid && !settings->username_has_colon, "%" PRIu32 " tegn, %s kolon",
                       settings->username_length, settings->username_has_colon ? "med" : "uten");
}

// BESKYTTER MOT: Et passord det ikke er plass til i NVS.
// UTEN DETTE:    Passordet kan bli kuttet, slik at ingen kan logge inn.
// Det finnes ingen minstelengde. Utvikleren velger lengden, og et tomt felt beholder det gamle passordet.
static check_result_t check_settings_password_long(const system_facts_t *facts)
{
    if (!can_check_values(facts) || !facts->settings_request.password_changed) {
        return make_per_request();
    }
    return make_result(facts->settings_request.password_length <= PASSWORD_MAX_LENGTH, "%" PRIu32 " tegn",
                       facts->settings_request.password_length);
}

// BESKYTTER MOT: For eksempel æ, ø og å, som klienter kan kode på ulike måter i Basic Auth.
// UTEN DETTE:    Innloggingen virker i én nettleser, men kanskje ikke i en annen eller i gatewayen.
static check_result_t check_settings_login_characters(const system_facts_t *facts)
{
    if (!can_check_values(facts)) {
        return make_per_request();
    }
    bool has_unsupported = facts->settings_request.login_has_unsupported_character;
    return make_result(!has_unsupported, "%s", has_unsupported ? "har tegn som ikke støttes" : "alle tegn støttes");
}

// BESKYTTER MOT: En innstilling som hindrer kortet i å kommunisere med sensoren, for eksempel
//                en ugyldig Modbus-adresse.
// UTEN DETTE:    Sensoren gir bare lesefeil etter omstart, og det er vanskelig å se hvorfor.
// Kortet skal ikke ha grenser for prosessverdier. Det hører til Node-RED.
// Tas i bruk når ADS1115 og RS485/OXYnor legges til. Til da er sensor_errors alltid tom.
static check_result_t check_settings_sensor(const system_facts_t *facts, sensor_id_t sensor)
{
    if (!can_check_settings(facts)) {
        return make_per_request();
    }
    const sensor_setting_error_t *error = &facts->settings_request.sensor_errors[sensor];
    if (error->field == NULL) {
        return make_result(true, "alle felt er gyldige");
    }
    char field_text[32];
    copy_printable(field_text, sizeof(field_text), error->field, SIZE_MAX);
    check_result_t result = make_result(false, "%s = %g", field_text, error->value);
    snprintf(result.required, sizeof(result.required), "%g til %g", error->min, error->max);
    if (error->limit_name != NULL) {
        snprintf(result.defined_in, sizeof(result.defined_in), LIMITS_FILE ": %s", error->limit_name);
    }
    return result;
}

// BESKYTTER MOT: Lagringen av innstillinger feiler.
// UTEN DETTE:    Siden sier at noe er lagret når det ikke er det.
static check_result_t check_settings_save_failed(const system_facts_t *facts)
{
    return check_call(facts->settings_request.save);
}

// BESKYTTER MOT: Lagrede innstillinger mangler, er ødelagt eller ugyldige ved oppstart.
// UTEN DETTE:    Kortet bruker standardverdier uten at noen forstår hvorfor.
static check_result_t check_settings_load_failed(const system_facts_t *facts)
{
    if (!facts->device.settings_load.attempted) {
        return make_inactive("innstillingene er ikke lest ennå");
    }
    return check_call(facts->device.settings_load);
}

// =============================================================================
// BOOT-knappen
// =============================================================================

// BESKYTTER MOT: Noen kommer borti BOOT eller slipper den for tidlig.
// UTEN DETTE:    IP-en kan endres ved et uhell, slik at kortet ikke kan nås.
static check_result_t check_boot_released_too_early(const system_facts_t *facts)
{
    if (!facts->boot_button.released) {
        return make_per_request();
    }
    return make_result(facts->boot_button.held_ms >= BOOT_RECOVERY_HOLD_MS, "%" PRIu32 " ms",
                       facts->boot_button.held_ms);
}

// BESKYTTER MOT: IP-en for BOOT 5 s mangler eller kan ikke leses.
// UTEN DETTE:    Ingen ser hvorfor kortet bruker fabrikk-IP-en i stedet.
// Adressen ble kontrollert før den ble lagret, og kontrolleres ikke på nytt her.
static check_result_t check_boot_recovery_ip(const system_facts_t *facts)
{
    const boot_button_facts_t *boot = &facts->boot_button;
    bool uses_recovery_ip = boot->held_ms >= BOOT_RECOVERY_HOLD_MS && boot->held_ms < BOOT_FACTORY_HOLD_MS;
    if (!boot->released || !uses_recovery_ip) {
        return make_per_request();
    }
    switch (boot->recovery_ip) {
    case RECOVERY_IP_VALID:
        return make_result(true, "lest uten feil");
    case RECOVERY_IP_INVALID:
        return make_result(false, "kan ikke leses eller har feil størrelse");
    default:
        return make_result(false, "mangler");
    }
}

// BESKYTTER MOT: IP-en fra BOOT blir ikke lagret.
// UTEN DETTE:    LED-en viser at IP-en er endret, men kortet bruker den gamle etter omstart.
static check_result_t check_boot_save_failed(const system_facts_t *facts)
{
    return check_call(facts->boot_button.save);
}

// =============================================================================
// HTTP
// =============================================================================

// BESKYTTER MOT: Forespørsler uten gyldig innlogging.
// UTEN DETTE:    Alle på nettet kan lese innstillinger og bytte firmware.
static check_result_t check_http_auth(const system_facts_t *facts)
{
    if (!facts->http_request.received) {
        return make_per_request();
    }
    switch (facts->http_request.auth) {
    case AUTH_VALID:
        return make_result(true, "gyldig");
    case AUTH_INVALID:
        return make_result(false, "ugyldig");
    default:
        return make_result(false, "mangler");
    }
}

// BESKYTTER MOT: En annen nettside får nettleseren til å sende en POST (CSRF).
// UTEN DETTE:    Siden kan bruke den lagrede innloggingen til å endre innstillinger eller rulle tilbake.
static check_result_t check_http_csrf(const system_facts_t *facts)
{
    if (!facts->http_request.received || !facts->http_request.is_post) {
        return make_per_request();
    }
    return make_result(facts->http_request.has_csrf_header, "%s",
                       facts->http_request.has_csrf_header ? "riktig header" : "mangler eller har feil verdi");
}

// Felles for HTTP-feilene. Hver rad gjelder én statuskode.
static check_result_t check_http_status(const system_facts_t *facts, int status)
{
    if (!facts->http_request.received) {
        return make_per_request();
    }
    if (facts->http_request.error_status != status) {
        return make_result(true, "ikke denne feilen");
    }
    if (facts->http_request.detail == NULL) {
        return make_result(false, "ikke målt (HTTP %d uten flere opplysninger)", status);
    }
    char detail[64];
    copy_printable(detail, sizeof(detail), facts->http_request.detail, SIZE_MAX);
    return make_result(false, "%s", detail);
}

// BESKYTTER MOT: En forespørsel kortet ikke kan tolke.
// UTEN DETTE:    Klienten får en feil uten forklaring, eller forespørselen tolkes feil.
static check_result_t check_http_bad_request(const system_facts_t *facts)
{
    return check_http_status(facts, 400);
}

// BESKYTTER MOT: En adresse som ikke finnes, for eksempel etter en skrivefeil i gatewayen.
// UTEN DETTE:    Det ser ut som om kortet ikke virker.
static check_result_t check_http_not_found(const system_facts_t *facts)
{
    return check_http_status(facts, 404);
}

// BESKYTTER MOT: Riktig adresse, men feil metode, for eksempel GET i stedet for POST.
// UTEN DETTE:    Det er vanskelig å se at bare metoden er feil.
static check_result_t check_http_method_not_allowed(const system_facts_t *facts)
{
    return check_http_status(facts, 405);
}

// BESKYTTER MOT: En klient som starter en forespørsel, men ikke fullfører den.
// UTEN DETTE:    Den kan holde webserveren opptatt, så gatewayen ikke får svar.
static check_result_t check_http_timeout(const system_facts_t *facts)
{
    return check_http_status(facts, 408);
}

// BESKYTTER MOT: En POST uten oppgitt størrelse.
// UTEN DETTE:    Kortet vet ikke om alt er mottatt, eller om filen får plass.
static check_result_t check_http_length_required(const system_facts_t *facts)
{
    return check_http_status(facts, 411);
}

// BESKYTTER MOT: Mer data enn endepunktet kan ta imot.
// UTEN DETTE:    Minnet kan bli fullt, så kortet krasjer.
static check_result_t check_http_content_too_large(const system_facts_t *facts)
{
    return check_http_status(facts, 413);
}

// BESKYTTER MOT: En adresse som er lengre enn webserveren har plass til.
// UTEN DETTE:    Adressen kan bli kuttet, eller klienten får en feil uten forklaring.
static check_result_t check_http_uri_too_long(const system_facts_t *facts)
{
    return check_http_status(facts, 414);
}

// BESKYTTER MOT: For store HTTP-headere, for eksempel på grunn av mange informasjonskapsler.
// UTEN DETTE:    Innloggingen kan feile uten at noen ser at headerne er årsaken.
static check_result_t check_http_headers_too_large(const system_facts_t *facts)
{
    return check_http_status(facts, 431);
}

// BESKYTTER MOT: En HTTP-versjon webserveren ikke støtter.
// UTEN DETTE:    Klienten får en feil uten forklaring.
static check_result_t check_http_version(const system_facts_t *facts)
{
    return check_http_status(facts, 505);
}

// BESKYTTER MOT: En HTTP-metode webserveren ikke støtter.
// UTEN DETTE:    Klienten får en feil uten forklaring.
static check_result_t check_http_not_implemented(const system_facts_t *facts)
{
    return check_http_status(facts, 501);
}

// BESKYTTER MOT: En feil på kortet, for eksempel for lite minne til svaret.
// UTEN DETTE:    Klienten kan få et tomt eller ufullstendig svar som ser riktig ut.
static check_result_t check_http_internal_error(const system_facts_t *facts)
{
    return check_http_status(facts, 500);
}

// =============================================================================
// Kvittering (ack)
// =============================================================================

#define BOOT_ID_LENGTH 8

typedef enum {
    ACK_MISSING,       // Forespørselen har ingen ack, for eksempel fra nettleseren
    ACK_NONE,          // ack=none: gatewayens første forespørsel
    ACK_BAD_FORMAT,
    ACK_WELL_FORMED,   // <boot_id>-<nummer>
} ack_format_t;

typedef struct {
    ack_format_t format;
    uint32_t seq;      // Bare gyldig med ACK_WELL_FORMED
} parsed_ack_t;

// Leser "<boot_id>-<nummer>". Nummeret må bare ha sifre og få plass i 32 bit.
// sscanf() brukes ikke, siden den også godtar fortegn, mellomrom og for store tall.
static parsed_ack_t parse_ack(const char *ack)
{
    const parsed_ack_t bad_format = {.format = ACK_BAD_FORMAT};
    if (ack == NULL) {
        return (parsed_ack_t){.format = ACK_MISSING};
    }
    if (strcmp(ack, "none") == 0) {
        return (parsed_ack_t){.format = ACK_NONE};
    }
    if (strspn(ack, "0123456789abcdef") != BOOT_ID_LENGTH || ack[BOOT_ID_LENGTH] != '-') {
        return bad_format;
    }

    const char *digits = &ack[BOOT_ID_LENGTH + 1];
    size_t digit_count = strspn(digits, "0123456789");
    if (digit_count == 0 || digit_count > 10 || digits[digit_count] != '\0') {
        return bad_format;
    }
    uint64_t seq = 0;
    for (size_t i = 0; i < digit_count; i++) {
        seq = seq * 10 + (uint64_t)(digits[i] - '0');
    }
    if (seq > UINT32_MAX) {
        return bad_format;
    }
    return (parsed_ack_t){.format = ACK_WELL_FORMED, .seq = (uint32_t)seq};
}

static bool ack_is_from_this_boot(const ack_request_facts_t *ack)
{
    return ack->boot_id != NULL && strlen(ack->boot_id) == BOOT_ID_LENGTH &&
           strncmp(ack->received_ack, ack->boot_id, BOOT_ID_LENGTH) == 0;
}

static check_result_t make_ack_result(bool requirement_met, const char *received_ack)
{
    char ack_text[33];
    copy_printable(ack_text, sizeof(ack_text), received_ack, SIZE_MAX);
    return make_result(requirement_met, "%s", ack_text[0] != '\0' ? ack_text : "tom tekst");
}

// BESKYTTER MOT: En ack som er feil skrevet eller kuttet.
// UTEN DETTE:    Den kan bli tolket som en kvittering for noe gatewayen ikke har lagret.
static check_result_t check_ack_format(const system_facts_t *facts)
{
    const ack_request_facts_t *ack = &facts->ack_request;
    parsed_ack_t parsed = parse_ack(ack->received_ack);
    if (parsed.format == ACK_MISSING) {
        return make_per_request();
    }
    return make_ack_result(parsed.format != ACK_BAD_FORMAT, ack->received_ack);
}

// BESKYTTER MOT: En kvittering for et svar fra før siste omstart. Det er normalt rett etter omstart.
// UTEN DETTE:    Ny firmware kan godkjennes med en kvittering som gjaldt den gamle.
static check_result_t check_ack_boot(const system_facts_t *facts)
{
    const ack_request_facts_t *ack = &facts->ack_request;
    if (parse_ack(ack->received_ack).format != ACK_WELL_FORMED) {
        return make_per_request();
    }
    check_result_t result = make_ack_result(ack_is_from_this_boot(ack), ack->received_ack);
    snprintf(result.required, sizeof(result.required), "boot_id %s", ack->boot_id != NULL ? ack->boot_id : "ukjent");
    return result;
}

// BESKYTTER MOT: En kvittering for et nummer kortet ikke har sendt.
// UTEN DETTE:    Gatewayen kan kvittere for en måling den aldri har fått.
static check_result_t check_ack_sent(const system_facts_t *facts)
{
    const ack_request_facts_t *ack = &facts->ack_request;
    parsed_ack_t parsed = parse_ack(ack->received_ack);
    if (parsed.format != ACK_WELL_FORMED || !ack_is_from_this_boot(ack)) {
        return make_per_request();
    }
    check_result_t result =
        make_ack_result(ack->any_sent && parsed.seq <= ack->highest_sent_seq, ack->received_ack);
    if (ack->any_sent) {
        snprintf(result.required, sizeof(result.required), "nummer som er sendt, maks %" PRIu32,
                 ack->highest_sent_seq);
    } else {
        snprintf(result.required, sizeof(result.required), "nummer som er sendt (ingen svar er sendt ennå)");
    }
    return result;
}

// =============================================================================
// Målinger
// =============================================================================

// Disse kontrollerer bare kortets egen jobb: om sensoren er lest, og om dataene er ferske.
// Stopper en av dem, skal måledataene være null i målesvaret. Aldri 0 eller gamle data.
// Node-RED avgjør hva verdien betyr, og om den er rimelig. Kortet skal ikke stoppe den.

// BESKYTTER MOT: En verdi vises før sensoren er lest første gang.
// UTEN DETTE:    Gatewayen kan lagre 0 som en ekte måling.
static check_result_t check_sensor_not_ready(const system_facts_t *facts, sensor_id_t sensor)
{
    const sensor_facts_t *sensor_facts = &facts->sensors[sensor];
    if (!sensor_facts->in_use) {
        return make_inactive("sensoren er ikke i bruk");
    }
    return make_result(sensor_facts->read_count > 0, "%" PRIu32 " leseforsøk", sensor_facts->read_count);
}

// BESKYTTER MOT: Siste leseforsøk feilet, for eksempel på grunn av timeout.
// UTEN DETTE:    Den forrige verdien kan se ut som en ny måling.
static check_result_t check_sensor_read_failed(const system_facts_t *facts, sensor_id_t sensor)
{
    const sensor_facts_t *sensor_facts = &facts->sensors[sensor];
    if (!sensor_facts->in_use) {
        return make_inactive("sensoren er ikke i bruk");
    }
    if (sensor_facts->read_count == 0) {
        return make_inactive("sensoren er ikke lest ennå");
    }
    if (sensor_facts->last_read_ok) {
        return make_result(true, "gyldig svar");
    }
    return make_result(false, "%s", sensor_facts->last_read_error != NULL ? sensor_facts->last_read_error
                                                                          : "ikke målt (ukjent lesefeil)");
}

// BESKYTTER MOT: Sensortasken har stoppet, så verdien ikke lenger oppdateres.
// UTEN DETTE:    En gammel verdi ser ut som en fersk måling.
static check_result_t check_sensor_stale(const system_facts_t *facts, sensor_id_t sensor)
{
    const sensor_facts_t *sensor_facts = &facts->sensors[sensor];
    if (!sensor_facts->in_use) {
        return make_inactive("sensoren er ikke i bruk");
    }
    if (sensor_facts->read_count == 0) {
        return make_inactive("sensoren er ikke lest ennå");
    }
    uint64_t max_age_ms = (uint64_t)SENSOR_STALE_INTERVALS * sensor_facts->read_interval_ms;
    return make_result(sensor_facts->last_read_age_ms <= max_age_ms,
                       "%" PRIu32 " ms (leseintervall %" PRIu32 " ms)",
                       sensor_facts->last_read_age_ms, sensor_facts->read_interval_ms);
}

// =============================================================================
// Oppstart og drift
// =============================================================================

// BESKYTTER MOT: En driver, task eller tjeneste startet ikke.
// UTEN DETTE:    En del av kortet virker ikke, og ingen ser hvilken.
static check_result_t check_device_start(const system_facts_t *facts)
{
    if (facts->device.failed_part == NULL) {
        return make_result(true, "ingen startfeil");
    }
    return make_result(false, "%s: %s", facts->device.failed_part, esp_err_to_name(facts->device.failed_error));
}

// BESKYTTER MOT: Webserver, innlogging eller JSON svikter under drift.
// UTEN DETTE:    Vi ser ikke hvorfor kravet om bestått selvtest ikke er oppfylt.
static check_result_t check_self_test_failed(const system_facts_t *facts)
{
    if (!facts->device.last_self_test.attempted) {
        return make_inactive("selvtesten har ikke kjørt ennå");
    }
    return check_call(facts->device.last_self_test);
}

// BESKYTTER MOT: Ping er blokkert, eller nettet virker ikke.
// UTEN DETTE:    Vi vet ikke før OTA at kortet mangler beviset det trenger for å vente.
static check_result_t check_ping_no_reply(const system_facts_t *facts)
{
    if (!facts->network.last_ping.attempted) {
        return make_inactive("ping er ikke prøvd ennå");
    }
    return check_call(facts->network.last_ping);
}

// =============================================================================
// TABELLEN
// =============================================================================
// Teksten i .why vises som melding til brukeren. .force_allowed = true betyr at
// force=1 kan overstyre raden. Kravene for godkjenning er de samme uansett.

static const interlock_row_t INTERLOCKS[INTERLOCK_COUNT] = {

    // ---- Start OTA ----
    [OTA_REFUSED_TRIAL_ACTIVE] = {
        .code     = "OTA_REFUSED_TRIAL_ACTIVE",
        .group    = GROUP_OTA_START,
        .checks   = "OTA-tilstanden til firmwaren som kjører",
        .why      = "Forrige versjon må ikke overskrives i prøvetiden.",
        .required = "godkjent firmware",
        .check    = check_ota_trial,
    },
    [OTA_REFUSED_GATEWAY_ACK_OLD] = {
        .code   = "OTA_REFUSED_GATEWAY_ACK_OLD",
        .group  = GROUP_OTA_START,
        .checks = "Alder på siste gyldige gateway-kvittering",
        .why    = "Ny firmware kan ikke godkjennes uten kontakt med gatewayen.",
        LIMIT("maks", GATEWAY_ACK_MAX_AGE_S, "s"),
        .force_allowed = true,
        .check  = check_ota_gateway_ack,
    },
    [OTA_REFUSED_SAME_AS_ROLLED_BACK] = {
        .code     = "OTA_REFUSED_SAME_AS_ROLLED_BACK",
        .group    = GROUP_OTA_START,
        .checks   = "ELF-SHA-256 i den nye filen",
        .why      = "Denne firmwaren er allerede rullet tilbake. Sperren hindrer en OTA-løkke.",
        .required = "en annen ELF-SHA-256 enn firmwaren som ble rullet tilbake",
        .force_allowed = true,
        .check    = check_ota_same_as_rolled_back,
    },
    [OTA_REFUSED_FILE_TOO_SMALL] = {
        .code       = "OTA_REFUSED_FILE_TOO_SMALL",
        .group      = GROUP_OTA_START,
        .checks     = "Filstørrelse",
        .why        = "Filen er for liten til å være en hel firmware.",
        .required   = "plass til filhodet",
        .defined_in = "ESP-IDF: esp_image_header_t, esp_image_segment_header_t og esp_app_desc_t",
        .check      = check_ota_file_too_small,
    },
    [OTA_REFUSED_FILE_TOO_LARGE] = {
        .code       = "OTA_REFUSED_FILE_TOO_LARGE",
        .group      = GROUP_OTA_START,
        .checks     = "Filstørrelse",
        .why        = "Filen får ikke plass i app-partisjonen.",
        .required   = "maks størrelsen på app-partisjonen",
        .defined_in = "partitions.csv: ota_0 og ota_1",
        .check      = check_ota_file_too_large,
    },
    [OTA_REFUSED_BAD_HEADER] = {
        .code     = "OTA_REFUSED_BAD_HEADER",
        .group    = GROUP_OTA_START,
        .checks   = "Filhodet, appbeskrivelsen og om filen har SHA-256",
        .why      = "Feil filtype må stoppes før forrige versjon slettes.",
        .required = "filhode 0xe9, appbeskrivelse 0xabcd5432, hash_appended 1",
        .check    = check_ota_bad_header,
    },
    [OTA_REFUSED_WRONG_PROJECT] = {
        .code       = "OTA_REFUSED_WRONG_PROJECT",
        .group      = GROUP_OTA_START,
        .checks     = "Prosjektnavnet i den nye filen",
        .why        = "En annen app for samme kort kan mangle OTA og BOOT.",
        .required   = "samme prosjektnavn som appen som kjører",
        .defined_in = "CMakeLists.txt: project()",
        .check      = check_ota_wrong_project,
    },
    [OTA_REFUSED_UPLOAD_TIMEOUT] = {
        .code   = "OTA_REFUSED_UPLOAD_TIMEOUT",
        .group  = GROUP_OTA_START,
        .checks = "Tid siden siste mottatte data",
        .why    = "En opplasting som har stoppet, må ikke blokkere webserveren.",
        LIMIT("under", OTA_RECEIVE_TIMEOUT_S, "s"),
        .check  = check_ota_upload_timeout,
    },
    [OTA_REFUSED_UPLOAD_ABORTED] = {
        .code     = "OTA_REFUSED_UPLOAD_ABORTED",
        .group    = GROUP_OTA_START,
        .checks   = "Antall mottatte byte",
        .why      = "En ufullstendig fil må aldri startes.",
        .required = "hele filen",
        .check    = check_ota_upload_aborted,
    },
    [OTA_REFUSED_FLASH_ERROR] = {
        .code     = "OTA_REFUSED_FLASH_ERROR",
        .group    = GROUP_OTA_START,
        .checks   = "esp_ota_begin() og esp_ota_write()",
        .why      = "En ufullstendig firmware må aldri startes.",
        .required = "ESP_OK",
        .check    = check_ota_flash_error,
    },
    [OTA_REFUSED_IMAGE_INVALID] = {
        .code     = "OTA_REFUSED_IMAGE_INVALID",
        .group    = GROUP_OTA_START,
        .checks   = "esp_ota_end(), som kontrollerer chip og SHA-256",
        .why      = "Ødelagte filer og firmware for feil chip må ikke startes.",
        .required = "ESP_OK",
        .check    = check_ota_image_invalid,
    },
    [OTA_REFUSED_STATE_NOT_SAVED] = {
        .code     = "OTA_REFUSED_STATE_NOT_SAVED",
        .group    = GROUP_OTA_START,
        .checks   = "Lagring av hva som virket før OTA",
        .why      = "Trengs for å skille firmwarefeil fra miljøfeil og forklare en rollback.",
        .required = "ESP_OK",
        .check    = check_ota_state_not_saved,
    },
    [OTA_REFUSED_BOOT_SELECT] = {
        .code     = "OTA_REFUSED_BOOT_SELECT",
        .group    = GROUP_OTA_START,
        .checks   = "esp_ota_set_boot_partition()",
        .why      = "Kortet må ikke melde at OTA er klar når oppstartsvalget feilet.",
        .required = "ESP_OK",
        .check    = check_ota_boot_select,
    },

    // ---- Godkjenning ----
    [APPROVAL_WAIT_NETWORK] = {
        .code     = "APPROVAL_WAIT_NETWORK",
        .group    = GROUP_APPROVAL,
        .checks   = "Ethernet-link og IP",
        .why      = "Kortet må ha nettverk for å levere målinger.",
        .required = "link og IP er oppe",
        .check    = check_approval_network,
    },
    [APPROVAL_WAIT_GATEWAY_ACK] = {
        .code   = "APPROVAL_WAIT_GATEWAY_ACK",
        .group  = GROUP_APPROVAL,
        .checks = "Alder på siste gyldige gateway-kvittering",
        .why    = "Viser at gatewayen fortsatt får svar.",
        LIMIT("maks", GATEWAY_ACK_MAX_AGE_S, "s"),
        .check  = check_approval_gateway_ack,
    },
    [APPROVAL_WAIT_COMPLETE_ACK] = {
        .code     = "APPROVAL_WAIT_COMPLETE_ACK",
        .group    = GROUP_APPROVAL,
        .checks   = "Kvittering for en komplett måling fra denne oppstarten",
        .why      = "Tester hele kjeden fra de påkrevde sensorene til gatewayen.",
        .required = "komplett måling er kvittert",
        .check    = check_approval_complete_ack,
    },
    [APPROVAL_WAIT_SENSOR] = {
        .code         = "APPROVAL_WAIT_SENSOR",
        .group        = GROUP_APPROVAL,
        .checks       = "Gyldig avlesning etter oppstart",
        .why          = "Viser at den nye firmwaren kan lese sensoren.",
        .required     = "minst én gyldig avlesning",
        .check_sensor = check_approval_sensor,
    },
    [APPROVAL_WAIT_DEVICE] = {
        .code     = "APPROVAL_WAIT_DEVICE",
        .group    = GROUP_APPROVAL,
        .checks   = "W5500, drivere og nødvendige tasker",
        .why      = "Oppdager feil på selve kortet.",
        .required = "alt er startet, og W5500 svarer",
        .check    = check_approval_device,
    },
    [APPROVAL_WAIT_SELF_TEST] = {
        .code   = "APPROVAL_WAIT_SELF_TEST",
        .group  = GROUP_APPROVAL,
        .checks = "Alder på siste beståtte selvtest",
        .why    = "Oppdager feil i webserver, innlogging og JSON.",
        LIMIT("maks", SELF_TEST_MAX_AGE_S, "s"),
        .check  = check_approval_self_test,
    },
    [APPROVAL_WAIT_STABLE] = {
        .code   = "APPROVAL_WAIT_STABLE",
        .group  = GROUP_APPROVAL,
        .checks = "Hvor lenge egen side har vært i orden sammenhengende",
        .why    = "Oppdager feil som kommer rett etter oppstart.",
        LIMIT("minst", TRIAL_STABLE_S, "s"),
        .check  = check_approval_stable,
    },
    [APPROVAL_SAVE_FAILED] = {
        .code     = "APPROVAL_SAVE_FAILED",
        .group    = GROUP_TRIAL_ACTION,
        .checks   = "esp_ota_mark_app_valid_cancel_rollback()",
        .why      = "Er ikke godkjenningen lagret, gir neste omstart rollback.",
        .required = "ESP_OK",
        .check    = check_approval_save_failed,
    },

    // ---- Fornye fristen ----
    [DEADLINE_STOPPED_DEVICE] = {
        .code   = "DEADLINE_STOPPED_DEVICE",
        .group  = GROUP_DEADLINE,
        .checks = "Hvor lenge egen side har vært i orden sammenhengende",
        .why    = "En feil på egen side er en firmwarefeil og må gi rollback.",
        LIMIT("minst", TRIAL_STABLE_S, "s"),
        .check  = check_deadline_device,
    },
    [DEADLINE_STOPPED_NETWORK] = {
        .code   = "DEADLINE_STOPPED_NETWORK",
        .group  = GROUP_DEADLINE,
        .checks = "Om en nettverksfeil kan forklares med miljøet",
        .why    = "En feil i nettverkskoden må ikke stenge dere ute.",
        LIMIT("linken er nede, gatewayen har kvittert, eller innlogging/ping er maks", PING_MAX_AGE_S, "s"),
        .check  = check_deadline_network,
    },
    [DEADLINE_STOPPED_GATEWAY] = {
        .code     = "DEADLINE_STOPPED_GATEWAY",
        .group    = GROUP_DEADLINE,
        .checks   = "Om manglende kvittering kan forklares med miljøet",
        .why      = "Oppdager feil i API-et, innloggingen og målesvaret.",
        .required = "manglende kvittering skyldes trolig miljøet",
        .check    = check_deadline_gateway,
    },
    [DEADLINE_STOPPED_SENSOR] = {
        .code         = "DEADLINE_STOPPED_SENSOR",
        .group        = GROUP_DEADLINE,
        .checks       = "Om manglende avlesning kan forklares med miljøet",
        .why          = "Oppdager for eksempel feil baudrate i den nye firmwaren.",
        .required     = "gyldig avlesning etter oppstart, eller sensoren virket ikke før OTA",
        .check_sensor = check_deadline_sensor,
    },
    [DEADLINE_STOPPED_NO_CONTACT] = {
        .code   = "DEADLINE_STOPPED_NO_CONTACT",
        .group  = GROUP_DEADLINE,
        .checks = "Tid siden noen sist logget inn utenfra, eller siden oppstart",
        .why    = "Begrenser ventingen når ingen når kortet.",
        LIMIT("maks", TRIAL_NO_CONTACT_MAX_S, "s"),
        .check  = check_deadline_no_contact,
    },
    [DEADLINE_RENEW_FAILED] = {
        .code     = "DEADLINE_RENEW_FAILED",
        .group    = GROUP_TRIAL_ACTION,
        .checks   = "esp_timer_restart() for fristen",
        .why      = "Forklarer hvorfor fristen utløp selv om kortet skulle vente.",
        .required = "ESP_OK",
        .check    = check_deadline_renew_failed,
    },

    // ---- Omstart og rollback ----
    [ROLLBACK_DEADLINE_EXPIRED] = {
        .code   = "ROLLBACK_DEADLINE_EXPIRED",
        .group  = GROUP_RESTART,
        .checks = "Tid siden fristen startet eller sist ble fornyet",
        .why    = "Firmwaren kjører, men er ikke godkjent.",
        LIMIT("under", TRIAL_DEADLINE_S, "s"),
        .check  = check_rollback_deadline,
    },
    [ROLLBACK_CRASH_LOOP] = {
        .code   = "ROLLBACK_CRASH_LOOP",
        .group  = GROUP_RESTART,
        .checks = "Krasj på rad uten " VALUE_AS_TEXT(CRASH_STABLE_S) " s stabil drift mellom",
        .why    = "En godkjent firmware kan begynne å krasje.",
        LIMIT("under", CRASH_LIMIT, "krasj på rad"),
        .check  = check_rollback_crash_loop,
    },
    [ROLLBACK_UNAVAILABLE] = {
        .code       = "ROLLBACK_UNAVAILABLE",
        .group      = GROUP_RESTART,
        .checks     = "Forrige firmware",
        .why        = "Kortet kan bare gå tilbake til en gyldig firmware.",
        .required   = "gyldig forrige firmware",
        .defined_in = "ESP-IDF: esp_ota_check_rollback_is_possible()",
        .check      = check_rollback_unavailable,
    },
    [ROLLBACK_SAVE_FAILED] = {
        .code     = "ROLLBACK_SAVE_FAILED",
        .group    = GROUP_RESTART,
        .checks   = "esp_ota_mark_app_invalid_rollback_and_reboot()",
        .why      = "Kortet må ikke melde om en rollback som ikke skjedde.",
        .required = "ESP_OK",
        .check    = check_rollback_save_failed,
    },
    [ROLLBACK_REASON_SAVE_FAILED] = {
        .code     = "ROLLBACK_REASON_SAVE_FAILED",
        .group    = GROUP_RESTART,
        .checks   = "Lagring av årsaken til rollback",
        .why      = "Forklarer hvorfor årsaken kan mangle etter rollback.",
        .required = "ESP_OK",
        .check    = check_rollback_reason_save_failed,
    },
    [RESTART_NO_CONTACT] = {
        .code   = "RESTART_NO_CONTACT",
        .group  = GROUP_RESTART,
        .checks = "Tid siden noen sist logget inn utenfra, eller siden oppstart",
        .why    = "Siste utvei når nettverksbrikken eller nettverkskoden henger.",
        LIMIT("under", NO_CONTACT_RESTART_S, "s"),
        .check  = check_restart_no_contact,
    },

    // ---- Innstillinger ----
    [SETTINGS_REFUSED_TRIAL_ACTIVE] = {
        .code     = "SETTINGS_REFUSED_TRIAL_ACTIVE",
        .group    = GROUP_SETTINGS,
        .checks   = "OTA-tilstanden til firmwaren som kjører",
        .why      = "Lagring starter kortet på nytt, og omstart i prøvetiden gir rollback.",
        .required = "godkjent firmware",
        .check    = check_settings_trial,
    },
    [SETTINGS_REFUSED_NVS_UNAVAILABLE] = {
        .code     = "SETTINGS_REFUSED_NVS_UNAVAILABLE",
        .group    = GROUP_SETTINGS,
        .checks   = "Om NVS kan brukes",
        .why      = "Ellers forsvinner innstillingene ved omstart.",
        .required = "NVS er tilgjengelig",
        .check    = check_settings_nvs,
    },
    [SETTINGS_REFUSED_BAD_JSON] = {
        .code     = "SETTINGS_REFUSED_BAD_JSON",
        .group    = GROUP_SETTINGS,
        .checks   = "Formatet på innstillingene",
        .why      = "Feil i JSON må ikke føre til at bare noe blir lagret.",
        .required = "gyldig JSON",
        .check    = check_settings_json,
    },
    [SETTINGS_REFUSED_UNKNOWN_FIELD] = {
        .code     = "SETTINGS_REFUSED_UNKNOWN_FIELD",
        .group    = GROUP_SETTINGS,
        .checks   = "Ukjente felt i innstillingene",
        .why      = "En skrivefeil må ikke bli ignorert i stillhet.",
        .required = "ingen ukjente felt",
        .check    = check_settings_unknown_field,
    },
    [SETTINGS_REFUSED_MISSING_FIELD] = {
        .code     = "SETTINGS_REFUSED_MISSING_FIELD",
        .group    = GROUP_SETTINGS,
        .checks   = "Felt som mangler eller ikke er tekst",
        .why      = "Et felt som mangler, må ikke få en verdi ingen har valgt.",
        .required = "alle feltene finnes og er tekst",
        .check    = check_settings_missing_field,
    },
    [SETTINGS_REFUSED_IP] = {
        .code     = "SETTINGS_REFUSED_IP",
        .group    = GROUP_SETTINGS,
        .checks   = "IP i bruk og IP for BOOT 5 s",
        .why      = "Feil IP kan stenge dere ute.",
        .required = "IP som kan brukes av én enhet i subnettet",
        .check    = check_settings_ip,
    },
    [SETTINGS_REFUSED_NETMASK] = {
        .code     = "SETTINGS_REFUSED_NETMASK",
        .group    = GROUP_SETTINGS,
        .checks   = "Nettmaske i bruk og nettmaske for BOOT 5 s",
        .why      = "Feil nettmaske kan stenge dere ute.",
        .required = "sammenhengende maske med plass til kortet og gatewayen",
        .check    = check_settings_netmask,
    },
    [SETTINGS_REFUSED_GATEWAY] = {
        .code     = "SETTINGS_REFUSED_GATEWAY",
        .group    = GROUP_SETTINGS,
        .checks   = "Nettverksgateway i bruk og for BOOT 5 s",
        .why      = "Feil nettverksgateway kan stenge dere ute.",
        .required = "annen adresse enn kortet, i samme subnett",
        .check    = check_settings_gateway,
    },
    [SETTINGS_REFUSED_USERNAME] = {
        .code     = "SETTINGS_REFUSED_USERNAME",
        .group    = GROUP_SETTINGS,
        .checks   = "Lengden på brukernavnet og om det har kolon",
        .why      = "Kolon skiller brukernavn og passord i Basic Auth.",
        .required = "1 til " VALUE_AS_TEXT(USERNAME_MAX_LENGTH) " tegn, uten kolon",
        .defined_in = LIMITS_FILE ": USERNAME_MAX_LENGTH",
        .check    = check_settings_username,
    },
    [SETTINGS_REFUSED_PASSWORD_LONG] = {
        .code   = "SETTINGS_REFUSED_PASSWORD_LONG",
        .group  = GROUP_SETTINGS,
        .checks = "Lengden på det nye passordet",
        .why    = "Et for langt passord får ikke plass og kan ikke brukes.",
        LIMIT("maks", PASSWORD_MAX_LENGTH, "tegn"),
        .check  = check_settings_password_long,
    },
    [SETTINGS_REFUSED_LOGIN_CHARACTERS] = {
        .code     = "SETTINGS_REFUSED_LOGIN_CHARACTERS",
        .group    = GROUP_SETTINGS,
        .checks   = "Tegnene i brukernavnet og det nye passordet",
        .why      = "Klienter kan kode for eksempel æ, ø og å ulikt, så innloggingen kan svikte.",
        .required = "bokstavene a-z og A-Z, tall, mellomrom og ASCII-tegn",
        .check    = check_settings_login_characters,
    },
    [SETTINGS_REFUSED_SENSOR] = {
        .code         = "SETTINGS_REFUSED_SENSOR",
        .group        = GROUP_SETTINGS,
        .checks       = "Sensorinnstillingene",
        .why          = "Med feil innstilling kan ikke kortet kommunisere med sensoren.",
        .required     = "alle felt innenfor det tillatte området",
        .check_sensor = check_settings_sensor,
    },
    [SETTINGS_REFUSED_SAVE_FAILED] = {
        .code     = "SETTINGS_REFUSED_SAVE_FAILED",
        .group    = GROUP_SETTINGS,
        .checks   = "Lagring av innstillinger i NVS",
        .why      = "Siden må ikke melde at noe er lagret når det ikke er det.",
        .required = "ESP_OK",
        .check    = check_settings_save_failed,
    },
    [SETTINGS_LOAD_FAILED] = {
        .code     = "SETTINGS_LOAD_FAILED",
        .group    = GROUP_DEVICE,
        .checks   = "Lesing og kontroll av lagrede innstillinger",
        .why      = "Forklarer hvorfor kortet bruker standardverdier.",
        .required = "ESP_OK",
        .check    = check_settings_load_failed,
    },

    // ---- BOOT ----
    [BOOT_RELEASED_TOO_EARLY] = {
        .code   = "BOOT_RELEASED_TOO_EARLY",
        .group  = GROUP_BOOT,
        .checks = "Hvor lenge BOOT ble holdt inne",
        .why    = "Et kort trykk skal ikke endre IP-en.",
        LIMIT("minst", BOOT_RECOVERY_HOLD_MS, "ms"),
        .check  = check_boot_released_too_early,
    },
    [BOOT_RECOVERY_IP_INVALID] = {
        .code     = "BOOT_RECOVERY_IP_INVALID",
        .group    = GROUP_BOOT,
        .checks   = "Lagret IP for BOOT 5 s (recov_v1)",
        .why      = "Mangler IP-en eller kan den ikke leses, brukes fabrikk-IP-en.",
        .required = "lagret IP, maske og gateway som kan leses",
        .check    = check_boot_recovery_ip,
    },
    [BOOT_SAVE_FAILED] = {
        .code     = "BOOT_SAVE_FAILED",
        .group    = GROUP_BOOT,
        .checks   = "Lagring av IP fra BOOT i NVS",
        .why      = "Kortet må ikke melde at IP-en er endret når den ikke er det.",
        .required = "ESP_OK",
        .check    = check_boot_save_failed,
    },

    // ---- HTTP ----
    [HTTP_AUTH_FAILED] = {
        .code     = "HTTP_AUTH_FAILED",
        .group    = GROUP_HTTP,
        .checks   = "Brukernavn og passord",
        .why      = "Bare de som har passordet, skal kunne bruke kortet.",
        .required = "gyldig innlogging",
        .check    = check_http_auth,
    },
    [HTTP_CSRF_HEADER_MISSING] = {
        .code     = "HTTP_CSRF_HEADER_MISSING",
        .group    = GROUP_HTTP,
        .checks   = "Headeren X-Remote-IO på POST",
        .why      = "Hindrer andre nettsider i å styre kortet gjennom nettleseren din.",
        .required = "X-Remote-IO: 1",
        .check    = check_http_csrf,
    },
    [HTTP_BAD_REQUEST] = {
        .code     = "HTTP_BAD_REQUEST",
        .group    = GROUP_HTTP,
        .checks   = "Formatet på forespørselen",
        .why      = "Kortet kan ikke tolke forespørselen.",
        .required = "gyldig HTTP-forespørsel (ellers 400)",
        .check    = check_http_bad_request,
    },
    [HTTP_NOT_FOUND] = {
        .code     = "HTTP_NOT_FOUND",
        .group    = GROUP_HTTP,
        .checks   = "Adressen i forespørselen",
        .why      = "Adressen finnes ikke på kortet.",
        .required = "en adresse som finnes (ellers 404)",
        .check    = check_http_not_found,
    },
    [HTTP_METHOD_NOT_ALLOWED] = {
        .code     = "HTTP_METHOD_NOT_ALLOWED",
        .group    = GROUP_HTTP,
        .checks   = "HTTP-metoden",
        .why      = "Adressen finnes, men støtter ikke denne metoden.",
        .required = "en metode som adressen støtter (ellers 405)",
        .check    = check_http_method_not_allowed,
    },
    [HTTP_TIMEOUT] = {
        .code     = "HTTP_TIMEOUT",
        .group    = GROUP_HTTP,
        .checks   = "Om hele forespørselen kom i tide",
        .why      = "En treg klient må ikke blokkere gatewayen.",
        .required = "hele forespørselen før tidsgrensen (ellers 408)",
        .check    = check_http_timeout,
    },
    [HTTP_LENGTH_REQUIRED] = {
        .code     = "HTTP_LENGTH_REQUIRED",
        .group    = GROUP_HTTP,
        .checks   = "Headeren Content-Length",
        .why      = "Kortet må vite størrelsen før det tar imot data.",
        .required = "Content-Length (ellers 411)",
        .check    = check_http_length_required,
    },
    [HTTP_CONTENT_TOO_LARGE] = {
        .code     = "HTTP_CONTENT_TOO_LARGE",
        .group    = GROUP_HTTP,
        .checks   = "Størrelsen på innholdet",
        .why      = "For mye data kan fylle minnet.",
        .required = "innhold som endepunktet har plass til (ellers 413)",
        .check    = check_http_content_too_large,
    },
    [HTTP_URI_TOO_LONG] = {
        .code       = "HTTP_URI_TOO_LONG",
        .group      = GROUP_HTTP,
        .checks     = "Lengden på adressen",
        .why        = "Adressen er for lang for webserveren.",
        .required   = "adresse som webserveren har plass til (ellers 414)",
        .defined_in = "sdkconfig: CONFIG_HTTPD_MAX_URI_LEN",
        .check      = check_http_uri_too_long,
    },
    [HTTP_HEADERS_TOO_LARGE] = {
        .code       = "HTTP_HEADERS_TOO_LARGE",
        .group      = GROUP_HTTP,
        .checks     = "Størrelsen på HTTP-headerne",
        .why        = "Headerne er for store for webserveren.",
        .required   = "headere som webserveren har plass til (ellers 431)",
        .defined_in = "sdkconfig: CONFIG_HTTPD_MAX_REQ_HDR_LEN",
        .check      = check_http_headers_too_large,
    },
    [HTTP_VERSION_NOT_SUPPORTED] = {
        .code       = "HTTP_VERSION_NOT_SUPPORTED",
        .group      = GROUP_HTTP,
        .checks     = "HTTP-versjonen",
        .why        = "Webserveren støtter ikke denne HTTP-versjonen.",
        .required   = "en HTTP-versjon som støttes (ellers 505)",
        .defined_in = "ESP-IDF: esp_http_server",
        .check      = check_http_version,
    },
    [HTTP_NOT_IMPLEMENTED] = {
        .code       = "HTTP_NOT_IMPLEMENTED",
        .group      = GROUP_HTTP,
        .checks     = "Om webserveren støtter metoden",
        .why        = "Webserveren støtter ikke denne HTTP-metoden.",
        .required   = "en HTTP-metode som støttes (ellers 501)",
        .defined_in = "ESP-IDF: esp_http_server",
        .check      = check_http_not_implemented,
    },
    [HTTP_INTERNAL_ERROR] = {
        .code     = "HTTP_INTERNAL_ERROR",
        .group    = GROUP_HTTP,
        .checks   = "Om kortet kunne lage svaret",
        .why      = "Det oppstod en feil på kortet, for eksempel for lite minne.",
        .required = "ingen intern feil (ellers 500)",
        .check    = check_http_internal_error,
    },

    // ---- ack ----
    [ACK_REJECTED_BAD_FORMAT] = {
        .code     = "ACK_REJECTED_BAD_FORMAT",
        .group    = GROUP_ACK,
        .checks   = "Formatet på ack",
        .why      = "Kortet kan ikke vite hva gatewayen kvitterer for.",
        .required = "none eller <boot_id>-<nummer>",
        .check    = check_ack_format,
    },
    [ACK_REJECTED_OLD_BOOT] = {
        .code     = "ACK_REJECTED_OLD_BOOT",
        .group    = GROUP_ACK,
        .checks   = "boot_id i ack",
        .why      = "Kvitteringen gjelder et svar fra før siste omstart. Det er normalt rett etter omstart.",
        .required = "boot_id fra denne oppstarten",
        .check    = check_ack_boot,
    },
    [ACK_REJECTED_NOT_SENT] = {
        .code     = "ACK_REJECTED_NOT_SENT",
        .group    = GROUP_ACK,
        .checks   = "Nummeret i ack",
        .why      = "Gatewayen kan ikke kvittere for et svar som ikke er sendt.",
        .required = "nummer som er sendt etter oppstart",
        .check    = check_ack_sent,
    },

    // ---- Målinger ----
    [SENSOR_NOT_READY] = {
        .code         = "SENSOR_NOT_READY",
        .group        = GROUP_MEASUREMENT,
        .checks       = "Om sensoren er lest",
        .why          = "Sensoren er ikke lest ennå, så det finnes ingen verdi.",
        .required     = "minst ett leseforsøk",
        .check_sensor = check_sensor_not_ready,
    },
    [SENSOR_READ_FAILED] = {
        .code         = "SENSOR_READ_FAILED",
        .group        = GROUP_MEASUREMENT,
        .checks       = "Resultatet av siste leseforsøk",
        .why          = "Siste lesing feilet, og en gammel verdi må ikke vises som ny.",
        .required     = "gyldig svar fra sensoren",
        .check_sensor = check_sensor_read_failed,
    },
    [SENSOR_STALE] = {
        .code   = "SENSOR_STALE",
        .group  = GROUP_MEASUREMENT,
        .checks = "Tid siden siste leseforsøk",
        .why    = "En gammel verdi må ikke vises som ny.",
        LIMIT("maks", SENSOR_STALE_INTERVALS, "ganger leseintervallet"),
        .check_sensor = check_sensor_stale,
    },

    // ---- Oppstart og drift ----
    [DEVICE_START_FAILED] = {
        .code     = "DEVICE_START_FAILED",
        .group    = GROUP_DEVICE,
        .checks   = "Start av drivere, tasker og tjenester",
        .why      = "Viser hvilken del av kortet som ikke startet.",
        .required = "alle deler har startet",
        .check    = check_device_start,
    },
    [SELF_TEST_FAILED] = {
        .code   = "SELF_TEST_FAILED",
        .group  = GROUP_DEVICE,
        .checks = "Resultatet av siste selvtest",
        .why    = "Viser at webserver, innlogging eller JSON ikke virker.",
        LIMIT("gyldig svar innen", SELF_TEST_TIMEOUT_S, "s"),
        .check  = check_self_test_failed,
    },
    [PING_NO_REPLY] = {
        .code   = "PING_NO_REPLY",
        .group  = GROUP_DEVICE,
        .checks = "Resultatet av siste ping",
        .why    = "Uten ping-svar kan kortet mangle bevis på at nettet virker etter en OTA.",
        LIMIT("svar innen", PING_TIMEOUT_MS, "ms"),
        .check  = check_ping_no_reply,
    },
};

// =============================================================================
// Kjør sjekkene
// =============================================================================

sensor_range_t interlocks_sensors(interlock_id_t id)
{
    if (INTERLOCKS[id].check_sensor != NULL) {
        return (sensor_range_t){.first = SENSOR_OXYNOR, .last = SENSOR_COUNT - 1};
    }
    return (sensor_range_t){.first = SENSOR_NONE, .last = SENSOR_NONE};
}

interlock_group_t interlocks_group(interlock_id_t id)
{
    return INTERLOCKS[id].group;
}

static bool has_text(const char *text)
{
    return text != NULL && text[0] != '\0';
}

bool interlocks_row_is_complete(interlock_id_t id)
{
    const interlock_row_t *row = &INTERLOCKS[id];
    bool has_exactly_one_check = (row->check != NULL) != (row->check_sensor != NULL);
    return has_text(row->code) && row->group != GROUP_MISSING && has_text(row->checks) && has_text(row->why) &&
           has_text(row->required) && has_exactly_one_check;
}

const char *sensor_name(sensor_id_t sensor)
{
    switch (sensor) {
    case SENSOR_OXYNOR:
        return "oxynor";
    case SENSOR_IO_CH0:
        return "ads1115_ch0";
    case SENSOR_IO_CH1:
        return "ads1115_ch1";
    case SENSOR_IO_CH2:
        return "ads1115_ch2";
    case SENSOR_IO_CH3:
        return "ads1115_ch3";
    default:
        return NULL;
    }
}

static check_result_t run_check(const interlock_row_t *row, sensor_id_t sensor, const system_facts_t *facts)
{
    if (row->check_sensor == NULL) {
        return row->check(facts);
    }
    // BESKYTTER MOT: En sensorrad sjekkes uten en gyldig sensor.
    // UTEN DETTE:    Sjekken leser utenfor sensorlisten og kan godta tilfeldige data.
    if (sensor < 0 || sensor >= SENSOR_COUNT) {
        return make_result(false, "ikke målt (ugyldig sensor %d)", (int)sensor);
    }
    return row->check_sensor(facts, sensor);
}

interlock_result_t interlocks_evaluate(interlock_id_t id, sensor_id_t sensor, const system_facts_t *facts)
{
    const interlock_row_t *row = &INTERLOCKS[id];
    check_result_t check = run_check(row, sensor, facts);

    interlock_result_t result = {
        .id = id,
        .sensor = row->check_sensor != NULL ? sensor : SENSOR_NONE,
        .state = check.state,
        .force_allowed = row->force_allowed,
        .code = row->code,
        .checks = row->checks,
        .why = row->why,
    };
    snprintf(result.measured, sizeof(result.measured), "%s", check.measured);

    const char *required = check.required[0] != '\0' ? check.required : row->required;
    snprintf(result.required, sizeof(result.required), "%s", required);

    if (check.defined_in[0] != '\0') {
        snprintf(result.defined_in, sizeof(result.defined_in), "%s", check.defined_in);
    } else if (row->defined_in != NULL) {
        snprintf(result.defined_in, sizeof(result.defined_in), "%s", row->defined_in);
    } else {
        snprintf(result.defined_in, sizeof(result.defined_in), INTERLOCKS_FILE ": %s", row->code);
    }
    return result;
}

bool interlock_is_blocking(interlock_id_t id, const system_facts_t *facts)
{
    sensor_range_t sensors = interlocks_sensors(id);
    for (int sensor = sensors.first; sensor <= (int)sensors.last; sensor++) {
        if (run_check(&INTERLOCKS[id], sensor, facts).state == INTERLOCK_BLOCKING) {
            return true;
        }
    }
    return false;
}

bool interlocks_any_blocking(interlock_group_t group, const system_facts_t *facts)
{
    for (int id = 0; id < INTERLOCK_COUNT; id++) {
        if (INTERLOCKS[id].group == group && interlock_is_blocking(id, facts)) {
            return true;
        }
    }
    return false;
}

bool interlocks_any_blocking_for_sensor(interlock_group_t group, sensor_id_t sensor, const system_facts_t *facts)
{
    for (int id = 0; id < INTERLOCK_COUNT; id++) {
        if (INTERLOCKS[id].group == group && run_check(&INTERLOCKS[id], sensor, facts).state == INTERLOCK_BLOCKING) {
            return true;
        }
    }
    return false;
}

bool interlocks_can_force(interlock_group_t group, const system_facts_t *facts)
{
    for (int id = 0; id < INTERLOCK_COUNT; id++) {
        if (INTERLOCKS[id].group == group && !INTERLOCKS[id].force_allowed && interlock_is_blocking(id, facts)) {
            return false;
        }
    }
    return true;
}

const char *interlock_state_name(interlock_state_t state)
{
    switch (state) {
    case INTERLOCK_OK:
        return "OK";
    case INTERLOCK_BLOCKING:
        return "BLOCKING";
    case INTERLOCK_INACTIVE:
        return "INACTIVE";
    case INTERLOCK_PER_REQUEST:
        return "PER_REQUEST";
    }
    return "UNKNOWN";
}
