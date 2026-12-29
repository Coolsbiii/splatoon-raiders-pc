// direct_invite.h and direct_proto.h: what the game and spr-direct-bridge agree on. No network, no game files.
//   clang -std=c11 -Wall -Wextra -Werror -fsanitize=undefined -fsanitize-trap=undefined -o t tests/direct_proto_test.c
#include <stdio.h>
#include <stdlib.h>

#include "../runtime/direct/direct_proto.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define IP(a, b, c, d) ((uint32_t)(a) << 24 | (uint32_t)(b) << 16 | (uint32_t)(c) << 8 | (uint32_t)(d))

static void addresses(void) {
    static const struct { uint32_t a; int want; } t[] = {
        {IP(0, 1, 2, 3), SPRD_ADDR_BAD}, {IP(127, 0, 0, 1), SPRD_ADDR_BAD}, {IP(169, 254, 1, 1), SPRD_ADDR_BAD},
        {IP(224, 0, 0, 1), SPRD_ADDR_BAD}, {IP(239, 255, 255, 250), SPRD_ADDR_BAD}, {IP(240, 0, 0, 1), SPRD_ADDR_BAD},
        {IP(255, 255, 255, 255), SPRD_ADDR_BAD}, {IP(10, 240, 0, 2), SPRD_ADDR_BAD}, {IP(192, 0, 0, 1), SPRD_ADDR_BAD},
        {IP(192, 0, 2, 1), SPRD_ADDR_BAD}, {IP(192, 88, 99, 1), SPRD_ADDR_BAD}, {IP(198, 18, 0, 1), SPRD_ADDR_BAD},
        {IP(198, 19, 255, 255), SPRD_ADDR_BAD}, {IP(198, 51, 100, 1), SPRD_ADDR_BAD}, {IP(203, 0, 113, 1), SPRD_ADDR_BAD},
        {IP(10, 0, 0, 1), SPRD_ADDR_PRIVATE}, {IP(10, 239, 1, 1), SPRD_ADDR_PRIVATE}, {IP(10, 241, 1, 1), SPRD_ADDR_PRIVATE},
        {IP(172, 16, 0, 1), SPRD_ADDR_PRIVATE}, {IP(172, 31, 255, 1), SPRD_ADDR_PRIVATE}, {IP(192, 168, 1, 2), SPRD_ADDR_PRIVATE},
        {IP(100, 64, 0, 1), SPRD_ADDR_SHARED}, {IP(100, 127, 255, 1), SPRD_ADDR_SHARED},
        {IP(100, 63, 0, 1), SPRD_ADDR_PUBLIC}, {IP(100, 128, 0, 1), SPRD_ADDR_PUBLIC}, {IP(172, 15, 0, 1), SPRD_ADDR_PUBLIC},
        {IP(172, 32, 0, 1), SPRD_ADDR_PUBLIC}, {IP(198, 17, 0, 1), SPRD_ADDR_PUBLIC}, {IP(198, 20, 0, 1), SPRD_ADDR_PUBLIC},
        {IP(192, 0, 1, 1), SPRD_ADDR_PUBLIC}, {IP(192, 167, 1, 1), SPRD_ADDR_PUBLIC}, {IP(223, 255, 255, 1), SPRD_ADDR_PUBLIC},
        {IP(1, 1, 1, 1), SPRD_ADDR_PUBLIC},
    };
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) {
        int got = sprd_addr_class(t[i].a);
        if (got != t[i].want) fprintf(stderr, "address %zu: %d, not %d\n", i, got, t[i].want), exit(1);
    }
    CHECK(sprd_port_ok(SPRD_PORT_DEFAULT) && sprd_port_ok(1024) && sprd_port_ok(65535));
    CHECK(!sprd_port_ok(0) && !sprd_port_ok(1023) && !sprd_port_ok(65536) && !sprd_port_ok(35000) && !sprd_port_ok(49152));
    CHECK(sprd_endpoint_ok(SPRD_KIND_INTERNET, IP(1, 1, 1, 1), 28472) && !sprd_endpoint_ok(SPRD_KIND_INTERNET, IP(192, 168, 0, 1), 28472));
    CHECK(!sprd_endpoint_ok(SPRD_KIND_INTERNET, IP(100, 64, 0, 1), 28472) && sprd_endpoint_ok(SPRD_KIND_HOME, IP(100, 64, 0, 1), 28472));
    CHECK(!sprd_endpoint_ok(SPRD_KIND_HOME, IP(127, 0, 0, 1), 28472) && !sprd_endpoint_ok(0, IP(1, 1, 1, 1), 28472));
}

static void invitations(void) {
    CHECK(sprd_crc32((const uint8_t *)"123456789", 9) == 0xcbf43926u);
    SprdInvite v = {.id = 5, .kind = SPRD_KIND_INTERNET, .addr = IP(1, 2, 3, 4), .port = 28472}, r;
    for (int i = 0; i < 32; i++) v.host_key[i] = (uint8_t)(i * 7 + 1), v.secret[i] = (uint8_t)(200 - i * 5);
    char s[SPRD_INVITE_LEN + 1], found[SPRD_INVITE_LEN + 1], text[600];
    CHECK(sprd_invite_write(&v, s) && strlen(s) == SPRD_INVITE_LEN && SPRD_INVITE_LEN == 110);
    CHECK(sprd_invite_read(s, &r) && r.id == v.id && r.kind == v.kind && r.addr == v.addr && r.port == v.port);
    CHECK(!memcmp(r.host_key, v.host_key, 32) && !memcmp(r.secret, v.secret, 32));
    for (int i = 0; i < SPRD_INVITE_LEN; i++)   // every other character at every place
        for (int c = 0; c < 256; c++) {
            char t[SPRD_INVITE_LEN + 1];
            memcpy(t, s, sizeof t);
            if ((char)c == s[i]) continue;
            t[i] = (char)c;
            CHECK(!sprd_invite_read(t, &r) && !r.id && !r.secret[0]);
        }
    int n = snprintf(text, sizeof text, "hey, join me:\r\n\"%s\" now! SPRD1-", s);
    CHECK(sprd_invite_find(text, (size_t)n, found) && !strcmp(found, s));
    CHECK(sprd_invite_find(s, SPRD_INVITE_LEN, found));
    for (size_t k = 0; k < SPRD_INVITE_LEN; k++) CHECK(!sprd_invite_find(s, k, found) && !found[0]);
    n = snprintf(text, sizeof text, "%sA", s);
    CHECK(!sprd_invite_find(text, (size_t)n, found));
    v.kind = SPRD_KIND_HOME, v.addr = IP(127, 0, 0, 1);
    CHECK(!sprd_invite_write(&v, s) && !s[0]);
    v.addr = IP(192, 168, 1, 2), v.id = 0;
    CHECK(!sprd_invite_write(&v, s));
    v.id = 128;
    CHECK(!sprd_invite_write(&v, s));
    v.id = 127;
    CHECK(sprd_invite_write(&v, s) && sprd_invite_read(s, &r));
}

static void frames(void) {
    uint8_t b[SPRB_FRAME_MAX];
    SprbFrame f;
    uint32_t host[2] = {28472, SPRD_HOST_CONFIRM}, inv[4] = {SPRD_KIND_HOME, IP(192, 168, 1, 2), 28472, SPRD_USES_MAX};
    uint32_t n = sprd_put_u32s(b, SPRD_HOST, host, 2);
    CHECK(n == 20 && sprd_next(b, n, 0, &f) == 20 && f.type == SPRD_HOST && sprb_r32(f.body) == 28472);
    for (uint32_t k = 0; k < n; k++) CHECK(sprd_next(b, k, 0, &f) == 0);
    CHECK(sprd_next(b, n, 1, &f) == SPRB_EFRAME && sprb_next(b, n, 0, &f) == SPRB_EFRAME);   // the other helpers refuse it
    CHECK(sprd_put_u32s(b, SPRD_NEW_INVITE, inv, 4) == 28 && sprd_next(b, 28, 0, &f) == 28 && sprb_r32(f.body + 12) == 3);
    CHECK(!sprd_put_u32s(b, SPRD_NEW_INVITE, inv, 3) && !sprd_put_u32s(b, SPRD_HOST, inv, 3));
    CHECK(sprd_put_player(b, SPRD_KNOCK, 9, 482913) == 24 && sprd_next(b, 24, 1, &f) == 24 && sprb_r32(f.body + 8) == 482913);
    CHECK(sprd_put_player(b, SPRD_REMOVE, 9, 1) == 20 && !sprd_put_player(b, SPRD_ANSWER, 0, 1));
    for (uint32_t type = 0; type < 256; type++) {
        int sizes = 0;
        for (uint32_t len = 0; len < 200; len++) sizes += sprd_body_ok((uint16_t)type, len);
        CHECK(!sizes || sprd_type((uint16_t)type));
        CHECK(!sprd_type((uint16_t)type) || !sprb_body_ok((uint16_t)type, 8));   // no type has two meanings
    }
    n = sprb_put(b, SPRB_HELLO, NULL, 0);
    CHECK(sprd_next(b, n, 0, &f) == (int)n && f.type == SPRB_HELLO);
    b[4] = 9;
    CHECK(sprd_next(b, n, 0, &f) == SPRB_EVERSION);
}

int main(void) {
    addresses();
    invitations();
    frames();
    puts("direct_proto_test: ok");
    return 0;
}
