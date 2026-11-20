// =============================================================================
// BYGGE-SJEKK AV BOARD-OPPSETTET – Waveshare ESP32-S3-ETH
// =============================================================================
// HVA:  Kjører IKKE på kortet. Sjekkene skjer mens koden bygges (kompileres).
//       Hvis innstillingene (sdkconfig.defaults) eller pinnene
//       (waveshare_esp32_s3_eth.h) ikke stemmer med maskinvaren, stopper
//       byggingen med en forklarende feilmelding. Eksempler: feil flash-størrelse,
//       PSRAM av, W5500 av, feil konsoll, eller to funksjoner på samme pinne.
//
// KJØR: Skjer automatisk når maskinvaretesten bygges (pio test).
//       Går byggingen gjennom, er alt her OK.
//
// FEIL: Meldingen etter "#error" eller "static assertion failed" sier hva som er galt.
// =============================================================================

#include "sdkconfig.h"
#include "waveshare_esp32_s3_eth.h"

#if !CONFIG_IDF_TARGET_ESP32S3
#error "Target er ikke ESP32-S3"
#endif
#if !CONFIG_ESPTOOLPY_FLASHSIZE_16MB
#error "Flash-størrelse er ikke 16 MB (W25Q128)"
#endif
#if !CONFIG_ESPTOOLPY_FLASHMODE_QIO
#error "Flash-modus er ikke QIO"
#endif
#if !CONFIG_ESPTOOLPY_FLASHFREQ_80M
#error "Flash-frekvens er ikke 80 MHz"
#endif
#if !CONFIG_SPIRAM || !CONFIG_SPIRAM_MODE_OCT
#error "PSRAM er ikke aktivert som oktal (ESP32-S3R8 har oktal PSRAM)"
#endif
#if !CONFIG_SPIRAM_SPEED_80M
#error "PSRAM-frekvens er ikke 80 MHz"
#endif
#if !CONFIG_ETH_SPI_ETHERNET_W5500
#error "W5500-driveren er ikke aktivert"
#endif
#if CONFIG_ESP_DEFAULT_CPU_FREQ_MHZ != 240
#error "CPU er ikke 240 MHz"
#endif
#if !CONFIG_ESP_CONSOLE_USB_SERIAL_JTAG
#error "Konsollen er ikke innebygd USB (USB Serial/JTAG). Slett sdkconfig.waveshare_esp32_s3_eth og bygg på nytt?"
#endif
#if !CONFIG_PARTITION_TABLE_CUSTOM
#error "Egen partisjonstabell (partitions.csv) er ikke i bruk"
#endif

// Pinner i henhold til Waveshare pinout (kortet) og verifiseringsnotatet (eksterne moduler)
_Static_assert(BOARD_ETH_SPI_MOSI == 11 && BOARD_ETH_SPI_MISO == 12 && BOARD_ETH_SPI_SCLK == 13, "W5500 SPI-pinner");
_Static_assert(BOARD_ETH_SPI_CS == 14 && BOARD_ETH_INT == 10 && BOARD_ETH_RST == 9, "W5500 CS/INT/RST");
_Static_assert(BOARD_SD_CS == 4 && BOARD_SD_MISO == 5 && BOARD_SD_MOSI == 6 && BOARD_SD_SCK == 7, "microSD-pinner");
_Static_assert(BOARD_RGB_LED == 21, "RGB-LED");
_Static_assert(BOARD_I2C_SDA == 15 && BOARD_I2C_SCL == 17, "ADS1115 I2C-pinner");
_Static_assert(BOARD_RS485_TX == 16 && BOARD_RS485_RX == 18, "RS485 UART1-pinner");

// Ingen pinne kan ligge på oktal PSRAM (33–37), USB (19/20) eller strapping-pinnene (0/3/45/46)
#define GBIT(p) (1ULL << (p))
#define BOARD_PINS (GBIT(BOARD_ETH_SPI_MOSI) | GBIT(BOARD_ETH_SPI_MISO) | GBIT(BOARD_ETH_SPI_SCLK) |          \
                    GBIT(BOARD_ETH_SPI_CS) | GBIT(BOARD_ETH_INT) | GBIT(BOARD_ETH_RST) | GBIT(BOARD_SD_CS) |    \
                    GBIT(BOARD_SD_MISO) | GBIT(BOARD_SD_MOSI) | GBIT(BOARD_SD_SCK) | GBIT(BOARD_RGB_LED) |     \
                    GBIT(BOARD_I2C_SDA) | GBIT(BOARD_I2C_SCL) | GBIT(BOARD_RS485_TX) | GBIT(BOARD_RS485_RX))
#define RESERVED (GBIT(33) | GBIT(34) | GBIT(35) | GBIT(36) | GBIT(37) | GBIT(19) | GBIT(20) | \
                  GBIT(0) | GBIT(3) | GBIT(45) | GBIT(46))
_Static_assert((BOARD_PINS & RESERVED) == 0, "board-pinne kolliderer med PSRAM/USB/strapping");
// 15 ulike pinner -> 15 bit satt (ingen dobbeltbruk)
_Static_assert(__builtin_popcountll(BOARD_PINS) == 15, "to funksjoner deler samme GPIO");
