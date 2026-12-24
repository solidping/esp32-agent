#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "cJSON.h"

// The configuration of a check, as SolidPing sends it. A name matches in both of its spellings:
// "expectedStatus" also reads "expected_status".
const cJSON *config_get(const cJSON *config, const char *name);

const char *config_text(const cJSON *config, const char *name, const char *fallback);
double config_number(const cJSON *config, const char *name, double fallback);
bool config_flag(const cJSON *config, const char *name, bool fallback);

// A Go duration ("1m30s", "500ms"), in milliseconds.
int config_duration_ms(const cJSON *config, const char *name, int fallback);

// True when every option of the configuration is in `known`, names separated by spaces. Otherwise writes the
// name of an option that is not: a check that this firmware does not fully understand must not run.
bool config_is_known(const cJSON *config, const char *known, char *unknown, size_t size);
