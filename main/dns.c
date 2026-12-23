#include "dns.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "lwip/sockets.h"
#include "wifi.h"

#define HEADER_SIZE 12
#define TYPE_A 1

static const char *TAG = "dns";

static volatile bool s_running;
static SemaphoreHandle_t s_stopped;

// Turns the query in buf into its answer, in place. Returns its length, or 0 to stay silent.
static size_t answer(uint8_t *buf, size_t len, size_t size)
{
    // One question, standard query.
    if (len < HEADER_SIZE || (buf[2] & 0xf8) != 0 || buf[4] != 0 || buf[5] != 1) {
        return 0;
    }
    size_t pos = HEADER_SIZE;
    while (pos < len && buf[pos] != 0) {
        if (buf[pos] > 63) {
            return 0;
        }
        pos += buf[pos] + 1;
    }
    pos += 5; // final zero, type, class
    if (pos > len) {
        return 0;
    }
    bool is_a = buf[pos - 4] == 0 && buf[pos - 3] == TYPE_A;

    buf[2] = 0x84 | (buf[2] & 0x01); // answer, authoritative
    buf[3] = 0;
    memset(buf + 6, 0, 6); // no record, which also drops the EDNS one
    if (!is_a) {
        return pos; // the name exists, without this type: the phone falls back to IPv4
    }
    const uint32_t ip = HOTSPOT_IP;
    const uint8_t record[] = {0xc0, HEADER_SIZE, 0, TYPE_A, 0, 1, 0, 0, 0, 0, 0, 4}; // TTL 0
    if (pos + sizeof(record) + sizeof(ip) > size) {
        return 0;
    }
    buf[7] = 1;
    memcpy(buf + pos, record, sizeof(record));
    memcpy(buf + pos + sizeof(record), &ip, sizeof(ip));
    return pos + sizeof(record) + sizeof(ip);
}

static void task(void *arg)
{
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in address = {
        .sin_family = AF_INET,
        .sin_port = htons(53),
        // Only the hotspot: the network the board joins must not get these answers.
        .sin_addr.s_addr = HOTSPOT_IP,
    };
    struct timeval timeout = {.tv_usec = 500 * 1000};
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
    if (sock < 0 || bind(sock, (struct sockaddr *)&address, sizeof(address)) != 0) {
        ESP_LOGE(TAG, "no DNS on the hotspot: errno %d", errno);
        s_running = false;
    }

    uint8_t buf[512];
    while (s_running) {
        struct sockaddr_in from;
        socklen_t from_len = sizeof(from);
        int len = recvfrom(sock, buf, sizeof(buf), 0, (struct sockaddr *)&from, &from_len);
        size_t reply = len > 0 ? answer(buf, len, sizeof(buf)) : 0;
        if (reply > 0) {
            sendto(sock, buf, reply, 0, (struct sockaddr *)&from, from_len);
        }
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
    xTaskCreate(task, "dns", 4096, NULL, 5, NULL);
}

void dns_stop(void)
{
    s_running = false;
    xSemaphoreTake(s_stopped, portMAX_DELAY);
}
