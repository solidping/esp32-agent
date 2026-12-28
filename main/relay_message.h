#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// The binary messages of the relay. Their layout: "Relaying connections" in
// web/docs/docs/internal/agent-websocket-protocol.md of the solidping repository.

typedef enum {
    RELAY_OPEN = 1,
    RELAY_OPENED = 2,
    RELAY_DATA = 3,
    RELAY_WINDOW = 4,
    RELAY_END = 5,
    RELAY_RESET = 6,
} relay_type_t;

#define RELAY_TCP 1

typedef enum {
    RELAY_OK = 0,
    RELAY_REFUSED = 1,
    RELAY_UNREACHABLE = 2,
    RELAY_TIMEOUT = 3,
    RELAY_NAME_NOT_FOUND = 4,
    RELAY_NOT_ALLOWED = 5,
    RELAY_BUSY = 6,
    RELAY_UNSUPPORTED = 7,
    RELAY_CLOSED_BY_TARGET = 8,
    RELAY_EXPIRED = 9,
    RELAY_INTERNAL = 10,
} relay_reason_t;

#define RELAY_HEADER_SIZE 4
#define RELAY_DATA_MAX 2048
#define RELAY_TEXT_MAX 255
#define RELAY_MESSAGE_MAX (RELAY_HEADER_SIZE + RELAY_DATA_MAX)

typedef struct {
    uint8_t type; // may be one that this firmware does not know
    uint16_t stream;
    // RELAY_OPEN
    uint8_t network;
    uint16_t port;
    uint32_t timeout_ms;
    uint32_t limit_ms; // 0: none
    char host[RELAY_TEXT_MAX + 1];
    // RELAY_OPEN and RELAY_WINDOW: how many bytes, or how many more, the board may send
    uint32_t window;
    // RELAY_DATA: inside the message
    const uint8_t *data;
    size_t data_len;
} relay_message_t;

// False when the message does not follow the protocol.
bool relay_message_parse(const uint8_t *message, size_t len, relay_message_t *out);

// These write a message and return its length. RELAY_MESSAGE_MAX bytes are always enough.
size_t relay_message_header(uint8_t *out, relay_type_t type, uint16_t stream); // the data, if any, goes after it
size_t relay_message_window(uint8_t *out, uint16_t stream, uint32_t bytes);
size_t relay_message_reset(uint8_t *out, uint16_t stream, relay_reason_t reason, const char *text);
size_t relay_message_opened(uint8_t *out, uint16_t stream, relay_reason_t reason, uint32_t lookup_ms,
                            uint32_t connect_ms, uint32_t window, const char *text);
