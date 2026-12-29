// What bridge_client.c and lan_direct_bridge.c do between the frames: which room an action of the menu belongs to, what is
// left of an invitation in memory, late answers, cancels. The two files are part of this program, so that it can look
// inside. lan_test.py runs it with the stand-in helper mock_direct_bridge.c.
//   direct_link_test <helper>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "platform/platform.h"

static long test_read(PlatChild *c, void *p, size_t n);
static int test_write(PlatChild *c, const void *p, size_t n);
#define plat_child_read test_read
#define plat_child_write test_write
#include "platform/bridge_client.c"
#include "platform/lan_direct_bridge.c"
#undef plat_child_read
#undef plat_child_write
#include "sha256.h"

static char g_log[8192], secret[DIRECT_INVITE_CAP];
static const char *g_lobby = "host", *g_confirm, *g_squad, *g_helper;
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "direct link, line %d: %s\n%s", __LINE__, #x, g_log); exit(1); } } while (0)

void rt_log(const char *fmt, ...) {
    va_list ap;
    size_t n = strlen(g_log);
    va_start(ap, fmt);
    vsnprintf(g_log + n, sizeof g_log - n, fmt, ap);
    va_end(ap);
}
void rt_sha256(const void *p, size_t n, uint8_t out[32]) { sha256(p, n, out); }
const char *cfg_env(const char *name) { return strcmp(name, "TOTK_DIRECT_BRIDGE") ? NULL : g_helper; }
const char *cfg_get(const char *name) {
    if (!strcmp(name, "TOTK_DIRECT_SQUAD")) return g_squad;
    return !strcmp(name, "TOTK_NET_TRANSPORT") ? "direct" : !strcmp(name, "TOTK_DIRECT_LOBBY") ? g_lobby
           : !strcmp(name, "TOTK_DIRECT_CONFIRM") ? g_confirm : !strcmp(name, "TOTK_DIRECT_PORT") ? getenv("SPR_TEST_PORT") : NULL;
}

static int holds(const void *p, size_t n) {   // a piece of an invitation
    for (size_t i = 0; i + SPRD_INVITE_PREFIX_LEN <= n; i++)
        if (!memcmp((const char *)p + i, SPRD_INVITE_PREFIX, SPRD_INVITE_PREFIX_LEN)) return 1;
    for (size_t i = 0; secret[0] && i + 20 <= n; i++)
        if (!memcmp((const char *)p + i, secret + 60, 20)) return 1;
    return 0;
}

// The buffers of the reader and the writer are on their stacks: seen here when they are used the next time.
static int wrote_invite, read_invite, left_behind;   // atomic
static long test_read(PlatChild *c, void *p, size_t n) {
    if (holds(p, n)) __atomic_store_n(&left_behind, 1, __ATOMIC_RELEASE);
    long r = plat_child_read(c, p, n);
    if (r > 0 && holds(p, (size_t)r)) __atomic_store_n(&read_invite, 1, __ATOMIC_RELEASE);
    return r;
}
static int test_write(PlatChild *c, const void *p, size_t n) {
    if (n < 122 && holds((const char *)p + n, 122 - n)) __atomic_store_n(&left_behind, 2, __ATOMIC_RELEASE);
    if (holds(p, n)) __atomic_store_n(&wrote_invite, 1, __ATOMIC_RELEASE);
    return plat_child_write(c, p, n);
}

static void make_invite(char out[DIRECT_INVITE_CAP], uint32_t kind, uint32_t addr, uint16_t port) {
    SprdInvite v = {.id = 3, .kind = (uint8_t)kind, .addr = addr, .port = port};
    CHECK(plat_random(v.host_key, 32) && plat_random(v.secret, 32) && sprd_invite_write(&v, out));
}

static DirectView view(void) {
    DirectView v;
    direct_bridge_view(&v);
    return v;
}

// ---- a link without a program
static Link k;
static uint8_t buf[SPRB_FRAME_MAX];
enum { ME = 10, YOU = 20 };

static unsigned link_up(int host) {
    begin(host, 28472);
    memset(&k, 0, sizeof k);
    k.client = &direct_client;
    k.room = D.room;
    k.hello = k.asked = k.state = 1;
    k.want_mode = host ? SPRB_LOBBY_INVITE : 0;
    k.self = ME;
    k.map = (SteamNetSlotMap){.epoch = 1, .flags = SPRB_LOBBY_INVITE, .owner = host ? ME : YOU};
    k.map.slots[0] = host ? ME : YOU;
    k.map.slots[1] = host ? 0 : ME;
    cur = &k;
    return D.room;
}

static int got(uint32_t n) {
    SprbFrame f;
    CHECK(n && sprd_next(buf, n, 1, &f) == (int)n);
    return take(&k, &f);
}
static int lobby(uint32_t epoch, uint32_t mode, uint64_t owner, uint64_t a, uint64_t b) {
    SprbLobby l = {.epoch = epoch, .mode = mode, .owner_id = owner, .slot_count = SPRB_SLOTS, .slots = {a, b}};
    return got(sprb_put_lobby(buf, &l));
}
static int knock(uint64_t player) { return got(sprd_put_player(buf, SPRD_KNOCK, player, 7)); }
static int invite(uint32_t kind, uint32_t addr) {
    char text[DIRECT_INVITE_CAP];
    make_invite(text, kind, addr, 28472);
    return got(sprd_put(buf, SPRD_INVITE, text, SPRD_INVITE_LEN));
}

static void rooms(void) {
    unsigned old = link_up(1);
    CHECK(knock(77) && view().knocks == 1 && view().room == old);
    unsigned now = link_up(1);
    CHECK(now != old && knock(77) && !view().ended);
    // Everything that was pressed for the room before goes nowhere, also with the same player in the new one.
    CHECK(!direct_bridge_let_in(old, 77, 1) && !direct_bridge_remove(old, 77) && !put_u32s(old, SPRD_SET_CONFIRM, &(uint32_t){0}, 1));
    CHECK(direct_bridge_new_invite(old, SPRD_KIND_HOME) == DIRECT_INVITE_NO_ROOM && !k.out_count && view().knocks == 1);
    CHECK(!put_player(0, SPRD_REMOVE, 77, 0) && direct_bridge_remove(now, 77) && direct_bridge_let_in(now, 77, 1) && k.out_count == 2);
    // The setting changed: told once, to this room.
    g_confirm = "0";
    direct_bridge_tick();
    direct_bridge_tick();
    CHECK(k.out_count == 3);
    // A link that still ends does not touch what is already the next one's.
    k.room = old;
    CHECK(knock(78) && !D.knocks && view().state == DIRECT_IDLE && !direct_bridge_let_in(now, 78, 1));
    link_fail(&k, "x");
    CHECK(!view().ended);
    g_confirm = NULL;
    // A friend's link gets none of the host's frames.
    now = link_up(0);
    CHECK(view().state == DIRECT_JOINED && view().room == now);
    CHECK(!direct_bridge_remove(now, YOU) && direct_bridge_new_invite(now, SPRD_KIND_HOME) == DIRECT_INVITE_NO_ROOM && !k.out_count);
    // Neither does one that was left or closes.
    for (int i = 0; i < 2; i++) {
        now = link_up(1);
        CHECK(knock(77));
        *(i ? &k.closing : &k.cancelled) = 1;
        CHECK(!direct_bridge_let_in(now, 77, 1) && !direct_bridge_remove(now, 77) && !k.out_count && view().state == DIRECT_IDLE);
    }
}

static void settings(void) {
    g_confirm = g_squad = "wrong";
    CHECK(confirm_setting() && uses_setting() == 1);
    g_confirm = g_squad = "0";
    CHECK(!confirm_setting() && uses_setting() == 1);
    g_confirm = g_squad = "1";
    CHECK(confirm_setting() && uses_setting() == 3);
    g_confirm = g_squad = NULL;
    CHECK(confirm_setting() && uses_setting() == 1);

    const char *flags[] = {"DIRECT_POPUP", "DIRECT_SQUAD", "DIRECT_CONFIRM"};
    for (int i = 0; i < 3; i++) {
        CHECK(!strcmp(net_direct_report(flags[i], "0"), "0") && !strcmp(net_direct_report(flags[i], "1"), "1"));
        CHECK(!strcmp(net_direct_report(flags[i], "123456"), "(invalid)"));
    }
    const char *bad[] = {"", "0", "1023", "35000", "49152", "65536", "123456789012", "+1234", " 1234", "1234x"};
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) CHECK(!strcmp(net_direct_report("DIRECT_PORT", bad[i]), "(invalid)"));
    CHECK(!strcmp(net_direct_report("DIRECT_PORT", "1024"), "1024"));
    CHECK(!strcmp(net_direct_report("DIRECT_PORT", "65535"), "65535"));
    CHECK(!strcmp(net_direct_report("DIRECT_LOBBY", "join"), "join"));
    CHECK(!strcmp(net_direct_report("DIRECT_LOBBY", "private"), "(invalid)"));
    CHECK(!strcmp(net_direct_report("DIRECT_BRIDGE", "private"), "(set)"));
    CHECK(!strcmp(net_online_report("NET_TRANSPORT", "direct"), "direct"));
    CHECK(!strcmp(net_online_report("NET_TRANSPORT", "secret"), "(invalid)"));
    CHECK(!strcmp(net_online_report("STEAM_LOBBY", "friends"), "friends"));
    CHECK(!strcmp(net_online_report("STEAM_LOBBY", "109775241234567890"), "(invalid)"));
    CHECK(!strcmp(net_online_report("EOS_LOBBY", "ask"), "ask"));
    CHECK(!strcmp(net_online_report("EOS_LOBBY", "ABCD2345EFGH"), "(invalid)"));
    CHECK(net_online_report("TRACE", "perf") == NULL);
}

static void results(void) {
    int uses;
    char out[DIRECT_INVITE_CAP];
    const uint32_t home = 0xc0a80105, away = 0x01020304;
    D.addr = away;
    unsigned room = link_up(1);
    CHECK(direct_bridge_new_invite(room, SPRD_KIND_INTERNET) == DIRECT_INVITE_ASKED);
    CHECK(view().invite_uses == 1 && k.out_len[0] == SPRB_HEADER + 16 && sprb_r32(k.out_data[0] + SPRB_HEADER + 12) == 1);
    g_squad = "1";
    D.addr = home;
    CHECK(direct_bridge_new_invite(room, SPRD_KIND_HOME) == DIRECT_INVITE_BUSY && k.out_count == 1);
    CHECK(view().invite_uses == 1);   // a new setting cannot change the invitation already on its way
    CHECK(!direct_bridge_take_invite(out, NULL) && invite(SPRD_KIND_INTERNET, away));
    CHECK(direct_bridge_new_invite(room, SPRD_KIND_HOME) == DIRECT_INVITE_BUSY);   // the first one was not taken yet
    CHECK(direct_bridge_take_invite(out, &uses) == SPRD_KIND_INTERNET && uses == 1 && !strncmp(out, SPRD_INVITE_PREFIX, 6) && !holds(&D, sizeof D));
    CHECK(!direct_bridge_take_invite(out, NULL) && !out[0]);
    CHECK(direct_bridge_new_invite(room, SPRD_KIND_HOME) == DIRECT_INVITE_ASKED);
    g_squad = NULL;
    CHECK(view().invite_uses == 3 && k.out_len[1] == SPRB_HEADER + 16 && sprb_r32(k.out_data[1] + SPRB_HEADER + 12) == 3);
    CHECK(invite(SPRD_KIND_INTERNET, away) && !D.made[0]);                        // not what was asked for
    CHECK(invite(SPRD_KIND_HOME, home) && direct_bridge_take_invite(out, NULL) == SPRD_KIND_HOME);
    // After its time an answer is too late, whatever it is.
    CHECK(direct_bridge_new_invite(room, SPRD_KIND_HOME) == DIRECT_INVITE_ASKED);
    D.want_until = plat_now_ms() - 1;
    g_squad = "1";
    CHECK(direct_bridge_new_invite(room, SPRD_KIND_HOME) == DIRECT_INVITE_BUSY);
    CHECK(invite(SPRD_KIND_HOME, home) && !direct_bridge_take_invite(out, &uses) && !uses && !out[0]);
    CHECK(direct_bridge_new_invite(room, SPRD_KIND_HOME) == DIRECT_INVITE_ASKED);
    g_squad = NULL;
    CHECK(invite(SPRD_KIND_HOME, home) && direct_bridge_take_invite(out, &uses) == SPRD_KIND_HOME && uses == 3);
    CHECK(direct_bridge_new_invite(room, SPRD_KIND_HOME) == DIRECT_INVITE_ASKED);
    D.want_until = plat_now_ms() - 1;
    CHECK(direct_bridge_new_invite(room, SPRD_KIND_HOME) == DIRECT_INVITE_BUSY);
    CHECK(got(sprd_put_u32s(buf, SPRD_STATUS, (uint32_t[]){SPRD_ST_INVITE_REFUSED, 0}, 2)) && !view().invites_refused);
    CHECK(direct_bridge_new_invite(room, SPRD_KIND_HOME) == DIRECT_INVITE_ASKED);
    // Host commands still fit when game SEND_UNRELIABLE traffic has filled the data cap (OUT_MAX - OUT_RESERVED).
    k.out_head = 0;
    k.out_count = OUT_MAX - OUT_RESERVED;
    CHECK(direct_bridge_remove(room, 99) == 1 && k.out_count == OUT_MAX - OUT_RESERVED + 1);
    k.out_count = OUT_MAX - OUT_CORE_RESERVED;
    CHECK(direct_bridge_remove(room, 99) == 0);   // core control slots stay reserved
    k.out_count = 0;
    // One that came is gone with its room: left, or another one is open.
    for (int i = 0; i < 2; i++) {
        room = link_up(1);
        CHECK(direct_bridge_new_invite(room, SPRD_KIND_HOME) == DIRECT_INVITE_ASKED && invite(SPRD_KIND_HOME, home) && D.made[0]);
        if (i) link_up(1);
        else k.cancelled = 1;
        CHECK(!direct_bridge_take_invite(out, NULL) && !out[0] && !holds(&D, sizeof D));
    }
}

static void violations(void) {
    link_up(0);
    k.state = 0;
    CHECK(!got(sprb_put_search(buf, 42, 24, 6)) && !k.searched && !got(sprb_put_code(buf, SPRB_LOBBY_CODE, "K7M9P4X2QRTB")));
    CHECK(!lobby(1, SPRB_LOBBY_FRIENDS, YOU, YOU, ME) && !lobby(1, SPRB_LOBBY_INVITE, YOU, ME, YOU) && !k.state);
    CHECK(lobby(1, SPRB_LOBBY_INVITE, YOU, YOU, ME) && k.state);
    unsigned room = link_up(1);
    CHECK(knock(YOU) && direct_bridge_let_in(room, YOU, 1));
    CHECK(lobby(3, SPRB_LOBBY_INVITE, ME, ME, YOU) && !lobby(2, SPRB_LOBBY_INVITE, ME, ME, YOU) && !lobby(3, SPRB_LOBBY_INVITE, ME, ME, 0));
    CHECK(!got(sprb_put_code(buf, SPRB_LOBBY_CODE, "K7M9P4X2QRTB")));
    CHECK(knock(77) && !knock(77) && knock(78) && knock(79) && !knock(80) && !knock(YOU));
}

// The helper names who is in the room, but the game takes only those the player let in, each answer once.
static void admissions(void) {
    unsigned room = link_up(1);
    CHECK(!lobby(2, SPRB_LOBBY_INVITE, ME, ME, YOU) && !k.map.slots[1] && k.map.epoch == 1);
    CHECK(knock(YOU) && !lobby(2, SPRB_LOBBY_INVITE, ME, ME, YOU));
    CHECK(direct_bridge_let_in(room, YOU, 0) && !lobby(2, SPRB_LOBBY_INVITE, ME, ME, YOU));
    CHECK(knock(YOU) && direct_bridge_let_in(room, YOU, 1) && !lobby(2, SPRB_LOBBY_INVITE, ME, ME, 77));
    CHECK(lobby(2, SPRB_LOBBY_INVITE, ME, ME, YOU) && lobby(3, SPRB_LOBBY_INVITE, ME, ME, YOU));   // who stays is not asked for
    CHECK(lobby(4, SPRB_LOBBY_INVITE, ME, ME, 0) && !lobby(5, SPRB_LOBBY_INVITE, ME, ME, YOU));
    CHECK(knock(YOU) && direct_bridge_let_in(room, YOU, 1));
    link_up(1);                                                     // an answer counts for its own room only
    CHECK(!lobby(2, SPRB_LOBBY_INVITE, ME, ME, YOU));
    g_confirm = "0";
    room = link_up(1);
    CHECK(knock(77) && view().knocks == 1 && direct_bridge_let_in(room, 77, 0));   // shared invitations still ask
    g_confirm = NULL;
    link_up(1);
    g_confirm = "0";                                                // turned off in the open room, then on again
    direct_bridge_tick();
    CHECK(lobby(2, SPRB_LOBBY_INVITE, ME, ME, YOU));
    g_confirm = NULL;
    direct_bridge_tick();
    CHECK(lobby(3, SPRB_LOBBY_INVITE, ME, ME, 77));                 // the helper may not have read it yet
    link_up(1);
    CHECK(!lobby(2, SPRB_LOBBY_INVITE, ME, ME, YOU));
    link_up(0);
    k.map.epoch = 1;
    SprbLobby l = {.epoch = 2, .mode = SPRB_LOBBY_INVITE, .owner_id = YOU, .slot_count = SPRB_SLOTS, .slots = {YOU, ME, 77}};
    CHECK(got(sprb_put_lobby(buf, &l)) && k.map.slots[2] == 77);    // a friend takes the host's word
}

static void endings(void) {
    link_up(0);
    CHECK(got(sprb_put(buf, SPRB_LOBBY_GONE, NULL, 0)));
    link_fail(&k, "the program ended");   // comes right after it and is no news
    CHECK(view().state == DIRECT_IDLE && !strcmp(view().ended, "the host closed the room"));
    link_up(0);
    CHECK(got(sprb_put_error(buf, SPRD_ERR_LOST)) && !strcmp(view().ended, "the connection to the host broke"));
    link_up(0);
    k.cancelled = 1;
    CHECK(got(sprb_put(buf, SPRB_LOBBY_GONE, NULL, 0)) && !view().ended);   // the player left
    link_up(0);
    k.state = 0;
    CHECK(got(sprb_put_error(buf, SPRD_ERR_NO_ANSWER)) && !view().ended);    // there was no room: find says why
}

static void plans(void) {
    BridgePlan p = {0};
    begin(1, 28472);
    CHECK(!direct_plan(&p) && p.hello_ms == 30000 && p.open_ms >= 10000 && p.room == D.room && p.mode == SPRB_LOBBY_INVITE);
    make_invite(secret, SPRD_KIND_HOME, 0xc0a80105, 28472);
    CHECK(direct_bridge_set_invite(secret));
    begin(0, 28472);
    p = (BridgePlan){0};
    // PROTOCOL.md: 60 s until a friend's helper gives up looking, 60 s for the host's answer, and something for the way.
    CHECK(!direct_plan(&p) && !p.mode && p.open_ms >= 60000 + 60000 + 10000 && p.open_ms <= 180000 && !holds(&D, sizeof D));
    // Frames that never leave are wiped too.
    link_up(1);
    memcpy(out_place(&k, 0), p.ask, p.ask_len);
    out_add(&k, p.ask_len);
    CHECK(holds(&k, sizeof k));
    link_fail(&k, "x");
    CHECK(!holds(&k, sizeof k));
    cur = NULL;
}

// ---- with the stand-in
static int done;
static char why[128];
static void find_thread(void *arg) {
    LanNet net;
    (void)arg;
    direct_client.transport.find(&net, 0, why, sizeof why);
    __atomic_store_n(&done, 1, __ATOMIC_RELEASE);
}
static void wait_done(void) {
    for (uint64_t end = plat_now_ms() + 20000; !__atomic_load_n(&done, __ATOMIC_ACQUIRE); plat_sleep_ms(2)) CHECK(plat_now_ms() < end);
    done = 0;
}

static void memory(void) {
    const LanTransport *t = &direct_client.transport;
    char out[DIRECT_INVITE_CAP];
    LanNet net;
    direct_bridge_accept_warning();
    // The friend's: gone from the link as soon as the helper has it (SPR_TEST_FAULT is wait: it only says so).
    g_lobby = "join";
    make_invite(secret, SPRD_KIND_HOME, 0xc0a80105, 28472);
    CHECK(direct_bridge_set_invite(secret) && plat_thread_spawn(find_thread, NULL, "find", 0));
    for (uint64_t end = plat_now_ms() + 20000; view().state != DIRECT_WAITING; plat_sleep_ms(2)) CHECK(plat_now_ms() < end);
    plat_mutex_lock(&lock);
    CHECK(cur && !holds(cur, sizeof *cur) && !holds(&D, sizeof D));
    plat_mutex_unlock(&lock);
    t->leave();
    wait_done();
    sm_stop();
    CHECK(wrote_invite && !left_behind);
    // The host's: gone from the reader's buffer when the next frame is read.
    g_lobby = "host";
    D.addr = 0xc0a80105;
    CHECK(t->find(&net, 0, why, sizeof why) && direct_bridge_new_invite(view().room, SPRD_KIND_HOME) == DIRECT_INVITE_ASKED);
    for (uint64_t end = plat_now_ms() + 5000; !direct_bridge_take_invite(out, NULL); plat_sleep_ms(2)) CHECK(plat_now_ms() < end);
    plat_sleep_ms(400);   // some more frames
    CHECK(__atomic_load_n(&read_invite, __ATOMIC_ACQUIRE) && !__atomic_load_n(&left_behind, __ATOMIC_ACQUIRE));
    t->leave();
    sm_stop();
}

// ov_lan.c announces a find; when the player leaves before it even starts, it must not ask or connect.
static void cancels(void) {
    const LanTransport *t = &direct_client.transport;
    LanNet net;
    uint64_t before = plat_now_ms();
    for (int i = 0; i < 2; i++) {
        g_lobby = i ? "host" : "ask";
        t->begin();
        t->leave();
        CHECK(!t->find(&net, 0, why, sizeof why) && !strcmp(why, "cancelled") && !cur);
    }
    CHECK(plat_now_ms() - before < 2000);
    g_lobby = "host";
    CHECK(t->find(&net, 0, why, sizeof why));   // the cancel was for that find alone, also without an announcement
    t->leave();
    sm_stop();
    t->begin();
    CHECK(t->find(&net, 0, why, sizeof why));
    t->leave();
    sm_stop();
    CHECK(!strstr(g_log, SPRD_INVITE_PREFIX));
}

int main(int argc, char **argv) {
    CHECK(argc == 2);
    g_helper = argv[1];
    CHECK(!direct_bridge_warned());   // local.txt is read once, before the checks below set what it would
    settings();
    rooms();
    results();
    violations();
    admissions();
    endings();
    plans();
    memory();
    cancels();
    printf("direct link passed\n");
    return 0;
}
