// Selvtest: en innlogget GET til 127.0.0.1 med kontroll av JSON-svaret.
// Den tester webserver, innlogging og JSON, men ikke W5500. Den teller aldri som kontakt utenfra.

#pragma once

#include "esp_err.h"
#include "system_facts.h"

esp_err_t self_test_start(void);

/** Fyller ut resultatet. Kalles i hovedløkken. */
void self_test_update(device_facts_t *facts);
