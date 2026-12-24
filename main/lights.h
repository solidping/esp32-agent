#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    LINK_NONE,   // no Wi-Fi yet
    LINK_WIFI,   // on the network, not accepted by a server yet
    LINK_SERVER, // connected to SolidPing
} link_t;

typedef enum {
    UPDATE_BLUE,
    UPDATE_CYAN,
    UPDATE_WHITE,
} update_light_t;

// What the RGB LED shows while an update is installed, in turn. The blue LED is lit on UPDATE_BLUE.
update_light_t lights_update(uint32_t now_ms);

// Whether the blue LED is lit, from how far the board got. Call it often, with a clock that never goes
// back. It blinks slowly on LINK_NONE, fast on LINK_WIFI, and is off on LINK_SERVER. Between two of them
// it flashes: once when something was lost, twice when the Wi-Fi is there, three times when the server is.
bool lights_blue(uint32_t now_ms, link_t link);

typedef enum {
    LIGHT_NONE,
    LIGHT_CHECKING, // bright white
    LIGHT_GOOD,     // bright green
    LIGHT_BAD,      // bright red
} check_light_t;

// What the RGB LED shows about the checks, from how many started, ended and ended badly since the start of
// the board: checking from the start of a check until its end, then for a moment how it ended. Both are shown
// long enough to be seen, however short the check. Same rules as lights_blue for the clock.
check_light_t lights_check(uint32_t now_ms, uint32_t started, uint32_t ended, uint32_t failed);
