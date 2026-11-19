#include "waveshare_esp32_s3_eth.h"

#include "driver/spi_master.h"
#include "driver/rmt_tx.h"
#include "esp_check.h"
#include "esp_eth_mac_spi.h"
#include "esp_eth_phy.h"
#include "esp_mac.h"

static const char *TAG = "board";

// ---------------------------------------------------------------------------
// W5500 – samme sekvens som ESP-IDF examples/ethernet/basic (ethernet_init.c)
// ---------------------------------------------------------------------------
esp_err_t board_eth_init(esp_eth_handle_t *out_handle)
{
    ESP_RETURN_ON_FALSE(out_handle, ESP_ERR_INVALID_ARG, TAG, "out_handle er NULL");
    esp_err_t ret = ESP_OK;

    ret = gpio_install_isr_service(0);
    if (ret == ESP_ERR_INVALID_STATE) {
        ret = ESP_OK;  // allerede installert
    }
    ESP_RETURN_ON_ERROR(ret, TAG, "gpio_install_isr_service feilet");

    const spi_bus_config_t buscfg = {
        .mosi_io_num = BOARD_ETH_SPI_MOSI,
        .miso_io_num = BOARD_ETH_SPI_MISO,
        .sclk_io_num = BOARD_ETH_SPI_SCLK,
        .quadwp_io_num = -1,
        .quadhd_io_num = -1,
    };
    ESP_RETURN_ON_ERROR(spi_bus_initialize(BOARD_ETH_SPI_HOST, &buscfg, SPI_DMA_CH_AUTO), TAG, "SPI-buss feilet");

    spi_device_interface_config_t spi_devcfg = {
        .mode = 0,
        .clock_speed_hz = BOARD_ETH_SPI_MHZ * 1000 * 1000,
        .queue_size = 20,
        .spics_io_num = BOARD_ETH_SPI_CS,
    };

    eth_mac_config_t mac_config = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t phy_config = ETH_PHY_DEFAULT_CONFIG();
    phy_config.phy_addr = BOARD_ETH_PHY_ADDR;
    phy_config.reset_gpio_num = BOARD_ETH_RST;

    eth_w5500_config_t w5500_config = ETH_W5500_DEFAULT_CONFIG(BOARD_ETH_SPI_HOST, &spi_devcfg);
    w5500_config.int_gpio_num = BOARD_ETH_INT;

    esp_eth_mac_t *mac = esp_eth_mac_new_w5500(&w5500_config, &mac_config);
    esp_eth_phy_t *phy = esp_eth_phy_new_w5500(&phy_config);
    ESP_RETURN_ON_FALSE(mac && phy, ESP_FAIL, TAG, "W5500 MAC/PHY kunne ikke opprettes");

    esp_eth_config_t eth_config = ETH_DEFAULT_CONFIG(mac, phy);
    esp_eth_handle_t handle = NULL;
    ret = esp_eth_driver_install(&eth_config, &handle);
    if (ret != ESP_OK) {
        mac->del(mac);
        phy->del(phy);
        ESP_LOGE(TAG, "esp_eth_driver_install feilet: %s", esp_err_to_name(ret));
        return ret;
    }

    uint8_t mac_addr[6];
    ESP_RETURN_ON_ERROR(esp_read_mac(mac_addr, ESP_MAC_ETH), TAG, "esp_read_mac feilet");
    ESP_RETURN_ON_ERROR(esp_eth_ioctl(handle, ETH_CMD_S_MAC_ADDR, mac_addr), TAG, "sett MAC feilet");

    *out_handle = handle;
    return ESP_OK;
}

// ---------------------------------------------------------------------------
// WS2812 via RMT (bytes-encoder), 10 MHz oppløsning = 0,1 µs per tick
// T0H 0,3 µs / T0L 0,9 µs, T1H 0,9 µs / T1L 0,3 µs
// ---------------------------------------------------------------------------
static rmt_channel_handle_t s_rgb_chan;
static rmt_encoder_handle_t s_rgb_enc;

esp_err_t board_rgb_init(void)
{
    if (s_rgb_chan) {
        return ESP_OK;
    }
    const rmt_tx_channel_config_t chan_cfg = {
        .gpio_num = BOARD_RGB_LED,
        .clk_src = RMT_CLK_SRC_DEFAULT,
        .resolution_hz = 10 * 1000 * 1000,
        .mem_block_symbols = 64,
        .trans_queue_depth = 4,
    };
    ESP_RETURN_ON_ERROR(rmt_new_tx_channel(&chan_cfg, &s_rgb_chan), TAG, "RMT-kanal feilet");

    const rmt_bytes_encoder_config_t enc_cfg = {
        .bit0 = {.level0 = 1, .duration0 = 3, .level1 = 0, .duration1 = 9},
        .bit1 = {.level0 = 1, .duration0 = 9, .level1 = 0, .duration1 = 3},
        .flags.msb_first = 1,
    };
    ESP_RETURN_ON_ERROR(rmt_new_bytes_encoder(&enc_cfg, &s_rgb_enc), TAG, "RMT-encoder feilet");
    return rmt_enable(s_rgb_chan);
}

esp_err_t board_rgb_set(uint8_t r, uint8_t g, uint8_t b)
{
    ESP_RETURN_ON_FALSE(s_rgb_chan, ESP_ERR_INVALID_STATE, TAG, "kall board_rgb_init() først");
    const uint8_t grb[3] = {g, r, b};
    const rmt_transmit_config_t tx_cfg = {.loop_count = 0};
    ESP_RETURN_ON_ERROR(rmt_transmit(s_rgb_chan, s_rgb_enc, grb, sizeof(grb), &tx_cfg), TAG, "RMT-sending feilet");
    return rmt_tx_wait_all_done(s_rgb_chan, 100);
}
