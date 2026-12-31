#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MDNS_ANSWER_MAX 200

// Answers a multicast DNS query (RFC 6762) that asks for `name`, such as "solidping.local", with the address `ip`, in
// network order. Returns the length of the answer, or 0 when nothing is asked about this name.
//
// `legacy`: the query comes from a program that knows nothing of multicast DNS. It wants the answer of a DNS server,
// with its own question in it.
size_t mdns_answer(const uint8_t *query, size_t len, const char *name, uint32_t ip, bool legacy,
                   uint8_t out[MDNS_ANSWER_MAX]);
