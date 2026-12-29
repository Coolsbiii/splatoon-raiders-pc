// End-to-end live PlatChild IPC tests for LanTransport "eos" (bridge_client.c + lan_eos_bridge.c + hardened router).
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <signal.h>
#endif

#include "platform/eos_bridge.h"
#include "platform/lan.h"
#include "platform/lan_router.h"
#include "platform/platform.h"
#include "sha256.h"

#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "EOS bridge check failed at line %d: %s\n", __LINE__, #expr); \
        exit(1); \
    } \
} while (0)

#define HOST_ADDR UINT32_C(0x0af00002)
#define JOIN_ADDR UINT32_C(0x0af00005)
#define GOOD_CODE "K7M9P4X2QRTB"
#define BAD_CODE  "222233334444"

static const char *g_transport = "eos";
static const char *g_bridge_path;
static const char *g_lobby_setting;
static char g_log_buf[8192];
static size_t g_log_len;

void rt_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    if (g_log_len + 1 < sizeof g_log_buf) {
        int n = vsnprintf(g_log_buf + g_log_len, sizeof g_log_buf - g_log_len, fmt, ap);
        if (n > 0) g_log_len += (size_t)n < sizeof g_log_buf - g_log_len ? (size_t)n : sizeof g_log_buf - g_log_len - 1;
    }
    va_end(ap);
}

void rt_sha256(const void *p, size_t n, uint8_t out[32]) { sha256(p, n, out); }

const char *cfg_env(const char *name) { return strcmp(name, "TOTK_EOS_BRIDGE") ? NULL : g_bridge_path; }

const char *cfg_get(const char *name) {
    if (!strcmp(name, "TOTK_NET_TRANSPORT")) return g_transport;
    CHECK(strcmp(name, "TOTK_EOS_BRIDGE"));   // never from the settings file
    if (!strcmp(name, "TOTK_EOS_LOBBY")) return g_lobby_setting;
    return NULL;
}

static LanSock open_bound(const LanTransport *t, const LanNet *net, uint16_t port, int reuse) {
    LanSock s;
    CHECK(!t->open(net, &s));
    if (reuse) CHECK(!t->reuse(s));
    CHECK(!t->bind(s, net, &port));
    return s;
}

static int read_packet(const LanTransport *t, LanSock s, const LanNet *net,
                       void *data, size_t cap, uint32_t *from, uint16_t *port, uint32_t timeout) {
    if (!t->wait(s, timeout)) return -LAN_EAGAIN;
    return t->recv(s, net, data, cap, from, port);
}

static void check_code_api_and_guards(const LanTransport *t) {
    char out[EOS_CODE_CAP] = "";
    CHECK(!eos_bridge_get_join_code(out, sizeof out) && !out[0]);
    CHECK(!eos_bridge_active_code(out, sizeof out) && !out[0]);

    // Normalization & validation.
    CHECK(eos_bridge_set_join_code("  k7m9-p4x2-qrtb \r\n"));
    CHECK(eos_bridge_get_join_code(out, sizeof out) && !strcmp(out, GOOD_CODE));
    CHECK(!eos_bridge_get_join_code(out, 4) && !out[0]);

    // Invalid inputs must fail without erasing the previously valid code.
    CHECK(!eos_bridge_set_join_code(NULL));
    CHECK(!eos_bridge_set_join_code("K7M9I4X2QRTB"));   // 'I' forbidden
    CHECK(!eos_bridge_set_join_code("K7M9O4X2QRTB"));   // 'O' forbidden
    CHECK(!eos_bridge_set_join_code("K7M904X2QRTB"));   // '0' forbidden
    CHECK(!eos_bridge_set_join_code("K7M914X2QRTB"));   // '1' forbidden
    CHECK(!eos_bridge_set_join_code("K7M9P4X2QRT"));    // too short
    CHECK(!eos_bridge_set_join_code("K7M9P4X2QRTBA"));  // too long
    CHECK(!eos_bridge_set_join_code("K7M9_P4X2_QRTB"));  // invalid punctuation
    CHECK(eos_bridge_get_join_code(out, sizeof out) && !strcmp(out, GOOD_CODE));

    CHECK(!eos_bridge_set_join_code("K7M9P4X2"));   // the codes of protocol 1

    eos_bridge_clear_codes();
    CHECK(!eos_bridge_get_join_code(out, sizeof out) && !out[0]);

    // Join with missing room code must fail BEFORE launching any helper.
    LanNet net = {0};
    char why[128] = "";
    g_bridge_path = NULL;
    g_lobby_setting = "join";
    CHECK(!t->find(&net, 0, why, sizeof why) && *why && !t->is_up());

    // Without the program Online Play asks nothing, and an answer nobody waits for is dropped.
    g_lobby_setting = "ask";
    eos_bridge_answer(EOS_ASK_HOST);
    CHECK(!t->find(&net, 0, why, sizeof why) && *why && strcmp(why, "cancelled") && !eos_bridge_asking());

    // Invalid explicit overrides must fail closed (even if net/eos/ existed).
    g_lobby_setting = "host";
    g_bridge_path = "mock_eos_bridge.exe";
    CHECK(!t->find(&net, 0, why, sizeof why) && *why && !t->is_up());
#ifdef _WIN32
    g_bridge_path = "\\\\evil\\share\\spr-eos-bridge.exe";
    CHECK(!t->find(&net, 0, why, sizeof why) && *why && !t->is_up());
    g_bridge_path = "C:\\Windows\\notepad.exe:ads";
    CHECK(!t->find(&net, 0, why, sizeof why) && *why && !t->is_up());
#endif
    g_lobby_setting = "public";
    g_bridge_path = NULL;
    CHECK(!t->find(&net, 0, why, sizeof why) && *why && !t->is_up());
}

// The menu's part of eos_lobby = ask.
static void answer_thread(void *host) {
    while (!eos_bridge_asking()) plat_sleep_ms(5);
    CHECK(host || eos_bridge_set_join_code(GOOD_CODE));
    eos_bridge_answer(host ? EOS_ASK_HOST : EOS_ASK_JOIN);
}

static const LanTransport *leaving;
static void back_thread(void *leave) {
    while (!eos_bridge_asking()) plat_sleep_ms(5);
    if ((intptr_t)leave == 2) eos_bridge_answer(EOS_ASK_HOST);
    if (leave) leaving->leave();
    else eos_bridge_answer(EOS_ASK_BACK);
}

static void check_pair(const LanTransport *t, const LanNet *net, int host, LanSock discovery, LanSock session) {
    // 1. Discovery broadcast on port 35000 + unicast reply.
    const char *hello = "eos-pia-discovery";
    const char *reply = "eos-pia-welcome";
    uint8_t buf[4200];
    uint32_t from = 0;
    uint16_t port = 0;

    if (host) {
        // Host code must be visible while hosting, and never appear in logs.
        char code[EOS_CODE_CAP] = "";
        CHECK(eos_bridge_active_code(code, sizeof code) && !strcmp(code, GOOD_CODE));
        CHECK(strstr(g_log_buf, GOOD_CODE) == NULL);

        int got = 0;
        for (int tries = 0; tries < 40 && !got; tries++) {
            int n = read_packet(t, discovery, net, buf, sizeof buf, &from, &port, 250);
            if (n == (int)strlen(hello) && !memcmp(buf, hello, (size_t)n)) {
                CHECK(from == JOIN_ADDR && port == 35000);
                got = 1;
            }
        }
        CHECK(got);
        for (int i = 0; i < 6; i++) {
            int s = t->send(discovery, net, reply, strlen(reply), JOIN_ADDR, 35000);
            if (s == (int)strlen(reply)) break;
            plat_sleep_ms(30);
        }
    } else {
        int got = 0;
        for (int tries = 0; tries < 40 && !got; tries++) {
            t->send(discovery, net, hello, strlen(hello), UINT32_MAX, 35000);
            int n = read_packet(t, discovery, net, buf, sizeof buf, &from, &port, 200);
            if (n == (int)strlen(reply) && !memcmp(buf, reply, (size_t)n)) {
                CHECK(from == HOST_ADDR && port == 35000);
                got = 1;
            }
        }
        CHECK(got);
    }

    // 2. Full 4,096-byte live payload exchange on port 49152 (exercises max live router boundary).
    uint8_t big[4096];
    for (size_t i = 0; i < sizeof big; i++) big[i] = (uint8_t)((i * 37u + (host ? 11u : 73u)) & 0xffu);
    uint8_t want_peer[4096];
    for (size_t i = 0; i < sizeof want_peer; i++) want_peer[i] = (uint8_t)((i * 37u + (host ? 73u : 11u)) & 0xffu);

    uint32_t peer_addr = host ? JOIN_ADDR : HOST_ADDR;
    int got_big = 0;
    for (int tries = 0; tries < 30 && !got_big; tries++) {
        t->send(session, net, big, sizeof big, peer_addr, 49152);
        int n = read_packet(t, session, net, buf, sizeof buf, &from, &port, 200);
        if (n == (int)sizeof want_peer && !memcmp(buf, want_peer, sizeof want_peer)) {
            CHECK(from == peer_addr && port == 49152);
            got_big = 1;
        }
    }
    CHECK(got_big);
    // Send a couple more copies so the peer finishes even if its first attempt raced.
    for (int i = 0; i < 3; i++) {
        t->send(session, net, big, sizeof big, peer_addr, 49152);
        plat_sleep_ms(20);
    }
}

static void wait_for_fault(const LanTransport *t, const LanNet *net, LanSock session, const char *fault) {
    for (int tries = 0; tries < 25; tries++) {
        t->send(session, net, "trigger", 7, HOST_ADDR, 49152);
        plat_sleep_ms(25);
        if (!t->is_up()) break;
        if (!strcmp(fault, "stale") || !strcmp(fault, "port") || !strcmp(fault, "broadcast") || !strcmp(fault, "flood")) {
            SmWireStats ws;
            sm_wire_stats(&ws);
            if ((!strcmp(fault, "stale") && ws.rejected_epoch) ||
                (!strcmp(fault, "port") && ws.rejected_port) ||
                (!strcmp(fault, "broadcast") && ws.rejected_port) ||
                (!strcmp(fault, "flood") && ws.rejected_rate))
                break;
        }
    }

    SmWireStats ws;
    sm_wire_stats(&ws);
    if (!strcmp(fault, "stale")) CHECK(ws.rejected_epoch > 0);
    else if (!strcmp(fault, "port")) CHECK(ws.rejected_port > 0);
    else if (!strcmp(fault, "broadcast")) CHECK(ws.rejected_port > 0);
    else if (!strcmp(fault, "flood")) CHECK(ws.rejected_rate > 0);
    else {
        unsigned char b = 0;
        uint32_t from = 0;
        uint16_t port = 0;
        CHECK(t->wait(session, 1000));
        CHECK(t->recv(session, net, &b, 1, &from, &port) == -LAN_ENETDOWN);
    }
}

static void check_shutdown(const LanTransport *t, LanSock discovery, LanSock session) {
    t->close(discovery);
    t->close(session);
    uint64_t before = plat_now_ms();
    t->leave();
    CHECK(plat_now_ms() - before < 250);
    sm_stop();
    CHECK(plat_now_ms() - before < 3000);
    CHECK(!t->is_up());
    char code[EOS_CODE_CAP] = "";
    CHECK(!eos_bridge_active_code(code, sizeof code) && !code[0]);
    CHECK(strstr(g_log_buf, GOOD_CODE) == NULL);
}

int main(int argc, char **argv) {
#ifndef _WIN32
    signal(SIGPIPE, SIG_IGN);
#endif
    const LanTransport *t = lan_transport("eos");
    CHECK(t && t->is_up && !strcmp(t->name, "eos") && t != lan_transport("lan") && t != lan_transport("steam"));
#if !defined(SM_TEST) && !defined(SPR_STEAM_MOCK)
    CHECK(lan_transport("steam_mock") == NULL);
#endif

    if (argc == 2 && !strcmp(argv[1], "guards")) {
        check_code_api_and_guards(t);
        puts("EOS bridge guards passed");
        return 0;
    }

    CHECK(argc == 3);
    const char *role = getenv("SPR_TEST_ROLE");
    const char *fault = getenv("SPR_TEST_FAULT");
    const char *code_env = getenv("SPR_TEST_CODE");
    CHECK(role && fault);
    int host = !strcmp(role, "host");

    g_bridge_path = strcmp(argv[1], "-") ? argv[1] : NULL;
    g_lobby_setting = host ? "host" : "join";
    if (!host) CHECK(eos_bridge_set_join_code(code_env ? code_env : GOOD_CODE));

    LanNet net = {0};
    char why[128] = "";
    if (getenv("SPR_TEST_ASK")) {
        g_lobby_setting = "ask";
        leaving = t;
        for (intptr_t leave = 0; leave < 3; leave++) {   // Cancel in the menu, the game giving up, and right after the answer
            CHECK(plat_thread_spawn(back_thread, (void *)leave, "back", 0));
            CHECK(!t->find(&net, 0, why, sizeof why) && !strcmp(why, "cancelled") && !t->is_up() && !eos_bridge_asking());
        }
        CHECK(plat_thread_spawn(answer_thread, (void *)(intptr_t)host, "answer", 0));
    }
    int found = t->find(&net, 0, why, sizeof why);

    if (!strcmp(argv[2], "denied")) {
        CHECK(!found && *why && !t->is_up());
        char code[EOS_CODE_CAP] = "";
        CHECK(!eos_bridge_active_code(code, sizeof code));
        CHECK(strstr(g_log_buf, GOOD_CODE) == NULL && strstr(g_log_buf, BAD_CODE) == NULL);
        puts("EOS bridge denied passed");
        return 0;
    }

    CHECK(found && t->is_up());
    CHECK(net.addr == (host ? HOST_ADDR : JOIN_ADDR));
    CHECK(net.mask == UINT32_C(0xffff0000));
    CHECK(!strcmp(net.name, "EOS"));
    CHECK(net.room == (host ? LAN_ROOM_OPENED : LAN_ROOM_JOINED));

    LanSock discovery = open_bound(t, &net, 35000, 1);
    LanSock session = open_bound(t, &net, 49152, 0);

    if (!strcmp(argv[2], "pair")) {
        check_pair(t, &net, host, discovery, session);
    } else if (!strcmp(argv[2], "hold")) {
        for (int i = 0; i < 200 && t->is_up(); i++) plat_sleep_ms(50);
    } else if (!strcmp(argv[2], "fault")) {
        wait_for_fault(t, &net, session, fault);
    } else {
        CHECK(!strcmp(argv[2], "shutdown"));
    }

    check_shutdown(t, discovery, session);
    puts("EOS bridge checks passed");
    return 0;
}
