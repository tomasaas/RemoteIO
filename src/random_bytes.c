#include "random_bytes.h"

#include "bootloader_random.h"
#include "esp_random.h"

// BESKYTTER MOT: Wi-Fi og Bluetooth er av, så esp_random() mangler en god kilde til tilfeldighet.
// UTEN DETTE:    Passordet kan bli lettere å gjette, og to oppstarter kan få samme boot_id.
void random_bytes(void *buffer, size_t length)
{
    bootloader_random_enable();
    esp_fill_random(buffer, length);
    bootloader_random_disable();
}
