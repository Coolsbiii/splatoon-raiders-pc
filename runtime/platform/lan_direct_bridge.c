// LAN Play over a direct connection: the transport "direct". The host forwards a port, friends paste an invitation. No
// sockets here: bridge_client.c talks to the separate program spr-direct-bridge, which speaks runtime/direct/PROTOCOL.md.
// This file turns the settings into what that program is asked for, checks what it reports beyond a room's places, and
// keeps what the menu shows.
//
// Locks: bridge_client.c calls direct_extra and direct_ended under its own lock, and both take D.lock. So nothing here
// calls bridge_client.c while it holds D.lock, or touches the disk.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bridge_client.h"
#include "cfg.h"
#include "direct/direct_proto.h"
#include "direct_bridge.h"
#include "net_install.h"
#include "net_settings.h"

_Static_assert((int)SPRB_HEADER + SPRD_INVITE_LEN <= (int)BRIDGE_ASK_MAX, "first question");
_Static_assert((int)DIRECT_PLACES == (int)SPRB_SLOTS, "places");

#define HELPER "the direct connection's helper program "
static const char *const direct_texts[BRIDGE_TEXTS] = {
    [BRIDGE_ENDED] = HELPER "ended",
    [BRIDGE_SILENT] = HELPER "does not answer",
    [BRIDGE_BROKEN] = HELPER "sent invalid data",
    [BRIDGE_VERSION] = HELPER "is of another version than this game",
    [BRIDGE_GONE] = "the host closed the room",
    [BRIDGE_OFFLINE] = "the network could not be used",
    [BRIDGE_PROTOCOL] = HELPER "did not understand this game",
    [BRIDGE_PROBLEM] = HELPER "reported a problem",
    [BRIDGE_BUSY] = HELPER "is already in use",
    [BRIDGE_MEMORY] = "not enough memory for the direct connection",
    [BRIDGE_START] = HELPER "could not be started",
    [BRIDGE_THREADS] = "the direct connection's threads could not be started",
    [BRIDGE_UNUSABLE] = "the direct connection could not be used",
};

enum { INVITE_MS = 5000, LOCAL_MAX = 4096, LET_IN = 8 };

static struct {
    PlatMutex lock;
    char invite[DIRECT_INVITE_CAP];     // to join with; empty: none
    int warned;                         // local.txt has these two
    uint32_t addr;
    // this try and its room; direct_find starts them anew
    unsigned room;
    int host, port, confirm;            // confirm: what the helper was told last
    int state;                          // CONNECTING, WAITING or IDLE; a room is bridge_client.c's to know
    uint32_t code;
    int knocks;
    DirectKnock knock[DIRECT_KNOCKS];
    int unasked;                        // the question was off at some time in this room: anyone the helper names may be in
    uint64_t let_in[LET_IN];            // those the player let in and who are not in the room yet; 0: free
    unsigned let_in_next;
    unsigned old_invites, invites_full, invites_refused;
    const char *ended;                  // why the room broke off
    uint64_t want_until;                // deadline for copying, kept until the reply arrives; 0: no outstanding request
    uint32_t want_kind, want_addr, want_uses;
    char made[DIRECT_INVITE_CAP];       // the answer, until the menu takes it
    int made_kind;
} D;

static const char *setting(const char *name) {
    const char *s = cfg_get(name);
    return s ? s : "";
}

static int port_setting(void) {   // 0: not a port this can use
    const char *s = setting("TOTK_DIRECT_PORT");
    char *end;
    if (!*s) return SPRD_PORT_DEFAULT;
    long v = strtol(s, &end, 10);
    return !*end && v > 0 && v <= 65535 && sprd_port_ok((uint32_t)v) ? (int)v : 0;
}

static int confirm_setting(void) { return strcmp(setting("TOTK_DIRECT_CONFIRM"), "0") != 0; }
static uint32_t uses_setting(void) { return strcmp(setting("TOTK_DIRECT_SQUAD"), "1") ? 1 : SPRD_USES_MAX; }

// ---- the invitation to join with

int direct_bridge_set_invite(const char *text) {
    char found[DIRECT_INVITE_CAP];
    size_t n = text ? strnlen(text, DIRECT_PASTE_CAP) : 0;   // the clipboard can hold anything
    if (n >= DIRECT_PASTE_CAP || !sprd_invite_find(text, n, found)) {
        direct_bridge_clear_invite();   // or the player would join with another one than they think
        return 0;
    }
    plat_mutex_lock(&D.lock);
    memcpy(D.invite, found, sizeof D.invite);
    plat_mutex_unlock(&D.lock);
    sprd_wipe(found, sizeof found);
    return 1;
}

int direct_bridge_have_invite(void) {
    plat_mutex_lock(&D.lock);
    int have = D.invite[0] != 0;
    plat_mutex_unlock(&D.lock);
    return have;
}

void direct_bridge_clear_invite(void) {
    plat_mutex_lock(&D.lock);
    sprd_wipe(D.invite, sizeof D.invite);
    plat_mutex_unlock(&D.lock);
}

// ---- local.txt: two lines, "address = 1.2.3.4" and "warning = accepted"

int direct_bridge_parse_address(const char *text, uint32_t *addr) {
    char s[16];
    size_t n = 0;
    *addr = 0;
    text += strspn(text, " \t\r\n");
    while (text[n] && !strchr(" \t\r\n", text[n])) n++;
    if (!n || n >= sizeof s || text[n + strspn(text + n, " \t\r\n")]) return SPRD_ADDR_BAD;
    memcpy(s, text, n);
    s[n] = 0;
    uint32_t a;
    if (!lan_parse(s, &a) || sprd_addr_class(a) == SPRD_ADDR_BAD) return SPRD_ADDR_BAD;
    *addr = a;
    return sprd_addr_class(a);
}

static PlatMutex file_lock;   // for local.txt, taken before D.lock

static int local_read(char *text, uint32_t cap) {   // its bytes, 0: missing, or not a file this program wrote
    char path[PLAT_PATH_MAX];
    PlatFile *f = net_install_local_file(NET_FW_DIRECT, 0, path, sizeof path) ? plat_fs_open(path, 0, NULL) : NULL;
    uint32_t n = 0;
    int64_t r = 0;
    if (!f) return 0;
    while (n < cap && (r = plat_file_pread(f, text + n, cap - n, n)) > 0) n += (uint32_t)r;
    plat_file_close(f);
    return r < 0 || n == cap || memchr(text, 0, n) ? 0 : (int)n;
}

static void local_load(void) {   // before any use of D.addr and D.warned, without a lock
    static int loaded;
    if (__atomic_load_n(&loaded, __ATOMIC_ACQUIRE)) return;
    plat_mutex_lock(&file_lock);
    if (!loaded) {
        char text[LOCAL_MAX + 1], *p = text;
        uint32_t addr = 0;
        int warned = 0;
        text[local_read(text, sizeof text)] = 0;
        while (*p) {
            char *end = p + strcspn(p, "\r\n"), *next = *end ? end + 1 : end;
            *end = 0;
            if (!strncmp(p, "address = ", 10)) direct_bridge_parse_address(p + 10, &addr);
            else if (!strcmp(p, "warning = accepted")) warned = 1;
            p = next;
        }
        plat_mutex_lock(&D.lock);
        D.addr = addr, D.warned = warned;
        plat_mutex_unlock(&D.lock);
        __atomic_store_n(&loaded, 1, __ATOMIC_RELEASE);
    }
    plat_mutex_unlock(&file_lock);
}

static int local_change(const uint32_t *addr, int warned) {   // 0: could not be written
    char path[PLAT_PATH_MAX], text[160], a[16], line[32] = "";
    local_load();
    plat_mutex_lock(&file_lock);
    plat_mutex_lock(&D.lock);
    if (addr) D.addr = *addr;
    if (warned) D.warned = 1;
    uint32_t now = D.addr;
    warned = D.warned;
    plat_mutex_unlock(&D.lock);
    if (now) snprintf(line, sizeof line, "address = %s\n", lan_text(now, a));
    int n = snprintf(text, sizeof text, "# This player's internet address. Do not pass this file on.\n%s%s", line,
                     warned ? "warning = accepted\n" : "");
    int ok = net_install_local_file(NET_FW_DIRECT, 1, path, sizeof path) && plat_file_write_atomic(path, text, (size_t)n);
    plat_mutex_unlock(&file_lock);
    return ok;
}

int direct_bridge_warned(void) {
    local_load();
    plat_mutex_lock(&D.lock);
    int warned = D.warned;
    plat_mutex_unlock(&D.lock);
    return warned;
}

void direct_bridge_accept_warning(void) {
    if (!direct_bridge_warned()) local_change(NULL, 1);
}

int direct_bridge_address(uint32_t *addr) {
    local_load();
    plat_mutex_lock(&D.lock);
    *addr = D.addr;
    plat_mutex_unlock(&D.lock);
    return *addr ? sprd_addr_class(*addr) : SPRD_ADDR_BAD;
}

int direct_bridge_set_address(uint32_t addr) {
    return (!addr || sprd_addr_class(addr) != SPRD_ADDR_BAD) && local_change(&addr, 0);
}

// ---- what the helper reports (under bridge_client.c's lock)

static int knock_at(uint64_t player) {
    for (int i = 0; i < D.knocks; i++)
        if (D.knock[i].player == player) return i;
    return -1;
}

static void knock_drop(int i) {
    memmove(&D.knock[i], &D.knock[i + 1], (size_t)(--D.knocks - i) * sizeof *D.knock);
}

static int asked(void) { return D.want_until > plat_now_ms(); }   // and still waited for

static int take_status(uint32_t what, uint32_t number, const BridgeView *v) {
    switch (what) {
    case SPRD_ST_CONNECTING: case SPRD_ST_WAITING:
        if (v->hosting || number > 999999) return 0;
        if (v->in_room) return 1;
        D.state = what == SPRD_ST_WAITING ? DIRECT_WAITING : DIRECT_CONNECTING;
        D.code = what == SPRD_ST_WAITING ? number : 0;
        return 1;
    case SPRD_ST_OLD_INVITE:
        if (!v->hosting) return 0;
        if (number > D.old_invites) D.old_invites = number;   // all of this room so far
        return 1;
    case SPRD_ST_INVITES_FULL: case SPRD_ST_INVITE_REFUSED:
        if (!v->hosting) return 0;
        if (asked()) ++*(what == SPRD_ST_INVITES_FULL ? &D.invites_full : &D.invites_refused);
        D.want_until = 0;
        return 1;
    default:
        return 0;
    }
}

static int take_knock(uint64_t player, uint32_t code, const BridgeView *v) {
    if (!v->hosting || !v->in_room || !player || code > 999999 || D.knocks == DIRECT_KNOCKS || knock_at(player) >= 0) return 0;
    for (int i = 0; i < SPRB_SLOTS; i++)
        if (v->map->slots[i] == player) return 0;
    D.knock[D.knocks++] = (DirectKnock){player, plat_now_ns(), code};
    return 1;
}

static int take_invite(const uint8_t *text, const BridgeView *v) {
    SprdInvite in;
    if (!v->hosting || !sprd_invite_read((const char *)text, &in)) return 0;
    // An answer that comes too late, or not to the last question, is of no use to anybody.
    if (D.want_until && in.kind == D.want_kind && in.addr == D.want_addr && in.port == D.port) {
        if (asked()) {
            memcpy(D.made, text, SPRD_INVITE_LEN);
            D.made[SPRD_INVITE_LEN] = 0;
            D.made_kind = in.kind;
        }
        D.want_until = 0;
    }
    sprd_wipe(&in, sizeof in);
    return 1;
}

// The helper faces the internet, so the game remembers itself whom the player let in. Each answer lets one player in once.
static int direct_admits(unsigned room, uint64_t player) {
    plat_mutex_lock(&D.lock);
    int ok = room != D.room || D.unasked;   // of another room: a link that is about to end
    for (int i = 0; !ok && i < LET_IN; i++)
        if (D.let_in[i] == player) D.let_in[i] = 0, ok = 1;
    plat_mutex_unlock(&D.lock);
    return ok;
}

static int direct_extra(const SprbFrame *f, const BridgeView *v) {
    int ok = 0;
    plat_mutex_lock(&D.lock);
    if (v->room != D.room) {   // a link that is about to end; D is already the next one's
        plat_mutex_unlock(&D.lock);
        return 1;
    }
    switch (f->type) {
    case SPRD_STATUS: ok = take_status(sprb_r32(f->body), sprb_r32(f->body + 4), v); break;
    case SPRD_KNOCK: ok = take_knock(sprb_r64(f->body), sprb_r32(f->body + 8), v); break;
    case SPRD_KNOCK_END: {
        int i = knock_at(sprb_r64(f->body));   // -1: the game's answer was on its way
        if (i >= 0) knock_drop(i);
        ok = v->hosting;
        break;
    }
    case SPRD_INVITE: ok = take_invite(f->body, v); break;
    }
    plat_mutex_unlock(&D.lock);
    return ok;
}

static const char *direct_error(uint32_t code) {
    switch (code) {
    case SPRD_ERR_PORT_USED: return "another program uses this port, or the game already hosts a room on this computer";
    case SPRD_ERR_SOCKET: return "the network could not be used, a firewall may block the game's helper program";
    case SPRD_ERR_BAD_INVITE: return "the invitation is damaged or names an address that is not allowed";
    case SPRD_ERR_NO_ANSWER:
        return "no answer: the room is not open, the port is not forwarded, the address is wrong or the invitation is old";
    case SPRD_ERR_REFUSED: return "the host said no or did not answer in time";
    case SPRB_ERR_FULL: case SPRD_ERR_FULL: return "the room is full";
    case SPRD_ERR_REMOVED: return "the host removed you from the room";
    case SPRD_ERR_LOST: return "the connection to the host broke";
    case SPRD_ERR_SANDBOX:
        return "the helper program could not lock itself down and did not go online, security software may be the reason";
    default: return NULL;
    }
}

static void direct_ended(unsigned room, const char *text) {
    plat_mutex_lock(&D.lock);
    if (room == D.room) D.ended = text;
    plat_mutex_unlock(&D.lock);
}

// ---- opening and joining

static BridgeAsk direct_ask;   // DIRECT_ASK_* while waiting; only one find runs at a time (lan.h)

int direct_bridge_asking(void) { return bridge_ask_asking(&direct_ask); }
void direct_bridge_answer(int answer) { bridge_ask_answer(&direct_ask, answer); }

// The program: TOTK_DIRECT_BRIDGE, or the one in net/direct/ when that is unset. A wrong one never falls back.
static const char *program(BridgePlan *p) {
    const char *transport = lan_chosen(cfg_get("TOTK_NET_TRANSPORT"));
    if (!transport || strcmp(transport, "direct")) return "net_transport is not direct";
    return bridge_find_program(p, NET_FW_DIRECT, net_direct_bridge_override(),
                               "TOTK_DIRECT_BRIDGE does not name a program on this computer",
                               "the direct connection's helper program is missing");
}

static const char *direct_plan(BridgePlan *p) {
    const char *bad = program(p);
    if (bad) return bad;
    p->hello_ms = 30000;   // a virus scanner can hold a new program for more than 10 s at its first start
    plat_mutex_lock(&D.lock);
    p->room = D.room;
    if (D.host) {
        const uint32_t host[2] = {(uint32_t)D.port, D.confirm ? SPRD_HOST_CONFIRM : 0};
        p->mode = SPRB_LOBBY_INVITE;
        p->ask_len = sprd_put_u32s(p->ask, SPRD_HOST, host, 2);
        p->open_ms = 10000;
        p->late = "the room could not be opened in time";
    } else {
        if (D.invite[0]) p->ask_len = sprd_put(p->ask, SPRD_JOIN, D.invite, SPRD_INVITE_LEN);
        else bad = "no invitation was pasted";
        sprd_wipe(D.invite, sizeof D.invite);   // this attempt took the invitation
        // Up to ten hellos with five tries each before the friend's helper gives up, then the host's 60 s to answer.
        p->open_ms = 135000;
        p->late = "the host did not let you in in time";
    }
    plat_mutex_unlock(&D.lock);
    return bad;
}

static int direct_find(LanNet *out, uint32_t want, char *why, size_t n);

static BridgeClient direct_client = {
    .name = "direct",
    .label = "Direct connection",
    .texts = direct_texts,
    .plan = direct_plan,
    .error = direct_error,
    .find = direct_find,
    .next = sprd_next,
    .extra = direct_extra,
    .by_invitation = 1,
    .admits = direct_admits,
    .ended = direct_ended,
};

static void begin(int host, int port) {
    plat_mutex_lock(&D.lock);
    if (!++D.room) D.room = 1;
    D.host = host;
    D.port = port;
    D.confirm = confirm_setting();
    D.state = DIRECT_IDLE;
    D.code = 0;
    D.ended = NULL;
    D.knocks = 0;
    D.unasked = !D.confirm;
    memset(D.let_in, 0, sizeof D.let_in);
    D.old_invites = D.invites_full = D.invites_refused = 0;
    D.want_until = D.want_uses = 0;
    sprd_wipe(D.made, sizeof D.made);
    plat_mutex_unlock(&D.lock);
}

static int direct_find(LanNet *out, uint32_t want, char *why, size_t n) {
    (void)want;
    bridge_find_begin();
    BridgePlan plan = {0};
    const char *bad = program(&plan), *lobby = setting("TOTK_DIRECT_LOBBY");   // no question when the program is not there
    int ask = !*lobby || !strcmp(lobby, "ask"), host = !strcmp(lobby, "host"), port = port_setting();
    if (!bad && !ask && !host && strcmp(lobby, "join")) bad = "direct_lobby must be ask, host or join";
    if (!bad && !port) bad = "direct_port must be a number from 1024 to 65535, but not 35000 or 49152";
    if (!bad && (ask || !direct_bridge_warned() || (!host && !direct_bridge_have_invite()))) {
        bridge_ask_reset(&direct_ask);
        int question = ask ? DIRECT_ASK_ROOM : host ? DIRECT_ASK_HOST : DIRECT_ASK_JOIN;
        int answer = bridge_ask_wait(&direct_ask, question, DIRECT_ANSWER_BACK);
        host = answer == DIRECT_ANSWER_HOST;
        if ((!host && answer != DIRECT_ANSWER_JOIN) || bridge_cancelled() || !direct_bridge_warned()) bad = "cancelled";
    }
    if (bad) {
        if (why && n) snprintf(why, n, "%s", bad);
        return 0;
    }
    begin(host, port);
    int ok = bridge_find(&direct_client, out, why, n);
    plat_mutex_lock(&D.lock);
    D.state = DIRECT_IDLE;
    if (!ok) D.ended = NULL;   // the reason is in why
    plat_mutex_unlock(&D.lock);
    return ok;
}

// ---- the open room

void direct_bridge_view(DirectView *out) {
    BridgeRoom r;
    memset(out, 0, sizeof *out);
    int in = bridge_room(&direct_client, &r);
    plat_mutex_lock(&D.lock);
    in = in && r.room == D.room;
    out->room = D.room;
    out->state = in ? r.hosting ? DIRECT_HOSTING : DIRECT_JOINED : D.state;
    if (in)
        for (int i = 0; i < SPRB_SLOTS; i++) out->players += (out->place[i] = r.map.slots[i]) != 0;
    if (out->state == DIRECT_WAITING) out->code = D.code;
    if (out->state == DIRECT_HOSTING) {
        out->knocks = D.knocks;
        memcpy(out->knock, D.knock, (size_t)D.knocks * sizeof *D.knock);
        out->old_invites = D.old_invites;
        out->invites_full = D.invites_full;
        out->invites_refused = D.invites_refused;
        out->invite_uses = (int)D.want_uses;
    }
    if (out->state == DIRECT_IDLE) out->ended = D.ended;
    plat_mutex_unlock(&D.lock);
}

static int hosting(unsigned *room) {   // 1 with the number of the room this player hosts now
    BridgeRoom r;
    if (!bridge_room(&direct_client, &r) || !r.hosting) return 0;
    *room = r.room;
    return 1;
}

static int put_u32s(unsigned room, uint16_t type, const uint32_t *v, uint32_t n) {
    uint8_t f[SPRB_FRAME_MAX];
    return bridge_put(&direct_client, room, f, sprd_put_u32s(f, type, v, n));
}

static int put_player(unsigned room, uint16_t type, uint64_t player, uint32_t v) {
    uint8_t f[SPRB_FRAME_MAX];
    return bridge_put(&direct_client, room, f, sprd_put_player(f, type, player, v));
}

void direct_bridge_tick(void) {
    uint32_t want = (uint32_t)confirm_setting();
    unsigned room;
    if (!hosting(&room)) return;
    plat_mutex_lock(&D.lock);
    int news = room == D.room && D.confirm != (int)want;
    if (news && !want) D.unasked = 1;   // before the helper can act on it
    plat_mutex_unlock(&D.lock);
    if (!news || !put_u32s(room, SPRD_SET_CONFIRM, &want, 1)) return;
    plat_mutex_lock(&D.lock);
    if (D.room == room) D.confirm = (int)want;
    plat_mutex_unlock(&D.lock);
}

// An invitation for the player's own network names the address the player gave when that is a home or VPN address, else
// the one of the adapter Local Play uses.
static uint32_t home_address(void) {
    uint32_t a, want = 0;
    int kind = direct_bridge_address(&a);
    if (kind == SPRD_ADDR_PRIVATE || kind == SPRD_ADDR_SHARED) return a;
    LanNet net = {0};
    char why[128];
    const char *set = net_lan_addr();
    return (!set || lan_parse(set, &want)) && lan_find(&net, want, why, sizeof why) ? net.addr : 0;
}

int direct_bridge_new_invite(unsigned room, int kind) {
    unsigned now_open;
    uint32_t a = 0, uses = uses_setting();
    if (!hosting(&now_open) || now_open != room) return DIRECT_INVITE_NO_ROOM;
    if (kind == SPRD_KIND_HOME) a = home_address();
    else direct_bridge_address(&a);
    plat_mutex_lock(&D.lock);
    const uint32_t v[4] = {(uint32_t)kind, a, (uint32_t)D.port, uses};
    // The reply has no request number or use count. Drain even a late reply before asking for another invitation.
    int e = D.room != room ? DIRECT_INVITE_NO_ROOM : !sprd_endpoint_ok(v[0], a, v[2]) ? DIRECT_INVITE_NO_ADDRESS
            : D.want_until || D.made[0] ? DIRECT_INVITE_BUSY : DIRECT_INVITE_ASKED;
    if (e == DIRECT_INVITE_ASKED) {   // before the answer can come
        D.want_until = plat_now_ms() + INVITE_MS;
        D.want_kind = v[0], D.want_addr = a, D.want_uses = uses;
    }
    plat_mutex_unlock(&D.lock);
    if (e != DIRECT_INVITE_ASKED || put_u32s(room, SPRD_NEW_INVITE, v, 4)) return e;
    plat_mutex_lock(&D.lock);
    if (D.room == room) D.want_until = 0;
    plat_mutex_unlock(&D.lock);
    return DIRECT_INVITE_BUSY;
}

int direct_bridge_take_invite(char out[DIRECT_INVITE_CAP], int *uses) {
    unsigned room;
    int in = hosting(&room), kind = 0;
    out[0] = 0;
    plat_mutex_lock(&D.lock);
    if (!in || room != D.room) D.want_until = 0;   // the room was left: nobody can use it any more
    else if (D.made[0]) memcpy(out, D.made, sizeof D.made), kind = D.made_kind;
    if (uses) *uses = kind ? (int)D.want_uses : 0;   // still the request that made this invitation, under the same lock
    sprd_wipe(D.made, sizeof D.made);
    plat_mutex_unlock(&D.lock);
    return kind;
}

int direct_bridge_let_in(unsigned room, uint64_t player, int yes) {
    plat_mutex_lock(&D.lock);
    int here = D.room == room && knock_at(player) >= 0;
    unsigned slot = 0;
    if (here && yes) {
        slot = D.let_in_next++ % LET_IN;
        D.let_in[slot] = player;   // before the helper can act on it
    }
    plat_mutex_unlock(&D.lock);
    if (!here) return 0;
    if (!put_player(room, SPRD_ANSWER, player, yes ? 1 : 0)) {
        if (yes) {
            plat_mutex_lock(&D.lock);
            if (D.room == room && D.let_in[slot] == player) D.let_in[slot] = 0;
            plat_mutex_unlock(&D.lock);
        }
        return 0;
    }
    plat_mutex_lock(&D.lock);
    int i = D.room == room ? knock_at(player) : -1;
    if (i >= 0) knock_drop(i);
    plat_mutex_unlock(&D.lock);
    return 1;
}

int direct_bridge_remove(unsigned room, uint64_t player) { return put_player(room, SPRD_REMOVE, player, 0); }

static void __attribute__((constructor)) direct_register(void) { bridge_add(&direct_client); }
