#pragma once

#include <stdbool.h>

// Before anything that may confirm a new firmware (update_init).
void start_init(void);

// Why the board started: a startReason of the protocol, see session.c.
const char *start_reason(void);

bool start_was_crash(void); // or a watchdog
