// =============================================================================
// MASKINVARETEST – Waveshare ESP32-S3-ETH
// =============================================================================
// HVA:  Kjører på selve kortet og sjekker at alt svarer som det skal:
//       chip og CPU-fart, flash (16 MB, QIO), PSRAM (8 MB, skriver og leser 4 MB),
//       RGB-LED, Ethernet-brikken W5500 og at nettverket gir kortet en IP-adresse.
//       Valgfritt: at ADS1115 svarer på I2C (se TEST_EXTERNAL_MODULES under).
//
// FØR:  Koble kortet til PC-en med USB-C og sett i en nettverkskabel
//       (til en ruter/switch som deler ut IP-adresser).
//
// KJØR: pio test -f test_board_hardware -v     (i PlatformIO-terminalen i VS Code)
//       PlatformIO bygger denne mappen i stedet for src/, laster opp og leser svaret.
//       -v viser hver linje under. Uten -v ser du bare PASSED/FAILED.
//
// OK:   Hver linje ender med OK, LED-en blinker rød -> grønn -> blå,
//       og til slutt står det "test_board_hardware [PASSED]".
//       Bootloggen skal også vise "SPI Mode : QIO" og "Found 8MB PSRAM device".
//
// FEIL: Linjen som ender med FEIL forteller hva som ikke stemmer.
//       W5500 init FEIL -> SPI-pinnene, CS eller reset er feil (driveren leser VERSIONR = 0x04).
//
// Se også board_config_checks.c (sjekker innstillingene allerede når koden bygges).
// =============================================================================

// Sett til 1 når ADS1115-modulen er koblet til headeren (SDA GPIO15, SCL GPIO17, ADDR til GND)
#define TEST_EXTERNAL_MODULES 0

#include <stdio.h>
#include <string.h>
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "esp_chip_info.h"
#include "esp_flash.h"
#include "esp_psram.h"
#include "esp_heap_caps.h"
#include "esp_rom_sys.h"
#include "esp_netif.h"
#include "esp_eth.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_mac.h"
#include "waveshare_esp32_s3_eth.h"
#if TEST_EXTERNAL_MODULES
#include "driver/i2c_master.h"
#endif
#include <unity.h>

#define DHCP_TIMEOUT_MS 15000

static int s_fail;
static volatile bool s_got_ip;  // settes av on_got_ip (nettverkstråden), leses av testen

static void check(const char *what, bool ok, const char *detail)
{
    printf("%-28s %-26s %s\n", what, detail, ok ? "OK" : "FEIL");
    if (!ok) {
        s_fail++;
    }
}

static void on_eth_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    esp_eth_handle_t h = *(esp_eth_handle_t *)data;
    if (id == ETHERNET_EVENT_CONNECTED) {
        eth_speed_t speed;
        eth_duplex_t duplex;
        esp_eth_ioctl(h, ETH_CMD_G_SPEED, &speed);
        esp_eth_ioctl(h, ETH_CMD_G_DUPLEX_MODE, &duplex);
        printf("[ETH] link oppe: %s Mbps %s\n", speed == ETH_SPEED_100M ? "100" : "10",
               duplex == ETH_DUPLEX_FULL ? "full" : "half");
    } else if (id == ETHERNET_EVENT_DISCONNECTED) {
        printf("[ETH] link nede\n");
    }
}

static void on_got_ip(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    const ip_event_got_ip_t *ev = (const ip_event_got_ip_t *)data;
    printf("[ETH] DHCP IP " IPSTR "  gw " IPSTR "\n", IP2STR(&ev->ip_info.ip), IP2STR(&ev->ip_info.gw));
    s_got_ip = true;
}

static void test_board_hardware(void)
{
    char buf[48];

    esp_chip_info_t chip;
    esp_chip_info(&chip);
    snprintf(buf, sizeof(buf), "model %d, %d kjerner, rev %d.%d", chip.model, chip.cores,
             chip.revision / 100, chip.revision % 100);
    check("Chip ESP32-S3", chip.model == CHIP_ESP32S3 && chip.cores == 2, buf);

    uint32_t mhz = esp_rom_get_cpu_ticks_per_us();
    snprintf(buf, sizeof(buf), "%lu MHz", (unsigned long)mhz);
    check("CPU-frekvens", mhz == 240, buf);

    uint32_t phys = 0, hdr = 0;
    esp_flash_get_physical_size(esp_flash_default_chip, &phys);
    esp_flash_get_size(esp_flash_default_chip, &hdr);
    snprintf(buf, sizeof(buf), "%lu MB (JEDEC-ID)", (unsigned long)(phys >> 20));
    check("Flash fysisk (W25Q128)", phys == 16u << 20, buf);
    snprintf(buf, sizeof(buf), "%lu MB", (unsigned long)(hdr >> 20));
    check("Flash i image-header", hdr == 16u << 20, buf);
    snprintf(buf, sizeof(buf), "read_mode=%d (QIO=%d)", esp_flash_default_chip->read_mode, SPI_FLASH_QIO);
    check("Flash-modus QIO", esp_flash_default_chip->read_mode == SPI_FLASH_QIO, buf);

    bool psram_ok = esp_psram_is_initialized();
    size_t psram = psram_ok ? esp_psram_get_size() : 0;
    snprintf(buf, sizeof(buf), "%u KB", (unsigned)(psram >> 10));
    check("PSRAM (oktal) 8 MB", psram == 8u << 20, buf);

    const size_t test_sz = 4u << 20;
    uint8_t *p = heap_caps_malloc(test_sz, MALLOC_CAP_SPIRAM);
    bool mem_ok = false;
    if (p) {
        for (size_t i = 0; i < test_sz; i++) p[i] = (uint8_t)(i * 31 + 7);
        mem_ok = true;
        for (size_t i = 0; i < test_sz; i++) {
            if (p[i] != (uint8_t)(i * 31 + 7)) { mem_ok = false; break; }
        }
        heap_caps_free(p);
    }
    check("PSRAM skriv/les 4 MB", mem_ok, p ? "mønster sjekket" : "malloc feilet");

    // RGB-LED: rød -> grønn -> blå -> av
    if (board_rgb_init() == ESP_OK) {
        board_rgb_set(32, 0, 0); vTaskDelay(pdMS_TO_TICKS(400));
        board_rgb_set(0, 32, 0); vTaskDelay(pdMS_TO_TICKS(400));
        board_rgb_set(0, 0, 32); vTaskDelay(pdMS_TO_TICKS(400));
        board_rgb_set(0, 0, 0);
        printf("%-28s %-26s %s\n", "RGB-LED GPIO21", "rød/grønn/blå?", "(se på kortet)");
    } else {
        check("RGB-LED init", false, "RMT feilet");
    }

#if TEST_EXTERNAL_MODULES
    // ADS1115: svarer brikken på adressen sin? (sjekker SDA/SCL og ADDR-koblingen)
    const i2c_master_bus_config_t bus_cfg = {
        .i2c_port = BOARD_I2C_PORT,
        .sda_io_num = BOARD_I2C_SDA,
        .scl_io_num = BOARD_I2C_SCL,
        .clk_source = I2C_CLK_SRC_DEFAULT,
        .glitch_ignore_cnt = 7,
        .flags.enable_internal_pullup = true,
    };
    i2c_master_bus_handle_t bus = NULL;
    esp_err_t i2c_err = i2c_new_master_bus(&bus_cfg, &bus);
    if (i2c_err == ESP_OK) {
        i2c_err = i2c_master_probe(bus, BOARD_ADS1115_ADDR, 100);
        i2c_del_master_bus(bus);
    }
    snprintf(buf, sizeof(buf), "0x%02X: %s", BOARD_ADS1115_ADDR, esp_err_to_name(i2c_err));
    check("ADS1115 på I2C", i2c_err == ESP_OK, buf);
#endif

    // W5500 + DHCP
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_eth_handle_t eth = NULL;
    esp_err_t err = board_eth_init(&eth);
    check("W5500 init", err == ESP_OK, esp_err_to_name(err));
    if (err == ESP_OK) {
        esp_netif_config_t cfg = ESP_NETIF_DEFAULT_ETH();
        esp_netif_t *netif = esp_netif_new(&cfg);
        ESP_ERROR_CHECK(esp_netif_attach(netif, esp_eth_new_netif_glue(eth)));
        ESP_ERROR_CHECK(esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, on_eth_event, NULL));
        ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, IP_EVENT_ETH_GOT_IP, on_got_ip, NULL));
        ESP_ERROR_CHECK(esp_eth_start(eth));
        uint8_t mac[6];
        esp_eth_ioctl(eth, ETH_CMD_G_MAC_ADDR, mac);
        printf("[ETH] MAC " MACSTR "\n", MAC2STR(mac));

        int waited_ms = 0;
        while (!s_got_ip && waited_ms < DHCP_TIMEOUT_MS) {
            vTaskDelay(pdMS_TO_TICKS(100));
            waited_ms += 100;
        }
        snprintf(buf, sizeof(buf), s_got_ip ? "IP etter %d ms" : "ingen IP etter %d ms", waited_ms);
        check("Ethernet DHCP-adresse", s_got_ip, buf);
    }

    printf("=== %d feil ===\n", s_fail);
    TEST_ASSERT_EQUAL_MESSAGE(0, s_fail, "se linjene over som ender med FEIL");
}

void app_main(void)
{
    vTaskDelay(pdMS_TO_TICKS(1500));  // tid til at PlatformIO rekker å åpne serieporten
    UNITY_BEGIN();
    RUN_TEST(test_board_hardware);
    UNITY_END();
}
