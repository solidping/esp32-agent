#include "http.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "esp_crt_bundle.h"
#include "esp_http_client.h"
#include "esp_log.h"
#include "identity.h"

static const char *TAG = "http";

static void set_clock(const char *date)
{
    struct tm utc = {0};
    if (strptime(date, "%a, %d %b %Y %H:%M:%S", &utc) == NULL) {
        return;
    }
    time_t now = mktime(&utc); // the board has no time zone: local time is UTC
    if (llabs((long long)now - time(NULL)) > 2) {
        struct timeval value = {.tv_sec = now};
        settimeofday(&value, NULL);
        ESP_LOGI(TAG, "clock set to %s", date);
    }
}

static esp_err_t on_event(esp_http_client_event_t *event)
{
    http_answer_t *answer = event->user_data;
    if (event->event_id == HTTP_EVENT_ON_HEADER) {
        if (strcasecmp(event->header_key, "Date") == 0) {
            set_clock(event->header_value);
        } else if (strcasecmp(event->header_key, "Location") == 0) {
            strlcpy(answer->location, event->header_value, sizeof(answer->location));
        }
    } else if (event->event_id == HTTP_EVENT_ON_CONNECTED) {
        answer->body[0] = '\0'; // A redirect starts a new answer.
    } else if (event->event_id == HTTP_EVENT_ON_DATA) {
        size_t used = strlen(answer->body);
        size_t room = sizeof(answer->body) - 1 - used;
        size_t len = (size_t)event->data_len < room ? (size_t)event->data_len : room;
        memcpy(answer->body + used, event->data, len);
        answer->body[used + len] = '\0';
    }
    return ESP_OK;
}

static esp_http_client_handle_t new_client(const char *url, bool follow, http_answer_t *answer)
{
    memset(answer, 0, sizeof(*answer));
    esp_http_client_config_t config = {
        .url = url,
        .event_handler = on_event,
        .user_data = answer,
        .timeout_ms = 10000,
        .disable_auto_redirect = !follow,
        .crt_bundle_attach = esp_crt_bundle_attach,
    };
    return esp_http_client_init(&config);
}

static bool perform(esp_http_client_handle_t client, const char *url, http_answer_t *answer)
{
    esp_err_t err = esp_http_client_perform(client);
    answer->status = esp_http_client_get_status_code(client);
    esp_http_client_cleanup(client);
    // A 401 is an answer like another: esp_http_client reports an error because it cannot log in.
    if (err != ESP_OK && answer->status != 401) {
        ESP_LOGW(TAG, "%s: %s", url, esp_err_to_name(err));
        return false;
    }
    return true;
}

bool http_get(const char *url, http_answer_t *answer)
{
    esp_http_client_handle_t client = new_client(url, true, answer);
    return client != NULL && perform(client, url, answer);
}

static esp_http_client_handle_t new_post(const char *url, const char *body, http_answer_t *answer)
{
    esp_http_client_handle_t client = new_client(url, false, answer);
    if (client != NULL) {
        esp_http_client_set_method(client, HTTP_METHOD_POST);
        esp_http_client_set_header(client, "Content-Type", "application/json");
        esp_http_client_set_post_field(client, body, strlen(body));
    }
    return client;
}

bool http_post(const char *url, const char *body, http_answer_t *answer)
{
    esp_http_client_handle_t client = new_post(url, body, answer);
    return client != NULL && perform(client, url, answer);
}

bool http_post_signed(const char *server_url, const char *path, const char *body, http_answer_t *answer)
{
    char url[SERVER_URL_MAX + 64];
    snprintf(url, sizeof(url), "%s%s", server_url, path);
    esp_http_client_handle_t client = new_post(url, body, answer);
    if (client == NULL) {
        return false;
    }
    signature_t signature;
    identity_sign("POST", path, body, &signature);
    esp_http_client_set_header(client, "X-Sp-Timestamp", signature.timestamp);
    esp_http_client_set_header(client, "X-Sp-Nonce", signature.nonce);
    esp_http_client_set_header(client, "X-Sp-Signature", signature.signature);
    esp_http_client_set_header(client, "X-Sp-Signature-Version", "2");
    return perform(client, url, answer);
}

bool json_text(const char *json, const char *name, char *out, size_t size)
{
    char quoted[32];
    snprintf(quoted, sizeof(quoted), "\"%s\"", name);
    const char *value = strstr(json, quoted);
    if (value == NULL) {
        return false;
    }
    value += strlen(quoted);
    value += strspn(value, " \t\r\n:");
    if (*value++ != '"') {
        return false;
    }
    size_t len = strcspn(value, "\"\\");
    if (value[len] != '"' || len == 0 || len >= size) {
        return false;
    }
    memcpy(out, value, len);
    out[len] = '\0';
    return true;
}
