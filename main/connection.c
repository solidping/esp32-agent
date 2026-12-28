#include "connection.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "backoff.h"
#include "check.h"
#include "checks.h"
#include "esp_app_desc.h"
#include "esp_crt_bundle.h"
#include "esp_log.h"
#include "esp_random.h"
#include "esp_timer.h"
#include "esp_transport.h"
#include "esp_transport_ssl.h"
#include "esp_transport_tcp.h"
#include "esp_transport_ws.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "http.h"
#include "http_parser.h"
#include "identity.h"
#include "name.h"
#include "relay.h"
#include "session.h"
#include "settings.h"
#include "setup.h"
#include "start.h"
#include "wifi.h"

#define ENROLL_PATH "/api/v1/agent/enroll-device"
// What this agent is, sent when it enrolls and first on every connection. The server only hands it the
// checks of these types. %s is the version.
#define DESCRIPTION "\"device\":\"" CONFIG_AGENT_BOARD_NAME "\",\"software\":\"esp32-agent\",\"version\":\"%s\"," \
                    "\"checkTypes\":" CHECK_TYPES ","
#define CAPABILITIES "\"capabilities\":[\"ipv4\",\"icmp\"]"
#define CAPABILITIES_RELAY "\"capabilities\":[\"ipv4\",\"icmp\",\"relay\"],\"relay\":"
#define SOCKET_PATH "/api/v1/agent/ws"

#define TIMEOUT_MS 10000
#define RETRY_MIN_MS 2000
#define RETRY_MAX_MS (5 * 60 * 1000)

// A connection that lasted this long was fine: the next one is tried soon.
#define STABLE_US (60LL * 1000 * 1000)

#define AGENT_UID_LEN 36

static const char *TAG = "connection";

static volatile connection_state_t s_state;
static char s_agent_uid[AGENT_UID_LEN + 1]; // empty until the server gives it
static volatile token_answer_t s_token_answer;
static volatile bool s_retry_now;
static int s_refused_delay_ms; // 0: the server refuses nothing
static int64_t s_refused_since;

connection_state_t connection_state(void)
{
    return s_state;
}

token_answer_t connection_token_answer(void)
{
    return s_token_answer;
}

void connection_retry(void)
{
    s_retry_now = true;
}

static int refused_delay(void)
{
    int64_t now = esp_timer_get_time();
    if (s_refused_delay_ms == 0) {
        s_refused_since = now;
    }
    s_refused_delay_ms = backoff_refused_ms(s_refused_delay_ms, (now - s_refused_since) / 1000);
    return s_refused_delay_ms;
}

static bool may_run(void)
{
    return wifi_is_online() && setup_lets_connect();
}

static void set_state(connection_state_t state, const char *reason)
{
    if (state != s_state) {
        ESP_LOGI(TAG, "%s", reason);
    }
    s_state = state;
}

// A token enrolls one board once: it is of no use after the server's answer.
static void forget_token(settings_t *settings, token_answer_t answer)
{
    if (settings->enrollment_token[0] != '\0') {
        s_token_answer = answer;
        memset(settings->enrollment_token, 0, sizeof(settings->enrollment_token));
        settings_save(settings);
    }
}

// Asks the server who this board is. Returns how long to wait before the next step, 0 when s_agent_uid
// is known, -1 for the usual delay after an error.
static int enroll(settings_t *settings)
{
    static http_answer_t answer;
    const char *server_url = settings->server_url;
    char body[384 + TOKEN_MAX];
    snprintf(body, sizeof(body),
             "{\"ed25519PublicKey\":\"%s\",\"name\":\"%s\",\"enrollmentToken\":\"%s\"," DESCRIPTION CAPABILITIES "}",
             identity_public_key(), name_hotspot(), settings->enrollment_token,
             esp_app_get_description()->version);

    if (!http_post_signed(server_url, ENROLL_PATH, body, &answer)) {
        set_state(CONNECTION_OFFLINE, "the server does not answer");
        return -1;
    }
    if (answer.status == 401) {
        // The clock was wrong, always the case after a restart. This answer has just set it.
        if (!http_post_signed(server_url, ENROLL_PATH, body, &answer)) {
            set_state(CONNECTION_OFFLINE, "the server does not answer");
            return -1;
        }
    }
    switch (answer.status) {
    case 200:
        if (json_text(answer.body, "agentUid", s_agent_uid, sizeof(s_agent_uid))) {
            forget_token(settings, TOKEN_ACCEPTED);
            return 0;
        }
        break;
    case 202:
        if (settings->enrollment_token[0] != '\0') {
            ESP_LOGW(TAG, "the setup code expired or was already used");
            forget_token(settings, TOKEN_REFUSED);
        }
        if (s_state != CONNECTION_PENDING) {
            ESP_LOGI(TAG, "type the code %s in SolidPing to approve this board", identity_device_code());
        }
        s_state = CONNECTION_PENDING;
        return refused_delay();
    case 402:
        set_state(CONNECTION_NO_ROOM, "approved, but the plan has no room for another agent");
        return refused_delay();
    case 403:
        set_state(CONNECTION_REVOKED, "this agent was revoked in SolidPing");
        return refused_delay();
    case 404:
    case 405: // what SolidPing answers to a POST on an address it does not know
        ESP_LOGW(TAG, "this SolidPing server does not accept devices, it needs version 0.78 or later");
        s_state = CONNECTION_OFFLINE;
        return -1;
    }
    ESP_LOGW(TAG, "enrollment: HTTP status %d", answer.status);
    s_state = CONNECTION_OFFLINE;
    return -1;
}

typedef struct {
    bool tls;
    char host[SERVER_URL_MAX + 1];
    char path[SERVER_URL_MAX + sizeof(SOCKET_PATH)];
    int port;
} address_t;

static bool parse_address(const char *server_url, address_t *out)
{
    struct http_parser_url url;
    http_parser_url_init(&url);
    if (http_parser_parse_url(server_url, strlen(server_url), 0, &url) != 0) {
        return false;
    }
    out->tls = strncasecmp(server_url, "https", 5) == 0;
    out->port = url.port != 0 ? url.port : out->tls ? 443 : 80;
    snprintf(out->host, sizeof(out->host), "%.*s", url.field_data[UF_HOST].len,
             server_url + url.field_data[UF_HOST].off);
    snprintf(out->path, sizeof(out->path), "%.*s" SOCKET_PATH, url.field_data[UF_PATH].len,
             server_url + url.field_data[UF_PATH].off);
    return true;
}

static bool describe(esp_transport_handle_t socket)
{
    char *message;
    char *relay = relay_configure();
    int length = asprintf(&message,
                          "{\"type\":\"describe\",\"autoUpgrade\":false,"
                          "\"pool\":{\"size\":%d,\"fastLaneReserved\":0},"
                          "\"uptimeSeconds\":%" PRId64 ",\"startReason\":\"%s\"," DESCRIPTION "%s%s}",
                          CHECKS_AT_ONCE, esp_timer_get_time() / 1000000, start_reason(),
                          esp_app_get_description()->version, relay != NULL ? CAPABILITIES_RELAY : CAPABILITIES,
                          relay != NULL ? relay : "");
    free(relay);
    if (length < 0) {
        return false;
    }
    bool sent = esp_transport_ws_send_raw(socket, WS_TRANSPORT_OPCODES_TEXT | WS_TRANSPORT_OPCODES_FIN, message,
                                          length, TIMEOUT_MS) == length;
    free(message);
    return sent;
}

// Connects and stays connected. True when the connection was accepted.
static bool run_socket(const char *server_url)
{
    static address_t address;
    if (!parse_address(server_url, &address)) {
        return false;
    }
    signature_t signature;
    identity_sign("GET", SOCKET_PATH, "", &signature);
    char headers[512];
    // With a new boot ID, the server gives the checks of the previous connection again: they were dropped.
    snprintf(headers, sizeof(headers),
             "X-Sp-Agent-Uid: %s\r\nX-Sp-Timestamp: %s\r\nX-Sp-Nonce: %s\r\nX-Sp-Signature: %s\r\n"
             "X-Sp-Signature-Version: 2\r\nX-Sp-Agent-Boot-Id: %08" PRIx32 "%08" PRIx32 "\r\n",
             s_agent_uid, signature.timestamp, signature.nonce, signature.signature, esp_random(), esp_random());

    esp_transport_handle_t network = address.tls ? esp_transport_ssl_init() : esp_transport_tcp_init();
    if (network == NULL) {
        return false;
    }
    if (address.tls) {
        esp_transport_ssl_crt_bundle_attach(network, esp_crt_bundle_attach);
    }
    esp_transport_handle_t socket = esp_transport_ws_init(network);
    if (socket == NULL) {
        esp_transport_destroy(network);
        return false;
    }
    bool accepted = false;
    esp_transport_ws_set_path(socket, address.path);
    if (esp_transport_ws_set_headers(socket, headers) == ESP_OK) {
        accepted = esp_transport_connect(socket, address.host, address.port, TIMEOUT_MS) == 0;
        // No need to read in its hello that the server knows this message: it accepted the enrollment.
        if (accepted && describe(socket)) {
            set_state(CONNECTION_ONLINE, "connected to SolidPing");
            session_run(socket, may_run);
            set_state(CONNECTION_OFFLINE, "disconnected");
        } else if (!accepted) {
            ESP_LOGW(TAG, "connection failed, HTTP status %d", esp_transport_ws_get_upgrade_request_status(socket));
        }
    }
    esp_transport_close(socket);
    esp_transport_destroy(socket);
    esp_transport_destroy(network);
    return accepted;
}

// Many boards must not come back at the same instant after an outage of the server.
static void wait_with_jitter(int delay_ms)
{
    int64_t end = esp_timer_get_time() + (delay_ms - (int)(esp_random() % (delay_ms / 4 + 1))) * 1000LL;
    while (may_run() && !s_retry_now && esp_timer_get_time() < end) {
        vTaskDelay(pdMS_TO_TICKS(200));
    }
    if (s_retry_now) {
        s_retry_now = false;
        s_refused_delay_ms = 0;
    }
}

static void run(void *arg)
{
    static settings_t settings;
    int retry_ms = RETRY_MIN_MS;
    while (true) {
        if (!may_run()) {
            s_state = CONNECTION_OFFLINE;
            s_token_answer = TOKEN_UNKNOWN;
            s_agent_uid[0] = '\0'; // the setup may choose another server
            retry_ms = RETRY_MIN_MS;
            s_refused_delay_ms = 0;
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }
        settings_load(&settings);
        int delay_ms = s_agent_uid[0] != '\0' ? 0 : enroll(&settings);
        if (delay_ms > 0) {
            retry_ms = RETRY_MIN_MS;
            wait_with_jitter(delay_ms);
            continue;
        }
        if (delay_ms == 0) {
            s_refused_delay_ms = 0;
            int64_t start = esp_timer_get_time();
            bool accepted = run_socket(settings.server_url);
            if (accepted && esp_timer_get_time() - start >= STABLE_US) {
                retry_ms = RETRY_MIN_MS;
            }
            if (!accepted) {
                s_state = CONNECTION_OFFLINE;
                s_agent_uid[0] = '\0'; // revoked or deleted: enrolling again tells which
            }
        }
        wait_with_jitter(retry_ms);
        retry_ms = retry_ms * 2 < RETRY_MAX_MS ? retry_ms * 2 : RETRY_MAX_MS;
    }
}

void connection_init(void)
{
    checks_init();
    relay_init();
    // TLS runs on this task.
    xTaskCreate(run, "connection", 8192, NULL, 4, NULL);
}
