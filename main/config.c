#include "config.h"

#include <ctype.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

// Compares a key with a name that ends at a space or at the end of the text.
static bool same_name(const char *key, const char *name)
{
    while (true) {
        while (*key == '_') {
            key++;
        }
        while (*name == '_') {
            name++;
        }
        bool end = *name == '\0' || *name == ' ';
        if (*key == '\0' || end) {
            return *key == '\0' && end;
        }
        if (tolower((unsigned char)*key++) != tolower((unsigned char)*name++)) {
            return false;
        }
    }
}

const cJSON *config_get(const cJSON *config, const char *name)
{
    const cJSON *item;
    cJSON_ArrayForEach(item, config) {
        if (item->string != NULL && same_name(item->string, name) && !cJSON_IsNull(item)) {
            return item;
        }
    }
    return NULL;
}

const char *config_text(const cJSON *config, const char *name, const char *fallback)
{
    const char *text = cJSON_GetStringValue(config_get(config, name));
    return text != NULL && text[0] != '\0' ? text : fallback;
}

double config_number(const cJSON *config, const char *name, double fallback)
{
    const cJSON *item = config_get(config, name);
    return cJSON_IsNumber(item) ? item->valuedouble : fallback;
}

bool config_flag(const cJSON *config, const char *name, bool fallback)
{
    const cJSON *item = config_get(config, name);
    return cJSON_IsBool(item) ? cJSON_IsTrue(item) : fallback;
}

int config_duration_ms(const cJSON *config, const char *name, int fallback)
{
    static const struct {
        const char *name;
        double ms;
    } units[] = {{"ms", 1}, {"us", 0.001}, {"ns", 0.000001}, {"h", 3600000}, {"m", 60000}, {"s", 1000}};

    const char *text = config_text(config, name, "");
    double total = 0;
    if (text[0] == '\0') {
        return fallback;
    }
    while (*text != '\0') {
        char *end;
        double value = strtod(text, &end);
        size_t i = 0;
        while (i < sizeof(units) / sizeof(units[0]) && strncmp(end, units[i].name, strlen(units[i].name)) != 0) {
            i++;
        }
        if (end == text || i == sizeof(units) / sizeof(units[0])) {
            return fallback;
        }
        total += value * units[i].ms;
        text = end + strlen(units[i].name);
    }
    return total > 0 && total < INT_MAX ? (int)total : fallback;
}

// An option that is off, or that holds nothing, asks for nothing.
static bool is_empty(const cJSON *item)
{
    return cJSON_IsNull(item) || cJSON_IsFalse(item) || (cJSON_IsString(item) && item->valuestring[0] == '\0') ||
           ((cJSON_IsArray(item) || cJSON_IsObject(item)) && item->child == NULL);
}

bool config_is_known(const cJSON *config, const char *known, char *unknown, size_t size)
{
    const cJSON *item;
    cJSON_ArrayForEach(item, config) {
        const char *name = known;
        while (name != NULL && !same_name(item->string, name)) {
            name = strchr(name, ' ');
            name = name != NULL ? name + 1 : NULL;
        }
        if (name == NULL && !is_empty(item)) {
            strlcpy(unknown, item->string, size);
            return false;
        }
    }
    return true;
}
