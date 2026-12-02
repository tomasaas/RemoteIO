// OXYnor på RS485 (Modbus RTU), lest med espressif/esp-modbus.
// Kortet sender bare rå registre. Node-RED setter sammen flyttallene (CDAB) og tolker dem.
//
// Kilde for verdiene: user-guidelines/USR-M100-ETH – oppsett for OXYnor og ES-5.pdf.
// De er testet 25.11.2026 gjennom USR-M100 med Modbus Poll, ikke direkte fra dette kortet.

#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "esp_err.h"
#include "system_facts.h"

// 1 = kortet leser OXYnor. Sett 0 på benken uten sensor. Ellers vil en ny firmware på prøve
// rulle tilbake når status før OTA er ukjent, og gatewayen får aldri en komplett måling.
#define OXYNOR_IN_USE          1

// OXYnor sin standard: 19200 baud, 8 databit, ingen paritet, 2 stoppbit (register 4101 = 4, 4107 = 2).
#define OXYNOR_BAUD_RATE       19200
#define OXYNOR_SLAVE_ADDRESS   1
// Adressene brukes som de står i OXYnor sin protokoll (ikke 1-baserte). RTU: 01 03 13 1F 00 0C.
#define OXYNOR_FIRST_REGISTER  4895
// 6 flyttall på 2 registre hver: trykk, referanseamplitude, amplitude, fase, temperatur, oksygen.
#define OXYNOR_REGISTER_COUNT  12

typedef struct {
    bool has_registers;   // false = ingen gyldig avlesning etter oppstart
    uint32_t age_ms;      // Alderen på registrene, rundet opp
    uint16_t registers[OXYNOR_REGISTER_COUNT];
} oxynor_registers_t;

/** Starter Modbus-masteren og lesetasken. Gjør ingenting når OXYNOR_IN_USE er 0. */
esp_err_t oxynor_start(void);

/** Kalles i hovedløkken. Fyller ut alt unntatt before_ota. */
void oxynor_update_facts(sensor_facts_t *facts);

/** Siste gyldige registre. Webserveren avgjør med forriglingene om de kan sendes. */
oxynor_registers_t oxynor_get_registers(void);
