#include "settings_request.h"

#include <stdio.h>
#include <string.h>

#include "cJSON.h"
#include "esp_netif.h"

#include "interlocks.h"

// Alle feltene må være med, og alle er tekst.
static const char *const FIELDS[] = {
    "network_ip",  "network_netmask",  "network_gateway",
    "recovery_ip", "recovery_netmask", "recovery_gateway",
    "username",    "password",
};
#define FIELD_COUNT (sizeof(FIELDS) / sizeof(FIELDS[0]))

// Navnet kopieres hit, siden JSON-treet slettes før feilen vises. Bare webserveren bruker den.
static char s_unknown_field[64];

static bool is_known_field(const char *name)
{
    for (size_t i = 0; i < FIELD_COUNT; i++) {
        if (strcmp(name, FIELDS[i]) == 0) {
            return true;
        }
    }
    return false;
}

static const char *find_unknown_field(const cJSON *json)
{
    const cJSON *field;
    cJSON_ArrayForEach(field, json) {
        if (!is_known_field(field->string)) {
            snprintf(s_unknown_field, sizeof(s_unknown_field), "%s", field->string);
            return s_unknown_field;
        }
    }
    return NULL;
}

static const char *find_missing_field(const cJSON *json)
{
    for (size_t i = 0; i < FIELD_COUNT; i++) {
        if (!cJSON_IsString(cJSON_GetObjectItemCaseSensitive(json, FIELDS[i]))) {
            return FIELDS[i];
        }
    }
    return NULL;
}

static const char *get_text(const cJSON *json, const char *name)
{
    return cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, name));
}

// BESKYTTER MOT: ESP-IDF godtar også korte, oktale og heksadesimale adresser, som 192.168.2 og 010.0.0.1.
// UTEN DETTE:    Kortet kan få en annen adresse enn den brukeren skrev.
// Ugyldig tekst gir 0.0.0.0, som forriglingene alltid avviser.
static uint32_t parse_address(const char *text)
{
    uint32_t address = esp_netif_htonl(esp_ip4addr_aton(text));
    char same_address[16];
    address_as_text(same_address, address);
    return strcmp(text, same_address) == 0 ? address : 0;
}

static bool has_unsupported_character(const char *text)
{
    for (; *text != '\0'; text++) {
        if (*text < ' ' || *text > '~') {
            return true;
        }
    }
    return false;
}

static void parse_login(const char *username, const char *password, settings_request_facts_t *facts,
                        login_settings_t *login)
{
    facts->username_length = strlen(username);
    facts->username_has_colon = strchr(username, ':') != NULL;
    facts->password_changed = password[0] != '\0';
    facts->password_length = strlen(password);
    facts->login_has_unsupported_character =
        has_unsupported_character(username) || has_unsupported_character(password);

    // En tekst som er for lang, blir kuttet her. Forriglingene stopper den før lagring.
    // Resten av feltet nullstilles, så det ikke blir rester av et gammelt passord i NVS.
    memset(login->username, 0, sizeof(login->username));
    snprintf(login->username, sizeof(login->username), "%s", username);
    if (facts->password_changed) {
        memset(login->password, 0, sizeof(login->password));
        snprintf(login->password, sizeof(login->password), "%s", password);
        login->password_is_generated = 0;
    }
}

void settings_request_parse(const char *text, settings_request_facts_t *facts, remote_io_settings_t *settings)
{
    *facts = (settings_request_facts_t){.received = true};

    cJSON *json = cJSON_ParseWithOpts(text, NULL, true);  // true: ingenting kan stå etter JSON-objektet
    facts->json_valid = cJSON_IsObject(json);
    if (!facts->json_valid) {
        cJSON_Delete(json);
        return;
    }

    facts->unknown_field = find_unknown_field(json);
    facts->missing_field = find_missing_field(json);
    if (facts->missing_field == NULL) {
        settings->network.ip = parse_address(get_text(json, "network_ip"));
        settings->network.netmask = parse_address(get_text(json, "network_netmask"));
        settings->network.gateway = parse_address(get_text(json, "network_gateway"));
        settings->recovery.ip = parse_address(get_text(json, "recovery_ip"));
        settings->recovery.netmask = parse_address(get_text(json, "recovery_netmask"));
        settings->recovery.gateway = parse_address(get_text(json, "recovery_gateway"));
        parse_login(get_text(json, "username"), get_text(json, "password"), facts, &settings->login);
    }
    facts->network = settings->network;
    facts->recovery = settings->recovery;
    cJSON_Delete(json);
}
