// Runs on the computer: what the checks do without a network. See the Makefile.
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "dns_message.h"
#include "payload.h"
#include "url.h"

static void test_config(void)
{
    cJSON *config = cJSON_Parse("{\"expectedStatus\":204,\"body_expect\":\"ok\",\"verifySsl\":false,\"timeout\":\"1m1.5s\","
                                "\"headers\":{},\"bodyPattern\":\"\",\"count\":null}");
    char unknown[32];
    assert(config_number(config, "expected_status", 0) == 204);
    assert(strcmp(config_text(config, "body_expect", ""), "ok") == 0);
    assert(!config_flag(config, "verify_ssl", true));
    assert(config_flag(config, "follow_redirects", true));
    assert(config_number(config, "count", 3) == 3);
    assert(config_duration_ms(config, "timeout", 0) == 61500);
    assert(config_duration_ms(config, "interval", 7) == 7);
    // What is off or empty asks for nothing.
    assert(config_is_known(config, "expected_status body_expect timeout", unknown, sizeof(unknown)));
    assert(!config_is_known(config, "expected_status body timeout", unknown, sizeof(unknown)));
    assert(strcmp(unknown, "body_expect") == 0);
    cJSON_Delete(config);

    static const struct {
        const char *text;
        int ms;
    } durations[] = {{"500ms", 500}, {"5s", 5000}, {"1h0m0s", 3600000}, {"2m", 120000}, {"5", -1}, {"s", -1}, {"0s", -1}};
    for (size_t i = 0; i < sizeof(durations) / sizeof(durations[0]); i++) {
        config = cJSON_CreateObject();
        cJSON_AddStringToObject(config, "timeout", durations[i].text);
        assert(config_duration_ms(config, "timeout", -1) == durations[i].ms);
        cJSON_Delete(config);
    }
}

static void test_url(void)
{
    url_t url;
    assert(url_split("HTTPS://user:pw@acme.com:8443/a?b=c", &url));
    assert(strcmp(url.scheme, "https") == 0 && strcmp(url.host, "acme.com") == 0 && url.port == 8443 && url.has_user);
    assert(strcmp(url.path, "/a?b=c") == 0);
    assert(url_split("dns:///acme.com?type=MX", &url) && url.host[0] == '\0' && url.port == 0);
    assert(url_split("http://acme.com?a=b@c", &url) && strcmp(url.host, "acme.com") == 0 && !url.has_user);
    assert(!url_split("acme.com", &url));
    assert(!url_split("http://acme.com:99999/", &url));
    assert(!url_split("http://acme.com:x/", &url));
    assert(!url_split("http://[2001:db8::1]/", &url));

    static const char *redirects[][3] = {
        {"http://acme.com/a/b?c", "https://www.acme.com/", "https://www.acme.com/"},
        {"https://acme.com/a/b?c", "//www.acme.com/d", "https://www.acme.com/d"},
        {"https://acme.com:81/a/b?c", "/d?e", "https://acme.com:81/d?e"},
        {"https://acme.com/a/b?c", "d", "https://acme.com/a/d"},
        {"https://acme.com/a/b?c", "?d", "https://acme.com/a/b?d"},
        {"https://acme.com", "d", "https://acme.com/d"},
        {"https://acme.com?c", "/login?next=http://acme.com/", "https://acme.com/login?next=http://acme.com/"},
    };
    for (size_t i = 0; i < sizeof(redirects) / sizeof(redirects[0]); i++) {
        char *next = url_follow(redirects[i][0], redirects[i][1]);
        assert(strcmp(next, redirects[i][2]) == 0);
        free(next);
    }
}

static void check_decoding(const char *text, const char *encoding, const char *expected, size_t expected_len)
{
    uint8_t *data;
    size_t len;
    bool ok = payload_decode(text, encoding, &data, &len);
    assert(ok == (expected != NULL));
    assert(!ok || (len == expected_len && memcmp(data, expected, len) == 0));
    free(data);
}

static void check_showing(const char *data, size_t len, const char *expected)
{
    char *text = payload_show((const uint8_t *)data, len);
    assert(strcmp(text, expected) == 0);
    free(text);
}

static bool finds(const char *text, const char *first, const char *second)
{
    search_t search;
    assert(search_init(&search, text));
    search_feed(&search, first, strlen(first));
    search_feed(&search, second, strlen(second));
    search_free(&search);
    return search.found;
}

static void test_payload(void)
{
    check_decoding("PING\\r\\n", "", "PING\\r\\n", 8);
    check_decoding("PING\\r\\n\\x00\\0\\\\", "escaped", "PING\r\n\0\0\\", 9);
    check_decoding("\\q", "escaped", NULL, 0);
    check_decoding("\\x4", "escaped", NULL, 0);
    check_decoding("de AD 00", "hex", "\xde\xad\0", 3);
    check_decoding("dea", "hex", NULL, 0);
    check_decoding("a", "base64", NULL, 0);

    check_showing("+PONG\r\n", 7, "+PONG\r\n");
    check_showing("caf\xc3\xa9", 5, "caf\xc3\xa9");
    check_showing("caf\xc3", 4, "caf\\xc3");
    check_showing("a\0\\\n", 4, "a\\x00\\\\\\n");

    assert(finds("aab", "aa", "ab"));
    assert(finds("", "", ""));
    assert(!finds("aab", "aa", "a"));
    assert(finds("ababc", "xabab", "abc"));
}

// An answer to the question about acme.com, whose name is at 12.
static const uint8_t s_answer[] = {
    0x12, 0x34, 0x81, 0x80, 0, 1, 0, 8, 0, 0, 0, 0,                                     // header
    4, 'a', 'c', 'm', 'e', 3, 'c', 'o', 'm', 0, 0, 1, 0, 1,                             // question
    0xc0, 12, 0, 5, 0, 1, 0, 0, 0, 60, 0, 6, 3, 'w', 'w', 'w', 0xc0, 12,                // acme.com CNAME www.acme.com
    3, 'W', 'W', 'W', 0xc0, 12, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 192, 0, 2, 1,            // www.acme.com A
    0xc0, 12, 0, 28, 0, 1, 0, 0, 0, 60, 0, 16, 0x20, 1, 0xd, 0xb8, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0xa, // AAAA
    0xc0, 12, 0, 15, 0, 1, 0, 0, 0, 60, 0, 7, 0, 10, 2, 'm', 'x', 0xc0, 12,             // MX
    0xc0, 12, 0, 16, 0, 1, 0, 0, 0, 60, 0, 7, 3, 'v', '=', 's', 2, 'p', 'f',            // TXT
    0xc0, 12, 1, 1, 0, 1, 0, 0, 0, 60, 0, 13, 0, 5, 'i', 's', 's', 'u', 'e', 'a', 'c', 'm', 'e', '.', 'c', // CAA
    0xc0, 12, 0, 2, 0, 1, 0, 0, 0, 60, 0, 4, 1, 'n', 0xc0, 12,                          // NS
    0xc0, 12, 0, 1, 0, 1, 0, 0, 0, 60, 0, 4, 192, 0, 2, 2,                              // A
};

static void check_records(uint16_t type, const char *expected)
{
    cJSON *values = cJSON_CreateArray();
    assert(dns_answer(s_answer, sizeof(s_answer), 0x1234, "ACME.com", type, values) == DNS_NO_ERROR);
    char *text = cJSON_PrintUnformatted(values);
    if (strcmp(text, expected) != 0) {
        printf("got %s\n", text);
    }
    assert(strcmp(text, expected) == 0);
    free(text);
    cJSON_Delete(values);
}

static void test_dns(void)
{
    uint8_t question[DNS_QUESTION_MAX];
    size_t len = dns_question(question, 0x1234, "acme.com.", DNS_A);
    assert(len == 12 + 14 + 11);
    assert(memcmp(question + 12, s_answer + 12, 14) == 0);
    assert(dns_question(question, 1, "acme..com", DNS_A) == 0);
    char label[65];
    memset(label, 'a', 64);
    label[64] = '\0';
    assert(dns_question(question, 1, label, DNS_A) == 0);

    check_records(DNS_A, "[\"192.0.2.1\",\"192.0.2.2\"]");
    check_records(DNS_AAAA, "[\"2001:db8::1:0:a\"]");
    check_records(DNS_CNAME, "[\"www.acme.com\"]");
    check_records(DNS_MX, "[\"10 mx.acme.com\"]");
    check_records(DNS_TXT, "[\"v=spf\"]");
    check_records(DNS_CAA, "[\"0 issue \\\"acme.c\\\"\"]");
    check_records(DNS_NS, "[\"n.acme.com\"]");

    cJSON *values = cJSON_CreateArray();
    assert(dns_answer(s_answer, sizeof(s_answer), 0x1235, "acme.com", DNS_A, values) == DNS_INVALID);
    uint8_t copy[sizeof(s_answer)];
    memcpy(copy, s_answer, sizeof(copy));
    copy[2] |= 2;
    assert(dns_answer(copy, sizeof(copy), 0x1234, "acme.com", DNS_A, values) == DNS_TRUNCATED);
    copy[2] = 0x81;
    copy[3] |= 3;
    copy[7] = 0;
    assert(dns_answer(copy, 26, 0x1234, "acme.com", DNS_A, values) == DNS_NO_SUCH_NAME);
    // Cut anywhere, or damaged: never read past the end (the tests run with the address sanitizer).
    for (size_t cut = 0; cut < sizeof(s_answer); cut++) {
        uint8_t *part = malloc(cut);
        memcpy(part, s_answer, cut);
        dns_answer(part, cut, 0x1234, "acme.com", DNS_CNAME, values);
        dns_answer(part, cut, 0x1234, "acme.com", DNS_MX, values);
        free(part);
    }
    srand(1);
    static const uint16_t types[] = {DNS_A, DNS_AAAA, DNS_CNAME, DNS_MX, DNS_TXT, DNS_CAA, DNS_NS};
    for (int i = 0; i < 200000; i++) {
        uint8_t *damaged = malloc(sizeof(s_answer));
        memcpy(damaged, s_answer, sizeof(s_answer));
        for (int changes = 0; changes < 4; changes++) {
            damaged[4 + rand() % (sizeof(s_answer) - 4)] = (uint8_t)rand();
        }
        cJSON *some = cJSON_CreateArray();
        dns_answer(damaged, sizeof(s_answer), 0x1234, "acme.com", types[i % 7], some);
        cJSON_Delete(some);
        free(damaged);
    }
    cJSON_Delete(values);
}

int main(void)
{
    test_config();
    test_url();
    test_payload();
    test_dns();
    puts("checks: ok");
}
