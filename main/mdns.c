// Replaces dns.c on a wired board, which has no hotspot: its setup page is found by a name, on the network of the cable.
#include "dns.h"

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "mdns_message.h"
#include "wifi.h"

#define PORT 5353
#define GROUP "224.0.0.251"

static const char *TAG = "mdns";

static volatile bool s_running;
static SemaphoreHandle_t s_stopped;

static int open_socket(void)
{
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_port = htons(PORT)};
    struct ip_mreq group = {.imr_multiaddr.s_addr = inet_addr(GROUP)};
    struct timeval timeout = {.tv_usec = 500 * 1000};
    uint8_t ttl = 255; // of every mDNS message
    if (sock < 0 || bind(sock, (struct sockaddr *)&address, sizeof(address)) != 0 ||
        setsockopt(sock, IPPROTO_IP, IP_ADD_MEMBERSHIP, &group, sizeof(group)) != 0) {
        ESP_LOGE(TAG, "no answer to " SETUP_NAME ": errno %d", errno);
        if (sock >= 0) {
            close(sock);
        }
        return -1;
    }
    setsockopt(sock, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    return sock;
}

static void task(void *arg)
{
    int sock = open_socket();
    static uint8_t query[1500];
    uint8_t reply[MDNS_ANSWER_MAX];
    while (s_running && sock >= 0) {
        struct sockaddr_in from;
        socklen_t from_len = sizeof(from);
        int len = recvfrom(sock, query, sizeof(query), 0, (struct sockaddr *)&from, &from_len);
        uint32_t ip = wifi_setup_ip();
        if (len <= 0 || ip == 0) {
            continue;
        }
        bool legacy = from.sin_port != htons(PORT);
        size_t reply_len = mdns_answer(query, len, SETUP_NAME, ip, legacy, reply);
        if (reply_len == 0) {
            continue;
        }
        if (!legacy) {
            from.sin_addr.s_addr = inet_addr(GROUP);
        }
        sendto(sock, reply, reply_len, 0, (struct sockaddr *)&from, sizeof(from));
    }
    if (sock >= 0) {
        close(sock);
    }
    xSemaphoreGive(s_stopped);
    vTaskDelete(NULL);
}

void dns_start(void)
{
    if (s_stopped == NULL) {
        s_stopped = xSemaphoreCreateBinary();
    }
    s_running = true;
    xTaskCreate(task, "mdns", 4096, NULL, 5, NULL);
}

void dns_stop(void)
{
    s_running = false;
    xSemaphoreTake(s_stopped, portMAX_DELAY);
}
