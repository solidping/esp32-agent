#include "mdns_message.h"

#include <string.h>
#include <strings.h>

#define HEADER_LEN 12
#define NAME_LEN_MAX 64
#define TYPE_A 1
#define TYPE_NSEC 47
#define TYPE_ANY 255
#define CLASS_IN 1
#define UNIQUE 0x8000 // of a class: nobody else answers for this name
#define TTL_S 60
#define LEGACY_TTL_S 10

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

static uint8_t *write_name(uint8_t *out, const char *name)
{
    while (*name != '\0') {
        size_t len = strcspn(name, ".");
        *out++ = (uint8_t)len;
        memcpy(out, name, len);
        out += len;
        name += len;
        name += *name == '.';
    }
    *out++ = 0;
    return out;
}

// Whether the name at *offset, which goes past it, is `name`. False too when the message ends before: *offset is then
// its end.
static bool skip_name(const uint8_t *message, size_t len, size_t *offset, const char *name)
{
    size_t at = *offset;
    bool jumped = false;
    bool same = true;
    for (int parts = 0; parts < 128 && at < len; parts++) { // a pointer may lead back to itself
        size_t part = message[at++];
        if (part >= 0xc0 && at < len) {
            if (!jumped) {
                *offset = at + 1;
            }
            jumped = true;
            at = (part & 0x3f) << 8 | message[at];
            continue;
        }
        if (part > 63 || part > len - at) {
            break;
        }
        if (part == 0) {
            if (!jumped) {
                *offset = at;
            }
            return same && *name == '\0';
        }
        if (same && strcspn(name, ".") == part && strncasecmp(name, (const char *)message + at, part) == 0) {
            name += part;
            name += *name == '.';
        } else {
            same = false;
        }
        at += part;
    }
    *offset = len;
    return false;
}

static uint8_t *write_record_start(uint8_t *out, uint16_t type, bool legacy, uint16_t data_len)
{
    out = write16(out, 0xc000 | HEADER_LEN); // the name at the start of the message
    out = write16(out, type);
    out = write16(out, legacy ? CLASS_IN : CLASS_IN | UNIQUE);
    out = write16(out, 0);
    out = write16(out, legacy ? LEGACY_TTL_S : TTL_S);
    return write16(out, data_len);
}

size_t mdns_answer(const uint8_t *query, size_t len, const char *name, uint32_t ip, bool legacy,
                   uint8_t out[MDNS_ANSWER_MAX])
{
    // A standard query, not an answer.
    if (len < HEADER_LEN || (query[2] & 0xf8) != 0 || strlen(name) > NAME_LEN_MAX) {
        return 0;
    }
    size_t offset = HEADER_LEN;
    uint16_t type = 0;
    bool asked = false;
    for (int left = read16(query + 4); left > 0 && !asked; left--) {
        bool same = skip_name(query, len, &offset, name);
        if (len - offset < 4) {
            return 0;
        }
        type = read16(query + offset);
        uint16_t class = read16(query + offset + 2) & ~UNIQUE; // here, this bit asks for a direct answer
        offset += 4;
        asked = same && (class == CLASS_IN || class == TYPE_ANY);
    }
    if (!asked) {
        return 0;
    }
    bool has_address = legacy ? type == TYPE_A || type == TYPE_ANY : true;

    uint8_t *next = write16(out, legacy ? read16(query) : 0);
    next = write16(next, 0x8400); // answer, authoritative
    next = write16(next, legacy);
    next = write16(next, legacy ? has_address : 2);
    next = write16(next, 0);
    next = write16(next, 0);
    next = write_name(next, name);
    if (legacy) {
        next = write16(next, type);
        next = write16(next, CLASS_IN);
        if (!has_address) {
            return next - out;
        }
    } else {
        // The first record holds the name itself, which the others point to.
        next = write16(next, TYPE_A);
        next = write16(next, CLASS_IN | UNIQUE);
        next = write16(next, 0);
        next = write16(next, TTL_S);
        next = write16(next, sizeof(ip));
        memcpy(next, &ip, sizeof(ip));
        next += sizeof(ip);
        // "This name has an A record and nothing else": without it, a phone waits for an IPv6 address.
        next = write_record_start(next, TYPE_NSEC, false, 5);
        next = write16(next, 0xc000 | HEADER_LEN);
        *next++ = 0; // the types from 0 to 255, in one byte: 1 is the second bit
        *next++ = 1;
        *next++ = 0x80 >> TYPE_A;
        return next - out;
    }
    next = write_record_start(next, TYPE_A, true, sizeof(ip));
    memcpy(next, &ip, sizeof(ip));
    return next + sizeof(ip) - out;
}
