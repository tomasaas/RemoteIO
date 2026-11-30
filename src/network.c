#include "network.h"

#include "esp_eth.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "freertos/FreeRTOS.h"
#include "ping/ping_sock.h"

#include "event_time.h"
#include "interlocks.h"
#include "remote_io_limits.h"
#include "waveshare_esp32_s3_eth.h"

// PHYCFGR er det eneste W5500-registeret driveren lar oss lese etter oppstart.
// Driveren bruker registeradressen (0x002E) flyttet 16 bit.
#define W5500_PHYCFGR_REGISTER  (0x002EU << 16)
#define W5500_PHYCFGR_RUNNING   0x80  // 1 når PHY-en ikke er i reset

static const char *TAG = "network";

typedef struct {
    uint32_t address;
    call_result_t last_result;
} ping_target_t;

// Hendelser, ping, webserveren og hovedløkken bruker disse samtidig.
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED;
static bool s_link_up;
static bool s_has_ip;
static event_time_t s_outside_login_time;
static event_time_t s_ping_reply_time;
static ping_target_t s_ping_targets[PING_TARGET_COUNT];

// Settes ved oppstart. Etterpå bruker bare hovedløkken disse.
static esp_eth_handle_t s_eth;
static network_settings_t s_settings;
static bool s_w5500_responds;
static event_time_t s_w5500_checked;
static event_time_t s_ping_started;

// =============================================================================
// Ethernet
// =============================================================================

static void on_eth_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (id != ETHERNET_EVENT_CONNECTED && id != ETHERNET_EVENT_DISCONNECTED) {
        return;
    }
    bool link_up = id == ETHERNET_EVENT_CONNECTED;
    portENTER_CRITICAL(&s_lock);
    s_link_up = link_up;
    if (!link_up) {
        s_has_ip = false;
    }
    portEXIT_CRITICAL(&s_lock);
    ESP_LOGI(TAG, "Ethernet-linken er %s", link_up ? "oppe" : "nede");
}

// Med fast IP kommer denne hendelsen hver gang linken kommer opp.
static void on_got_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    portENTER_CRITICAL(&s_lock);
    s_has_ip = true;
    portEXIT_CRITICAL(&s_lock);
    const ip_event_got_ip_t *event = data;
    ESP_LOGI(TAG, "IP-en er klar. Webside: http://" IPSTR "/", IP2STR(&event->ip_info.ip));
}

esp_err_t network_start_tcpip(void)
{
    esp_err_t error = esp_netif_init();
    if (error != ESP_OK) {
        return error;
    }
    return esp_event_loop_create_default();
}

static esp_err_t set_static_ip(esp_netif_t *netif, const network_settings_t *settings)
{
    esp_err_t error = esp_netif_dhcpc_stop(netif);
    if (error != ESP_OK && error != ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) {
        return error;
    }
    const esp_netif_ip_info_t ip_info = {
        .ip.addr = esp_netif_htonl(settings->ip),
        .netmask.addr = esp_netif_htonl(settings->netmask),
        .gw.addr = esp_netif_htonl(settings->gateway),
    };
    return esp_netif_set_ip_info(netif, &ip_info);
}

esp_err_t network_start_ethernet(const network_settings_t *settings)
{
    s_settings = *settings;

    esp_err_t error = board_eth_init(&s_eth);
    if (error != ESP_OK) {
        s_eth = NULL;
        return error;
    }

    const esp_netif_config_t netif_config = ESP_NETIF_DEFAULT_ETH();
    esp_netif_t *netif = esp_netif_new(&netif_config);
    esp_eth_netif_glue_handle_t glue = esp_eth_new_netif_glue(s_eth);
    if (netif == NULL || glue == NULL) {
        return ESP_ERR_NO_MEM;
    }

    error = set_static_ip(netif, settings);
    if (error != ESP_OK) {
        return error;
    }
    error = esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, on_eth_event, NULL);
    if (error != ESP_OK) {
        return error;
    }
    error = esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, on_got_ip, NULL);
    if (error != ESP_OK) {
        return error;
    }
    error = esp_netif_attach(netif, glue);
    if (error != ESP_OK) {
        return error;
    }
    return esp_eth_start(s_eth);
}

// Oppdager SPI-feil og en brikke som bare svarer med nuller.
// shortcut: driveren kan ikke lese VERSIONR etter oppstart, så en feil som bare gir 0xFF,
// oppdages ikke. Utvid når driveren støtter det.
static bool read_w5500_responds(void)
{
    if (s_eth == NULL) {
        return false;
    }
    uint32_t value = 0;
    esp_eth_phy_reg_rw_data_t request = {
        .reg_addr = W5500_PHYCFGR_REGISTER,
        .reg_value_p = &value,
    };
    esp_err_t error = esp_eth_ioctl(s_eth, ETH_CMD_READ_PHY_REG, &request);
    return error == ESP_OK && (value & W5500_PHYCFGR_RUNNING) != 0;
}

// =============================================================================
// Ping
// =============================================================================

static void save_ping_result(ping_target_id_t target, esp_err_t error)
{
    event_time_t now = event_now();
    portENTER_CRITICAL(&s_lock);
    s_ping_targets[target].last_result = (call_result_t){.attempted = true, .error = error};
    if (error == ESP_OK) {
        s_ping_reply_time = now;
    }
    portEXIT_CRITICAL(&s_lock);
}

static void on_ping_success(esp_ping_handle_t session, void *arg)
{
    save_ping_result((ping_target_id_t)(intptr_t)arg, ESP_OK);
}

static void on_ping_timeout(esp_ping_handle_t session, void *arg)
{
    save_ping_result((ping_target_id_t)(intptr_t)arg, ESP_ERR_TIMEOUT);
}

static void on_ping_end(esp_ping_handle_t session, void *arg)
{
    esp_ping_delete_session(session);
}

// esp_ping venter på svaret i sin egen task, så hovedløkken og BOOT ikke blokkeres.
static void start_ping(ping_target_id_t target, uint32_t address)
{
    esp_ping_config_t config = ESP_PING_DEFAULT_CONFIG();
    config.count = 1;
    config.timeout_ms = PING_TIMEOUT_MS;
    ip_addr_set_ip4_u32_val(config.target_addr, esp_netif_htonl(address));

    const esp_ping_callbacks_t callbacks = {
        .cb_args = (void *)(intptr_t)target,
        .on_ping_success = on_ping_success,
        .on_ping_timeout = on_ping_timeout,
        .on_ping_end = on_ping_end,
    };
    esp_ping_handle_t session = NULL;
    esp_err_t error = esp_ping_new_session(&config, &callbacks, &session);
    if (error == ESP_OK) {
        error = esp_ping_start(session);
        if (error != ESP_OK) {
            esp_ping_delete_session(session);
        }
    }
    // BESKYTTER MOT: Ping kan ikke starte, for eksempel fordi alle sockets er i bruk.
    // UTEN DETTE:    Et gammelt resultat ser ut som et nytt.
    if (error != ESP_OK) {
        save_ping_result(target, error);
    }
}

static bool is_in_our_subnet(uint32_t address)
{
    return (address & s_settings.netmask) == (s_settings.ip & s_settings.netmask);
}

static void start_all_pings(void)
{
    uint32_t gateway_pc = network_get_ping_target(PING_GATEWAY_PC);
    uint32_t uploader = network_get_ping_target(PING_UPLOADER);
    bool needs_network_gateway = (gateway_pc != 0 && !is_in_our_subnet(gateway_pc)) ||
                                 (uploader != 0 && !is_in_our_subnet(uploader));
    network_set_ping_target(PING_NETWORK_GATEWAY, needs_network_gateway ? s_settings.gateway : 0);

    for (int target = 0; target < PING_TARGET_COUNT; target++) {
        uint32_t address = network_get_ping_target(target);
        if (address != 0) {
            start_ping(target, address);
        }
    }
}

// Ett svar er nok til å vise at nettet virker. En feil vises bare når ingen svarer.
// Kalles mens s_lock er låst.
static call_result_t get_combined_ping_result(void)
{
    call_result_t combined = {0};
    for (int target = 0; target < PING_TARGET_COUNT; target++) {
        call_result_t result = s_ping_targets[target].last_result;
        if (result.attempted && (!combined.attempted || result.error == ESP_OK)) {
            combined = result;
        }
    }
    return combined;
}

void network_set_ping_target(ping_target_id_t target, uint32_t address)
{
    portENTER_CRITICAL(&s_lock);
    if (s_ping_targets[target].address != address) {
        // Det gamle resultatet gjaldt en annen adresse.
        s_ping_targets[target] = (ping_target_t){.address = address};
    }
    portEXIT_CRITICAL(&s_lock);
}

uint32_t network_get_ping_target(ping_target_id_t target)
{
    portENTER_CRITICAL(&s_lock);
    uint32_t address = s_ping_targets[target].address;
    portEXIT_CRITICAL(&s_lock);
    return address;
}

void network_add_ping_status(cJSON *list)
{
    static const char *const NAMES[PING_TARGET_COUNT] = {
        [PING_GATEWAY_PC] = "gateway_pc",
        [PING_UPLOADER] = "uploader",
        [PING_NETWORK_GATEWAY] = "network_gateway",
    };
    for (int target = 0; target < PING_TARGET_COUNT; target++) {
        portENTER_CRITICAL(&s_lock);
        ping_target_t ping = s_ping_targets[target];
        portEXIT_CRITICAL(&s_lock);
        if (ping.address == 0) {
            continue;
        }
        char address[16];
        address_as_text(address, ping.address);
        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "target", NAMES[target]);
        cJSON_AddStringToObject(item, "address", address);
        cJSON_AddStringToObject(item, "result",
                                ping.last_result.attempted ? esp_err_to_name(ping.last_result.error) : "ikke prøvd");
        if (!cJSON_AddItemToArray(list, item)) {
            cJSON_Delete(item);
        }
    }
}

// =============================================================================
// Fakta
// =============================================================================

void network_note_outside_login(void)
{
    event_time_t now = event_now();
    portENTER_CRITICAL(&s_lock);
    s_outside_login_time = now;
    portEXIT_CRITICAL(&s_lock);
}

static bool is_due(event_time_t last_time, int64_t interval_s)
{
    return !last_time.has_happened || esp_timer_get_time() - last_time.time_us >= interval_s * 1000000;
}

void network_update(network_facts_t *facts)
{
    if (is_due(s_w5500_checked, W5500_CHECK_INTERVAL_S)) {
        s_w5500_checked = event_now();
        s_w5500_responds = read_w5500_responds();
    }

    portENTER_CRITICAL(&s_lock);
    facts->link_up = s_link_up;
    facts->has_ip = s_has_ip;
    facts->last_ping = get_combined_ping_result();
    event_time_t login_time = s_outside_login_time;
    event_time_t ping_reply_time = s_ping_reply_time;
    portEXIT_CRITICAL(&s_lock);

    facts->w5500_responds = s_w5500_responds;
    facts->outside_login_age = age_of(login_time);
    facts->ping_reply_age = age_of(ping_reply_time);

    if (facts->has_ip && is_due(s_ping_started, PING_INTERVAL_S)) {
        s_ping_started = event_now();
        start_all_pings();
    }
}
