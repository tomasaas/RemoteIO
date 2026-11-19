// Waveshare ESP32-S3-ETH (SKU 28972) – board-støtte for ESP-IDF
//
// Kilder:
//   Waveshare pinout (ESP32-S3-ETH-details-15) – W5500, microSD, USB, UART0
//   docs.waveshare.com/ESP32-S3-ETH – WS2812 RGB-LED på GPIO21
//   Espressif ESP32-S3 datablad / Hardware Design Guidelines – S3R8 = 8 MB oktal PSRAM,
//     GPIO33–37 opptatt av oktal PSRAM, strapping-pinner GPIO0/3/45/46
//
// Opptatt på kortet:
//   GPIO33–37  oktal PSRAM            GPIO19/20  USB D-/D+ (USB-C)
//   GPIO9–14   W5500                  GPIO4–7    microSD
//   GPIO21     WS2812 RGB-LED         GPIO43/44  UART0 (konsoll)
//   GPIO0/3/45/46 strapping-pinner (BOOT-knapp på GPIO0)
//
// Ledige GPIO på headeren (kameradelen, når kamera ikke er montert):
//   1, 2, 15, 16, 17, 18, 38, 39, 40, 41, 42, 47, 48

#pragma once

#include <stdint.h>
#include "esp_err.h"
#include "esp_eth_driver.h"
#include "driver/gpio.h"
#include "driver/spi_common.h"

#ifdef __cplusplus
extern "C" {
#endif

// ---- W5500 Ethernet (SPI2) ----
#define BOARD_ETH_SPI_HOST   SPI2_HOST
#define BOARD_ETH_SPI_MOSI   GPIO_NUM_11
#define BOARD_ETH_SPI_MISO   GPIO_NUM_12
#define BOARD_ETH_SPI_SCLK   GPIO_NUM_13
#define BOARD_ETH_SPI_CS     GPIO_NUM_14
#define BOARD_ETH_INT        GPIO_NUM_10
#define BOARD_ETH_RST        GPIO_NUM_9
#define BOARD_ETH_PHY_ADDR   1
#define BOARD_ETH_SPI_MHZ    16   // samme standard som ESP-IDF sitt ethernet-eksempel

// ---- microSD (SPI-modus, egen buss SPI3) ----
#define BOARD_SD_SPI_HOST    SPI3_HOST
#define BOARD_SD_CS          GPIO_NUM_4
#define BOARD_SD_MISO        GPIO_NUM_5
#define BOARD_SD_MOSI        GPIO_NUM_6
#define BOARD_SD_SCK         GPIO_NUM_7

// ---- Øvrig ----
#define BOARD_RGB_LED        GPIO_NUM_21   // WS2812, GRB
#define BOARD_BOOT_BUTTON    GPIO_NUM_0
#define BOARD_UART0_TX       GPIO_NUM_43
#define BOARD_UART0_RX       GPIO_NUM_44
#define BOARD_USB_DN         GPIO_NUM_19
#define BOARD_USB_DP         GPIO_NUM_20

/**
 * Starter SPI2-bussen og W5500 (MAC + PHY), installerer Ethernet-driveren
 * og setter MAC-adressen (W5500 har ingen fabrikk-MAC; ESP_MAC_ETH fra eFuse brukes).
 * Krever gpio_install_isr_service() – gjøres her hvis den ikke allerede er installert.
 * Kall esp_eth_start() selv etter at netif er koblet til.
 */
esp_err_t board_eth_init(esp_eth_handle_t *out_handle);

/** Initialiserer RMT-kanal for WS2812-LED-en på GPIO21. */
esp_err_t board_rgb_init(void);

/** Setter fargen på RGB-LED-en (0–255 per kanal). */
esp_err_t board_rgb_set(uint8_t r, uint8_t g, uint8_t b);

#ifdef __cplusplus
}
#endif
