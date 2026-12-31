#include "wifi.h"

#include <string.h>

#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_timer.h"
#include "esp_wifi.h"
#include "freertos/FreeRTOS.h"
#include "freertos/event_groups.h"
#include "name.h"
#include "sdkconfig.h"

#define JOIN_ATTEMPTS 2
#define JOIN_TIMEOUT_MS 20000
#define RECONNECT_DELAY_US (5 * 1000 * 1000)
#define SCAN_MAX 40

#define ONLINE BIT0
#define ASSOCIATED BIT1
#define DISCONNECTED BIT2

static const char *TAG = "wifi";

static EventGroupHandle_t s_events;
static esp_netif_t *s_hotspot;
static esp_timer_handle_t s_reconnect_timer;
static volatile bool s_reconnect; // reconnect after a disconnection
static volatile int s_reason;     // of the last disconnection

static void reconnect(void *arg)
{
    if (s_reconnect) {
        esp_wifi_connect();
    }
}

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == WIFI_EVENT && id == WIFI_EVENT_STA_CONNECTED) {
        xEventGroupSetBits(s_events, ASSOCIATED);
    } else if (base == WIFI_EVENT && id == WIFI_EVENT_STA_DISCONNECTED) {
        s_reason = ((wifi_event_sta_disconnected_t *)data)->reason;
        ESP_LOGI(TAG, "disconnected, reason %d", s_reason);
        xEventGroupClearBits(s_events, ONLINE | ASSOCIATED);
        xEventGroupSetBits(s_events, DISCONNECTED);
        if (s_reconnect) {
            esp_timer_stop(s_reconnect_timer);
            esp_timer_start_once(s_reconnect_timer, RECONNECT_DELAY_US);
        }
    } else if (base == IP_EVENT && id == IP_EVENT_STA_GOT_IP) {
        ESP_LOGI(TAG, "online, address " IPSTR, IP2STR(&((ip_event_got_ip_t *)data)->ip_info.ip));
        xEventGroupSetBits(s_events, ONLINE);
    } else if (base == IP_EVENT && id == IP_EVENT_STA_LOST_IP) {
        xEventGroupClearBits(s_events, ONLINE);
    }
}

void wifi_init(void)
{
    s_events = xEventGroupCreate();
    esp_timer_create_args_t timer = {.callback = reconnect, .name = "wifi_reconnect"};
    ESP_ERROR_CHECK(esp_timer_create(&timer, &s_reconnect_timer));

    // Sent with each request for an address: without it, routers show "espressif".
    ESP_ERROR_CHECK(esp_netif_set_hostname(esp_netif_create_default_wifi_sta(), name_network()));
    s_hotspot = esp_netif_create_default_wifi_ap();
    esp_netif_ip_info_t ip = {
        .ip.addr = HOTSPOT_IP,
        .gw.addr = HOTSPOT_IP,
        .netmask.addr = ESP_IP4TOADDR(255, 255, 255, 0),
    };
    ESP_ERROR_CHECK(esp_netif_dhcps_stop(s_hotspot));
    ESP_ERROR_CHECK(esp_netif_set_ip_info(s_hotspot, &ip));
    ESP_ERROR_CHECK(esp_netif_dhcps_start(s_hotspot));

    wifi_init_config_t config = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&config));
    ESP_ERROR_CHECK(esp_event_handler_register(WIFI_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    // settings.c stores the network, the driver must not keep a second copy.
    ESP_ERROR_CHECK(esp_wifi_set_storage(WIFI_STORAGE_RAM));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_start());
#if CONFIG_AGENT_WIFI_MAX_TX_POWER >= 0
    ESP_ERROR_CHECK(esp_wifi_set_max_tx_power(CONFIG_AGENT_WIFI_MAX_TX_POWER)); // the radio must be started
#endif
    // A sleeping radio answers up to 300 ms late, which every check would measure. The board is on USB power.
    ESP_ERROR_CHECK(esp_wifi_set_ps(WIFI_PS_NONE));
}

void wifi_hotspot_start(const char *ssid)
{
    wifi_config_t config = {
        .ap = {
            .channel = 1,
            .authmode = WIFI_AUTH_OPEN,
            .max_connection = 4,
        },
    };
    strlcpy((char *)config.ap.ssid, ssid, sizeof(config.ap.ssid));
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_APSTA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &config));
}

void wifi_hotspot_stop(void)
{
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
}

uint32_t wifi_setup_ip(void)
{
    return HOTSPOT_IP;
}

static bool is_enterprise(wifi_auth_mode_t mode)
{
    switch (mode) {
    case WIFI_AUTH_ENTERPRISE:
    case WIFI_AUTH_WPA3_ENTERPRISE:
    case WIFI_AUTH_WPA2_WPA3_ENTERPRISE:
    case WIFI_AUTH_WPA3_ENT_192:
        return true;
    default:
        return false;
    }
}

static void leave(void)
{
    s_reconnect = false;
    esp_timer_stop(s_reconnect_timer);
    xEventGroupClearBits(s_events, DISCONNECTED);
    bool associated = xEventGroupGetBits(s_events) & ASSOCIATED;
    esp_wifi_disconnect();
    // An attempt under way also ends with this event. Without one, nothing comes: do not wait long.
    xEventGroupWaitBits(s_events, DISCONNECTED, pdTRUE, pdFALSE, pdMS_TO_TICKS(associated ? 2000 : 500));
}

size_t wifi_scan(wifi_network_t *out, size_t max)
{
    static wifi_ap_record_t records[SCAN_MAX];
    uint16_t found = SCAN_MAX;
    // The radio refuses to scan during a connection attempt, and a board moved to another place
    // keeps trying its old network.
    if (!wifi_is_online()) {
        leave();
    }
    esp_err_t err = esp_wifi_scan_start(NULL, true);
    if (err == ESP_OK) {
        err = esp_wifi_scan_get_ap_records(&found, records);
    }
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "scan: %s", esp_err_to_name(err));
        return 0;
    }

    size_t count = 0;
    for (int i = 0; i < found && count < max; i++) { // already sorted by signal
        const char *ssid = (const char *)records[i].ssid;
        bool known = ssid[0] == '\0'; // hidden network
        for (size_t j = 0; j < count && !known; j++) {
            known = strcmp(out[j].ssid, ssid) == 0;
        }
        if (known) {
            continue;
        }
        strlcpy(out[count].ssid, ssid, sizeof(out[count].ssid));
        out[count].rssi = records[i].rssi;
        out[count].secured = records[i].authmode != WIFI_AUTH_OPEN && records[i].authmode != WIFI_AUTH_OWE;
        out[count].supported = !is_enterprise(records[i].authmode);
        count++;
    }
    return count;
}

static void configure(const char *ssid, const char *password)
{
    wifi_config_t config = {
        .sta = {
            .sae_pwe_h2e = WPA3_SAE_PWE_BOTH,
            .scan_method = WIFI_ALL_CHANNEL_SCAN, // the strongest access point, not the first
        },
    };
    // Both fields may use their full size, without a final zero.
    memcpy(config.sta.ssid, ssid, strnlen(ssid, sizeof(config.sta.ssid)));
    memcpy(config.sta.password, password, strnlen(password, sizeof(config.sta.password)));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &config));
}

static wifi_result_t result_of(int reason)
{
    switch (reason) {
    case WIFI_REASON_AUTH_EXPIRE:
    case WIFI_REASON_AUTH_FAIL:
    case WIFI_REASON_4WAY_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_HANDSHAKE_TIMEOUT:
    case WIFI_REASON_MIC_FAILURE:
        return WIFI_WRONG_PASSWORD;
    case WIFI_REASON_NO_AP_FOUND:
        return WIFI_NOT_FOUND;
    default:
        return WIFI_FAILED;
    }
}

wifi_result_t wifi_join(const char *ssid, const char *password)
{
    leave();
    configure(ssid, password);

    wifi_result_t result = WIFI_FAILED;
    for (int i = 0; i < JOIN_ATTEMPTS; i++) {
        xEventGroupClearBits(s_events, DISCONNECTED | ONLINE);
        if (esp_wifi_connect() != ESP_OK) {
            return WIFI_FAILED;
        }
        EventBits_t bits = xEventGroupWaitBits(s_events, ONLINE | DISCONNECTED, pdFALSE, pdFALSE,
                                               pdMS_TO_TICKS(JOIN_TIMEOUT_MS));
        if (bits & ONLINE) {
            s_reconnect = true;
            return WIFI_JOINED;
        }
        if (!(bits & DISCONNECTED)) {
            result = bits & ASSOCIATED ? WIFI_NO_ADDRESS : WIFI_FAILED;
            leave();
            return result;
        }
        result = result_of(s_reason);
    }
    return result;
}

void wifi_join_forever(const char *ssid, const char *password)
{
    leave();
    configure(ssid, password);
    s_reconnect = true;
    esp_wifi_connect();
}

bool wifi_is_online(void)
{
    return xEventGroupGetBits(s_events) & ONLINE;
}
