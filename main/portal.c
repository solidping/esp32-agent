#include "portal.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "connection.h"
#include "dns.h"
#include "esp_app_desc.h"
#include "esp_http_server.h"
#include "esp_log.h"
#include "identity.h"
#include "lwip/sockets.h"
#include "name.h"
#include "setup.h"
#include "wifi.h"

#define NETWORKS_MAX 20
#define BODY_MAX (1400 + 3 * ALLOW_LIST_MAX) // every byte of the longest values, percent-encoded

static const char *TAG = "portal";

extern const char index_html[] asm("_binary_index_html_start");

static httpd_handle_t s_server;
static wifi_network_t s_networks[NETWORKS_MAX];
static size_t s_network_count;

void portal_scan(void)
{
    static wifi_network_t found[NETWORKS_MAX];
    size_t count = wifi_scan(found, NETWORKS_MAX);
    if (count > 0) {
        memcpy(s_networks, found, sizeof(found));
        s_network_count = count;
    }
}

#if CONFIG_AGENT_ETHERNET
#define WIRED "true"
#define WIRED_SSID "Ethernet" // settings_t needs a name, and an empty one means "not set up yet"
#else
#define WIRED "false"
#endif

#if !CONFIG_AGENT_FAKE_WIFI
static uint32_t address_of(httpd_req_t *req, int (*get)(int, struct sockaddr *, socklen_t *))
{
    struct sockaddr_storage address;
    socklen_t len = sizeof(address);
    if (get(httpd_req_to_sockfd(req), (struct sockaddr *)&address, &len) == 0) {
        if (address.ss_family == AF_INET) {
            return ((struct sockaddr_in *)&address)->sin_addr.s_addr;
        }
        if (address.ss_family == AF_INET6) { // IPv4 client on the server's IPv6 socket
            return ((struct sockaddr_in6 *)&address)->sin6_addr.un.u32_addr[3];
        }
    }
    return 0;
}
#endif

#if CONFIG_AGENT_ETHERNET
// The page is on the network of the owner, where their browser also opens the pages of strangers. Such a page can give
// its own name the address of the board, and then passes for ours: only the names of the board are accepted.
static bool has_own_name(httpd_req_t *req)
{
    char host[64];
    if (httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK) {
        return false;
    }
    host[strcspn(host, ":")] = '\0';
    char ip[16];
    esp_ip4_addr_t address = {.addr = wifi_setup_ip()};
    snprintf(ip, sizeof(ip), IPSTR, IP2STR(&address));
    return strcmp(host, ip) == 0 || strcasecmp(host, SETUP_NAME) == 0 || strcasecmp(host, name_network()) == 0;
}
#endif

// The server listens on every interface: on a board with a hotspot, refuse what comes from the network it joins.
static bool may_set_up(httpd_req_t *req)
{
#if CONFIG_AGENT_FAKE_WIFI
    return true;
#elif CONFIG_AGENT_ETHERNET
    // Not from the board itself either, which the relay could otherwise reach.
    return address_of(req, getpeername) != address_of(req, getsockname) && has_own_name(req);
#else
    return address_of(req, getsockname) == HOTSPOT_IP;
#endif
}

// The page adds this header. A web page of another origin cannot, without a CORS agreement that
// this server never gives.
static bool from_page(httpd_req_t *req)
{
    return httpd_req_get_hdr_value_len(req, "X-Setup") > 0;
}

static esp_err_t refuse(httpd_req_t *req)
{
    return httpd_resp_send_err(req, HTTPD_403_FORBIDDEN, "Forbidden");
}

static void send_json_string(httpd_req_t *req, const char *value)
{
    // Six characters for an escaped byte, two quotes, the final zero.
    char out[6 * SERVER_URL_MAX + 3];
    char *p = out;
    *p++ = '"';
    for (const char *c = value; *c != '\0'; c++) {
        if ((unsigned char)*c < 0x20 || *c == '"' || *c == '\\') {
            p += sprintf(p, "\\u%04x", *c);
        } else {
            *p++ = *c;
        }
    }
    *p++ = '"';
    httpd_resp_send_chunk(req, out, p - out);
}

static void send_field(httpd_req_t *req, const char *prefix, const char *value)
{
    httpd_resp_sendstr_chunk(req, prefix);
    send_json_string(req, value);
}

static esp_err_t get_page(httpd_req_t *req)
{
    if (!may_set_up(req)) {
        return refuse(req);
    }
    setup_touch();
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    return httpd_resp_sendstr(req, index_html);
}

// As a JSON array of its lines.
static void send_relay_list(httpd_req_t *req)
{
    relay_list_t list;
    char *rest;
    settings_load_relay_list(list);
    // An empty chunk would end the answer.
    const char *before = ",\"relay\":[";
    for (char *line = strtok_r(list, "\n", &rest); line != NULL; line = strtok_r(NULL, "\n", &rest)) {
        send_field(req, before, line);
        before = ",";
    }
    httpd_resp_sendstr_chunk(req, before[1] != '\0' ? ",\"relay\":[]" : "]");
}

static esp_err_t send_networks(httpd_req_t *req)
{
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr_chunk(req, "{\"data\":[");
    for (size_t i = 0; i < s_network_count; i++) {
        char rest[80];
        send_field(req, i == 0 ? "{\"ssid\":" : ",{\"ssid\":", s_networks[i].ssid);
        snprintf(rest, sizeof(rest), ",\"rssi\":%d,\"secured\":%s,\"supported\":%s}", s_networks[i].rssi,
                 s_networks[i].secured ? "true" : "false", s_networks[i].supported ? "true" : "false");
        httpd_resp_sendstr_chunk(req, rest);
    }
    httpd_resp_sendstr_chunk(req, "]}");
    return httpd_resp_send_chunk(req, NULL, 0);
}

static esp_err_t get_networks(httpd_req_t *req)
{
    return may_set_up(req) ? send_networks(req) : refuse(req);
}

static esp_err_t post_scan(httpd_req_t *req)
{
    if (!may_set_up(req) || !from_page(req)) {
        return refuse(req);
    }
    setup_touch();
    if (!setup_is_busy()) {
        portal_scan();
    }
    return send_networks(req);
}

static esp_err_t get_status(httpd_req_t *req)
{
    static const char *const PHASES[] = {"idle", "joining", "checkingServer", "done", "error"};
    static const char *const CONNECTIONS[] = {
        [CONNECTION_OFFLINE] = "offline", [CONNECTION_PENDING] = "pending", [CONNECTION_NO_ROOM] = "noRoom",
        [CONNECTION_REVOKED] = "revoked", [CONNECTION_ONLINE] = "online",
    };
    if (!may_set_up(req)) {
        return refuse(req);
    }
    setup_status_t status;
    setup_get_status(&status);
    settings_t settings;
    settings_load(&settings);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    send_field(req, "{\"phase\":", PHASES[status.phase]);
    send_field(req, ",\"error\":", status.error ? status.error : "");
    send_field(req, ",\"ssid\":", status.ssid);
    send_field(req, ",\"serverUrl\":", status.server_url[0] ? status.server_url : settings.server_url);
    send_field(req, ",\"serverVersion\":", status.server_version);
    send_field(req, ",\"savedSsid\":", settings.ssid);
    send_field(req, ",\"deviceCode\":", identity_device_code());
    send_field(req, ",\"board\":", CONFIG_AGENT_BOARD_NAME);
    httpd_resp_sendstr_chunk(req, ",\"wired\":" WIRED);
    send_field(req, ",\"name\":", name_network());
    send_field(req, ",\"version\":", esp_app_get_description()->version);
    send_field(req, ",\"connection\":", CONNECTIONS[connection_state()]);
    token_answer_t answer = connection_token_answer();
    send_field(req, ",\"setupCode\":", answer == TOKEN_ACCEPTED ? "accepted"
                                      : answer == TOKEN_REFUSED ? "refused"
                                      : settings.enrollment_token[0] ? "sent" : "none");
    send_relay_list(req);
    update_options_t updates;
    settings_load_update_options(&updates);
    char choices[64];
    snprintf(choices, sizeof(choices), ",\"updateHours\":%d,\"alpha\":%s,\"reports\":%s", updates.hours,
             updates.alpha ? "true" : "false", updates.reports ? "true" : "false");
    httpd_resp_sendstr_chunk(req, choices);
    httpd_resp_sendstr_chunk(req, settings.manual_updates ? ",\"manualUpdates\":true}" : ",\"manualUpdates\":false}");
    return httpd_resp_send_chunk(req, NULL, 0);
}

static int hex(char c)
{
    return isdigit((unsigned char)c) ? c - '0' : (tolower((unsigned char)c) - 'a') + 10;
}

// Reads a field of a form-encoded body. False when it is absent, too long or malformed.
static bool form_value(const char *body, const char *name, char *out, size_t size)
{
    size_t name_len = strlen(name);
    const char *p = body;
    while (strncmp(p, name, name_len) != 0 || p[name_len] != '=') {
        p = strchr(p, '&');
        if (p == NULL) {
            return false;
        }
        p++;
    }
    p += name_len + 1;
    size_t len = 0;
    for (; *p != '\0' && *p != '&'; p++) {
        char c = *p;
        if (c == '+') {
            c = ' ';
        } else if (c == '%') {
            if (!isxdigit((unsigned char)p[1]) || !isxdigit((unsigned char)p[2])) {
                return false;
            }
            c = (char)(hex(p[1]) << 4 | hex(p[2]));
            p += 2;
        }
        if (c == '\0' || len + 1 >= size) {
            return false;
        }
        out[len++] = c;
    }
    out[len] = '\0';
    return true;
}

static bool normalize_url(char *url)
{
    size_t scheme = strncasecmp(url, "https://", 8) == 0 ? 8 : strncasecmp(url, "http://", 7) == 0 ? 7 : 0;
    size_t len = strlen(url);
    while (len > scheme && url[len - 1] == '/') {
        url[--len] = '\0';
    }
    if (scheme == 0 || len == scheme) {
        return false;
    }
    for (size_t i = 0; i < len; i++) {
        if ((unsigned char)url[i] <= ' ' || (unsigned char)url[i] >= 0x7f || strchr("?#\"<>\\", url[i])) {
            return false;
        }
    }
    return true;
}

// Letters, digits and underscores: it is sent as is in JSON.
static bool is_token(const char *value)
{
    for (; *value != '\0'; value++) {
        if (!isalnum((unsigned char)*value) && *value != '_') {
            return false;
        }
    }
    return true;
}

// The saved choice when the body has none.
static bool read_choice(const char *body, const char *name, bool saved)
{
    char value[2];
    return form_value(body, name, value, sizeof(value)) && value[0] != '\0' ? value[0] == '1' : saved;
}

// The saved frequency when the body has none, 0 when it is not one of those of the page.
static int read_update_hours(const char *body, int saved)
{
    static const uint8_t HOURS[] = {1, 6, 12, 24, 48, 96};
    char value[4];
    if (strstr(body, "updateHours=") == NULL) {
        return saved;
    }
    for (size_t i = 0; form_value(body, "updateHours", value, sizeof(value)) && i < sizeof(HOURS); i++) {
        if (atoi(value) == HOURS[i]) {
            return HOURS[i];
        }
    }
    return 0;
}

// Reads the settings out of a form-encoded body. Returns NULL, or the code of what is wrong with them.
static const char *read_settings(const char *body, settings_t *settings, relay_list_t relay_list,
                                 update_options_t *updates)
{
    static char error[32];
    char value[2];
    settings_t saved;
    settings_load(&saved);
#if CONFIG_AGENT_ETHERNET
    strlcpy(settings->ssid, WIRED_SSID, sizeof(settings->ssid));
#else
    if (!form_value(body, "ssid", settings->ssid, sizeof(settings->ssid)) || settings->ssid[0] == '\0') {
        return "invalidSsid";
    }
    if (!form_value(body, "password", settings->password, sizeof(settings->password)) ||
        (settings->password[0] != '\0' && strlen(settings->password) < 8)) {
        return "invalidPassword";
    }
#endif
    if (!form_value(body, "serverUrl", settings->server_url, sizeof(settings->server_url)) ||
        !normalize_url(settings->server_url)) {
        return "invalidServerUrl";
    }
    if (strstr(body, "enrollmentToken=") != NULL &&
        (!form_value(body, "enrollmentToken", settings->enrollment_token, sizeof(settings->enrollment_token)) ||
         !is_token(settings->enrollment_token))) {
        return "invalidSetupCode";
    }
    // The saved password is only kept for the same server: whoever is in range of the open hotspot cannot use it to
    // move the board to theirs.
    if (form_value(body, "keepPassword", value, sizeof(value)) && value[0] == '1') {
        if (strcmp(settings->ssid, saved.ssid) != 0 || strcmp(settings->server_url, saved.server_url) != 0 ||
            settings->enrollment_token[0] != '\0') {
            return "invalidPassword";
        }
        memcpy(settings->password, saved.password, sizeof(settings->password));
    }
    relay_list[0] = '\0';
    if (strstr(body, "relay=") != NULL && !form_value(body, "relay", relay_list, sizeof(relay_list_t))) {
        return "tooManyAddresses";
    }
    int line = allow_list_normalize(relay_list);
    if (line > 0) {
        snprintf(error, sizeof(error), "invalidAddress %d", line);
        return error;
    }
    settings_load_update_options(updates);
    updates->hours = read_update_hours(body, updates->hours);
    if (updates->hours == 0) {
        return "invalidUpdateHours";
    }
    updates->alpha = read_choice(body, "alpha", updates->alpha);
    updates->reports = read_choice(body, "reports", updates->reports);
    settings->manual_updates = form_value(body, "manualUpdates", value, sizeof(value)) && value[0] == '1';
    return NULL;
}

static esp_err_t post_setup(httpd_req_t *req)
{
    if (!may_set_up(req) || !from_page(req)) {
        return refuse(req);
    }
    setup_touch();

    char *body = req->content_len <= BODY_MAX ? malloc(req->content_len + 1) : NULL;
    if (body == NULL) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "tooLong");
    }
    size_t len = 0;
    while (len < req->content_len) {
        int n = httpd_req_recv(req, body + len, req->content_len - len);
        if (n <= 0) {
            free(body);
            return ESP_FAIL;
        }
        len += n;
    }
    body[len] = '\0';

    settings_t settings = {0};
    relay_list_t relay_list;
    update_options_t updates;
    const char *error = read_settings(body, &settings, relay_list, &updates);
    explicit_bzero(body, len);
    free(body);
    if (error != NULL) {
        return httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, error);
    }
    if (!setup_try(&settings, relay_list, &updates)) {
        httpd_resp_set_status(req, "409 Conflict");
        return httpd_resp_sendstr(req, "busy");
    }
    httpd_resp_set_status(req, "202 Accepted");
    return httpd_resp_sendstr(req, "");
}

static esp_err_t post_finish(httpd_req_t *req)
{
    if (!may_set_up(req) || !from_page(req)) {
        return refuse(req);
    }
    setup_finish();
    return httpd_resp_sendstr(req, "");
}

// Any other address: phones probe one of their own to find a captive page, this sends them to ours.
static esp_err_t redirect(httpd_req_t *req, httpd_err_code_t error)
{
    if (!may_set_up(req)) {
        return refuse(req);
    }
    httpd_resp_set_status(req, "302 Found");
#if CONFIG_AGENT_ETHERNET
    httpd_resp_set_hdr(req, "Location", "/");
#else
    httpd_resp_set_hdr(req, "Location", "http://" HOTSPOT_IP_STR "/");
#endif
    // iOS shows its sheet only for an answer with a body.
    return httpd_resp_sendstr(req, "SolidPing setup");
}

void portal_start(void)
{
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.stack_size = 8192;
    config.lru_purge_enable = true; // phones open many connections and keep them
    ESP_ERROR_CHECK(httpd_start(&s_server, &config));

    const httpd_uri_t routes[] = {
        {.uri = "/", .method = HTTP_GET, .handler = get_page},
        {.uri = "/api/networks", .method = HTTP_GET, .handler = get_networks},
        {.uri = "/api/networks/scan", .method = HTTP_POST, .handler = post_scan},
        {.uri = "/api/status", .method = HTTP_GET, .handler = get_status},
        {.uri = "/api/setup", .method = HTTP_POST, .handler = post_setup},
        {.uri = "/api/finish", .method = HTTP_POST, .handler = post_finish},
    };
    for (size_t i = 0; i < sizeof(routes) / sizeof(routes[0]); i++) {
        ESP_ERROR_CHECK(httpd_register_uri_handler(s_server, &routes[i]));
    }
    ESP_ERROR_CHECK(httpd_register_err_handler(s_server, HTTPD_404_NOT_FOUND, redirect));
    ESP_LOGI(TAG, "setup page open");
}

void portal_stop(void)
{
    httpd_stop(s_server);
    s_server = NULL;
}
