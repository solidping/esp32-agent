#include "payload.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int hex_value(const char *text)
{
    if (!isxdigit((unsigned char)text[0]) || !isxdigit((unsigned char)text[1])) {
        return -1;
    }
    char digits[3] = {text[0], text[1], '\0'};
    return (int)strtol(digits, NULL, 16);
}

static bool decode_escaped(const char *text, uint8_t *out, size_t *len)
{
    static const char names[] = "rnt0\\";
    static const char values[] = "\r\n\t\0\\";
    for (; *text != '\0'; text++) {
        if (*text != '\\') {
            out[(*len)++] = (uint8_t)*text;
            continue;
        }
        text++;
        const char *name = *text != '\0' ? strchr(names, *text) : NULL;
        if (name != NULL) {
            out[(*len)++] = (uint8_t)values[name - names];
            continue;
        }
        int value = *text == 'x' ? hex_value(text + 1) : -1;
        if (value < 0) {
            return false;
        }
        out[(*len)++] = (uint8_t)value;
        text += 2;
    }
    return true;
}

static bool decode_hex(const char *text, uint8_t *out, size_t *len)
{
    char pair[2];
    int digits = 0;
    for (; *text != '\0'; text++) {
        if (isspace((unsigned char)*text)) {
            continue;
        }
        pair[digits++] = *text;
        if (digits == 2) {
            int value = hex_value(pair);
            if (value < 0) {
                return false;
            }
            out[(*len)++] = (uint8_t)value;
            digits = 0;
        }
    }
    return digits == 0;
}

bool payload_decode(const char *text, const char *encoding, uint8_t **out, size_t *len)
{
    *len = 0;
    *out = malloc(strlen(text) + 1);
    if (*out == NULL) {
        return false;
    }
    bool ok = false;
    if (encoding[0] == '\0' || strcmp(encoding, "text") == 0) {
        *len = strlen(text);
        memcpy(*out, text, *len);
        ok = true;
    } else if (strcmp(encoding, "escaped") == 0) {
        ok = decode_escaped(text, *out, len);
    } else if (strcmp(encoding, "hex") == 0) {
        ok = decode_hex(text, *out, len);
    }
    if (!ok) {
        free(*out);
        *out = NULL;
    }
    return ok;
}

// The length of the UTF-8 character at the start of data, 0 when there is none. A zero byte is not a
// character here: it ends the texts of this program.
static size_t character(const uint8_t *data, size_t len)
{
    size_t size = data[0] < 0x80 ? 1 : data[0] < 0xc2 ? 0 : data[0] < 0xe0 ? 2 : data[0] < 0xf0 ? 3 : data[0] < 0xf5 ? 4 : 0;
    if (data[0] == 0 || size > len) {
        return 0;
    }
    for (size_t i = 1; i < size; i++) {
        if ((data[i] & 0xc0) != 0x80) {
            return 0;
        }
    }
    bool invalid = (data[0] == 0xe0 && data[1] < 0xa0) || (data[0] == 0xed && data[1] > 0x9f) ||
                   (data[0] == 0xf0 && data[1] < 0x90) || (data[0] == 0xf4 && data[1] > 0x8f);
    return invalid ? 0 : size;
}

char *payload_show(const uint8_t *data, size_t len)
{
    char *out = malloc(4 * len + 1);
    if (out == NULL) {
        return NULL;
    }
    size_t valid = 0;
    for (size_t size; valid < len && (size = character(data + valid, len - valid)) > 0;) {
        valid += size;
    }
    if (valid == len) {
        memcpy(out, data, len);
        out[len] = '\0';
        return out;
    }
    char *end = out;
    *end = '\0';
    for (size_t i = 0; i < len; i++) {
        const char *simple = data[i] == '\\' ? "\\\\" : data[i] == '\r' ? "\\r" : data[i] == '\n' ? "\\n"
                                                    : data[i] == '\t'   ? "\\t"
                                                                        : NULL;
        if (simple != NULL) {
            end += sprintf(end, "%s", simple);
        } else {
            end += sprintf(end, data[i] >= 0x20 && data[i] <= 0x7e ? "%c" : "\\x%02x", data[i]);
        }
    }
    return out;
}

bool search_init(search_t *search, const char *text)
{
    *search = (search_t){.text = text, .len = strlen(text), .found = text[0] == '\0'};
    if (search->found) {
        return true;
    }
    if (search->len > UINT16_MAX || (search->fallback = calloc(search->len, sizeof(uint16_t))) == NULL) {
        return false;
    }
    for (size_t i = 1, matched = 0; i < search->len; i++) {
        while (matched > 0 && text[i] != text[matched]) {
            matched = search->fallback[matched - 1];
        }
        matched += text[i] == text[matched];
        search->fallback[i] = (uint16_t)matched;
    }
    return true;
}

void search_feed(search_t *search, const char *data, size_t len)
{
    for (size_t i = 0; i < len && !search->found; i++) {
        while (search->matched > 0 && data[i] != search->text[search->matched]) {
            search->matched = search->fallback[search->matched - 1];
        }
        search->matched += data[i] == search->text[search->matched];
        search->found = search->matched == search->len;
    }
}

void search_free(search_t *search)
{
    free(search->fallback);
    search->fallback = NULL;
}
