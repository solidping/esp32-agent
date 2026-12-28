#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "esp_transport.h"

// Opens connections for the checks that run on the server, and moves their bytes: this board then reaches what
// its own checks do not know how to talk to. Everything here is for the task of the connection only.

#define RELAY_STREAMS 6

void relay_init(void);

// Reads the addresses that the relay may reach, which only the setup page changes. Returns what the server is told
// of the relay, a JSON object to be freed, or NULL without any address: the relay is then off.
char *relay_configure(void);

// Starts without any stream, on a new connection to the server.
void relay_start(esp_transport_handle_t server);
void relay_stop(void);

// Takes a binary message of the server. False when it does not follow the protocol.
bool relay_receive(const uint8_t *message, size_t len);

// Moves what can be moved, after waiting for something to do, the server's messages included. False when the
// connection to the server is lost.
bool relay_run(int wait_ms);
