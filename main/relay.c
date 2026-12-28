#include "relay.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "allow_list.h"
#include "cJSON.h"
#include "esp_log.h"
#include "esp_netif.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "esp_transport_ws.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "lwip/dns.h"
#include "lwip/netif.h"
#include "lwip/sockets.h"
#include "relay_message.h"
#include "settings.h"

#define SEND_TIMEOUT_MS 10000
// How much the server may send on a stream before the target took it: what one costs at most.
#define WINDOW 4096
// The answer of a name does not wake the task that waits for the connections.
#define LOOKUP_WAIT_MS 10
// Below, there may be too little left for a check over TLS.
#define MEMORY_MIN (60 * 1024)

typedef enum {
    STREAM_FREE,
    STREAM_LOOKUP,
    STREAM_CONNECTING,
    STREAM_OPEN,
} stream_state_t;

typedef struct {
    stream_state_t state;
    uint16_t id;
    uint8_t round; // tells the address found for this stream from one for a previous stream in the same place
    bool asked;    // for the address of the host
    char *host;
    int port;
    bool named; // the list has the host itself
    struct sockaddr_in address;
    int socket;
    int64_t started_us; // the lookup, then the connection
    int64_t deadline_us; // for the answer to the server
    int64_t limit_us;   // for the whole stream. 0: none
    uint32_t lookup_ms;
    uint32_t may_send;    // to the server
    uint32_t may_receive; // from the server
    uint32_t written;     // to the target, that the server does not know yet
    uint8_t *pending;     // what the target did not take yet
    size_t pending_len;
    bool server_ended; // the server has nothing more to send
    bool target_ended;
} stream_t;

typedef struct {
    uint8_t index;
    uint8_t round;
    bool found;
    bool refused;
    uint32_t ip; // the first byte is the highest
} lookup_t;

static const char *TAG = "relay";

static relay_list_t s_list;
static stream_t s_streams[RELAY_STREAMS];
static QueueHandle_t s_lookups; // answers
static esp_transport_handle_t s_server;
static bool s_lost;
static uint8_t s_message[RELAY_MESSAGE_MAX];

void relay_init(void)
{
    s_lookups = xQueueCreate(4 * RELAY_STREAMS, sizeof(lookup_t));
}

char *relay_configure(void)
{
    settings_load_relay_list(s_list);
    if (s_list[0] == '\0') {
        return NULL;
    }
    cJSON *relay = cJSON_CreateObject();
    cJSON *allow = cJSON_AddArrayToObject(relay, "allow");
    relay_list_t lines;
    char *rest;
    strlcpy(lines, s_list, sizeof(lines));
    for (char *line = strtok_r(lines, "\n", &rest); line != NULL; line = strtok_r(NULL, "\n", &rest)) {
        cJSON_AddItemToArray(allow, cJSON_CreateString(line));
    }
    cJSON_AddNumberToObject(relay, "maxStreams", RELAY_STREAMS);
    char *text = cJSON_PrintUnformatted(relay);
    cJSON_Delete(relay);
    return text;
}

// Sends s_message.
static void send_message(size_t len)
{
    s_lost = s_lost || esp_transport_ws_send_raw(s_server, WS_TRANSPORT_OPCODES_BINARY | WS_TRANSPORT_OPCODES_FIN,
                                                 (char *)s_message, (int)len, SEND_TIMEOUT_MS) != (int)len;
}

static void release(stream_t *stream)
{
    if (stream->socket >= 0) {
        close(stream->socket);
    }
    free(stream->host);
    free(stream->pending);
    *stream = (stream_t){.round = stream->round + 1, .socket = -1};
}

// Tells the server why the stream is over, and forgets it.
static void end(stream_t *stream, relay_reason_t reason, const char *text)
{
    send_message(stream->state == STREAM_OPEN
                     ? relay_message_reset(s_message, stream->id, reason, text)
                     : relay_message_opened(s_message, stream->id, reason, stream->lookup_ms, 0, 0, text));
    release(stream);
}

void relay_start(esp_transport_handle_t server)
{
    for (int i = 0; i < RELAY_STREAMS; i++) {
        s_streams[i].socket = -1;
    }
    s_server = server;
    s_lost = false;
    // A message is written in two parts, and the second would wait for the acknowledgement of the first.
    int on = 1;
    setsockopt(esp_transport_get_socket(server), IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
}

void relay_stop(void)
{
    for (int i = 0; i < RELAY_STREAMS; i++) {
        release(&s_streams[i]);
    }
}

// In the task of lwIP.
static bool is_refused(const ip4_addr_t *address)
{
    struct netif *netif;
    NETIF_FOREACH(netif) {
        if (ip4_addr_eq(address, netif_ip4_addr(netif)) || ip4_addr_isbroadcast(address, netif)) {
            return true;
        }
    }
    return allow_list_refuses(ntohl(ip4_addr_get_u32(address)));
}

// In the task of lwIP.
static void on_lookup(const char *name, const ip_addr_t *address, void *arg)
{
    uintptr_t key = (uintptr_t)arg;
    lookup_t lookup = {.index = key & 0xff, .round = key >> 8, .found = address != NULL && IP_IS_V4(address)};
    if (lookup.found) {
        lookup.ip = ntohl(ip4_addr_get_u32(ip_2_ip4(address)));
        lookup.refused = is_refused(ip_2_ip4(address));
    }
    xQueueSend(s_lookups, &lookup, 0);
}

// In the task of lwIP. getaddrinfo would block this one, and every stream with it.
static esp_err_t look_up(void *arg)
{
    stream_t *stream = arg;
    void *key = (void *)(uintptr_t)(stream->round << 8 | (stream - s_streams));
    ip_addr_t address;
    err_t error = dns_gethostbyname_addrtype(stream->host, &address, on_lookup, key, LWIP_DNS_ADDRTYPE_IPV4);
    if (error == ERR_MEM) {
        return ESP_ERR_NO_MEM; // too many lookups at once
    }
    if (error != ERR_INPROGRESS) {
        on_lookup(stream->host, error == ERR_OK ? &address : NULL, key);
    }
    return ESP_OK;
}

static uint32_t since_ms(int64_t start_us)
{
    return (uint32_t)((esp_timer_get_time() - start_us) / 1000);
}

static void connect_failed(stream_t *stream, int error)
{
    // The first is how lwIP calls a port that nobody listens on.
    if (error == ECONNRESET || error == ECONNREFUSED) {
        end(stream, RELAY_REFUSED, stream->host);
    } else if (error == EHOSTUNREACH || error == ENETUNREACH) {
        end(stream, RELAY_UNREACHABLE, stream->host);
    } else {
        end(stream, RELAY_INTERNAL, strerror(error));
    }
}

static void start_connection(stream_t *stream)
{
    if (stream->socket >= 0) {
        close(stream->socket);
    }
    stream->socket = socket(AF_INET, SOCK_STREAM, 0);
    if (stream->socket < 0) {
        end(stream, RELAY_BUSY, "no socket left");
        return;
    }
    int on = 1;
    fcntl(stream->socket, F_SETFL, O_NONBLOCK);
    setsockopt(stream->socket, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
    stream->state = STREAM_CONNECTING;
    if (connect(stream->socket, (struct sockaddr *)&stream->address, sizeof(stream->address)) != 0 &&
        errno != EINPROGRESS) {
        connect_failed(stream, errno);
    }
}

// Continues the streams whose host has an address now, if the list allows it.
static void take_lookups(void)
{
    lookup_t lookup;
    while (xQueueReceive(s_lookups, &lookup, 0) == pdTRUE) {
        stream_t *stream = &s_streams[lookup.index];
        if (stream->state != STREAM_LOOKUP || stream->round != lookup.round) {
            continue;
        }
        stream->lookup_ms = since_ms(stream->started_us);
        if (!lookup.found) {
            end(stream, RELAY_NAME_NOT_FOUND, stream->host);
            continue;
        }
        // From here on, the texts name the address that was looked at, the only one that is connected to.
        char text[sizeof("255.255.255.255:65535")];
        stream->address = (struct sockaddr_in){
            .sin_family = AF_INET, .sin_port = htons(stream->port), .sin_addr.s_addr = htonl(lookup.ip)};
        snprintf(text, sizeof(text), "%u.%u.%u.%u:%u", (unsigned)(lookup.ip >> 24), (unsigned)(lookup.ip >> 16 & 0xff),
                 (unsigned)(lookup.ip >> 8 & 0xff), (unsigned)(lookup.ip & 0xff), (unsigned)stream->port & 0xffff);
        if (lookup.refused || !(stream->named || allow_list_has_address(s_list, lookup.ip, stream->port))) {
            ESP_LOGW(TAG, "refused a connection to %s", text);
            end(stream, RELAY_NOT_ALLOWED, text);
            continue;
        }
        free(stream->host);
        stream->host = strdup(text);
        if (stream->host == NULL) {
            end(stream, RELAY_BUSY, "no memory left");
            continue;
        }
        stream->started_us = esp_timer_get_time();
        start_connection(stream);
    }
}

static void finish_connection(stream_t *stream)
{
    int error = 0;
    socklen_t size = sizeof(error);
    getsockopt(stream->socket, SOL_SOCKET, SO_ERROR, &error, &size);
    if (error == ECONNABORTED) {
        start_connection(stream); // lwIP gave up before the deadline
        return;
    }
    if (error != 0) {
        connect_failed(stream, error);
        return;
    }
    stream->state = STREAM_OPEN;
    stream->may_receive = WINDOW;
    send_message(relay_message_opened(s_message, stream->id, RELAY_OK, stream->lookup_ms, since_ms(stream->started_us),
                                      WINDOW, stream->host));
}

// Both sides said that they have nothing more to send, and everything was sent.
static bool release_if_over(stream_t *stream)
{
    if (!stream->server_ended || !stream->target_ended || stream->pending_len > 0) {
        return false;
    }
    release(stream);
    return true;
}

// Returns how much of it the target took, -1 when the stream is over.
static int write_to_target(stream_t *stream, const uint8_t *data, size_t len)
{
    int written = send(stream->socket, data, len, 0);
    if (written < 0 && errno != EAGAIN) {
        end(stream, RELAY_CLOSED_BY_TARGET, strerror(errno));
        return -1;
    }
    if (written <= 0) {
        return 0;
    }
    stream->written += written;
    if (stream->written >= WINDOW / 2 && !stream->server_ended) {
        send_message(relay_message_window(s_message, stream->id, stream->written));
        stream->may_receive += stream->written;
        stream->written = 0;
    }
    return written;
}

static void write_pending(stream_t *stream)
{
    int written = write_to_target(stream, stream->pending, stream->pending_len);
    if (written <= 0) {
        return;
    }
    stream->pending_len -= written;
    memmove(stream->pending, stream->pending + written, stream->pending_len);
    if (stream->pending_len > 0) {
        return;
    }
    free(stream->pending);
    stream->pending = NULL;
    if (stream->server_ended && !release_if_over(stream)) {
        shutdown(stream->socket, SHUT_WR);
    }
}

static void read_from_target(stream_t *stream)
{
    size_t header = relay_message_header(s_message, RELAY_DATA, stream->id);
    size_t size = stream->may_send < RELAY_DATA_MAX ? stream->may_send : RELAY_DATA_MAX;
    int len = recv(stream->socket, s_message + header, size, 0);
    if (len > 0) {
        stream->may_send -= len;
        send_message(header + len);
    } else if (len == 0) {
        stream->target_ended = true;
        send_message(relay_message_header(s_message, RELAY_END, stream->id));
        release_if_over(stream);
    } else if (errno != EAGAIN) {
        end(stream, RELAY_CLOSED_BY_TARGET, strerror(errno));
    }
}

static stream_t *find(uint16_t id)
{
    for (int i = 0; i < RELAY_STREAMS; i++) {
        if (s_streams[i].state != STREAM_FREE && s_streams[i].id == id) {
            return &s_streams[i];
        }
    }
    return NULL;
}

static void refuse(uint16_t id, relay_reason_t reason, const char *text)
{
    send_message(relay_message_opened(s_message, id, reason, 0, 0, 0, text));
}

static void open_stream(const relay_message_t *message)
{
    if (message->network != RELAY_TCP) {
        refuse(message->stream, RELAY_UNSUPPORTED, "only TCP");
        return;
    }
    if (s_list[0] == '\0' || message->port == 0) {
        refuse(message->stream, RELAY_NOT_ALLOWED, "");
        return;
    }
    stream_t *stream = NULL;
    for (int i = 0; i < RELAY_STREAMS && stream == NULL; i++) {
        stream = s_streams[i].state == STREAM_FREE ? &s_streams[i] : NULL;
    }
    char *host = stream != NULL && esp_get_free_heap_size() >= MEMORY_MIN ? strdup(message->host) : NULL;
    if (host == NULL) {
        refuse(message->stream, RELAY_BUSY, stream != NULL ? "no memory left" : "");
        return;
    }
    int64_t now = esp_timer_get_time();
    stream->state = STREAM_LOOKUP;
    stream->id = message->stream;
    stream->host = host;
    stream->port = message->port;
    stream->named = allow_list_has_name(s_list, host, message->port);
    stream->started_us = now;
    stream->deadline_us = now + message->timeout_ms * 1000LL;
    stream->limit_us = message->limit_ms > 0 ? now + message->limit_ms * 1000LL : 0;
    stream->may_send = message->window;
}

static bool take_data(stream_t *stream, const uint8_t *data, size_t len)
{
    if (stream->state != STREAM_OPEN || stream->server_ended || len > stream->may_receive) {
        return false;
    }
    stream->may_receive -= len;
    int written = stream->pending_len > 0 ? 0 : write_to_target(stream, data, len);
    if (written < 0 || (size_t)written == len) {
        return true;
    }
    len -= written;
    uint8_t *grown = realloc(stream->pending, stream->pending_len + len);
    if (grown == NULL) {
        end(stream, RELAY_BUSY, "no memory left");
        return true;
    }
    memcpy(grown + stream->pending_len, data + written, len);
    stream->pending = grown;
    stream->pending_len += len;
    return true;
}

bool relay_receive(const uint8_t *bytes, size_t len)
{
    relay_message_t message;
    if (!relay_message_parse(bytes, len, &message)) {
        return false;
    }
    stream_t *stream = find(message.stream);
    if (message.type == RELAY_OPEN) {
        if (stream == NULL) {
            open_stream(&message);
        }
        return stream == NULL;
    }
    if (stream == NULL) {
        return true; // it ended on this side while the message was on its way
    }
    switch (message.type) {
    case RELAY_DATA:
        return take_data(stream, message.data, message.data_len);
    case RELAY_WINDOW:
        stream->may_send += message.window;
        return true;
    case RELAY_END:
        stream->server_ended = true;
        if (stream->state == STREAM_OPEN && stream->pending_len == 0 && !release_if_over(stream)) {
            shutdown(stream->socket, SHUT_WR);
        }
        return true;
    case RELAY_RESET:
        release(stream);
        return true;
    default:
        return true;
    }
}

// Ends the streams that are out of time, and asks for the address of the hosts of the new ones.
static void prepare(void)
{
    int64_t now = esp_timer_get_time();
    for (int i = 0; i < RELAY_STREAMS; i++) {
        stream_t *stream = &s_streams[i];
        if (stream->state == STREAM_FREE) {
            continue;
        }
        if (stream->state != STREAM_OPEN && now >= stream->deadline_us) {
            end(stream, RELAY_TIMEOUT, stream->host);
        } else if (stream->limit_us != 0 && now >= stream->limit_us) {
            end(stream, RELAY_EXPIRED, "");
        } else if (stream->state == STREAM_LOOKUP && !stream->asked) {
            stream->asked = esp_netif_tcpip_exec(look_up, stream) == ESP_OK;
        }
    }
    take_lookups();
}

bool relay_run(int wait_ms)
{
    fd_set readable;
    fd_set writable;
    int last = esp_transport_get_socket(s_server);
    FD_ZERO(&readable);
    FD_ZERO(&writable);
    FD_SET(last, &readable);
    prepare();
    for (int i = 0; i < RELAY_STREAMS; i++) {
        stream_t *stream = &s_streams[i];
        if (stream->state == STREAM_LOOKUP) {
            wait_ms = wait_ms < LOOKUP_WAIT_MS ? wait_ms : LOOKUP_WAIT_MS;
        }
        if (stream->state < STREAM_CONNECTING) {
            continue;
        }
        if (stream->state == STREAM_CONNECTING || stream->pending_len > 0) {
            FD_SET(stream->socket, &writable);
        }
        if (stream->state == STREAM_OPEN && !stream->target_ended && stream->may_send > 0) {
            FD_SET(stream->socket, &readable);
        }
        last = stream->socket > last ? stream->socket : last;
    }
    // What the transport already read from its socket does not wake select.
    if (s_lost || esp_transport_poll_read(s_server, 0) != 0) {
        wait_ms = 0;
    }
    struct timeval timeout = {.tv_usec = wait_ms * 1000};
    if (select(last + 1, &readable, &writable, NULL, &timeout) <= 0) {
        return !s_lost;
    }
    for (int i = 0; i < RELAY_STREAMS; i++) {
        stream_t *stream = &s_streams[i];
        int socket = stream->socket;
        if (socket < 0) {
            continue;
        }
        if (FD_ISSET(socket, &writable)) {
            stream->state == STREAM_CONNECTING ? finish_connection(stream) : write_pending(stream);
        }
        if (stream->socket == socket && FD_ISSET(socket, &readable)) {
            read_from_target(stream);
        }
    }
    return !s_lost;
}
