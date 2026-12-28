#include "session.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "checks.h"
#include "esp_log.h"
#include "esp_timer.h"
#include "esp_transport_ws.h"
#include "relay.h"

// The protocol: web/docs/docs/internal/agent-websocket-protocol.md in the solidping repository.

#define POLL_MS 100
#define TIMEOUT_MS 10000
#define MESSAGE_MAX 32768
#define CLAIM_ID "claim"

#define SECOND_US 1000000LL
// The server sends a ping every 25 s.
#define SILENCE_US (80 * SECOND_US)
#define ANSWER_US (30 * SECOND_US)
#define CLAIM_MIN_US (SECOND_US / 2)
#define CLAIM_MAX_US (60 * SECOND_US)
#define CLAIM_REFUSED_US (10 * SECOND_US)

static const char *TAG = "session";

typedef struct {
    esp_transport_handle_t socket;
    char *message; // what was received of the current one
    size_t message_len;
    int frame_len; // how much of the current frame was read
    bool binary;   // the current message is for the relay
    int64_t claimed_us; // 0: no claim waits for its answer
    int claimed_jobs;
    int64_t last_claim_us;
    int64_t next_claim_us;
} session_t;

static bool send_text(session_t *session, const char *text)
{
    int len = (int)strlen(text);
    return esp_transport_ws_send_raw(session->socket, WS_TRANSPORT_OPCODES_TEXT | WS_TRANSPORT_OPCODES_FIN, text, len,
                                     TIMEOUT_MS) == len;
}

// Asks for as many checks as there is room for, when it is time to.
static bool claim(session_t *session)
{
    int64_t now = esp_timer_get_time();
    int slots = checks_free_slots();
    if (session->claimed_us != 0 || slots == 0 || now < session->next_claim_us ||
        now < session->last_claim_us + CLAIM_MIN_US) {
        return true;
    }
    char text[64];
    snprintf(text, sizeof(text), "{\"type\":\"claim\",\"id\":\"" CLAIM_ID "\",\"maxJobs\":%d}", slots);
    session->claimed_us = session->last_claim_us = now;
    session->claimed_jobs = slots;
    return send_text(session, text);
}

static void take_jobs(session_t *session, cJSON *message)
{
    cJSON *jobs = cJSON_GetObjectItemCaseSensitive(message, "jobs");
    int count = 0;
    cJSON *job;
    while ((job = cJSON_DetachItemFromArray(jobs, 0)) != NULL) {
        count += checks_start(job);
    }
    double retry_ms = cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(message, "retryInMs"));
    int64_t delay = retry_ms > 0 && retry_ms * 1000 < CLAIM_MAX_US ? (int64_t)(retry_ms * 1000) : CLAIM_MAX_US;
    session->next_claim_us = esp_timer_get_time() + (count >= session->claimed_jobs ? 0 : delay);
    session->claimed_us = 0;
}

static const char *text_of(const cJSON *message, const char *name)
{
    const char *text = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(message, name));
    return text != NULL ? text : "";
}

static void handle_text(session_t *session, const char *text, size_t len)
{
    cJSON *message = cJSON_ParseWithLength(text, len);
    const char *type = text_of(message, "type");
    const char *id = text_of(message, "id");
    if (strcmp(type, "jobs") == 0) {
        take_jobs(session, message);
    } else if (strcmp(type, "jobs-available") == 0) {
        session->next_claim_us = 0;
    } else if (strcmp(type, "ack") == 0) {
        if (checks_acknowledge(atoi(id))) {
            session->next_claim_us = 0;
        }
    } else if (strcmp(type, "error") == 0) {
        ESP_LOGW(TAG, "the server refused %s: %s %s", id, text_of(message, "code"), text_of(message, "title"));
        if (strcmp(id, CLAIM_ID) == 0) {
            session->claimed_us = 0;
            session->next_claim_us = esp_timer_get_time() + CLAIM_REFUSED_US;
        } else {
            checks_acknowledge(atoi(id)); // sending it again would not help
        }
    }
    // The other types are for features that this firmware does not have.
    cJSON_Delete(message);
}

static bool handle(session_t *session)
{
    if (!session->binary) {
        handle_text(session, session->message, session->message_len);
        return true;
    }
    if (!relay_receive((const uint8_t *)session->message, session->message_len)) {
        ESP_LOGE(TAG, "a message of the server is not a valid one for the relay");
        return false;
    }
    return true;
}

// Reads what is there, a piece of a message or more. Pings are answered by the transport. False when the
// connection is lost.
static bool receive(session_t *session)
{
    bool handled = true;
    static char buffer[1024];
    int len = esp_transport_read(session->socket, buffer, sizeof(buffer), TIMEOUT_MS);
    if (len < 0) {
        return false;
    }
    ws_transport_opcodes_t opcode = esp_transport_ws_get_read_opcode(session->socket);
    if (opcode >= WS_TRANSPORT_OPCODES_CLOSE) {
        return true;
    }
    if (opcode != WS_TRANSPORT_OPCODES_CONT) {
        session->binary = opcode == WS_TRANSPORT_OPCODES_BINARY;
    }
    if (len > 0) {
        char *grown = session->message_len + len > MESSAGE_MAX ? NULL
                                                               : realloc(session->message, session->message_len + len);
        if (grown == NULL) {
            ESP_LOGE(TAG, "a message of the server is too long");
            return false;
        }
        session->message = grown;
        memcpy(grown + session->message_len, buffer, len);
        session->message_len += len;
    }
    session->frame_len += len;
    if (session->frame_len < esp_transport_ws_get_read_payload_len(session->socket)) {
        return true;
    }
    session->frame_len = 0;
    if (esp_transport_ws_get_fin_flag(session->socket)) {
        if (session->message_len > 0) {
            handled = handle(session);
        }
        free(session->message);
        session->message = NULL;
        session->message_len = 0;
    }
    return handled;
}

static bool send_results(session_t *session)
{
    char *text;
    bool sent = true;
    while (sent && (text = checks_next_result()) != NULL) {
        sent = send_text(session, text);
        free(text);
    }
    return sent;
}

void session_run(esp_transport_handle_t socket, bool (*may_run)(void))
{
    session_t session = {.socket = socket};
    int64_t last_heard = esp_timer_get_time();
    checks_reset();
    relay_start(socket);
    while (may_run() && send_results(&session) && claim(&session)) {
        int64_t now = esp_timer_get_time();
        if (now - last_heard >= SILENCE_US || checks_oldest_unanswered_us() >= ANSWER_US ||
            (session.claimed_us != 0 && now - session.claimed_us >= ANSWER_US)) {
            ESP_LOGW(TAG, "the server does not answer any more");
            break;
        }
        if (!relay_run(POLL_MS)) {
            break;
        }
        int ready = esp_transport_poll_read(socket, 0);
        if (ready > 0) {
            last_heard = esp_timer_get_time();
        }
        if (ready < 0 || (ready > 0 && !receive(&session))) {
            break;
        }
    }
    free(session.message);
    relay_stop();
    checks_reset();
}
