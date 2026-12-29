// A stand-in for spr-direct-bridge: the game's side of it is real (runtime/direct/direct_proto.h, direct_invite.h), the
// rest is a toy without any encryption that only ever talks inside this computer. The host listens on 127.0.0.1 at the
// port the game asks for, a friend takes the port from the invitation and ignores its address.
//
// Two or more copies of the game on one computer can play over it: set TOTK_DIRECT_BRIDGE to its full path.
//   SPR_TEST_BLOCK=<file>     mock_block.h
//   SPR_TEST_KNOCK_MS         how long a host's question waits (60000)
//   SPR_TEST_GIVE_UP_MS       how long a friend tries (10000)
//   SPR_TEST_FAULT=<name>     what to do wrong, see fault_at
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <fcntl.h>
#include <io.h>
#include <windows.h>
typedef int AddrLen;
#define NO_SOCKET INVALID_SOCKET
#define raw_read(p, n) _read(0, p, (unsigned)(n))
#define raw_write(p, n) _write(1, p, (unsigned)(n))
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <signal.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
typedef int SOCKET;
typedef socklen_t AddrLen;
#define NO_SOCKET (-1)
#define raw_read(p, n) read(0, p, n)
#define raw_write(p, n) write(1, p, n)
#endif

#include "direct/direct_proto.h"
#include "mock_block.h"

enum { MAGIC = 0x434f4d44, HEAD = 16, FRIENDS = SPRB_SLOTS - 1, INVITES = 128, LOST_MS = 30000 };
enum { P_KNOCK = 1, P_WAIT, P_ROOM, P_BYE, P_DATA };                 // between the stand-ins
enum { BYE_LEFT = 1, BYE_FULL, BYE_REFUSED, BYE_REMOVED, BYE_CLOSED };   // as in PROTOCOL.md

static uint64_t now_ms(void) {
#ifdef _WIN32
    return GetTickCount64();
#else
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
#endif
}

static void nap(void) {
#ifdef _WIN32
    Sleep(1);
#else
    nanosleep(&(struct timespec){0, 1000000}, NULL);
#endif
}

// ---- frames from the game: a thread reads them into a ring, the main loop takes them
typedef struct { uint16_t type; uint32_t len; uint8_t body[SPRB_BODY_MAX]; } Cmd;
enum { RING = 256 };
static Cmd ring[RING];
static unsigned put_at, got_at;   // atomic
static int ended;                 // atomic: the game is gone or wrote nonsense

static void read_game(void) {
    static uint8_t buf[2 * SPRB_FRAME_MAX];
    size_t have = 0;
    for (;;) {
        long n = (long)raw_read(buf + have, sizeof buf - have);
        if (n <= 0) break;
        have += (size_t)n;
        size_t at = 0;
        SprbFrame f;
        int r;
        while ((r = sprd_next(buf + at, have - at, 0, &f)) > 0) {
            while (put_at - __atomic_load_n(&got_at, __ATOMIC_ACQUIRE) == RING) nap();
            Cmd *c = &ring[put_at % RING];
            c->type = f.type, c->len = f.len;
            if (f.len) memcpy(c->body, f.body, f.len);
            __atomic_store_n(&put_at, put_at + 1, __ATOMIC_RELEASE);
            at += (size_t)r;
        }
        if (r < 0) break;
        memmove(buf, buf + at, have - at);
        have -= at;
    }
    __atomic_store_n(&ended, 1, __ATOMIC_RELEASE);
}
#ifdef _WIN32
static DWORD WINAPI read_thread(void *arg) { (void)arg; read_game(); return 0; }
#else
static void *read_thread(void *arg) { (void)arg; read_game(); return NULL; }
#endif

static void quit(int code) {
#ifdef _WIN32
    _Exit(code);
#else
    _exit(code);
#endif
}

static void raw(const void *p, size_t n) {
    const uint8_t *b = p;
    while (n) {
        long w = (long)raw_write(b, n);
        if (w <= 0) quit(0);
        b += w, n -= (size_t)w;
    }
}

static uint8_t out[SPRB_FRAME_MAX];
static void emit(uint32_t n) {
    if (!n) quit(20);   // a frame this program may not send: a mistake in the stand-in
    raw(out, n);
}
static void emit_status(uint32_t what, uint32_t number) { emit(sprd_put_u32s(out, SPRD_STATUS, (uint32_t[]){what, number}, 2)); }
static void emit_raw(uint16_t type, const void *body, uint32_t len) {   // without the writers' checks
    sprb_w32(out, SPRB_MAGIC);
    sprb_w16(out + 4, SPRB_VERSION);
    sprb_w16(out + 6, type);
    sprb_w32(out + 8, len);
    if (len) memcpy(out + SPRB_HEADER, body, len);
    raw(out, SPRB_HEADER + len);
}
static void fail(uint32_t code) {
    emit(sprb_put_error(out, code));
    quit(0);
}

// ---- state
typedef struct {
    int used, in, place;
    uint64_t player, since, seen;
    uint16_t port;
    uint8_t invite;
    uint32_t code;
} Friend;

static struct {
    SOCKET s;
    int host, open, confirm, in, waiting;
    uint32_t allowed_epoch, allowed;     // SET_ALLOWED_PEERS: only these reach this game, or are reached by it
    uint64_t peer[SPRB_SLOTS - 1];
    uint16_t port;
    uint64_t self, began, seen, sent, state_at, opened, old_at;
    uint32_t epoch, old;
    uint64_t slot[SPRB_SLOTS];
    uint8_t secret[INVITES][32];
    uint8_t uses[INVITES], shared[INVITES];
    int invites;
    SprdInvite join;
    Friend f[FRIENDS];
    int fired;
} M;
static const char *fault = "";
static int is(const char *name) { return !strcmp(fault, name); }
static unsigned env_ms(const char *name, unsigned otherwise) {
    const char *s = getenv(name);
    return s && *s ? (unsigned)strtoul(s, NULL, 10) : otherwise;
}

static uint64_t random64(void) {
    static uint64_t x;
    if (!x) x = now_ms() * 0x9e3779b97f4a7c15u ^ (uint64_t)(uintptr_t)&x ^
#ifdef _WIN32
                (uint64_t)GetCurrentProcessId() << 40;
#else
                (uint64_t)getpid() << 40;
#endif
    x ^= x << 13, x ^= x >> 7, x ^= x << 17;
    return x;
}

static void send_to(uint16_t port, uint8_t kind, uint64_t who, const void *body, size_t len) {
    uint8_t p[HEAD + SPRB_DATA_MAX] = {0};
    if (mock_blocked(now_ms())) return;
    sprb_w32(p, MAGIC);
    p[4] = kind;
    sprb_w64(p + 8, who);
    if (len) memcpy(p + HEAD, body, len);
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port)};
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    sendto(M.s, (const char *)p, (int)(HEAD + len), 0, (struct sockaddr *)&a, sizeof a);
}

static void send_bye(uint16_t port, uint8_t why) { send_to(port, P_BYE, 0, &why, 1); }

static int open_socket(uint16_t port) {
    struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(port)};
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    M.s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (M.s == NO_SOCKET) return 0;
#ifdef _WIN32
    u_long on = 1;
    DWORD off = 0, n;
    ioctlsocket(M.s, FIONBIO, &on);
    WSAIoctl(M.s, _WSAIOW(IOC_VENDOR, 12), &off, sizeof off, NULL, 0, &n, NULL, NULL);   // SIO_UDP_CONNRESET
#else
    fcntl(M.s, F_SETFL, O_NONBLOCK);
#endif
    return !bind(M.s, (struct sockaddr *)&a, sizeof a);
}

static void emit_state(void) {
    SprbLobby l = {.epoch = M.epoch, .mode = SPRB_LOBBY_INVITE, .owner_id = M.slot[0], .slot_count = SPRB_SLOTS};
    memcpy(l.slots, M.slot, sizeof l.slots);
    emit(sprb_put_lobby(out, &l));
    M.state_at = now_ms();
}

static void send_room(void) {
    uint8_t b[4 + 8 * SPRB_SLOTS];
    sprb_w32(b, M.epoch);
    for (int i = 0; i < SPRB_SLOTS; i++) sprb_w64(b + 4 + 8 * i, M.slot[i]);
    for (int i = 0; i < FRIENDS; i++)
        if (M.f[i].used && M.f[i].in) send_to(M.f[i].port, P_ROOM, 0, b, sizeof b);
}

static void changed(void) {
    M.epoch++;
    emit_state();
    send_room();
}

static void admit(Friend *f) {
    f->in = 1;
    for (f->place = 1; M.slot[f->place]; f->place++) {}
    M.slot[f->place] = f->player;
    changed();
}

static void drop(Friend *f) {
    int in = f->in, place = f->place;
    memset(f, 0, sizeof *f);
    if (in) M.slot[place] = 0, changed();
}

static Friend *by_player(uint64_t player) {
    for (int i = 0; i < FRIENDS; i++)
        if (M.f[i].used && M.f[i].player == player) return &M.f[i];
    return NULL;
}

// ---- mistakes on purpose. at: "host" and "join" when the game asked, "room" a moment after a room is there, "invite" when
// one is asked for, "trigger" for the packet "trigger" of the game.
static int fault_at(const char *at) {
    uint8_t b[SPRD_INVITE_LEN] = {0};
    char text[SPRD_INVITE_LEN + 1];
    SprdInvite other = {.id = 9, .kind = SPRD_KIND_HOME, .addr = 0xc0a80909, .port = 2000};
    if (!strncmp(fault, "error:", 6) && strcmp(at, "room")) fail((uint32_t)atoi(fault + 6));
    if (!strncmp(fault, "late:", 5) && !strcmp(at, "room")) fail((uint32_t)atoi(fault + 5));
    if (is("search") && strcmp(at, "invite")) emit(sprb_put_search(out, 42424242, 93, 15));
    if (!strcmp(at, "host")) {
        if (is("host_mode") || is("host_place")) {   // the first room of all is wrong
            SprbLobby l = {.epoch = 1, .mode = is("host_mode") ? SPRB_LOBBY_FRIENDS : SPRB_LOBBY_INVITE, .owner_id = M.self, .slot_count = SPRB_SLOTS};
            l.slots[is("host_place")] = M.self;
            emit(sprb_put_lobby(out, &l));
        }
        if (is("knock_early")) emit(sprd_put_player(out, SPRD_KNOCK, 77, 1));
        if (is("silent")) return 1;
    } else if (!strcmp(at, "join")) {
        if (is("knock_to_friend")) emit(sprd_put_player(out, SPRD_KNOCK, 77, 1));
        if (is("end_to_friend")) emit(sprd_put_player(out, SPRD_KNOCK_END, 77, 0));
        if (is("old_to_friend")) emit_status(SPRD_ST_OLD_INVITE, 1);
        if (is("refused_to_friend")) emit_status(SPRD_ST_INVITE_REFUSED, 0);
        if (is("code_too_big")) emit_status(SPRD_ST_WAITING, 1000000);
        if (is("friend_mode") || is("friend_place")) {
            SprbLobby l = {.epoch = 1, .mode = is("friend_mode") ? SPRB_LOBBY_FRIENDS : SPRB_LOBBY_INVITE, .owner_id = 5, .slot_count = SPRB_SLOTS};
            l.slots[is("friend_place") ? 2 : 0] = 5, l.slots[1] = M.self;
            emit(sprb_put_lobby(out, &l));
        }
        if (is("silent")) return 1;
        if (is("wait")) return emit_status(SPRD_ST_WAITING, 482913), 1;
        if (is("invite_to_friend")) {
            sprd_invite_write(&other, text);
            emit(sprd_put(out, SPRD_INVITE, text, SPRD_INVITE_LEN));
        }
    } else if (!strcmp(at, "room")) {
        if (is("knock_pair") || is("knock_many"))
            for (int i = 0; i < (is("knock_many") ? 4 : 2); i++) emit(sprd_put_player(out, SPRD_KNOCK, is("knock_many") ? 77 + (uint64_t)i : 77, 1));
        if (is("knock_self")) emit(sprd_put_player(out, SPRD_KNOCK, M.self, 1));
        if (is("knock_code")) emit(sprd_put_player(out, SPRD_KNOCK, 77, 1000000));
        if (is("knock_zero")) emit_raw(SPRD_KNOCK, b, 12);
        if (is("knock_end")) emit(sprd_put_player(out, SPRD_KNOCK_END, 77, 0));       // allowed: answers can cross
        if (is("status_role")) emit_status(SPRD_ST_WAITING, 5);
        if (is("status_unknown")) emit_status(9, 0);
        if (is("full_unasked")) emit_status(SPRD_ST_INVITES_FULL, 0);                 // allowed, says nothing new
        if (is("refused_unasked")) emit_status(SPRD_ST_INVITE_REFUSED, 0);
        if (is("old")) emit_status(SPRD_ST_OLD_INVITE, 2), emit_status(SPRD_ST_OLD_INVITE, 7);
        if (is("wrong_way")) emit(sprd_put_player(out, SPRD_REMOVE, 77, 0));
        if (is("short")) emit_raw(SPRD_KNOCK, b, 8);
        if (is("no_such_type")) emit_raw(0xaf, b, 4);
        if (is("room_code")) emit(sprb_put_code(out, SPRB_LOBBY_CODE, "K7M9P4X2QRTB"));
        if (is("hello_twice")) emit(sprb_put_u64(out, SPRB_HELLO_ACK, M.self));
        if (is("malformed")) raw("\xff\xff\xff\xff\0\0\0\0\0\0\0\0", 12);
        if (is("oversize")) { emit_raw(SPRB_RECV_MSG, b, 1); }
        if (is("epoch_back")) M.epoch = 3, emit_state(), M.epoch = 2, emit_state();
        if (is("epoch_zero")) M.epoch = 0, emit_state();
        if (is("friends_mode") || is("owner_moved")) {
            SprbLobby l = {.epoch = M.epoch + 1, .mode = is("friends_mode") ? SPRB_LOBBY_FRIENDS : SPRB_LOBBY_INVITE, .owner_id = M.self, .slot_count = SPRB_SLOTS};
            l.slots[is("owner_moved")] = M.self;
            emit(sprb_put_lobby(out, &l));
        }
        if (is("uninvited")) M.slot[1] = 77, M.epoch++, emit_state();   // allowed only while the question is off
        if (is("moved")) M.slot[2] = M.slot[0], M.slot[0] = 5, M.epoch++, emit_state();
        if (is("version")) sprb_put(out, SPRB_LOBBY_GONE, NULL, 0), sprb_w16(out + 4, 99), raw(out, SPRB_HEADER);
        if (is("invite_unasked")) {   // allowed, but nobody gets to see it
            sprd_invite_write(&other, text);
            emit(sprd_put(out, SPRD_INVITE, text, SPRD_INVITE_LEN));
        }
        if (is("visitor")) {   // somebody knocks who never sends a packet, for the menu's test
            M.f[0] = (Friend){.used = 1, .player = 77, .since = now_ms(), .seen = now_ms(), .port = 9, .code = 482913};
            emit(sprd_put_player(out, SPRD_KNOCK, 77, 482913));
        }
        if (is("gone")) emit(sprb_put(out, SPRB_LOBBY_GONE, NULL, 0));
        if (is("die")) quit(7);
    } else if (!strcmp(at, "invite")) {
        if (is("invite_full")) return emit_status(SPRD_ST_INVITES_FULL, 0), 1;
        if (is("invite_refused")) return emit_status(SPRD_ST_INVITE_REFUSED, 0), 1;
        if (is("invite_never")) return 1;
        if (is("invite_slow")) for (uint64_t end = now_ms() + 1200; now_ms() < end;) nap();   // time for a second wish
        if (is("invite_damaged") || is("invite_other")) {
            sprd_invite_write(&other, text);
            if (is("invite_damaged")) text[50] = text[50] == 'A' ? 'B' : 'A';
            return emit(sprd_put(out, SPRD_INVITE, text, SPRD_INVITE_LEN)), 1;
        }
    }
    return 0;
}

// ---- the game
static void leave(void) {
    if (M.host)
        for (int i = 0; i < FRIENDS; i++) { if (M.f[i].used) send_bye(M.f[i].port, BYE_CLOSED); }
    else if (M.open) send_bye(M.join.port, BYE_LEFT);
    quit(0);
}

static void new_invite(uint32_t kind, uint32_t addr, uint32_t port, uint32_t uses) {
    int open = 0;
    char text[SPRD_INVITE_LEN + 1];
    if (!sprd_endpoint_ok(kind, addr, port)) { emit_status(SPRD_ST_INVITE_REFUSED, 0); return; }
    for (int i = 1; i <= M.invites; i++) open += M.uses[i] != 0;
    if (fault_at("invite")) return;
    if (open >= 8 || M.invites == SPRD_INVITE_ID_MAX) { emit_status(SPRD_ST_INVITES_FULL, 0); return; }
    SprdInvite v = {.id = (uint8_t)++M.invites, .kind = (uint8_t)kind, .addr = addr, .port = (uint16_t)port};
    for (int i = 0; i < 4; i++) sprb_w64(v.secret + 8 * i, random64()), sprb_w64(v.host_key + 8 * i, random64());
    M.uses[v.id] = (uint8_t)uses, M.shared[v.id] = uses > 1;
    memcpy(M.secret[v.id], v.secret, 32);
    if (!sprd_invite_write(&v, text)) fail(SPRB_ERR_PROTOCOL);
    emit(sprd_put(out, SPRD_INVITE, text, SPRD_INVITE_LEN));
}

static int allowed(uint64_t player) {
    int ok = 0;
    for (uint32_t i = 0; i < M.allowed; i++) ok |= M.peer[i] == player;
    return ok && M.allowed_epoch == M.epoch;
}

static void deliver(uint64_t from, uint64_t to, const uint8_t *p, uint32_t len) {   // the host's part
    if (to == M.self) {
        if (allowed(from)) emit(sprb_put_data(out, SPRB_RECV_MSG, from, p, len));
        return;
    }
    Friend *f = by_player(to);
    if (f && f->in) send_to(f->port, P_DATA, from, p, len);
}

static void from_game(const Cmd *c) {
    const uint8_t *b = c->body;
    switch (c->type) {
    case SPRB_HELLO:
        if (is("silent_hello")) return;
        if (is("status_first")) emit_status(SPRD_ST_CONNECTING, 0);
        emit(sprb_put_u64(out, SPRB_HELLO_ACK, M.self));
        return;
    case SPRD_HOST:
        if (M.open || !sprd_port_ok(sprb_r32(b)) || sprb_r32(b + 4) > 1) fail(SPRB_ERR_PROTOCOL);
        if (fault_at("host")) return;
        M.host = M.open = M.in = 1;
        M.port = (uint16_t)sprb_r32(b);
        M.confirm = sprb_r32(b + 4) & SPRD_HOST_CONFIRM;
        if (!open_socket(M.port)) fail(SPRD_ERR_PORT_USED);
        M.slot[0] = M.self;
        M.epoch = 1;
        emit_state();
        M.opened = now_ms();
        return;
    case SPRD_JOIN:
        if (M.open || !sprd_invite_read((const char *)b, &M.join)) fail(SPRD_ERR_BAD_INVITE);
        if (fault_at("join")) return;
        if (!open_socket(0)) fail(SPRD_ERR_SOCKET);
        M.open = 1;
        M.began = M.seen = now_ms();
        emit_status(SPRD_ST_CONNECTING, 0);
        return;
    case SPRD_NEW_INVITE:
        if (sprb_r32(b + 12) - 1 >= SPRD_USES_MAX) emit_status(SPRD_ST_INVITE_REFUSED, 0);
        else if (M.host) new_invite(sprb_r32(b), sprb_r32(b + 4), sprb_r32(b + 8), sprb_r32(b + 12));
        return;
    case SPRD_ANSWER: {
        Friend *f = by_player(sprb_r64(b));
        if (!f || f->in) return;
        if (sprb_r32(b + 8)) admit(f);
        else send_bye(f->port, BYE_REFUSED), drop(f);
        return;
    }
    case SPRD_REMOVE: {
        Friend *f = by_player(sprb_r64(b));
        if (f && f->in) send_bye(f->port, BYE_REMOVED), drop(f);
        return;
    }
    case SPRD_SET_CONFIRM: M.confirm = sprb_r32(b) != 0; return;
    case SPRB_SET_ALLOWED_PEERS:
        M.allowed_epoch = sprb_r32(b);
        M.allowed = sprb_r32(b + 4);
        for (uint32_t i = 0; i < SPRB_SLOTS - 1; i++) M.peer[i] = sprb_r64(b + 8 + 8 * i);
        if (M.allowed > SPRB_SLOTS - 1) fail(SPRB_ERR_PROTOCOL);
        return;
    case SPRB_SEND_UNRELIABLE:
        if (!M.in || !allowed(sprb_r64(b))) return;
        if (M.host) deliver(M.self, sprb_r64(b), b + 8, c->len - 8);
        else send_to(M.join.port, P_DATA, sprb_r64(b), b + 8, c->len - 8);
        return;
    case SPRB_LEAVE_LOBBY: leave(); return;
    case SPRB_SHUTDOWN:
        if (is("hang")) for (;;) nap();
        leave();
        return;
    default: fail(SPRB_ERR_PROTOCOL);
    }
}

// ---- the other stand-ins
static void knock(uint64_t player, uint16_t port, const uint8_t *b, uint64_t now) {
    Friend *f = by_player(player);
    if (f) {
        f->seen = now;
        if (!f->in) {
            uint8_t code[4];
            sprb_w32(code, f->code);
            send_to(f->port, P_WAIT, 0, code, 4);
        }
        return;
    }
    if (!b[0] || b[0] > M.invites || memcmp(b + 1, M.secret[b[0]], 32)) return;
    if (!M.uses[b[0]]) {
        if (now - M.old_at >= 1000) M.old_at = now, emit_status(SPRD_ST_OLD_INVITE, ++M.old);
        return;
    }
    for (int i = 0; i < FRIENDS && !f; i++)
        if (!M.f[i].used) f = &M.f[i];
    if (!f) { send_bye(port, BYE_FULL); return; }
    M.uses[b[0]]--;
    *f = (Friend){.used = 1, .player = player, .since = now, .seen = now, .port = port,
                  .code = (uint32_t)((player * 0x9e3779b97f4a7c15u >> 20) % 1000000)};
    if (M.confirm || M.shared[b[0]]) emit(sprd_put_player(out, SPRD_KNOCK, player, f->code));
    else admit(f);
}

static void from_net(void) {
    uint8_t p[HEAD + SPRB_DATA_MAX + 1];
    for (;;) {
        struct sockaddr_in a = {0};
        AddrLen n = sizeof a;
        long r = (long)recvfrom(M.s, (char *)p, sizeof p, 0, (struct sockaddr *)&a, &n);
        uint64_t now = now_ms(), who;
        if (r < 0) return;
        if (r < HEAD || r > HEAD + SPRB_DATA_MAX || sprb_r32(p) != MAGIC || a.sin_addr.s_addr != htonl(INADDR_LOOPBACK) ||
            mock_blocked(now))
            continue;
        uint16_t port = ntohs(a.sin_port);
        const uint8_t *b = p + HEAD;
        uint32_t len = (uint32_t)r - HEAD;
        who = sprb_r64(p + 8);
        if (M.host) {
            if (p[4] == P_KNOCK && len == 33) knock(who, port, b, now);
            for (int i = 0; i < FRIENDS; i++) {
                Friend *f = &M.f[i];
                if (!f->used || f->port != port) continue;
                f->seen = now;
                if (p[4] == P_DATA && f->in && len) deliver(f->player, who, b, len);
                else if (p[4] == P_BYE) {
                    if (!f->in) emit(sprd_put_player(out, SPRD_KNOCK_END, f->player, 0));
                    drop(f);
                }
            }
            continue;
        }
        if (port != M.join.port) continue;
        M.seen = now;
        if (p[4] == P_WAIT && len == 4 && !M.waiting) M.waiting = 1, emit_status(SPRD_ST_WAITING, sprb_r32(b));
        else if (p[4] == P_ROOM && len == 4 + 8 * SPRB_SLOTS && sprb_r32(b) > M.epoch) {
            M.epoch = sprb_r32(b);
            for (int i = 0; i < SPRB_SLOTS; i++) M.slot[i] = sprb_r64(b + 4 + 8 * i);
            if (!M.in) M.in = 1, M.opened = now;
            emit_state();
        } else if (p[4] == P_DATA && M.in && len && allowed(who)) emit(sprb_put_data(out, SPRB_RECV_MSG, who, b, len));
        else if (p[4] == P_BYE && len == 1) {
            if (b[0] == BYE_CLOSED) emit(sprb_put(out, SPRB_LOBBY_GONE, NULL, 0)), quit(0);
            fail(b[0] == BYE_FULL ? SPRD_ERR_FULL : b[0] == BYE_REFUSED ? SPRD_ERR_REFUSED : SPRD_ERR_REMOVED);
        }
    }
}

static void tick(uint64_t now) {
    if (M.in && now - M.state_at >= 100) emit_state();
    if (M.in && !M.fired && now - M.opened >= 300) M.fired = 1, fault_at("room");
    if (mock_blocked(now)) {   // a break is no reason to give anybody up
        M.seen = now;
        for (int i = 0; i < FRIENDS; i++) M.f[i].seen = now;
        return;
    }
    if (M.host) {
        for (int i = 0; i < FRIENDS; i++) {
            Friend *f = &M.f[i];
            if (!f->used) continue;
            int late = !f->in && now - f->since >= env_ms("SPR_TEST_KNOCK_MS", 60000);
            if (!late && now - f->seen < LOST_MS) continue;
            if (late) send_bye(f->port, BYE_REFUSED);
            emit(!f->in ? sprd_put_player(out, SPRD_KNOCK_END, f->player, 0) : sprb_put_u64(out, SPRB_PEER_LOST, f->player));
            drop(f);
        }
        if (now - M.sent >= 100) M.sent = now, send_room();
    } else {
        if (now - M.sent >= 50) {
            uint8_t b[33];
            b[0] = M.join.id;
            memcpy(b + 1, M.join.secret, 32);
            M.sent = now;
            send_to(M.join.port, P_KNOCK, M.self, b, sizeof b);
        }
        if (!M.in && !M.waiting && now - M.began >= env_ms("SPR_TEST_GIVE_UP_MS", 10000)) fail(SPRD_ERR_NO_ANSWER);
        if ((M.in || M.waiting) && now - M.seen >= LOST_MS) fail(SPRD_ERR_LOST);
    }
}

int main(int argc, char **argv) {
    if (argc != 2 || strcmp(argv[1], SPRB_ARGUMENT)) return 2;
    if (getenv("SPR_TEST_FAULT")) fault = getenv("SPR_TEST_FAULT");
#ifdef _WIN32
    WSADATA w;
    if (_setmode(0, _O_BINARY) < 0 || _setmode(1, _O_BINARY) < 0 || WSAStartup(MAKEWORD(2, 2), &w)) return 3;
    CloseHandle(CreateThread(NULL, 0, read_thread, NULL, 0, NULL));
#else
    pthread_t t;
    signal(SIGPIPE, SIG_IGN);
    if (pthread_create(&t, NULL, read_thread, NULL)) return 3;
#endif
    M.s = NO_SOCKET;
    M.self = random64() | 1;
    for (;;) {
        int over = __atomic_load_n(&ended, __ATOMIC_ACQUIRE);
        while (got_at != __atomic_load_n(&put_at, __ATOMIC_ACQUIRE)) {
            from_game(&ring[got_at % RING]);
            __atomic_store_n(&got_at, got_at + 1, __ATOMIC_RELEASE);
        }
        if (over) leave();
        if (M.open) {
            from_net();
            tick(now_ms());
        }
        nap();
    }
}
