#include "settings.h"

#include <string.h>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

#include "interlocks.h"
#include "random_bytes.h"
#include "remote_io_limits.h"

#define NVS_NAMESPACE "settings"
#define KEY_NETWORK   "net_v1"
#define KEY_RECOVERY  "recov_v1"
#define KEY_LOGIN     "login_v1"

// BESKYTTER MOT: Noen endrer formatet på lagrede innstillinger.
// UTEN DETTE:    Etter rollback kan ikke den gamle firmwaren lese IP eller passord.
_Static_assert(sizeof(network_settings_t) == 12, "Formatet pa net_v1 og recov_v1 er last");
_Static_assert(sizeof(login_settings_t) == 99, "Formatet pa login_v1 er last");

static const char *TAG = "settings";

// 192.168.50.2 / 255.255.255.0 / 192.168.50.1
const network_settings_t FACTORY_NETWORK = {.ip = 0xC0A83202, .netmask = 0xFFFFFF00, .gateway = 0xC0A83201};

static remote_io_settings_t s_settings;
static recovery_ip_state_t s_recovery_state = RECOVERY_IP_MISSING;

// Alle feil logges, men bare den første vises på statussiden.
static void remember_load_error(system_facts_t *facts, const char *key, esp_err_t error)
{
    ESP_LOGE(TAG, "Kunne ikke bruke %s: %s. Bruker standardverdier.", key, esp_err_to_name(error));
    if (facts->device.settings_load.error == ESP_OK) {
        facts->device.settings_load.error = error;
    }
}

static esp_err_t read_value(nvs_handle_t nvs, const char *key, void *value, size_t expected_size)
{
    size_t size = 0;
    esp_err_t error = nvs_get_blob(nvs, key, NULL, &size);
    if (error != ESP_OK) {
        return error;
    }
    // BESKYTTER MOT: En lagret verdi med feil størrelse.
    // UTEN DETTE:    Bare deler av IP-en eller innloggingen blir lest.
    if (size != expected_size) {
        return ESP_ERR_INVALID_SIZE;
    }
    return nvs_get_blob(nvs, key, value, &size);
}

// BESKYTTER MOT: Ny firmware bruker strengere regler for nye IP-er på en lagret IP.
// UTEN DETTE:    Kortet kan bytte til fabrikk-IP-en og forsvinne fra nettet.
// Derfor kontrolleres bare lesefeil og størrelse, både her og i load_recovery(). IP-en ble
// kontrollert før den ble lagret, og NVS oppdager skadede data med CRC.
static void load_network(system_facts_t *facts, nvs_handle_t nvs)
{
    network_settings_t network;
    esp_err_t error = read_value(nvs, KEY_NETWORK, &network, sizeof(network));
    if (error == ESP_ERR_NVS_NOT_FOUND) {
        return;  // Normalt ved første oppstart og etter BOOT med fabrikk-IP
    }
    if (error != ESP_OK) {
        remember_load_error(facts, KEY_NETWORK, error);
        return;
    }
    s_settings.network = network;
}

static void load_recovery(system_facts_t *facts, nvs_handle_t nvs)
{
    network_settings_t recovery;
    esp_err_t error = read_value(nvs, KEY_RECOVERY, &recovery, sizeof(recovery));
    if (error == ESP_ERR_NVS_NOT_FOUND) {
        return;
    }
    if (error != ESP_OK) {
        s_recovery_state = RECOVERY_IP_INVALID;
        remember_load_error(facts, KEY_RECOVERY, error);
        return;
    }
    s_settings.recovery = recovery;
    s_recovery_state = RECOVERY_IP_VALID;
}

// Utelater tegn som er lette å forveksle: 0/O og 1/I. Med 32 tegn er alle like sannsynlige.
static void generate_login(login_settings_t *login)
{
    static const char ALPHABET[] = "ABCDEFGHJKLMNPQRSTUVWXYZ23456789";
    _Static_assert(sizeof(ALPHABET) - 1 == 32, "Alfabetet ma ha 32 tegn");

    uint8_t random[GENERATED_PASSWORD_LENGTH];
    random_bytes(random, sizeof(random));

    *login = (login_settings_t){.username = "admin", .password_is_generated = 1};
    for (int i = 0; i < GENERATED_PASSWORD_LENGTH; i++) {
        login->password[i] = ALPHABET[random[i] % 32];
    }
}

// BESKYTTER MOT: En innlogging som er ødelagt i NVS.
// UTEN DETTE:    Kortet kan lese utenfor teksten, eller godta et tomt passord.
// Ikke legg til regler for nye passord her, for eksempel en minstelengde. Da kan en
// senere firmware avvise et lagret passord og stenge dere ute.
static bool login_is_valid(const login_settings_t *login)
{
    bool username_ends = memchr(login->username, '\0', sizeof(login->username)) != NULL;
    bool password_ends = memchr(login->password, '\0', sizeof(login->password)) != NULL;
    return username_ends && password_ends && login->username[0] != '\0' &&
           strchr(login->username, ':') == NULL && login->password[0] != '\0';
}

static void load_login(system_facts_t *facts, nvs_handle_t nvs)
{
    login_settings_t login;
    esp_err_t error = read_value(nvs, KEY_LOGIN, &login, sizeof(login));

    // Første oppstart: lagre det nye passordet, så det er likt etter et strømbrudd.
    if (error == ESP_ERR_NVS_NOT_FOUND) {
        error = nvs_set_blob(nvs, KEY_LOGIN, &s_settings.login, sizeof(s_settings.login));
        if (error == ESP_OK) {
            error = nvs_commit(nvs);
        }
        if (error != ESP_OK) {
            remember_load_error(facts, KEY_LOGIN, error);
        }
        return;
    }

    // BESKYTTER MOT: Innloggingen finnes, men kan ikke leses.
    // UTEN DETTE:    Den kan bli overskrevet på grunn av en midlertidig feil.
    // I stedet brukes passordet som bare ligger i RAM. Det vises på USB.
    if (error == ESP_OK && !login_is_valid(&login)) {
        error = ESP_ERR_INVALID_STATE;
    }
    if (error != ESP_OK) {
        remember_load_error(facts, KEY_LOGIN, error);
        return;
    }
    s_settings.login = login;
}

static void print_network(const char *name, const network_settings_t *network)
{
    char ip[16];
    char netmask[16];
    char gateway[16];
    address_as_text(ip, network->ip);
    address_as_text(netmask, network->netmask);
    address_as_text(gateway, network->gateway);
    ESP_LOGI(TAG, "%s: %s / %s / %s", name, ip, netmask, gateway);
}

void settings_start(system_facts_t *facts)
{
    // Trygge standardverdier først. De erstattes bare av verdier som kan leses og brukes.
    s_settings.network = FACTORY_NETWORK;
    s_settings.recovery = FACTORY_NETWORK;
    generate_login(&s_settings.login);
    facts->device.settings_load = (call_result_t){.attempted = true, .error = ESP_OK};

    // BESKYTTER MOT: NVS kan ikke startes eller åpnes.
    // UTEN DETTE:    Vanlig eksempelkode sletter hele NVS, og da forsvinner både IP og passord.
    nvs_handle_t nvs;
    esp_err_t error = nvs_flash_init();
    if (error == ESP_OK) {
        error = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
    }
    if (error != ESP_OK) {
        remember_load_error(facts, "NVS", error);
    } else {
        facts->device.nvs_available = true;
        load_network(facts, nvs);
        load_recovery(facts, nvs);
        load_login(facts, nvs);
        nvs_close(nvs);
    }
    interlock_report(SETTINGS_LOAD_FAILED, SENSOR_NONE, facts, NULL);

    print_network("IP i bruk", &s_settings.network);
    print_network("IP for BOOT 5 s", &s_settings.recovery);
    print_network("Fabrikk-IP for BOOT 15 s", &FACTORY_NETWORK);
}

const remote_io_settings_t *settings_get(void)
{
    return &s_settings;
}

recovery_ip_state_t settings_recovery_ip_state(void)
{
    return s_recovery_state;
}

// En nøkkel som allerede mangler, er det samme som at den er slettet.
static esp_err_t erase_key(nvs_handle_t nvs, const char *key)
{
    esp_err_t error = nvs_erase_key(nvs, key);
    return error == ESP_ERR_NVS_NOT_FOUND ? ESP_OK : error;
}

esp_err_t settings_save(const remote_io_settings_t *settings)
{
    nvs_handle_t nvs;
    esp_err_t error = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
    if (error != ESP_OK) {
        return error;
    }
    // IP-en i bruk lagres sist. Feiler noe før det, kan kortet fortsatt nås på den gamle IP-en.
    error = nvs_set_blob(nvs, KEY_RECOVERY, &settings->recovery, sizeof(settings->recovery));
    if (error == ESP_OK) {
        error = nvs_set_blob(nvs, KEY_LOGIN, &settings->login, sizeof(settings->login));
    }
    if (error == ESP_OK) {
        error = nvs_set_blob(nvs, KEY_NETWORK, &settings->network, sizeof(settings->network));
    }
    if (error == ESP_OK) {
        error = nvs_commit(nvs);
    }
    nvs_close(nvs);
    return error;
}

esp_err_t settings_use_recovery_network(void)
{
    nvs_handle_t nvs;
    esp_err_t error = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
    if (error != ESP_OK) {
        return error;
    }
    if (s_recovery_state == RECOVERY_IP_VALID) {
        error = nvs_set_blob(nvs, KEY_NETWORK, &s_settings.recovery, sizeof(s_settings.recovery));
    } else {
        error = erase_key(nvs, KEY_NETWORK);  // Uten net_v1 brukes fabrikk-IP-en
    }
    if (error == ESP_OK) {
        error = nvs_commit(nvs);
    }
    nvs_close(nvs);
    return error;
}

esp_err_t settings_use_factory_network(void)
{
    nvs_handle_t nvs;
    esp_err_t error = nvs_open(NVS_NAMESPACE, NVS_READWRITE, &nvs);
    if (error != ESP_OK) {
        return error;
    }
    // net_v1 slettes sist. Ved strømbrudd før det beholdes IP-en i bruk, og BOOT kan brukes på nytt.
    error = erase_key(nvs, KEY_RECOVERY);
    if (error == ESP_OK) {
        error = erase_key(nvs, KEY_NETWORK);
    }
    if (error == ESP_OK) {
        error = nvs_commit(nvs);
    }
    nvs_close(nvs);
    return error;
}

void settings_print_generated_password(uint32_t uptime_s)
{
    static bool s_has_printed;
    static uint32_t s_printed_at_s;

    if (!s_settings.login.password_is_generated || uptime_s > PASSWORD_PRINT_DURATION_S) {
        return;
    }
    if (s_has_printed && uptime_s - s_printed_at_s < PASSWORD_PRINT_INTERVAL_S) {
        return;
    }
    s_has_printed = true;
    s_printed_at_s = uptime_s;
    ESP_LOGW(TAG, "Generert innlogging: brukernavn=%s passord=%s (bytt passordet på websiden)",
             s_settings.login.username, s_settings.login.password);
}
