// Virtual 10.240.0.0/16 subnet router for online play (lan_router.h).
// Live mode (sm_attach_ops_ex(..., live_policy = 1, ...)) is used in production by all online bridge transports
// (Steam, EOS, Direct) and enforces authoritative owner slot maps, v2 epoch framing, per-peer packet/byte token
// buckets, port 35000/49152 & 4096-byte payload caps, and bounded shutdown join.
// Under SM_TEST or SPR_STEAM_MOCK, also provides an in-process bus and a 127.0.0.1 loopback mock (IP_TTL = 1).
#if defined(SM_TEST) || defined(SPR_STEAM_MOCK)
#define SM_MOCK_ENABLED 1
#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#define SM_INVALID INVALID_SOCKET
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>
#define SM_INVALID (-1)
#endif
#include "cfg.h"
#endif

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lan_router.h"
#include "platform.h"

_Static_assert((int)SM_HEADER + (int)SM_LIVE_MAX_PAYLOAD == (int)STEAM_NET_LIVE_MESSAGE_MAX, "live message max");

#define SM_BASE 0x0af00000u
#define SM_MASK 0xffff0000u
#define SM_JOIN_TIMEOUT_NS UINT64_C(2000000000)

enum {
    SM_BUS = 1,
    SM_OPS = 2,
    SM_MAGIC = 0x53,
    SM_VERSION = 0x20,
    SM_BROADCAST = 1
};

enum {
    SM_PACKET_RATE = 240,
    SM_PACKET_BURST = 64,
    SM_BYTE_RATE = 256 * 1024,
    SM_BYTE_BURST = 64 * 1024,

    SM_STRIKE_LIMIT = 32,
    SM_STRIKE_WINDOW_MS = 1000,
    SM_MUTE_MS = 2000
};

typedef struct {
    uint64_t id;
    LanNet net;
    uint16_t wire_port;
    int active;
} Member;

typedef struct Packet {
    uint32_t from;
    uint16_t port;
    uint16_t len;
    unsigned char data[];
} Packet;

typedef struct {
    LanSock handle;
    unsigned owner;
    uint16_t port;
    int reuse;
    int woken;
    int cancelled;
    size_t max_bytes;
    unsigned head;
    Packet *queue[SM_QUEUE];
    SmStats stats;
} Socket;

typedef struct {
    int mode;
    int live_policy;
    int stopping;
    int link_down;
    unsigned count;
    unsigned self;
    uint32_t epoch;
    uint32_t lobby_flags;
    SteamNetId lobby_owner;
    unsigned sends_in_flight;
    Member members[SM_PEERS];
    Socket sockets[SM_PEERS * SM_SOCKETS];
    SmWireStats stats;
    const SteamNetOps *ops;
    int ops_shutdown_done;
    PlatThread *worker;
#ifdef SM_MOCK_ENABLED
    // Loopback SteamNetOps driver state (used only when ops == &loop_ops).
    unsigned char envelope[SM_ENVELOPE];
    uint16_t loop_ports[SM_PEERS];
    uint64_t loop_ids[SM_PEERS];
    unsigned loop_count;
    unsigned loop_self;
    int loop_inited;
    SteamNetFilter loop_filter;
    void *loop_filter_user;
    PlatMutex loop_lock;
#ifdef _WIN32
    SOCKET wire;
#else
    int wire;
#endif
#endif
} Lobby;

// The lock, condition, and lifecycle guards outlive each lobby.
static PlatMutex lock = PLAT_MUTEX_INIT;
static PlatCond changed = PLAT_COND_INIT;
static int finishing;
static int attaching;
static int backend_dead;
static uint64_t total_shutdown_timeouts;
static Lobby room;
static uintptr_t serial;

#ifdef SM_TEST
static unsigned sleepers;
#endif

static uint16_t read16(const unsigned char *p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

static void write16(unsigned char *p, uint16_t v) {
    p[0] = (unsigned char)(v >> 8);
    p[1] = (unsigned char)v;
}

static uint32_t read32(const unsigned char *p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void write32(unsigned char *p, uint32_t v) {
    p[0] = (unsigned char)(v >> 24);
    p[1] = (unsigned char)(v >> 16);
    p[2] = (unsigned char)(v >> 8);
    p[3] = (unsigned char)v;
}

#ifdef SM_MOCK_ENABLED
static int compare_id(const void *a, const void *b) {
    uint64_t x = *(const uint64_t *)a;
    uint64_t y = *(const uint64_t *)b;
    return (x > y) - (x < y);
}
#endif

// ---- session filter snapshot (lock order: lock -> filter_lock, never reverse)

static PlatMutex filter_lock = PLAT_MUTEX_INIT;
static uint64_t filter_ids[SM_PEERS];
static unsigned filter_count;

static void sync_filter_snapshot_locked(void) {
    plat_mutex_lock(&filter_lock);
    unsigned n = 0;
    for (unsigned i = 0; i < room.count && n < SM_PEERS; i++) {
        if (room.members[i].active && i != room.self) filter_ids[n++] = room.members[i].id;
    }
    filter_count = n;
    plat_mutex_unlock(&filter_lock);
}

static void clear_filter_snapshot(void) {
    plat_mutex_lock(&filter_lock);
    filter_count = 0;
    plat_mutex_unlock(&filter_lock);
}

static int32_t router_session_filter(void *user, SteamNetId peer) {
    (void)user;
    if (!peer) return 0;
    int allowed = 0;
    plat_mutex_lock(&filter_lock);
    for (unsigned i = 0; i < filter_count; i++) {
        if (filter_ids[i] == peer) { allowed = 1; break; }
    }
    plat_mutex_unlock(&filter_lock);
    return allowed;
}

// ---- helpers called with lock held

static int by_id(uint64_t id) {
    for (unsigned i = 0; i < room.count; i++) {
        Member *m = &room.members[i];
        if (m->active && m->id == id) return (int)i;
    }
    return -1;
}

static int by_addr(uint32_t addr) {
    for (unsigned i = 0; i < room.count; i++) {
        Member *m = &room.members[i];
        if (m->active && m->net.addr == addr) return (int)i;
    }
    return -1;
}

static Socket *lookup(LanSock handle) {
    if (!room.mode || room.stopping || handle <= 0) return NULL;
    for (unsigned i = 0; i < SM_PEERS * SM_SOCKETS; i++) {
        Socket *s = &room.sockets[i];
        if (s->handle == handle) return s;
    }
    return NULL;
}

static Socket *lookup_any(LanSock handle) {
    if (!room.mode || handle <= 0) return NULL;
    for (unsigned i = 0; i < SM_PEERS * SM_SOCKETS; i++) {
        Socket *s = &room.sockets[i];
        if (s->handle == handle) return s;
    }
    return NULL;
}

static Socket *live(LanSock handle) {
    Socket *s = lookup(handle);
    return s && !s->cancelled ? s : NULL;
}

static int owns(const Socket *s, const LanNet *net) {
    return net && room.members[s->owner].active && room.members[s->owner].net.addr == net->addr;
}

static Packet *pop_packet(Socket *s) {
    Packet *p = s->queue[s->head];
    s->queue[s->head] = NULL;
    s->head = (s->head + 1) % SM_QUEUE;
    s->stats.queued--;
    s->stats.bytes -= p->len;
    return p;
}

static void clear_socket(Socket *s) {
    while (s->stats.queued) free(pop_packet(s));
    memset(s, 0, sizeof *s);
}

static void discard_queued_locked(void) {
    for (unsigned i = 0; i < SM_PEERS * SM_SOCKETS; i++) {
        Socket *s = &room.sockets[i];
        while (s->stats.queued) free(pop_packet(s));
    }
}

static void link_down_locked(void) {
    room.link_down = 1;
    clear_filter_snapshot();
    discard_queued_locked();
    plat_cond_broadcast(&changed);
}

#ifdef SM_MOCK_ENABLED
static void remove_sender(Socket *s, uint32_t addr) {
    unsigned n = s->stats.queued;
    for (unsigned i = 0; i < n; i++) {
        Packet *p = pop_packet(s);
        if (p->from == addr) {
            free(p);
        } else {
            unsigned tail = (s->head + s->stats.queued) % SM_QUEUE;
            s->queue[tail] = p;
            s->stats.queued++;
            s->stats.bytes += p->len;
        }
    }
}
#endif

static int port_free(const Socket *s, uint16_t port, int sharing) {
    for (unsigned i = 0; i < SM_PEERS * SM_SOCKETS; i++) {
        const Socket *other = &room.sockets[i];
        if (other == s || !other->handle || other->cancelled || other->owner != s->owner || other->port != port)
            continue;
        if (!sharing || !s->reuse || !other->reuse) return 0;
    }
    return 1;
}

static int bind_port(Socket *s, uint16_t *port) {
    if (s->port) return -LAN_EINVAL;
    if (*port) {
        if (!port_free(s, *port, 1)) return -LAN_EADDRINUSE;
    } else {
        unsigned p;
        for (p = 49152; p <= 65535; p++) {
            if (port_free(s, (uint16_t)p, 0)) break;
        }
        if (p > 65535) return -LAN_EADDRINUSE;
        *port = (uint16_t)p;
    }
    s->port = *port;
    return 0;
}

static void enqueue(Socket *s, uint32_t from, uint16_t port, const unsigned char *payload, size_t len) {
    size_t limit = s->max_bytes ? s->max_bytes : SM_QUEUE_BYTES;
    if (s->stats.queued == SM_QUEUE || len > limit - s->stats.bytes) {
        s->stats.dropped_full++;
        return;
    }

    unsigned mine = 0;
    size_t mine_bytes = 0;
    for (unsigned i = 0; i < s->stats.queued; i++) {
        Packet *q = s->queue[(s->head + i) % SM_QUEUE];
        if (q->from == from) {
            mine++;
            mine_bytes += q->len;
        }
    }
    if (mine >= SM_PEER_QUEUE) {
        s->stats.dropped_full++;
        return;
    }
    if (room.live_policy) {
        size_t peer_limit = limit / (SM_PEERS - 1);
        if (mine_bytes > peer_limit || len > peer_limit - mine_bytes) {
            s->stats.dropped_full++;
            return;
        }
    }

    Packet *p = malloc(sizeof *p + len);
    if (!p) {
        s->stats.dropped_memory++;
        return;
    }

    p->from = from;
    p->port = port;
    p->len = (uint16_t)len;
    if (len) memcpy(p->data, payload, len);

    unsigned tail = (s->head + s->stats.queued) % SM_QUEUE;
    s->queue[tail] = p;
    s->stats.queued++;
    s->stats.bytes += len;
    s->stats.received++;
    plat_cond_broadcast(&changed);
}

// ---- v2 frame validation (side-effect-free so pump can reject before taking lock)
//   Byte 0       magic (SM_MAGIC)
//   Byte 1       high nibble version (SM_VERSION = 0x20), bit 0 broadcast
//   Bytes 2..3   source port (big-endian)
//   Bytes 4..5   destination port (big-endian)
//   Bytes 6..7   payload length (big-endian)
//   Bytes 8..11  nonzero epoch (big-endian)

typedef enum {
    SM_FRAME_OK,
    SM_FRAME_BAD,
    SM_FRAME_EPOCH,
    SM_FRAME_PORT,
    SM_FRAME_SIZE
} SmFrameResult;

typedef struct {
    uint16_t src;
    uint16_t dst;
    uint16_t len;
    int broadcast;
} SmDecoded;

static int live_destination_ok(uint16_t port, int broadcast) {
    return port == SM_DISCOVERY_PORT || (!broadcast && port == SM_SESSION_PORT);
}

static SmFrameResult decode_frame(const unsigned char *frame, size_t n, uint32_t epoch, int live_policy, SmDecoded *out) {
    if (!frame || n < SM_HEADER || n > SM_HEADER + SM_MAX_PAYLOAD) return SM_FRAME_BAD;
    if (frame[0] != SM_MAGIC || (frame[1] != SM_VERSION && frame[1] != (SM_VERSION | SM_BROADCAST))) return SM_FRAME_BAD;
    if (!epoch || read32(frame + 8) != epoch) return SM_FRAME_EPOCH;

    uint16_t src = read16(frame + 2);
    uint16_t dst = read16(frame + 4);
    uint16_t len = read16(frame + 6);
    int broadcast = (frame[1] & SM_BROADCAST) != 0;

    if (!src || !dst || len != n - SM_HEADER) return SM_FRAME_BAD;

    if (live_policy) {
        if (len > SM_LIVE_MAX_PAYLOAD) return SM_FRAME_SIZE;
        if (!live_destination_ok(dst, broadcast)) return SM_FRAME_PORT;
    }

    *out = (SmDecoded){.src = src, .dst = dst, .len = len, .broadcast = broadcast};
    return SM_FRAME_OK;
}

static void count_rejection(SmWireStats *stats, SmFrameResult r) {
    switch (r) {
    case SM_FRAME_EPOCH: stats->rejected_epoch++; break;
    case SM_FRAME_PORT: stats->rejected_port++; break;
    case SM_FRAME_SIZE: stats->rejected_payload++; break;
    case SM_FRAME_BAD: stats->rejected_frame++; break;
    case SM_FRAME_OK: break;
    }
}

static void deliver(unsigned receiver, uint64_t sender, const unsigned char *frame, size_t n) {
    int source = by_id(sender);

    if (receiver >= room.count || !room.members[receiver].active || source < 0 ||
        !lan_source_ok(&room.members[receiver].net, room.members[source].net.addr)) {
        room.stats.rejected_sender++;
        return;
    }

    SmDecoded d;
    SmFrameResult result = decode_frame(frame, n, room.epoch, room.live_policy, &d);
    if (result != SM_FRAME_OK) {
        count_rejection(&room.stats, result);
        return;
    }

    if (d.broadcast && (unsigned)source == receiver) {
        room.stats.rejected_sender++;
        return;
    }

    uint32_t from = room.members[source].net.addr;
    unsigned copies = 0;

    for (unsigned i = 0; i < SM_PEERS * SM_SOCKETS; i++) {
        Socket *s = &room.sockets[i];
        if (!s->handle || s->cancelled || s->owner != receiver || s->port != d.dst) continue;

        if (d.broadcast && copies >= SM_BROADCAST_FANOUT_MAX) {
            room.stats.fanout_limited++;
            break;
        }

        enqueue(s, from, d.src, frame + SM_HEADER, d.len);
        copies++;

        if (!d.broadcast) break;
    }
}

// ---- authoritative slot map validation and application

static int map_index(const SteamNetSlotMap *map, SteamNetId id) {
    if (!id) return -1;
    for (unsigned i = 0; i < SM_PEERS; i++)
        if (map->slots[i] == id) return (int)i;
    return -1;
}

static int map_valid(const SteamNetSlotMap *map, SteamNetId self, int live_policy) {
    if (!map || !map->epoch || !map->owner || !self) return 0;
    if (live_policy && map->flags != STEAM_NET_LOBBY_FRIENDS_ONLY && map->flags != STEAM_NET_LOBBY_INVITE_ONLY) return 0;
    if (map_index(map, self) < 0 || map_index(map, map->owner) < 0) return 0;
    for (unsigned i = 0; i < SM_PEERS; i++) {
        SteamNetId id = map->slots[i];
        if (!id) continue;
        for (unsigned j = 0; j < i; j++)
            if (map->slots[j] == id) return 0;
    }
    return 1;
}

static int same_map_locked(const SteamNetSlotMap *map) {
    if (map->epoch != room.epoch || map->flags != room.lobby_flags || map->owner != room.lobby_owner) return 0;
    for (unsigned i = 0; i < SM_PEERS; i++) {
        SteamNetId cur_id = room.members[i].active ? room.members[i].id : 0;
        if (cur_id != map->slots[i]) return 0;
    }
    return 1;
}

// Called under lock after map_valid().
static int apply_map_locked(const SteamNetSlotMap *map, SteamNetId self, int initial) {
    int me = map_index(map, self);
    if (me < 0) return 0;

    if (!initial) {
        if (map->epoch < room.epoch) return 0;
        if (map->epoch == room.epoch) return same_map_locked(map);
        if ((unsigned)me != room.self) return 0;
        // Surviving identities must keep their virtual address (slot).
        for (unsigned i = 0; i < SM_PEERS; i++) {
            const Member *m = &room.members[i];
            if (!m->active) continue;
            int next = map_index(map, m->id);
            if (next >= 0 && next != (int)i) return 0;
        }
        // Purge packets from the old epoch so delayed frames cannot impersonate a new occupant.
        discard_queued_locked();
    }

    room.count = SM_PEERS;
    room.self = (unsigned)me;
    room.epoch = map->epoch;
    room.lobby_owner = map->owner;
    room.lobby_flags = map->flags;

    for (unsigned i = 0; i < SM_PEERS; i++) {
        Member *m = &room.members[i];
        m->id = map->slots[i];
        m->active = m->id != 0;
        m->net.addr = SM_BASE + 2u + i;
        m->net.mask = SM_MASK;
        m->net.gateway = SM_BASE + 1u;
        snprintf(m->net.name, sizeof m->net.name, "%s", room.live_policy ? "Steam" : "Steam mock");
    }

    sync_filter_snapshot_locked();
    plat_cond_broadcast(&changed);
    return 1;
}

static void room_reset_locked(void) {
    memset(&room, 0, sizeof room);
#ifdef SM_MOCK_ENABLED
    room.wire = SM_INVALID;
#endif
}

#ifdef SM_MOCK_ENABLED
// ---- Loopback SteamNetOps implementation (127.0.0.1 only, IP_TTL = 1)

#ifdef _WIN32

#define SM_WS_FUNCTIONS(X) \
    X(WSAStartup) X(WSACleanup) X(WSAGetLastError) X(WSAPoll) \
    X(socket) X(closesocket) X(ioctlsocket) X(setsockopt) \
    X(bind) X(sendto) X(recvfrom)

static struct {
#define SM_DECLARE(f) __typeof__(&f) f;
    SM_WS_FUNCTIONS(SM_DECLARE)
#undef SM_DECLARE
    int ready;
} ws;

static PlatOnce ws_once = PLAT_ONCE_INIT;

static void load_winsock(void *arg) {
    (void)arg;
    void *lib = plat_lib_open("ws2_32.dll");
    if (!lib) return;
#define SM_LOAD(f) if (!(ws.f = (__typeof__(ws.f))plat_lib_sym(lib, #f))) return;
    SM_WS_FUNCTIONS(SM_LOAD)
#undef SM_LOAD
    ws.ready = 1;
}

#define SM_OS(f) ws.f
typedef int SmAddrLen;

static int wire_error(void) {
    switch (ws.WSAGetLastError()) {
    case WSAEWOULDBLOCK:
    case WSAECONNRESET:
    case WSAENETRESET:
        return -LAN_EAGAIN;
    case WSAEADDRINUSE:
        return -LAN_EADDRINUSE;
    case WSAEACCES:
        return -LAN_EACCES;
    case WSAEMSGSIZE:
        return -LAN_EMSGSIZE;
    case WSAENOBUFS:
        return -LAN_ENOBUFS;
    default:
        return -LAN_ENETDOWN;
    }
}

static void wire_close_sock(void) {
    if (room.wire != INVALID_SOCKET) {
        ws.closesocket(room.wire);
        room.wire = INVALID_SOCKET;
    }
    if (room.loop_inited) {
        ws.WSACleanup();
        room.loop_inited = 0;
    }
}

static int wire_poll_ms(uint32_t ms) {
    WSAPOLLFD p = {.fd = room.wire, .events = POLLRDNORM};
    int r = ws.WSAPoll(&p, 1, (INT)ms);
    if (r > 0 && (p.revents & (POLLERR | POLLHUP | POLLNVAL))) return -1;
    return r;
}

#else

#define SM_OS(f) f
typedef socklen_t SmAddrLen;

static int wire_error(void) {
    switch (errno) {
    case EAGAIN:
    case EINTR:
    case ECONNREFUSED:
        return -LAN_EAGAIN;
    case EADDRINUSE:
        return -LAN_EADDRINUSE;
    case EACCES:
    case EPERM:
        return -LAN_EACCES;
    case EMSGSIZE:
        return -LAN_EMSGSIZE;
    case ENOBUFS:
    case ENOMEM:
        return -LAN_ENOBUFS;
    default:
        return -LAN_ENETDOWN;
    }
}

static void wire_close_sock(void) {
    if (room.wire >= 0) {
        close(room.wire);
        room.wire = -1;
    }
    room.loop_inited = 0;
}

static int wire_poll_ms(uint32_t ms) {
    struct pollfd p = {.fd = room.wire, .events = POLLIN};
    int r = poll(&p, 1, (int)ms);
    if (r > 0 && (p.revents & (POLLERR | POLLHUP | POLLNVAL))) return -1;
    return r;
}

#endif

static struct sockaddr_in loop_address(uint16_t port) {
    struct sockaddr_in a = {0};
    static const unsigned char loop[4] = {127, 0, 0, 1};

    a.sin_family = AF_INET;
    write16((unsigned char *)&a.sin_port, port);
    memcpy(&a.sin_addr.s_addr, loop, sizeof loop);
    return a;
}

static int loop_by_port(uint16_t port) {
    for (unsigned i = 0; i < room.loop_count; i++) {
        if (room.loop_ports[i] == port) return (int)i;
    }
    return -1;
}

static int loop_by_id(SteamNetId id) {
    for (unsigned i = 0; i < room.loop_count; i++) {
        if (room.loop_ids[i] == id) return (int)i;
    }
    return -1;
}

static int loop_decode_wire(const struct sockaddr_in *a, const unsigned char *data, size_t n,
                            SteamNetId *from_out, const unsigned char **payload_out, int *stat_kind) {
    static const unsigned char loop[4] = {127, 0, 0, 1};
    if (a->sin_family != AF_INET || memcmp(&a->sin_addr.s_addr, loop, sizeof loop)) {
        *stat_kind = 1;
        return -1;
    }

    uint16_t port = read16((const unsigned char *)&a->sin_port);
    int source = loop_by_port(port);
    if (source < 0 || (unsigned)source == room.loop_self) {
        *stat_kind = 1;
        return -1;
    }

    if (n < SM_ENVELOPE + SM_HEADER || n > 65507) {
        *stat_kind = 2;
        return -1;
    }

    if (memcmp(data, room.envelope, SM_ENVELOPE)) {
        *stat_kind = 3;
        return -1;
    }

    *from_out = room.loop_ids[source];
    *payload_out = data + SM_ENVELOPE;
    *stat_kind = 0;
    return (int)(n - SM_ENVELOPE);
}

#ifdef SM_TEST
static void wire_ingress(const struct sockaddr_in *a, const unsigned char *data, size_t n) {
    SteamNetId sender = 0;
    const unsigned char *payload = NULL;
    int stat = 0;
    int len = loop_decode_wire(a, data, n, &sender, &payload, &stat);
    if (len < 0) {
        if (stat == 1) room.stats.rejected_sender++;
        else if (stat == 2) room.stats.rejected_frame++;
        else if (stat == 3) room.stats.rejected_lobby++;
        return;
    }
    deliver(room.self, sender, payload, (size_t)len);
}
#endif

static int32_t loop_init(void *ctx, char *why, uint32_t cap) {
    (void)ctx;
    int one = 1;
    uint16_t port = room.loop_ports[room.loop_self];
    struct sockaddr_in a = loop_address(port);
    room.wire = SM_INVALID;
    room.loop_inited = 0;
    room.loop_filter = NULL;
    room.loop_filter_user = NULL;

#ifdef _WIN32
    plat_once(&ws_once, load_winsock, NULL);
    WSADATA data;
    if (!ws.ready || ws.WSAStartup(MAKEWORD(2, 2), &data)) {
        if (why && cap) snprintf(why, cap, "Windows' network functions are not available");
        return STEAM_NET_EOFFLINE;
    }
    room.loop_inited = 1;
#else
    room.loop_inited = 1;
#endif

    room.wire = SM_OS(socket)(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (room.wire == SM_INVALID) goto failed;

#ifdef _WIN32
    u_long on = 1;
    if (ws.ioctlsocket(room.wire, FIONBIO, &on) ||
        ws.setsockopt(room.wire, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, (const char *)&one, sizeof one))
        goto failed;
#else
    if (fcntl(room.wire, F_SETFD, FD_CLOEXEC) || fcntl(room.wire, F_SETFL, O_NONBLOCK))
        goto failed;
#endif

    if (SM_OS(setsockopt)(room.wire, IPPROTO_IP, IP_TTL, (const char *)&one, sizeof one) ||
        SM_OS(bind)(room.wire, (struct sockaddr *)&a, sizeof a))
        goto failed;

    return STEAM_NET_OK;

failed:
    {
        int e = wire_error();
        wire_close_sock();
        if (why && cap) snprintf(why, cap, "loopback port %u could not open (error %d)", port, -e);
        return STEAM_NET_EFAIL;
    }
}

static void loop_shutdown(void *ctx) {
    (void)ctx;
    plat_mutex_lock(&room.loop_lock);
    room.loop_filter = NULL;
    room.loop_filter_user = NULL;
    wire_close_sock();
    plat_mutex_unlock(&room.loop_lock);
}

static int32_t loop_get_local_id(void *ctx, SteamNetId *out) {
    (void)ctx;
    if (!out) return STEAM_NET_EINVAL;
    if (!room.loop_inited) return STEAM_NET_EOFFLINE;
    *out = room.loop_ids[room.loop_self];
    return STEAM_NET_OK;
}

static int32_t loop_get_lobby_members(void *ctx, SteamNetId *out, int32_t cap) {
    (void)ctx;
    if (!room.loop_inited) return STEAM_NET_EOFFLINE;
    if (cap < 0 || (!out && cap > 0)) return STEAM_NET_EINVAL;
    int32_t n = (int32_t)room.loop_count;
    int32_t copy = n < cap ? n : cap;
    for (int32_t i = 0; i < copy; i++) out[i] = room.loop_ids[i];
    return n;
}

static int32_t loop_send_unreliable(void *ctx, SteamNetId to, const void *p, uint32_t len) {
    (void)ctx;
    if (!p || !len) return STEAM_NET_EINVAL;
    if (len > 65507 - SM_ENVELOPE) return STEAM_NET_ETOOBIG;
    if (!room.loop_inited || room.wire == SM_INVALID) return STEAM_NET_EOFFLINE;
    if (to == room.loop_ids[room.loop_self]) return STEAM_NET_EINVAL;

    int idx = loop_by_id(to);
    if (idx < 0 || !room.loop_ports[idx]) return STEAM_NET_EPEER;

    unsigned char stack_buf[2048];
    size_t total = SM_ENVELOPE + (size_t)len;
    unsigned char *buf = total <= sizeof stack_buf ? stack_buf : malloc(total);
    if (!buf) return STEAM_NET_EAGAIN;

    memcpy(buf, room.envelope, SM_ENVELOPE);
    memcpy(buf + SM_ENVELOPE, p, len);

    struct sockaddr_in a = loop_address(room.loop_ports[idx]);
    int r = (int)SM_OS(sendto)(room.wire, (const char *)buf, (int)total, 0, (struct sockaddr *)&a, sizeof a);
    if (buf != stack_buf) free(buf);

    if (r < 0) {
        int e = wire_error();
        return e == -LAN_EMSGSIZE ? STEAM_NET_ETOOBIG : STEAM_NET_EAGAIN;
    }
    return (size_t)r == total ? STEAM_NET_OK : STEAM_NET_EAGAIN;
}

static int32_t loop_recv_message(void *ctx, SteamNetId *from, void *p, uint32_t cap) {
    (void)ctx;
    if (!from || !p || !cap) return STEAM_NET_EINVAL;
    if (!room.loop_inited || room.wire == SM_INVALID) return STEAM_NET_EOFFLINE;

    unsigned char raw[65507];
    for (int tries = 0; tries < 32; tries++) {
        struct sockaddr_in a = {0};
        SmAddrLen alen = sizeof a;
        int n = (int)SM_OS(recvfrom)(room.wire, (char *)raw, (int)sizeof raw, 0, (struct sockaddr *)&a, &alen);
        if (n < 0) {
            int e = wire_error();
            if (e != -LAN_EAGAIN) {
                plat_mutex_lock(&lock);
                room.stats.rejected_frame++;
                plat_mutex_unlock(&lock);
            }
            return STEAM_NET_EAGAIN;
        }
        if ((size_t)alen < sizeof a) {
            plat_mutex_lock(&lock);
            room.stats.rejected_sender++;
            plat_mutex_unlock(&lock);
            continue;
        }

        SteamNetId sender = 0;
        const unsigned char *payload = NULL;
        int stat = 0;
        int plen = loop_decode_wire(&a, raw, (size_t)n, &sender, &payload, &stat);
        if (plen < 0) {
            plat_mutex_lock(&lock);
            if (stat == 1) room.stats.rejected_sender++;
            else if (stat == 2) room.stats.rejected_frame++;
            else if (stat == 3) room.stats.rejected_lobby++;
            plat_mutex_unlock(&lock);
            continue;
        }

        plat_mutex_lock(&room.loop_lock);
        SteamNetFilter filter = room.loop_filter;
        void *fuser = room.loop_filter_user;
        plat_mutex_unlock(&room.loop_lock);
        if (!filter || !filter(fuser, sender)) {
            plat_mutex_lock(&lock);
            room.stats.rejected_sender++;
            plat_mutex_unlock(&lock);
            continue;
        }

        if ((uint32_t)plen > cap) return STEAM_NET_ETOOBIG;
        memcpy(p, payload, (size_t)plen);
        *from = sender;
        return (int32_t)plen;
    }
    return STEAM_NET_EAGAIN;
}

static int32_t loop_poll_callbacks(void *ctx, uint32_t ms) {
    (void)ctx;
    if (!room.loop_inited || room.wire == SM_INVALID) return STEAM_NET_EOFFLINE;
    int r = wire_poll_ms(ms);
    if (r < 0) plat_sleep_ms(1);
    return 0;
}

static int32_t loop_set_session_filter(void *ctx, SteamNetFilter filter, void *user) {
    (void)ctx;
    plat_mutex_lock(&room.loop_lock);
    room.loop_filter = filter;
    room.loop_filter_user = user;
    plat_mutex_unlock(&room.loop_lock);
    return STEAM_NET_OK;
}

static const SteamNetOps loop_ops = {
    .abi = STEAM_NET_ABI,
    .size = offsetof(SteamNetOps, get_slot_map),
    .ctx = NULL,
    .init = loop_init,
    .shutdown = loop_shutdown,
    .get_local_id = loop_get_local_id,
    .get_lobby_members = loop_get_lobby_members,
    .send_unreliable = loop_send_unreliable,
    .recv_message = loop_recv_message,
    .poll_callbacks = loop_poll_callbacks,
    .set_session_filter = loop_set_session_filter,
};
#endif   // SM_MOCK_ENABLED

// ---- per-peer token buckets (pump-thread-owned; checked before taking lock)

typedef struct {
    SteamNetId id;
    uint64_t last_ms;
    uint64_t packet_tokens;   // thousandths of a packet
    uint64_t byte_tokens;     // thousandths of a byte
    uint64_t strike_start_ms;
    uint64_t muted_until_ms;
    unsigned strikes;
} SmBucket;

typedef struct {
    SmBucket buckets[SM_PEERS];
    uint32_t epoch;
    SteamNetId self;
    int live_policy;
    SmWireStats pending;
} SmPump;

static uint64_t replenish(uint64_t value, uint64_t elapsed, uint64_t rate, uint64_t maximum) {
    if (value >= maximum) return maximum;
    uint64_t remaining = maximum - value;
    if (elapsed >= (remaining + rate - 1) / rate) return maximum;
    return value + elapsed * rate;
}

static void bucket_init(SmBucket *b, SteamNetId id, uint64_t now) {
    *b = (SmBucket){
        .id = id,
        .last_ms = now,
        .packet_tokens = UINT64_C(1000) * SM_PACKET_BURST,
        .byte_tokens = UINT64_C(1000) * SM_BYTE_BURST,
        .strike_start_ms = now,
    };
}

static int bucket_admit(SmBucket *b, uint32_t bytes, uint64_t now, SmWireStats *stats) {
    if (now < b->muted_until_ms) {
        stats->rejected_muted++;
        return 0;
    }

    uint64_t elapsed = now >= b->last_ms ? now - b->last_ms : 0;
    b->last_ms = now;

    b->packet_tokens = replenish(b->packet_tokens, elapsed, SM_PACKET_RATE, UINT64_C(1000) * SM_PACKET_BURST);
    b->byte_tokens = replenish(b->byte_tokens, elapsed, SM_BYTE_RATE, UINT64_C(1000) * SM_BYTE_BURST);

    uint64_t cost = (uint64_t)bytes * 1000u;
    if (b->packet_tokens >= 1000u && b->byte_tokens >= cost) {
        b->packet_tokens -= 1000u;
        b->byte_tokens -= cost;
        return 1;
    }

    stats->rejected_rate++;
    if (now < b->strike_start_ms || now - b->strike_start_ms >= SM_STRIKE_WINDOW_MS) {
        b->strike_start_ms = now;
        b->strikes = 0;
    }
    if (++b->strikes >= SM_STRIKE_LIMIT) {
        b->muted_until_ms = now + SM_MUTE_MS;
        b->strikes = 0;
        b->strike_start_ms = now;
        stats->peer_mutes++;
    }
    return 0;
}

static void pump_sync_locked(SmPump *pump) {
    SmBucket previous[SM_PEERS];
    memcpy(previous, pump->buckets, sizeof previous);
    memset(pump->buckets, 0, sizeof pump->buckets);

    pump->epoch = room.epoch;
    pump->self = room.members[room.self].id;
    pump->live_policy = room.live_policy;

    uint64_t now = plat_now_ms();
    for (unsigned i = 0; i < room.count; i++) {
        const Member *m = &room.members[i];
        if (!m->active || i == room.self) continue;
        int found = 0;
        for (unsigned j = 0; j < SM_PEERS; j++) {
            if (previous[j].id == m->id) {
                pump->buckets[i] = previous[j];
                found = 1;
                break;
            }
        }
        if (!found) bucket_init(&pump->buckets[i], m->id, now);
    }
}

static SmBucket *pump_peer(SmPump *pump, SteamNetId id) {
    if (!id || id == pump->self) return NULL;
    for (unsigned i = 0; i < SM_PEERS; i++)
        if (pump->buckets[i].id == id) return &pump->buckets[i];
    return NULL;
}

static void merge_pending_locked(SmPump *pump) {
#define MERGE(field) room.stats.field += pump->pending.field
    MERGE(rejected_sender);
    MERGE(rejected_frame);
    MERGE(rejected_epoch);
    MERGE(rejected_port);
    MERGE(rejected_payload);
    MERGE(rejected_rate);
    MERGE(rejected_muted);
    MERGE(peer_mutes);
    MERGE(pump_budget_hits);
#undef MERGE
    memset(&pump->pending, 0, sizeof pump->pending);
}

// ---- roster refresh & pump worker

static int refresh_slot_map(const SteamNetOps *ops) {
    SteamNetSlotMap map = {0};
    SteamNetId self = 0;

    if (ops->get_local_id(ops->ctx, &self) != STEAM_NET_OK ||
        ops->get_slot_map(ops->ctx, &map) != STEAM_NET_OK ||
        !map_valid(&map, self, 1))
        goto invalid;

    plat_mutex_lock(&lock);
    if (room.stopping || room.link_down) {
        plat_mutex_unlock(&lock);
        return 0;
    }
    if (room.lobby_owner != map.owner || !apply_map_locked(&map, self, 0)) {
        room.stats.rejected_map++;
        link_down_locked();
        plat_mutex_unlock(&lock);
        return 0;
    }
    plat_mutex_unlock(&lock);

    if (ops->set_session_filter(ops->ctx, router_session_filter, NULL) != STEAM_NET_OK)
        goto invalid;
    return 1;

invalid:
    plat_mutex_lock(&lock);
    room.stats.rejected_map++;
    link_down_locked();
    plat_mutex_unlock(&lock);
    return 0;
}

#ifdef SM_MOCK_ENABLED
static void refresh_members_from_ops(const SteamNetOps *ops) {
    SteamNetId ids[STEAM_NET_LOBBY_MAX];
    int32_t got = ops->get_lobby_members(ops->ctx, ids, STEAM_NET_LOBBY_MAX);
    if (got < 0 || got > STEAM_NET_LOBBY_MAX) return;
    unsigned present = (unsigned)got;

    plat_mutex_lock(&lock);
    if (!room.stopping) {
        int self_here = 0;
        for (unsigned j = 0; j < present; j++)
            self_here |= ids[j] == room.members[room.self].id;
        if (!self_here) {
            link_down_locked();
            plat_mutex_unlock(&lock);
            return;
        }
        for (unsigned i = 0; i < room.count; i++) {
            if (!room.members[i].active) continue;
            int found = 0;
            for (unsigned j = 0; j < present; j++) {
                if (ids[j] == room.members[i].id) { found = 1; break; }
            }
            if (!found && i != room.self) {
                room.members[i].active = 0;
                for (unsigned k = 0; k < SM_PEERS * SM_SOCKETS; k++) {
                    Socket *s = &room.sockets[k];
                    if (s->handle) remove_sender(s, room.members[i].net.addr);
                }
            }
        }
        sync_filter_snapshot_locked();
        plat_cond_broadcast(&changed);
    }
    plat_mutex_unlock(&lock);
    ops->set_session_filter(ops->ctx, router_session_filter, NULL);
}
#endif

static void ops_worker(void *arg) {
    const SteamNetOps *ops = arg;
    SmPump pump = {0};
    unsigned char *msg = malloc(STEAM_NET_MESSAGE_MAX);

    plat_mutex_lock(&lock);
    pump_sync_locked(&pump);
    if (!msg) link_down_locked();
    plat_mutex_unlock(&lock);

    while (msg) {
        plat_mutex_lock(&lock);
        int stop = room.stopping || room.link_down;
        plat_mutex_unlock(&lock);
        if (stop) break;

        int32_t ev = ops->poll_callbacks(ops->ctx, 10);
        if (ev < 0 || (ev & (STEAM_NET_EV_LOBBY_GONE | STEAM_NET_EV_OFFLINE))) {
            plat_mutex_lock(&lock);
            link_down_locked();
            plat_mutex_unlock(&lock);
            break;
        }

        if (pump.live_policy) {
            if (ev & (STEAM_NET_EV_SLOTS | STEAM_NET_EV_MEMBERS)) {
                if (!refresh_slot_map(ops)) break;
                plat_mutex_lock(&lock);
                pump_sync_locked(&pump);
                plat_mutex_unlock(&lock);
            }
#ifdef SM_MOCK_ENABLED
        } else if (ev & STEAM_NET_EV_MEMBERS) {
            refresh_members_from_ops(ops);
            plat_mutex_lock(&lock);
            pump_sync_locked(&pump);
            stop = room.link_down || room.stopping;
            plat_mutex_unlock(&lock);
            if (stop) break;
#endif
        }

        unsigned batch = 0;
        size_t bytes = 0;
        int fatal = 0;

        for (; batch < SM_PUMP_MAX_MESSAGES && bytes < SM_PUMP_MAX_BYTES; batch++) {
            SteamNetId sender = 0;
            int32_t n = ops->recv_message(ops->ctx, &sender, msg, STEAM_NET_MESSAGE_MAX);
            if (n == STEAM_NET_EAGAIN) break;
            if (n == STEAM_NET_ETOOBIG || n > STEAM_NET_MESSAGE_MAX) {
                pump.pending.rejected_frame++;
                bytes += SM_PUMP_MAX_BYTES;
                continue;
            }
            if (n < 0) {
                fatal = 1;
                break;
            }

            bytes += (size_t)n;
            SmBucket *peer = pump_peer(&pump, sender);
            if (!peer) {
                pump.pending.rejected_sender++;
                continue;
            }

            if (pump.live_policy) {
                if (!bucket_admit(peer, (uint32_t)n, plat_now_ms(), &pump.pending)) continue;
                SmDecoded decoded;
                SmFrameResult r = decode_frame(msg, (size_t)n, pump.epoch, 1, &decoded);
                if (r != SM_FRAME_OK) {
                    count_rejection(&pump.pending, r);
                    continue;
                }
            }

            plat_mutex_lock(&lock);
            if (room.stopping || room.link_down) {
                plat_mutex_unlock(&lock);
                goto shutdown;
            }
            deliver(room.self, sender, msg, (size_t)n);
            plat_mutex_unlock(&lock);
        }

        int exhausted = batch >= SM_PUMP_MAX_MESSAGES || bytes >= SM_PUMP_MAX_BYTES;
        if (exhausted) pump.pending.pump_budget_hits++;

        plat_mutex_lock(&lock);
        merge_pending_locked(&pump);
        if (fatal) link_down_locked();
        plat_mutex_unlock(&lock);

        if (fatal) break;
        if (exhausted) plat_sleep_ms(1);
    }

shutdown:
    free(msg);
    plat_mutex_lock(&lock);
    merge_pending_locked(&pump);
    room.link_down = 1;
    clear_filter_snapshot();
    plat_cond_broadcast(&changed);
    while (room.sends_in_flight) plat_cond_wait_ms(&changed, &lock, 5);
    int do_shutdown = !room.ops_shutdown_done;
    room.ops_shutdown_done = 1;
    plat_mutex_unlock(&lock);
    if (do_shutdown) ops->shutdown(ops->ctx);
}

// ---- Lobby lifetime

#ifdef SM_MOCK_ENABLED
static int make_roster_locked(const uint64_t *ids, unsigned count, int mode) {
    if (room.mode) return -LAN_EADDRINUSE;
    if (!ids || count < 2 || count > SM_PEERS) return -LAN_EINVAL;

    uint64_t sorted[SM_PEERS];
    memcpy(sorted, ids, count * sizeof *ids);
    qsort(sorted, count, sizeof *sorted, compare_id);

    for (unsigned i = 0; i < count; i++) {
        if (!sorted[i] || (i && sorted[i] == sorted[i - 1]))
            return -LAN_EINVAL;
    }

    room_reset_locked();
    room.mode = mode;
    room.count = count;
    room.epoch = 1;

    for (unsigned i = 0; i < count; i++) {
        Member *m = &room.members[i];
        m->id = sorted[i];
        m->active = 1;
        m->net.addr = SM_BASE + 2 + i;
        m->net.mask = SM_MASK;
        m->net.gateway = SM_BASE + 1;
        memcpy(m->net.name, "Steam mock", sizeof "Steam mock");
    }
    return 0;
}
#endif

// Bounded cleanup of a stopped lobby. Never called under ov_lan.c's lock.
// If the pump worker fails to exit within SM_JOIN_TIMEOUT_NS, marks backend_dead = 1 and retains room storage so the
// still-running worker cannot touch freed or reused state.
static void finish_stopped_lobby(void) {
    uint64_t end = plat_now_ns() + SM_JOIN_TIMEOUT_NS;

    plat_mutex_lock(&lock);
    while (finishing) {
        uint64_t now = plat_now_ns();
        if (now >= end) {
            plat_mutex_unlock(&lock);
            return;
        }
        plat_cond_wait_ns(&changed, &lock, end - now);
    }
    if (backend_dead || attaching || !room.mode || !room.stopping) {
        plat_mutex_unlock(&lock);
        return;
    }
    finishing = 1;
    PlatThread *worker = room.worker;
    plat_mutex_unlock(&lock);

    int joined = 1;
    if (worker) {
        uint64_t now = plat_now_ns();
        uint64_t rem = now < end ? end - now : 0;
        joined = plat_thread_join_ns(worker, rem);
    }

    plat_mutex_lock(&lock);
    if (!joined) {
        backend_dead = 1;
        total_shutdown_timeouts++;
        room.stats.shutdown_timeouts++;
        room.link_down = 1;
        room.stopping = 1;
        clear_filter_snapshot();
        finishing = 0;
        plat_cond_broadcast(&changed);
        plat_mutex_unlock(&lock);
        return;
    }

    room.worker = NULL;
    for (unsigned i = 0; i < SM_PEERS * SM_SOCKETS; i++)
        clear_socket(&room.sockets[i]);
    room_reset_locked();
    clear_filter_snapshot();
    finishing = 0;
    plat_cond_broadcast(&changed);
    plat_mutex_unlock(&lock);
}

#ifdef SM_MOCK_ENABLED
int sm_bus(const uint64_t *ids, unsigned count) {
    finish_stopped_lobby();
    plat_mutex_lock(&lock);
    int e = backend_dead ? -LAN_ENETDOWN : attaching ? -LAN_EADDRINUSE : make_roster_locked(ids, count, SM_BUS);
    plat_mutex_unlock(&lock);
    return e;
}

static int number(const char **text, unsigned *out) {
    const char *p = *text;
    unsigned v = 0;
    unsigned digits = 0;

    while (*p >= '0' && *p <= '9') {
        if (++digits > 5) return 0;
        v = v * 10 + (unsigned)(*p++ - '0');
        if (v > 65535) return 0;
    }

    if (!digits) return 0;
    *text = p;
    *out = v;
    return 1;
}
#endif

static int attach_ops_internal(const SteamNetOps *ops, int preconfigured_loop, int live_policy,
                               LanNet *out, char *why, size_t why_cap) {
#ifndef SM_MOCK_ENABLED
    if (preconfigured_loop || !live_policy) {
        if (why && why_cap) snprintf(why, why_cap, "online backend requires live policy");
        return -LAN_EINVAL;
    }
#endif
    if (!steam_net_ops_ok(ops) || !out) {
        if (why && why_cap) snprintf(why, why_cap, "online backend table is not valid");
        return -LAN_EINVAL;
    }
    if (live_policy && !steam_net_has_slots(ops)) {
        if (why && why_cap) snprintf(why, why_cap, "online backend lacks a lobby slot map");
        return -LAN_EINVAL;
    }

    if (!preconfigured_loop) {
        finish_stopped_lobby();
        plat_mutex_lock(&lock);
        if (backend_dead) {
            plat_mutex_unlock(&lock);
            if (why && why_cap) snprintf(why, why_cap, "online backend timed out on an earlier shutdown");
            return -LAN_ENETDOWN;
        }
        if (room.mode || attaching) {
            plat_mutex_unlock(&lock);
            if (why && why_cap) snprintf(why, why_cap, "online lobby is already active");
            return -LAN_EADDRINUSE;
        }
        attaching = 1;
        plat_mutex_unlock(&lock);
    }

    int err = 0;
    int ops_inited = 0;
    char init_why[128] = "";

    int32_t r = ops->init(ops->ctx, init_why, (uint32_t)sizeof init_why);
    if (r != STEAM_NET_OK) {
        if (why && why_cap) snprintf(why, why_cap, "%s", *init_why ? init_why : "online backend failed to start");
        err = -LAN_ENETDOWN;
        goto fail;
    }
    ops_inited = 1;

    SteamNetId self_id = 0;
    if (ops->get_local_id(ops->ctx, &self_id) != STEAM_NET_OK || !self_id) {
        if (why && why_cap) snprintf(why, why_cap, "online backend reported no local identity");
        err = -LAN_ENETDOWN;
        goto fail;
    }

    if (live_policy) {
        SteamNetSlotMap map = {0};
        if (ops->get_slot_map(ops->ctx, &map) != STEAM_NET_OK || !map_valid(&map, self_id, 1)) {
            if (why && why_cap) snprintf(why, why_cap, "online lobby slot map is not valid");
            err = -LAN_ENETDOWN;
            goto fail;
        }

        plat_mutex_lock(&lock);
        room_reset_locked();
        room.mode = SM_OPS;
        room.ops = ops;
        room.live_policy = 1;
        int ok = apply_map_locked(&map, self_id, 1);
        plat_mutex_unlock(&lock);
        if (!ok) {
            if (why && why_cap) snprintf(why, why_cap, "online lobby slot map could not be applied");
            err = -LAN_ENETDOWN;
            goto fail;
        }
#ifdef SM_MOCK_ENABLED
    } else {
        SteamNetId ids[SM_PEERS];
        int32_t total = ops->get_lobby_members(ops->ctx, ids, SM_PEERS);
        if (total < 2 || total > SM_PEERS) {
            if (why && why_cap) snprintf(why, why_cap, "online lobby needs 2 to %d members", SM_PEERS);
            err = -LAN_ENETDOWN;
            goto fail;
        }

        plat_mutex_lock(&lock);
        unsigned char env_copy[SM_ENVELOPE];
        uint16_t ports_copy[SM_PEERS];
        uint64_t lids_copy[SM_PEERS];
        unsigned lcount = room.loop_count, lself = room.loop_self;
        int linited = room.loop_inited;
#ifdef _WIN32
        SOCKET lwire = room.wire;
#else
        int lwire = room.wire;
#endif
        if (preconfigured_loop) {
            memcpy(env_copy, room.envelope, sizeof env_copy);
            memcpy(ports_copy, room.loop_ports, sizeof ports_copy);
            memcpy(lids_copy, room.loop_ids, sizeof lids_copy);
        }

        int e = make_roster_locked(ids, (unsigned)total, SM_OPS);
        if (!e) {
            int me = by_id(self_id);
            if (me < 0) {
                room_reset_locked();
                e = -LAN_EINVAL;
            } else {
                room.self = (unsigned)me;
                room.ops = ops;
                if (preconfigured_loop) {
                    memcpy(room.envelope, env_copy, sizeof env_copy);
                    memcpy(room.loop_ports, ports_copy, sizeof ports_copy);
                    memcpy(room.loop_ids, lids_copy, sizeof lids_copy);
                    room.loop_count = lcount;
                    room.loop_self = lself;
                    room.loop_inited = linited;
                    room.wire = lwire;
                    for (unsigned i = 0; i < room.count; i++)
                        room.members[i].wire_port = (uint16_t)room.members[i].id;
                }
                sync_filter_snapshot_locked();
            }
        }
        plat_mutex_unlock(&lock);
        if (e) {
            if (why && why_cap) snprintf(why, why_cap, "online lobby roster is not valid");
            err = e;
            goto fail;
        }
#endif
    }

    if (ops->set_session_filter(ops->ctx, router_session_filter, NULL) != STEAM_NET_OK) {
        if (why && why_cap) snprintf(why, why_cap, "online backend refused the session filter");
        err = -LAN_ENETDOWN;
        goto fail;
    }

    PlatThread *worker = plat_thread_new(ops_worker, (void *)ops, live_policy ? "online router" : "Steam mock");
    if (!worker) {
        if (why && why_cap) snprintf(why, why_cap, "online router worker thread failed");
        err = -LAN_ENOBUFS;
        goto fail;
    }

    plat_mutex_lock(&lock);
    room.worker = worker;
    *out = room.members[room.self].net;
    if (!preconfigured_loop) attaching = 0;
    plat_mutex_unlock(&lock);
    return 0;

fail:
    if (ops_inited) ops->shutdown(ops->ctx);
    plat_mutex_lock(&lock);
    room_reset_locked();
    clear_filter_snapshot();
    if (!preconfigured_loop) attaching = 0;
    plat_mutex_unlock(&lock);
    return err;
}

int sm_attach_ops_ex(const SteamNetOps *ops, int live_policy, LanNet *out, char *why, size_t why_cap) {
    return attach_ops_internal(ops, 0, !!live_policy, out, why, why_cap);
}

#ifdef SM_MOCK_ENABLED
int sm_attach_ops(const SteamNetOps *ops, LanNet *out, char *why, size_t why_cap) {
    return sm_attach_ops_ex(ops, 0, out, why, why_cap);
}

static int sm_loop_why(const char *lobby, const char *peer, const char *ports, LanNet *out, char *why, size_t why_cap) {
    if (!lobby || !*lobby || strlen(lobby) > 16 || !peer || !ports || !out)
        return -LAN_EINVAL;

    unsigned index;
    if (!number(&peer, &index) || *peer) return -LAN_EINVAL;

    uint64_t ids[SM_PEERS];
    unsigned count = 0;
    for (;;) {
        unsigned port;
        if (count == SM_PEERS || !number(&ports, &port) || port < 1024)
            return -LAN_EINVAL;
        ids[count++] = port;
        if (!*ports) break;
        if (*ports++ != ',') return -LAN_EINVAL;
    }

    if (count < 2 || index >= count) return -LAN_EINVAL;

    uint64_t sorted[SM_PEERS];
    memcpy(sorted, ids, count * sizeof *ids);
    qsort(sorted, count, sizeof *sorted, compare_id);
    for (unsigned i = 0; i < count; i++) {
        if (i && sorted[i] == sorted[i - 1]) return -LAN_EINVAL;
    }

    unsigned self_sorted = 0;
    for (unsigned i = 0; i < count; i++) {
        if (sorted[i] == ids[index]) { self_sorted = i; break; }
    }

    finish_stopped_lobby();

    plat_mutex_lock(&lock);
    if (backend_dead) {
        plat_mutex_unlock(&lock);
        return -LAN_ENETDOWN;
    }
    if (room.mode || attaching) {
        plat_mutex_unlock(&lock);
        return -LAN_EADDRINUSE;
    }
    attaching = 1;
    room_reset_locked();
    room.loop_count = count;
    room.loop_self = self_sorted;
    memcpy(room.envelope, lobby, strlen(lobby));
    for (unsigned i = 0; i < count; i++) {
        room.loop_ids[i] = sorted[i];
        room.loop_ports[i] = (uint16_t)sorted[i];
        write16(room.envelope + 16 + 2 * i, room.loop_ports[i]);
    }
    plat_mutex_unlock(&lock);

    int e = attach_ops_internal(&loop_ops, 1, 0, out, why, why_cap);
    plat_mutex_lock(&lock);
    if (e) room_reset_locked();
    attaching = 0;
    plat_mutex_unlock(&lock);
    return e;
}

int sm_loop(const char *lobby, const char *peer, const char *ports, LanNet *out) {
    char why[128] = "";
    return sm_loop_why(lobby, peer, ports, out, why, sizeof why);
}
#endif

void sm_leave_async(void) {
    plat_mutex_lock(&lock);
    if (room.mode) {
        room.stopping = 1;
        clear_filter_snapshot();
        plat_cond_broadcast(&changed);
    }
    plat_mutex_unlock(&lock);
}

void sm_stop(void) {
    sm_leave_async();
    finish_stopped_lobby();
}

int sm_is_up(void) {
    plat_mutex_lock(&lock);
    int up = room.mode && !room.stopping && !room.link_down && !backend_dead;
    plat_mutex_unlock(&lock);
    return up;
}

#ifdef SM_MOCK_ENABLED
int sm_leave(uint64_t id) {
    plat_mutex_lock(&lock);
    int i = by_id(id);

    if (i < 0 || room.stopping || (room.mode == SM_OPS && (unsigned)i == room.self)) {
        plat_mutex_unlock(&lock);
        return -LAN_EINVAL;
    }

    Member *m = &room.members[i];
    m->active = 0;

    for (unsigned j = 0; j < SM_PEERS * SM_SOCKETS; j++) {
        Socket *s = &room.sockets[j];
        if (!s->handle) continue;
        if (s->owner == (unsigned)i)
            clear_socket(s);
        else
            remove_sender(s, m->net.addr);
    }

    sync_filter_snapshot_locked();
    plat_cond_broadcast(&changed);
    plat_mutex_unlock(&lock);
    return 0;
}

int sm_net(uint64_t id, LanNet *out) {
    if (!out) return 0;
    plat_mutex_lock(&lock);
    int i = room.stopping || room.link_down ? -1 : by_id(id);
    if (i >= 0) *out = room.members[i].net;
    plat_mutex_unlock(&lock);
    return i >= 0;
}

uint64_t sm_id(uint32_t addr) {
    plat_mutex_lock(&lock);
    int i = room.stopping || room.link_down ? -1 : by_addr(addr);
    uint64_t id = i >= 0 ? room.members[i].id : 0;
    plat_mutex_unlock(&lock);
    return id;
}
#endif

// ---- Virtual sockets

int sm_open(const LanNet *net, LanSock *out) {
    if (!net || !out) return -LAN_EINVAL;

    plat_mutex_lock(&lock);
    int owner = by_addr(net->addr);

    if (!room.mode || room.stopping || room.link_down || backend_dead || owner < 0 ||
        !lan_net_ok(net) || net->mask != SM_MASK ||
        (room.mode == SM_OPS && (unsigned)owner != room.self)) {
        plat_mutex_unlock(&lock);
        return -LAN_ENETDOWN;
    }

    Socket *slot = NULL;
    unsigned used = 0;

    for (unsigned i = 0; i < SM_PEERS * SM_SOCKETS; i++) {
        Socket *s = &room.sockets[i];
        if (!s->handle && !slot) slot = s;
        if (s->handle && s->owner == (unsigned)owner) used++;
    }

    if (!slot || used == SM_SOCKETS || serial >= INTPTR_MAX) {
        plat_mutex_unlock(&lock);
        return -LAN_EMFILE;
    }

    *slot = (Socket){
        .handle = (LanSock)++serial,
        .owner = (unsigned)owner,
        .max_bytes = SM_QUEUE_BYTES,
    };
    *out = slot->handle;
    plat_mutex_unlock(&lock);
    return 0;
}

void sm_wake(LanSock handle) {
    plat_mutex_lock(&lock);
    Socket *s = lookup_any(handle);
    if (s) {
        s->woken = 1;
        plat_cond_broadcast(&changed);
    }
    plat_mutex_unlock(&lock);
}

#ifdef SM_MOCK_ENABLED
void sm_cancel(LanSock handle) {
    plat_mutex_lock(&lock);
    Socket *s = lookup_any(handle);
    if (s) {
        s->cancelled = 1;
        s->woken = 1;
        plat_cond_broadcast(&changed);
    }
    plat_mutex_unlock(&lock);
}
#endif

void sm_close(LanSock handle) {
    plat_mutex_lock(&lock);
    Socket *s = lookup_any(handle);
    if (s) {
        clear_socket(s);
        plat_cond_broadcast(&changed);
    }
    plat_mutex_unlock(&lock);
}

int sm_reuse(LanSock handle) {
    plat_mutex_lock(&lock);
    Socket *s = live(handle);
    int e = !s ? -SM_EBADF : s->port ? -LAN_EINVAL : 0;
    if (!e) s->reuse = 1;
    plat_mutex_unlock(&lock);
    return e;
}

int sm_buffer(LanSock handle, int receive, int bytes) {
    if (!receive || bytes <= 0) return 0;
    size_t want = (size_t)bytes > SM_BUFFER_MAX ? SM_BUFFER_MAX : (size_t)bytes;
    plat_mutex_lock(&lock);
    Socket *s = live(handle);
    int e = !s ? -SM_EBADF : 0;
    if (!e && want > s->max_bytes) s->max_bytes = want;
    plat_mutex_unlock(&lock);
    return e;
}

int sm_bind(LanSock handle, const LanNet *net, uint16_t *port) {
    if (!port) return -LAN_EINVAL;
    plat_mutex_lock(&lock);
    Socket *s = live(handle);
    int e = !s ? -SM_EBADF : !owns(s, net) ? -LAN_EADDRNOTAVAIL : bind_port(s, port);
    plat_mutex_unlock(&lock);
    return e;
}

int sm_send(LanSock handle, const LanNet *net, const void *p, size_t len, uint32_t to, uint16_t port) {
    if (len > SM_MAX_PAYLOAD) return -LAN_EMSGSIZE;
    if ((!p && len) || !port) return -LAN_EINVAL;

    unsigned char stack_frame[2048];
    size_t frame_len = SM_HEADER + len;
    unsigned char *frame = NULL;

    SteamNetId remote_targets[SM_PEERS];
    unsigned remote_count = 0;
    const SteamNetOps *ops = NULL;
    int broadcast = 0;
    int result = -SM_EBADF;

    plat_mutex_lock(&lock);
    Socket *s = live(handle);
    if (!s) goto unlock;
    if (room.link_down || backend_dead) {
        result = -LAN_ENETDOWN;
        goto unlock;
    }
    if (!owns(s, net)) {
        result = -LAN_EADDRNOTAVAIL;
        goto unlock;
    }

    unsigned owner = s->owner;
    const Member *me = &room.members[owner];
    uint32_t target = lan_target(&me->net, to);
    broadcast = target && target == lan_broadcast(&me->net);
    int dest = by_addr(target);

    if (!target || (!broadcast && dest < 0)) {
        result = -LAN_ENETUNREACH;
        goto unlock;
    }

    if (room.live_policy) {
        if (len > SM_LIVE_MAX_PAYLOAD) {
            result = -LAN_EMSGSIZE;
            goto unlock;
        }
        if (!live_destination_ok(port, broadcast)) {
            result = -LAN_EACCES;
            goto unlock;
        }
    }

    if (!s->port) {
        uint16_t automatic = 0;
        result = bind_port(s, &automatic);
        if (result) goto unlock;
    }

    frame = frame_len <= sizeof stack_frame ? stack_frame : malloc(frame_len);
    if (!frame) {
        result = -LAN_ENOBUFS;
        goto unlock;
    }

    frame[0] = SM_MAGIC;
    frame[1] = (unsigned char)(SM_VERSION | (broadcast ? SM_BROADCAST : 0));
    write16(frame + 2, s->port);
    write16(frame + 4, port);
    write16(frame + 6, (uint16_t)len);
    write32(frame + 8, room.epoch);
    if (len) memcpy(frame + SM_HEADER, p, len);

    result = (int)len;

    for (unsigned i = 0; i < room.count; i++) {
        if (!room.members[i].active) continue;
        if (broadcast ? i == owner : i != (unsigned)dest) continue;

        if (room.mode == SM_BUS || i == owner) {
            deliver(i, me->id, frame, frame_len);
        } else {
            remote_targets[remote_count++] = room.members[i].id;
        }
    }

    if (remote_count) {
        ops = room.ops;
        room.sends_in_flight++;
    }

unlock:
    plat_mutex_unlock(&lock);

    if (ops) {
        int err = 0;
        for (unsigned i = 0; i < remote_count; i++) {
            int32_t r = ops->send_unreliable(ops->ctx, remote_targets[i], frame, (uint32_t)frame_len);
            if (r != STEAM_NET_OK) {
                plat_mutex_lock(&lock);
                room.stats.send_errors++;
                plat_mutex_unlock(&lock);
                if (!broadcast) {
                    if (r == STEAM_NET_ETOOBIG) err = -LAN_EMSGSIZE;
                    else if (r == STEAM_NET_EOFFLINE || r == STEAM_NET_ENOLOBBY) err = -LAN_ENETDOWN;
                    else if (r != STEAM_NET_EAGAIN && r != STEAM_NET_EPEER) err = -LAN_EINVAL;
                }
            }
        }
        if (err) result = err;

        plat_mutex_lock(&lock);
        if (--room.sends_in_flight == 0 && (room.stopping || room.link_down))
            plat_cond_broadcast(&changed);
        plat_mutex_unlock(&lock);
    }

    if (frame && frame != stack_frame) free(frame);
    return result;
}

int sm_recv(LanSock handle, const LanNet *net, void *p, size_t len, uint32_t *from, uint16_t *port) {
    if ((!p && len) || !from || !port) return -LAN_EINVAL;

    plat_mutex_lock(&lock);
    Socket *s = live(handle);
    int result;

    if (!s) {
        result = -SM_EBADF;
    } else if (!owns(s, net)) {
        result = -LAN_EADDRNOTAVAIL;
    } else if (room.link_down || backend_dead) {
        result = -LAN_ENETDOWN;
    } else if (!s->stats.queued) {
        result = -LAN_EAGAIN;
    } else {
        Packet *packet = pop_packet(s);
        size_t n = len < packet->len ? len : packet->len;
        if (n) memcpy(p, packet->data, n);
        *from = packet->from;
        *port = packet->port;
        result = (int)n;
        free(packet);
    }

    plat_mutex_unlock(&lock);
    return result;
}

int sm_wait(LanSock handle, uint32_t ms) {
    uint64_t end = plat_now_ns() + (uint64_t)ms * 1000000u;
    int ready = 0;
    plat_mutex_lock(&lock);

    for (;;) {
        Socket *s = live(handle);
        if (!s) break;
        if (s->stats.queued || s->woken || room.link_down || backend_dead) {
            ready = 1;
            break;
        }

        uint64_t now = plat_now_ns();
        if (now >= end) break;

#ifdef SM_TEST
        sleepers++;
#endif
        plat_cond_wait_ns(&changed, &lock, end - now);
#ifdef SM_TEST
        sleepers--;
#endif
    }

    plat_mutex_unlock(&lock);
    return ready;
}

int sm_stats(LanSock handle, SmStats *out) {
    if (!out) return 0;
    plat_mutex_lock(&lock);
    Socket *s = lookup(handle);
    int found = s != NULL;
    if (found) *out = s->stats;
    plat_mutex_unlock(&lock);
    return found;
}

void sm_wire_stats(SmWireStats *out) {
    if (!out) return;
    plat_mutex_lock(&lock);
    *out = room.stats;
    out->shutdown_timeouts = total_shutdown_timeouts;
    plat_mutex_unlock(&lock);
}

// ---- LanTransport registration ("steam_mock"), for tests only: a normal build does not offer it
#if defined(SM_TEST) || defined(SPR_STEAM_MOCK)

static int sm_transport_find(LanNet *out, uint32_t want, char *why, size_t n) {
    (void)want;
    const char *lobby = cfg_get("TOTK_LAN_MOCK_LOBBY");
    const char *peer = cfg_get("TOTK_LAN_MOCK_PEER");
    const char *ports = cfg_get("TOTK_LAN_MOCK_PORTS");
    if (!lobby || !peer || !ports) {
        if (why && n) snprintf(why, n, "steam_mock needs lan_mock_lobby, lan_mock_peer and lan_mock_ports");
        return 0;
    }
    int e = sm_loop_why(lobby, peer, ports, out, why, n);
    if (e) {
        if (why && n && !*why) snprintf(why, n, "steam_mock could not start (error %d)", -e);
        return 0;
    }
    return 1;
}

static const LanTransport steam_mock_transport = {
    .name = "steam_mock",
    .find = sm_transport_find,
    .leave = sm_leave_async,
    .open = sm_open,
    .close = sm_close,
    .reuse = sm_reuse,
    .buffer = sm_buffer,
    .bind = sm_bind,
    .send = sm_send,
    .recv = sm_recv,
    .wait = sm_wait,
    .wake = sm_wake,
    .is_up = sm_is_up,
};

static void __attribute__((constructor)) sm_register_transport(void) {
    lan_transport_add(&steam_mock_transport);
}
#endif
