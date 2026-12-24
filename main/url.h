#pragma once

#include <stdbool.h>

typedef struct {
    char scheme[8]; // lower case
    char host[254]; // empty in "dns:///acme.com"
    int port;       // 0: none in the URL
    bool has_user;  // "user:password@" before the host
    const char *path; // the rest of the text, from the "/" or "?" after the host. May be empty.
} url_t;

bool url_split(const char *text, url_t *out);

// The address that a redirect from `base` leads to, to be freed. NULL when it is not usable.
char *url_follow(const char *base, const char *location);
