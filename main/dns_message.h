#pragma once

#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"

// The messages of a DNS client.

#define DNS_A 1
#define DNS_NS 2
#define DNS_CNAME 5
#define DNS_MX 15
#define DNS_TXT 16
#define DNS_AAAA 28
#define DNS_CAA 257

#define DNS_UDP_MAX 1232 // the largest answer asked for: more would travel in several fragments
#define DNS_QUESTION_MAX 290

// Writes a question and returns its length, 0 when the name is not valid.
size_t dns_question(uint8_t *out, uint16_t id, const char *name, uint16_t type);

#define DNS_NO_ERROR 0
#define DNS_SERVER_FAILURE 2
#define DNS_NO_SUCH_NAME 3
#define DNS_REFUSED 5
#define DNS_INVALID (-1) // not an answer to this question
#define DNS_TRUNCATED (-2)

// Reads an answer. Returns the code in it, or one of the above, and adds the records of this type to `values`,
// each as a text. DNS_CNAME instead adds the name at the end of the chain of aliases that starts at `name`,
// from the answer to a question about an address.
int dns_answer(const uint8_t *message, size_t len, uint16_t id, const char *name, uint16_t type, cJSON *values);
