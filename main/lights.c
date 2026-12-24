#include "lights.h"

#define SLOW_MS 1000
#define FAST_MS 150
#define FLASH_MS 200
#define PAUSE_MS 800 // dark, before and after the flashes: they must not mix with the blinking
#define CHECKING_MS 100
#define RESULT_MS 300
#define UPDATE_MS 500 // faster is a risk for people with photosensitive epilepsy

update_light_t lights_update(uint32_t now_ms)
{
    return now_ms / UPDATE_MS % 3;
}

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

check_light_t lights_check(uint32_t now_ms, uint32_t started, uint32_t ended, uint32_t failed)
{
    static check_light_t shown;
    static uint32_t until;
    static uint32_t seen_started;
    static uint32_t seen_ended;
    static uint32_t seen_failed;

    if (shown != LIGHT_NONE && now_ms < until) {
        return shown;
    }
    if (started != seen_started) {
        seen_started = started;
        shown = LIGHT_CHECKING;
        until = now_ms + CHECKING_MS;
    } else if (ended != seen_ended) {
        shown = failed != seen_failed ? LIGHT_BAD : LIGHT_GOOD;
        seen_ended = ended;
        seen_failed = failed;
        until = now_ms + RESULT_MS;
    } else {
        shown = started != ended ? LIGHT_CHECKING : LIGHT_NONE;
        until = now_ms;
    }
    return shown;
}
