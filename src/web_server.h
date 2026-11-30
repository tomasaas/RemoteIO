// Webserveren: den innebygde siden og API-et under /api/v1/.
// Alle endepunktene krever innlogging, og POST krever også headeren X-Remote-IO: 1.

#pragma once

#include "esp_err.h"

/** Krever at TCP/IP, innlogging, innstillinger og boot_id er klare. */
esp_err_t web_server_start(void);
