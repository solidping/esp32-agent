#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "cJSON.h"

// Runs the checks that the server hands out, several at a time.

#define CHECKS_AT_ONCE 4

void checks_init(void);

// All of these are for the task of the connection only.

// Forgets the checks of the previous connection: the server gives them to an agent again. Their results,
// which may say more about the board's network than about the targets, are dropped.
void checks_reset(void);
int checks_free_slots(void);
// Takes a job of the server, which becomes this module's to free. False when there is no room for it.
bool checks_start(cJSON *job);
// The message with the next result to send, to be freed, or NULL.
char *checks_next_result(void);
// The server has received the result with this id. False when none was sent with it.
bool checks_acknowledge(int id);
// How long the oldest result has been without an answer.
int64_t checks_oldest_unanswered_us(void);

// How many checks started, ended, and ended badly since the start of the board, for the light.
typedef struct {
    uint32_t started;
    uint32_t ended;
    uint32_t failed;
} checks_count_t;

checks_count_t checks_count(void);
