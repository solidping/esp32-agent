#include "report.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "checks.h"
#include "connection.h"
#include "esp_app_desc.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "http.h"
#include "settings.h"
#include "setup.h"
#include "start.h"
#include "update.h"
#include "wifi.h"

#define EVERY_S (4 * 60 * 60)
#define RETRY_S (60 * 60)
#define CLOCK_IS_SET 1767225600 // 2026: it starts in 1970

static const char *TAG = "report";

// Kept beside the settings.
typedef struct {
    char version[32];
    uint32_t crashes;
} history_t;

static history_t s_history;
static int64_t s_next_us = CONFIG_AGENT_UPDATE_DELAY_S * 1000000LL;

void report_init(void)
{
    const char *version = esp_app_get_description()->version;
    if (!settings_get_blob("history", &s_history, sizeof(s_history)) || strcmp(s_history.version, version) != 0) {
        // Another version ran before: the crash, if any, is not of this one.
        memset(&s_history, 0, sizeof(s_history));
        strlcpy(s_history.version, version, sizeof(s_history.version));
    } else if (start_was_crash()) {
        s_history.crashes++;
    } else {
        return;
    }
    settings_set_blob("history", &s_history, sizeof(s_history));
}

// A random UUID, created for the first report.
static void load_uid(char out[37])
{
    uint8_t uid[16];
    if (!settings_get_blob("reportUid", uid, sizeof(uid))) {
        esp_fill_random(uid, sizeof(uid));
        uid[6] = (uid[6] & 0x0f) | 0x40;
        uid[8] = (uid[8] & 0x3f) | 0x80;
        settings_set_blob("reportUid", uid, sizeof(uid));
    }
    for (int i = 0, at = 0; i < 16; i++) {
        at += sprintf(out + at, i == 4 || i == 6 || i == 8 || i == 10 ? "-%02x" : "%02x", uid[i]);
    }
}

static bool send(bool alpha)
{
    static char body[640];
    static http_answer_t answer;
    char uid[37];
    char date[21];
    char given_up[32];
    time_t now = time(NULL);
    struct tm utc;
    load_uid(uid);
    strftime(date, sizeof(date), "%Y-%m-%dT%H:%M:%SZ", gmtime_r(&now, &utc));
    update_given_up(given_up);
    snprintf(body, sizeof(body),
             "{\"schemaVersion\":1,\"installUid\":\"%s\",\"date\":\"%s\",\"version\":\"%s\","
             "\"context\":{\"board\":\"" CONFIG_AGENT_BOARD_ID "\",\"channel\":\"%s\",\"startReason\":\"%s\","
             "\"connected\":%s,\"givenUp\":\"%s\"},"
             "\"metrics\":{\"uptimeSeconds\":%" PRId64 ",\"crashes\":%" PRIu32 ",\"installs\":%d,"
             "\"lowestFreeMemory\":%" PRIu32 ",\"checks\":%" PRIu32 "}}",
             uid, date, s_history.version, alpha ? "alpha" : "stable", start_reason(),
             connection_state() == CONNECTION_ONLINE ? "true" : "false", given_up, esp_timer_get_time() / 1000000,
             s_history.crashes, update_tries(s_history.version), esp_get_minimum_free_heap_size(), checks_count().ended);
    if (!http_post(CONFIG_AGENT_REPORT_URL, body, &answer)) {
        return false;
    }
    if (answer.status / 100 != 2) {
        ESP_LOGW(TAG, "refused, HTTP status %d", answer.status);
        return false;
    }
    ESP_LOGI(TAG, "sent");
    return true;
}

void report_tick(void)
{
    if (esp_timer_get_time() < s_next_us || update_is_on_trial() || !wifi_is_online() || setup_is_open() ||
        time(NULL) < CLOCK_IS_SET) {
        return;
    }
    update_options_t options;
    settings_load_update_options(&options);
    if (options.reports) {
        s_next_us = (send(options.alpha) ? EVERY_S : RETRY_S) * 1000000LL + esp_timer_get_time();
    }
}
