#pragma once

#include <stdbool.h>

// Looks for a new firmware a few minutes after the start, then every day, and installs it. A new firmware
// that cannot look for updates itself within CONFIG_AGENT_UPDATE_CONFIRM_S, or that restarts before it did,
// is given up: the board goes back to the previous one.
// Call it after identity_init and setup_init.
void update_init(void);

// Looks now, even when the user turned the automatic updates off.
void update_request(void);

// A new firmware is being downloaded: the board restarts at the end.
bool update_is_installing(void);
