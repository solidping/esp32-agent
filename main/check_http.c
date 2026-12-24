#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "config.h"
#include "dial.h"
#include "esp_app_desc.h"
#include "esp_timer.h"
#include "http_parser.h"
#include "mbedtls/base64.h"
#include "payload.h"
#include "url.h"

#define TIMEOUT_MS 15000
#define REDIRECTS_MAX 10
#define BODY_MAX (10 * 1024 * 1024)
#define LOCATION_MAX 2048
#define READ_SIZE 1460

// A text that grows. `failed` once there was no memory for it.
typedef struct {
    char *data;
    size_t len;
    bool failed;
} text_t;

static void append(text_t *text, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    char *added;
    int len = vasprintf(&added, format, args);
    va_end(args);
    char *data = len < 0 ? NULL : realloc(text->data, text->len + len + 1);
    if (data == NULL) {
        text->failed = true;
    } else {
        memcpy(data + text->len, added, len + 1);
        text->data = data;
        text->len += len;
    }
    if (len >= 0) {
        free(added);
    }
}

typedef struct {
    // What is asked.
    const cJSON *config;
    const char *body;
    bool verify;
    char method[16];
    bool send_body;
    search_t expect;
    search_t reject;
    bool wants_body;

    // Where, now.
    char *address;
    url_t first; // what `address` was before any redirect
    url_t url;
    bool cross_origin; // `address` is not on the site of the first one: it does not get the secrets

    // The answer.
    dial_t dial;
    http_parser parser;
    char header[9]; // the start of the name of the current one
    size_t header_len;
    bool in_value;
    text_t location;
    bool has_headers;
    bool is_complete;
    size_t body_len;
    int64_t first_byte_us;
} probe_t;

// The parser gives a name or a value in several pieces when they come in several packets.
static int on_header_field(http_parser *parser, const char *at, size_t len)
{
    probe_t *probe = parser->data;
    if (probe->in_value) {
        probe->in_value = false;
        probe->header_len = 0;
    }
    for (size_t i = 0; i < len; i++, probe->header_len++) {
        if (probe->header_len < sizeof(probe->header)) {
            probe->header[probe->header_len] = at[i];
        }
    }
    return 0;
}

static int on_header_value(http_parser *parser, const char *at, size_t len)
{
    probe_t *probe = parser->data;
    probe->in_value = true;
    if (probe->header_len == 8 && strncasecmp(probe->header, "location", 8) == 0 &&
        probe->location.len + len <= LOCATION_MAX) {
        append(&probe->location, "%.*s", (int)len, at);
    }
    return 0;
}

static int on_headers_complete(http_parser *parser)
{
    probe_t *probe = parser->data;
    // An answer such as "100 Continue" comes before the real one.
    probe->has_headers = parser->status_code >= 200 || parser->status_code == 101;
    return strcmp(probe->method, "HEAD") == 0 ? 1 : 0;
}

static int on_body(http_parser *parser, const char *at, size_t len)
{
    probe_t *probe = parser->data;
    size_t room = BODY_MAX - probe->body_len;
    len = len < room ? len : room;
    probe->body_len += len;
    search_feed(&probe->expect, at, len);
    search_feed(&probe->reject, at, len);
    return 0;
}

static int on_message_complete(http_parser *parser)
{
    probe_t *probe = parser->data;
    probe->is_complete = probe->has_headers;
    return 0;
}

static const http_parser_settings s_settings = {
    .on_header_field = on_header_field,
    .on_header_value = on_header_value,
    .on_headers_complete = on_headers_complete,
    .on_body = on_body,
    .on_message_complete = on_message_complete,
};

static bool is_https(const url_t *url)
{
    return strcmp(url->scheme, "https") == 0;
}

static int port_of(const url_t *url)
{
    return url->port != 0 ? url->port : is_https(url) ? 443 : 80;
}

// The same site: a move from http to https is no change.
static bool same_origin(const url_t *from, const url_t *to)
{
    bool same_scheme = strcmp(from->scheme, to->scheme) == 0;
    return strcasecmp(from->host, to->host) == 0 && (same_scheme ? port_of(from) == port_of(to) : is_https(to));
}

static const cJSON *find_header(const cJSON *headers, const char *name)
{
    return cJSON_GetObjectItem(headers, name); // in any case
}

static bool is_text(const cJSON *item)
{
    return cJSON_IsString(item) && strpbrk(item->valuestring, "\r\n") == NULL;
}

static bool is_token(const char *text)
{
    return text[0] != '\0' && text[strspn(text, "!#$%&'*+-.^_`|~0123456789abcdefghijklmnopqrstuvwxyz"
                                                "ABCDEFGHIJKLMNOPQRSTUVWXYZ")] == '\0';
}

static bool headers_are_valid(const cJSON *headers)
{
    const cJSON *header;
    cJSON_ArrayForEach(header, headers) {
        if (header->string == NULL || !is_token(header->string) || !is_text(header)) {
            return false;
        }
    }
    return true;
}

// Never sent to another site after a redirect.
static bool is_credential(const char *name)
{
    return strcasecmp(name, "authorization") == 0 || strcasecmp(name, "cookie") == 0;
}

static void append_headers(const probe_t *probe, const cJSON *headers, const cJSON *winners, text_t *request)
{
    const cJSON *header;
    cJSON_ArrayForEach(header, headers) {
        // The request has its own.
        bool reserved = strcasecmp(header->string, "content-length") == 0 ||
                        strcasecmp(header->string, "transfer-encoding") == 0 ||
                        strcasecmp(header->string, "connection") == 0 || strcasecmp(header->string, "host") == 0;
        if (!reserved && find_header(winners, header->string) == NULL &&
            !(probe->cross_origin && is_credential(header->string))) {
            append(request, "%s: %s\r\n", header->string, header->valuestring);
        }
    }
}

static void append_basic_auth(const probe_t *probe, text_t *request)
{
    const char *credential = config_text(probe->config, "basic_auth", NULL);
    const char *user = config_text(probe->config, "username", NULL);
    char *joined = NULL;
    if (credential == NULL && user != NULL &&
        asprintf(&joined, "%s:%s", user, config_text(probe->config, "password", "")) < 0) {
        joined = NULL;
    }
    credential = credential != NULL ? credential : joined;
    if (credential != NULL) {
        size_t size = 4 * (strlen(credential) / 3 + 1) + 1;
        size_t len;
        unsigned char *encoded = malloc(size);
        if (encoded != NULL && mbedtls_base64_encode(encoded, size, &len, (const unsigned char *)credential,
                                                     strlen(credential)) == 0) {
            append(request, "Authorization: Basic %s\r\n", encoded);
        }
        free(encoded);
    }
    free(joined);
}

static bool send_request(probe_t *probe)
{
    const cJSON *headers = config_get(probe->config, "headers");
    const cJSON *secrets = probe->cross_origin ? NULL : config_get(probe->config, "secret_headers");
    text_t request = {0};
    append(&request, "%s %s", probe->method, probe->url.path[0] == '/' ? "" : "/");
    for (const char *c = probe->url.path; *c != '\0' && *c != '#'; c++) {
        append(&request, *c > ' ' && *c < 0x7f ? "%c" : "%%%02X", (unsigned char)*c);
    }
    const cJSON *host = probe->cross_origin ? NULL : find_header(headers, "host");
    if (host != NULL) {
        append(&request, " HTTP/1.1\r\nHost: %s\r\n", host->valuestring);
    } else if (probe->url.port != 0 && probe->url.port != (is_https(&probe->url) ? 443 : 80)) {
        append(&request, " HTTP/1.1\r\nHost: %s:%d\r\n", probe->url.host, probe->url.port);
    } else {
        append(&request, " HTTP/1.1\r\nHost: %s\r\n", probe->url.host);
    }
    append(&request, "Connection: close\r\n");
    if (find_header(headers, "user-agent") == NULL && find_header(secrets, "user-agent") == NULL) {
        append(&request, "User-Agent: solidping.io/%s (esp32-agent)\r\n", esp_app_get_description()->version);
    }
    if (!probe->cross_origin && find_header(headers, "authorization") == NULL &&
        find_header(secrets, "authorization") == NULL) {
        append_basic_auth(probe, &request);
    }
    // Of two headers with the same name, the secret one wins.
    append_headers(probe, headers, config_get(probe->config, "secret_headers"), &request);
    append_headers(probe, secrets, NULL, &request);
    if (probe->send_body) {
        append(&request, "Content-Length: %u\r\n", (unsigned)strlen(probe->body));
    } else if (strcmp(probe->method, "POST") == 0 || strcmp(probe->method, "PUT") == 0 ||
               strcmp(probe->method, "PATCH") == 0) {
        append(&request, "Content-Length: 0\r\n");
    }
    append(&request, "\r\n");
    bool sent = false;
    if (request.failed) {
        strlcpy(probe->dial.message, "out of memory", sizeof(probe->dial.message));
        probe->dial.error = DIAL_BROKEN;
    } else {
        sent = dial_write(&probe->dial, request.data, request.len) &&
               (!probe->send_body || dial_write(&probe->dial, probe->body, strlen(probe->body)));
    }
    free(request.data);
    return sent;
}

// Reads the answer: its headers, then its body when `whole`.
static bool read_answer(probe_t *probe, bool whole)
{
    char *buffer = malloc(READ_SIZE);
    bool ok = buffer != NULL;
    dial_t *dial = &probe->dial;
    if (!ok) {
        dial->error = DIAL_BROKEN;
        strlcpy(dial->message, "out of memory", sizeof(dial->message));
    }
    while (ok && !(whole ? probe->is_complete || probe->body_len >= BODY_MAX : probe->has_headers)) {
        int len = dial_read(dial, buffer, READ_SIZE);
        if (len < 0) {
            ok = false;
            break;
        }
        if (probe->first_byte_us == 0) {
            probe->first_byte_us = esp_timer_get_time();
        }
        // A length of 0 tells the parser that the connection is closed: the end of some answers.
        size_t parsed = http_parser_execute(&probe->parser, &s_settings, buffer, len);
        if (parsed != (size_t)len || (len == 0 && !(whole ? probe->is_complete : probe->has_headers))) {
            ok = (whole ? probe->is_complete : probe->has_headers); // what follows the answer does not matter
            if (!ok) {
                dial->error = DIAL_BROKEN;
                snprintf(dial->message, sizeof(dial->message), "%s",
                         len == 0 ? "the server closed the connection before the end of its answer"
                                  : "the answer is not valid HTTP");
            }
            break;
        }
    }
    free(buffer);
    return ok;
}

// One request, up to the headers of its answer.
static bool request_once(probe_t *probe, int64_t deadline_us, double *ttfb_ms)
{
    dial_t *dial = &probe->dial;
    dial_close(dial);
    dial_init(dial, deadline_us);
    http_parser_init(&probe->parser, HTTP_RESPONSE);
    probe->parser.data = probe;
    free(probe->location.data);
    probe->location = (text_t){0};
    probe->has_headers = probe->is_complete = probe->in_value = false;
    probe->header_len = 0;
    probe->body_len = 0;
    probe->first_byte_us = 0;

    if (!dial_resolve(dial, probe->url.host) || !dial_connect(dial, port_of(&probe->url)) ||
        (is_https(&probe->url) && !dial_start_tls(dial, probe->url.host, probe->verify)) || !send_request(probe)) {
        return false;
    }
    int64_t sent = esp_timer_get_time();
    if (!read_answer(probe, false)) {
        return false;
    }
    *ttfb_ms = (probe->first_byte_us - sent) / 1000.0;
    return true;
}

static bool set_address(probe_t *probe, char *address)
{
    free(probe->address);
    probe->address = address;
    return address != NULL && url_split(address, &probe->url) && probe->url.host[0] != '\0' &&
           (is_https(&probe->url) || strcmp(probe->url.scheme, "http") == 0);
}

typedef enum {
    HOP_NONE, // this answer is the last one
    HOP_NEXT,
    HOP_FAILED,
} hop_t;

static hop_t follow(probe_t *probe, cJSON *chain, check_result_t *result)
{
    int status = probe->parser.status_code;
    bool moves = status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
    if (!moves || probe->location.len == 0 || !config_flag(probe->config, "follow_redirects", true) ||
        cJSON_GetArraySize(chain) >= REDIRECTS_MAX) {
        return HOP_NONE;
    }
    char from[sizeof(probe->url.host)];
    strlcpy(from, probe->url.host, sizeof(from));
    char *next = url_follow(probe->address, probe->location.data);
    if (!set_address(probe, next)) {
        check_fail(result, CHECK_DOWN, "the redirect to %s cannot be followed", probe->location.data);
        return HOP_FAILED;
    }
    cJSON_AddItemToArray(chain, cJSON_CreateString(next));
    probe->cross_origin = !same_origin(&probe->first, &probe->url);
    bool replays = status == 307 || status == 308;
    if (probe->cross_origin && replays && probe->send_body) {
        // The body is not for another site: this answer is the result.
        cJSON_AddBoolToObject(result->output, "redirect_body_withheld", true);
        return HOP_NONE;
    }
    if (strcmp(config_text(probe->config, "redirect_host_policy", "any"), "same-host") == 0 &&
        strcasecmp(from, probe->url.host) != 0) {
        check_fail(result, CHECK_DOWN, "redirect to different host refused: %s -> %s", from, probe->url.host);
        return HOP_FAILED;
    }
    if (!replays) {
        probe->send_body = false;
        if (strcmp(probe->method, "HEAD") != 0) {
            strcpy(probe->method, "GET");
        }
    }
    return HOP_NEXT;
}

// "200", or "2XX" for a whole class.
static bool matches_status(int status, const char *pattern)
{
    char text[8];
    snprintf(text, sizeof(text), "%03d", status);
    for (int i = 0; i < 3; i++) {
        if (toupper((unsigned char)pattern[i]) != 'X' && pattern[i] != text[i]) {
            return false;
        }
    }
    return pattern[3] == '\0';
}

static bool is_expected(const cJSON *config, int status)
{
    const cJSON *patterns = config_get(config, "expected_status_codes");
    if (cJSON_GetArraySize(patterns) > 0) {
        const cJSON *pattern;
        cJSON_ArrayForEach(pattern, patterns) {
            if ((cJSON_IsString(pattern) && matches_status(status, pattern->valuestring)) ||
                (cJSON_IsNumber(pattern) && pattern->valueint == status)) {
                return true;
            }
        }
        return false;
    }
    int expected = (int)config_number(config, "expected_status", 0);
    return expected != 0 ? status == expected : status >= 200 && status <= 299;
}

static void read_body(probe_t *probe, check_result_t *result)
{
    int64_t start = esp_timer_get_time();
    if (!read_answer(probe, true)) {
        bool timeout = probe->dial.error == DIAL_TIMEOUT;
        check_fail(result, timeout ? CHECK_TIMEOUT : CHECK_DOWN, "failed to read response body: %s",
                   probe->dial.message);
        return;
    }
    add_number(result->metrics, "download_time_ms", elapsed_ms(start));
    if (!probe->expect.found) {
        check_fail(result, CHECK_DOWN, "Expected string \"%s\" not found in response body", probe->expect.text);
    } else if (probe->reject.text[0] != '\0' && probe->reject.found) {
        check_fail(result, CHECK_DOWN, "Rejected string \"%s\" found in response body", probe->reject.text);
    }
}

static const char *step_of(const dial_t *dial)
{
    return dial->dns_ms < 0                ? "looking for the address"
           : dial->connect_ms < 0          ? "connecting"
           : dial->tls && dial->tls_ms < 0 ? "agreeing on encryption (TLS)"
                                           : "waiting for the answer";
}

static void run(probe_t *probe, check_result_t *result)
{
    int64_t start = esp_timer_get_time();
    int64_t deadline = start + config_duration_ms(probe->config, "timeout", TIMEOUT_MS) * 1000LL;
    cJSON *chain = cJSON_CreateArray();
    double ttfb_ms = -1;
    double redirect_ms = 0;
    hop_t hop;
    char method[sizeof(probe->method)];
    strcpy(method, probe->method);
    do {
        redirect_ms = elapsed_ms(start);
        ttfb_ms = -1;
        if (!request_once(probe, deadline, &ttfb_ms)) {
            if (probe->dial.error == DIAL_TIMEOUT) {
                check_fail(result, CHECK_TIMEOUT, "request timed out while %s", step_of(&probe->dial));
            } else {
                check_fail(result, CHECK_DOWN, "%s", probe->dial.message);
            }
            hop = HOP_FAILED;
        } else {
            hop = follow(probe, chain, result);
        }
    } while (hop == HOP_NEXT);
    result->duration_ms = elapsed_ms(start);

    if (probe->dial.ip_text[0] != '\0') {
        cJSON_AddStringToObject(result->output, "ip_version", "IPv4");
    }
    if (hop == HOP_NONE) {
        int status = probe->parser.status_code;
        char protocol[24];
        snprintf(protocol, sizeof(protocol), "HTTP/%u.%u", probe->parser.http_major, probe->parser.http_minor);
        result->status = is_expected(probe->config, status) ? CHECK_UP : CHECK_DOWN;
        cJSON_AddNumberToObject(result->output, "status_code", status);
        cJSON_AddStringToObject(result->output, "method", method);
        cJSON_AddStringToObject(result->output, "http_protocol", protocol);
        if (probe->wants_body) {
            read_body(probe, result);
        }
    }
    const struct {
        const char *name;
        double value;
    } phases[] = {{"dns_time_ms", probe->dial.dns_ms},
                  {"connect_time_ms", probe->dial.connect_ms},
                  {"tls_time_ms", probe->dial.tls_ms},
                  {"ttfb_time_ms", ttfb_ms},
                  {"redirect_time_ms", cJSON_GetArraySize(chain) > 0 ? redirect_ms : -1}};
    for (size_t i = 0; i < sizeof(phases) / sizeof(phases[0]); i++) {
        if (phases[i].value >= 0) {
            add_number(result->metrics, phases[i].name, phases[i].value);
        }
    }
    if (cJSON_GetArraySize(chain) > 0) {
        cJSON_AddItemToObject(result->output, "redirect_chain", chain);
    } else {
        cJSON_Delete(chain);
    }
}

void check_http(const cJSON *config, check_result_t *result)
{
    const char *address = config_text(config, "url", "");
    const char *version = config_text(config, "http_version", "auto");
    probe_t *probe = calloc(1, sizeof(*probe));
    if (probe == NULL) {
        check_fail(result, CHECK_ERROR, "out of memory");
        return;
    }
    dial_init(&probe->dial, 0);
    probe->config = config;
    probe->body = config_text(config, "body", "");
    probe->send_body = probe->body[0] != '\0';
    probe->verify = config_flag(config, "verify_ssl", true);
    strlcpy(probe->method, config_text(config, "method", "GET"), sizeof(probe->method));
    for (char *c = probe->method; *c != '\0'; c++) {
        *c = (char)toupper((unsigned char)*c);
    }
    cJSON_AddStringToObject(result->output, "url", address);
    if (!probe->verify) {
        cJSON_AddBoolToObject(result->output, "tls_verify_skipped", true);
    }
    bool has_memory = search_init(&probe->expect, config_text(config, "body_expect", "")) &&
                      search_init(&probe->reject, config_text(config, "body_reject", ""));
    probe->wants_body = probe->expect.len > 0 || probe->reject.len > 0;
    if (!has_memory) {
        check_fail(result, CHECK_ERROR, "out of memory");
    } else if (version[0] == '2' || version[0] == '3') {
        check_fail(result, CHECK_ERROR, "this device does not support HTTP/%c", version[0]);
    } else if (!set_address(probe, strdup(address)) || probe->url.has_user) {
        check_fail(result, CHECK_ERROR, "this device cannot read the address of the check");
    } else if (!is_token(probe->method) || !headers_are_valid(config_get(config, "headers")) ||
               !headers_are_valid(config_get(config, "secret_headers"))) {
        check_fail(result, CHECK_ERROR, "the method or a header is not valid");
    } else {
        probe->first = probe->url;
        run(probe, result);
    }
    dial_close(&probe->dial);
    search_free(&probe->expect);
    search_free(&probe->reject);
    free(probe->location.data);
    free(probe->address);
    free(probe);
}
