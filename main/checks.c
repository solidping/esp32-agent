#include "checks.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/time.h>
#include <time.h>

#include "check.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

// TLS runs on these tasks.
#define STACK_SIZE 8192
// A connection takes up to 45 KB: more at once would leave too little for the rest.
#define TLS_AT_ONCE 2
// The server hands out a check up to 30 s before its time. The clock may be wrong: never wait longer.
#define WAIT_MAX_US (30LL * 1000 * 1000)
#define OUTPUT_MAX 16384

typedef enum {
    SLOT_FREE,
    SLOT_RUNNING, // or waiting for its time. Until it is done, the slot belongs to the worker.
    SLOT_DONE,
    SLOT_SENT,
} slot_state_t;

typedef struct {
    _Atomic slot_state_t state;
    uint32_t round;
    cJSON *job;
    check_result_t result;
    time_t started_at;
    int64_t sent_us;
} slot_t;

static const char *TAG = "checks";

static slot_t s_slots[CHECKS_AT_ONCE];
static QueueHandle_t s_queue;
static SemaphoreHandle_t s_tls;
static _Atomic uint32_t s_round; // changes with each connection
static _Atomic uint32_t s_started;
static _Atomic uint32_t s_ended;
static _Atomic uint32_t s_failed;

static const char *text_of(const cJSON *object, const char *name)
{
    const char *text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(object, name));
    return text != NULL ? text : "";
}

// How long until the time of a job, such as "2026-12-24T12:00:00.123456Z".
static int64_t time_left_us(const char *scheduled_at)
{
    struct tm utc = {0};
    const char *rest = strptime(scheduled_at, "%Y-%m-%dT%H:%M:%S", &utc);
    if (rest == NULL) {
        return 0;
    }
    double fraction = *rest == '.' ? strtod(rest, (char **)&rest) : 0;
    int offset = 0;
    if ((*rest == '+' || *rest == '-') && strlen(rest) >= 6) {
        offset = (atoi(rest + 1) * 60 + atoi(rest + 4)) * (*rest == '-' ? -60 : 60);
    }
    struct timeval now;
    gettimeofday(&now, NULL);
    // The board has no time zone: local time is UTC.
    int64_t left = (mktime(&utc) - offset - now.tv_sec) * 1000000LL + (int64_t)(fraction * 1000000) - now.tv_usec;
    return left < 0 ? 0 : left < WAIT_MAX_US ? left : WAIT_MAX_US;
}

static bool is_current(const slot_t *slot)
{
    return slot->round == s_round;
}

// False when the connection ended meanwhile.
static bool wait_for_time(const slot_t *slot)
{
    int64_t end = esp_timer_get_time() + time_left_us(text_of(slot->job, "scheduledAt"));
    int64_t left;
    while (is_current(slot) && (left = end - esp_timer_get_time()) > 0) {
        vTaskDelay(pdMS_TO_TICKS(left < 200000 ? left / 1000 : 200) + 1);
    }
    return is_current(slot);
}

static bool take_tls(const slot_t *slot)
{
    while (is_current(slot)) {
        if (xSemaphoreTake(s_tls, pdMS_TO_TICKS(200)) == pdTRUE) {
            return true;
        }
    }
    return false;
}

static void run_job(slot_t *slot)
{
    const cJSON *config = cJSON_GetObjectItemCaseSensitive(slot->job, "config");
    const char *type = text_of(slot->job, "type");
    if (!wait_for_time(slot)) {
        return;
    }
    bool tls = check_needs_tls(type, config);
    if (tls && !take_tls(slot)) {
        return;
    }
    s_started++;
    slot->started_at = time(NULL);
    check_result_t *result = &slot->result;
    result->metrics = cJSON_CreateObject();
    result->output = cJSON_CreateObject();
    if (cJSON_IsObject(cJSON_GetObjectItemCaseSensitive(slot->job, "tunnel")) ||
        cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(slot->job, "tunnelHops")) > 0) {
        check_fail(result, CHECK_ERROR, "this device does not support tunnels");
    } else if (text_of(slot->job, "configSealed")[0] != '\0') {
        // Encrypted for the agents that have a key for it, which this one does not.
        check_fail(result, CHECK_ERROR, "this device does not support checks with secrets");
    } else {
        check_run(type, config, result);
    }
    if (tls) {
        xSemaphoreGive(s_tls);
    }
    ESP_LOGI(TAG, "%s: status %d in %d ms, %u bytes of memory free (%u at least since the start)", type,
             result->status, (int)result->duration_ms, (unsigned)esp_get_free_heap_size(),
             (unsigned)esp_get_minimum_free_heap_size());
    if (result->status != CHECK_UP) {
        s_failed++;
    }
    s_ended++;
}

static void work(void *arg)
{
    slot_t *slot;
    while (true) {
        xQueueReceive(s_queue, &slot, portMAX_DELAY);
        run_job(slot);
        slot->state = SLOT_DONE;
    }
}

static void release(slot_t *slot)
{
    cJSON_Delete(slot->job);
    cJSON_Delete(slot->result.metrics);
    cJSON_Delete(slot->result.output);
    slot->job = NULL;
    slot->result = (check_result_t){0};
    slot->state = SLOT_FREE;
}

void checks_init(void)
{
    s_queue = xQueueCreate(CHECKS_AT_ONCE, sizeof(slot_t *));
    s_tls = xSemaphoreCreateCounting(TLS_AT_ONCE, TLS_AT_ONCE);
    for (int i = 0; i < CHECKS_AT_ONCE; i++) {
        xTaskCreate(work, "check", STACK_SIZE, NULL, 5, NULL);
    }
}

// Frees the slots of the previous connection, once their worker is done.
static void collect(void)
{
    for (int i = 0; i < CHECKS_AT_ONCE; i++) {
        slot_t *slot = &s_slots[i];
        slot_state_t state = slot->state;
        if ((state == SLOT_DONE || state == SLOT_SENT) && !is_current(slot)) {
            release(slot);
        }
    }
}

void checks_reset(void)
{
    s_round++;
    collect();
}

int checks_free_slots(void)
{
    int count = 0;
    collect();
    for (int i = 0; i < CHECKS_AT_ONCE; i++) {
        count += s_slots[i].state == SLOT_FREE;
    }
    return count;
}

bool checks_start(cJSON *job)
{
    for (int i = 0; i < CHECKS_AT_ONCE; i++) {
        slot_t *slot = &s_slots[i];
        if (slot->state == SLOT_FREE) {
            slot->job = job;
            slot->round = s_round;
            slot->state = SLOT_RUNNING;
            xQueueSend(s_queue, &slot, 0); // as long as there are slots
            return true;
        }
    }
    cJSON_Delete(job);
    return false;
}

static char *write_result(const slot_t *slot, int id)
{
    char started[sizeof("2026-12-24T12:00:00Z") + 40];
    struct tm utc;
    gmtime_r(&slot->started_at, &utc);
    strftime(started, sizeof(started), "%Y-%m-%dT%H:%M:%SZ", &utc);
    cJSON *message = cJSON_CreateObject();
    cJSON_AddStringToObject(message, "type", "result");
    char id_text[12];
    snprintf(id_text, sizeof(id_text), "%d", id);
    cJSON_AddStringToObject(message, "id", id_text);
    cJSON_AddStringToObject(message, "jobUid", text_of(slot->job, "uid"));
    cJSON_AddNumberToObject(message, "status", slot->result.status);
    add_number(message, "duration", slot->result.duration_ms);
    cJSON_AddStringToObject(message, "execStart", started);
    cJSON_AddItemReferenceToObject(message, "metrics", slot->result.metrics);
    cJSON_AddItemReferenceToObject(message, "output", slot->result.output);
    char *text = cJSON_PrintUnformatted(message);
    cJSON_Delete(message);
    return text;
}

char *checks_next_result(void)
{
    for (int i = 0; i < CHECKS_AT_ONCE; i++) {
        slot_t *slot = &s_slots[i];
        if (slot->state != SLOT_DONE || !is_current(slot)) {
            continue;
        }
        char *text = write_result(slot, i + 1);
        if (text != NULL && strlen(text) > OUTPUT_MAX) {
            free(text);
            cJSON_Delete(slot->result.output);
            slot->result.output = cJSON_CreateObject();
            cJSON_AddStringToObject(slot->result.output, "error", "the details are too long for this device");
            text = write_result(slot, i + 1);
        }
        if (text == NULL) {
            return NULL; // no memory now: later
        }
        slot->state = SLOT_SENT;
        slot->sent_us = esp_timer_get_time();
        return text;
    }
    return NULL;
}

bool checks_acknowledge(int id)
{
    if (id < 1 || id > CHECKS_AT_ONCE || s_slots[id - 1].state != SLOT_SENT) {
        return false;
    }
    release(&s_slots[id - 1]);
    return true;
}

int64_t checks_oldest_unanswered_us(void)
{
    int64_t now = esp_timer_get_time();
    int64_t oldest = 0;
    for (int i = 0; i < CHECKS_AT_ONCE; i++) {
        if (s_slots[i].state == SLOT_SENT && now - s_slots[i].sent_us > oldest) {
            oldest = now - s_slots[i].sent_us;
        }
    }
    return oldest;
}

checks_count_t checks_count(void)
{
    // `ended` first: a check is then never seen as ended before it started.
    checks_count_t count = {.ended = s_ended};
    count.failed = s_failed;
    count.started = s_started;
    return count;
}
