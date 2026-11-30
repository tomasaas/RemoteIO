// Tilfeldige byte til passord og boot_id.

#pragma once

#include <stddef.h>

/** Skal bare brukes under oppstart, før noe bruker ADC, Wi-Fi eller Bluetooth. */
void random_bytes(void *buffer, size_t length);
