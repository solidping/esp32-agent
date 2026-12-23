#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_err.h"

#define SSID_MAX 32
#define PASSWORD_MAX 64
#define SERVER_URL_MAX 200
#define TOKEN_MAX 100

// What the phone gives the board. An empty ssid means "not set up yet".
typedef struct {
    char ssid[SSID_MAX + 1];
    char password[PASSWORD_MAX + 1];
    char server_url[SERVER_URL_MAX + 1];
    // New fields go at the end, and 0 must be their default: a board keeps the settings an older firmware saved.
    bool manual_updates;
    // From the setup code, empty without one. Forgotten once the server answered to it.
    char enrollment_token[TOKEN_MAX + 1];
} settings_t;

void settings_init(void);
void settings_load(settings_t *out);
esp_err_t settings_save(const settings_t *settings);

// Raw values kept beside the settings (identity key).
// settings_get_blob returns false when the value is missing or has another size.
bool settings_get_blob(const char *key, void *out, size_t size);
esp_err_t settings_set_blob(const char *key, const void *value, size_t size);

// Erases everything, identity included.
void settings_erase_all(void);
