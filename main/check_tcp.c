#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "config.h"
#include "dial.h"
#include "esp_timer.h"
#include "payload.h"
#include "url.h"

#define TIMEOUT_MS 5000
#define READ_MAX 4096
#define SHOWN_MAX 1024

// mbedTLS says "TLS-ECDHE-RSA-WITH-..." and "TLS1-3-AES-...", the server "TLS_ECDHE_RSA_WITH_..." and "TLS_AES_...".
static void add_tls(cJSON *output, const mbedtls_ssl_context *tls)
{
    char suite[80] = "TLS";
    const char *name = mbedtls_ssl_get_ciphersuite(tls);
    name = strncmp(name, "TLS1-3", 6) == 0 ? name + 6 : name + 3;
    strlcat(suite, name, sizeof(suite));
    for (char *c = suite; *c != '\0'; c++) {
        *c = *c == '-' ? '_' : *c;
    }
    bool is_1_3 = strcmp(mbedtls_ssl_get_version(tls), "TLSv1.3") == 0;
    cJSON_AddStringToObject(output, "tls_version", is_1_3 ? "TLS 1.3" : "TLS 1.2");
    cJSON_AddStringToObject(output, "tls_cipher_suite", suite);
}

static void add_count(check_result_t *result, const char *name, size_t value)
{
    cJSON_AddNumberToObject(result->metrics, name, value);
    cJSON_AddNumberToObject(result->output, name, value);
}

typedef struct {
    uint8_t *data;
    size_t len;
} bytes_t;

// Sends, then reads until the reply holds what is expected. Without anything expected, reads what comes first.
static void exchange(dial_t *dial, bytes_t to_send, bytes_t expected, int timeout_ms, check_result_t *result)
{
    if (to_send.len > 0) {
        if (!dial_write(dial, to_send.data, to_send.len)) {
            check_fail(result, CHECK_DOWN, "failed to send data: %s", dial->message);
            return;
        }
        add_count(result, "bytes_sent", to_send.len);
    }
    if (to_send.len == 0 && expected.len == 0) {
        return;
    }
    uint8_t *reply = malloc(READ_MAX);
    if (reply == NULL) {
        check_fail(result, CHECK_ERROR, "out of memory");
        return;
    }
    size_t received = 0;
    int reads = 0;
    int count = 1;
    bool found = false;
    while (!found && received < READ_MAX && (count = dial_read(dial, reply + received, READ_MAX - received)) > 0) {
        reads++;
        received += count;
        found = expected.len == 0 || memmem(reply, received, expected.data, expected.len) != NULL;
    }
    add_count(result, "bytes_received", received);
    cJSON_AddNumberToObject(result->output, "read_count", reads);
    char *shown = payload_show(reply, received < SHOWN_MAX ? received : SHOWN_MAX);
    if (shown != NULL) {
        cJSON_AddStringToObject(result->output, "received_data", shown);
    }
    free(shown);
    free(reply);
    if (found || expected.len == 0) {
        return;
    }
    if (count > 0) {
        check_fail(result, CHECK_DOWN, "no match in the first %d bytes of the reply", READ_MAX);
    } else if (count == 0) {
        check_fail(result, CHECK_DOWN, "connection closed after %u bytes without a matching reply", (unsigned)received);
    } else if (dial->error == DIAL_TIMEOUT) {
        check_fail(result, CHECK_TIMEOUT, "no matching reply within %g s (%u bytes received)", timeout_ms / 1000.0,
                   (unsigned)received);
    } else {
        check_fail(result, CHECK_DOWN, "failed to read response: %s", dial->message);
    }
}

static void probe(const cJSON *config, dial_t *dial, bytes_t to_send, bytes_t expected, check_result_t *result)
{
    url_t url = {.port = (int)config_number(config, "port", 0)};
    const char *url_text = config_text(config, "url", NULL);
    bool tls = config_flag(config, "tls", false);
    if (url_text == NULL) {
        strlcpy(url.host, config_text(config, "host", ""), sizeof(url.host));
    } else if (!url_split(url_text, &url) || strncmp(url.scheme, "tcp", 3) != 0) {
        check_fail(result, CHECK_ERROR, "this device cannot connect to %s", url_text);
        return;
    } else {
        tls = tls || strcmp(url.scheme, "tcps") == 0;
    }
    if (url.host[0] == '\0' || url.port < 1 || url.port > 65535) {
        check_fail(result, CHECK_ERROR, "a host and a port are needed");
        return;
    }
    int timeout_ms = config_duration_ms(config, "timeout", TIMEOUT_MS);
    dial_init(dial, esp_timer_get_time() + timeout_ms * 1000LL);
    if (!dial_resolve(dial, url.host)) {
        check_fail(result, CHECK_ERROR, "failed to resolve hostname: %s", dial->message);
        return;
    }
    cJSON_AddStringToObject(result->output, "host", dial->ip_text);
    cJSON_AddNumberToObject(result->output, "port", url.port);
    cJSON_AddStringToObject(result->output, "ip_version", "IPv4");
    cJSON_AddBoolToObject(result->output, "tls_enabled", tls);
    if (!dial_connect(dial, url.port)) {
        if (dial->error == DIAL_TIMEOUT) {
            check_fail(result, CHECK_TIMEOUT, "connection timeout");
        } else {
            check_fail(result, dial->error == DIAL_REFUSED ? CHECK_DOWN : CHECK_ERROR, "%s", dial->message);
        }
        return;
    }
    add_number(result->metrics, "connection_time_ms", dial->connect_ms);
    if (tls) {
        if (!dial_start_tls(dial, config_text(config, "tls_server_name", url.host),
                            config_flag(config, "tls_verify", false))) {
            check_fail(result, CHECK_DOWN, "TLS handshake failed: %s", dial->message);
            return;
        }
        add_number(result->metrics, "tls_handshake_time_ms", dial->tls_ms);
        add_tls(result->output, &dial->tls_context);
    }
    result->status = CHECK_UP;
    exchange(dial, to_send, expected, timeout_ms, result);
    if (result->status == CHECK_UP) {
        add_number(result->metrics, "total_time_ms", dial->connect_ms + (tls ? dial->tls_ms : 0));
    }
}

void check_tcp(const cJSON *config, check_result_t *result)
{
    bytes_t to_send = {0};
    bytes_t expected = {0};
    dial_t *dial = malloc(sizeof(*dial));
    if (dial == NULL) {
        check_fail(result, CHECK_ERROR, "out of memory");
        return;
    }
    dial_init(dial, 0);
    int64_t start = esp_timer_get_time();
    if (payload_decode(config_text(config, "send_data", ""), config_text(config, "send_encoding", ""), &to_send.data,
                       &to_send.len) &&
        payload_decode(config_text(config, "expect_data", ""), config_text(config, "expect_encoding", ""),
                       &expected.data, &expected.len)) {
        probe(config, dial, to_send, expected, result);
    } else {
        check_fail(result, CHECK_ERROR, "invalid payload configuration");
    }
    result->duration_ms = elapsed_ms(start);
    dial_close(dial);
    free(dial);
    free(to_send.data);
    free(expected.data);
}
