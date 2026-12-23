#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "board.h"
#include "connection.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "identity.h"
#include "settings.h"
#include "setup.h"
#include "wifi.h"

#define TICK_MS 50
#define HOLD_SETUP_MS 5000
#define HOLD_ERASE_MS 15000
#define BANNER_MS 15000

static const char *TAG = "agent";

static void print_banner(void)
{
    printf("\n"
           "  SolidPing setup\n"
           "  1. Join the Wi-Fi network  %s (no password)\n"
           "  2. Open                    http://" HOTSPOT_IP_STR "\n"
           "  Device code                %s\n\n",
           setup_hotspot_name(), identity_device_code());
}

// Commands typed on the USB console, one per line.
static void handle_console(void)
{
    static char line[16];
    static size_t len;
    int c;
    while ((c = getchar()) != EOF) { // does not block
        if (c != '\n' && c != '\r') {
            if (len < sizeof(line) - 1) {
                line[len++] = (char)c;
            }
            continue;
        }
        line[len] = '\0';
        len = 0;
        if (strcmp(line, "flash") == 0) {
            printf("restarting in download mode\n");
            fflush(stdout);
            vTaskDelay(pdMS_TO_TICKS(100));
            board_restart_to_flash();
        } else if (line[0] != '\0') {
            printf("unknown command, try: flash\n");
        }
    }
    clearerr(stdin);
}

static void handle_button(uint32_t held_ms, bool released)
{
    if (!released) {
        return;
    }
    if (held_ms >= HOLD_ERASE_MS) {
        ESP_LOGW(TAG, "erasing the settings and the identity");
        settings_erase_all();
        esp_restart();
    } else if (held_ms >= HOLD_SETUP_MS) {
        setup_open();
    }
}

static bool led_state(uint32_t now_ms, uint32_t held_ms)
{
    if (held_ms >= HOLD_ERASE_MS) {
        return now_ms / 100 % 2; // release now: erase
    }
    if (held_ms >= HOLD_SETUP_MS) {
        return true; // release now: setup
    }
    if (setup_is_open()) {
        return now_ms / 1000 % 2; // slow blink: waiting for a phone
    }
    switch (connection_state()) {
    case CONNECTION_ONLINE:
        return true; // steady
    case CONNECTION_PENDING:
    case CONNECTION_REFUSED:
        return now_ms / 150 % 10 == 0 || now_ms / 150 % 10 == 2; // two flashes: look in SolidPing
    default:
        return now_ms / 250 % 2; // fast blink: joining
    }
}

void app_main(void)
{
    board_init();
    settings_init();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    wifi_init();
    identity_init(); // after the radio, see identity.h
    setup_init();
    connection_init();
    ESP_LOGI(TAG, CONFIG_AGENT_BOARD_NAME ", device code %s", identity_device_code());

    settings_t settings;
    settings_load(&settings);
    if (settings.ssid[0] == '\0') {
        setup_open();
    } else {
        wifi_join_forever(settings.ssid, settings.password);
    }

    uint32_t now = 0;
    uint32_t held = 0;
    uint32_t last_banner = 0;
    while (true) {
        bool pressed = board_button_pressed();
        handle_button(held, !pressed && held > 0);
        held = pressed ? held + TICK_MS : 0;
        board_led(led_state(now, held));
        setup_tick();
        handle_console();
        if (setup_is_open() && (last_banner == 0 || now - last_banner >= BANNER_MS)) {
            print_banner();
            ESP_LOGI(TAG, "free memory %" PRIu32 ", lowest %" PRIu32, esp_get_free_heap_size(),
                     esp_get_minimum_free_heap_size());
            last_banner = now > 0 ? now : 1;
        }
        vTaskDelay(pdMS_TO_TICKS(TICK_MS));
        now += TICK_MS;
    }
}
