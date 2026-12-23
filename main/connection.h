#pragma once

typedef enum {
    CONNECTION_OFFLINE, // no network, or the server does not answer
    CONNECTION_PENDING, // nobody typed the device code in SolidPing yet
    CONNECTION_NO_ROOM, // approved, but the plan has no room for another agent
    CONNECTION_REVOKED,
    CONNECTION_ONLINE,
} connection_state_t;

// Enrolls the board, then keeps it connected to SolidPing, in the background.
// Call it after identity_init and setup_init.
void connection_init(void);

connection_state_t connection_state(void);

// Asks the server again now, instead of waiting for the next try.
void connection_retry(void);

// What the server answered to the token of the setup code. When it refuses it, the board waits for the
// approval of its device code, as without a setup code.
typedef enum {
    TOKEN_UNKNOWN, // none was sent, or no answer yet
    TOKEN_ACCEPTED,
    TOKEN_REFUSED,
} token_answer_t;

token_answer_t connection_token_answer(void);
