#pragma once

#include <stdbool.h>
#include <stdint.h>

// The addresses that the relay opens connections to: one per line, an address, a range or a name, with a port
// or without ("192.168.1.20:5432", "192.168.1.0/24", "nas.lan:22").

#define ALLOW_LIST_LINES 16
#define ALLOW_LIST_MAX 640 // characters

// Puts what was typed in the form that the functions below read: no space, no empty line, lower case. Returns 0,
// or the number of the first line that is not an address, or that is one too many.
int allow_list_normalize(char *list);

bool allow_list_has_name(const char *list, const char *host, int port);
// The first byte of the address is the highest of `ip`.
bool allow_list_has_address(const char *list, uint32_t ip, int port);

// Never opened, whatever the list holds: the board itself, broadcast, multicast and link-local addresses.
bool allow_list_refuses(uint32_t ip);
