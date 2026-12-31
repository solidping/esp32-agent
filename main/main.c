#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include "board.h"
#include "checks.h"
#include "connection.h"
#include "dns.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "identity.h"
#include "lights.h"
#include "name.h"
#include "report.h"
#include "settings.h"
#include "setup.h"
#include "start.h"
#include "update.h"
#include "wifi.h"

#define TICK_MS 50
#define HOLD_SETUP_MS 5000
#define HOLD_ERASE_MS 15000
#define BANNER_MS 15000
#define RGB_LOW 6 // of 255: a light in a dark room, not a lamp
#define RGB_HIGH 80

static const char *TAG = "agent";

static void print_banner(void)
{
#if CONFIG_AGENT_ETHERNET
    esp_ip4_addr_t ip = {.addr = wifi_setup_ip()};
    if (ip.addr == 0) {
        printf("\n  SolidPing setup: plug the network cable in\n  Device code  %s\n\n", identity_device_code());
        return;
    }
    printf("\n"
           "  SolidPing setup\n"
           "  Open         http://" SETUP_NAME " or http://" IPSTR "\n"
           "  Device code  %s\n\n",
           IP2STR(&ip), identity_device_code());
#else
    printf("\n"
           "  SolidPing setup\n"
           "  1. Join the Wi-Fi network  %s (no password)\n"
           "  2. Open                    http://" HOTSPOT_IP_STR "\n"
           "  Device code                %s\n\n",
           name_hotspot(), identity_device_code());
#endif
}

static void erase(void)
{
    ESP_LOGW(TAG, "erasing the settings and the identity");
    settings_erase_all();
    esp_restart();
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
        } else if (strcmp(line, "setup") == 0) {
            setup_open();
        } else if (strcmp(line, "erase") == 0) {
            erase();
        } else if (strcmp(line, "update") == 0) {
            update_request();
        } else if (line[0] != '\0') {
            printf("unknown command, try: setup, update, erase, flash\n");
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
        erase();
    } else if (held_ms >= HOLD_SETUP_MS) {
        setup_open();
    } else {
        connection_retry();
    }
}

static bool shows_update(void)
{
    return update_is_installing() && !setup_is_open(); // which it waits for
}

static bool blue_led(uint32_t now_ms, uint32_t held_ms, link_t link)
{
    if (held_ms >= HOLD_ERASE_MS) {
        return now_ms / 100 % 2; // release now: erase
    }
    if (held_ms >= HOLD_SETUP_MS) {
        return true; // release now: setup
    }
    if (shows_update()) {
        return lights_update(now_ms) == UPDATE_BLUE;
    }
    return lights_blue(now_ms, link);
}

static void rgb_led(uint32_t now_ms, link_t link)
{
    if (shows_update()) {
        update_light_t light = lights_update(now_ms);
        board_rgb(light == UPDATE_WHITE ? RGB_HIGH : 0, light == UPDATE_BLUE ? 0 : RGB_HIGH, RGB_HIGH);
        return;
    }
    checks_count_t checks = checks_count();
    switch (lights_check(now_ms, checks.started, checks.ended, checks.failed)) {
    case LIGHT_CHECKING:
        board_rgb(RGB_HIGH, RGB_HIGH, RGB_HIGH);
        return;
    case LIGHT_GOOD:
        board_rgb(0, RGB_HIGH, 0);
        return;
    case LIGHT_BAD:
        board_rgb(RGB_HIGH, 0, 0);
        return;
    case LIGHT_NONE:
        break;
    }
    switch (link) {
    case LINK_SERVER:
        board_rgb(0, RGB_LOW, 0);
        break;
    case LINK_WIFI:
        board_rgb(RGB_LOW, RGB_LOW * 2 / 3, 0); // yellow: with as much green as red it looks green
        break;
    default:
        board_rgb(RGB_LOW, 0, 0);
    }
}

static link_t current_link(void)
{
    // During a setup the board leaves its server, and waits for the next network.
    if (!setup_lets_connect() || !wifi_is_online()) {
        return LINK_NONE;
    }
    return connection_state() == CONNECTION_ONLINE ? LINK_SERVER : LINK_WIFI;
}

void app_main(void)
{
    start_init();
    board_init();
    settings_init();
    report_init();
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    name_init();
    wifi_init();
    identity_init(); // after the network, see identity.h
    setup_init();
    connection_init();
    update_init();
    ESP_LOGI(TAG, CONFIG_AGENT_BOARD_NAME ", %s, device code %s", name_network(), identity_device_code());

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
        link_t link = current_link();
        board_led(blue_led(now, held, link));
        rgb_led(now, link);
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
