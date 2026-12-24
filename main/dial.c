#include "dial.h"

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "check.h"
#include "esp_crt_bundle.h"
#include "esp_timer.h"
#include "lwip/netdb.h"
#include "lwip/sockets.h"
#include "mbedtls/error.h"
#include "mbedtls/x509_crt.h"

void dial_init(dial_t *dial, int64_t deadline_us)
{
    memset(dial, 0, sizeof(*dial));
    dial->deadline_us = deadline_us;
    dial->socket = -1;
    dial->dns_ms = dial->connect_ms = dial->tls_ms = -1;
}

static bool failed(dial_t *dial, dial_error_t error, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vsnprintf(dial->message, sizeof(dial->message), format, args);
    va_end(args);
    dial->error = error;
    return false;
}

static bool timed_out(dial_t *dial)
{
    return failed(dial, DIAL_TIMEOUT, "timeout");
}

bool dial_wait(int socket, bool write, int64_t deadline_us)
{
    int64_t left = deadline_us - esp_timer_get_time();
    if (left <= 0) {
        return false;
    }
    fd_set set;
    FD_ZERO(&set);
    FD_SET(socket, &set);
    struct timeval timeout = {.tv_sec = left / 1000000, .tv_usec = left % 1000000};
    return select(socket + 1, write ? NULL : &set, write ? &set : NULL, NULL, &timeout) != 0;
}

bool dial_resolve(dial_t *dial, const char *host)
{
    int64_t start = esp_timer_get_time();
    struct addrinfo hints = {.ai_family = AF_INET, .ai_socktype = SOCK_STREAM};
    struct addrinfo *found = NULL;
    // The deadline cannot stop this call, which gives up by itself.
    int error = getaddrinfo(host, NULL, &hints, &found);
    if (error == 0 && found != NULL) {
        dial->ip = ((struct sockaddr_in *)found->ai_addr)->sin_addr;
        inet_ntoa_r(dial->ip, dial->ip_text, sizeof(dial->ip_text));
        dial->dns_ms = elapsed_ms(start);
    }
    freeaddrinfo(found);
    if (esp_timer_get_time() >= dial->deadline_us) {
        return timed_out(dial);
    }
    return dial->dns_ms >= 0 || failed(dial, DIAL_UNRESOLVED, "no IPv4 address found for %s", host);
}

// Opens the socket and connects it. Returns 0, an error of errno, or ETIMEDOUT at the deadline.
static int connect_once(dial_t *dial, const struct sockaddr_in *address)
{
    dial->socket = socket(AF_INET, SOCK_STREAM, 0);
    if (dial->socket < 0) {
        return errno;
    }
    fcntl(dial->socket, F_SETFL, O_NONBLOCK);
    if (connect(dial->socket, (const struct sockaddr *)address, sizeof(*address)) == 0) {
        return 0;
    }
    int error = errno;
    if (error == EINPROGRESS) {
        if (!dial_wait(dial->socket, true, dial->deadline_us)) {
            return ETIMEDOUT;
        }
        socklen_t size = sizeof(error);
        getsockopt(dial->socket, SOL_SOCKET, SO_ERROR, &error, &size);
    }
    return error;
}

bool dial_connect(dial_t *dial, int port)
{
    int64_t start = esp_timer_get_time();
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_port = htons(port), .sin_addr = dial->ip};
    int error;
    // lwIP gives up after 12 packets without an answer, which can be before the deadline.
    while ((error = connect_once(dial, &address)) == ECONNABORTED && esp_timer_get_time() < dial->deadline_us) {
        close(dial->socket);
        dial->socket = -1;
    }
    if (error == ETIMEDOUT || error == ECONNABORTED) {
        return timed_out(dial);
    }
    if (dial->socket < 0) {
        return failed(dial, DIAL_BROKEN, "no socket: %s", strerror(error));
    }
    if (error != 0) {
        // How lwIP calls a port that nobody listens on.
        bool refused = error == ECONNRESET || error == ECONNREFUSED;
        return failed(dial, DIAL_REFUSED, "%s port %d: %s", dial->ip_text, port,
                      refused ? "connection refused" : strerror(error));
    }
    int on = 1;
    setsockopt(dial->socket, IPPROTO_TCP, TCP_NODELAY, &on, sizeof(on));
    dial->connect_ms = elapsed_ms(start);
    return true;
}

static int on_send(void *arg, const unsigned char *data, size_t len)
{
    int sent = send(((dial_t *)arg)->socket, data, len, 0);
    return sent >= 0 ? sent : errno == EAGAIN ? MBEDTLS_ERR_SSL_WANT_WRITE : -errno;
}

static int on_receive(void *arg, unsigned char *buffer, size_t size)
{
    int received = recv(((dial_t *)arg)->socket, buffer, size, 0);
    return received >= 0 ? received : errno == EAGAIN ? MBEDTLS_ERR_SSL_WANT_READ : -errno;
}

// Whether to try the same call of mbedTLS again. Otherwise the connection failed: *result is its error.
static bool try_again(dial_t *dial, int *result)
{
    if (*result == MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) {
        return true;
    }
    if (*result != MBEDTLS_ERR_SSL_WANT_READ && *result != MBEDTLS_ERR_SSL_WANT_WRITE) {
        return false;
    }
    return dial_wait(dial->socket, *result == MBEDTLS_ERR_SSL_WANT_WRITE, dial->deadline_us) || timed_out(dial);
}

static void describe_tls_error(int error, char *out, size_t size)
{
    if (error == MBEDTLS_ERR_SSL_CONN_EOF || error == 0) {
        strlcpy(out, "the server closed the connection", size);
    } else if (error < 0 && error > -256) { // from on_send and on_receive
        strlcpy(out, strerror(-error), size);
    } else {
        mbedtls_strerror(error, out, size);
    }
}

// mbedTLS does not look at the dates: at the first connection after a restart, the board has no clock yet.
// When a check runs it has one, given by the server.
static bool check_dates(dial_t *dial)
{
    const mbedtls_x509_crt *certificate = mbedtls_ssl_get_peer_cert(&dial->tls_context);
    if (certificate == NULL) {
        return failed(dial, DIAL_TLS, "the server sent no certificate");
    }
    time_t now = time(NULL);
    struct tm utc;
    gmtime_r(&now, &utc);
    char text[3][sizeof("2026-12-24T12:00:00Z") + 40];
    const mbedtls_x509_time *from = &certificate->valid_from;
    const mbedtls_x509_time *to = &certificate->valid_to;
    strftime(text[0], sizeof(text[0]), "%Y-%m-%dT%H:%M:%SZ", &utc);
    snprintf(text[1], sizeof(text[1]), "%04d-%02d-%02dT%02d:%02d:%02dZ", from->year, from->mon, from->day, from->hour,
             from->min, from->sec);
    snprintf(text[2], sizeof(text[2]), "%04d-%02d-%02dT%02d:%02d:%02dZ", to->year, to->mon, to->day, to->hour, to->min,
             to->sec);
    if (strcmp(text[0], text[2]) > 0) {
        return failed(dial, DIAL_TLS, "the certificate expired on %s", text[2]);
    }
    if (strcmp(text[0], text[1]) < 0) {
        return failed(dial, DIAL_TLS, "the certificate is not valid before %s", text[1]);
    }
    return true;
}

// P-256 first: the chip computes it, while X25519, the first choice of mbedTLS, is computed by software.
static const uint16_t s_groups[] = {MBEDTLS_SSL_IANA_TLS_GROUP_SECP256R1, MBEDTLS_SSL_IANA_TLS_GROUP_X25519,
                                    MBEDTLS_SSL_IANA_TLS_GROUP_SECP384R1, MBEDTLS_SSL_IANA_TLS_GROUP_SECP521R1,
                                    MBEDTLS_SSL_IANA_TLS_GROUP_NONE};

bool dial_start_tls(dial_t *dial, const char *server_name, bool verify)
{
    int64_t start = esp_timer_get_time();
    struct in_addr ignored;
    dial->tls = true;
    mbedtls_ssl_config_init(&dial->tls_config);
    mbedtls_ssl_init(&dial->tls_context);
    int result = mbedtls_ssl_config_defaults(&dial->tls_config, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                             MBEDTLS_SSL_PRESET_DEFAULT);
    mbedtls_ssl_conf_groups(&dial->tls_config, s_groups);
    if (verify) {
        mbedtls_ssl_conf_authmode(&dial->tls_config, MBEDTLS_SSL_VERIFY_REQUIRED);
        esp_crt_bundle_attach(&dial->tls_config);
    } else {
        mbedtls_ssl_conf_authmode(&dial->tls_config, MBEDTLS_SSL_VERIFY_NONE);
    }
    if (result == 0) {
        result = mbedtls_ssl_setup(&dial->tls_context, &dial->tls_config);
    }
    if (result == 0) {
        // An address is no server name, but the certificate must be for it.
        bool is_address = inet_aton(server_name, &ignored) != 0;
        result = mbedtls_ssl_set_hostname(&dial->tls_context, is_address && !verify ? NULL : server_name);
    }
    if (result == 0) {
        mbedtls_ssl_set_bio(&dial->tls_context, dial, on_send, on_receive, NULL);
        while ((result = mbedtls_ssl_handshake(&dial->tls_context)) != 0 && try_again(dial, &result)) {
        }
    }
    if (dial->error == DIAL_TIMEOUT) {
        return false;
    }
    uint32_t flags = verify ? mbedtls_ssl_get_verify_result(&dial->tls_context) : 0;
    if (result == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED && flags != UINT32_MAX &&
        (flags & MBEDTLS_X509_BADCERT_CN_MISMATCH) != 0) {
        return failed(dial, DIAL_TLS, "the certificate is not for %s", server_name);
    }
    // The second is what the callback of the certificate bundle returns.
    if (result == MBEDTLS_ERR_X509_CERT_VERIFY_FAILED || result == MBEDTLS_ERR_X509_FATAL_ERROR) {
        return failed(dial, DIAL_TLS, "the certificate is not signed by a known authority");
    }
    if (result != 0) {
        char reason[100];
        describe_tls_error(result, reason, sizeof(reason));
        return failed(dial, DIAL_TLS, "%s", reason);
    }
    if (verify && !check_dates(dial)) {
        return false;
    }
    dial->tls_ms = elapsed_ms(start);
    return true;
}

bool dial_write(dial_t *dial, const void *data, size_t len)
{
    const unsigned char *next = data;
    while (len > 0) {
        int written = dial->tls ? mbedtls_ssl_write(&dial->tls_context, next, len) : on_send(dial, next, len);
        if (written > 0) {
            next += written;
            len -= written;
        } else if (!try_again(dial, &written)) {
            if (dial->error != DIAL_TIMEOUT) {
                char reason[100];
                describe_tls_error(written, reason, sizeof(reason));
                failed(dial, DIAL_BROKEN, "%s", reason);
            }
            return false;
        }
    }
    return true;
}

int dial_read(dial_t *dial, void *buffer, size_t size)
{
    while (true) {
        int received = dial->tls ? mbedtls_ssl_read(&dial->tls_context, buffer, size) : on_receive(dial, buffer, size);
        if (received >= 0) {
            return received;
        }
        if (received == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || received == MBEDTLS_ERR_SSL_CONN_EOF) {
            return 0;
        }
        if (!try_again(dial, &received)) {
            if (dial->error != DIAL_TIMEOUT) {
                char reason[100];
                describe_tls_error(received, reason, sizeof(reason));
                failed(dial, DIAL_BROKEN, "%s", reason);
            }
            return -1;
        }
    }
}

void dial_close(dial_t *dial)
{
    if (dial->tls) {
        if (dial->error == DIAL_OK) {
            mbedtls_ssl_close_notify(&dial->tls_context);
        }
        mbedtls_ssl_free(&dial->tls_context);
        mbedtls_ssl_config_free(&dial->tls_config);
        dial->tls = false;
    }
    if (dial->socket >= 0) {
        close(dial->socket);
        dial->socket = -1;
    }
}
