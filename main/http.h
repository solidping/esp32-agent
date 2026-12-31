#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "settings.h"

typedef struct {
    int status;
    char body[1024];                    // cut when longer
    char location[SERVER_URL_MAX + 32]; // of the last redirect, empty without one
} http_answer_t;

// GET, following redirects. False when nothing answers.
// Every answer also sets the board's clock from its Date header: signed requests carry the time.
bool http_get(const char *url, http_answer_t *answer);

// POST of a JSON body. Follows no redirect.
bool http_post(const char *url, const char *body, http_answer_t *answer);

// POST of a JSON body to server_url + path, signed with the board's key. Follows no redirect.
bool http_post_signed(const char *server_url, const char *path, const char *body, http_answer_t *answer);

// Copies a text field of a JSON object. False when it is absent, empty, too long or has an escape.
bool json_text(const char *json, const char *name, char *out, size_t size);
