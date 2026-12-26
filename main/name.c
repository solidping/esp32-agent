#include "name.h"

#include <stdint.h>
#include <stdio.h>

#include "esp_mac.h"
#include "sdkconfig.h"

#define NETWORK_PREFIX "solidping-agent-" CONFIG_AGENT_BOARD_ID "-"

static char s_hotspot[] = "SolidPing-XXXX";
static char s_network[] = NETWORK_PREFIX "xxxx";

// esp_netif refuses a longer name: a board needs an id of 11 characters at most.
_Static_assert(sizeof(s_network) - 1 <= 32, "AGENT_BOARD_ID is too long for a name on the network");

void name_init(void)
{
    uint8_t mac[6];
    ESP_ERROR_CHECK(esp_read_mac(mac, ESP_MAC_EFUSE_FACTORY));
    snprintf(s_hotspot, sizeof(s_hotspot), "SolidPing-%02X%02X", mac[4], mac[5]);
    snprintf(s_network, sizeof(s_network), NETWORK_PREFIX "%02x%02x", mac[4], mac[5]);
}

const char *name_hotspot(void)
{
    return s_hotspot;
}

const char *name_network(void)
{
    return s_network;
}
