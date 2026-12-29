// Direct connection v1. The caller supplies time, entropy and both message boundaries. See PROTOCOL.md.
#include "direct_core.h"
#include "direct_noise.h"
#include "../third_party/monocypher/monocypher.h"
#include <stdlib.h>

enum { HELLO = 1, RETRY, INIT, RESP, DATA };
enum { PING = 1, WAIT, ROOM, BYE, PIECE };
enum { LEAVING = 1, FULL, REFUSED, REMOVED, CLOSED };
enum { IDLE, READY, HOST, FRIEND, STOP };
enum { UNUSED, DIAL, PENDING, ASK, PLAY };
enum { OPEN = 8, SESSIONS = OPEN + 3, IDS = SPRD_INVITE_ID_MAX + 1, PART = 1100, PPS = 1500 };
enum { ARRIVALS = SPRD_INVITE_ID_MAX * SPRD_USES_MAX + 1 };   // everybody who can ever prove an invitation of a room; 0: a friend's own side

typedef struct {
    uint8_t gate[32], noise[32];
    uint64_t until, retry_at[10];
    unsigned attempts, retries;
    unsigned uses;                      // how many friends it still lets knock
    int shared;                         // made for more than one: each of them needs the host's answer
} Invite;

typedef struct {
    uint64_t until, order;
    uint32_t seq;
    unsigned place, total, mask;
    uint8_t data[SPRB_DATA_MAX];
} Assembly;

typedef struct {
    DirectAddr addr;
    int state, id, place;
    unsigned came;                      // the host's count of arrivals, from knock() on
    uint32_t local, remote, seq;
    uint64_t player, expires, next, answer, tx, highest, seen[16], room_counter;
    DirectKeys keys;
    uint8_t hash[32], resp[1200];
    uint64_t pieces[PPS], order;
    unsigned cursor;
    Assembly parts[8];
} Session;

typedef struct {
    uint64_t last;
    uint32_t messages, bytes;
    int started;
} Budget;

typedef struct {
    DirectAddr addr;
    uint64_t next;
    unsigned left;
    uint8_t wire[2][36];
} Goodbye;

struct DirectCore {
    DirectIo io;
    int role, confirm, issued, mine;
    uint64_t self, lobby_at, allowed[3];
    SprbLobby room;
    Budget limit[4][4];
    Session sessions[SESSIONS];
    Invite invites[IDS];
    Goodbye byes[ARRIVALS];             // by Session.came
    uint64_t players[ARRIVALS];         // who came, for the whole room
    unsigned arrived;
    unsigned closing, retries, calculations, changes;
    uint64_t change_at[10];
    uint64_t retry_at[50], noise_at[10], report_at;
    uint32_t old, reported;
    uint8_t secret[32], pub[32], cookie[32];
    DirectNoise handshake;
    uint8_t init[1200], random[16];
    int hellos, inits;
};

static uint64_t after(uint64_t t, unsigned ms) {
    return UINT64_MAX - t < ms ? UINT64_MAX : t + ms;
}

static int same(const DirectAddr *a, const DirectAddr *b) {
    return a->addr == b->addr && a->port == b->port;
}

static void emit(DirectCore *c, uint16_t type, const void *body, uint32_t n) {
    uint8_t buf[SPRB_FRAME_MAX];
    uint32_t size = sprd_type(type) ? sprd_put(buf, type, body, n) : sprb_put(buf, type, body, n);
    if (size) c->io.frame(c->io.user, buf, size);
    if (type == SPRD_INVITE) crypto_wipe(buf, size);
}

static void status(DirectCore *c, uint32_t what, uint32_t number) {
    uint8_t b[8];
    sprb_w32(b, what);
    sprb_w32(b + 4, number);
    emit(c, SPRD_STATUS, b, 8);
}

static void stop(DirectCore *c) {
    c->role = STOP;
    crypto_wipe(c->secret, sizeof c->secret);
    crypto_wipe(c->cookie, sizeof c->cookie);
    crypto_wipe(&c->handshake, sizeof c->handshake);
    crypto_wipe(c->invites, sizeof c->invites);
    crypto_wipe(c->sessions, sizeof c->sessions);
}

static void end(DirectCore *c, uint32_t error, uint64_t now) {
    if (c->role == HOST) direct_quit(c, now);
    else stop(c);
    uint8_t b[4];
    sprb_w32(b, error);
    if (error) emit(c, SPRB_ERROR, b, 4);
    else emit(c, SPRB_LOBBY_GONE, NULL, 0);
}

static void send_byes(DirectCore *c, uint64_t now);

static int draw(DirectCore *c, void *p, size_t n, uint64_t now) {
    if (c->io.random(c->io.user, p, n)) return 1;
    end(c, SPRB_ERR_INTERNAL, now);
    // The I/O loop exits immediately on entropy failure. Flush the sealed copies now.
    send_byes(c, UINT64_MAX);
    return 0;
}

static int session_id(DirectCore *c, uint32_t *id, uint64_t now) {
    for (int tries = 0; tries < 16; tries++) {
        uint32_t v;
        if (!draw(c, &v, sizeof v, now)) return 0;
        for (int i = 0; i < SESSIONS; i++)
            if (c->sessions[i].local == v) v = 0;
        if (v) {
            *id = v;
            return 1;
        }
    }
    end(c, SPRB_ERR_INTERNAL, now);
    return 0;
}

static void derive(Invite *v, const SprdInvite *in) {
    uint8_t b[43] = "SPRD1 gate";
    memcpy(b + 10, in->host_key, 32);
    crypto_blake2b_keyed(v->gate, 32, in->secret, 32, b, 42);
    memcpy(b, "SPRD1 noise", 11);
    memcpy(b + 11, in->host_key, 32);
    crypto_blake2b_keyed(v->noise, 32, in->secret, 32, b, 43);
}

static void retire(Invite *v) {
    v->until = 0;
    v->uses = 0;
    crypto_wipe(v->noise, sizeof v->noise);
}

// Somebody proved this invitation, which costs one use whatever the host answers.
static void spend(Invite *v) {
    if (v->until && v->uses > 1) v->uses--, v->attempts = 0;
    else retire(v);
}

// An eighth successful calculation reserves the invitation only for the pending session.
static void expire(DirectCore *c, uint64_t now) {
    for (int i = 0; i < SESSIONS; i++) {
        Session *s = &c->sessions[i];
        if (s->state != PENDING || now < s->expires) continue;
        Invite *v = &c->invites[s->id];
        if (v->attempts >= 8) retire(v);
        crypto_wipe(s, sizeof *s);
    }
    for (int i = 1; i <= c->issued; i++) {
        Invite *v = &c->invites[i];
        if (v->until && now >= v->until) retire(v);
    }
}

static int full(const DirectCore *c) {
    return c->room.slots[1] && c->room.slots[2] && c->room.slots[3];
}

static void invite(DirectCore *c, const uint8_t *b, uint64_t now) {
    uint32_t kind = sprb_r32(b), addr = sprb_r32(b + 4), port = sprb_r32(b + 8), uses = sprb_r32(b + 12);
    if (!sprd_endpoint_ok(kind, addr, port) || !uses || uses > SPRD_USES_MAX) {
        status(c, SPRD_ST_INVITE_REFUSED, 0);
        return;
    }
    expire(c, now);
    int open = 0;
    for (int i = 1; i <= c->issued; i++) open += c->invites[i].until > now;
    if (open >= OPEN || c->issued >= SPRD_INVITE_ID_MAX || (uses > 1 && full(c))) {
        status(c, SPRD_ST_INVITES_FULL, 0);
        return;
    }
    SprdInvite in = { .id = ++c->issued, .kind = kind, .addr = addr, .port = port };
    if (draw(c, in.secret, 32, now)) {
        char text[SPRD_INVITE_LEN + 1];
        Invite *v = &c->invites[in.id];
        memcpy(in.host_key, c->pub, 32);
        derive(v, &in);
        v->until = after(now, 600000);
        v->uses = uses;
        v->shared = uses > 1;
        if (sprd_invite_write(&in, text)) emit(c, SPRD_INVITE, text, SPRD_INVITE_LEN);
        crypto_wipe(text, sizeof text);
    }
    crypto_wipe(&in, sizeof in);
}

static void mac(uint8_t tag[16], const Invite *v, const uint8_t *p, size_t n) {
    crypto_blake2b_keyed(tag, 16, v->gate, 32, p, n);
}

static void cookie(uint8_t tag[16], DirectCore *c, const DirectAddr *from, const uint8_t *p) {
    uint8_t b[33] = "cookie";
    sprb_w32(b + 6, from->addr);
    sprb_w16(b + 10, from->port);
    b[12] = p[2];
    memcpy(b + 13, p + 4, 20);
    crypto_blake2b_keyed(tag, 16, c->cookie, 32, b, sizeof b);
}

static void start(DirectCore *c, DirectNoise *h, const uint8_t *p) {
    uint8_t prologue[48] = "SPR-DIRECT";
    memcpy(prologue + 10, p + 1, 2);
    memcpy(prologue + 12, p + 4, 36);
    noise_start(h, c->pub, c->invites[p[2]].noise, prologue, sizeof prologue);
}

// A ring of release times enforces the limit even across second boundaries.
static int take(uint64_t *ring, unsigned *cursor, unsigned n, uint64_t now) {
    if (ring[*cursor] > now) return 0;
    ring[*cursor] = after(now, 1000);
    *cursor = (*cursor + 1) % n;
    return 1;
}

static void report(DirectCore *c, uint64_t now) {
    if (c->old != c->reported && now >= c->report_at) {
        status(c, SPRD_ST_OLD_INVITE, c->old);
        c->reported = c->old;
        c->report_at = after(now, 1000);
    }
}

static void respond(DirectCore *c, const DirectAddr *from, const uint8_t *p, uint64_t now) {
    Invite *v = &c->invites[p[2]];
    uint8_t tag[16];
    if (p[0] == HELLO) {
        if (memcmp(p + 20, (const uint8_t[92]){0}, 92)) return;
        mac(tag, v, p, 112);
        if (crypto_verify16(tag, p + 112)) return;
        expire(c, now);
        if (!v->until) {
            for (int i = 0; i < SESSIONS; i++) {
                Session *s = &c->sessions[i];
                if (s->state >= ASK && now < s->expires && same(&s->addr, from)) return;
            }
            if (c->old < UINT32_MAX) c->old++;
            report(c, now);
            return;
        }
        if (!take(v->retry_at, &v->retries, 10, now)) return;
        if (!take(c->retry_at, &c->retries, 50, now)) return;
        uint8_t r[56] = {RETRY, 1, p[2]};
        memcpy(r + 4, p + 4, 16);
        sprb_w32(r + 20, (uint32_t)now);
        cookie(r + 24, c, from, r);
        mac(r + 40, v, r, 40);
        c->io.packet(c->io.user, from, r, sizeof r);
        return;
    }
    if (now >= v->until || memcmp(p + 104, (const uint8_t[1080]){0}, 1080)) return;
    mac(tag, v, p, 1184);
    if (crypto_verify16(tag, p + 1184) || (uint32_t)now - sprb_r32(p + 20) > 10000) return;
    cookie(tag, c, from, p);
    if (crypto_verify16(tag, p + 24)) return;

    expire(c, now);
    if (!v->until) return;
    Session *slot = NULL;
    uint8_t hash[32];
    crypto_blake2b(hash, 32, p, 1200);
    for (int i = 0; i < SESSIONS; i++) {
        Session *s = &c->sessions[i];
        if (!s->state) slot = s;
        if (s->state < PENDING || s->id != p[2]) continue;
        int again = same(&s->addr, from) && !crypto_verify32(s->hash, hash);
        if (s->state == PENDING && again) c->io.packet(c->io.user, from, s->resp, sizeof s->resp);
        // A late copy from somebody who is past this point must not hold up the next friend of a shared invitation.
        if (s->state == PENDING || again) return;
    }
    if (!slot || !take(c->noise_at, &c->calculations, 10, now)) return;
    // Count every calculation, including failures. Caching a sender before Noise opens is forbidden.
    v->attempts++;
    DirectNoise h;
    uint8_t plain[16], reply[1144] = {0}, e[32];
    uint32_t id;
    start(c, &h, p);
    if (noise_read1(&h, c->secret, plain, p + 40, 16) && sprb_r32(plain) && !sprb_r32(plain + 4) &&
        sprb_r64(plain + 8) && session_id(c, &id, now) && draw(c, e, 32, now)) {
        sprb_w32(reply, id);
        if (noise_write2(&h, &slot->keys, e, slot->resp + 8, reply, sizeof reply)) {
            slot->addr = *from;
            slot->state = PENDING;
            slot->id = p[2];
            slot->local = id;
            slot->remote = sprb_r32(plain);
            slot->player = sprb_r64(plain + 8);
            slot->expires = after(now, 5000);
            if (slot->expires > v->until) slot->expires = v->until;
            memcpy(slot->hash, hash, 32);
            memcpy(slot->resp, p, 4);
            slot->resp[0] = RESP;
            sprb_w32(slot->resp + 4, slot->remote);
            c->io.packet(c->io.user, from, slot->resp, sizeof slot->resp);
        }
    }
    if (v->attempts >= 8 && slot->state != PENDING) retire(v);
    crypto_wipe(e, sizeof e);
    crypto_wipe(&h, sizeof h);
}

static void dial(DirectCore *c, Session *s, uint64_t now) {
    s->next = after(now, 1000);
    if (c->inits && c->inits < 5) {
        c->inits++;
        c->io.packet(c->io.user, &s->addr, c->init, sizeof c->init);
        return;
    }
    if (c->hellos >= 10) {
        end(c, SPRD_ERR_NO_ANSWER, now);
        return;
    }
    crypto_wipe(&c->handshake, sizeof c->handshake);
    c->hellos++;
    c->inits = 0;
    uint8_t p[128] = {HELLO, 1, s->id};
    if (!draw(c, c->random, 16, now)) return;
    memcpy(p + 4, c->random, 16);
    mac(p + 112, &c->invites[s->id], p, 112);
    c->io.packet(c->io.user, &s->addr, p, sizeof p);
}

static void seal(Session *s, uint8_t *out, const uint8_t *b, size_t n) {
    sprb_w32(out, DATA);
    sprb_w32(out + 4, s->remote);
    sprb_w64(out + 8, s->tx);
    noise_seal(out + 16, s->keys.tx, s->tx++, out, 16, b, n);
}

static void send_data(DirectCore *c, Session *s, const uint8_t *b, size_t n) {
    uint8_t p[1200];
    if (s->tx == UINT64_MAX) {
        s->expires = 0;
        return;
    }
    seal(s, p, b, n);
    c->io.packet(c->io.user, &s->addr, p, n + 32);
}

static void heartbeat(DirectCore *c, Session *s, uint64_t now) {
    uint8_t b[40] = {0};
    s->next = after(now, 1000);
    sprb_w32(b + 4, c->room.epoch);
    if (c->role == FRIEND) {
        b[0] = PING;
        send_data(c, s, b, 8);
    } else if (s->state == ASK) {
        b[0] = WAIT;
        send_data(c, s, b, 4);
    } else {
        b[0] = ROOM;
        for (int i = 0; i < 4; i++) sprb_w64(b + 8 + i * 8, c->room.slots[i]);
        send_data(c, s, b, 40);
    }
}

static void connect_peer(DirectCore *c, Session *s, const uint8_t *p, uint64_t now) {
    if (s->state != DIAL || p[2] != s->id) return;
    Invite *v = &c->invites[s->id];
    if (p[0] == RETRY) {
        uint8_t tag[16], plain[16] = {0}, e[32];
        mac(tag, v, p, 40);
        if (c->inits || crypto_verify16(tag, p + 40) || crypto_verify16(p + 4, c->random)) return;
        if (!session_id(c, &s->local, now)) return;
        sprb_w32(plain, s->local);
        sprb_w64(plain + 8, c->self);
        memcpy(c->init, p, 40);
        c->init[0] = INIT;
        start(c, &c->handshake, p);
        if (draw(c, e, 32, now)) {
            if (noise_write1(&c->handshake, c->pub, e, c->init + 40, plain, 16)) {
                mac(c->init + 1184, v, c->init, 1184);
                c->inits = 1;
                s->next = after(now, 1000);
                c->io.packet(c->io.user, &s->addr, c->init, sizeof c->init);
            } else end(c, SPRD_ERR_BAD_INVITE, now);
        }
        crypto_wipe(e, sizeof e);
    } else if (c->inits && sprb_r32(p + 4) == s->local) {
        // A forged response must leave the saved transcript intact for the real one.
        DirectNoise h = c->handshake;
        DirectKeys keys;
        uint8_t b[1144];
        if (noise_read2(&h, &keys, b, p + 8, sizeof b) && sprb_r32(b) &&
            !memcmp(b + 4, (const uint8_t[1140]){0}, 1140)) {
            s->remote = sprb_r32(b);
            s->keys = keys;
            s->state = PENDING;
            s->expires = after(now, 8000);
            crypto_wipe(&c->handshake, sizeof c->handshake);
            crypto_wipe(v, sizeof *v);
            heartbeat(c, s, now);
        }
        crypto_wipe(&keys, sizeof keys);
        crypto_wipe(&h, sizeof h);
    }
}

static void lobby(DirectCore *c, uint64_t now) {
    uint8_t b[SPRB_FRAME_MAX];
    c->lobby_at = after(now, 2000);
    c->io.frame(c->io.user, b, sprb_put_lobby(b, &c->room));
}

static void changed(DirectCore *c, uint64_t now) {
    memset(c->allowed, 0, sizeof c->allowed);
    if (c->role == HOST) c->room.epoch++;
    lobby(c, now);
    for (int i = 0; i < SESSIONS; i++) {
        Session *s = &c->sessions[i];
        if (s->state != PLAY) continue;
        for (int j = 0; j < 8; j++) s->parts[j].mask = 0;
        if (c->role == HOST) heartbeat(c, s, now);
    }
}

// Seal all three before discarding the keys. Only ciphertext waits for the next timer.
static void finish(DirectCore *c, Session *s, int reason, uint64_t now) {
    if (reason && s->tx <= UINT64_MAX - 3) {
        Goodbye *g = &c->byes[s->came];
        uint8_t b[4] = {BYE, reason};
        send_data(c, s, b, 4);
        seal(s, g->wire[0], b, 4);
        seal(s, g->wire[1], b, 4);
        g->addr = s->addr;
        g->left = 2;
        g->next = after(now, 75);
        c->closing++;
    }
    crypto_wipe(s, sizeof *s);
}

static void depart(DirectCore *c, Session *s, int reason, int lost, uint64_t now) {
    uint8_t b[8];
    sprb_w64(b, s->player);
    int place = s->place;
    if (s->state == ASK) emit(c, SPRD_KNOCK_END, b, 8);
    if (place && lost) emit(c, SPRB_PEER_LOST, b, 8);   // game still knows this player
    finish(c, s, reason, now);
    if (place) {
        c->room.slots[place] = 0;
        changed(c, now);
    }
}

static void admit(DirectCore *c, Session *s, uint64_t now) {
    for (int i = 1; i < 4; i++) {
        if (c->room.slots[i]) continue;
        s->state = PLAY;
        s->place = i;
        c->room.slots[i] = s->player;
        // The squad is complete: an invitation for all of it has done its work, also when a use is left.
        if (full(c)) {
            for (int k = 1; k <= c->issued; k++)
                if (c->invites[k].shared) retire(&c->invites[k]);
            // A proof on its way must not let somebody in when a place opens again.
            for (int k = 0; k < SESSIONS; k++) {
                Session *p = &c->sessions[k];
                if (p->state == PENDING && c->invites[p->id].shared) crypto_wipe(p, sizeof *p);
            }
        }
        changed(c, now);
        return;
    }
    finish(c, s, FULL, now);
}

static void knock(DirectCore *c, Session *s, uint64_t now) {
    // A number stands for one person as long as the room is open: an answer of the host that crosses with somebody's
    // going can then never let in another one.
    int known = s->player == c->self;
    s->came = ++c->arrived;   // spend() lets at most ARRIVALS - 1 get here
    for (unsigned i = 1; i < s->came; i++) known |= c->players[i] == s->player;
    if (known) {
        finish(c, s, REFUSED, now);
        return;
    }
    c->players[s->came] = s->player;
    int used = 0;
    for (int i = 0; i < SESSIONS; i++) used += c->sessions[i].state >= ASK;
    if (used >= 3) {
        finish(c, s, FULL, now);
        return;
    }
    if (!c->confirm && !c->invites[s->id].shared) {
        admit(c, s, now);
        return;
    }
    s->state = ASK;
    s->answer = after(now, 60000);
    uint8_t b[12];
    sprb_w64(b, s->player);
    sprb_w32(b + 8, s->keys.code);
    emit(c, SPRD_KNOCK, b, 12);
    heartbeat(c, s, now);
}

static int place_of(const uint64_t slots[4], uint64_t player) {
    for (int i = 0; i < 4; i++)
        if (player && slots[i] == player) return i;
    return -1;
}

static int room(DirectCore *c, Session *s, const uint8_t *b, uint64_t counter, uint64_t now) {
    // A change can overtake a heartbeat for the old epoch.
    if (s->state == PLAY && counter < s->room_counter) return 0;
    SprbLobby m = c->room;
    m.epoch = sprb_r32(b + 4);
    for (int i = 0; i < 4; i++) m.slots[i] = sprb_r64(b + 8 + 8 * i);
    m.owner_id = m.slots[0];
    int mine = place_of(m.slots, c->self);
    if (!m.epoch || !m.owner_id || mine <= 0 || (s->state == PLAY &&
        (c->mine != mine || m.owner_id != c->room.owner_id || m.epoch < c->room.epoch))) goto bad;
    for (int i = 1; i < 4; i++)
        if (m.slots[i] && place_of(m.slots, m.slots[i]) != i) goto bad;
    if (m.epoch == c->room.epoch) {
        if (memcmp(m.slots, c->room.slots, sizeof m.slots)) goto bad;
    } else {
        for (int i = 1; i < 4; i++) {
            int previous = place_of(c->room.slots, m.slots[i]);
            if (previous >= 0 && previous != i && m.slots[i] != c->self) goto bad;
        }
        if (!take(c->change_at, &c->changes, 10, now)) return 0;
        c->room = m;
        c->mine = mine;
        s->state = PLAY;
        changed(c, now);
    }
    s->room_counter = counter;
    return 1;
bad:
    end(c, SPRD_ERR_LOST, now);
    return 0;
}

static int charge(Budget *b, uint64_t now, unsigned n) {
    // Milli-tokens keep the fractional refill at 60 Hz.
    uint64_t dt = b->started ? now - b->last : 1000;
    if (dt > 1000) dt = 1000;
    b->last = now;
    b->started = 1;
    b->messages += (uint32_t)dt * 240;
    b->bytes += (uint32_t)dt * 262144;
    if (b->messages > 64000) b->messages = 64000;
    if (b->bytes > 65536000) b->bytes = 65536000;
    if (b->messages < 1000 || b->bytes < n * 1000) return 0;
    b->messages -= 1000;
    b->bytes -= n * 1000;
    return 1;
}

// The enclosed LAN frame alone uses network byte order (lan_router.c, decode_frame).
static uint16_t lan16(const uint8_t *p) {
    return (uint16_t)((unsigned)p[0] << 8 | p[1]);
}

static uint32_t lan32(const uint8_t *p) {
    return (uint32_t)lan16(p) << 16 | lan16(p + 2);
}

static void route(DirectCore *c, int src, int dst, const uint8_t *p, unsigned n, uint64_t now) {
    if (n < 12 || n > SPRB_DATA_MAX || p[0] != 0x53 || (p[1] & 0xfe) != 0x20 || !lan16(p + 2) ||
        lan16(p + 6) != n - 12 || lan32(p + 8) != c->room.epoch) return;
    uint16_t port = lan16(p + 4);
    if (port != 35000 && (port != 49152 || p[1] != 0x20)) return;
    if (src == c->mine || dst == c->mine) {
        uint64_t peer = c->room.slots[src == c->mine ? dst : src];
        if (!peer) return;
        if (peer != c->allowed[0] && peer != c->allowed[1] && peer != c->allowed[2]) return;
    }
    if (!charge(&c->limit[src][dst], now, n)) return;
    if (dst == c->mine) {
        uint8_t out[SPRB_FRAME_MAX];
        c->io.frame(c->io.user, out, sprb_put_data(out, SPRB_RECV_MSG, c->room.slots[src], p, n));
        return;
    }
    for (int i = 0; i < SESSIONS; i++) {
        Session *s = &c->sessions[i];
        if (s->state != PLAY || (c->role == HOST && dst != s->place) || now >= s->expires) continue;
        uint8_t b[16 + PART] = {PIECE, c->role == HOST ? src : dst, 0, (n + PART - 1) / PART};
        sprb_w32(b + 4, c->room.epoch);
        sprb_w32(b + 8, s->seq++);
        sprb_w16(b + 12, n);
        for (unsigned off = 0; off < n; off += PART) {
            unsigned size = n - off > PART ? PART : n - off;
            b[2] = off / PART;
            memcpy(b + 16, p + off, size);
            send_data(c, s, b, size + 16);
        }
        return;
    }
}

static int piece(DirectCore *c, Session *s, const uint8_t *b, size_t n, uint64_t now) {
    if (s->state != PLAY || n <= 16 || n > 16 + PART || sprb_r16(b + 14) ||
        !take(s->pieces, &s->cursor, PPS, now)) return 0;
    unsigned total = sprb_r16(b + 12), index = b[2], count = b[3], place = b[1];
    int src = c->role == HOST ? s->place : (int)place;
    int dst = c->role == HOST ? (int)place : c->mine;
    if (place >= 4 || !c->room.slots[place] || src == dst || sprb_r32(b + 4) != c->room.epoch ||
        !total || total > SPRB_DATA_MAX || count != (total + PART - 1) / PART || index >= count ||
        n - 16 != (index + 1 < count ? PART : total - index * PART)) return 0;
    uint32_t seq = sprb_r32(b + 8);
    Assembly *a = s->parts;
    for (int i = 0; i < 8; i++) {
        Assembly *q = &s->parts[i];
        if (now >= q->until) q->mask = 0;
        if (q->mask && q->seq == seq) {
            if (q->place != place || q->total != total || (q->mask & (1u << index))) return 0;
            a = q;
            break;
        }
        if (a->mask && (!q->mask || q->order < a->order)) a = q;
    }
    if (!a->mask || a->seq != seq) {
        a->mask = 0;
        a->place = place;
        a->seq = seq;
        a->total = total;
        a->order = s->order++;
        a->until = after(now, 250);
    }
    memcpy(a->data + index * PART, b + 16, n - 16);
    a->mask |= 1u << index;
    if (a->mask == (1u << count) - 1) {
        a->mask = 0;
        route(c, src, dst, a->data, total, now);
    }
    return 1;
}

// Bits are indexed by the low ten bits of authenticated counters.
static int decrypt(Session *s, uint8_t *b, const uint8_t *p, size_t n, uint64_t k) {
    uint64_t mask = (uint64_t)1 << (k % 64);
    uint64_t *word = &s->seen[k / 64 % 16];
    if (k == UINT64_MAX || (k <= s->highest && (s->highest - k >= 1024 || (*word & mask)))) return 0;
    if (!noise_open(b, s->keys.rx, k, p, 16, p + 16, n)) return 0;
    if (k > s->highest) {
        if (k - s->highest >= 1024) memset(s->seen, 0, sizeof s->seen);
        else for (uint64_t j = s->highest + 1; j <= k; j++)
            s->seen[j / 64 % 16] &= ~((uint64_t)1 << (j % 64));
        s->highest = k;
    }
    *word |= mask;
    return 1;
}

static void receive(DirectCore *c, Session *s, const uint8_t *p, size_t n, uint64_t now) {
    uint8_t b[1168];
    uint64_t k = sprb_r64(p + 8);
    if (s->state < PENDING || now >= s->expires || (s->state == ASK && c->role == HOST && now >= s->answer) ||
        !decrypt(s, b, p, n, k)) return;
    int host = c->role == HOST;
    if (host && s->state == PENDING) {
        spend(&c->invites[s->id]);
        if (n == 8 && sprb_r32(b) == PING && !sprb_r32(b + 4)) {
            s->expires = after(now, 8000);
            knock(c, s, now);
        } else finish(c, s, 0, now);
        return;
    }
    if (b[0] == PIECE) {
        if (!piece(c, s, b, n, now)) return;
    } else if (b[0] == BYE && n == 4 && !sprb_r16(b + 2)) {
        if (host && b[1] == LEAVING) {
            depart(c, s, 0, 0, now);
        } else if (!host && b[1] >= FULL && b[1] <= CLOSED) {
            const int errors[] = {0, 0, SPRD_ERR_FULL, SPRD_ERR_REFUSED, SPRD_ERR_REMOVED, 0};
            end(c, errors[b[1]], now);
        }
        return;
    } else if (host && n == 8 && sprb_r32(b) == PING && sprb_r32(b + 4) <= c->room.epoch) {
        // An admitted friend may still be waiting for the latest ROOM.
    } else if (!host && n == 4 && sprb_r32(b) == WAIT && s->state != PLAY) {
        if (s->state == PENDING) status(c, SPRD_ST_WAITING, s->keys.code);
        s->state = ASK;
    } else if (!host && n == 40 && sprb_r32(b) == ROOM) {
        if (!room(c, s, b, k, now)) return;
    } else return;
    s->expires = after(now, 8000);
}

void direct_from_net(DirectCore *c, const DirectAddr *from, const uint8_t *p, size_t len, uint64_t now) {
    if (!len || len > DIRECT_PACKET_MAX || (c->role != HOST && c->role != FRIEND)) return;
    Session *peer = c->sessions;
    if (c->role == FRIEND && !same(from, &peer->addr)) return;
    if (p[0] == DATA) {
        if (len < 33 || sprb_r32(p) != DATA) return;
        for (int i = 0; i < SESSIONS; i++) {
            Session *s = &c->sessions[i];
            if (s->local == sprb_r32(p + 4) && same(from, &s->addr)) {
                receive(c, s, p, len - 32, now);
                return;
            }
        }
    } else if (c->role == HOST) {
        if (!((p[0] == HELLO && len == 128) || (p[0] == INIT && len == 1200))) return;
        if (p[1] == 1 && p[2] && p[2] <= c->issued && !p[3] && from->port && sprd_addr_class(from->addr))
            respond(c, from, p, now);
    } else {
        if (!((p[0] == RETRY && len == 56) || (p[0] == RESP && len == 1200))) return;
        if (p[1] == 1 && !p[3]) connect_peer(c, peer, p, now);
    }
}

static void join(DirectCore *c, const uint8_t *b, uint64_t now) {
    SprdInvite in;
    if (!sprd_invite_read((const char *)b, &in)) {
        end(c, SPRD_ERR_BAD_INVITE, now);
        return;
    }
    Session *s = c->sessions;
    s->id = in.id;
    s->addr = (DirectAddr){in.addr, in.port};
    memcpy(c->pub, in.host_key, 32);
    derive(&c->invites[in.id], &in);
    crypto_wipe(&in, sizeof in);
    int error = c->io.open(c->io.user, 0, &s->addr);
    if (error) {
        end(c, error, now);
        return;
    }
    c->role = FRIEND;
    s->state = DIAL;
    status(c, SPRD_ST_CONNECTING, 0);
    dial(c, s, now);
}

static void host(DirectCore *c, const uint8_t *b, uint64_t now) {
    uint32_t port = sprb_r32(b), flags = sprb_r32(b + 4);
    if (!sprd_port_ok(port) || flags > SPRD_HOST_CONFIRM) {
        end(c, SPRB_ERR_PROTOCOL, now);
        return;
    }
    if (!draw(c, c->secret, 32, now) || !draw(c, c->cookie, 32, now)) return;
    crypto_x25519_public_key(c->pub, c->secret);
    int error = c->io.open(c->io.user, (uint16_t)port, NULL);
    if (error) {
        end(c, error, now);
        return;
    }
    c->confirm = flags;
    c->role = HOST;
    c->room.owner_id = c->room.slots[0] = c->self;
    changed(c, now);
}

void direct_from_game(DirectCore *c, const SprbFrame *f, uint64_t now) {
    const uint8_t *b = f->body;
    if (c->role == STOP) return;
    if (f->type == SPRB_SHUTDOWN || f->type == SPRB_LEAVE_LOBBY) {
        direct_quit(c, now);
        return;
    }
    if (c->role == IDLE && f->type == SPRB_HELLO) {
        uint8_t id[8];
        sprb_w64(id, c->self);
        c->role = READY;
        emit(c, SPRB_HELLO_ACK, id, 8);
        return;
    }
    if (c->role == READY && f->type == SPRD_HOST) {
        host(c, b, now);
        return;
    }
    if (c->role == READY && f->type == SPRD_JOIN) {
        join(c, b, now);
        return;
    }
    if (c->role == HOST && f->type == SPRD_NEW_INVITE) {
        invite(c, b, now);
        return;
    }
    if (c->role == HOST && f->type == SPRD_SET_CONFIRM && sprb_r32(b) <= 1) {
        c->confirm = sprb_r32(b);
        return;
    }
    if (c->role == HOST && (f->type == SPRD_REMOVE || f->type == SPRD_ANSWER)) {
        for (int i = 0; i < SESSIONS; i++) {
            Session *s = &c->sessions[i];
            if (s->player != sprb_r64(b) || now >= s->expires) continue;
            if (f->type == SPRD_REMOVE && s->state == PLAY) {
                depart(c, s, REMOVED, 0, now);
                return;
            }
            if (f->type == SPRD_ANSWER && s->state == ASK && now < s->answer) {
                if (sprb_r32(b + 8) == 1) {
                    admit(c, s, now);
                    return;
                }
                if (!sprb_r32(b + 8)) {
                    finish(c, s, REFUSED, now);
                    return;
                }
            }
        }
        return;
    }
    if ((c->role == HOST || c->role == FRIEND) && f->type == SPRB_SET_ALLOWED_PEERS) {
        uint32_t epoch, count;
        uint64_t peers[3] = {0};
        if (sprb_get_allowed(f, &epoch, peers, &count) && epoch && epoch == c->room.epoch)
            memcpy(c->allowed, peers, sizeof peers);
        return;
    }
    if ((c->role == HOST || c->role == FRIEND) && f->type == SPRB_SEND_UNRELIABLE) {
        int dst = place_of(c->room.slots, sprb_r64(b));
        if (dst >= 0 && dst != c->mine) route(c, c->mine, dst, b + 8, f->len - 8, now);
        return;
    }
    end(c, SPRB_ERR_PROTOCOL, now);
}

static void send_byes(DirectCore *c, uint64_t now) {
    for (int i = 0; c->closing && i < ARRIVALS; i++) {
        Goodbye *g = &c->byes[i];
        if (!g->left || now < g->next) continue;
        do {
            c->io.packet(c->io.user, &g->addr, g->wire[2 - g->left], 36);
            g->next = after(g->next, 75);
        } while (--g->left && now >= g->next);
        if (!g->left) c->closing--;
    }
}

void direct_tick(DirectCore *c, uint64_t now) {
    send_byes(c, now);
    if (c->role == STOP) return;
    if (c->role == HOST) expire(c, now);
    report(c, now);
    for (int i = 0; i < SESSIONS; i++) {
        Session *s = &c->sessions[i];
        if (!s->state) continue;
        if (s->state == DIAL) {
            if (now >= s->next) dial(c, s, now);
            return;
        }
        if (now >= s->expires || s->tx >= UINT64_MAX - 3) {
            if (c->role == FRIEND) {
                end(c, SPRD_ERR_LOST, now);
                return;
            }
            depart(c, s, 0, 1, now);
        } else if (c->role == HOST && s->state == ASK && now >= s->answer) {
            depart(c, s, REFUSED, 0, now);
        } else if (now >= s->next && (c->role == FRIEND || s->state != PENDING)) heartbeat(c, s, now);
    }
    if (c->room.epoch && now >= c->lobby_at) lobby(c, now);
}

uint64_t direct_next(const DirectCore *c) {
    uint64_t t = UINT64_MAX;
    for (int i = 0; c->closing && i < ARRIVALS; i++)
        if (c->byes[i].left && c->byes[i].next < t) t = c->byes[i].next;
    if (c->role == STOP) return t;
    for (int i = 1; i <= c->issued; i++)
        if (c->invites[i].until && c->invites[i].until < t) t = c->invites[i].until;
    if (c->old != c->reported && c->report_at < t) t = c->report_at;
    if (c->room.epoch && c->lobby_at < t) t = c->lobby_at;
    for (int i = 0; i < SESSIONS; i++) {
        const Session *s = &c->sessions[i];
        if (!s->state) continue;
        if (s->state != DIAL && s->expires < t) t = s->expires;
        if (c->role == HOST && s->state == ASK && s->answer < t) t = s->answer;
        if ((c->role == FRIEND || s->state != PENDING) && s->next < t) t = s->next;
    }
    return t;
}

void direct_quit(DirectCore *c, uint64_t now) {
    if (c->role == STOP) return;
    for (int i = 0; i < SESSIONS; i++) {
        Session *s = &c->sessions[i];
        if (s->state >= ASK || (c->role == FRIEND && s->state == PENDING))
            finish(c, s, c->role == FRIEND ? LEAVING : CLOSED, now);
    }
    stop(c);
}

int direct_done(const DirectCore *c) {
    return c->role == STOP && !c->closing;
}

void direct_free(DirectCore *c) {
    if (c) crypto_wipe(c, sizeof *c);
    free(c);
}

DirectCore *direct_new(const DirectIo *io, uint64_t now) {
    (void)now;
    DirectCore *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    c->io = *io;
    c->room.mode = SPRB_LOBBY_INVITE;
    c->room.slot_count = SPRB_SLOTS;
    for (int i = 0; i < 16; i++) {
        if (!io->random(io->user, &c->self, sizeof c->self)) break;
        if (c->self) return c;
    }
    direct_free(c);
    return NULL;
}
