#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "cJSON.h"

// The kinds of checks that this firmware runs, as JSON, for the server.
#define CHECK_TYPES "[\"dns\",\"http\",\"icmp\",\"tcp\"]"

// The numbers are SolidPing's.
typedef enum {
    CHECK_UP = 3,
    CHECK_DOWN = 4,
    CHECK_TIMEOUT = 5,
    CHECK_ERROR = 6, // the check itself could not run: says nothing about the target
} check_status_t;

typedef struct {
    check_status_t status;
    double duration_ms;
    cJSON *metrics;
    cJSON *output;
} check_result_t;

// Runs a check and waits for its end. `result` holds two empty objects to fill. The names in them are those
// of the checks of the server (server/internal/checkers in the solidping repository).
void check_run(const char *type, const cJSON *config, check_result_t *result);

// Whether the check opens a TLS connection, which takes much memory.
bool check_needs_tls(const char *type, const cJSON *config);

void check_icmp(const cJSON *config, check_result_t *result);
void check_tcp(const cJSON *config, check_result_t *result);
void check_http(const cJSON *config, check_result_t *result);
void check_dns(const cJSON *config, check_result_t *result);

// Sets the status and the message that explains it.
void check_fail(check_result_t *result, check_status_t status, const char *format, ...)
    __attribute__((format(printf, 3, 4)));

double elapsed_ms(int64_t since_us);

// Adds a number with 3 decimals at most.
void add_number(cJSON *object, const char *name, double value);
