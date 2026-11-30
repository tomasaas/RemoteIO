#include "http_auth.h"

#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "mbedtls/base64.h"
#include "mbedtls/constant_time.h"

#define PREFIX            "Basic "
#define PREFIX_LENGTH     (sizeof(PREFIX) - 1)
#define LOGIN_MAX_LENGTH  (USERNAME_MAX_LENGTH + 1 + PASSWORD_MAX_LENGTH)  // Med kolon mellom
#define BASE64_MAX_LENGTH ((LOGIN_MAX_LENGTH + 2) / 3 * 4)
#define VALUE_SIZE        (PREFIX_LENGTH + BASE64_MAX_LENGTH + 1)

static char s_expected[VALUE_SIZE];

esp_err_t http_auth_start(const login_settings_t *login)
{
    char text[LOGIN_MAX_LENGTH + 1];
    int text_length = snprintf(text, sizeof(text), "%s:%s", login->username, login->password);

    memcpy(s_expected, PREFIX, PREFIX_LENGTH);
    size_t written = 0;
    int result = mbedtls_base64_encode((unsigned char *)s_expected + PREFIX_LENGTH, VALUE_SIZE - PREFIX_LENGTH,
                                       &written, (const unsigned char *)text, text_length);
    if (result != 0) {
        memset(s_expected, 0, sizeof(s_expected));
        return ESP_ERR_INVALID_SIZE;
    }
    return ESP_OK;
}

auth_state_t http_auth_check(httpd_req_t *req)
{
    size_t length = httpd_req_get_hdr_value_len(req, "Authorization");
    if (length == 0) {
        return AUTH_MISSING;
    }
    size_t expected_length = strlen(s_expected);

    // BESKYTTER MOT: En innlogging med feil lengde, eller at http_auth_start() feilet.
    // UTEN DETTE:    En tom forventet verdi kan godta en tom innlogging.
    if (expected_length == 0 || length != expected_length) {
        return AUTH_INVALID;
    }
    char value[VALUE_SIZE];
    if (httpd_req_get_hdr_value_str(req, "Authorization", value, sizeof(value)) != ESP_OK) {
        return AUTH_INVALID;
    }
    if (strncasecmp(value, PREFIX, PREFIX_LENGTH) != 0) {
        return AUTH_INVALID;
    }

    // BESKYTTER MOT: En vanlig sammenligning stopper ved første feil tegn.
    // UTEN DETTE:    Svartiden kan avsløre hvor mye av innloggingen som er riktig.
    bool is_same = mbedtls_ct_memcmp(value + PREFIX_LENGTH, s_expected + PREFIX_LENGTH,
                                     expected_length - PREFIX_LENGTH) == 0;
    return is_same ? AUTH_VALID : AUTH_INVALID;
}

const char *http_auth_value(void)
{
    return s_expected;
}
