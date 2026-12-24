#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Decodes what a check sends or expects: "text" (or no encoding), "escaped" (\r \n \t \0 \\ \xHH) or "hex".
// *out is to be freed. False when the text is not valid in that encoding.
bool payload_decode(const char *text, const char *encoding, uint8_t **out, size_t *len);

// What was received, as a text that JSON can hold: as it is when it is UTF-8, escaped otherwise. To be freed.
char *payload_show(const uint8_t *data, size_t len);

// Looks for a text in data that comes piece by piece.
typedef struct {
    const char *text;
    size_t len;
    size_t matched;
    uint16_t *fallback; // of the Knuth-Morris-Pratt algorithm
    bool found;
} search_t;

bool search_init(search_t *search, const char *text);
void search_feed(search_t *search, const char *data, size_t len);
void search_free(search_t *search);
