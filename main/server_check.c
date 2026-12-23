#include "server_check.h"

#include <stdio.h>
#include <string.h>

#include "esp_log.h"
#include "http.h"

#define VERSION_PATH "/api/mgmt/version"

static const char *TAG = "server";

// Keeps the address the server redirects to, http to https most of the time: signed requests
// follow no redirect.
static void follow_redirect(char *url, const char *location)
{
    size_t len = strlen(location);
    size_t path_len = strlen(VERSION_PATH);
    if (len <= path_len || strcmp(location + len - path_len, VERSION_PATH) != 0 ||
        strncmp(location, "http", 4) != 0 || len - path_len > SERVER_URL_MAX) {
        return;
    }
    memcpy(url, location, len - path_len);
    url[len - path_len] = '\0';
}

bool server_check(char *url, char *version, size_t version_size)
{
    char full_url[SERVER_URL_MAX + 32];
    snprintf(full_url, sizeof(full_url), "%s" VERSION_PATH, url);

    static http_answer_t answer; // One check runs at a time.
    if (!http_get(full_url, &answer)) {
        return false;
    }
    if (answer.status != 200) {
        ESP_LOGW(TAG, "%s: HTTP status %d", full_url, answer.status);
        return false;
    }
    if (!json_text(answer.body, "version", version, version_size)) {
        return false;
    }
    follow_redirect(url, answer.location);
    return true;
}
