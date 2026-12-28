#include "allow_list.h"

#include <ctype.h>
#include <stddef.h>
#include <string.h>
#include <strings.h>

// 10.0.0.0/8 is the largest private network. A wider range would be a mistake, or the whole internet.
#define PREFIX_MIN 8
#define NAME_MAX_LEN 253

typedef struct {
    const char *name; // NULL for an address or a range
    size_t name_len;
    uint32_t ip;
    uint32_t mask;
    int port; // 0: every port
} rule_t;

// Reads a number of at most `max` that starts at *text, and moves *text after it.
static bool read_number(const char **text, const char *end, uint32_t max, uint32_t *out)
{
    const char *start = *text;
    uint32_t value = 0;
    while (*text < end && isdigit((unsigned char)**text) && value <= max) {
        value = value * 10 + (*(*text)++ - '0');
    }
    *out = value;
    return *text > start && value <= max;
}

static bool read_address(const char **text, const char *end, uint32_t *ip)
{
    *ip = 0;
    for (int i = 0; i < 4; i++) {
        uint32_t byte;
        if ((i > 0 && (*text == end || *(*text)++ != '.')) || !read_number(text, end, 255, &byte)) {
            return false;
        }
        *ip = *ip << 8 | byte;
    }
    return true;
}

static bool is_name(const char *text, const char *end)
{
    bool has_letter = false;
    if (text == end || end - text > NAME_MAX_LEN || !isalnum((unsigned char)*text)) {
        return false;
    }
    for (; text < end; text++) {
        has_letter |= isalpha((unsigned char)*text) != 0;
        if (!isalnum((unsigned char)*text) && *text != '-' && *text != '_' && *text != '.') {
            return false;
        }
    }
    return has_letter; // or it is a mistyped address
}

static bool parse(const char *line, const char *end, rule_t *out)
{
    const char *colon = memchr(line, ':', end - line);
    uint32_t number = 0;
    *out = (rule_t){.mask = UINT32_MAX};
    if (colon != NULL) {
        const char *port = colon + 1;
        if (!read_number(&port, end, 65535, &number) || port != end || number == 0) {
            return false;
        }
        out->port = (int)number;
        end = colon;
    }
    const char *rest = line;
    if (!read_address(&rest, end, &out->ip) || (rest != end && *rest != '/')) {
        out->name = line;
        out->name_len = end - line;
        return is_name(line, end);
    }
    if (rest != end) {
        rest++;
        if (!read_number(&rest, end, 32, &number) || rest != end || number < PREFIX_MIN) {
            return false;
        }
        out->mask <<= 32 - number;
    }
    return !allow_list_refuses(out->ip & out->mask);
}

// Moves *list after its first line, and returns the end of that line.
static const char *next_line(const char **list)
{
    const char *end = *list + strcspn(*list, "\n");
    *list = *end == '\0' ? end : end + 1;
    return end;
}

int allow_list_normalize(char *list)
{
    // Written over what was already read: it never gets longer.
    const char *from = list;
    char *to = list;
    int kept = 0;
    for (int line = 1; *from != '\0'; line++) {
        const char *c = from;
        const char *line_end = next_line(&from);
        char *start = kept > 0 ? to + 1 : to;
        char *end = start;
        for (; c < line_end; c++) {
            if (!isspace((unsigned char)*c)) {
                *end++ = (char)tolower((unsigned char)*c);
            }
        }
        rule_t rule;
        if (end == start) {
            continue;
        }
        if (kept == ALLOW_LIST_LINES || !parse(start, end, &rule)) {
            return line;
        }
        if (kept++ > 0) {
            *to = '\n';
        }
        to = end;
    }
    *to = '\0';
    return 0;
}

bool allow_list_has_name(const char *list, const char *host, int port)
{
    while (*list != '\0') {
        const char *line = list;
        rule_t rule;
        if (parse(line, next_line(&list), &rule) && rule.name != NULL && (rule.port == 0 || rule.port == port) &&
            strlen(host) == rule.name_len && strncasecmp(host, rule.name, rule.name_len) == 0) {
            return true;
        }
    }
    return false;
}

bool allow_list_has_address(const char *list, uint32_t ip, int port)
{
    while (*list != '\0') {
        const char *line = list;
        rule_t rule;
        if (parse(line, next_line(&list), &rule) && rule.name == NULL && (rule.port == 0 || rule.port == port) &&
            (ip & rule.mask) == (rule.ip & rule.mask)) {
            return true;
        }
    }
    return false;
}

bool allow_list_refuses(uint32_t ip)
{
    uint32_t first = ip >> 24;
    return first == 0 || first == 127 || first >= 224 || ip >> 16 == (169 << 8 | 254);
}
