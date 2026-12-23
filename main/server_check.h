#pragma once

#include <stdbool.h>
#include <stddef.h>

// Checks that url is a SolidPing server, and copies its version.
bool server_check(const char *url, char *version, size_t version_size);
