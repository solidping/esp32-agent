#pragma once

typedef enum {
    CONNECTION_OFFLINE, // no network, or the server does not answer
    CONNECTION_PENDING, // nobody typed the device code in SolidPing yet
    CONNECTION_REFUSED, // the agent was revoked, or the plan has no room for it
    CONNECTION_ONLINE,
} connection_state_t;

// Enrolls the board, then keeps it connected to SolidPing, in the background.
// Call it after identity_init and setup_init.
void connection_init(void);

connection_state_t connection_state(void);
