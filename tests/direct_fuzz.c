// Fixed-seed mutation test, including authenticated plaintext. No sockets, threads or game process.
#include <assert.h>
#include <stdio.h>
#include <time.h>
#include "../runtime/direct/direct_core.c"

static uint32_t seed = 0x5eedd15c;
static uint32_t rnd(void) {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

static int fill(void *user, void *buf, size_t len) {
    (void)user;
    for (size_t i = 0; i < len; i++) ((uint8_t *)buf)[i] = (uint8_t)rnd();
    return 1;
}

static uint8_t last[1200];
static unsigned handshakes, responses, initiations;
static DirectKeys keys;

static void outgoing(void *user, const DirectAddr *to, const uint8_t *p, size_t n) {
    (void)user;
    assert(to->addr == 0xc0a80102 && to->port == 28472);
    assert(n <= 1200 && n >= 33 && p[0] >= HELLO && p[0] <= DATA);
    memcpy(last, p, n);
}

static void output(void *user, const uint8_t *p, uint32_t len) {
    (void)user;
    SprbFrame f;
    assert(sprd_next(p, len, 1, &f) == (int)len);
    if (f.type == SPRB_RECV_MSG) {
        const uint8_t *b = f.body + 8;
        assert(sprb_r64(f.body) && f.len >= 20 && f.len <= SPRB_BODY_MAX && b[0] == 0x53);
        assert(lan16(b + 6) == f.len - 20 && lan32(b + 8) == 2);
    }
}

static void mutate(uint8_t *p, size_t n) {
    for (unsigned i = 0, k = 1 + rnd() % 8; i < k; i++) p[rnd() % n] ^= (uint8_t)rnd();
}

// Recompute the authenticators after mutating fields so the semantic checks see bad inputs.
static void handshake(DirectCore *h, DirectCore *f, uint64_t t) {
    DirectAddr addr = {0xc0a80102, 28472};
    DirectIo io = h->io;
    memset(h, 0, sizeof *h);
    memset(f, 0, sizeof *f);
    h->io = f->io = io;
    h->role = HOST;
    h->issued = h->self = h->room.epoch = h->room.owner_id = h->room.slots[0] = 1;
    h->room.slot_count = f->room.slot_count = 4;
    h->room.mode = f->room.mode = SPRB_LOBBY_INVITE;
    fill(NULL, h->secret, 32);
    fill(NULL, h->cookie, 32);
    crypto_x25519_public_key(h->pub, h->secret);
    memcpy(f->pub, h->pub, 32);
    Invite *v = &h->invites[1];
    fill(NULL, v->gate, 32);
    fill(NULL, v->noise, 32);
    v->until = t + 600000;
    v->uses = handshakes % 5 == 4 ? SPRD_USES_MAX : 1 + handshakes % SPRD_USES_MAX;
    v->shared = v->uses > 1;
    f->invites[1] = *v;
    f->role = FRIEND;
    f->self = 2;
    Session *s = f->sessions;
    s->id = 1;
    s->addr = addr;
    s->state = DIAL;
    dial(f, s, t);
    assert(last[0] == HELLO);
    uint8_t req[1200], reply[1200], e[32], b[1144] = {0};
    memcpy(req, last, 128);
    direct_from_net(h, &addr, req, 128, t);
    assert(last[0] == RETRY);
    memcpy(reply, last, 56);
    unsigned mode = handshakes++ % 5;
    if (mode == 0) {
        if (rnd() & 1) mutate(reply + 20, 20);
        else mutate(reply, 40);
        mac(reply + 40, v, reply, 40);
    }
    direct_from_net(f, &addr, reply, 56, t);
    if (mode == 0) return;
    assert(last[0] == INIT);
    memcpy(req, last, 1200);
    DirectNoise state;
    fill(NULL, e, 32);
    if (mode == 1) {
        sprb_w32(b, s->local);
        sprb_w64(b + 8, f->self);
        mutate(b, 16);
        if (!(rnd() % 4)) memset(b + (rnd() & 1 ? 0 : 8), 0, 8);
        start(f, &state, req);
        assert(noise_write1(&state, f->pub, e, req + 40, b, 16));
        mac(req + 1184, v, req, 1184);
        direct_from_net(h, &addr, req, 1200, t);
        initiations++;
        direct_tick(h, t + rnd() % 12000);
        return;
    }
    if (mode == 2) {
        start(h, &state, req);
        assert(noise_read1(&state, h->secret, b, req + 40, 16));
        memset(b, 0, sizeof b);
        sprb_w32(b, rnd());
        mutate(b, rnd() & 1 ? 4 : sizeof b);
        if (!(rnd() % 5)) memset(b, 0, 4);
        sprb_w32(reply, RESP | (1u << 8) | (1u << 16));
        sprb_w32(reply + 4, s->local);
        DirectKeys responder;
        assert(noise_write2(&state, &responder, e, reply + 8, b, sizeof b));
        responses++;
    } else {
        direct_from_net(h, &addr, req, 1200, t);
        assert(last[0] == RESP);
        memcpy(reply, last, 1200);
    }
    direct_from_net(f, &addr, reply, 1200, t);
    if (mode >= 3) {
        assert(last[0] == DATA && s->state == PENDING);
        keys = s->keys;
        memcpy(req, last, 40);
        if (mode == 3) {
            b[0] = PING;
            mutate(b, 8);
            noise_seal(req + 16, keys.tx, 0, req, 16, b, 8);
        }
        direct_from_net(h, &addr, req, 40, t);
    }
    // Reuse the same invitation with distinct players while earlier questions are still open.
    if (mode == 4) {
        while (v->uses) {
            unsigned left = v->uses;
            memset(f, 0, sizeof *f);
            f->io = io;
            f->role = FRIEND;
            f->self = 3 + SPRD_USES_MAX - left;
            memcpy(f->pub, h->pub, 32);
            f->invites[1] = *v;
            s->id = 1;
            s->addr = addr;
            s->state = DIAL;
            dial(f, s, t);
            const unsigned types[] = {HELLO, RETRY, INIT, RESP, DATA};
            const size_t sizes[] = {128, 56, 1200, 1200, 40};
            for (unsigned i = 0; i < 5; i++) {
                assert(last[0] == types[i]);
                memcpy(req, last, sizes[i]);
                direct_from_net(i % 2 ? f : h, &addr, req, sizes[i], t);
            }
            assert(v->uses == left - 1);
        }
    }
    direct_tick(h, t + rnd() % 610000);
    direct_tick(f, t + rnd() % 12000);
}

static void iteration(DirectCore *c, uint64_t t, uint64_t counter) {
    DirectAddr addr = {0xc0a80102, 28472};
    Session *s = c->sessions;
    c->role = rnd() & 1 ? HOST : FRIEND;
    c->room = (SprbLobby){2, SPRB_LOBBY_INVITE, 1, 4, {1, 2}};
    c->mine = c->role == FRIEND;
    c->self = c->mine + 1;
    c->allowed[0] = c->mine ? 1 : 2;
    memcpy(s->keys.rx, c->mine ? keys.rx : keys.tx, 32);
    c->issued = 1;
    c->invites[1].until = UINT64_MAX;
    s->addr = addr;
    s->state = PLAY;
    s->id = s->local = s->place = 1;
    s->player = 2;
    s->expires = UINT64_MAX;
    uint8_t wire[1201] = {0};
    size_t n = rnd() % sizeof wire;
    unsigned kind = rnd() % 8;
    if (kind <= 2) c->role = HOST;
    if (kind == 0) {
        fill(NULL, wire, n);
    } else if (kind <= 2) {
        n = kind == 1 ? 128 : 1200;
        wire[0] = kind == 1 ? HELLO : INIT;
        wire[1] = wire[2] = 1;
        fill(NULL, wire + 4, 16);
        if (kind == 2) {
            sprb_w32(wire + 20, (uint32_t)t);
            cookie(wire + 24, c, &addr, wire);
            fill(NULL, wire + 40, 64);
            c->invites[1].attempts = 0;
        }
        if (rnd() & 1) mutate(wire, 104);
        mac(wire + n - 16, &c->invites[1], wire, n - 16);
    } else {
        uint8_t b[1168] = {PIECE, 0, 0, 1, 2, 0, 0, 0, 1, 0, 0, 0, 12, 0, 0, 0,
                           0x53, 0x20, 1, 0, 0x88, 0xb8, 0, 0, 0, 0, 0, 2};
        n = 28;
        if (kind == 3) {
            b[0] = (uint8_t)(1 + rnd() % 5);
            n = b[0] == PING ? 8 : b[0] == ROOM ? 40 : 4;
            if (c->role == FRIEND) {
                sprb_w64(b + 8, 1);
                sprb_w64(b + 16, 2);
            }
        } else if (kind == 4) {
            n = 1 + rnd() % sizeof b;
            fill(NULL, b, n);
        } else if (kind == 5) {
            b[2] = rnd() % 4;
            b[3] = 4;
            sprb_w32(b + 8, rnd() % 10);
            sprb_w16(b + 12, 4108);
            b[22] = 0x10;
            n = b[2] == 3 ? 824 : 1116;
        }
        mutate(b, n);
        sprb_w32(wire, DATA);
        sprb_w32(wire + 4, 1);
        uint64_t k = counter;
        sprb_w64(wire + 8, k);
        noise_seal(wire + 16, s->keys.rx, k, wire, 16, b, n);
        n += 32;
    }
    if (!(rnd() % 8)) mutate(wire, n ? n : 1);
    if (!(rnd() % 8)) n = rnd() % (sizeof wire + 1);
    direct_from_net(c, &addr, wire, n, t);
    c->mine = 0;
}

int main(int argc, char **argv) {
    DirectIo io = {NULL, NULL, outgoing, output, fill};
    DirectCore *c = direct_new(&io, 0);
    DirectCore *h = direct_new(&io, 0), *f = direct_new(&io, 0);
    assert(c && h && f);
    uint64_t t = UINT32_MAX - 20;
    for (int j = 0; j < 5; j++) handshake(h, f, t += 610000);
    unsigned seconds = argc > 1 ? (unsigned)atoi(argv[1]) : 1;
    clock_t start_time = clock();
    unsigned long long i = 0;
    do {
        for (int j = 0; j < 512; j++) {
            t += rnd() % 32 ? rnd() % 3 : rnd() % 10000;
            iteration(c, t, ++i);
        }
        handshake(h, f, t += 610000);
    } while ((double)(clock() - start_time) / CLOCKS_PER_SEC < seconds);
    direct_free(c);
    direct_free(h);
    direct_free(f);
    printf("handshake cases: %u (%u mutated INIT, %u mutated RESP)\n", handshakes, initiations, responses);
    printf("direct_fuzz: %llu mutations ok\n", i);
    return 0;
}
