#pragma once

#include <stdint.h>

// How long to wait before asking a server that refuses this board again: not approved yet, revoked, or
// no room in the plan. Every 5 seconds for 10 minutes, somebody is probably approving it. Then twice as
// long each time, up to a day. previous_ms is the last value returned, 0 at the first refusal.
int backoff_refused_ms(int previous_ms, int64_t refused_for_ms);
