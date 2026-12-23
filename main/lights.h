#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    LINK_NONE,   // no Wi-Fi yet
    LINK_WIFI,   // on the network, not accepted by a server yet
    LINK_SERVER, // connected to SolidPing
} link_t;

// Whether the blue LED is lit, from how far the board got. Call it often, with a clock that never goes
// back. It blinks slowly on LINK_NONE, fast on LINK_WIFI, and is off on LINK_SERVER. Between two of them
// it flashes: once when something was lost, twice when the Wi-Fi is there, three times when the server is.
bool lights_blue(uint32_t now_ms, link_t link);
