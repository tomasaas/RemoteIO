// Basic Auth. Innloggingen skal aldri logges eller returneres.

#pragma once

#include "esp_err.h"
#include "esp_http_server.h"
#include "settings_request.h"
#include "system_facts.h"

/** Lager den riktige Authorization-verdien. Kalles før webserveren og selvtesten starter. */
esp_err_t http_auth_start(const login_settings_t *login);

auth_state_t http_auth_check(httpd_req_t *req);

/** Hele Authorization-verdien. Bare for selvtesten. */
const char *http_auth_value(void);
