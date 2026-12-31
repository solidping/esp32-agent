#pragma once

#include <stdbool.h>

// Looks for a new firmware a few minutes after the start, then every day, and installs it. A new firmware
// that cannot look for updates itself within CONFIG_AGENT_UPDATE_CONFIRM_S, or that restarts within
// CONFIG_AGENT_UPDATE_KEEP_S, goes back to the previous one, which tries it once more, then gives it up.
// Call it after identity_init and setup_init.
void update_init(void);

// Looks now, even when the user turned the automatic updates off.
void update_request(void);

// A new firmware is being downloaded: the board restarts at the end.
bool update_is_installing(void);

// The running firmware is new: a restart now would go back to the previous one.
bool update_is_on_trial(void);

// How many times this board installed a version: more than once when it went back in between.
int update_tries(const char *version);

// The newer version that this board gave up, or an empty text.
void update_given_up(char out[32]);
