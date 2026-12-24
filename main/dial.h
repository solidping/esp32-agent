#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "lwip/inet.h"
#include "mbedtls/ssl.h"

typedef enum {
    DIAL_OK,
    DIAL_UNRESOLVED,
    DIAL_REFUSED, // any failure to connect, except a timeout
    DIAL_TLS,     // the handshake failed, or the certificate is not valid
    DIAL_TIMEOUT,
    DIAL_BROKEN,  // the connection ended with an error
} dial_error_t;

// A connection of a check, with one deadline for all its steps.
typedef struct {
    int64_t deadline_us; // of esp_timer_get_time
    int socket;
    struct in_addr ip;
    char ip_text[16];
    double dns_ms; // of each step that succeeded, -1 otherwise
    double connect_ms;
    double tls_ms;
    dial_error_t error;
    char message[160];
    bool tls;
    mbedtls_ssl_config tls_config;
    mbedtls_ssl_context tls_context;
} dial_t;

void dial_init(dial_t *dial, int64_t deadline_us);

// False when it failed: see error and message.
bool dial_resolve(dial_t *dial, const char *host);
bool dial_connect(dial_t *dial, int port); // after dial_resolve
bool dial_start_tls(dial_t *dial, const char *server_name, bool verify);
bool dial_write(dial_t *dial, const void *data, size_t len);
// How many bytes were read, 0 at the end of the connection, -1 when it failed.
int dial_read(dial_t *dial, void *buffer, size_t size);

// Waits until the socket can be read, or written. False at the deadline.
bool dial_wait(int socket, bool write, int64_t deadline_us);

void dial_close(dial_t *dial);
