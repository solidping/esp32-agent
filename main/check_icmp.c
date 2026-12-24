#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "config.h"
#include "dial.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "lwip/icmp.h"
#include "lwip/inet_chksum.h"
#include "lwip/ip4.h"
#include "lwip/sockets.h"
#include "url.h"

#define TIMEOUT_MS 5000
#define INTERVAL_MS 1000
#define PACKET_SIZE 56
#define PACKET_SIZE_MAX 1472 // what fits in one Ethernet frame: the board does not put fragments together
#define COUNT_MAX 600
#define PAUSE_US 100000 // longest wait, so that a full buffer is emptied and a deadline is seen

typedef struct {
    int count;
    int timeout_ms;
    int interval_ms;
    int packet_size;
    int ttl; // 0: the default one
} options_t;

typedef struct {
    int sent;
    int received;
    double total;
    double squares;
    double min;
    double max;
    bool discarded; // a router said that the last lost packet went through too many of them
} stats_t;

// When each packet left. 0: not sent. NEGATIVE: answered, or given up.
typedef struct {
    int64_t *sent_at;
    uint16_t id;
    struct in_addr target;
} burst_t;

#define SETTLED (-1)

static bool send_echo(int socket, burst_t *burst, int sequence, uint8_t *packet, int packet_size)
{
    struct icmp_echo_hdr *header = (struct icmp_echo_hdr *)packet;
    memset(header, 0, sizeof(*header));
    ICMPH_TYPE_SET(header, ICMP_ECHO);
    header->id = burst->id;
    header->seqno = htons(sequence);
    header->chksum = inet_chksum(packet, sizeof(*header) + packet_size);
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_addr = burst->target};
    burst->sent_at[sequence] = esp_timer_get_time();
    if (sendto(socket, packet, sizeof(*header) + packet_size, 0, (struct sockaddr *)&address, sizeof(address)) < 0) {
        burst->sent_at[sequence] = 0;
        return false;
    }
    return true;
}

// The echo header in an IP packet, when it is one of this burst's.
static const struct icmp_echo_hdr *find_echo(const burst_t *burst, const uint8_t *packet, int len, int type, int count)
{
    const struct ip_hdr *ip = (const struct ip_hdr *)packet;
    int header = len >= IP_HLEN ? IPH_HL_BYTES(ip) : 0;
    if (header < IP_HLEN || len < header + (int)sizeof(struct icmp_echo_hdr) || IPH_PROTO(ip) != IPPROTO_ICMP) {
        return NULL;
    }
    const struct icmp_echo_hdr *echo = (const struct icmp_echo_hdr *)(packet + header);
    if (ICMPH_TYPE(echo) != type) {
        return NULL;
    }
    if (type == ICMP_TE) {
        // It quotes the packet that was discarded.
        const uint8_t *quoted = packet + header + 8;
        const struct ip_hdr *original = (const struct ip_hdr *)quoted;
        len -= header + 8;
        if (len < IP_HLEN || original->dest.addr != burst->target.s_addr) {
            return NULL;
        }
        return find_echo(burst, quoted, len, ICMP_ECHO, count);
    }
    int sequence = ntohs(echo->seqno);
    return echo->id == burst->id && sequence < count && burst->sent_at[sequence] > 0 ? echo : NULL;
}

static void receive(int socket, burst_t *burst, uint8_t *packet, int size, int count, stats_t *stats)
{
    int len = recv(socket, packet, size, MSG_DONTWAIT);
    int64_t now = esp_timer_get_time();
    const struct icmp_echo_hdr *echo = len > 0 ? find_echo(burst, packet, len, ICMP_ER, count) : NULL;
    if (echo != NULL) {
        int64_t *sent_at = &burst->sent_at[ntohs(echo->seqno)];
        double rtt = (now - *sent_at) / 1000.0;
        stats->min = stats->received == 0 || rtt < stats->min ? rtt : stats->min;
        stats->max = rtt > stats->max ? rtt : stats->max;
        stats->total += rtt;
        stats->squares += rtt * rtt;
        stats->received++;
        *sent_at = SETTLED;
    } else if (len > 0 && (echo = find_echo(burst, packet, len, ICMP_TE, count)) != NULL) {
        burst->sent_at[ntohs(echo->seqno)] = SETTLED;
        stats->discarded = true;
    }
}

// Sends the packets on schedule and collects the answers meanwhile. False when nothing could be sent.
static bool run_burst(struct in_addr target, const options_t *options, stats_t *stats)
{
    int size = sizeof(struct ip_hdr) + 40 + sizeof(struct icmp_echo_hdr) + options->packet_size;
    size = size < 512 ? 512 : size;
    burst_t burst = {
        .sent_at = calloc(options->count, sizeof(int64_t)), .id = (uint16_t)esp_random(), .target = target};
    uint8_t *request = malloc(sizeof(struct icmp_echo_hdr) + options->packet_size);
    uint8_t *answer = malloc(size);
    int sock = socket(AF_INET, SOCK_RAW, IPPROTO_ICMP);
    if (burst.sent_at != NULL && request != NULL && answer != NULL && sock >= 0) {
        for (int i = 0; i < options->packet_size; i++) {
            request[sizeof(struct icmp_echo_hdr) + i] = (uint8_t)i;
        }
        if (options->ttl > 0) {
            setsockopt(sock, IPPROTO_IP, IP_TTL, &options->ttl, sizeof(options->ttl));
        }
        int64_t start = esp_timer_get_time();
        int next = 0;
        while (true) {
            int64_t now = esp_timer_get_time();
            int64_t next_at = start + next * (int64_t)options->interval_ms * 1000;
            if (next < options->count && now >= next_at) {
                stats->sent += send_echo(sock, &burst, next, request, options->packet_size);
                next++;
                continue;
            }
            bool waiting = next < options->count;
            int64_t until = waiting ? next_at : now + PAUSE_US;
            for (int i = 0; i < next; i++) {
                if (burst.sent_at[i] > 0) {
                    int64_t deadline = burst.sent_at[i] + options->timeout_ms * 1000LL;
                    if (deadline <= now) {
                        burst.sent_at[i] = SETTLED;
                    } else {
                        waiting = true;
                        until = deadline < until ? deadline : until;
                    }
                }
            }
            if (!waiting) {
                break;
            }
            if (dial_wait(sock, false, until < now + PAUSE_US ? until : now + PAUSE_US)) {
                receive(sock, &burst, answer, size, next, stats);
            }
        }
    }
    if (sock >= 0) {
        close(sock);
    }
    free(burst.sent_at);
    free(request);
    free(answer);
    return stats->sent > 0;
}

static void judge(const cJSON *config, const stats_t *stats, check_result_t *result)
{
    double loss = 100.0 * (stats->sent - stats->received) / stats->sent;
    cJSON_SetNumberValue(cJSON_GetObjectItem(result->metrics, "packets_sent"), stats->sent);
    cJSON_SetNumberValue(cJSON_GetObjectItem(result->metrics, "packets_received"), stats->received);
    cJSON_SetNumberValue(cJSON_GetObjectItem(result->metrics, "packet_loss_pct"), loss);
    if (stats->received == 0) {
        check_fail(result, CHECK_DOWN, "%s",
                   stats->discarded ? "a router discarded the packet: its time to live was exceeded"
                                    : "no successful ping responses");
        return;
    }
    double average = stats->total / stats->received;
    result->status = CHECK_UP;
    result->duration_ms = average;
    add_number(result->metrics, "rtt_ms_min", stats->min);
    add_number(result->metrics, "rtt_ms_max", stats->max);
    add_number(result->metrics, "rtt_ms_avg", average);
    add_number(result->metrics, "rtt_ms_jitter", sqrt(fmax(0, stats->squares / stats->received - average * average)));

    double loss_max = config_number(config, "max_packet_loss_percent", 100);
    double average_max = config_number(config, "max_avg_rtt_ms", INFINITY);
    if (loss > loss_max && average > average_max) {
        check_fail(result, CHECK_DOWN, "packet loss %.1f%% > %.1f%%; avg rtt %.1f ms > %.1f ms", loss, loss_max, average,
                   average_max);
    } else if (loss > loss_max) {
        check_fail(result, CHECK_DOWN, "packet loss %.1f%% > %.1f%%", loss, loss_max);
    } else if (average > average_max) {
        check_fail(result, CHECK_DOWN, "avg rtt %.1f ms > %.1f ms", average, average_max);
    }
}

void check_icmp(const cJSON *config, check_result_t *result)
{
    url_t url = {0};
    const char *url_text = config_text(config, "url", NULL);
    if (url_text == NULL) {
        strlcpy(url.host, config_text(config, "host", ""), sizeof(url.host));
    } else if (!url_split(url_text, &url)) {
        url.host[0] = '\0';
    }
    if (url.host[0] == '\0') {
        check_fail(result, CHECK_ERROR, "a host is needed");
        return;
    }
    options_t options = {
        .count = (int)config_number(config, "count", 1),
        .timeout_ms = config_duration_ms(config, "timeout", TIMEOUT_MS),
        .interval_ms = config_duration_ms(config, "interval", INTERVAL_MS),
        .packet_size = (int)config_number(config, "packet_size", PACKET_SIZE),
        .ttl = (int)config_number(config, "ttl", 0),
    };
    options.packet_size = options.packet_size == 0 ? PACKET_SIZE : options.packet_size;
    if (options.count < 1 || options.count > COUNT_MAX) {
        options.count = options.count < 1 ? 1 : COUNT_MAX;
    }
    if (options.packet_size < 0 || options.packet_size > PACKET_SIZE_MAX) {
        check_fail(result, CHECK_ERROR, "this device sends packets of %d bytes at most", PACKET_SIZE_MAX);
        return;
    }
    cJSON_AddStringToObject(result->output, "host", url.host);
    cJSON_AddStringToObject(result->output, "method", "icmp");
    cJSON_AddNumberToObject(result->metrics, "packets_sent", 0);
    cJSON_AddNumberToObject(result->metrics, "packets_received", 0);
    cJSON_AddNumberToObject(result->metrics, "packet_loss_pct", 100);

    dial_t *target = malloc(sizeof(*target));
    if (target == NULL) {
        check_fail(result, CHECK_ERROR, "out of memory");
        return;
    }
    dial_init(target, esp_timer_get_time() + options.timeout_ms * 1000LL);
    if (dial_resolve(target, url.host)) {
        cJSON_AddStringToObject(result->output, "ip", target->ip_text);
        cJSON_AddStringToObject(result->output, "ip_version", "IPv4");
        stats_t stats = {0};
        int64_t start = esp_timer_get_time();
        bool sent = run_burst(target->ip, &options, &stats);
        result->duration_ms = elapsed_ms(start);
        if (sent) {
            judge(config, &stats, result);
        } else {
            check_fail(result, CHECK_ERROR, "this device could not send the packets");
        }
    } else {
        check_fail(result, CHECK_DOWN, "DNS resolution failed: %s", target->message);
    }
    free(target);
}
