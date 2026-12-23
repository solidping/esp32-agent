#include "server_check.h"

#include <stdio.h>
#include <string.h>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "settings.h"

static const char *TAG = "server";

typedef struct {
    char data[1024];
    size_t len;
} body_t;

static esp_err_t on_event(esp_http_client_event_t *event)
{
    body_t *body = event->user_data;
    if (event->event_id == HTTP_EVENT_ON_CONNECTED) {
        body->len = 0; // A redirect starts a new answer.
    } else if (event->event_id == HTTP_EVENT_ON_DATA) {
        size_t room = sizeof(body->data) - 1 - body->len;
        size_t len = (size_t)event->data_len < room ? (size_t)event->data_len : room;
        memcpy(body->data + body->len, event->data, len);
        body->len += len;
    }
    return ESP_OK;
}

static bool parse_version(const char *json, char *version, size_t version_size)
{
    const char *value = strstr(json, "\"version\"");
    if (value == NULL) {
        return false;
    }
    value += strlen("\"version\"");
    value += strspn(value, " \t\r\n:");
    if (*value++ != '"') {
        return false;
    }
    size_t len = strcspn(value, "\"\\");
    if (value[len] != '"' || len == 0 || len >= version_size) {
        return false;
    }
    memcpy(version, value, len);
    version[len] = '\0';
    return true;
}

bool server_check(const char *url, char *version, size_t version_size)
{
    char full_url[SERVER_URL_MAX + 32];
    snprintf(full_url, sizeof(full_url), "%s/api/mgmt/version", url);

    static body_t body; // One check runs at a time.
    memset(&body, 0, sizeof(body));
    esp_http_client_config_t config = {
        .url = full_url,
        .event_handler = on_event,
        .user_data = &body,
        .timeout_ms = 10000,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    esp_http_client_handle_t client = esp_http_client_init(&config);
    if (client == NULL) {
        return false;
    }
    esp_err_t err = esp_http_client_perform(client);
    int status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);

    if (err != ESP_OK || status != 200) {
        ESP_LOGW(TAG, "%s: %s, HTTP status %d", full_url, esp_err_to_name(err), status);
        return false;
    }
    return parse_version(body.data, version, version_size);
}
