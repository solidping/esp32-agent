#pragma once

#include <stdbool.h>
#include <stddef.h>

// Checks that url (SERVER_URL_MAX + 1 bytes) is a SolidPing server, and copies its version. When the
// server redirects to another address, url becomes that address.
bool server_check(char *url, char *version, size_t version_size);
