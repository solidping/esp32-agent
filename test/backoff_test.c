// Runs on the computer: cc -Imain test/backoff_test.c main/backoff.c
#include "backoff.h"

#include <assert.h>
#include <stdio.h>

#define MINUTE 60000
#define DAY (24 * 60 * MINUTE)

int main(void)
{
    int64_t now = 0;
    int delay = 0;
    int calls = 0;
    for (; now < 10 * MINUTE; now += delay, calls++) {
        delay = backoff_refused_ms(delay, now);
        assert(delay == 5000);
    }
    assert(calls == 120);

    for (int previous = delay; delay < DAY; now += delay, calls++) {
        delay = backoff_refused_ms(previous, now);
        assert(delay == previous * 2 || delay == DAY);
        previous = delay;
    }
    assert(calls == 135);
    assert(backoff_refused_ms(DAY, now) == DAY);
    puts("backoff: ok");
}
