#include "check.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "config.h"
#include "esp_timer.h"

// Options that only the server uses, or that change nothing here.
#define COMMON "ip_version timeout url "

static const struct {
    const char *name;
    void (*run)(const cJSON *config, check_result_t *result);
    const char *options;
} types[] = {
    {"dns", check_dns, COMMON "host hostname nameserver record_type expected_ips expected_values"},
    {"http", check_http,
     COMMON "method expected_status expected_status_codes headers secret_headers body body_expect body_reject "
            "username password basic_auth verify_ssl follow_redirects redirect_host_policy http_version "
            "capture_failure_response reuse_connections"},
    {"icmp", check_icmp,
     COMMON "host count interval packet_size ttl max_packet_loss_percent max_avg_rtt_ms"},
    {"tcp", check_tcp,
     COMMON "host port tls tls_verify tls_server_name send_data send_encoding expect_data expect_encoding"},
};

void check_fail(check_result_t *result, check_status_t status, const char *format, ...)
{
    char message[256];
    va_list args;
    va_start(args, format);
    vsnprintf(message, sizeof(message), format, args);
    va_end(args);
    result->status = status;
    cJSON_DeleteItemFromObject(result->output, "error");
    cJSON_AddStringToObject(result->output, "error", message);
}

double elapsed_ms(int64_t since_us)
{
    return (esp_timer_get_time() - since_us) / 1000.0;
}

void add_number(cJSON *object, const char *name, double value)
{
    cJSON_AddNumberToObject(object, name, round(value * 1000) / 1000);
}

// A reference that the server left for the agent to resolve: this one has no such values.
static bool has_reference(const cJSON *item)
{
    if (cJSON_IsString(item)) {
        return strstr(item->valuestring, "${env:") != NULL || strstr(item->valuestring, "${param:") != NULL;
    }
    const cJSON *child;
    cJSON_ArrayForEach(child, item) {
        if (has_reference(child)) {
            return true;
        }
    }
    return false;
}

void check_run(const char *type, const cJSON *config, check_result_t *result)
{
    char unknown[64];
    size_t i = 0;
    while (i < sizeof(types) / sizeof(types[0]) && strcmp(type, types[i].name) != 0) {
        i++;
    }
    if (i == sizeof(types) / sizeof(types[0])) {
        check_fail(result, CHECK_ERROR, "this device does not run checks of the type %s", type);
    } else if (!config_is_known(config, types[i].options, unknown, sizeof(unknown))) {
        check_fail(result, CHECK_ERROR, "this device does not support the option %s", unknown);
    } else if (strcmp(config_text(config, "ip_version", ""), "ipv6") == 0) {
        check_fail(result, CHECK_ERROR, "this device does not support IPv6");
    } else if (has_reference(config)) {
        check_fail(result, CHECK_ERROR, "this device does not resolve ${env:...} and ${param:...}");
    } else {
        types[i].run(config, result);
    }
}

bool check_needs_tls(const char *type, const cJSON *config)
{
    const char *url = config_text(config, "url", "");
    // A redirect may lead a plain http check to https.
    return strcmp(type, "http") == 0 ||
           (strcmp(type, "tcp") == 0 && (config_flag(config, "tls", false) || strncasecmp(url, "tcps", 4) == 0));
}
