#include "settings.h"

#include <string.h>

#include "nvs.h"
#include "nvs_flash.h"
#include "sdkconfig.h"

static nvs_handle_t s_nvs;

void settings_init(void)
{
    // Never erased automatically on an error: that would silently change the board's identity.
    ESP_ERROR_CHECK(nvs_flash_init());
    ESP_ERROR_CHECK(nvs_open("agent", NVS_READWRITE, &s_nvs));
}

void settings_load(settings_t *out)
{
    // One blob, so that a power cut never leaves a new network with an old password.
    memset(out, 0, sizeof(*out));
    size_t size = sizeof(*out);
    if (nvs_get_blob(s_nvs, "settings", out, &size) != ESP_OK) {
        memset(out, 0, sizeof(*out));
        strlcpy(out->server_url, CONFIG_AGENT_DEFAULT_SERVER_URL, sizeof(out->server_url));
    }
}

esp_err_t settings_save(const settings_t *settings)
{
    return settings_set_blob("settings", settings, sizeof(*settings));
}

void settings_load_relay_list(relay_list_t out)
{
    if (!settings_get_blob("relay", out, sizeof(relay_list_t))) {
        out[0] = '\0';
    }
}

esp_err_t settings_save_relay_list(const relay_list_t list)
{
    relay_list_t saved;
    settings_load_relay_list(saved);
    return strcmp(saved, list) == 0 ? ESP_OK : settings_set_blob("relay", list, sizeof(relay_list_t));
}

int settings_load_update_hours(void)
{
    uint8_t hours;
    return settings_get_blob("updateHours", &hours, sizeof(hours)) && hours > 0 ? hours : 24;
}

esp_err_t settings_save_update_hours(int hours)
{
    uint8_t value = hours;
    return hours == settings_load_update_hours() ? ESP_OK : settings_set_blob("updateHours", &value, sizeof(value));
}

bool settings_get_blob(const char *key, void *out, size_t size)
{
    size_t stored = 0;
    if (nvs_get_blob(s_nvs, key, NULL, &stored) != ESP_OK || stored != size) {
        return false;
    }
    return nvs_get_blob(s_nvs, key, out, &stored) == ESP_OK;
}

esp_err_t settings_set_blob(const char *key, const void *value, size_t size)
{
    esp_err_t err = nvs_set_blob(s_nvs, key, value, size);
    return err == ESP_OK ? nvs_commit(s_nvs) : err;
}

void settings_erase_all(void)
{
    ESP_ERROR_CHECK(nvs_erase_all(s_nvs));
    ESP_ERROR_CHECK(nvs_commit(s_nvs));
}
