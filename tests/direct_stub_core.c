// Test-only stub implementing direct_core.h with NO cryptography or security (127.0.0.1 loopback only).
// Exists solely so tests/direct_net_test.py --stub can exercise direct_main.c (pipes, sockets, sandbox,
// event loop, queues, shutdown) independently of direct_core.c. Never linked into production builds.
#ifndef DIRECT_TEST
#error "tests/direct_stub_core.c is test-only and requires -DDIRECT_TEST"
#endif

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "../runtime/direct/direct_core.h"

enum {
    STUB_MAGIC      = 0x53545542u,   // "STUB"
    STUB_PKT_HELLO  = 1,
    STUB_PKT_WAIT   = 2,
    STUB_PKT_ROOM   = 3,
    STUB_PKT_BYE    = 4,
    STUB_PKT_PING   = 5,
    STUB_PKT_PIECE  = 6,

    STUB_BYE_LEAVE   = 1,
    STUB_BYE_FULL    = 2,
    STUB_BYE_REFUSED = 3,
    STUB_BYE_REMOVED = 4,
    STUB_BYE_CLOSED  = 5,

    STUB_PIECE_MAX   = 1100,
    STUB_REASM_SLOTS = 8,
    STUB_INVITES_MAX = 8,
    STUB_PEERS_MAX   = 6,            // up to 3 admitted + 3 knocking/dying
    STUB_LOOPBACK    = 0x7F000001u
};

typedef struct {
    int used;
    uint32_t epoch;
    uint32_t seq;
    uint16_t total;
    uint8_t place;
    uint8_t count;
    uint8_t got_mask;
    uint64_t created_ms;
    uint8_t buf[SPRB_DATA_MAX];
} StubReasm;

typedef struct {
    int active;
    int admitted;
    int knocking;
    int dying;
    uint8_t place;                   // 1..3 when admitted
    uint8_t bye_reason;
    uint8_t bye_left;
    uint64_t next_bye_ms;
    uint64_t player_id;
    uint32_t knock_code;
    uint64_t knock_since;
    uint64_t last_rx_ms;
    uint64_t next_tx_ms;
    DirectAddr addr;
    StubReasm reasm[STUB_REASM_SLOTS];
} StubPeer;

typedef struct {
    int live;
    int ended;
    uint8_t id;
    uint64_t expires_ms;
    uint8_t secret[32];
} StubInvite;

struct DirectCore {
    DirectIo io;
    int role;                        // 0 none, 1 host, 2 friend
    int hello_seen;
    int done;
    int confirm;
    int quitting;
    uint8_t quit_left;
    uint64_t quit_next_ms;

    uint64_t self_id;
    uint8_t host_key[32];
    uint32_t epoch;
    uint64_t slots[SPRB_SLOTS];
    uint64_t allowed[SPRB_SLOTS - 1];
    uint32_t allowed_count;
    uint64_t next_state_ms;
    uint32_t next_seq;

    // Host state
    uint8_t next_invite_id;
    StubInvite invites[SPRD_INVITE_ID_MAX];
    uint32_t old_invite_hits;
    uint64_t last_old_status_ms;
    StubPeer peers[STUB_PEERS_MAX];

    // Friend state
    DirectAddr host_addr;
    SprdInvite join_inv;
    int joined;
    int waiting_sent;
    int hello_tries;
    uint64_t next_hello_ms;
    uint64_t last_host_rx_ms;
    uint64_t next_ping_ms;
    StubReasm friend_reasm[STUB_REASM_SLOTS];
};

static void wipe(void *p, size_t n) {
    volatile uint8_t *b = p;
    while (n--) *b++ = 0;
}

static uint64_t rand_nonzero_u64(DirectCore *c) {
    for (int i = 0; i < 8; i++) {
        uint64_t v = 0;
        if (!c->io.random(c->io.user, &v, sizeof v)) return 0;
        if (v) return v;
    }
    return 1;
}

static void emit_frame(DirectCore *c, const uint8_t *buf, uint32_t len) {
    if (len) c->io.frame(c->io.user, buf, len);
}

static void emit_error(DirectCore *c, uint32_t code) {
    uint8_t out[SPRB_FRAME_MAX];
    emit_frame(c, out, sprb_put_error(out, code));
}

static void emit_status(DirectCore *c, uint32_t st, uint32_t num) {
    uint8_t out[SPRB_FRAME_MAX];
    uint32_t v[2] = {st, num};
    emit_frame(c, out, sprd_put_u32s(out, SPRD_STATUS, v, 2));
}

static void emit_lobby(DirectCore *c, uint64_t now) {
    uint8_t out[SPRB_FRAME_MAX];
    SprbLobby s = {0};
    s.epoch = c->epoch;
    s.mode = SPRB_LOBBY_INVITE;
    s.owner_id = c->slots[0];
    s.slot_count = SPRB_SLOTS;
    for (int i = 0; i < SPRB_SLOTS; i++) s.slots[i] = c->slots[i];
    emit_frame(c, out, sprb_put_lobby(out, &s));
    c->next_state_ms = now + 2000;
}

static int addr_eq(const DirectAddr *a, const DirectAddr *b) {
    return a->addr == b->addr && a->port == b->port;
}

static int is_allowed_peer(const DirectCore *c, uint64_t id) {
    for (uint32_t i = 0; i < c->allowed_count; i++)
        if (c->allowed[i] == id) return 1;
    return 0;
}

static int slot_of(const DirectCore *c, uint64_t id) {
    for (int i = 0; id && i < SPRB_SLOTS; i++)
        if (c->slots[i] == id) return i;
    return -1;
}

static void send_bye_pkt(DirectCore *c, const DirectAddr *to, uint8_t reason) {
    uint8_t pkt[8];
    sprb_w32(pkt, STUB_MAGIC);
    pkt[4] = STUB_PKT_BYE;
    pkt[5] = reason;
    pkt[6] = pkt[7] = 0;
    c->io.packet(c->io.user, to, pkt, sizeof pkt);
}

static void send_wait_pkt(DirectCore *c, const DirectAddr *to, uint32_t code) {
    uint8_t pkt[12];
    sprb_w32(pkt, STUB_MAGIC);
    pkt[4] = STUB_PKT_WAIT;
    pkt[5] = pkt[6] = pkt[7] = 0;
    sprb_w32(pkt + 8, code);
    c->io.packet(c->io.user, to, pkt, sizeof pkt);
}

static void send_room_pkt(DirectCore *c, const DirectAddr *to) {
    uint8_t pkt[44];
    sprb_w32(pkt, STUB_MAGIC);
    pkt[4] = STUB_PKT_ROOM;
    pkt[5] = pkt[6] = pkt[7] = 0;
    sprb_w32(pkt + 8, c->epoch);
    for (int i = 0; i < SPRB_SLOTS; i++) sprb_w64(pkt + 12 + 8 * i, c->slots[i]);
    c->io.packet(c->io.user, to, pkt, sizeof pkt);
}

static void send_ping_pkt(DirectCore *c) {
    uint8_t pkt[12];
    sprb_w32(pkt, STUB_MAGIC);
    pkt[4] = STUB_PKT_PING;
    pkt[5] = pkt[6] = pkt[7] = 0;
    sprb_w32(pkt + 8, c->epoch);
    c->io.packet(c->io.user, &c->host_addr, pkt, sizeof pkt);
}

static void send_pieces(DirectCore *c, const DirectAddr *to, uint8_t place, const uint8_t *data, uint32_t len) {
    if (!len || len > SPRB_DATA_MAX) return;
    uint32_t seq = ++c->next_seq;
    uint8_t count = (uint8_t)((len + STUB_PIECE_MAX - 1) / STUB_PIECE_MAX);
    uint8_t pkt[DIRECT_PACKET_MAX];
    for (uint8_t idx = 0; idx < count; idx++) {
        uint32_t off = (uint32_t)idx * STUB_PIECE_MAX;
        uint32_t chunk = len - off;
        if (chunk > STUB_PIECE_MAX) chunk = STUB_PIECE_MAX;
        sprb_w32(pkt, STUB_MAGIC);
        pkt[4] = STUB_PKT_PIECE;
        pkt[5] = place;
        pkt[6] = idx;
        pkt[7] = count;
        sprb_w32(pkt + 8, c->epoch);
        sprb_w32(pkt + 12, seq);
        sprb_w16(pkt + 16, (uint16_t)len);
        sprb_w16(pkt + 18, 0);
        memcpy(pkt + 20, data + off, chunk);
        c->io.packet(c->io.user, to, pkt, 20 + chunk);
    }
}

static int reasm_push(StubReasm slots[STUB_REASM_SLOTS], uint32_t cur_epoch, const uint8_t *pkt, size_t len,
                      uint64_t now, uint8_t *out_place, uint8_t *out_msg, uint32_t *out_len) {
    if (len < 21) return 0;
    uint8_t place = pkt[5], idx = pkt[6], count = pkt[7];
    uint32_t epoch = sprb_r32(pkt + 8);
    uint32_t seq = sprb_r32(pkt + 12);
    uint16_t total = sprb_r16(pkt + 16);
    size_t chunk = len - 20;
    if (epoch != cur_epoch || !count || count > 4 || idx >= count || !total || total > SPRB_DATA_MAX) return 0;
    uint32_t off = (uint32_t)idx * STUB_PIECE_MAX;
    if (off >= total || chunk == 0 || off + chunk > total) return 0;
    if (idx + 1 < count && chunk != STUB_PIECE_MAX) return 0;
    if (idx + 1 == count && off + chunk != total) return 0;

    if (count == 1) {
        *out_place = place;
        memcpy(out_msg, pkt + 20, chunk);
        *out_len = (uint32_t)chunk;
        return 1;
    }

    int free_i = -1, oldest_i = 0, match_i = -1;
    for (int i = 0; i < STUB_REASM_SLOTS; i++) {
        if (slots[i].used && now - slots[i].created_ms > 250) slots[i].used = 0;
        if (!slots[i].used) {
            if (free_i < 0) free_i = i;
        } else {
            if (slots[i].epoch == epoch && slots[i].seq == seq && slots[i].count == count &&
                slots[i].total == total && slots[i].place == place) {
                match_i = i;
                break;
            }
            if (slots[i].created_ms < slots[oldest_i].created_ms) oldest_i = i;
        }
    }
    int k = match_i >= 0 ? match_i : (free_i >= 0 ? free_i : oldest_i);
    if (match_i < 0) {
        slots[k].used = 1;
        slots[k].epoch = epoch;
        slots[k].seq = seq;
        slots[k].total = total;
        slots[k].place = place;
        slots[k].count = count;
        slots[k].got_mask = 0;
        slots[k].created_ms = now;
    }
    memcpy(slots[k].buf + off, pkt + 20, chunk);
    slots[k].got_mask |= (uint8_t)(1u << idx);
    if (slots[k].got_mask == (uint8_t)((1u << count) - 1u)) {
        *out_place = slots[k].place;
        memcpy(out_msg, slots[k].buf, slots[k].total);
        *out_len = slots[k].total;
        slots[k].used = 0;
        return 1;
    }
    return 0;
}

static void broadcast_room(DirectCore *c, uint64_t now) {
    for (int i = 0; i < STUB_PEERS_MAX; i++) {
        if (c->peers[i].active && c->peers[i].admitted && !c->peers[i].dying) {
            send_room_pkt(c, &c->peers[i].addr);
            c->peers[i].next_tx_ms = now + 1000;
        }
    }
    emit_lobby(c, now);
}

static void start_peer_bye(DirectCore *c, StubPeer *p, uint8_t reason, uint64_t now) {
    if (p->admitted) {
        if (p->place < SPRB_SLOTS) c->slots[p->place] = 0;
        p->admitted = 0;
        c->epoch++;
        broadcast_room(c, now);
    }
    p->knocking = 0;
    p->dying = 1;
    p->bye_reason = reason;
    p->bye_left = 2;
    send_bye_pkt(c, &p->addr, reason);
    p->next_bye_ms = now + 70;
}

static int host_free_place(const DirectCore *c) {
    int occupied = 0, knocking = 0;
    for (int i = 0; i < SPRB_SLOTS; i++)
        if (c->slots[i]) occupied++;
    for (int i = 0; i < STUB_PEERS_MAX; i++)
        if (c->peers[i].active && c->peers[i].knocking) knocking++;
    if (occupied + knocking >= SPRB_SLOTS) return -1;
    for (int i = 1; i < SPRB_SLOTS; i++)
        if (!c->slots[i]) return i;
    return -1;
}

static void host_handle_hello(DirectCore *c, const DirectAddr *from, const uint8_t *pkt, size_t len, uint64_t now) {
    if (len != 48 || from->addr != STUB_LOOPBACK) return;
    uint8_t inv_id = pkt[5];
    uint64_t player_id = sprb_r64(pkt + 8);
    const uint8_t *secret = pkt + 16;
    if (!inv_id || inv_id > SPRD_INVITE_ID_MAX || !player_id) return;

    // Duplicate HELLO from already-tracked peer: re-send current state.
    for (int i = 0; i < STUB_PEERS_MAX; i++) {
        if (c->peers[i].active && !c->peers[i].dying && addr_eq(&c->peers[i].addr, from) &&
            c->peers[i].player_id == player_id) {
            c->peers[i].last_rx_ms = now;
            if (c->peers[i].admitted) send_room_pkt(c, from);
            else if (c->peers[i].knocking) send_wait_pkt(c, from, c->peers[i].knock_code);
            return;
        }
    }

    StubInvite *inv = &c->invites[inv_id - 1];
    if (inv->ended && !memcmp(inv->secret, secret, 32)) {
        c->old_invite_hits++;
        if (!c->last_old_status_ms || now - c->last_old_status_ms >= 1000) {
            c->last_old_status_ms = now;
            emit_status(c, SPRD_ST_OLD_INVITE, c->old_invite_hits);
        }
        return;
    }
    if (!inv->live || now >= inv->expires_ms || memcmp(inv->secret, secret, 32) != 0) return;

    inv->live = 0;
    inv->ended = 1;

    // Reject duplicate player id.
    int dup = (player_id == c->self_id);
    for (int i = 0; i < STUB_PEERS_MAX && !dup; i++)
        if (c->peers[i].active && !c->peers[i].dying && c->peers[i].player_id == player_id) dup = 1;
    if (dup) {
        send_bye_pkt(c, from, STUB_BYE_REFUSED);
        return;
    }

    int place = host_free_place(c);
    int pslot = -1;
    for (int i = 0; i < STUB_PEERS_MAX; i++)
        if (!c->peers[i].active) { pslot = i; break; }
    if (place < 0 || pslot < 0) {
        send_bye_pkt(c, from, STUB_BYE_FULL);
        return;
    }

    StubPeer *p = &c->peers[pslot];
    memset(p, 0, sizeof *p);
    p->active = 1;
    p->player_id = player_id;
    p->addr = *from;
    p->last_rx_ms = now;
    p->next_tx_ms = now + 1000;

    if (c->confirm) {
        p->knocking = 1;
        p->knock_since = now;
        p->knock_code = (uint32_t)(sprb_r64(secret) % 1000000u);
        uint8_t out[SPRB_FRAME_MAX];
        emit_frame(c, out, sprd_put_player(out, SPRD_KNOCK, player_id, p->knock_code));
        send_wait_pkt(c, from, p->knock_code);
    } else {
        p->admitted = 1;
        p->place = (uint8_t)place;
        c->slots[place] = player_id;
        c->epoch++;
        broadcast_room(c, now);
    }
}

static int lan_frame_ok(const uint8_t *p, uint32_t n, uint32_t epoch) {
    if (n < 12 || n > SPRB_DATA_MAX) return 0;
    if (p[0] != 0x53 || (p[1] & 0xfe) != 0x20) return 0;
    uint16_t src = (uint16_t)((uint16_t)p[2] << 8 | p[3]);
    uint16_t dst = (uint16_t)((uint16_t)p[4] << 8 | p[5]);
    uint16_t len = (uint16_t)((uint16_t)p[6] << 8 | p[7]);
    uint32_t ep = ((uint32_t)p[8] << 24) | ((uint32_t)p[9] << 16) | ((uint32_t)p[10] << 8) | p[11];
    if (!src || len != n - 12 || ep != epoch) return 0;
    return dst == 35000 || (dst == 49152 && p[1] == 0x20);
}

static void host_handle_msg(DirectCore *c, int src_place, uint8_t dst_place, const uint8_t *msg, uint32_t len) {
    if (dst_place >= SPRB_SLOTS || dst_place == src_place || !c->slots[dst_place]) return;
    if (!lan_frame_ok(msg, len, c->epoch)) return;
    if (dst_place == 0) {
        uint64_t from_id = c->slots[src_place];
        if (!is_allowed_peer(c, from_id)) return;
        uint8_t out[SPRB_FRAME_MAX];
        emit_frame(c, out, sprb_put_data(out, SPRB_RECV_MSG, from_id, msg, len));
        return;
    }
    for (int i = 0; i < STUB_PEERS_MAX; i++) {
        if (c->peers[i].active && c->peers[i].admitted && !c->peers[i].dying && c->peers[i].place == dst_place) {
            send_pieces(c, &c->peers[i].addr, (uint8_t)src_place, msg, len);
            break;
        }
    }
}

DirectCore *direct_new(const DirectIo *io, uint64_t now_ms) {
    (void)now_ms;
    if (!io || !io->open || !io->packet || !io->frame || !io->random) return NULL;
    DirectCore *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->io = *io;
    c->self_id = rand_nonzero_u64(c);
    if (!c->self_id || !c->io.random(c->io.user, c->host_key, sizeof c->host_key)) {
        direct_free(c);
        return NULL;
    }
    return c;
}

void direct_from_game(DirectCore *c, const SprbFrame *f, uint64_t now) {
    if (!c || !f || c->done || c->quitting) return;

    if (f->type == SPRB_HELLO) {
        if (c->hello_seen) { emit_error(c, SPRB_ERR_PROTOCOL); c->done = 1; return; }
        c->hello_seen = 1;
        uint8_t out[SPRB_FRAME_MAX];
        emit_frame(c, out, sprb_put_u64(out, SPRB_HELLO_ACK, c->self_id));
        return;
    }
    if (!c->hello_seen) { emit_error(c, SPRB_ERR_PROTOCOL); c->done = 1; return; }

    switch (f->type) {
    case SPRD_HOST: {
        if (c->role) { emit_error(c, SPRB_ERR_PROTOCOL); c->done = 1; return; }
        uint32_t port = sprb_r32(f->body);
        uint32_t flags = sprb_r32(f->body + 4);
        if (!sprd_port_ok(port)) { emit_error(c, SPRB_ERR_PROTOCOL); c->done = 1; return; }
        int err = c->io.open(c->io.user, (uint16_t)port, NULL);
        if (err) { emit_error(c, (uint32_t)err); c->done = 1; return; }
        c->role = 1;
        c->confirm = (flags & SPRD_HOST_CONFIRM) != 0;
        c->epoch = 1;
        c->slots[0] = c->self_id;
        emit_lobby(c, now);
        break;
    }
    case SPRD_JOIN: {
        if (c->role) { emit_error(c, SPRB_ERR_PROTOCOL); c->done = 1; return; }
        SprdInvite inv;
        if (!sprd_invite_read((const char *)f->body, &inv) || inv.addr != STUB_LOOPBACK) {
            emit_error(c, SPRD_ERR_BAD_INVITE);
            c->done = 1;
            return;
        }
        DirectAddr peer = {.addr = inv.addr, .port = inv.port};
        int err = c->io.open(c->io.user, 0, &peer);
        if (err) { emit_error(c, (uint32_t)err); c->done = 1; return; }
        c->role = 2;
        c->host_addr = peer;
        c->join_inv = inv;
        c->last_host_rx_ms = now;
        c->hello_tries = 0;
        c->next_hello_ms = now;
        emit_status(c, SPRD_ST_CONNECTING, 0);
        direct_tick(c, now);
        break;
    }
    case SPRD_NEW_INVITE: {
        if (c->role != 1) { emit_error(c, SPRB_ERR_PROTOCOL); return; }
        uint32_t kind = sprb_r32(f->body);
        uint32_t addr = sprb_r32(f->body + 4);
        uint32_t port = sprb_r32(f->body + 8);
        if (!sprd_endpoint_ok(kind, addr, port) || addr != STUB_LOOPBACK || sprb_r32(f->body + 12) != 1) {
            emit_error(c, SPRD_ERR_BAD_INVITE);
            return;
        }
        int open_cnt = 0;
        for (int i = 0; i < SPRD_INVITE_ID_MAX; i++) {
            if (c->invites[i].live && now >= c->invites[i].expires_ms) {
                c->invites[i].live = 0;
                c->invites[i].ended = 1;
            }
            if (c->invites[i].live) open_cnt++;
        }
        if (open_cnt >= STUB_INVITES_MAX || c->next_invite_id >= SPRD_INVITE_ID_MAX) {
            emit_status(c, SPRD_ST_INVITES_FULL, 0);
            return;
        }
        uint8_t id = ++c->next_invite_id;
        StubInvite *si = &c->invites[id - 1];
        si->live = 1;
        si->ended = 0;
        si->id = id;
        si->expires_ms = now + 600000u;
        if (!c->io.random(c->io.user, si->secret, sizeof si->secret)) { c->done = 1; return; }

        SprdInvite v = {.id = id, .kind = (uint8_t)kind, .addr = addr, .port = (uint16_t)port};
        memcpy(v.host_key, c->host_key, 32);
        memcpy(v.secret, si->secret, 32);
        char txt[SPRD_INVITE_LEN + 1];
        if (!sprd_invite_write(&v, txt)) { emit_error(c, SPRD_ERR_BAD_INVITE); return; }
        uint8_t out[SPRB_FRAME_MAX];
        emit_frame(c, out, sprd_put(out, SPRD_INVITE, txt, SPRD_INVITE_LEN));
        break;
    }
    case SPRD_SET_CONFIRM:
        if (c->role == 1) c->confirm = sprb_r32(f->body) != 0;
        break;
    case SPRD_ANSWER: {
        if (c->role != 1) break;
        uint64_t player = sprb_r64(f->body);
        uint32_t allow = sprb_r32(f->body + 8);
        for (int i = 0; i < STUB_PEERS_MAX; i++) {
            StubPeer *p = &c->peers[i];
            if (!p->active || !p->knocking || p->player_id != player) continue;
            p->knocking = 0;
            if (!allow) {
                start_peer_bye(c, p, STUB_BYE_REFUSED, now);
            } else {
                int place = -1;
                for (int s = 1; s < SPRB_SLOTS; s++)
                    if (!c->slots[s]) { place = s; break; }
                if (place < 0) {
                    start_peer_bye(c, p, STUB_BYE_FULL, now);
                } else {
                    p->admitted = 1;
                    p->place = (uint8_t)place;
                    c->slots[place] = player;
                    c->epoch++;
                    broadcast_room(c, now);
                }
            }
            break;
        }
        break;
    }
    case SPRD_REMOVE: {
        if (c->role != 1) break;
        uint64_t player = sprb_r64(f->body);
        for (int i = 0; i < STUB_PEERS_MAX; i++) {
            if (c->peers[i].active && c->peers[i].admitted && c->peers[i].player_id == player) {
                start_peer_bye(c, &c->peers[i], STUB_BYE_REMOVED, now);
                break;
            }
        }
        break;
    }
    case SPRB_SET_ALLOWED_PEERS: {
        uint32_t ep = 0, cnt = 0;
        uint64_t peers[SPRB_SLOTS - 1] = {0};
        if (sprb_get_allowed(f, &ep, peers, &cnt)) {
            c->allowed_count = cnt;
            for (uint32_t i = 0; i < cnt; i++) c->allowed[i] = peers[i];
        }
        break;
    }
    case SPRB_SEND_UNRELIABLE: {
        if (f->len <= 8) break;
        uint64_t to = sprb_r64(f->body);
        const uint8_t *msg = f->body + 8;
        uint32_t mlen = f->len - 8;
        if (!is_allowed_peer(c, to)) break;
        int dst = slot_of(c, to);
        if (dst < 0) break;
        if (c->role == 1 && dst > 0) {
            host_handle_msg(c, 0, (uint8_t)dst, msg, mlen);
        } else if (c->role == 2 && c->joined && to != c->self_id) {
            send_pieces(c, &c->host_addr, (uint8_t)dst, msg, mlen);
        }
        break;
    }
    case SPRB_LEAVE_LOBBY:
    case SPRB_SHUTDOWN:
        direct_quit(c, now);
        break;
    default:
        emit_error(c, SPRB_ERR_PROTOCOL);
        c->done = 1;
        break;
    }
}

void direct_from_net(DirectCore *c, const DirectAddr *from, const uint8_t *p, size_t len, uint64_t now) {
    if (!c || !from || !p || len < 8 || c->done) return;
    if (sprb_r32(p) != STUB_MAGIC) return;
    uint8_t kind = p[4];

    if (c->role == 1) {
        if (kind == STUB_PKT_HELLO) {
            host_handle_hello(c, from, p, len, now);
            return;
        }
        StubPeer *peer = NULL;
        for (int i = 0; i < STUB_PEERS_MAX; i++) {
            if (c->peers[i].active && !c->peers[i].dying && addr_eq(&c->peers[i].addr, from)) {
                peer = &c->peers[i];
                break;
            }
        }
        if (!peer) return;
        peer->last_rx_ms = now;

        if (kind == STUB_PKT_PING && len == 12) {
            if (peer->admitted && sprb_r32(p + 8) < c->epoch) send_room_pkt(c, from);
        } else if (kind == STUB_PKT_BYE && len == 8) {
            if (peer->knocking) {
                uint8_t out[SPRB_FRAME_MAX];
                emit_frame(c, out, sprd_put_player(out, SPRD_KNOCK_END, peer->player_id, 0));
                peer->active = 0;
            } else if (peer->admitted) {
                c->slots[peer->place] = 0;
                peer->active = 0;
                c->epoch++;
                broadcast_room(c, now);
            }
        } else if (kind == STUB_PKT_PIECE && peer->admitted) {
            uint8_t dst_place = 0, msg[SPRB_DATA_MAX];
            uint32_t mlen = 0;
            if (reasm_push(peer->reasm, c->epoch, p, len, now, &dst_place, msg, &mlen))
                host_handle_msg(c, peer->place, dst_place, msg, mlen);
        }
        return;
    }

    if (c->role == 2) {
        if (!addr_eq(from, &c->host_addr)) return;
        c->last_host_rx_ms = now;

        if (kind == STUB_PKT_WAIT && len == 12 && !c->joined) {
            c->hello_tries = 99;
            if (!c->waiting_sent) {
                c->waiting_sent = 1;
                emit_status(c, SPRD_ST_WAITING, sprb_r32(p + 8));
            }
            if (!c->next_ping_ms) c->next_ping_ms = now + 1000;
        } else if (kind == STUB_PKT_ROOM && len == 44) {
            uint32_t ep = sprb_r32(p + 8);
            uint64_t ns[SPRB_SLOTS];
            for (int i = 0; i < SPRB_SLOTS; i++) ns[i] = sprb_r64(p + 12 + 8 * i);
            int mine = -1;
            for (int i = 0; i < SPRB_SLOTS; i++)
                if (ns[i] == c->self_id) mine = i;
            if (mine < 1 || !ns[0] || ep < c->epoch) {
                emit_error(c, SPRD_ERR_LOST);
                c->done = 1;
                return;
            }
            c->hello_tries = 99;
            int changed = !c->joined || ep > c->epoch;
            c->joined = 1;
            c->epoch = ep;
            memcpy(c->slots, ns, sizeof c->slots);
            if (!c->next_ping_ms) {
                send_ping_pkt(c);
                c->next_ping_ms = now + 1000;
            }
            if (changed) emit_lobby(c, now);
        } else if (kind == STUB_PKT_BYE && len == 8) {
            uint8_t reason = p[5];
            if (reason == STUB_BYE_CLOSED) {
                uint8_t out[SPRB_FRAME_MAX];
                emit_frame(c, out, sprb_put(out, SPRB_LOBBY_GONE, NULL, 0));
            } else if (reason == STUB_BYE_FULL) {
                emit_error(c, SPRD_ERR_FULL);
            } else if (reason == STUB_BYE_REFUSED) {
                emit_error(c, SPRD_ERR_REFUSED);
            } else if (reason == STUB_BYE_REMOVED) {
                emit_error(c, SPRD_ERR_REMOVED);
            } else {
                emit_error(c, SPRD_ERR_LOST);
            }
            c->done = 1;
        } else if (kind == STUB_PKT_PIECE && c->joined) {
            uint8_t src_place = 0, msg[SPRB_DATA_MAX];
            uint32_t mlen = 0;
            if (reasm_push(c->friend_reasm, c->epoch, p, len, now, &src_place, msg, &mlen)) {
                if (src_place < SPRB_SLOTS && c->slots[src_place] && c->slots[src_place] != c->self_id &&
                    is_allowed_peer(c, c->slots[src_place])) {
                    uint8_t out[SPRB_FRAME_MAX];
                    emit_frame(c, out, sprb_put_data(out, SPRB_RECV_MSG, c->slots[src_place], msg, mlen));
                }
            }
        }
    }
}

void direct_tick(DirectCore *c, uint64_t now) {
    if (!c || c->done) return;

    if (c->quitting) {
        if (now >= c->quit_next_ms) {
            if (c->quit_left > 0) {
                if (c->role == 1) {
                    for (int i = 0; i < STUB_PEERS_MAX; i++)
                        if (c->peers[i].active) send_bye_pkt(c, &c->peers[i].addr, STUB_BYE_CLOSED);
                } else if (c->role == 2) {
                    send_bye_pkt(c, &c->host_addr, STUB_BYE_LEAVE);
                }
                c->quit_left--;
                c->quit_next_ms = now + 70;
            } else {
                c->done = 1;
            }
        }
        return;
    }

    if (c->role == 1) {
        if (now >= c->next_state_ms) emit_lobby(c, now);
        for (int i = 0; i < STUB_PEERS_MAX; i++) {
            StubPeer *p = &c->peers[i];
            if (!p->active) continue;
            if (p->dying) {
                if (now >= p->next_bye_ms) {
                    if (p->bye_left > 0) {
                        send_bye_pkt(c, &p->addr, p->bye_reason);
                        p->bye_left--;
                        p->next_bye_ms = now + 70;
                    } else {
                        p->active = 0;
                    }
                }
                continue;
            }
            if (now - p->last_rx_ms >= 8000) {
                uint64_t pid = p->player_id;
                if (p->knocking) {
                    uint8_t out[SPRB_FRAME_MAX];
                    emit_frame(c, out, sprd_put_player(out, SPRD_KNOCK_END, pid, 0));
                    p->active = 0;
                } else if (p->admitted) {
                    c->slots[p->place] = 0;
                    p->active = 0;
                    c->epoch++;
                    broadcast_room(c, now);
                    uint8_t out[SPRB_FRAME_MAX];
                    emit_frame(c, out, sprb_put_u64(out, SPRB_PEER_LOST, pid));
                }
                continue;
            }
            if (p->knocking && now - p->knock_since >= 60000) {
                uint8_t out[SPRB_FRAME_MAX];
                emit_frame(c, out, sprd_put_player(out, SPRD_KNOCK_END, p->player_id, 0));
                start_peer_bye(c, p, STUB_BYE_REFUSED, now);
                continue;
            }
            if (now >= p->next_tx_ms) {
                if (p->admitted) send_room_pkt(c, &p->addr);
                else if (p->knocking) send_wait_pkt(c, &p->addr, p->knock_code);
                p->next_tx_ms = now + 1000;
            }
        }
        return;
    }

    if (c->role == 2) {
        if (!c->joined && !c->waiting_sent) {
            if (now >= c->next_hello_ms) {
                if (c->hello_tries >= 10) {
                    emit_error(c, SPRD_ERR_NO_ANSWER);
                    c->done = 1;
                    return;
                }
                uint8_t pkt[48];
                sprb_w32(pkt, STUB_MAGIC);
                pkt[4] = STUB_PKT_HELLO;
                pkt[5] = c->join_inv.id;
                pkt[6] = pkt[7] = 0;
                sprb_w64(pkt + 8, c->self_id);
                memcpy(pkt + 16, c->join_inv.secret, 32);
                c->io.packet(c->io.user, &c->host_addr, pkt, sizeof pkt);
                c->hello_tries++;
                c->next_hello_ms = now + 1000;
            }
            return;
        }
        if (now - c->last_host_rx_ms >= 8000) {
            emit_error(c, SPRD_ERR_LOST);
            c->done = 1;
            return;
        }
        if (c->next_ping_ms && now >= c->next_ping_ms) {
            send_ping_pkt(c);
            c->next_ping_ms = now + 1000;
        }
        if (c->joined && now >= c->next_state_ms) emit_lobby(c, now);
    }
}

static uint64_t min_u64(uint64_t a, uint64_t b) { return a < b ? a : b; }

uint64_t direct_next(const DirectCore *c) {
    if (!c || c->done) return 0;
    if (c->quitting) return c->quit_next_ms;
    uint64_t next = UINT64_MAX;
    if (c->role == 1) {
        next = min_u64(next, c->next_state_ms);
        for (int i = 0; i < STUB_PEERS_MAX; i++) {
            const StubPeer *p = &c->peers[i];
            if (!p->active) continue;
            if (p->dying) {
                next = min_u64(next, p->next_bye_ms);
            } else {
                next = min_u64(next, p->next_tx_ms);
                next = min_u64(next, p->last_rx_ms + 8000);
                if (p->knocking) next = min_u64(next, p->knock_since + 60000);
            }
        }
    } else if (c->role == 2) {
        if (!c->joined && !c->waiting_sent) {
            next = min_u64(next, c->next_hello_ms);
        } else {
            if (c->next_ping_ms) next = min_u64(next, c->next_ping_ms);
            if (c->joined) next = min_u64(next, c->next_state_ms);
            next = min_u64(next, c->last_host_rx_ms + 8000);
        }
    }
    return next;
}

void direct_quit(DirectCore *c, uint64_t now) {
    if (!c || c->done || c->quitting) return;
    if (!c->role) { c->done = 1; return; }
    int any_peer = (c->role == 2);
    for (int i = 0; c->role == 1 && i < STUB_PEERS_MAX; i++)
        if (c->peers[i].active) any_peer = 1;
    if (!any_peer) { c->done = 1; return; }
    c->quitting = 1;
    c->quit_left = 3;
    c->quit_next_ms = now;
    direct_tick(c, now);
}

int direct_done(const DirectCore *c) { return !c || c->done; }

void direct_free(DirectCore *c) {
    if (!c) return;
    wipe(c, sizeof *c);
    free(c);
}
