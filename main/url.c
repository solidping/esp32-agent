#include "url.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool url_split(const char *text, url_t *out)
{
    memset(out, 0, sizeof(*out));
    const char *separator = strstr(text, "://");
    if (separator == NULL || separator == text || separator - text >= (int)sizeof(out->scheme)) {
        return false;
    }
    for (const char *c = text; c < separator; c++) {
        out->scheme[c - text] = (char)tolower((unsigned char)*c);
    }
    const char *start = separator + 3;
    const char *end = start + strcspn(start, "/?#");
    out->path = end;
    for (const char *c = start; c < end; c++) {
        if (*c == '@') {
            out->has_user = true;
            start = c + 1;
        }
    }
    const char *colon = memchr(start, ':', end - start);
    if (colon != NULL) {
        char *port_end;
        long port = strtol(colon + 1, &port_end, 10);
        if (port_end != end || (colon + 1 < end && (port < 1 || port > 65535))) {
            return false; // an IPv6 address too
        }
        out->port = (int)port;
        end = colon;
    }
    if (end - start >= (int)sizeof(out->host)) {
        return false;
    }
    memcpy(out->host, start, end - start);
    return true;
}

char *url_follow(const char *base, const char *location)
{
    url_t url;
    if (url_split(location, &url)) {
        return strdup(location);
    }
    if (!url_split(base, &url)) {
        return NULL;
    }
    int keep;
    if (strncmp(location, "//", 2) == 0) {
        keep = (int)strlen(url.scheme) + 1;
    } else if (location[0] == '/') {
        keep = (int)(url.path - base);
    } else {
        keep = (int)(url.path - base) + (int)strcspn(url.path, "?#");
        while (location[0] != '?' && keep > url.path - base && base[keep - 1] != '/') {
            keep--;
        }
    }
    bool slash = keep == url.path - base && location[0] != '/';
    char *out;
    return asprintf(&out, "%.*s%s%s", keep, base, slash ? "/" : "", location) < 0 ? NULL : out;
}
