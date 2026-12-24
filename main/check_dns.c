#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "config.h"
#include "dial.h"
#include "dns_message.h"
#include "esp_netif.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "lwip/sockets.h"
#include "url.h"

#define TIMEOUT_MS 5000
#define PORT 53
#define SERVERS_MAX 2
#define TRIES_PER_SERVER 2
#define TCP_ANSWER_MAX 16384

static const struct {
    const char *name;
    uint16_t type;
} types[] = {{"A", DNS_A},   {"AAAA", DNS_AAAA}, {"CNAME", DNS_CNAME}, {"MX", DNS_MX},
             {"NS", DNS_NS}, {"TXT", DNS_TXT},   {"CAA", DNS_CAA}};

typedef struct {
    char name[256];
    char type_name[8];
    uint16_t type;
    char server[262]; // "host:port", empty for the one of the network
    int port;
    struct in_addr servers[SERVERS_MAX];
    int server_count;
    int64_t deadline_us;
} query_t;

// Copies the "type" of dns://server/acme.com?type=MX.
static void read_type(const char *parameters, char *out, size_t size)
{
    while (*parameters != '\0') {
        parameters++; // ? or &
        size_t len = strcspn(parameters, "&#");
        if (strncmp(parameters, "type=", 5) == 0 && len - 5 < size) {
            snprintf(out, size, "%.*s", (int)len - 5, parameters + 5);
        }
        parameters += len;
        if (*parameters == '#') {
            return;
        }
    }
}

static bool read_query(const cJSON *config, query_t *query, check_result_t *result)
{
    char server_host[254] = "";
    strcpy(query->type_name, "A");
    query->port = PORT;
    const char *url_text = config_text(config, "url", NULL);
    if (url_text != NULL) {
        url_t url;
        if (!url_split(url_text, &url) || url.path[0] != '/') {
            check_fail(result, CHECK_ERROR, "this device cannot read the address %s", url_text);
            return false;
        }
        size_t len = strcspn(url.path + 1, "?#");
        snprintf(query->name, sizeof(query->name), "%.*s", (int)len, url.path + 1);
        read_type(url.path + 1 + len, query->type_name, sizeof(query->type_name));
        strlcpy(server_host, url.host, sizeof(server_host));
        query->port = url.port != 0 ? url.port : PORT;
    } else {
        strlcpy(query->name, config_text(config, "host", config_text(config, "hostname", "")), sizeof(query->name));
        strlcpy(query->type_name, config_text(config, "record_type", "A"), sizeof(query->type_name));
        const char *server = config_text(config, "nameserver", "");
        size_t len = strcspn(server, ":");
        snprintf(server_host, sizeof(server_host), "%.*s", (int)len, server);
        query->port = server[len] == ':' ? atoi(server + len + 1) : PORT;
    }
    for (char *c = query->type_name; *c != '\0'; c++) {
        *c = (char)toupper((unsigned char)*c);
    }
    for (size_t i = 0; i < sizeof(types) / sizeof(types[0]); i++) {
        query->type = strcmp(types[i].name, query->type_name) == 0 ? types[i].type : query->type;
    }
    if (query->type == 0) {
        check_fail(result, CHECK_ERROR, "this device does not look for %s records", query->type_name);
        return false;
    }
    if (server_host[0] == '\0') {
        esp_netif_dns_info_t info;
        for (int i = ESP_NETIF_DNS_MAIN; i <= ESP_NETIF_DNS_BACKUP; i++) {
            if (esp_netif_get_dns_info(esp_netif_get_default_netif(), i, &info) == ESP_OK &&
                info.ip.type == ESP_IPADDR_TYPE_V4 && info.ip.u_addr.ip4.addr != 0) {
                query->servers[query->server_count++].s_addr = info.ip.u_addr.ip4.addr;
            }
        }
    } else {
        snprintf(query->server, sizeof(query->server), "%s:%d", server_host, query->port);
        dial_t *dial = malloc(sizeof(*dial));
        if (dial != NULL) {
            dial_init(dial, query->deadline_us);
            if (dial_resolve(dial, server_host)) {
                query->servers[query->server_count++] = dial->ip;
            }
            free(dial);
        }
    }
    if (query->server_count == 0) {
        check_fail(result, CHECK_ERROR, "no address found for the DNS server");
        return false;
    }
    return true;
}

// Asks again over TCP, for an answer that does not fit in one packet.
static int ask_tcp(const query_t *query, struct in_addr server, const uint8_t *question, size_t question_len,
                   cJSON *values)
{
    // The length and the question leave together: some servers do not wait for the rest.
    uint8_t prefixed[2 + DNS_QUESTION_MAX] = {(uint8_t)(question_len >> 8), (uint8_t)question_len};
    memcpy(prefixed + 2, question, question_len);
    uint8_t prefix[2];
    int code = DNS_INVALID;
    uint8_t *answer = NULL;
    dial_t *dial = malloc(sizeof(*dial));
    if (dial == NULL) {
        return DNS_INVALID;
    }
    dial_init(dial, query->deadline_us);
    dial->ip = server;
    size_t len = 0;
    size_t expected = 0;
    if (dial_connect(dial, query->port) && dial_write(dial, prefixed, 2 + question_len) &&
        dial_read(dial, prefix, 1) == 1 && dial_read(dial, prefix + 1, 1) == 1) {
        expected = prefix[0] << 8 | prefix[1];
        answer = expected <= TCP_ANSWER_MAX ? malloc(expected + 1) : NULL;
    }
    int count = 1;
    while (answer != NULL && len < expected && (count = dial_read(dial, answer + len, expected - len)) > 0) {
        len += count;
    }
    if (answer != NULL && len == expected) {
        code = dns_answer(answer, len, question[0] << 8 | question[1], query->name, query->type, values);
    }
    free(answer);
    dial_close(dial);
    free(dial);
    return code;
}

// Asks one server and waits for its answer. DNS_INVALID when it gives none before `until_us`.
static int ask(const query_t *query, struct in_addr server, uint16_t type, int64_t until_us, cJSON *values)
{
    uint8_t question[DNS_QUESTION_MAX];
    uint16_t id = (uint16_t)esp_random();
    size_t question_len = dns_question(question, id, query->name, type);
    uint8_t *answer = malloc(DNS_UDP_MAX);
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_port = htons(query->port), .sin_addr = server};
    int code = DNS_INVALID;
    if (answer != NULL && sock >= 0 && connect(sock, (struct sockaddr *)&address, sizeof(address)) == 0 &&
        send(sock, question, question_len, 0) == (int)question_len) {
        while (code == DNS_INVALID && dial_wait(sock, false, until_us)) {
            int len = recv(sock, answer, DNS_UDP_MAX, MSG_DONTWAIT);
            if (len < 0 && errno != EAGAIN) {
                break;
            }
            code = len < 0 ? DNS_INVALID : dns_answer(answer, len, id, query->name, query->type, values);
        }
    }
    if (sock >= 0) {
        close(sock);
    }
    free(answer);
    return code == DNS_TRUNCATED ? ask_tcp(query, server, question, question_len, values) : code;
}

// Asks each server in turn until one knows.
static int resolve(const query_t *query, uint16_t type, cJSON *values)
{
    int code = DNS_INVALID;
    int tries = query->server_count * TRIES_PER_SERVER;
    for (int i = 0; i < tries && code != DNS_NO_ERROR && code != DNS_NO_SUCH_NAME; i++) {
        int64_t now = esp_timer_get_time();
        if (now >= query->deadline_us) {
            break;
        }
        int answer =
            ask(query, query->servers[i % query->server_count], type, now + (query->deadline_us - now) / (tries - i), values);
        code = answer != DNS_INVALID ? answer : code;
    }
    return code;
}

// Every expected value must be there.
static bool holds_all(const cJSON *values, const cJSON *expected, bool any_case)
{
    const cJSON *wanted;
    cJSON_ArrayForEach(wanted, expected) {
        bool found = false;
        const cJSON *value;
        cJSON_ArrayForEach(value, values) {
            const char *text = cJSON_IsString(wanted) ? wanted->valuestring : "";
            found = found || (any_case ? strcasecmp(value->valuestring, text) : strcmp(value->valuestring, text)) == 0;
        }
        if (!found) {
            return false;
        }
    }
    return true;
}

void check_dns(const cJSON *config, check_result_t *result)
{
    query_t *query = calloc(1, sizeof(*query));
    cJSON *values = cJSON_CreateArray();
    uint8_t question[DNS_QUESTION_MAX];
    int64_t start = esp_timer_get_time();
    if (query == NULL || values == NULL) {
        check_fail(result, CHECK_ERROR, "out of memory");
        goto done;
    }
    query->deadline_us = start + config_duration_ms(config, "timeout", TIMEOUT_MS) * 1000LL;
    if (!read_query(config, query, result)) {
        goto done;
    }
    if (query->name[0] == '\0' || dns_question(question, 0, query->name, DNS_A) == 0) {
        check_fail(result, CHECK_ERROR, "%s is not a domain name", query->name);
        goto done;
    }
    cJSON_AddStringToObject(result->output, "host", query->name);
    cJSON_AddStringToObject(result->output, "record_type", query->type_name);
    if (query->server[0] != '\0') {
        cJSON_AddStringToObject(result->output, "nameserver", query->server);
    }
    int code = resolve(query, query->type == DNS_CNAME ? DNS_A : query->type, values);
    if (query->type == DNS_CNAME && code == DNS_NO_ERROR && cJSON_GetArraySize(values) == 0) {
        code = resolve(query, DNS_AAAA, values);
    }
    double duration = elapsed_ms(start);
    int count = cJSON_GetArraySize(values);
    if (code == DNS_INVALID) {
        check_fail(result, CHECK_TIMEOUT, "no answer from the DNS server");
    } else if (code == DNS_NO_SUCH_NAME) {
        check_fail(result, CHECK_DOWN, "the domain does not exist");
    } else if (code != DNS_NO_ERROR) {
        check_fail(result, CHECK_ERROR, "the DNS server answered %s",
                   code == DNS_SERVER_FAILURE ? "SERVFAIL" : code == DNS_REFUSED ? "REFUSED" : "with an error");
    } else if (count == 0) {
        check_fail(result, CHECK_DOWN, "the domain has no %s record", query->type_name);
    } else {
        bool is_ip = query->type == DNS_A || query->type == DNS_AAAA;
        const cJSON *ips = config_get(config, "expected_ips");
        const cJSON *others = config_get(config, "expected_values");
        result->status = CHECK_UP;
        // As on the server: addresses are only compared with expected_ips, the rest with expected_values.
        if (!holds_all(is_ip ? values : NULL, ips, true) || !holds_all(is_ip ? NULL : values, others, false)) {
            check_fail(result, CHECK_DOWN, "resolved values do not match expected values");
        }
        add_number(result->metrics, "query_time_ms", duration);
        cJSON_AddNumberToObject(result->metrics, "record_count", count);
        cJSON_AddItemToObject(result->output, is_ip ? "resolved_ips" : "resolved_values", values);
        values = NULL;
    }
done:
    result->duration_ms = elapsed_ms(start);
    cJSON_Delete(values);
    free(query);
}
