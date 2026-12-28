// Runs on the computer: the messages of the relay, and its list of addresses. See the Makefile.
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "allow_list.h"
#include "relay_message.h"

#define IP(a, b, c, d) ((uint32_t)(a) << 24 | (b) << 16 | (c) << 8 | (d))

// The same bytes as in TestWireFormat, in server/internal/relay of the solidping repository.
static void test_messages(void)
{
    static const uint8_t open[] = "\x01\x00\x00\x01" "\x01\x00\x00\x16" "\x00\x00\x13\x88" "\x00\x00\x3e\x80"
                                  "\x00\x01\x00\x00" "nas.lan";
    relay_message_t message;
    size_t len = sizeof(open) - 1;
    assert(relay_message_parse(open, len, &message));
    assert(message.type == RELAY_OPEN && message.stream == 1 && message.network == RELAY_TCP && message.port == 22);
    assert(message.timeout_ms == 5000 && message.limit_ms == 16000 && message.window == 65536);
    assert(strcmp(message.host, "nas.lan") == 0);
    for (size_t cut = 0; cut <= 20; cut++) {
        assert(!relay_message_parse(open, cut, &message));
    }

    uint8_t out[RELAY_MESSAGE_MAX];
    static const uint8_t opened[] = "\x02\x00\x00\x01" "\x00\x00\x00\x00" "\x00\x02\x00\x03" "\x00\x00\x10\x00"
                                    "10.0.0.2:22";
    len = relay_message_opened(out, 1, RELAY_OK, 2, 3, 4096, "10.0.0.2:22");
    assert(len == sizeof(opened) - 1 && memcmp(out, opened, len) == 0);
    len = relay_message_opened(out, 0x1234, RELAY_REFUSED, 70000, 0, 0, "");
    assert(len == 16 && memcmp(out, "\x02\x00\x12\x34\x01\x00\x00\x00\xff\xff\x00\x00\x00\x00\x00\x00", len) == 0);

    assert(relay_message_header(out, RELAY_DATA, 1) == 4 && memcmp(out, "\x03\x00\x00\x01", 4) == 0);
    assert(relay_message_parse((const uint8_t *)"\x03\x00\x00\x01hi", 6, &message));
    assert(message.data_len == 2 && memcmp(message.data, "hi", 2) == 0);
    assert(!relay_message_parse((const uint8_t *)"\x03\x00\x00\x01", 4, &message));

    len = relay_message_window(out, 1, 65536);
    assert(len == 8 && relay_message_parse(out, len, &message) && message.type == RELAY_WINDOW && message.window == 65536);
    assert(!relay_message_parse(out, 7, &message));
    assert(relay_message_header(out, RELAY_END, 1) == 4 && memcmp(out, "\x05\x00\x00\x01", 4) == 0);
    assert(relay_message_parse(out, 4, &message) && message.type == RELAY_END);
    assert(relay_message_reset(out, 1, RELAY_OK, "") == 5 && memcmp(out, "\x06\x00\x00\x01\x00", 5) == 0);
    assert(relay_message_parse(out, 5, &message) && message.type == RELAY_RESET);
    assert(!relay_message_parse(out, 4, &message));

    assert(!relay_message_parse((const uint8_t *)"\x05\x00\x00\x00", 4, &message)); // no stream has the number 0
    assert(relay_message_parse((const uint8_t *)"\x63\x00\x00\x01", 4, &message)); // a type of later

    char text[RELAY_TEXT_MAX + 10];
    memset(text, 'x', sizeof(text) - 1);
    text[sizeof(text) - 1] = '\0';
    assert(relay_message_reset(out, 1, RELAY_INTERNAL, text) == 5 + RELAY_TEXT_MAX);
}

static int normalize(const char *text, char *list)
{
    strcpy(list, text);
    return allow_list_normalize(list);
}

static void test_list(void)
{
    char list[ALLOW_LIST_MAX + 1];
    assert(normalize("", list) == 0 && list[0] == '\0');
    assert(normalize("\n  \r\n", list) == 0 && list[0] == '\0');
    assert(normalize(" 192.168.1.20 : 5432\r\n\r\nNAS.lan:22\n192.168.2.0/24", list) == 0);
    assert(strcmp(list, "192.168.1.20:5432\nnas.lan:22\n192.168.2.0/24") == 0);
    assert(normalize("a\n", list) == 0 && strcmp(list, "a") == 0);

    static const char *const wrong[] = {
        "192.168.1", "192.168.1.256", "1.2.3.4.5", "192.168.1.0/33", "192.168.1.0/", "192.168.1.0/24/2", "0.0.0.0/0",
        "10.0.0.0/7", "192.168.1.1:0", "192.168.1.1:65536", "192.168.1.1:", "192.168.1.1:22x", ":22", "fe80::1",
        "nas lan/24", "http://nas.lan", "-nas", "a\"b", "caf\xc3\xa9.lan", "127.0.0.1", "169.254.1.1", "224.0.0.1",
        "255.255.255.255", "99999999999999999999",
    };
    for (size_t i = 0; i < sizeof(wrong) / sizeof(wrong[0]); i++) {
        char text[64];
        snprintf(text, sizeof(text), "10.0.0.0/8\n%s", wrong[i]);
        assert(normalize(text, list) == 2);
    }
    char many[ALLOW_LIST_MAX + 1] = "";
    for (int i = 0; i < ALLOW_LIST_LINES; i++) {
        strcat(many, "10.0.0.1\n");
    }
    assert(normalize(many, list) == 0);
    strcat(many, "10.0.0.1");
    assert(normalize(many, list) == ALLOW_LIST_LINES + 1);
}

static void test_rules(void)
{
    static const char list[] = "192.168.1.20:5432\nnas.lan:22\n192.168.2.77/24:80\n10.0.0.0/8\n8.8.8.8\nprinter";
    assert(allow_list_has_address(list, IP(192, 168, 1, 20), 5432));
    assert(!allow_list_has_address(list, IP(192, 168, 1, 20), 22));
    assert(!allow_list_has_address(list, IP(192, 168, 1, 21), 5432));
    assert(allow_list_has_address(list, IP(192, 168, 2, 1), 80));
    assert(!allow_list_has_address(list, IP(192, 168, 3, 1), 80));
    assert(allow_list_has_address(list, IP(10, 200, 3, 1), 1));
    assert(!allow_list_has_address(list, IP(11, 0, 0, 1), 1));
    assert(allow_list_has_address(list, IP(8, 8, 8, 8), 53) && !allow_list_has_address(list, IP(8, 8, 8, 9), 53));
    assert(!allow_list_has_address("", IP(10, 0, 0, 1), 1));

    assert(allow_list_has_name(list, "nas.lan", 22) && allow_list_has_name(list, "NAS.lan", 22));
    assert(!allow_list_has_name(list, "nas.lan", 80) && !allow_list_has_name(list, "nas.la", 22));
    assert(!allow_list_has_name(list, "xnas.lan", 22) && !allow_list_has_name(list, "", 22));
    assert(allow_list_has_name(list, "printer", 9100));
    assert(!allow_list_has_name(list, "8.8.8.8", 53)); // an address is not a name

    assert(allow_list_refuses(IP(127, 0, 0, 1)) && allow_list_refuses(IP(0, 0, 0, 0)));
    assert(allow_list_refuses(IP(169, 254, 169, 254)) && allow_list_refuses(IP(239, 255, 255, 250)));
    assert(allow_list_refuses(IP(255, 255, 255, 255)));
    assert(!allow_list_refuses(IP(192, 168, 1, 1)) && !allow_list_refuses(IP(169, 253, 1, 1)));
}

int main(void)
{
    test_messages();
    test_list();
    test_rules();
    puts("relay: ok");
}
