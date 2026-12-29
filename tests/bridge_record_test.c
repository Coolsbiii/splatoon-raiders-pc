// What the game writes to the helpers for Steam and Epic, byte for byte, in fixed scenes. This program is both sides:
// started by itself with --spr-ipc it is the helper, which answers the same way every time and stores all it reads in
// the file SPR_TEST_RECORD. lan_test.py compares the file with that of an older bridge_client.c and with a known hash.
//
//   bridge_record_test <own full path> <steam|eos> <value of the lobby setting>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#else
#include <signal.h>
#include <unistd.h>
#define _read read
#define _write write
#endif

#include "platform/eos_bridge.h"
#include "platform/lan.h"
#include "platform/lan_router.h"
#include "platform/platform.h"
#include "platform/steam_bridge_proto.h"
#include "sha256.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "record line %d: %s\n", __LINE__, #x); exit(1); } } while (0)
#define CODE "K7M9P4X2QRTB"
enum { ME = 0x1111, OTHER = 0x2222 };

// ---- the helper
static void say(const uint8_t *p, uint32_t n) { CHECK(n && _write(1, p, n) == (int)n); }

static void say_state(uint32_t epoch, uint32_t mode, uint64_t a, uint64_t d) {
    uint8_t out[SPRB_FRAME_MAX];
    SprbLobby l = {.epoch = epoch, .mode = mode, .owner_id = a, .slot_count = SPRB_SLOTS, .slots = {a, 0, 0, d}};
    say(out, sprb_put_lobby(out, &l));
}

static int helper(void) {
    static uint8_t buf[2 * SPRB_FRAME_MAX];
    uint8_t out[SPRB_FRAME_MAX];
    size_t have = 0;
    uint32_t mode = 0;
#ifdef _WIN32
    _setmode(0, _O_BINARY);
    _setmode(1, _O_BINARY);
#endif
    FILE *f = fopen(getenv("SPR_TEST_RECORD"), "wb");
    if (!f) return 3;
    for (;;) {
        int n = (int)_read(0, buf + have, (unsigned)(sizeof buf - have)), r;
        if (n <= 0) break;
        fwrite(buf + have, 1, (size_t)n, f);
        fflush(f);
        have += (size_t)n;
        size_t at = 0;
        SprbFrame m;
        while ((r = sprb_next(buf + at, have - at, 0, &m)) > 0) {
            at += (size_t)r;
            if (m.type == SPRB_HELLO) say(out, sprb_put_u64(out, SPRB_HELLO_ACK, ME));
            else if (m.type == SPRB_CREATE_LOBBY) {
                mode = sprb_r32(m.body);
                if (getenv("SPR_TEST_CODE")) say(out, sprb_put_code(out, SPRB_LOBBY_CODE, CODE));
                say_state(1, mode, ME, 0);
            } else if (m.type == SPRB_JOIN_LOBBY || m.type == SPRB_JOIN_CODE) {
                if (m.type == SPRB_JOIN_LOBBY) say(out, sprb_put_search(out, 1, 1, 1));
                say_state(2, SPRB_LOBBY_INVITE, OTHER, ME);
            } else if (m.type == SPRB_SET_ALLOWED_PEERS && sprb_r32(m.body) == 1) say_state(2, mode, ME, OTHER);
            else if (m.type == SPRB_SHUTDOWN) return fclose(f);
        }
        if (r < 0) return 4;
        memmove(buf, buf + at, have - at);
        have -= at;
    }
    return 5;
}

// ---- the game
static const char *path, *transport, *lobby;
void rt_log(const char *fmt, ...) { (void)fmt; }
void rt_sha256(const void *p, size_t n, uint8_t out[32]) { sha256(p, n, out); }
const char *cfg_env(const char *name) { return !strcmp(name, "TOTK_STEAM_BRIDGE") || !strcmp(name, "TOTK_EOS_BRIDGE") ? path : NULL; }
const char *cfg_get(const char *name) {
    if (!strcmp(name, "TOTK_NET_TRANSPORT")) return transport;
    if (!strcmp(name, "TOTK_STEAM_LOBBY") || !strcmp(name, "TOTK_EOS_LOBBY")) return lobby;
    return NULL;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], SPRB_ARGUMENT)) return helper();
#ifndef _WIN32
    signal(SIGPIPE, SIG_IGN);
#endif
    CHECK(argc == 4);
    path = argv[1], transport = argv[2], lobby = argv[3];
    const LanTransport *t = lan_transport(transport);
    LanNet net = {0};
    char why[128] = "";
    CHECK(t && (strcmp(lobby, "join") || !strcmp(transport, "steam") || eos_bridge_set_join_code(CODE)));
    if (!t->find(&net, 0, why, sizeof why)) {
        fprintf(stderr, "%s %s: %s\n", transport, lobby, why);
        return 1;
    }
    plat_sleep_ms(400);   // until the list of allowed players went out for both room states
    LanSock a, b;
    uint16_t pa = 35000, pb = 49152;
    uint32_t to = net.addr == UINT32_C(0x0af00002) ? UINT32_C(0x0af00005) : UINT32_C(0x0af00002);
    uint8_t big[4096];
    CHECK(!t->open(&net, &a) && !t->reuse(a) && !t->bind(a, &net, &pa) && !t->open(&net, &b) && !t->bind(b, &net, &pb));
    for (size_t i = 0; i < sizeof big; i++) big[i] = (uint8_t)(i * 37);
    for (int i = 0; i < 20; i++) {
        CHECK(t->send(a, &net, "who is there", 12, UINT32_MAX, 35000) == 12);
        CHECK(t->send(b, &net, big, (size_t)1 + (size_t)i * 200, to, 49152) == 1 + i * 200);
        CHECK(t->send(b, &net, big, sizeof big, to, 49152) == (int)sizeof big);
        plat_sleep_ms(10);
    }
    plat_sleep_ms(200);
    CHECK(t->is_up());
    t->close(a);
    t->close(b);
    t->leave();
    sm_stop();
    return 0;
}
