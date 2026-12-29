// The transport "direct" (runtime/platform/lan_direct_bridge.c with bridge_client.c) against the stand-in helper
// mock_direct_bridge.c. Loopback only. lan_test.py runs it:
//   direct_bridge_test guards <helper>             the settings, the invitation, local.txt, the question
//   direct_bridge_test alone <helper> <fault> <expected>   one player and a helper that does something wrong
//   direct_bridge_test restart <helper>            after warning, in its folder
//   direct_bridge_test local <warned> <SPRD_ADDR_*>   what a prepared local.txt gives
//   direct_bridge_test host|join <helper> <scene>  two or more processes, which pass the invitation in SPR_TEST_INVITE
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <signal.h>
#endif

#include "direct/direct_proto.h"
#include "platform/direct_bridge.h"
#include "platform/lan.h"
#include "platform/lan_router.h"
#include "platform/platform.h"
#include "net_install.h"
#include "sha256.h"

static char scene[64];
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "direct %s, line %d: %s\n%s", scene, __LINE__, #x, g_log); exit(1); } } while (0)
#define HOST_ADDR UINT32_C(0x0af00002)
#ifdef DIRECT_TEST
#define HOME UINT32_C(0x7f000001)   // the real helper on this computer alone
#else
#define HOME UINT32_C(0xc0a80102)
#endif

static char g_log[16384];
static size_t g_log_len;
static const char *g_transport = "direct", *g_helper, *g_lobby, *g_port, *g_confirm, *g_squad, *g_lan_addr;
static const LanTransport *T;
static LanNet net;
static char why[128];
static char secret[DIRECT_INVITE_CAP];   // the invitation in play: must never get into the log

void rt_log(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(g_log + g_log_len, sizeof g_log - g_log_len, fmt, ap);
    va_end(ap);
    if (n > 0 && g_log_len + (size_t)n + 2 < sizeof g_log) g_log_len += (size_t)n, g_log[g_log_len++] = '\n', g_log[g_log_len] = 0;
}
void rt_sha256(const void *p, size_t n, uint8_t out[32]) { sha256(p, n, out); }
const char *cfg_env(const char *name) { return strcmp(name, "TOTK_DIRECT_BRIDGE") ? NULL : g_helper; }
const char *cfg_get(const char *name) {
    if (!strcmp(name, "TOTK_DIRECT_SQUAD")) return g_squad;
    CHECK(strcmp(name, "TOTK_DIRECT_BRIDGE"));   // never from the settings file
    return !strcmp(name, "TOTK_NET_TRANSPORT") ? g_transport : !strcmp(name, "TOTK_DIRECT_LOBBY") ? g_lobby
           : !strcmp(name, "TOTK_DIRECT_PORT") ? g_port : !strcmp(name, "TOTK_DIRECT_CONFIRM") ? g_confirm
           : !strcmp(name, "TOTK_LAN_ADDR") ? g_lan_addr : NULL;
}

static int find(void) {
    why[0] = 0;
    return T->find(&net, 0, why, sizeof why);
}

static DirectView view(void) {
    DirectView v;
    direct_bridge_view(&v);
    return v;
}

#define WAIT_FOR(x, ms) do { uint64_t end_ = plat_now_ms() + (ms); while (!(x)) { CHECK(plat_now_ms() < end_ && #x); plat_sleep_ms(5); } } while (0)

static void make_invite(char out[DIRECT_INVITE_CAP], uint32_t addr, uint16_t port) {
    SprdInvite v = {.id = 3, .kind = SPRD_KIND_HOME, .addr = addr, .port = port};
    CHECK(plat_random(v.host_key, 32) && plat_random(v.secret, 32) && sprd_invite_write(&v, out));
}

static void check_log(void) {
    CHECK(!strstr(g_log, SPRD_INVITE_PREFIX) && (!secret[0] || !strstr(g_log, secret + SPRD_INVITE_PREFIX_LEN + 10)));
    CHECK(!strstr(g_log, "192.168.") && !strstr(g_log, "127.0.0.") && !strstr(g_log, "1.2.3.4") && !strstr(g_log, "100.64."));
}

static void fails_with(const char *text) {
    CHECK(!find() && !T->is_up() && direct_bridge_asking() == DIRECT_ASK_NONE);
    if (strcmp(why, text)) fprintf(stderr, "the reason is \"%s\", not \"%s\"\n", why, text);
    CHECK(!strcmp(why, text) && view().state == DIRECT_IDLE);
}

// ---- guards
typedef struct { int want, answer, warn, leave; const char *paste; } Answer;
static void answer_thread(void *arg) {
    const Answer *a = arg;
    while (!direct_bridge_asking()) plat_sleep_ms(2);
    CHECK(direct_bridge_asking() == a->want);
    if (a->warn) direct_bridge_accept_warning();
    if (a->paste) CHECK(direct_bridge_set_invite(a->paste));
    if (a->answer) direct_bridge_answer(a->answer);
    if (a->leave) T->leave();
}
static void answering(Answer *a) { CHECK(plat_thread_spawn(answer_thread, a, "answer", 0)); }

static void local_path(char *out, size_t cap) {
    CHECK(plat_exe_path(out, cap));
    char *cut = plat_last_sep(out);
    snprintf(cut, cap - (size_t)(cut - out), "/net/direct/local.txt");
}

static void check_local(void) {   // the folder is new: lan_test.py runs the guards in one of their own
    char path[PLAT_PATH_MAX];
    uint32_t a = 1;
    uint64_t size;
    static const struct { const char *text; int want; } t[] = {
        {"1.2.3.4", SPRD_ADDR_PUBLIC}, {" 1.2.3.4\r\n", SPRD_ADDR_PUBLIC}, {"192.168.1.2", SPRD_ADDR_PRIVATE}, {"100.64.3.4", SPRD_ADDR_SHARED},
        {"127.0.0.1", SPRD_ADDR_BAD}, {"0.0.0.0", SPRD_ADDR_BAD}, {"10.240.0.2", SPRD_ADDR_BAD}, {"", SPRD_ADDR_BAD}, {"  ", SPRD_ADDR_BAD},
        {"1.2.3", SPRD_ADDR_BAD}, {"1.2.3.4.5", SPRD_ADDR_BAD}, {"1.2.3.256", SPRD_ADDR_BAD}, {"1.2.3.4 5", SPRD_ADDR_BAD},
        {"1.2.3.4:28472", SPRD_ADDR_BAD}, {"example.org", SPRD_ADDR_BAD}, {"1111.2222.3333.4444", SPRD_ADDR_BAD}, {"::1", SPRD_ADDR_BAD},
    };
    for (size_t i = 0; i < sizeof t / sizeof *t; i++) {
        int got = direct_bridge_parse_address(t[i].text, &a);
        CHECK(got == t[i].want && (got == SPRD_ADDR_BAD) == !a);
    }
    local_path(path, sizeof path);
    CHECK(!plat_file_exists(path) && direct_bridge_address(&a) == SPRD_ADDR_BAD && !a && !direct_bridge_warned());
    CHECK(!plat_file_exists(path));   // looking makes nothing
    CHECK(!direct_bridge_set_address(UINT32_C(0x7f000001)) && !plat_file_exists(path));
    CHECK(direct_bridge_set_address(UINT32_C(0x01020304)) && direct_bridge_address(&a) == SPRD_ADDR_PUBLIC && a == UINT32_C(0x01020304));
    char *text = (char *)plat_file_read(path, &size);
    CHECK(text && strstr(text, "\naddress = 1.2.3.4\n") && !strstr(text, "warning"));
    free(text);
    direct_bridge_accept_warning();
    text = (char *)plat_file_read(path, &size);
    CHECK(text && strstr(text, "\naddress = 1.2.3.4\nwarning = accepted\n") && direct_bridge_warned());
    free(text);
    CHECK(direct_bridge_set_address(0) && direct_bridge_address(&a) == SPRD_ADDR_BAD);
    text = (char *)plat_file_read(path, &size);
    CHECK(text && !strstr(text, "address = ") && strstr(text, "\nwarning = accepted\n"));
    free(text);
}

static void guards(const char *helper) {
    char big[1200], got[DIRECT_INVITE_CAP], again[DIRECT_INVITE_CAP];
    CHECK(!direct_bridge_have_invite() && !direct_bridge_set_invite(NULL) && !direct_bridge_set_invite(""));
    make_invite(secret, HOME, 28472);
    make_invite(again, HOME, 28472);
    snprintf(big, sizeof big, "hi, here it is:\r\n%s\r\nsee you", secret);
    CHECK(direct_bridge_set_invite(big) && direct_bridge_have_invite());
    big[40] ^= 1;
    CHECK(!direct_bridge_set_invite(big) && !direct_bridge_have_invite());   // a bad one takes the good one with it
    CHECK(direct_bridge_set_invite(secret));
    direct_bridge_clear_invite();
    CHECK(!direct_bridge_have_invite());
    memset(big, ' ', sizeof big), big[sizeof big - 1] = 0;
    memcpy(big + 512 - SPRD_INVITE_LEN, secret, SPRD_INVITE_LEN);
    big[512] = 0;
    CHECK(direct_bridge_set_invite(big));                                    // 512 bytes
    direct_bridge_clear_invite();
    big[512] = ' ', big[513] = 0;
    CHECK(!direct_bridge_set_invite(big) && !direct_bridge_have_invite());   // 513

    // No program: that reason and no other way out, and no question before it.
    direct_bridge_answer(DIRECT_ANSWER_HOST);   // nobody asked
    static const char *const lobbies[] = {NULL, "ask", "host", "join"};
    for (int i = 0; i < 4; i++) {
        g_lobby = lobbies[i];
        fails_with("the direct connection's helper program is missing");
    }
    g_helper = "spr-direct-bridge.exe";
    fails_with("TOTK_DIRECT_BRIDGE does not name a program on this computer");
#ifdef _WIN32
    g_helper = "\\\\server\\share\\spr-direct-bridge.exe";
    fails_with("TOTK_DIRECT_BRIDGE does not name a program on this computer");
#endif
    g_helper = helper;
    static const char *const others[] = {"lan", "steam", "eos", ""};
    for (int i = 0; i < 4; i++) {
        g_transport = others[i];
        fails_with("net_transport is not direct");
    }
    g_transport = "direct";
    g_lobby = "public";
    fails_with("direct_lobby must be ask, host or join");
    static const char *const ports[] = {"0", "80", "1023", "35000", "49152", "65536", "-1", "28472x", "x"};
    g_lobby = "host";
    for (int i = 0; i < 9; i++) {
        g_port = ports[i];
        fails_with("direct_port must be a number from 1024 to 65535, but not 35000 or 49152");
    }
    g_port = NULL;

    check_local();   // from here on the warning is accepted
    Answer cancel = {.want = DIRECT_ASK_ROOM, .answer = DIRECT_ANSWER_BACK}, away = {.want = DIRECT_ASK_ROOM, .leave = 1},
           late = {.want = DIRECT_ASK_ROOM, .answer = DIRECT_ANSWER_HOST, .leave = 1}, join = {.want = DIRECT_ASK_JOIN, .answer = DIRECT_ANSWER_BACK},
           empty = {.want = DIRECT_ASK_JOIN, .answer = DIRECT_ANSWER_JOIN};
    g_lobby = "ask";
    answering(&cancel);
    fails_with("cancelled");
    answering(&away);
    fails_with("cancelled");
    answering(&late);
    CHECK(!find() && !strcmp(why, "cancelled"));
    plat_sleep_ms(50);
    g_lobby = "join";
    answering(&join);
    fails_with("cancelled");
    answering(&empty);
    fails_with("no invitation was pasted");

    // An invitation is used once, also when nobody answers.
    CHECK(direct_bridge_set_invite(again));
    fails_with("no answer: the room is not open, the port is not forwarded, the address is wrong or the invitation is old");
    CHECK(!direct_bridge_have_invite());

    // Nothing of a room can be asked for without one.
    CHECK(direct_bridge_new_invite(view().room, SPRD_KIND_HOME) == DIRECT_INVITE_NO_ROOM && !direct_bridge_take_invite(got, NULL) && !got[0]);
    CHECK(!direct_bridge_let_in(view().room, 5, 1) && !direct_bridge_remove(view().room, 5));
    check_log();
}

// The first use, in a folder of its own again: the warning comes before a room with every setting.
static void warning(const char *helper) {
    g_helper = helper;
    CHECK(!direct_bridge_warned());
    Answer sly = {.want = DIRECT_ASK_HOST, .answer = DIRECT_ANSWER_HOST};   // an answer without the warning does not count
    g_lobby = "host";
    answering(&sly);
    fails_with("cancelled");
    make_invite(secret, HOME, 28472);
    CHECK(direct_bridge_set_invite(secret));
    Answer friend = {.want = DIRECT_ASK_JOIN, .answer = DIRECT_ANSWER_JOIN};
    g_lobby = "join";
    answering(&friend);
    fails_with("cancelled");
    CHECK(direct_bridge_have_invite());
    Answer yes = {.want = DIRECT_ASK_HOST, .warn = 1, .answer = DIRECT_ANSWER_HOST};
    g_lobby = "host";
    answering(&yes);
    CHECK(find() && T->is_up() && view().state == DIRECT_HOSTING);
    T->leave();
    sm_stop();
    CHECK(find());   // and never again
    T->leave();
    sm_stop();
}

static void restart(const char *helper) {   // the program was started again: the warning is still accepted
    g_helper = helper;
    CHECK(direct_bridge_warned());
    g_lobby = "host";
    CHECK(find() && T->is_up());
    T->leave();
    sm_stop();
}

// ---- one player and a helper that does something wrong. expected: "up" the room stays, "broken" the link ends, or the
// reason why there is no room.
static void alone(const char *fault, const char *expected) {
    char got[DIRECT_INVITE_CAP];
    int join = getenv("SPR_TEST_JOIN") != NULL;
    g_lobby = join ? "join" : "host";
    direct_bridge_accept_warning();
    if (join) {
        make_invite(secret, HOME, 28472);
        CHECK(direct_bridge_set_invite(secret));
    }
    uint64_t before = plat_now_ms();
    int ok = find();
    if (strcmp(expected, "up") && strcmp(expected, "broken")) {
        CHECK(!ok && strlen(why) < sizeof why - 1 && !strcmp(why, expected) && !T->is_up() && view().state == DIRECT_IDLE);
        CHECK(!direct_bridge_have_invite() && plat_now_ms() - before < 20000);
        check_log();
        return;
    }
    CHECK(ok && view().state == DIRECT_HOSTING && view().players == 1);
    CHECK(net.addr == HOST_ADDR && !strcmp(net.name, "Direct connection") && net.room == LAN_ROOM_OPENED);
    g_lan_addr = NULL;
    CHECK(direct_bridge_new_invite(view().room, SPRD_KIND_INTERNET) == DIRECT_INVITE_NO_ADDRESS);
    if (!strncmp(fault, "invite_", 7) && strcmp(fault, "invite_unasked")) {
        CHECK(direct_bridge_set_address(HOME));   // a home address is good for this kind only
        CHECK(direct_bridge_new_invite(view().room, SPRD_KIND_INTERNET) == DIRECT_INVITE_NO_ADDRESS);
        CHECK(direct_bridge_new_invite(view().room, SPRD_KIND_HOME) == DIRECT_INVITE_ASKED);
        if (!strcmp(fault, "invite_full")) {
            WAIT_FOR(view().invites_full == 1, 3000);
            CHECK(direct_bridge_new_invite(view().room, SPRD_KIND_HOME) == DIRECT_INVITE_ASKED);   // and may be asked again
        } else if (!strcmp(fault, "invite_refused")) {
            WAIT_FOR(view().invites_refused == 1, 3000);
            CHECK(!view().invites_full && direct_bridge_new_invite(view().room, SPRD_KIND_HOME) == DIRECT_INVITE_ASKED);
        } else CHECK(direct_bridge_new_invite(view().room, SPRD_KIND_HOME) == DIRECT_INVITE_BUSY);
    }
    if (!strcmp(expected, "broken")) {
        WAIT_FOR(!T->is_up(), 5000);
        CHECK(view().state == DIRECT_IDLE && !view().knocks && !direct_bridge_let_in(view().room, 77, 1) && !direct_bridge_remove(view().room, 77));
    } else {
        plat_sleep_ms(900);
        CHECK(T->is_up() && view().state == DIRECT_HOSTING && !view().knocks);
        CHECK(view().invites_refused == (strcmp(fault, "invite_refused") ? 0u : 2u));
        CHECK(view().old_invites == (strcmp(fault, "old") ? 0u : 7u));
    }
    CHECK(!direct_bridge_take_invite(got, NULL));
    CHECK((view().ended != NULL) == !strcmp(expected, "broken") && (strncmp(fault, "late:", 5) || strstr(g_log, view().ended)));
    T->leave();
    sm_stop();
    CHECK(!T->is_up() && view().state == DIRECT_IDLE);
    check_log();
}

// ---- two or more players
static LanSock sock[2];
static void open_socks(void) {
    static const uint16_t ports[2] = {35000, 49152};
    for (int i = 0; i < 2; i++) {
        uint16_t p = ports[i];
        CHECK(!T->open(&net, &sock[i]) && !T->reuse(sock[i]) && !T->bind(sock[i], &net, &p));
    }
}

static void close_all(void) {
    T->close(sock[0]);
    T->close(sock[1]);
    T->leave();
    sm_stop();
    CHECK(!T->is_up() && view().state == DIRECT_IDLE);
    check_log();
}

// Everybody broadcasts on one port and sends 4096 bytes to each place on the other until all of them were heard.
static uint8_t byte_of(uint32_t addr, size_t i) { return (uint8_t)(i * 31 + addr * 17); }
static void talk(int players, uint32_t ms) {
    static uint8_t big[4096], in[4200];
    unsigned heard[2] = {0}, all = ((1u << players) - 1) & ~(1u << (net.addr - HOST_ADDR));
    uint64_t end = plat_now_ms() + ms, extra = 0;
    for (size_t i = 0; i < sizeof big; i++) big[i] = byte_of(net.addr, i);
    while (!extra || plat_now_ms() < extra) {   // a little longer for those who still listen
        CHECK(plat_now_ms() < end);
        T->send(sock[0], &net, "anybody", 7, UINT32_MAX, 35000);
        for (int i = 0; i < players; i++)
            if (all >> i & 1) T->send(sock[1], &net, big, sizeof big, HOST_ADDR + (uint32_t)i, 49152);
        plat_sleep_ms(20);
        for (int s = 0; s < 2; s++) {
            uint32_t from;
            uint16_t port;
            int n;
            while ((n = T->recv(sock[s], &net, in, sizeof in, &from, &port)) >= 0) {
                CHECK(from != net.addr || !s);
                if (from == net.addr) continue;
                CHECK(from - HOST_ADDR < 4 && port == (s ? 49152 : 35000) && n == (s ? 4096 : 7));
                for (int i = 0; s && i < n; i++) CHECK(in[i] == byte_of(from, (size_t)i));
                heard[s] |= 1u << (from - HOST_ADDR);
            }
        }
        if (!extra && (heard[0] & all) == all && (heard[1] & all) == all) extra = plat_now_ms() + 400;
    }
}

static const char *shared_file(const char *suffix) {
    static char path[2][PLAT_PATH_MAX];
    static int at;
    at ^= 1;
    snprintf(path[at], sizeof path[at], "%s%s", getenv("SPR_TEST_INVITE"), suffix);
    return path[at];
}

static void tell(const char *suffix, const char *text) { CHECK(plat_file_write_atomic(shared_file(suffix), text, strlen(text))); }
static void hear(const char *suffix, char *out, size_t cap) {
    uint64_t end = plat_now_ms() + 15000, size = 0;
    char *text = NULL;
    while (!plat_file_exists(shared_file(suffix)) || !(text = (char *)plat_file_read(shared_file(suffix), &size))) {
        CHECK(plat_now_ms() < end);
        plat_sleep_ms(10);
    }
    snprintf(out, cap, "%s", text);
    free(text);
}

static void host_invite(const char *suffix) {
    WAIT_FOR(direct_bridge_new_invite(view().room, SPRD_KIND_HOME) == DIRECT_INVITE_ASKED, 3000);
    CHECK(view().invite_uses == (g_squad ? 3 : 1));
    int uses;
    WAIT_FOR(direct_bridge_take_invite(secret, &uses), 3000);
    CHECK(uses == (g_squad ? 3 : 1));
    SprdInvite v;
    CHECK(sprd_invite_read(secret, &v) && v.kind == SPRD_KIND_HOME && v.addr == HOME && v.port == atoi(g_port));
    tell(suffix, secret);
}

static int is(const char *name) { return !strcmp(scene, name); }

static void host(void) {
    char text[64];
    int others = is("four") ? 3 : 1;
    g_lobby = "host";
    direct_bridge_accept_warning();
    CHECK(direct_bridge_set_address(HOME));
    if (is("refuse")) g_squad = "1";   // even with confirmation off, a shared invitation needs an answer
    if (is("open") || is("four") || is("old") || g_squad) g_confirm = "0";
    CHECK(find() && net.room == LAN_ROOM_OPENED && net.addr == HOST_ADDR);
    open_socks();
    if (is("live")) {   // the question is turned off while the room is open
        g_confirm = "0";
        direct_bridge_tick();
    }
    for (int i = 0; i < others; i++) {
        snprintf(text, sizeof text, ".%d", i);
        host_invite(text);
    }
    if (is("answer") || is("refuse") || is("timeout") || is("friend_cancels") || is("removed") || is("block")) {
        WAIT_FOR(view().knocks == 1, 10000);
        DirectView v = view();
        CHECK(v.players == 1 && v.knock[0].player && v.knock[0].code < 1000000 && plat_now_ns() - v.knock[0].since_ns < 5000000000ull);
        hear(".code", text, sizeof text);
        CHECK((uint32_t)atoi(text) == v.knock[0].code);   // both see the same digits
        CHECK(!direct_bridge_let_in(view().room, v.knock[0].player + 1, 1));
        if (is("timeout") || is("friend_cancels")) WAIT_FOR(!view().knocks, 10000);
        else {
            CHECK(direct_bridge_let_in(view().room, v.knock[0].player, !is("refuse")) && !view().knocks);
            CHECK(!direct_bridge_let_in(view().room, v.knock[0].player, 1));   // answered once
        }
        CHECK(T->is_up());
        if (is("refuse") || is("timeout") || is("friend_cancels")) {
            hear(".done", text, sizeof text);
            CHECK(view().players == 1 && T->is_up());
            close_all();
            return;
        }
    }
    WAIT_FOR(view().players == 1 + others, 10000);
    CHECK(!view().knocks);
    talk(1 + others, 12000);
    if (is("removed")) {
        DirectView v = view();
        CHECK(direct_bridge_remove(view().room, v.place[1]));
        WAIT_FOR(view().players == 1, 3000);
    } else if (is("old")) {
        WAIT_FOR(view().players == 1, 10000);        // left
        WAIT_FOR(view().old_invites > 0, 10000);     // and came back with the same invitation
        CHECK(!view().knocks && view().players == 1);
    } else if (is("four")) {
        tell(".full", "1");
        host_invite(".3");                           // for a fifth player
        hear(".done", text, sizeof text);
        CHECK(view().players == 4);
    } else if (is("block")) {
        // The line is dead for a second: nothing passes, and both are still in the room afterwards.
        const char *file = getenv("SPR_TEST_BLOCK");
        uint8_t in[4200];
        uint32_t from;
        uint16_t port;
        CHECK(plat_file_write_atomic(file, "1\n", 2));
        WAIT_FOR(!plat_file_exists(file), 3000);
        uint64_t began = plat_now_ms();
        plat_sleep_ms(100);
        for (int s = 0; s < 2; s++) while (T->recv(sock[s], &net, in, sizeof in, &from, &port) >= 0) {}
        int heard = 0;
        while (plat_now_ms() - began < 850) {
            T->send(sock[1], &net, "x", 1, HOST_ADDR + 1, 49152);
            plat_sleep_ms(10);
            for (int s = 0; s < 2; s++)
                while (T->recv(sock[s], &net, in, sizeof in, &from, &port) >= 0) heard += from != net.addr;
        }
        CHECK(!heard && T->is_up() && view().players == 2);
        tell(".dead", "1");
        talk(2, 8000);
    }
    if (!is("removed") && !is("old") && !is("four")) hear(".done", text, sizeof text);
    close_all();
}

static void code_thread(void *arg) {
    (void)arg;
    char text[16];
    uint64_t end = plat_now_ms() + 10000;
    DirectView v = view();
    while (v.state != DIRECT_WAITING && plat_now_ms() < end) plat_sleep_ms(1), v = view();
    CHECK(v.state == DIRECT_WAITING);
    snprintf(text, sizeof text, "%u", v.code);
    tell(".code", text);
    if (is("friend_cancels")) plat_sleep_ms(200), T->leave();
}

static void join(int number) {
    char text[DIRECT_INVITE_CAP + 8], suffix[16];
    snprintf(suffix, sizeof suffix, ".%d", number);
    direct_bridge_accept_warning();
    g_lobby = "join";
    if (is("four") && number == 3) hear(".full", text, sizeof text);
    hear(suffix, text, sizeof text);
    snprintf(secret, sizeof secret, "%s", text);
    Answer a = {.want = DIRECT_ASK_ROOM, .answer = DIRECT_ANSWER_JOIN, .paste = text};
    if (is("open")) g_lobby = "ask", answering(&a);
    else CHECK(direct_bridge_set_invite(text));

    int knocks = is("answer") || is("refuse") || is("timeout") || is("friend_cancels") || is("removed") || is("block");
    if (knocks) CHECK(plat_thread_spawn(code_thread, NULL, "code", 0));   // find waits: the code is read beside it, as the menu does
    int ok = find();
    CHECK(!direct_bridge_have_invite());
    if (is("refuse") || is("timeout") || is("friend_cancels") || (is("four") && number == 3)) {
        CHECK(!ok && !strcmp(why, is("friend_cancels") ? "cancelled" : is("four") ? "the room is full" : "the host said no or did not answer in time"));
        CHECK(view().state == DIRECT_IDLE);
        tell(".done", "1");
        check_log();
        return;
    }
    if (!ok) fprintf(stderr, "join: %s\n", why);
    CHECK(ok && net.room == LAN_ROOM_JOINED && net.addr > HOST_ADDR && view().state == DIRECT_JOINED);
    CHECK(direct_bridge_new_invite(view().room, SPRD_KIND_HOME) == DIRECT_INVITE_NO_ROOM && !view().knocks);
    open_socks();
    int players = is("four") ? 4 : 2;
    WAIT_FOR(view().players == players, 10000);
    talk(players, 12000);
    if (is("removed")) {
        WAIT_FOR(!T->is_up(), 5000);
        CHECK(view().ended && !strcmp(view().ended, "the host removed you from the room"));
    } else if (is("old")) {
        close_all();
        CHECK(direct_bridge_set_invite(secret));
        CHECK(!find() && strstr(why, "no answer"));
        check_log();
        return;
    } else if (is("block")) {
        // Sends all the time, so that the host's silence means something. What still came before the break counts for nothing.
        static uint8_t in[4200];
        uint32_t from;
        uint16_t port;
        for (uint64_t end = plat_now_ms() + 15000; !plat_file_exists(shared_file(".dead")); plat_sleep_ms(10)) {
            CHECK(plat_now_ms() < end);
            T->send(sock[0], &net, "anybody", 7, UINT32_MAX, 35000);
            for (int s = 0; s < 2; s++) while (T->recv(sock[s], &net, in, sizeof in, &from, &port) >= 0) {}
        }
        talk(2, 10000);
    }
    else if (is("four")) {
        WAIT_FOR(!T->is_up(), 15000);   // the host closes the room
        CHECK(strstr(g_log, "the host closed the room") && view().ended && !strcmp(view().ended, "the host closed the room"));
    }
    if (!is("removed") && !is("four")) tell(".done", "1");
    close_all();
}

int main(int argc, char **argv) {
#ifndef _WIN32
    signal(SIGPIPE, SIG_IGN);
#endif
    CHECK(argc >= 3);
    T = lan_transport("direct");
    CHECK(T && T->is_up && T != lan_transport("lan"));
    g_port = getenv("SPR_TEST_PORT");
    snprintf(scene, sizeof scene, "%s", argc > 3 ? argv[3] : argv[1]);
    if (!strcmp(argv[1], "guards")) guards(argv[2]);
    else if (!strcmp(argv[1], "warning")) warning(argv[2]);
    else if (!strcmp(argv[1], "restart")) restart(argv[2]);
    else if (!strcmp(argv[1], "local")) {
        uint32_t a;
        CHECK(argc == 4 && direct_bridge_warned() == atoi(argv[2]) && direct_bridge_address(&a) == atoi(argv[3]));
    }
    else {
        g_helper = strcmp(argv[2], "-") ? argv[2] : NULL;   // "-": the one in net/direct/
        CHECK(argc >= 4);
        if (!strcmp(argv[1], "alone") && argc == 5) alone(argv[3], argv[4]);
        else if (!strcmp(argv[1], "host")) host();
        else join(argc > 4 ? atoi(argv[4]) : 0);
    }
    printf("direct %s %s passed\n", argv[1], scene);
    return 0;
}
