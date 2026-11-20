// Waveshare ESP32-S3-ETH (SKU 28972) – board-støtte for ESP-IDF 5.5.3
//
// Kilder:
//   Waveshare pinout-bilde ESP32-S3-ETH-details-15 (W5500, microSD, USB, UART0, header)
//   https://www.waveshare.com/wiki/ESP32-S3-ETH (WS2812 på GPIO21, W25Q128 16 MB)
//   https://www.espboards.dev/esp32/waveshare-esp32-s3-eth/ (innebygd USB, QIO,
//     BOOT = GPIO0, GPIO21 deles mellom header og WS2812)
//   E-post fra Waveshare-support 20.11.2026 (W5500-pinner bekreftet)
//   Espressif ESP32-S3-datablad: S3R8 = 8 MB oktal PSRAM, strapping GPIO0/3/45/46
//   Eksterne moduler: "Verifisering av ESP32-S3-ETH GPIO" (18.11.2026), men
//     I2C SDA flyttet fra GPIO21 til GPIO15 (GPIO21 driver WS2812-LED-en)
//
// Opptatt på kortet:
//   GPIO33–37  oktal PSRAM (står på headeren, men kan IKKE brukes)
//   GPIO19/20  innebygd USB D-/D+ (USB-C, konsoll)
//   GPIO9–14   W5500             GPIO4–7   microSD (SPI)
//   GPIO21     WS2812 RGB-LED (også header-pinne 35)
//   GPIO0      BOOT-knapp (strapping)
//
// Brukt av eksterne moduler på headeren:
//   GPIO15 (pinne 29) I2C SDA  -> ADS1115     GPIO17 (pinne 34) I2C SCL -> ADS1115
//   GPIO16 (pinne 32) UART1 TX -> RS485 (B) RXD
//   GPIO18 (pinne 31) UART1 RX <- RS485 (B) TXD   (kamera-D7, ledig uten kamera)
//
// Ledige på headeren:
//   1, 2, 38, 39, 40, 41, 42, 47, 48
// Ledige, men med forbehold:
//   3, 45, 46  strapping-pinner – ekstern pull-up/-down kan hindre oppstart
//   43, 44     UART0 – ROM-en skriver oppstartslogg på GPIO43 ved hver reset

#pragma once

#include <stdint.h>
#include "esp_err.h"
#include "esp_eth_driver.h"
#include "driver/gpio.h"
#include "driver/spi_common.h"
#include "hal/i2c_types.h"
#include "hal/uart_types.h"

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
#define BOARD_ETH_SPI_MHZ    16   // samme som ESP-IDF sitt ethernet-eksempel

// ---- microSD (SPI-modus, egen buss SPI3) ----
#define BOARD_SD_SPI_HOST    SPI3_HOST
#define BOARD_SD_CS          GPIO_NUM_4
#define BOARD_SD_MISO        GPIO_NUM_5
#define BOARD_SD_MOSI        GPIO_NUM_6
#define BOARD_SD_SCK         GPIO_NUM_7

// ---- WS2812 RGB-LED ----
#define BOARD_RGB_LED        GPIO_NUM_21   // fargerekkefølge GRB

// ---- ADS1115 (ekstern modul, I2C) – måler 4–20 mA over shunten ----
#define BOARD_I2C_PORT       I2C_NUM_0
#define BOARD_I2C_SDA        GPIO_NUM_15
#define BOARD_I2C_SCL        GPIO_NUM_17
#define BOARD_ADS1115_ADDR   0x48          // ADDR-pinnen koblet til GND

// ---- RS485 (ekstern modul Waveshare TTL TO RS485 (B), UART1) ----
// Modulen har bare VCC/GND/TXD/RXD på TTL-siden: ingen DE/RE-pinne,
// så sende/motta-retningen styres i modulen og ikke fra ESP32.
#define BOARD_RS485_UART     UART_NUM_1
#define BOARD_RS485_TX       GPIO_NUM_16   // -> modulens RXD
#define BOARD_RS485_RX       GPIO_NUM_18   // <- modulens TXD

// ---- Øvrig ----
#define BOARD_BOOT_BUTTON    GPIO_NUM_0
#define BOARD_USB_DN         GPIO_NUM_19
#define BOARD_USB_DP         GPIO_NUM_20

/**
 * Starter SPI2-bussen og W5500 (MAC + PHY), installerer Ethernet-driveren
 * og setter MAC-adressen (W5500 har ingen fabrikk-MAC; ESP_MAC_ETH fra eFuse brukes).
 * Driveren leser W5500-registeret VERSIONR under init og feiler hvis det ikke er 0x04,
 * så ESP_OK betyr at SPI-pinnene, CS og reset er riktige.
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
