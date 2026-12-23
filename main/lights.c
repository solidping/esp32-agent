#include "lights.h"

#define SLOW_MS 1000
#define FAST_MS 150
#define FLASH_MS 200
#define PAUSE_MS 800 // dark, before and after the flashes: they must not mix with the blinking

bool lights_blue(uint32_t now_ms, link_t link)
{
    static link_t shown;
    static uint32_t flashes; // 0: none under way
    static uint32_t started;

    // A change during the flashes is shown after them, and only the last one.
    if (flashes == 0 && link != shown) {
        flashes = link < shown ? 1 : link == LINK_WIFI ? 2 : 3;
        shown = link;
        started = now_ms;
    }
    if (flashes > 0) {
        uint32_t elapsed = now_ms - started;
        uint32_t end = PAUSE_MS + flashes * 2 * FLASH_MS;
        if (elapsed < PAUSE_MS) {
            return false;
        }
        if (elapsed < end) {
            return (elapsed - PAUSE_MS) / FLASH_MS % 2 == 0;
        }
        if (elapsed < end + PAUSE_MS) {
            return false;
        }
        flashes = 0;
    }
    switch (shown) {
    case LINK_SERVER:
        return false;
    case LINK_WIFI:
        return now_ms / FAST_MS % 2;
    default:
        return now_ms / SLOW_MS % 2;
    }
}
