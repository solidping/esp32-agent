#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_netif_ip_addr.h"

// Not the usual 192.168.4.1: some home routers (eero) use that network, and the board could then
// not tell its own hotspot from the home network it joins.
#define HOTSPOT_IP ESP_IP4TOADDR(192, 168, 71, 1)
#define HOTSPOT_IP_STR "192.168.71.1"

// On a board without a radio, ethernet.c is behind these functions: online then means that the cable gave an address.

typedef struct {
    char ssid[33];
    int8_t rssi;
    bool secured;
    bool supported; // false for the networks that need a user name (enterprise)
} wifi_network_t;

typedef enum {
    WIFI_JOINED,
    WIFI_WRONG_PASSWORD,
    WIFI_NOT_FOUND,
    WIFI_NO_ADDRESS, // joined, but no answer from DHCP
    WIFI_FAILED,
} wifi_result_t;

void wifi_init(void);

// Without a password: the only other place to read one is the USB console.
void wifi_hotspot_start(const char *ssid);
void wifi_hotspot_stop(void);
// Where the setup page answers, in network order: the address of the hotspot, or of a wired board. 0 without one.
uint32_t wifi_setup_ip(void);

// Networks in range, strongest first, one entry per name. Returns how many were written. When the
// board is offline, this also stops wifi_join_forever. Never call it during wifi_join.
size_t wifi_scan(wifi_network_t *out, size_t max);

// Joins a network and waits for the result. Once joined, the board reconnects by itself.
wifi_result_t wifi_join(const char *ssid, const char *password);

// Joins a known network in the background and keeps trying.
void wifi_join_forever(const char *ssid, const char *password);

bool wifi_is_online(void);
