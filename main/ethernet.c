// Replaces wifi.c on a board without a radio: its network is a cable, and there is nothing to choose or to join.
#include "wifi.h"

#include "bootloader_random.h"
#include "esp_eth.h"
#include "esp_eth_mac_esp.h"
#include "esp_eth_mac_openeth.h"
#include "esp_eth_netif_glue.h"
#include "esp_event.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "name.h"
#include "sdkconfig.h"

static const char *TAG = "ethernet";

static volatile uint32_t s_ip; // 0 while there is no network

static void on_event(void *arg, esp_event_base_t base, int32_t id, void *data)
{
    if (base == ETH_EVENT && id == ETHERNET_EVENT_DISCONNECTED) {
        ESP_LOGI(TAG, "the cable is unplugged");
        s_ip = 0;
    } else if (base == ETH_EVENT && id == ETHERNET_EVENT_CONNECTED) {
        ESP_LOGI(TAG, "the cable is plugged in");
    } else if (base == IP_EVENT && id == IP_EVENT_ETH_GOT_IP) {
        const esp_netif_ip_info_t *info = &((ip_event_got_ip_t *)data)->ip_info;
        ESP_LOGI(TAG, "online, address " IPSTR, IP2STR(&info->ip));
        s_ip = info->ip.addr;
    } else if (base == IP_EVENT && id == IP_EVENT_ETH_LOST_IP) {
        s_ip = 0;
    }
}

static esp_eth_mac_t *new_mac(const eth_mac_config_t *config)
{
#if CONFIG_ETH_USE_OPENETH // QEMU
    return esp_eth_mac_new_openeth(config);
#else
    // Without a radio, only the noise of the ADC, which nothing else uses, makes the random numbers unpredictable:
    // the board's key and TLS need them. It stays on.
    bootloader_random_enable();

    // The data pins and the clock are the usual ones of the chip.
    eth_esp32_emac_config_t emac = ETH_ESP32_EMAC_DEFAULT_CONFIG();
    emac.smi_gpio.mdc_num = CONFIG_AGENT_ETHERNET_MDC_GPIO;
    emac.smi_gpio.mdio_num = CONFIG_AGENT_ETHERNET_MDIO_GPIO;
    return esp_eth_mac_new_esp32(&emac, config);
#endif
}

void wifi_init(void)
{
    esp_netif_config_t netif_config = ESP_NETIF_DEFAULT_ETH();
    esp_netif_t *netif = esp_netif_new(&netif_config);
    ESP_ERROR_CHECK(esp_netif_set_hostname(netif, name_network()));

    eth_mac_config_t mac_config = ETH_MAC_DEFAULT_CONFIG();
    eth_phy_config_t phy_config = ETH_PHY_DEFAULT_CONFIG();
    phy_config.phy_addr = CONFIG_AGENT_ETHERNET_PHY_ADDRESS;
    phy_config.reset_gpio_num = CONFIG_AGENT_ETHERNET_RESET_GPIO;
    esp_eth_config_t config = ETH_DEFAULT_CONFIG(new_mac(&mac_config), esp_eth_phy_new_generic(&phy_config));
    esp_eth_handle_t eth = NULL;
    ESP_ERROR_CHECK(esp_eth_driver_install(&config, &eth));
    ESP_ERROR_CHECK(esp_netif_attach(netif, esp_eth_new_netif_glue(eth)));
    ESP_ERROR_CHECK(esp_event_handler_register(ETH_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_event_handler_register(IP_EVENT, ESP_EVENT_ANY_ID, on_event, NULL));
    ESP_ERROR_CHECK(esp_eth_start(eth));
}

void wifi_hotspot_start(const char *ssid)
{
}

void wifi_hotspot_stop(void)
{
}

uint32_t wifi_setup_ip(void)
{
    return s_ip;
}

size_t wifi_scan(wifi_network_t *out, size_t max)
{
    return 0;
}

wifi_result_t wifi_join(const char *ssid, const char *password)
{
    return wifi_is_online() ? WIFI_JOINED : WIFI_NO_ADDRESS;
}

void wifi_join_forever(const char *ssid, const char *password)
{
}

bool wifi_is_online(void)
{
    return s_ip != 0;
}
