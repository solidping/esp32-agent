#include "backoff.h"

#define FIRST_MS 5000
#define FIRST_PERIOD_MS (10LL * 60 * 1000)
#define MAX_MS (24 * 60 * 60 * 1000)

int backoff_refused_ms(int previous_ms, int64_t refused_for_ms)
{
    if (previous_ms == 0 || refused_for_ms < FIRST_PERIOD_MS) {
        return FIRST_MS;
    }
    return previous_ms < MAX_MS / 2 ? previous_ms * 2 : MAX_MS;
}
