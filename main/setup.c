#include "setup.h"

#include <string.h>

#include "dns.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "name.h"
#include "portal.h"
#include "server_check.h"
#include "wifi.h"

// A board that already works does not keep its hotspot open when nobody uses it.
#define IDLE_TIMEOUT_US (10LL * 60 * 1000 * 1000)
#define FINISH_DELAY_US (2LL * 1000 * 1000)

static const char *TAG = "setup";

static bool s_open;
static QueueHandle_t s_requests;
static portMUX_TYPE s_lock = portMUX_INITIALIZER_UNLOCKED; // guards the values below
static setup_status_t s_status;
static int64_t s_last_use;
static int64_t s_finish_at;
static relay_list_t s_relay_list; // of the request, like the next one: only the worker uses them while a try runs
static update_options_t s_updates;

static void set_phase(setup_phase_t phase, const char *error)
{
    taskENTER_CRITICAL(&s_lock);
    s_status.phase = phase;
    s_status.error = error;
    taskEXIT_CRITICAL(&s_lock);
}

bool setup_is_busy(void)
{
    setup_status_t status;
    setup_get_status(&status);
    return status.phase == SETUP_JOINING || status.phase == SETUP_CHECKING_SERVER;
}

static const char *join_error(wifi_result_t result)
{
    switch (result) {
    case WIFI_WRONG_PASSWORD:
        return "wrongPassword";
    case WIFI_NOT_FOUND:
        return "networkNotFound";
    case WIFI_NO_ADDRESS:
        return "noAddress";
    default:
        return "joinFailed";
    }
}

static void worker(void *arg)
{
    static settings_t request;
    char version[sizeof(s_status.server_version)];
    while (true) {
        xQueueReceive(s_requests, &request, portMAX_DELAY);
        // Let the page read that the try started: joining moves the hotspot to the channel of
        // the network, and phones lose it for a moment.
        vTaskDelay(pdMS_TO_TICKS(500));

        wifi_result_t result = wifi_join(request.ssid, request.password);
        if (result != WIFI_JOINED) {
            set_phase(SETUP_ERROR, join_error(result));
            continue;
        }
        set_phase(SETUP_CHECKING_SERVER, NULL);
        if (!server_check(request.server_url, version, sizeof(version))) {
            set_phase(SETUP_ERROR, "serverUnreachable");
            continue;
        }
        if (settings_save(&request) != ESP_OK || settings_save_relay_list(s_relay_list) != ESP_OK ||
            settings_save_update_options(&s_updates) != ESP_OK) {
            set_phase(SETUP_ERROR, "saveFailed");
            continue;
        }
        ESP_LOGI(TAG, "done: %s, SolidPing %s", request.server_url, version);
        taskENTER_CRITICAL(&s_lock);
        strlcpy(s_status.server_url, request.server_url, sizeof(s_status.server_url));
        strlcpy(s_status.server_version, version, sizeof(s_status.server_version));
        s_status.phase = SETUP_DONE;
        s_last_use = esp_timer_get_time();
        taskEXIT_CRITICAL(&s_lock);
    }
}

void setup_init(void)
{
    s_requests = xQueueCreate(1, sizeof(settings_t));
    // TLS runs on this task.
    xTaskCreate(worker, "setup", 8192, NULL, 5, NULL);
}

void setup_open(void)
{
    if (s_open) {
        return;
    }
    s_open = true;
    set_phase(SETUP_IDLE, NULL);
    taskENTER_CRITICAL(&s_lock);
    s_finish_at = 0;
    taskEXIT_CRITICAL(&s_lock);
    setup_touch();
    portal_scan(); // before the hotspot opens: a scan leaves its channel
    wifi_hotspot_start(name_hotspot());
    dns_start();
    portal_start();
}

void setup_close(void)
{
    if (!s_open) {
        return;
    }
    portal_stop();
    dns_stop();
    wifi_hotspot_stop();
    s_open = false;

    setup_status_t status;
    setup_get_status(&status);
    settings_t settings;
    settings_load(&settings);
    if (status.phase != SETUP_DONE && settings.ssid[0] != '\0') {
        wifi_join_forever(settings.ssid, settings.password);
    }
}

bool setup_is_open(void)
{
    return s_open;
}

bool setup_lets_connect(void)
{
    setup_status_t status;
    setup_get_status(&status);
    return !s_open || status.phase == SETUP_DONE;
}

bool setup_try(const settings_t *settings, const relay_list_t relay_list, const update_options_t *updates)
{
    taskENTER_CRITICAL(&s_lock);
    bool busy = s_status.phase == SETUP_JOINING || s_status.phase == SETUP_CHECKING_SERVER;
    if (!busy) {
        s_status.phase = SETUP_JOINING;
        s_status.error = NULL;
        s_status.server_version[0] = '\0';
        strlcpy(s_status.ssid, settings->ssid, sizeof(s_status.ssid));
        strlcpy(s_status.server_url, settings->server_url, sizeof(s_status.server_url));
    }
    taskEXIT_CRITICAL(&s_lock);
    if (!busy) {
        strlcpy(s_relay_list, relay_list, sizeof(s_relay_list));
        s_updates = *updates;
        xQueueSend(s_requests, settings, portMAX_DELAY);
    }
    return !busy;
}

void setup_get_status(setup_status_t *out)
{
    taskENTER_CRITICAL(&s_lock);
    *out = s_status;
    taskEXIT_CRITICAL(&s_lock);
}

void setup_finish(void)
{
    taskENTER_CRITICAL(&s_lock);
    if (s_status.phase == SETUP_DONE) {
        s_finish_at = esp_timer_get_time() + FINISH_DELAY_US;
    }
    taskEXIT_CRITICAL(&s_lock);
}

void setup_touch(void)
{
    taskENTER_CRITICAL(&s_lock);
    s_last_use = esp_timer_get_time();
    taskEXIT_CRITICAL(&s_lock);
}

void setup_tick(void)
{
    if (!s_open || setup_is_busy()) {
        return;
    }
    int64_t now = esp_timer_get_time();
    taskENTER_CRITICAL(&s_lock);
    bool finished = s_finish_at != 0 && now >= s_finish_at;
    bool idle = now - s_last_use >= IDLE_TIMEOUT_US;
    taskEXIT_CRITICAL(&s_lock);
    if (finished) {
        setup_close();
    } else if (idle) {
        settings_t settings;
        settings_load(&settings);
        if (settings.ssid[0] != '\0') {
            setup_close();
        } else {
            setup_touch();
        }
    }
}
