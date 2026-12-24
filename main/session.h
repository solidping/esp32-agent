#pragma once

#include <stdbool.h>

#include "esp_transport.h"

// Works for the server on an open connection: asks for checks, runs them, sends their results. Returns when
// the connection is lost, or when may_run says no.
void session_run(esp_transport_handle_t socket, bool (*may_run)(void));
