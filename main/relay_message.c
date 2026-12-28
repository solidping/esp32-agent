#include "relay_message.h"

#include <string.h>

// Without the host.
#define OPEN_SIZE 16

static uint16_t read_16(const uint8_t *from)
{
    return from[0] << 8 | from[1];
}

static uint32_t read_32(const uint8_t *from)
{
    return (uint32_t)read_16(from) << 16 | read_16(from + 2);
}

static uint8_t *write_16(uint8_t *to, uint32_t value)
{
    value = value < UINT16_MAX ? value : UINT16_MAX;
    *to++ = value >> 8;
    *to++ = value & 0xff;
    return to;
}

static uint8_t *write_32(uint8_t *to, uint32_t value)
{
    return write_16(write_16(to, value >> 16), value & 0xffff);
}

static uint8_t *write_text(uint8_t *to, const char *text)
{
    size_t len = strnlen(text, RELAY_TEXT_MAX);
    memcpy(to, text, len);
    return to + len;
}

bool relay_message_parse(const uint8_t *message, size_t len, relay_message_t *out)
{
    memset(out, 0, sizeof(*out));
    if (len < RELAY_HEADER_SIZE) {
        return false;
    }
    out->type = message[0];
    out->stream = read_16(message + 2);
    const uint8_t *body = message + RELAY_HEADER_SIZE;
    size_t size = len - RELAY_HEADER_SIZE;
    if (out->stream == 0) {
        return false;
    }
    switch (out->type) {
    case RELAY_OPEN:
        if (size <= OPEN_SIZE || size > OPEN_SIZE + RELAY_TEXT_MAX) {
            return false;
        }
        out->network = body[0];
        out->port = read_16(body + 2);
        out->timeout_ms = read_32(body + 4);
        out->limit_ms = read_32(body + 8);
        out->window = read_32(body + 12);
        memcpy(out->host, body + OPEN_SIZE, size - OPEN_SIZE);
        return strlen(out->host) == size - OPEN_SIZE;
    case RELAY_DATA:
        out->data = body;
        out->data_len = size;
        return size > 0 && size <= RELAY_DATA_MAX;
    case RELAY_WINDOW:
        if (size != 4) {
            return false;
        }
        out->window = read_32(body);
        return true;
    case RELAY_RESET:
        return size > 0;
    default:
        return true;
    }
}

size_t relay_message_header(uint8_t *out, relay_type_t type, uint16_t stream)
{
    out[0] = type;
    out[1] = 0;
    write_16(out + 2, stream);
    return RELAY_HEADER_SIZE;
}

size_t relay_message_window(uint8_t *out, uint16_t stream, uint32_t bytes)
{
    return write_32(out + relay_message_header(out, RELAY_WINDOW, stream), bytes) - out;
}

size_t relay_message_reset(uint8_t *out, uint16_t stream, relay_reason_t reason, const char *text)
{
    uint8_t *to = out + relay_message_header(out, RELAY_RESET, stream);
    *to++ = reason;
    return write_text(to, text) - out;
}

size_t relay_message_opened(uint8_t *out, uint16_t stream, relay_reason_t reason, uint32_t lookup_ms,
                            uint32_t connect_ms, uint32_t window, const char *text)
{
    uint8_t *to = out + relay_message_header(out, RELAY_OPENED, stream);
    to = write_32(to, (uint32_t)reason << 24);
    to = write_16(to, lookup_ms);
    to = write_16(to, connect_ms);
    return write_text(write_32(to, window), text) - out;
}
