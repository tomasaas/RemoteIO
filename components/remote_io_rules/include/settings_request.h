// Leser innstillinger fra websiden. Reglene for verdiene ligger i interlocks.c.

#pragma once

#include "remote_io_limits.h"
#include "system_facts.h"

// Innloggingen lagres samlet i NVS (login_v1). Formatet og størrelsen er låst.
typedef struct {
    char username[USERNAME_MAX_LENGTH + 1];
    char password[PASSWORD_MAX_LENGTH + 1];
    uint8_t password_is_generated;  // 1 = ikke byttet ennå, så det vises på USB
} login_settings_t;

typedef struct {
    network_settings_t network;   // IP i bruk etter omstart
    network_settings_t recovery;  // IP for BOOT 5 s
    login_settings_t login;
} remote_io_settings_t;

/**
 * Leser JSON-teksten og fyller ut facts, så forriglingene kan sjekke den.
 * settings skal inneholde dagens innstillinger. Et tomt passord beholder det gamle.
 * settings kan bare lagres hvis ingen forrigling i GROUP_SETTINGS stopper.
 */
void settings_request_parse(const char *text, settings_request_facts_t *facts, remote_io_settings_t *settings);
