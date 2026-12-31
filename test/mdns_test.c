// The answers of a wired board to who looks for "solidping.local". Run by `make test`.
#include <assert.h>
#include <stdio.h>
#include <string.h>

#include "mdns_message.h"

#define NAME "solidping.local"
#define ASKED "\x09solidping\x05local\0"
#define IP "\xc0\xa8\x01\x14"
#define SIZE(text) (sizeof(text) - 1)
#define ASK(count, questions) "\x12\x34\0\0\0" count "\0\0\0\0\0\0" questions

static uint8_t s_out[MDNS_ANSWER_MAX];

static size_t ask(const char *query, size_t len, bool legacy)
{
    uint32_t ip;
    memcpy(&ip, IP, sizeof(ip));
    // At the end of its own memory, so that reading too far is seen.
    uint8_t copy[len + 1];
    memcpy(copy + 1, query, len);
    return mdns_answer(copy + 1, len, NAME, ip, legacy, s_out);
}

#define EXPECT(query, legacy, answer)                                                                                  \
    do {                                                                                                               \
        assert(ask(query, SIZE(query), legacy) == SIZE(answer));                                                       \
        assert(memcmp(s_out, answer, SIZE(answer)) == 0);                                                              \
    } while (0)
#define SILENT(query) assert(ask(query, SIZE(query), false) == 0 && ask(query, SIZE(query), true) == 0)

// The address, then "this name has nothing else".
#define ANSWER                                                                                                         \
    "\0\0\x84\0\0\0\0\2\0\0\0\0" ASKED "\0\1\x80\1\0\0\0\x3c\0\4" IP                                                    \
    "\xc0\x0c\0\x2f\x80\1\0\0\0\x3c\0\5\xc0\x0c\0\1\x40"

int main(void)
{
    static const char a[] = ASK("\1", ASKED "\0\1\0\1");
    EXPECT(ASK("\1", ASKED "\0\1\0\1"), false, ANSWER);
    EXPECT(ASK("\1", "\x09SolidPing\x05LOCAL\0\0\1\x80\1"), false, ANSWER); // any case, and a direct answer is asked
    EXPECT(ASK("\1", ASKED "\0\x1c\0\1"), false, ANSWER);                   // an IPv6 address
    // After the question of another program, whose name ends the same way.
    EXPECT(ASK("\2", "\4_ipp\x05local\0\0\x0c\0\1\x09solidping\xc0\x11\0\1\0\1"), false, ANSWER);

    // To an ordinary DNS client: its number, its question, no bit of mDNS.
    EXPECT(ASK("\1", ASKED "\0\1\0\1"), true,
           "\x12\x34\x84\0\0\1\0\1\0\0\0\0" ASKED "\0\1\0\1\xc0\x0c\0\1\0\1\0\0\0\x0a\0\4" IP);
    EXPECT(ASK("\1", ASKED "\0\x1c\0\1"), true, "\x12\x34\x84\0\0\1\0\0\0\0\0\0" ASKED "\0\x1c\0\1");

    SILENT(ASK("\1", "\x08solidpin\x05local\0\0\1\0\1"));
    SILENT(ASK("\1", "\x09solidping\0\0\1\0\1"));
    SILENT(ASK("\1", "\x09solidping\x05local\3lan\0\0\1\0\1"));
    SILENT(ASK("\1", "\x0fsolidping.local\0\0\1\0\1"));   // one part with a dot in it
    SILENT(ASK("\1", ASKED "\0\1\0\3"));                  // another class
    SILENT(ASK("\0", ASKED "\0\1\0\1"));                  // no question
    SILENT("\0\0\x84\0\0\1\0\0\0\0\0\0" ASKED "\0\1\0\1"); // the answer of another device
    SILENT(ASK("\1", "\xc0\x0c\0\1\0\1"));                // a name that points to itself
    SILENT(ASK("\1", "\xc0"));
    SILENT(ASK("\1", "\xff\xff\0\1\0\1"));
    for (size_t len = 0; len < SIZE(a); len++) {
        assert(ask(a, len, false) == 0);
    }
    puts("mdns: ok");
    return 0;
}
