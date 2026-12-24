// Runs on the computer: cc -Imain test/lights_test.c main/lights.c
#include "lights.h"

#include <assert.h>
#include <stdio.h>

#define TICK_MS 50

static uint32_t s_now;

// How many times the LED turns on.
static int count(link_t link, uint32_t duration_ms)
{
    int flashes = 0;
    bool before = false;
    for (uint32_t end = s_now + duration_ms; s_now < end; s_now += TICK_MS) {
        bool on = lights_blue(s_now, link);
        flashes += on && !before;
        before = on;
    }
    return flashes;
}

int main(void)
{
    assert(count(LINK_NONE, 10000) == 5); // slow

    assert(count(LINK_WIFI, 2400) == 2); // joined
    int fast = count(LINK_WIFI, 3000);
    assert(fast >= 10 && fast <= 11);

    assert(count(LINK_SERVER, 2800) == 3); // connected
    assert(count(LINK_SERVER, 60000) == 0); // then nothing moves

    assert(count(LINK_WIFI, 2000) == 1); // the server is gone
    assert(count(LINK_SERVER, 2800) == 3);
    assert(count(LINK_NONE, 2000) == 1); // the Wi-Fi is gone
    count(LINK_NONE, 2000);

    // Both come back at once: the end of the first flashes, then the others.
    assert(count(LINK_WIFI, 500) == 0);
    assert(count(LINK_SERVER, 1900) == 2);
    assert(count(LINK_SERVER, 2800) == 3);

    // A loss too short to be shown is not.
    assert(count(LINK_SERVER, 1000) == 0);

    // A quick check: white, then green for a moment.
    uint32_t now = s_now;
    assert(lights_check(now, 0, 0, 0) == LIGHT_NONE);
    assert(lights_check(now + 50, 1, 1, 0) == LIGHT_CHECKING);
    assert(lights_check(now + 100, 1, 1, 0) == LIGHT_CHECKING);
    assert(lights_check(now + 150, 1, 1, 0) == LIGHT_GOOD);
    assert(lights_check(now + 400, 1, 1, 0) == LIGHT_GOOD);
    assert(lights_check(now + 450, 1, 1, 0) == LIGHT_NONE);
    // A long one that ends badly, while another runs.
    assert(lights_check(now + 500, 3, 1, 0) == LIGHT_CHECKING);
    assert(lights_check(now + 9000, 3, 1, 0) == LIGHT_CHECKING);
    assert(lights_check(now + 9050, 3, 2, 1) == LIGHT_BAD);
    assert(lights_check(now + 9350, 3, 2, 1) == LIGHT_CHECKING);
    assert(lights_check(now + 9400, 3, 3, 1) == LIGHT_GOOD);
    assert(lights_check(now + 9700, 3, 3, 1) == LIGHT_NONE);

    // An update: three colours, half a second each, again and again.
    for (uint32_t ms = 0; ms < 9000; ms += TICK_MS) {
        assert(lights_update(ms) == (update_light_t)(ms / 500 % 3));
    }
    assert(lights_update(0) == UPDATE_BLUE && lights_update(500) == UPDATE_CYAN && lights_update(1499) == UPDATE_WHITE);
    puts("lights: ok");
}
