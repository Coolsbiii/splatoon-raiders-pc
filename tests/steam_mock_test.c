// Unit and loopback smoke tests for runtime/platform/lan_router.c and SteamNetOps (steam_net_abi.h).
#define SM_TEST 1

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *mock_lobby;
static const char *mock_peer;
static const char *mock_ports;

const char *cfg_get(const char *name) {
    if (!strcmp(name, "TOTK_LAN_MOCK_LOBBY")) return mock_lobby;
    if (!strcmp(name, "TOTK_LAN_MOCK_PEER")) return mock_peer;
    if (!strcmp(name, "TOTK_LAN_MOCK_PORTS")) return mock_ports;
    return NULL;
}

#include "../runtime/platform/lan_router.c"

#define CHECK(x) do { \
    if (!(x)) { \
        fprintf(stderr, "line %d failed: %s\n", __LINE__, #x); \
        exit(1); \
    } \
} while (0)

static const uint64_t ids[4] = {
    UINT64_C(0x1000000000000042),
    UINT64_C(0x2000000000000042),
    UINT64_C(0x3000000000000042),
    UINT64_C(0x4000000000000042)
};

static LanNet get_net(uint64_t id) {
    LanNet n;
    CHECK(sm_net(id, &n));
    CHECK(lan_net_ok(&n));
    CHECK(lan_private(n.addr));
    CHECK(n.mask == 0xffff0000u);
    CHECK(n.gateway == 0x0af00001u);
    CHECK(lan_broadcast(&n) == 0x0af0ffffu);
    CHECK(sm_id(n.addr) == id);
    return n;
}

static LanSock bound(const LanNet *n, uint16_t port, int reuse) {
    LanSock s;
    CHECK(!sm_open(n, &s));
    if (reuse) CHECK(!sm_reuse(s));
    CHECK(!sm_bind(s, n, &port));
    CHECK(port);
    return s;
}

static int receive_packet(LanSock s, const LanNet *n, void *buf, size_t size,
                          uint32_t *from, uint16_t *port, uint32_t timeout) {
    if (!sm_wait(s, timeout)) return -LAN_EAGAIN;
    return sm_recv(s, n, buf, size, from, port);
}

static void expect_packet(LanSock s, const LanNet *n, const char *text, uint32_t addr, uint16_t source_port) {
    char buf[128];
    uint32_t from = 0;
    uint16_t port = 0;
    size_t len = strlen(text);

    CHECK(receive_packet(s, n, buf, sizeof buf, &from, &port, 1000) == (int)len);
    CHECK(!memcmp(buf, text, len));
    CHECK(from == addr);
    CHECK(port == source_port);
}

static void empty_socket(LanSock s, const LanNet *n) {
    char buf[16];
    uint32_t from = 0;
    uint16_t port = 0;
    CHECK(!sm_wait(s, 0));
    CHECK(sm_recv(s, n, buf, sizeof buf, &from, &port) == -LAN_EAGAIN);
}

static void mapping(void) {
    for (unsigned count = 2; count <= 4; count++) {
        uint32_t expected[4] = {0};

        CHECK(!sm_bus(ids, count));
        for (unsigned i = 0; i < count; i++) {
            LanNet n = get_net(ids[i]);
            expected[i] = n.addr;
            CHECK(n.addr == SM_BASE + 2 + i);
            for (unsigned j = 0; j < i; j++)
                CHECK(expected[j] != expected[i]);
        }
        sm_stop();

        // All IDs share their low bits. Enumeration order must not change any assignment.
        for (unsigned shift = 0; shift < count; shift++) {
            uint64_t order[4];
            for (unsigned i = 0; i < count; i++)
                order[i] = ids[(count - 1 - i + shift) % count];

            CHECK(!sm_bus(order, count));
            for (unsigned i = 0; i < count; i++)
                CHECK(get_net(ids[i]).addr == expected[i]);
            sm_stop();
        }
    }

    uint64_t duplicate[] = {ids[0], ids[0]};
    uint64_t zero[] = {ids[0], 0};

    CHECK(sm_bus(duplicate, 2) == -LAN_EINVAL);
    CHECK(sm_bus(zero, 2) == -LAN_EINVAL);
    CHECK(sm_bus(ids, 1) == -LAN_EINVAL);
    CHECK(sm_bus(ids, 5) == -LAN_EINVAL);
}

static void discovery_and_session(void) {
    CHECK(!sm_bus(ids, 4));

    LanNet n[4];
    LanSock discovery[4], session[4];

    for (unsigned i = 0; i < 4; i++) {
        n[i] = get_net(ids[i]);
        discovery[i] = bound(&n[i], 35000, 1);
        session[i] = bound(&n[i], 49152, 0);
    }

    LanSock second = bound(&n[0], 35000, 1);
    LanSock conflict;
    uint16_t port = 35000;
    CHECK(!sm_open(&n[0], &conflict));
    CHECK(sm_bind(conflict, &n[0], &port) == -LAN_EADDRINUSE);
    sm_close(conflict);

    CHECK(sm_send(discovery[1], &n[1], "room?", 5, UINT32_MAX, 35000) == 5);

    expect_packet(discovery[0], &n[0], "room?", n[1].addr, 35000);
    expect_packet(second, &n[0], "room?", n[1].addr, 35000);
    expect_packet(discovery[2], &n[2], "room?", n[1].addr, 35000);
    expect_packet(discovery[3], &n[3], "room?", n[1].addr, 35000);
    empty_socket(discovery[1], &n[1]);

    CHECK(sm_send(discovery[0], &n[0], "here", 4, n[1].addr, 35000) == 4);
    expect_packet(discovery[1], &n[1], "here", n[0].addr, 35000);

    CHECK(sm_send(session[1], &n[1], "join", 4, n[0].addr, 49152) == 4);
    expect_packet(session[0], &n[0], "join", n[1].addr, 49152);

    CHECK(sm_send(session[0], &n[0], "accepted", 8, n[1].addr, 49152) == 8);
    expect_packet(session[1], &n[1], "accepted", n[0].addr, 49152);

    empty_socket(session[2], &n[2]);
    empty_socket(session[3], &n[3]);

    CHECK(sm_send(discovery[3], &n[3], "again", 5, 0x0af0ffffu, 35000) == 5);

    expect_packet(discovery[0], &n[0], "again", n[3].addr, 35000);
    expect_packet(second, &n[0], "again", n[3].addr, 35000);
    expect_packet(discovery[1], &n[1], "again", n[3].addr, 35000);
    expect_packet(discovery[2], &n[2], "again", n[3].addr, 35000);
    empty_socket(discovery[3], &n[3]);

    // A unicast to a shared port reaches one listener.
    CHECK(sm_send(discovery[1], &n[1], "one", 3, n[0].addr, 35000) == 3);
    CHECK(sm_wait(discovery[0], 0) + sm_wait(second, 0) == 1);

    sm_stop();
}

static void migration(void) {
    CHECK(!sm_bus(ids, 4));

    LanNet n[4];
    LanSock sockets[4];

    for (unsigned i = 0; i < 4; i++) {
        n[i] = get_net(ids[i]);
        sockets[i] = bound(&n[i], 49152, 0);
    }

    // Leave a packet in a survivor's queue before removing the host.
    CHECK(sm_send(sockets[0], &n[0], "old", 3, n[1].addr, 49152) == 3);

    CHECK(!sm_leave(ids[0]));
    CHECK(!sm_id(n[0].addr));

    LanNet gone;
    CHECK(!sm_net(ids[0], &gone));
    CHECK(sm_send(sockets[0], &n[0], "x", 1, n[1].addr, 49152) == -SM_EBADF);
    CHECK(sm_send(sockets[1], &n[1], "x", 1, n[0].addr, 49152) == -LAN_ENETUNREACH);
    empty_socket(sockets[1], &n[1]);

    for (unsigned i = 1; i < 4; i++) {
        CHECK(get_net(ids[i]).addr == n[i].addr);
        CHECK(sm_id(n[i].addr) == ids[i]);
    }

    CHECK(sm_send(sockets[2], &n[2], "new host", 8, n[1].addr, 49152) == 8);
    expect_packet(sockets[1], &n[1], "new host", n[2].addr, 49152);

    CHECK(sm_send(sockets[1], &n[1], "resume", 6, UINT32_MAX, 49152) == 6);
    expect_packet(sockets[2], &n[2], "resume", n[1].addr, 49152);
    expect_packet(sockets[3], &n[3], "resume", n[1].addr, 49152);

    sm_stop();
}

static void negative_cases(void) {
    CHECK(!sm_bus(ids, 2));

    LanNet a = get_net(ids[0]);
    LanNet b = get_net(ids[1]);
    LanSock x = bound(&a, 49152, 0);
    LanSock y = bound(&b, 49152, 0);

    static const uint32_t rejected[] = {
        0x08080808u,
        0xc0a80105u,
        0x7f000001u,
        0x0af00000u,
        0x0af00001u,
        0x0af01234u,
        0x0af10002u,
        0,
        0xe00000fbu
    };

    for (size_t i = 0; i < sizeof rejected / sizeof *rejected; i++) {
        CHECK(sm_send(x, &a, "x", 1, rejected[i], 49152) == -LAN_ENETUNREACH);
    }

    CHECK(sm_send(x, &a, "x", SM_MAX_PAYLOAD + 1u, b.addr, 49152) == -LAN_EMSGSIZE);
    CHECK(sm_send(x, &a, "x", SIZE_MAX, b.addr, 49152) == -LAN_EMSGSIZE);
    CHECK(sm_send(x, &a, "x", 1, b.addr, 0) == -LAN_EINVAL);
    CHECK(sm_send(x, &b, "x", 1, b.addr, 49152) == -LAN_EADDRNOTAVAIL);
    empty_socket(y, &b);

    unsigned char frame[SM_HEADER + 1] = {
        SM_MAGIC, SM_VERSION,
        0xc0, 0x00,
        0xc0, 0x00,
        0, 1,
        0, 0, 0, 1,
        'x'
    };

    plat_mutex_lock(&lock);

    deliver(1, UINT64_C(0xdeadbeef), frame, sizeof frame);

    for (size_t i = 0; i < SM_HEADER; i++)
        deliver(1, ids[0], frame, i);

    frame[0] = 0;
    deliver(1, ids[0], frame, sizeof frame);
    frame[0] = SM_MAGIC;

    frame[1] = 0x30;
    deliver(1, ids[0], frame, sizeof frame);
    frame[1] = SM_VERSION;

    write16(frame + 6, 2);
    deliver(1, ids[0], frame, sizeof frame);
    write16(frame + 6, 1);

    write16(frame + 2, 0);
    deliver(1, ids[0], frame, sizeof frame);
    write16(frame + 2, 49152);

    write16(frame + 4, 0);
    deliver(1, ids[0], frame, sizeof frame);
    write16(frame + 4, 49152);

    // The decoder must reject the length before touching the payload.
    deliver(1, ids[0], frame, SM_HEADER + SM_MAX_PAYLOAD + 1u);

    plat_mutex_unlock(&lock);

    SmWireStats stats;
    sm_wire_stats(&stats);
    CHECK(stats.rejected_sender == 1);
    CHECK(stats.rejected_frame == SM_HEADER + 6);
    empty_socket(y, &b);

    // A valid packet must still be accepted after malformed traffic.
    CHECK(sm_send(x, &a, "good", 4, b.addr, 49152) == 4);
    expect_packet(y, &b, "good", a.addr, 49152);

    sm_stop();
}

static void loopback_filter(void) {
    // Exercise the wire decoder without creating an OS socket.
    CHECK(!sm_bus(ids, 2));

    LanNet b = get_net(ids[1]);
    LanSock y = bound(&b, 49152, 0);

    unsigned char data[SM_ENVELOPE + SM_HEADER + 1] = {0};
    unsigned char *f = data + SM_ENVELOPE;
    f[0] = SM_MAGIC;
    f[1] = SM_VERSION;
    write16(f + 2, 49152);
    write16(f + 4, 49152);
    write16(f + 6, 1);
    write32(f + 8, 1);
    f[SM_HEADER] = 'x';

    struct sockaddr_in a = loop_address(47180);

    plat_mutex_lock(&lock);

    room.self = 1;
    room.loop_count = 2;
    room.loop_self = 1;
    room.loop_ids[0] = ids[0];
    room.loop_ids[1] = ids[1];
    room.loop_ports[0] = 47180;
    room.loop_ports[1] = 47181;
    memcpy(room.envelope, "local-test", 10);
    memcpy(data, room.envelope, SM_ENVELOPE);

    struct sockaddr_in foreign = loop_address(47180);
    unsigned char bad_address[4] = {127, 0, 0, 2};
    memcpy(&foreign.sin_addr.s_addr, bad_address, sizeof bad_address);
    wire_ingress(&foreign, data, sizeof data);

    struct sockaddr_in unknown = loop_address(47182);
    wire_ingress(&unknown, data, sizeof data);

    struct sockaddr_in self = loop_address(47181);
    wire_ingress(&self, data, sizeof data);

    data[0] ^= 1;
    wire_ingress(&a, data, sizeof data);
    data[0] ^= 1;

    wire_ingress(&a, data, SM_ENVELOPE + SM_HEADER - 1);

    plat_mutex_unlock(&lock);

    SmWireStats stats;
    sm_wire_stats(&stats);
    CHECK(stats.rejected_sender == 3);
    CHECK(stats.rejected_lobby == 1);
    CHECK(stats.rejected_frame == 1);
    empty_socket(y, &b);

    plat_mutex_lock(&lock);
    wire_ingress(&a, data, sizeof data);
    plat_mutex_unlock(&lock);

    expect_packet(y, &b, "x", get_net(ids[0]).addr, 49152);

    sm_stop();
}

static void queue_and_sizes(void) {
    CHECK(!sm_bus(ids, 3));
    LanNet a = get_net(ids[0]);
    LanNet b = get_net(ids[1]);
    LanNet c = get_net(ids[2]);
    LanSock x = bound(&a, 49152, 0);
    LanSock y = bound(&b, 49152, 0);
    LanSock z = bound(&c, 49152, 0);

    // One flooding sender hits the per-peer limit without starving another peer (A2).
    for (unsigned i = 0; i < SM_PEER_QUEUE + 20; i++) {
        unsigned char value = (unsigned char)i;
        CHECK(sm_send(x, &a, &value, 1, b.addr, 49152) == 1);
    }
    CHECK(sm_send(z, &c, "Q", 1, b.addr, 49152) == 1);

    SmStats stats;
    CHECK(sm_stats(y, &stats));
    CHECK(stats.queued == SM_PEER_QUEUE + 1);
    CHECK(stats.bytes == SM_PEER_QUEUE + 1);
    CHECK(stats.dropped_full == 20);

    uint32_t from = 0;
    uint16_t port = 0;

    for (unsigned i = 0; i < SM_PEER_QUEUE; i++) {
        unsigned char value = 0;
        CHECK(sm_recv(y, &b, &value, 1, &from, &port) == 1);
        CHECK(value == (unsigned char)i);
        CHECK(from == a.addr && port == 49152);
    }
    unsigned char quiet = 0;
    CHECK(sm_recv(y, &b, &quiet, 1, &from, &port) == 1);
    CHECK(quiet == 'Q' && from == c.addr && port == 49152);
    empty_socket(y, &b);

    unsigned char *large = malloc(SM_MAX_PAYLOAD);
    CHECK(large);
    memset(large, 0x5a, SM_MAX_PAYLOAD);

    for (unsigned i = 0; i < 8; i++) {
        CHECK(sm_send(x, &a, large, SM_MAX_PAYLOAD, b.addr, 49152) == SM_MAX_PAYLOAD);
    }

    CHECK(sm_stats(y, &stats));
    CHECK(stats.queued == SM_QUEUE_BYTES / SM_MAX_PAYLOAD);
    CHECK(stats.bytes <= SM_QUEUE_BYTES);
    CHECK(stats.dropped_full == 20 + 8 - SM_QUEUE_BYTES / SM_MAX_PAYLOAD);

    // Growing the receive buffer allows more bytes, and a smaller request never shrinks it.
    CHECK(!sm_buffer(y, 1, 512 * 1024));
    CHECK(!sm_buffer(y, 1, 1024));
    while (sm_wait(y, 0)) {
        unsigned char small[4];
        CHECK(sm_recv(y, &b, small, sizeof small, &from, &port) == 4);
        CHECK(small[0] == 0x5a && small[3] == 0x5a);
    }
    for (unsigned i = 0; i < 8; i++) {
        CHECK(sm_send(x, &a, large, SM_MAX_PAYLOAD, b.addr, 49152) == SM_MAX_PAYLOAD);
    }
    CHECK(sm_stats(y, &stats));
    CHECK(stats.queued == (512 * 1024) / SM_MAX_PAYLOAD);
    while (sm_wait(y, 0)) {
        unsigned char small[4];
        CHECK(sm_recv(y, &b, small, sizeof small, &from, &port) == 4);
    }
    CHECK(sm_stats(y, &stats));
    CHECK(!stats.queued && !stats.bytes);

    CHECK(sm_send(x, &a, NULL, 0, b.addr, 49152) == 0);
    CHECK(sm_wait(y, 100));
    CHECK(sm_recv(y, &b, NULL, 0, &from, &port) == 0);
    CHECK(from == a.addr && port == 49152);

    // Closing a socket must release every remaining queued allocation.
    CHECK(sm_send(x, &a, large, SM_MAX_PAYLOAD, b.addr, 49152) == SM_MAX_PAYLOAD);
    sm_close(y);
    CHECK(!sm_stats(y, &stats));

    free(large);
    sm_stop();
}

typedef struct {
    LanSock socket;
    LanNet net;
    int ready;
    int result;
    unsigned char byte;
} WaitCall;

static void blocking_receive(void *arg) {
    WaitCall *w = arg;
    uint32_t from = 0;
    uint16_t port = 0;

    w->result = sm_recv(w->socket, &w->net, &w->byte, 1, &from, &port);

    if (w->result == -LAN_EAGAIN) {
        w->ready = sm_wait(w->socket, 10000);
        w->result = sm_recv(w->socket, &w->net, &w->byte, 1, &from, &port);
    }
}

static void wait_until_asleep(void) {
    uint64_t end = plat_now_ms() + 2000;
    for (;;) {
        plat_mutex_lock(&lock);
        unsigned n = sleepers;
        plat_mutex_unlock(&lock);
        if (n) return;
        CHECK(plat_now_ms() < end);
        plat_sleep_ms(1);
    }
}

static void wakeups(void) {
    CHECK(!sm_bus(ids, 2));

    LanNet a = get_net(ids[0]);
    LanNet b = get_net(ids[1]);
    LanSock x = bound(&a, 49152, 0);
    LanSock y = bound(&b, 49152, 0);

    WaitCall w = {.socket = y, .net = b};
    PlatThread *t = plat_thread_new(blocking_receive, &w, "packet wait");
    CHECK(t);
    wait_until_asleep();

    CHECK(sm_send(x, &a, "x", 1, b.addr, 49152) == 1);
    CHECK(plat_thread_join_ns(t, UINT64_C(2000000000)));
    CHECK(w.ready == 1 && w.result == 1 && w.byte == 'x');

    // Permanent wake (LanTransport.wake): wait returns 1 immediately while recv returns EAGAIN.
    w = (WaitCall){.socket = y, .net = b};
    t = plat_thread_new(blocking_receive, &w, "wake wait");
    CHECK(t);
    wait_until_asleep();
    sm_wake(y);
    CHECK(plat_thread_join_ns(t, UINT64_C(2000000000)));
    CHECK(w.ready == 1 && w.result == -LAN_EAGAIN);
    CHECK(sm_wait(y, 5000) == 1);
    sm_close(y);

    y = bound(&b, 49152, 0);
    w = (WaitCall){.socket = y, .net = b};
    t = plat_thread_new(blocking_receive, &w, "close wait");
    CHECK(t);
    wait_until_asleep();

    sm_close(y);

    // Reuse the underlying socket slot before the old waiter returns.
    LanSock replacement = bound(&b, 49152, 0);
    CHECK(replacement != y);

    CHECK(sm_send(x, &a, "z", 1, b.addr, 49152) == 1);
    CHECK(plat_thread_join_ns(t, UINT64_C(2000000000)));
    CHECK(!w.ready && w.result == -SM_EBADF);
    expect_packet(replacement, &b, "z", a.addr, 49152);

    w = (WaitCall){.socket = replacement, .net = b};
    t = plat_thread_new(blocking_receive, &w, "cancel wait");
    CHECK(t);
    wait_until_asleep();

    sm_cancel(replacement);
    CHECK(plat_thread_join_ns(t, UINT64_C(2000000000)));
    CHECK(!w.ready && w.result == -SM_EBADF);
    sm_close(replacement);

    y = bound(&b, 49152, 0);
    w = (WaitCall){.socket = y, .net = b};
    t = plat_thread_new(blocking_receive, &w, "shutdown wait");
    CHECK(t);
    wait_until_asleep();

    sm_stop();
    CHECK(plat_thread_join_ns(t, UINT64_C(2000000000)));
    CHECK(!w.ready && w.result == -SM_EBADF);
}

// ---- SteamNetOps contract & LanTransport registry test

typedef struct {
    PlatMutex m;
    PlatCond c;
    int inited, shutdown_calls;
    SteamNetId local_id;
    SteamNetId members[8];
    int member_count;
    SteamNetFilter filter;
    void *filter_user;
    int pending_ev;
    int force_toobig;
    // One inbound queue slot for testing recv + filter + send echo.
    int has_in;
    SteamNetId in_from;
    unsigned char in_buf[128];
    uint32_t in_len;
    SteamNetId last_sent_to;
    uint32_t last_sent_len;
} FakeSteam;

static int32_t fs_init(void *ctx, char *why, uint32_t cap) {
    FakeSteam *f = ctx;
    (void)why; (void)cap;
    plat_mutex_lock(&f->m);
    f->inited = 1;
    plat_mutex_unlock(&f->m);
    return STEAM_NET_OK;
}
static void fs_shutdown(void *ctx) {
    FakeSteam *f = ctx;
    plat_mutex_lock(&f->m);
    f->inited = 0;
    f->shutdown_calls++;
    plat_mutex_unlock(&f->m);
}
static int32_t fs_local(void *ctx, SteamNetId *out) {
    FakeSteam *f = ctx;
    *out = f->local_id;
    return STEAM_NET_OK;
}
static int32_t fs_members(void *ctx, SteamNetId *out, int32_t cap) {
    FakeSteam *f = ctx;
    plat_mutex_lock(&f->m);
    int n = f->member_count < cap ? f->member_count : cap;
    for (int i = 0; i < n; i++) out[i] = f->members[i];
    int total = f->member_count;
    plat_mutex_unlock(&f->m);
    return total;
}
static int32_t fs_send(void *ctx, SteamNetId to, const void *p, uint32_t len) {
    FakeSteam *f = ctx;
    (void)p;
    plat_mutex_lock(&f->m);
    f->last_sent_to = to;
    f->last_sent_len = len;
    plat_mutex_unlock(&f->m);
    return STEAM_NET_OK;
}
static int32_t fs_recv(void *ctx, SteamNetId *from, void *p, uint32_t cap) {
    FakeSteam *f = ctx;
    plat_mutex_lock(&f->m);
    if (f->force_toobig) {
        f->force_toobig = 0;
        plat_mutex_unlock(&f->m);
        return STEAM_NET_ETOOBIG;
    }
    if (!f->has_in) {
        plat_mutex_unlock(&f->m);
        return STEAM_NET_EAGAIN;
    }
    SteamNetId s = f->in_from;
    uint32_t len = f->in_len;
    SteamNetFilter flt = f->filter;
    void *u = f->filter_user;
    if (len > cap) {
        f->has_in = 0;
        plat_mutex_unlock(&f->m);
        return STEAM_NET_ETOOBIG;
    }
    memcpy(p, f->in_buf, len);
    f->has_in = 0;
    plat_mutex_unlock(&f->m);
    if (!flt || !flt(u, s)) return STEAM_NET_EAGAIN;
    *from = s;
    return (int32_t)len;
}
static int32_t fs_poll(void *ctx, uint32_t ms) {
    FakeSteam *f = ctx;
    plat_mutex_lock(&f->m);
    if (!f->has_in && !f->pending_ev) plat_cond_wait_ms(&f->c, &f->m, ms);
    int ev = f->pending_ev;
    f->pending_ev = 0;
    plat_mutex_unlock(&f->m);
    return ev;
}
static int32_t fs_filter(void *ctx, SteamNetFilter filter, void *user) {
    FakeSteam *f = ctx;
    plat_mutex_lock(&f->m);
    f->filter = filter;
    f->filter_user = user;
    plat_mutex_unlock(&f->m);
    return STEAM_NET_OK;
}

static void steam_ops_contract(void) {
    const LanTransport *t = lan_transport("steam_mock");
    CHECK(t && !strcmp(t->name, "steam_mock"));
    CHECK(lan_transport("lan") && !strcmp(lan_transport("lan")->name, "lan"));
    CHECK(lan_transport("unknown") == NULL);

    // Without mock settings, steam_mock find() must fail cleanly with a reason.
    LanNet n = {0};
    char why[128] = "";
    CHECK(!t->find(&n, 0, why, sizeof why) && *why);

    FakeSteam fs = {
        .local_id = ids[0],
        .members = {ids[0], ids[1]},
        .member_count = 2,
    };
    SteamNetOps ops = {
        .abi = STEAM_NET_ABI,
        .size = offsetof(SteamNetOps, get_slot_map),
        .ctx = &fs,
        .init = fs_init,
        .shutdown = fs_shutdown,
        .get_local_id = fs_local,
        .get_lobby_members = fs_members,
        .send_unreliable = fs_send,
        .recv_message = fs_recv,
        .poll_callbacks = fs_poll,
        .set_session_filter = fs_filter,
    };
    CHECK(steam_net_ops_ok(&ops) && !steam_net_has_slots(&ops));
    CHECK(!sm_attach_ops(&ops, &n, why, sizeof why));
    CHECK(n.addr == SM_BASE + 2);

    LanSock s = bound(&n, 49152, 0);
    // Outbound unicast reaches SteamNetOps.send_unreliable with the peer's SteamNetId.
    CHECK(sm_send(s, &n, "hi", 2, SM_BASE + 3, 49152) == 2);
    plat_mutex_lock(&fs.m);
    CHECK(fs.last_sent_to == ids[1] && fs.last_sent_len == SM_HEADER + 2);
    // Inject a valid v2 frame from peer ids[1].
    fs.in_from = ids[1];
    fs.in_buf[0] = SM_MAGIC;
    fs.in_buf[1] = SM_VERSION;
    write16(fs.in_buf + 2, 49152);
    write16(fs.in_buf + 4, 49152);
    write16(fs.in_buf + 6, 3);
    write32(fs.in_buf + 8, 1);
    memcpy(fs.in_buf + SM_HEADER, "hey", 3);
    fs.in_len = SM_HEADER + 3;
    fs.has_in = 1;
    plat_cond_broadcast(&fs.c);
    plat_mutex_unlock(&fs.m);
    expect_packet(s, &n, "hey", SM_BASE + 3, 49152);

    // Inject a frame from a stranger: filter must reject it.
    plat_mutex_lock(&fs.m);
    fs.in_from = UINT64_C(0x9999999999999999);
    fs.has_in = 1;
    plat_cond_broadcast(&fs.c);
    plat_mutex_unlock(&fs.m);
    plat_sleep_ms(30);
    empty_socket(s, &n);

    // EV_MEMBERS with 5 lobby members (roster member ids[1] at index 4) must NOT evict ids[1] (A1).
    plat_mutex_lock(&fs.m);
    fs.members[0] = UINT64_C(0x5000000000000042);
    fs.members[1] = UINT64_C(0x6000000000000042);
    fs.members[2] = UINT64_C(0x7000000000000042);
    fs.members[3] = ids[0];
    fs.members[4] = ids[1];
    fs.member_count = 5;
    fs.pending_ev = STEAM_NET_EV_MEMBERS;
    plat_cond_broadcast(&fs.c);
    plat_mutex_unlock(&fs.m);
    plat_sleep_ms(30);
    CHECK(sm_id(SM_BASE + 3) == ids[1]);
    CHECK(sm_send(s, &n, "ok", 2, SM_BASE + 3, 49152) == 2);

    // ETOOBIG from recv_message increments rejected_frame and keeps the pump alive.
    plat_mutex_lock(&fs.m);
    fs.force_toobig = 1;
    plat_cond_broadcast(&fs.c);
    plat_mutex_unlock(&fs.m);
    uint64_t end_big = plat_now_ms() + 1000;
    for (;;) {
        SmWireStats ws_now;
        sm_wire_stats(&ws_now);
        if (ws_now.rejected_frame >= 1) break;
        CHECK(plat_now_ms() < end_big);
        plat_sleep_ms(5);
    }

    // Blocked receiver must wake and receive -LAN_ENETDOWN when EV_MEMBERS drops self (or EV_LOBBY_GONE fires) (A1, A4).
    WaitCall blocked = {.socket = s, .net = n};
    PlatThread *wt = plat_thread_new(blocking_receive, &blocked, "lobby gone wait");
    CHECK(wt);
    wait_until_asleep();
    plat_mutex_lock(&fs.m);
    fs.member_count = 0;
    fs.pending_ev = STEAM_NET_EV_MEMBERS;
    plat_cond_broadcast(&fs.c);
    plat_mutex_unlock(&fs.m);
    CHECK(plat_thread_join_ns(wt, UINT64_C(2000000000)));
    CHECK(blocked.ready == 1 && blocked.result == -LAN_ENETDOWN);
    CHECK(sm_send(s, &n, "x", 1, SM_BASE + 3, 49152) == -LAN_ENETDOWN);
    LanSock extra;
    CHECK(sm_open(&n, &extra) == -LAN_ENETDOWN);

    sm_close(s);
    sm_stop();
    CHECK(fs.shutdown_calls == 1);
}

static void limiter_contract(void) {
    SmBucket b;
    SmWireStats stats = {0};

    bucket_init(&b, ids[1], 1000);
    for (unsigned i = 0; i < SM_PACKET_BURST; i++)
        CHECK(bucket_admit(&b, 16, 1000, &stats));
    CHECK(!bucket_admit(&b, 16, 1000, &stats));
    CHECK(stats.rejected_rate == 1);
    CHECK(bucket_admit(&b, 16, 1010, &stats));

    bucket_init(&b, ids[1], 2000);
    for (unsigned i = 0; i < 16; i++)
        CHECK(bucket_admit(&b, 4096, 2000, &stats));
    CHECK(!bucket_admit(&b, 4096, 2000, &stats));
    for (unsigned i = 1; i < SM_STRIKE_LIMIT; i++)
        CHECK(!bucket_admit(&b, 4096, 2000, &stats));
    CHECK(stats.peer_mutes == 1);
    CHECK(!bucket_admit(&b, 1, 2001, &stats));
    CHECK(stats.rejected_muted == 1);
    CHECK(bucket_admit(&b, 1, 4001, &stats));

    SmBucket quiet;
    bucket_init(&quiet, ids[2], 2000);
    CHECK(bucket_admit(&quiet, 4096, 2000, &stats));
}

static void epoch_and_live_policy(void) {
    CHECK(!sm_bus(ids, 4));
    SteamNetSlotMap map = {
        .epoch = 7,
        .flags = STEAM_NET_LOBBY_FRIENDS_ONLY,
        .owner = ids[0],
        .slots = {ids[0], ids[1], ids[2], ids[3]},
    };
    CHECK(map_valid(&map, ids[0], 1));

    plat_mutex_lock(&lock);
    room.live_policy = 1;
    CHECK(apply_map_locked(&map, ids[0], 1));
    plat_mutex_unlock(&lock);

    LanNet local = get_net(ids[0]);
    LanSock s = bound(&local, 49152, 0);

    // 5 shared listeners on port 35000 must be capped at SM_BROADCAST_FANOUT_MAX (4) copies.
    LanSock shared[5];
    for (int i = 0; i < 5; i++) shared[i] = bound(&local, 35000, 1);
    unsigned char bcast[SM_HEADER + 1] = {SM_MAGIC, SM_VERSION | SM_BROADCAST, 0x88, 0xb8, 0x88, 0xb8, 0, 1, 0, 0, 0, 7, 'B'};
    plat_mutex_lock(&lock);
    deliver(0, ids[1], bcast, sizeof bcast);
    plat_mutex_unlock(&lock);
    int got = 0;
    for (int i = 0; i < 5; i++) got += sm_wait(shared[i], 0);
    CHECK(got == SM_BROADCAST_FANOUT_MAX);
    for (int i = 0; i < 5; i++) sm_close(shared[i]);

    // Stale epoch rejected; epoch bump clears queued packets and preserves surviving addresses.
    unsigned char frame[SM_HEADER + 1] = {SM_MAGIC, SM_VERSION, 0xc0, 0x00, 0xc0, 0x00, 0, 1, 0, 0, 0, 7, 'A'};
    plat_mutex_lock(&lock);
    deliver(0, ids[1], frame, sizeof frame);
    map.epoch = 8;
    map.slots[1] = 0;
    CHECK(apply_map_locked(&map, ids[0], 0));
    deliver(0, ids[2], frame, sizeof frame);
    plat_mutex_unlock(&lock);

    empty_socket(s, &local);
    CHECK(sm_id(SM_BASE + 3) == 0);
    CHECK(sm_id(SM_BASE + 4) == ids[2]);
    CHECK(sm_id(SM_BASE + 5) == ids[3]);

    // Live decoder enforces 4096-byte payload cap and port allowlist independently of IPC.
    unsigned char *big = calloc(1, SM_HEADER + SM_LIVE_MAX_PAYLOAD + 1);
    CHECK(big);
    big[0] = SM_MAGIC;
    big[1] = SM_VERSION;
    write16(big + 2, 49152);
    write16(big + 4, 49152);
    write16(big + 6, SM_LIVE_MAX_PAYLOAD + 1);
    write32(big + 8, 8);
    plat_mutex_lock(&lock);
    deliver(0, ids[2], big, SM_HEADER + SM_LIVE_MAX_PAYLOAD + 1);
    write16(big + 4, 35001);
    write16(big + 6, 1);
    deliver(0, ids[2], big, SM_HEADER + 1);
    big[1] = SM_VERSION | SM_BROADCAST;
    write16(big + 4, 49152);
    deliver(0, ids[2], big, SM_HEADER + 1);
    plat_mutex_unlock(&lock);
    free(big);

    SmWireStats stats;
    sm_wire_stats(&stats);
    CHECK(stats.rejected_epoch == 1);
    CHECK(stats.rejected_payload == 1);
    CHECK(stats.rejected_port == 2);
    CHECK(stats.fanout_limited == 1);

    // Invalid map mutations must be rejected.
    SteamNetSlotMap bad = map;
    bad.slots[1] = ids[2];
    CHECK(!map_valid(&bad, ids[0], 1));
    bad = map; bad.epoch = 0;
    CHECK(!map_valid(&bad, ids[0], 1));
    bad = map; bad.slots[0] = 0;
    CHECK(!map_valid(&bad, ids[0], 1));
    bad = map; bad.slots[1] = ids[2]; bad.slots[2] = 0; bad.epoch = 9;
    plat_mutex_lock(&lock);
    CHECK(!apply_map_locked(&bad, ids[0], 0));
    plat_mutex_unlock(&lock);

    sm_stop();
}

static struct {
    PlatMutex m;
    PlatCond c;
    int in_poll;
} wedged_state;

static int32_t wedged_init(void *ctx, char *why, uint32_t cap) { (void)ctx; (void)why; (void)cap; return STEAM_NET_OK; }
static void wedged_shutdown(void *ctx) { (void)ctx; }
static int32_t wedged_local(void *ctx, SteamNetId *out) { (void)ctx; *out = ids[0]; return STEAM_NET_OK; }
static int32_t wedged_members(void *ctx, SteamNetId *out, int32_t cap) {
    (void)ctx;
    if (cap >= 2) { out[0] = ids[0]; out[1] = ids[1]; }
    return 2;
}
static int32_t wedged_send(void *ctx, SteamNetId to, const void *p, uint32_t len) {
    (void)ctx; (void)to; (void)p; (void)len;
    return STEAM_NET_OK;
}
static int32_t wedged_recv(void *ctx, SteamNetId *from, void *p, uint32_t cap) {
    (void)ctx; (void)from; (void)p; (void)cap;
    return STEAM_NET_EAGAIN;
}
static int32_t wedged_poll(void *ctx, uint32_t ms) {
    (void)ctx; (void)ms;
    plat_mutex_lock(&wedged_state.m);
    wedged_state.in_poll = 1;
    plat_cond_broadcast(&wedged_state.c);
    plat_mutex_unlock(&wedged_state.m);
    plat_sleep_ms(5000);
    return STEAM_NET_EV_OFFLINE;
}
static int32_t wedged_filter(void *ctx, SteamNetFilter f, void *u) { (void)ctx; (void)f; (void)u; return STEAM_NET_OK; }

static int wedged_shutdown_test(void) {
    static const SteamNetOps ops = {
        .abi = STEAM_NET_ABI,
        .size = offsetof(SteamNetOps, get_slot_map),
        .init = wedged_init,
        .shutdown = wedged_shutdown,
        .get_local_id = wedged_local,
        .get_lobby_members = wedged_members,
        .send_unreliable = wedged_send,
        .recv_message = wedged_recv,
        .poll_callbacks = wedged_poll,
        .set_session_filter = wedged_filter,
    };
    LanNet n;
    char why[128] = "";
    CHECK(!sm_attach_ops(&ops, &n, why, sizeof why));
    plat_mutex_lock(&wedged_state.m);
    while (!wedged_state.in_poll) plat_cond_wait_ms(&wedged_state.c, &wedged_state.m, 50);
    plat_mutex_unlock(&wedged_state.m);

    uint64_t t0 = plat_now_ms();
    sm_stop();
    uint64_t elapsed = plat_now_ms() - t0;
    CHECK(elapsed >= 1800 && elapsed < 3500);
    CHECK(!sm_is_up());
    CHECK(sm_bus(ids, 2) == -LAN_ENETDOWN);
    SmWireStats stats;
    sm_wire_stats(&stats);
    CHECK(stats.shutdown_timeouts == 1);
    puts("Wedged worker timeout passed");
    return 0;
}

static void configuration(void) {
    LanNet n;

    CHECK(sm_loop("", "0", "47180,47181", &n) == -LAN_EINVAL);
    CHECK(sm_loop("test", "2", "47180,47181", &n) == -LAN_EINVAL);
    CHECK(sm_loop("test", "-1", "47180,47181", &n) == -LAN_EINVAL);
    CHECK(sm_loop("test", "0", "47180,47180", &n) == -LAN_EINVAL);
    CHECK(sm_loop("test", "0", "47180,", &n) == -LAN_EINVAL);
    CHECK(sm_loop("test", "0", "53,47181", &n) == -LAN_EINVAL);
    CHECK(sm_loop("test", "0", "65536,47181", &n) == -LAN_EINVAL);
    CHECK(sm_loop("test", "0", "127.0.0.1,47181", &n) == -LAN_EINVAL);
    CHECK(sm_loop("test", "0", "47180,47181x", &n) == -LAN_EINVAL);
    CHECK(sm_loop("test", "0", "47180", &n) == -LAN_EINVAL);
}

static int machine(int host, const char *lobby, const char *ports) {
    LanNet n;
    int e = sm_loop(lobby, host ? "0" : "1", ports, &n);
    if (e) {
        fprintf(stderr, "loopback startup failed (%d)\n", -e);
        return 1;
    }

    LanSock discovery = bound(&n, 35000, 1);
    LanSock session = bound(&n, 49152, 0);

    char address[16];
    printf("%s ready at %s\n", host ? "host" : "join", lan_text(n.addr, address));
    fflush(stdout);

    uint64_t end = plat_now_ms() + 15000;
    uint32_t peer = 0;
    int success = 0;

    while (plat_now_ms() < end && !success) {
        if (!host) {
            if (!peer) {
                CHECK(sm_send(discovery, &n, "room?", 5, UINT32_MAX, 35000) == 5);
            } else {
                CHECK(sm_send(session, &n, "join", 4, peer, 49152) == 4);
            }
        }

        char buf[32];
        uint32_t from = 0;
        uint16_t port = 0;

        int r = receive_packet(discovery, &n, buf, sizeof buf, &from, &port, 75);

        if (host && r == 5 && !memcmp(buf, "room?", 5) && port == 35000) {
            peer = from;
            CHECK(sm_send(discovery, &n, "here", 4, peer, 35000) == 4);
        } else if (!host && r == 4 && !memcmp(buf, "here", 4) && port == 35000) {
            peer = from;
        }

        r = receive_packet(session, &n, buf, sizeof buf, &from, &port, 75);

        if (host && peer && r == 4 && from == peer && port == 49152 && !memcmp(buf, "join", 4)) {
            CHECK(sm_send(session, &n, "accepted", 8, peer, 49152) == 8);
        } else if (!host && peer && r == 8 && from == peer && port == 49152 && !memcmp(buf, "accepted", 8)) {
            CHECK(sm_send(session, &n, "done", 4, peer, 49152) == 4);
            success = 1;
        } else if (host && peer && r == 4 && from == peer && port == 49152 && !memcmp(buf, "done", 4)) {
            success = 1;
        }
    }

    sm_close(discovery);
    sm_close(session);
    sm_stop();

    printf("%s %s\n", host ? "host" : "join", success ? "passed" : "timed out");
    return success ? 0 : 1;
}

int main(int argc, char **argv) {
    if (argc == 2 && !strcmp(argv[1], "wedged"))
        return wedged_shutdown_test();
    if (argc == 4 && (!strcmp(argv[1], "host") || !strcmp(argv[1], "join")))
        return machine(!strcmp(argv[1], "host"), argv[2], argv[3]);

    if (argc != 1) {
        fprintf(stderr, "usage: steam_mock_test [wedged | host|join lobby port,port]\n");
        return 2;
    }

    mapping();
    discovery_and_session();
    migration();
    negative_cases();
    loopback_filter();
    queue_and_sizes();
    wakeups();
    steam_ops_contract();
    limiter_contract();
    epoch_and_live_policy();
    configuration();

    puts("Steam mock checks passed");
    return 0;
}
