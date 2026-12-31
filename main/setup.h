#pragma once

#include <stdbool.h>

#include "settings.h"

typedef enum {
    SETUP_IDLE,
    SETUP_JOINING,
    SETUP_CHECKING_SERVER,
    SETUP_DONE,
    SETUP_ERROR,
} setup_phase_t;

typedef struct {
    setup_phase_t phase;
    const char *error; // code, when phase is SETUP_ERROR
    char ssid[SSID_MAX + 1];
    char server_url[SERVER_URL_MAX + 1];
    char server_version[32];
} setup_status_t;

void setup_init(void);

// Opens the hotspot and its page. No effect when it is already open.
void setup_open(void);
// Closes both, then goes back to the saved network.
void setup_close(void);
bool setup_is_open(void);
// The board may talk to SolidPing: no setup is open, or it is done and the page only shows the result.
bool setup_lets_connect(void);

// Tries the settings in the background and saves them, with the addresses of the relay and the choices about
// updates, only if both the network and the server answer. Returns false while a previous try runs.
bool setup_try(const settings_t *settings, const relay_list_t relay_list, const update_options_t *updates);
bool setup_is_busy(void); // a try runs
void setup_get_status(setup_status_t *out);

// Asks for the end of the setup, from the page. setup_tick closes it a little later, once the
// answer has left.
void setup_finish(void);
void setup_touch(void); // the page is in use
void setup_tick(void);  // call it often, from the main loop
