#include "dns_message.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "payload.h"

#define HEADER_LEN 12
#define NAME_MAX_LEN 1024 // 255 bytes, when each one is written \DDD
#define ALIASES_MAX 16

static uint16_t read16(const uint8_t *data)
{
    return (uint16_t)(data[0] << 8 | data[1]);
}

static uint8_t *write16(uint8_t *out, uint16_t value)
{
    out[0] = (uint8_t)(value >> 8);
    out[1] = (uint8_t)value;
    return out + 2;
}

size_t dns_question(uint8_t *out, uint16_t id, const char *name, uint16_t type)
{
    uint8_t *next = write16(out, id);
    next = write16(next, 0x0100); // recursion desired
    next = write16(next, 1);      // one question
    next = write16(next, 0);
    next = write16(next, 0);
    next = write16(next, 1); // one additional record, below
    if (strlen(name) > 253) {
        return 0;
    }
    while (*name != '\0') {
        size_t len = strcspn(name, ".");
        if (len == 0 || len > 63) {
            return 0;
        }
        *next++ = (uint8_t)len;
        memcpy(next, name, len);
        next += len;
        name += len;
        name += *name == '.';
    }
    *next++ = 0;
    next = write16(next, type);
    next = write16(next, 1); // Internet
    // How large the answer may be (EDNS).
    *next++ = 0;
    next = write16(next, 41);
    next = write16(next, DNS_UDP_MAX);
    memset(next, 0, 6);
    return next + 6 - out;
}

typedef struct {
    const uint8_t *data;
    size_t len;
} message_t;

// Reads the name at *offset, which goes past it. `out` has NAME_MAX_LEN bytes, or is NULL.
static bool read_name(const message_t *message, size_t *offset, char *out)
{
    size_t at = *offset;
    size_t used = 0;
    bool jumped = false;
    for (int steps = 0; steps < 256; steps++) {
        if (at >= message->len) {
            return false;
        }
        uint8_t len = message->data[at++];
        if (len >= 0xc0) { // the rest is elsewhere in the message
            if (at >= message->len) {
                return false;
            }
            if (!jumped) {
                *offset = at + 1;
            }
            jumped = true;
            at = (len & 0x3f) << 8 | message->data[at];
            continue;
        }
        if (len == 0) {
            if (!jumped) {
                *offset = at;
            }
            if (out != NULL) {
                out[used] = '\0';
            }
            return true;
        }
        if (len > 63 || at + len > message->len) {
            return false;
        }
        if (out != NULL) {
            if (used + 1 + 4 * len >= NAME_MAX_LEN) {
                return false;
            }
            if (used > 0) {
                out[used++] = '.';
            }
            for (int i = 0; i < len; i++) {
                uint8_t c = message->data[at + i];
                bool plain = c > ' ' && c < 0x7f && c != '.' && c != '\\';
                used += sprintf(out + used, plain ? "%c" : "\\%03u", c);
            }
        }
        at += len;
    }
    return false;
}

static void write_ipv6(const uint8_t *ip, char *out)
{
    // The longest run of zeros is written "::".
    int best = -1;
    int best_len = 1;
    for (int i = 0; i < 8; i++) {
        int len = 0;
        while (i + len < 8 && read16(ip + 2 * (i + len)) == 0) {
            len++;
        }
        if (len > best_len) {
            best = i;
            best_len = len;
        }
    }
    *out = '\0';
    for (int i = 0; i < 8; i++) {
        if (i == best) {
            out += sprintf(out, "::");
            i += best_len - 1;
            continue;
        }
        bool separated = i == 0 || (best >= 0 && i == best + best_len);
        out += sprintf(out, separated ? "%x" : ":%x", read16(ip + 2 * i));
    }
}

static void add(cJSON *values, const char *text)
{
    cJSON_AddItemToArray(values, cJSON_CreateString(text));
}

// Writes the strings of a TXT record as one text, to be freed.
static char *read_txt(const uint8_t *data, size_t len)
{
    uint8_t *joined = malloc(len + 1);
    size_t used = 0;
    if (joined == NULL) {
        return NULL;
    }
    for (size_t at = 0; at < len;) {
        size_t part = data[at++];
        part = part < len - at ? part : len - at;
        memcpy(joined + used, data + at, part);
        used += part;
        at += part;
    }
    char *text = payload_show(joined, used);
    free(joined);
    return text;
}

static void add_record(const message_t *message, uint16_t type, size_t at, size_t len, cJSON *values, char *name)
{
    const uint8_t *data = message->data + at;
    if (type == DNS_A && len == 4) {
        sprintf(name, "%u.%u.%u.%u", data[0], data[1], data[2], data[3]);
        add(values, name);
    } else if (type == DNS_AAAA && len == 16) {
        write_ipv6(data, name);
        add(values, name);
    } else if (type == DNS_NS && read_name(message, &at, name)) {
        add(values, name);
    } else if (type == DNS_MX && len > 2) {
        int used = sprintf(name, "%u ", read16(data));
        char *host = malloc(NAME_MAX_LEN);
        at += 2;
        if (host != NULL && read_name(message, &at, host)) {
            snprintf(name + used, NAME_MAX_LEN - used, "%s", host);
            add(values, name);
        }
        free(host);
    } else if (type == DNS_TXT) {
        char *text = read_txt(data, len);
        if (text != NULL) {
            add(values, text);
        }
        free(text);
    } else if (type == DNS_CAA && len > 2 && (size_t)data[1] + 2 <= len) {
        // flags, length of the tag, tag, value
        size_t tag = data[1];
        char *value = payload_show(data + 2 + tag, len - 2 - tag);
        if (value != NULL) {
            snprintf(name, NAME_MAX_LEN, "%u %.*s \"%s\"", data[0], (int)tag, (const char *)data + 2, value);
            add(values, name);
        }
        free(value);
    }
}

int dns_answer(const uint8_t *data, size_t len, uint16_t id, const char *name, uint16_t type, cJSON *values)
{
    message_t message = {data, len};
    if (len < HEADER_LEN || read16(data) != id || (data[2] & 0x80) == 0) {
        return DNS_INVALID;
    }
    if ((data[2] & 0x02) != 0) {
        return DNS_TRUNCATED;
    }
    int questions = read16(data + 4);
    int answers = read16(data + 6);
    size_t start = HEADER_LEN;
    for (int i = 0; i < questions; i++) {
        if (!read_name(&message, &start, NULL)) {
            return DNS_INVALID;
        }
        start += 4;
    }
    char *text = malloc(2 * NAME_MAX_LEN);
    if (text == NULL) {
        return DNS_INVALID;
    }
    char *alias = text + NAME_MAX_LEN;
    snprintf(alias, NAME_MAX_LEN, "%s", name);
    size_t alias_len = strlen(alias);
    if (alias_len > 0 && alias[alias_len - 1] == '.') {
        alias[alias_len - 1] = '\0';
    }
    bool valid = true;
    bool moved = true;
    // The aliases may come in any order: read them again until none leads further.
    for (int pass = 0; valid && moved && pass < (type == DNS_CNAME ? ALIASES_MAX : 1); pass++) {
        size_t at = start;
        moved = false;
        for (int i = 0; valid && i < answers; i++) {
            valid = read_name(&message, &at, text) && at + 10 <= len && at + 10 + read16(data + at + 8) <= len;
            if (!valid) {
                break;
            }
            uint16_t record_type = read16(data + at);
            size_t record_len = read16(data + at + 8);
            at += 10;
            if (type == DNS_CNAME) {
                size_t target = at;
                if (record_type == DNS_CNAME && strcasecmp(text, alias) == 0) {
                    valid = read_name(&message, &target, alias);
                    moved = true;
                }
            } else if (record_type == type) {
                add_record(&message, type, at, record_len, values, text);
            }
            at += record_len;
        }
    }
    if (valid && type == DNS_CNAME && answers > 0) {
        add(values, alias);
    }
    free(text);
    return valid ? data[3] & 0x0f : DNS_INVALID;
}
