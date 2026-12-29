// Deterministic direct helper network. No sockets or clocks. Include the core to inspect bounded state
// and inject authenticated malformed messages without a second implementation of the protocol.
#include <assert.h>
#include <stdio.h>
#include "../runtime/direct/direct_core.c"

enum { NODES = 6 };
typedef struct {
    DirectCore *c;
    DirectAddr addr;
    SprbLobby room;
    uint64_t self, from, knocked;
    unsigned n, opens, frames, packets, invites, knocks, ended, lost, gone, error, waiting, code, old, full, refused;
    unsigned messages[NODES];
    uint8_t text[SPRD_INVITE_LEN], last[SPRB_DATA_MAX];
    uint32_t len;
} Node;

typedef struct {
    unsigned from, to;
    size_t len;
    uint8_t p[1201];
} Packet;

static Node nodes[NODES];
static Packet queue[4096];
static unsigned count, seed, loss, drop, reorder, duplicates, fail;
static uint64_t now;
static uint32_t collision;

static uint32_t roll(void) {
    seed ^= seed << 13;
    seed ^= seed >> 17;
    seed ^= seed << 5;
    return seed;
}

static int entropy(void *user, void *data, size_t n) {
    if (user == nodes && n == 4 && collision) {
        memcpy(data, &collision, 4);
        collision = 0;
        return 1;
    }
    if (fail) return 0;
    for (size_t i = 0; i < n; i++) ((uint8_t *)data)[i] = (uint8_t)roll();
    return 1;
}

static int opening(void *user, uint16_t port, const DirectAddr *peer) {
    Node *a = user;
    assert(!a->opens++);
    if (!a->n) assert(port == a->addr.port && !peer);
    else assert(!port && same(peer, &nodes[0].addr));
    return 0;
}

static void packet(void *user, const DirectAddr *to, const uint8_t *p, size_t len) {
    Node *a = user;
    unsigned i = 0;
    while (i < NODES && !same(to, &nodes[i].addr)) i++;
    assert(i < NODES && (a->n ? !i : i) && len && len <= 1200 && count < 4095);
    assert((p[0] == HELLO && len == 128) || (p[0] == RETRY && len == 56) ||
           ((p[0] == INIT || p[0] == RESP) && len == 1200) || (p[0] == DATA && len >= 33));
    a->packets++;
    if (p[0] == drop) {
        drop = 0;
        return;
    }
    if (loss && roll() % 100 < loss) return;
    Packet *q = &queue[count++];
    q->from = a->n;
    q->to = i;
    q->len = len;
    memcpy(q->p, p, len);
    if (duplicates && roll() % 3 == 0) queue[count++] = *q;
}

static void frame(void *user, const uint8_t *p, uint32_t len) {
    Node *a = user;
    SprbFrame f;
    assert(sprd_next(p, len, 1, &f) == (int)len);
    a->frames++;
    const uint8_t *b = f.body;
    switch (f.type) {
    case SPRB_HELLO_ACK:
        assert(!a->self && sprb_r64(b));
        a->self = sprb_r64(b);
        break;
    case SPRB_LOBBY_STATE: {
        SprbLobby m;
        assert(a->opens && sprb_get_lobby(&f, &m) && m.epoch && m.mode == SPRB_LOBBY_INVITE);
        assert(m.owner_id && m.owner_id == m.slots[0] && (m.owner_id == a->self) == !a->n);
        int mine = place_of(m.slots, a->self);
        assert(mine >= 0);
        for (int i = 0; i < 4; i++) assert(!m.slots[i] || place_of(m.slots, m.slots[i]) == i);
        if (a->room.epoch) {
            assert(mine == place_of(a->room.slots, a->self) && m.owner_id == a->room.owner_id);
            assert(m.epoch >= a->room.epoch);
            if (m.epoch == a->room.epoch) assert(!memcmp(m.slots, a->room.slots, 32));
            else if (!a->n) assert(m.epoch == a->room.epoch + 1);
        }
        a->room = m;
        break;
    }
    case SPRB_RECV_MSG:
        a->from = sprb_r64(b);
        assert(a->room.epoch && a->from && a->from != a->self && place_of(a->room.slots, a->from) >= 0);
        a->len = f.len - 8;
        memcpy(a->last, b + 8, a->len);
        for (int i = 0; i < NODES; i++) if (nodes[i].self == a->from) a->messages[i]++;
        break;
    case SPRD_INVITE:
        assert(!a->n);
        a->invites++;
        memcpy(a->text, b, f.len);
        break;
    case SPRD_STATUS:
        switch (sprb_r32(b)) {
        case SPRD_ST_CONNECTING: assert(a->n && !sprb_r32(b + 4)); break;
        case SPRD_ST_WAITING: a->waiting++; a->code = sprb_r32(b + 4); break;
        case SPRD_ST_OLD_INVITE: a->old = sprb_r32(b + 4); break;
        case SPRD_ST_INVITES_FULL: a->full++; break;
        case SPRD_ST_INVITE_REFUSED: a->refused++; break;
        default: assert(0);
        }
        break;
    case SPRD_KNOCK:
        a->knocks++;
        a->knocked = sprb_r64(b);
        a->code = sprb_r32(b + 8);
        assert(a->code < 1000000 && a->knocked && place_of(a->room.slots, a->knocked) < 0);
        break;
    case SPRD_KNOCK_END: a->ended++; break;
    case SPRB_PEER_LOST: assert(place_of(a->room.slots, sprb_r64(b)) >= 0); a->lost++; break;
    case SPRB_LOBBY_GONE: a->gone++; break;
    case SPRB_ERROR: a->error = sprb_r32(b); break;
    default: assert(0);
    }
}

static void deliver(Packet q) {
    Node *a = &nodes[q.to];
    direct_from_net(a->c, &nodes[q.from].addr, q.p, q.len, now);
}

static void drain(void) {
    while (count) {
        unsigned i = reorder ? roll() % count : 0;
        Packet q = queue[i];
        queue[i] = queue[--count];
        deliver(q);
    }
}

static void step(unsigned ms) {
    now += ms;
    for (int i = 0; i < NODES; i++) {
        DirectCore *c = nodes[i].c;
        if (c && direct_next(c) <= now) {
            direct_tick(c, now);
            assert(direct_done(c) || direct_next(c) > now);
        }
    }
    drain();
}

static void game(unsigned i, uint16_t type, const void *body, uint32_t n) {
    uint8_t b[SPRB_FRAME_MAX];
    uint32_t len = sprd_type(type) ? sprd_put(b, type, body, n) : sprb_put(b, type, body, n);
    SprbFrame f;
    assert(len && sprd_next(b, len, 0, &f) == (int)len);
    direct_from_game(nodes[i].c, &f, now);
}

static void reset(void) {
    for (int i = 0; i < NODES; i++) direct_free(nodes[i].c);
    memset(nodes, 0, sizeof nodes);
    count = loss = drop = reorder = duplicates = fail = 0;
    now = 0;
    seed = 0x5177aa13;
}

static void allocate_node(unsigned i) {
    Node *a = &nodes[i];
    direct_free(a->c);
    *a = (Node){.n = i, .addr = {0xc0a80101u + i, SPRD_PORT_DEFAULT + i}};
    DirectIo io = {a, opening, packet, frame, entropy};
    a->c = direct_new(&io, now);
    assert(a->c);
}

static void create(unsigned i) {
    allocate_node(i);
    game(i, SPRB_HELLO, NULL, 0);
}

static void begin(int confirm) {
    reset();
    create(0);
    uint8_t b[8] = {0};
    sprb_w32(b, SPRD_PORT_DEFAULT);
    sprb_w32(b + 4, confirm);
    game(0, SPRD_HOST, b, 8);
    assert(nodes[0].room.epoch == 1);
}

static void issue_for(unsigned friends) {
    uint8_t b[16];
    sprb_w32(b, SPRD_KIND_HOME);
    sprb_w32(b + 4, nodes[0].addr.addr);
    sprb_w32(b + 8, nodes[0].addr.port);
    sprb_w32(b + 12, friends);
    game(0, SPRD_NEW_INVITE, b, 16);
}

static void issue(void) { issue_for(1); }

static void enter(unsigned i, int fresh) {
    if (fresh) issue();
    create(i);
    game(i, SPRD_JOIN, nodes[0].text, SPRD_INVITE_LEN);
}

static void command(uint16_t type, int i, unsigned value) {
    uint8_t b[12];
    sprb_w64(b, nodes[i].self);
    sprb_w32(b + 8, value);
    game(0, type, b, type == SPRD_REMOVE ? 8 : 12);
    drain();
}

static void allow(unsigned i, int all) {
    Node *a = &nodes[i];
    uint8_t b[32] = {0};
    sprb_w32(b, a->room.epoch);
    unsigned n = 0;
    for (int j = 0; all && j < 4; j++) {
        uint64_t id = a->room.slots[j];
        if (id && id != a->self) sprb_w64(b + 8 + 8 * n++, id);
    }
    sprb_w32(b + 4, n);
    game(i, SPRB_SET_ALLOWED_PEERS, b, 32);
}

static void players(unsigned friends) {
    begin(0);
    for (unsigned i = 1; i <= friends; i++) {
        enter(i, 1);
        drain();
    }
    for (unsigned i = 0; i <= friends; i++) {
        assert(nodes[i].room.epoch == 1 + friends && nodes[i].room.slots[i] == nodes[i].self);
        allow(i, 1);
    }
}

static Packet pop(unsigned type) {
    assert(count == 1 && queue[0].p[0] == type);
    return queue[--count];
}

static void silent(Packet q) {
    Node *a = &nodes[q.to];
    unsigned frames = a->frames;
    DirectAddr addr = nodes[q.from].addr;
    assert(!count);
    for (size_t i = 0; i < q.len * 8; i++) {
        q.p[i / 8] ^= 1u << (i % 8);
        deliver(q);
        q.p[i / 8] ^= 1u << (i % 8);
    }
    size_t n = q.len;
    for (q.len = 0; q.len <= 1201; q.len++) if (q.len != n) deliver(q);
    if (q.p[0] != HELLO) {
        addr.port++;
        direct_from_net(a->c, &addr, q.p, n, now);
        addr.port--;
        addr.addr++;
        direct_from_net(a->c, &addr, q.p, n, now);
    }
    assert(a->frames == frames && !count);
}

static void integrity(void) {
    begin(0);
    enter(1, 1);
    Packet hello = pop(HELLO);
    silent(hello);
    DirectCore *c = nodes[0].c;
    DirectCore *snapshot = malloc(sizeof *c);
    assert(snapshot);
    memcpy(snapshot, c, sizeof *c);
    Packet bad = hello;
    for (unsigned i = 0; i < 1000000; i++) {
        DirectAddr spoof = {roll(), (uint16_t)roll()};
        sprb_w32(bad.p + 4, i);
        direct_from_net(c, &spoof, bad.p, 128, now);
    }
    for (unsigned i = 0; i < 5000; i++) {
        bad.len = roll() % 1202;
        entropy(NULL, bad.p, bad.len);
        deliver(bad);
    }
    assert(!count && !memcmp(snapshot, c, sizeof *c));
    free(snapshot);
    deliver(hello);
    Packet retry = pop(RETRY);
    assert(retry.len <= hello.len);
    silent(retry);
    deliver(retry);
    Packet init = pop(INIT);
    silent(init);
    deliver(init);
    assert(nodes[0].room.epoch == 1 && !nodes[0].knocks && c->invites[1].until);
    Packet resp = pop(RESP);
    assert(resp.len <= init.len);
    deliver(init);
    Packet repeated = pop(RESP);
    assert(!memcmp(resp.p, repeated.p, resp.len) && c->invites[1].attempts == 1);
    silent(resp);
    deliver(resp);
    Packet ping = pop(DATA);
    silent(ping);
    deliver(ping);
    Packet update = pop(DATA);
    silent(update);
    deliver(update);
    deliver(init);
    deliver(ping);
    deliver(resp);
    deliver(update);
    assert(!count && nodes[1].room.epoch == 2 && !c->invites[1].until);
    deliver(hello);
    assert(!nodes[0].old && !c->old);
    create(2);
    hello.from = 2;
    deliver(hello);
    deliver(hello);
    assert(!count && nodes[0].old == 1);
    step(1000);
    assert(nodes[0].old == 2);
}

static void network(void) {
    unsigned losses[] = {1, 5, 20};
    for (unsigned n = 1; n <= 3; n++) {
        for (int j = 0; j < 3; j++) {
            begin(0);
            loss = losses[j];
            reorder = duplicates = 1;
            for (unsigned i = 1; i <= n; i++) enter(i, 1);
            drain();
            for (int i = 0; i < 20; i++) step(1000);
            for (unsigned i = 0; i <= n; i++)
                assert(nodes[i].room.epoch == n + 1 && !nodes[i].error &&
                       !memcmp(nodes[i].room.slots, nodes[0].room.slots, 32));
        }
    }
    for (unsigned t = RETRY; t <= RESP; t += 2) {
        begin(0);
        drop = t;
        enter(1, 1);
        drain();
        assert(!nodes[1].room.epoch);
        step(1000);
        assert(nodes[1].room.epoch == 2);
    }
    begin(0);
    enter(1, 1);
    loss = 100;
    drain();
    for (int i = 0; i < 10; i++) step(1000);
    assert(nodes[1].packets == 10 && nodes[1].error == SPRD_ERR_NO_ANSWER);

    begin(0);
    enter(1, 1);
    deliver(pop(HELLO));
    deliver(pop(RETRY));
    Packet init = pop(INIT);
    deliver(init);
    Packet first = pop(RESP);
    for (int i = 1; i < 5; i++) {
        now += 1000;
        direct_tick(nodes[1].c, now);
        Packet next = pop(INIT);
        assert(!memcmp(next.p, init.p, 1200));
    }
    now += 1000;
    direct_tick(nodes[1].c, now);
    pop(HELLO);
    deliver(init);
    Packet second = pop(RESP);
    assert(memcmp(first.p, second.p, 1200));
    now += 5001;
    deliver(init);
    assert(!count && nodes[0].room.epoch == 1);

    begin(0);
    now = UINT32_MAX - 5;
    enter(1, 1);
    deliver(pop(HELLO));
    now += 20;
    drain();
    assert(nodes[1].room.epoch == 2);
    step(1000000000);
    assert(nodes[1].error == SPRD_ERR_LOST && nodes[0].lost == 1);
}

static void admission(void) {
    Node *h = nodes, *a = nodes + 1;
    begin(0);
    enter(1, 1);
    deliver(pop(HELLO));
    deliver(pop(RETRY));
    Packet init = pop(INIT);
    deliver(init);
    Packet resp = pop(RESP);
    enter(2, 0);
    drain();
    assert(!nodes[2].room.epoch);
    deliver(resp);
    drain();
    assert(a->room.epoch == 2 && h->room.epoch == 2);
    for (int i = 0; i < 15; i++) step(1000);
    assert(nodes[2].error == SPRD_ERR_NO_ANSWER && h->old);

    begin(0);
    for (int i = 0; i < 9; i++) issue();
    assert(h->invites == 8 && h->full == 1);
    step(600000);
    enter(1, 0);
    drain();
    assert(h->old && !a->room.epoch);
    for (int i = 8; i < 127; i++) {
        if (i % 8 == 0) now += 600000;
        issue();
    }
    now += 600000;
    issue();
    assert(h->invites == 127 && h->full == 2);

    begin(1);
    enter(1, 1);
    drain();
    assert(h->knocks == 1 && h->knocked == a->self && a->waiting == 1 && a->code == h->code);
    game(0, SPRD_SET_CONFIRM, (uint8_t[4]){0}, 4);
    step(1000);
    assert(!a->room.epoch && h->room.epoch == 1 && a->waiting == 1);
    enter(2, 1);
    drain();
    assert(nodes[2].room.epoch == 2 && !a->room.epoch);
    command(SPRD_ANSWER, 1, 1);
    assert(a->room.epoch == 3 && a->room.slots[2] == a->self);
    command(SPRD_REMOVE, 1, 0);
    assert(a->error == SPRD_ERR_REMOVED && !h->room.slots[2] && h->room.epoch == 4);
    unsigned sent = h->packets;
    step(150);
    assert(h->packets == sent + 2);
    game(0, SPRB_SHUTDOWN, NULL, 0);
    drain();
    assert(nodes[2].gone && !direct_done(h->c));
    step(150);
    assert(direct_done(h->c));

    begin(1);
    enter(1, 1);
    drain();
    command(SPRD_ANSWER, 1, 0);
    assert(a->error == SPRD_ERR_REFUSED && !h->ended);
    enter(2, 1);
    drain();
    for (int i = 0; i < 60; i++) step(1000);
    assert(nodes[2].error == SPRD_ERR_REFUSED && h->ended == 1);
    enter(3, 1);
    drain();
    game(3, SPRB_LEAVE_LOBBY, NULL, 0);
    drain();
    assert(h->ended == 2 && !h->lost);
    for (int i = 1; i <= 4; i++) {
        enter(i, 1);
        drain();
    }
    assert(nodes[4].error == SPRD_ERR_FULL && h->room.epoch == 1);

    players(3);
    enter(4, 1);
    drain();
    assert(nodes[4].error == SPRD_ERR_FULL);
    for (int i = 0; i <= 1; i++) {
        issue();
        create(5);
        nodes[5].c->self = nodes[i].self;
        game(5, SPRD_JOIN, h->text, SPRD_INVITE_LEN);
        drain();
        assert(nodes[5].error == SPRD_ERR_REFUSED);
    }
    direct_free(a->c);
    a->c = NULL;
    for (int i = 0; i < 7; i++) {
        now += 1000;
        for (int j = 0; j <= 3; j++) if (j != 1) direct_tick(nodes[j].c, now);
        while (count) {
            Packet q = queue[--count];
            if (q.to != 1) deliver(q);
        }
    }
    assert(!h->lost);
    step(1000);
    assert(h->lost == 1 && h->room.epoch == 5);
    enter(1, 1);
    drain();
    assert(a->room.epoch == 6 && a->room.slots[1] == a->self);

    // Who left, from the room or from an open question, takes the number along: nobody else can come with it.
    for (int confirm = 0; confirm < 2; confirm++) {
        begin(confirm);
        enter(1, 1);
        drain();
        uint64_t gone = a->self;
        game(1, SPRB_LEAVE_LOBBY, NULL, 0);
        drain();
        unsigned knocks = h->knocks;
        assert(knocks == (unsigned)confirm && h->room.slots[1] == 0);
        issue();
        create(5);
        nodes[5].c->self = gone;
        game(5, SPRD_JOIN, h->text, SPRD_INVITE_LEN);
        drain();
        assert(nodes[5].error == SPRD_ERR_REFUSED && h->knocks == knocks && h->room.slots[1] == 0);
    }
}

static void be16(uint8_t *p, unsigned n) {
    p[0] = (uint8_t)(n >> 8);
    p[1] = (uint8_t)n;
}

static void message_bytes(uint8_t *b, unsigned n, uint32_t epoch) {
    b[0] = 0x53;
    b[1] = 0x20;
    be16(b + 2, 35000);
    be16(b + 4, 49152);
    be16(b + 6, n - 12);
    be16(b + 8, epoch >> 16);
    be16(b + 10, epoch);
    for (unsigned i = 12; i < n; i++) b[i] = (uint8_t)i;
}

static void send_msg(unsigned i, unsigned j, unsigned payload) {
    uint8_t b[SPRB_BODY_MAX];
    sprb_w64(b, nodes[j].self);
    message_bytes(b + 8, payload + 12, nodes[i].room.epoch);
    game(i, SPRB_SEND_UNRELIABLE, b, payload + 20);
}

static void load_test(void) {
    players(3);
    reorder = 1;
    for (unsigned t = 0; t < 180; t++) {
        step((t + 1) * 1000 / 60 - t * 1000 / 60);
        for (int i = 0; i < 4; i++) {
            for (int j = 0; j < 4; j++) {
                if (i == j) continue;
                unsigned payload = t < 120 ? 4096 : 200 + roll() % 3897;
                send_msg(i, j, payload);
                drain();
                uint8_t expected[SPRB_DATA_MAX];
                message_bytes(expected, payload + 12, 4);
                assert(nodes[j].from == nodes[i].self && nodes[j].len == payload + 12);
                assert(!memcmp(expected, nodes[j].last, payload + 12));
            }
        }
    }
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++) assert(nodes[i].messages[j] == (i == j ? 0 : 180));
}

// Three messages per tick per ordered pair. The 12-byte headers count towards exactly 256 KiB/s.
static void sustained(void) {
    players(3);
    reorder = 1;
    for (unsigned t = 0; t < 120; t++) {
        step((t + 1) * 1000 / 60 - t * 1000 / 60);
        unsigned large = t % 2 ? 3770 + (t % 30 < 4) : 4096;
        for (int i = 0; i < 4; i++) {
            for (int j = 0; j < 4; j++) {
                if (i == j) continue;
                send_msg(i, j, 200);
                send_msg(i, j, 200);
                send_msg(i, j, large);
                drain();
                assert(nodes[j].messages[i] == (t + 1) * 3);
            }
        }
    }
}

static Packet encrypted(unsigned i, unsigned j, const uint8_t *b, size_t n) {
    DirectCore *c = nodes[i].c;
    for (int k = 0; k < SESSIONS; k++) {
        Session *s = &c->sessions[k];
        if (s->state >= PENDING && same(&s->addr, &nodes[j].addr)) {
            send_data(c, s, b, n);
            return pop(DATA);
        }
    }
    abort();
}

static void inject(const uint8_t *b, size_t n) {
    deliver(encrypted(1, 0, b, n));
}

static void routing(void) {
    players(2);
    send_msg(1, 2, 4096);
    assert(count == 4);
    Packet first = queue[0];
    drain();
    assert(nodes[2].messages[1] == 1 && !nodes[0].messages[1]);
    deliver(first);
    assert(!count);
    allow(0, 0);
    send_msg(1, 0, 200);
    send_msg(0, 1, 200);
    send_msg(1, 2, 200);
    drain();
    assert(nodes[2].messages[1] == 2 && !nodes[0].messages[1] && !nodes[1].messages[0]);
    allow(2, 0);
    send_msg(1, 2, 200);
    drain();
    assert(nodes[2].messages[1] == 2);
    allow(2, 1);
    allow(0, 1);

    uint8_t b[1117] = {PIECE, 2, 0, 1};
    sprb_w32(b + 4, 3);
    sprb_w16(b + 12, 212);
    message_bytes(b + 16, 212, 3);
    const unsigned offsets[] = {0, 1, 2, 3, 4, 12, 14, 16, 17, 20, 22, 24};
    for (size_t i = 0; i < sizeof offsets / sizeof offsets[0]; i++) {
        b[offsets[i]] ^= 1;
        inject(b, 228);
        b[offsets[i]] ^= 1;
    }
    b[1] = 1;
    inject(b, 228);
    b[1] = 200;
    inject(b, 228);
    b[1] = 2;
    be16(b + 18, 0);
    inject(b, 228);
    be16(b + 18, 35000);
    sprb_w16(b + 12, 4109);
    inject(b, 228);
    sprb_w16(b + 12, 212);
    inject(b, 16);
    inject(b, 227);
    inject(b, 229);
    inject(b, sizeof b);
    assert(!count && !nodes[0].messages[1]);
    b[17] = 0x21;
    be16(b + 20, 35000);
    inject(b, 228);
    drain();
    assert(nodes[2].messages[1] == 3 && !nodes[2].messages[0]);
    b[1] = 0;
    inject(b, 228);
    assert(nodes[0].messages[1] == 1 && !count);

    send_msg(1, 0, 2000);
    assert(count == 2);
    Packet tail = queue[--count];
    drain();
    step(250);
    deliver(tail);
    assert(nodes[0].messages[1] == 1);
    Packet tails[9];
    for (int i = 0; i < 9; i++) {
        send_msg(1, 0, 2000);
        tails[i] = queue[--count];
        drain();
    }
    for (int i = 8; i >= 0; i--) deliver(tails[i]);
    assert(nodes[0].messages[1] == 1 + 8);  // only the oldest was evicted
}

static void limits(void) {
    players(1);
    for (int i = 0; i < 100; i++) send_msg(1, 0, 200);
    drain();
    assert(nodes[0].messages[1] == 64);
    step(50);
    for (int i = 0; i < 20; i++) send_msg(1, 0, 200);
    drain();
    assert(nodes[0].messages[1] == 76);
    step(1000);
    for (int i = 0; i < 20; i++) send_msg(1, 0, 4096);
    drain();
    assert(nodes[0].messages[1] == 91);
    step(1000);
    uint8_t b[28] = {PIECE, 0, 0, 1, 2, 0, 0, 0, 1, 0, 0, 0, 12};
    message_bytes(b + 16, 12, 2);
    Packet old = encrypted(1, 0, b, sizeof b);
    for (int i = 0; i < 1500; i++) inject(b, sizeof b);
    assert(nodes[0].messages[1] == 155);
    step(500);
    inject(b, sizeof b);
    assert(nodes[0].messages[1] == 155);
    step(500);
    deliver(old);
    assert(nodes[0].messages[1] == 155);
    inject(b, sizeof b);
    assert(nodes[0].messages[1] == 156);

    begin(0);
    enter(1, 1);
    Packet hello = pop(HELLO);
    for (int i = 0; i < 100; i++) deliver(hello);
    assert(count == 10);
    for (int i = 2; i <= 6; i++) {
        issue();
        Packet other = hello;
        other.p[2] = (uint8_t)i;
        mac(other.p + 112, &nodes[0].c->invites[i], other.p, 112);
        for (int j = 0; j < 10; j++) deliver(other);
    }
    assert(count == 50);
    count = 0;
    now = 1000;
    deliver(hello);
    deliver(pop(RETRY));
    Packet init = pop(INIT);
    DirectCore *c = nodes[0].c;
    for (int i = 0; i < 9; i++) {
        init.p[40]++;
        mac(init.p + 1184, &c->invites[1], init.p, 1184);
        deliver(init);
    }
    assert(!count && c->invites[1].attempts == 8 && !c->invites[1].until);
    assert(!memcmp(c->invites[1].noise, (uint8_t[32]){0}, 32));
    deliver(hello);
    assert(!count && nodes[0].old == 1);
    enter(2, 1);
    deliver(pop(HELLO));
    deliver(pop(RETRY));
    init = pop(INIT);
    for (int i = 0; i < 4; i++) {
        init.p[40]++;
        mac(init.p + 1184, &c->invites[7], init.p, 1184);
        deliver(init);
    }
    assert(!count && c->invites[7].attempts == 2);
}

static void boundaries(void) {
    players(1);
    Node *a = nodes + 1;
    Session *s = a->c->sessions;
    send_msg(1, 0, 200);
    Packet q = pop(DATA);
    s->tx = 1024;
    send_msg(1, 0, 200);
    Packet later = pop(DATA);
    deliver(later);
    deliver(q);                 // exactly 1023 behind
    deliver(q);
    assert(nodes[0].messages[1] == 2);
    send_msg(1, 0, 200);
    q = pop(DATA);
    s->tx += 1023;
    send_msg(1, 0, 200);
    deliver(pop(DATA));
    deliver(q);                 // exactly 1024 behind
    assert(nodes[0].messages[1] == 3);
    s->tx = UINT64_MAX - 2;
    direct_tick(a->c, now);
    assert(direct_done(a->c) && a->error == SPRD_ERR_LOST && !count);

    players(1);
    direct_tick(nodes[0].c, now += 1000);
    Packet old = pop(DATA);
    enter(2, 1);
    drain();
    deliver(old);               // ROOM for epoch 2 arrives after epoch 3
    assert(a->room.epoch == 3 && !a->error);
    game(1, SPRB_LEAVE_LOBBY, NULL, 0);
    assert(!memcmp(a->c->sessions[0].keys.tx, (uint8_t[32]){0}, 32));
    drain();
    step(200);
    assert(direct_done(a->c) && !nodes[0].lost && nodes[0].room.epoch == 4);

    begin(0);
    issue();
    now = 599999;
    enter(1, 0);
    deliver(pop(HELLO));
    deliver(pop(RETRY));
    deliver(pop(INIT));
    deliver(pop(RESP));
    now++;
    deliver(pop(DATA));
    assert(!count && nodes[0].room.epoch == 1);
    direct_tick(nodes[0].c, now);
    assert(nodes[0].room.epoch == 1);

    begin(0);
    issue();
    nodes[0].text[10] ^= 1;
    enter(1, 0);
    assert(!a->opens && !a->packets && a->error == SPRD_ERR_BAD_INVITE);
    begin(0);
    enter(1, 1);
    Packet hello = pop(HELLO);
    hello.p[1] = 2;
    mac(hello.p + 112, &nodes[0].c->invites[1], hello.p, 112);
    deliver(hello);
    assert(!count);
}

static void invalid_room(void) {
    for (int i = 0; i < 5; i++) {
        players(2);
        uint8_t b[40] = {ROOM};
        sprb_w32(b + 4, i == 0 ? 2 : i == 1 ? 3 : 4);
        sprb_w64(b + 8, nodes[0].self + (i == 2));
        sprb_w64(b + 16, i == 3 ? 0 : nodes[1].self);
        sprb_w64(b + 24, i == 4 ? nodes[1].self : 0);
        deliver(encrypted(0, 1, b, sizeof b));
        assert(nodes[1].error == SPRD_ERR_LOST);
    }
    begin(0);
    fail = 1;
    issue();
    assert(nodes[0].error == SPRB_ERR_INTERNAL && direct_done(nodes[0].c));
}

static int zero(const void *data, size_t n) {
    const uint8_t *p = data;
    for (size_t i = 0; i < n; i++) if (p[i]) return 0;
    return 1;
}

static Session *session(int id) {
    for (int i = 0; i < SESSIONS; i++) {
        Session *s = nodes[0].c->sessions + i;
        if (s->id == id) return s;
    }
    return NULL;
}

static Packet pending_ping(void) {
    enter(1, 1);
    deliver(pop(HELLO));
    deliver(pop(RETRY));
    deliver(pop(INIT));
    deliver(pop(RESP));
    assert(zero(&nodes[1].c->handshake, sizeof(DirectNoise)));
    return pop(DATA);
}

static Packet rewrite_init(Packet q, uint32_t id, uint64_t player) {
    DirectCore *c = nodes[q.from].c;
    DirectNoise h;
    uint8_t plain[16] = {0}, e[32];
    sprb_w32(plain, id);
    sprb_w64(plain + 8, player);
    entropy(NULL, e, 32);
    start(c, &h, q.p);
    assert(noise_write1(&h, c->pub, e, q.p + 40, plain, 16));
    mac(q.p + 1184, &c->invites[q.p[2]], q.p, 1184);
    return q;
}

static void authenticated_handshake(void) {
    begin(0);
    enter(1, 1);
    DirectCore *h = nodes[0].c;
    Invite *v = &h->invites[1];
    Packet hello = pop(HELLO), bad = hello;
    bad.p[111] = 1;
    mac(bad.p + 112, v, bad.p, 112);
    deliver(bad);
    assert(!count);
    deliver(hello);
    Packet retry = pop(RETRY);
    bad = retry;
    bad.p[4]++;
    mac(bad.p + 40, v, bad.p, 40);
    deliver(bad);
    assert(!count && !nodes[1].c->inits);
    deliver(retry);
    Packet init = pop(INIT);
    deliver(retry);
    assert(!count);
    bad = init;
    bad.p[1183] = 1;
    mac(bad.p + 1184, v, bad.p, 1184);
    deliver(bad);
    assert(!count && !v->attempts);
    deliver(rewrite_init(init, 1, 0));
    deliver(rewrite_init(init, 0, 1));
    assert(!count && !session(1) && v->attempts == 2);
    deliver(init);
    Packet resp = pop(RESP);
    Session *s = session(1);
    assert(s && s->state == PENDING);
    deliver(rewrite_init(init, 9, 8));
    assert(!count && v->attempts == 3);
    // The cookie already binds the endpoint. Isolate the cached-response address check as well.
    s->addr.port++;
    deliver(init);
    s->addr.port--;
    assert(!count && v->attempts == 3);
    deliver(resp);
    drain();
    assert(!v->until && zero(v->noise, 32) && !zero(v->gate, 32));
    collision = s->local;
    enter(2, 1);
    drain();
    assert(!collision && session(2) && session(2)->local != s->local && nodes[2].room.epoch == 3);
    command(SPRD_REMOVE, 1, 0);
    assert(zero(&s->keys, sizeof s->keys));

    begin(0);
    enter(1, 1);
    deliver(pop(HELLO));
    deliver(pop(RETRY));
    init = pop(INIT);
    v = &nodes[0].c->invites[1];
    for (int i = 0; i < 7; i++) deliver(rewrite_init(init, 0, i + 1));
    deliver(init);
    pop(RESP);
    assert(v->attempts == 8 && v->until && session(1));
    deliver(init);
    pop(RESP);
    now = 5000;
    direct_tick(nodes[0].c, now);
    assert(!v->until && zero(v->noise, 32) && !session(1));

    begin(0);
    issue();
    v = &nodes[0].c->invites[1];
    now = 599999;
    direct_tick(nodes[0].c, now);
    assert(!zero(v->noise, 32) && direct_next(nodes[0].c) == 600000);
    direct_tick(nodes[0].c, ++now);
    assert(!v->until && zero(v->noise, 32) && !zero(v->gate, 32));
    for (int i = 0; i < 3; i++) {
        begin(0);
        Packet ping = pending_ping();
        uint8_t b[8] = {PING, 0, 0, 0, 1};
        if (i == 1) b[0] = BYE, b[1] = LEAVING;
        if (i == 2) b[0] = PIECE;
        inject(b, i == 1 ? 4 : 8);
        v = &nodes[0].c->invites[1];
        assert(!v->until && zero(v->noise, 32) && !session(1));
        deliver(ping);
        assert(!count && nodes[0].room.epoch == 1);
    }
}

static void control_tests(void) {
    uint8_t b[16] = {0};
    begin(0);
    issue();
    allocate_node(1);
    game(1, SPRD_JOIN, nodes[0].text, SPRD_INVITE_LEN);
    assert(nodes[1].error == SPRB_ERR_PROTOCOL && !nodes[1].opens);
    reset();
    create(0);
    sprb_w32(b, 35000);
    game(0, SPRD_HOST, b, 8);
    assert(nodes[0].error == SPRB_ERR_PROTOCOL && !nodes[0].opens);
    begin(0);
    sprb_w32(b, SPRD_KIND_INTERNET);
    sprb_w32(b + 4, nodes[0].addr.addr);
    sprb_w32(b + 8, SPRD_PORT_DEFAULT);
    sprb_w32(b + 12, 1);
    game(0, SPRD_NEW_INVITE, b, 16);
    assert(nodes[0].refused == 1 && !nodes[0].error && !nodes[0].c->issued);
    issue_for(0);
    issue_for(4);
    issue_for(UINT32_MAX);
    assert(nodes[0].refused == 4 && !nodes[0].error && !nodes[0].c->issued);
    enter(1, 1);
    drain();
    assert(nodes[1].room.epoch == 2);
    for (int i = 0; i < 3; i++) {
        players(1);
        DirectCore *h = nodes[0].c;
        game(0, SPRD_SET_CONFIRM, (uint8_t[4]){1}, 4);
        enter(2, 1);
        drain();
        assert(nodes[2].waiting);
        enter(3, 1);
        deliver(pop(HELLO));
        deliver(pop(RETRY));
        deliver(pop(INIT));
        pop(RESP);
        assert(session(3) && !zero(h->secret, 32) && !zero(h->cookie, 32));
        unsigned sent = nodes[0].packets;
        if (!i) {
            fail = 1;
            issue();
            assert(nodes[0].packets == sent + 6);
        } else if (i == 1) {
            sprb_w32(b, SPRD_PORT_DEFAULT);
            sprb_w32(b + 4, 0);
            game(0, SPRD_HOST, b, 8);
        } else game(0, SPRB_OPEN_INVITE_UI, NULL, 0);
        assert(nodes[0].error == (i ? SPRB_ERR_PROTOCOL : SPRB_ERR_INTERNAL));
        assert(zero(h->secret, 32) && zero(h->cookie, 32));
        assert(zero(h->sessions, sizeof h->sessions) && zero(h->invites, sizeof h->invites));
        drain();
        step(150);
        assert(nodes[1].gone && nodes[2].gone && direct_done(h) && nodes[0].packets == sent + 6);
    }
    begin(1);
    deliver(pending_ping());
    pop(DATA);                            // lose first WAIT
    command(SPRD_REMOVE, 1, 0);
    assert(session(1) && session(1)->state == ASK);
    for (int i = 0; i < 59; i++) step(1000);
    assert(nodes[1].waiting == 1 && !nodes[0].ended);
    step(500);
    direct_tick(nodes[0].c, now);
    // Offset heartbeat and lobby timers to make the answer deadline the only next event.
    session(1)->next = nodes[0].c->lobby_at = 60500;
    assert(direct_next(nodes[0].c) == 60000);
    now = 60000;
    command(SPRD_ANSWER, 1, 1);
    assert(nodes[0].room.epoch == 1 && !nodes[1].room.epoch);
    step(0);
    assert(nodes[1].error == SPRD_ERR_REFUSED && nodes[0].ended == 1);
}

static void send_room(uint32_t epoch, uint64_t one, uint64_t two, uint64_t three) {
    uint8_t b[40] = {ROOM};
    sprb_w32(b + 4, epoch);
    sprb_w64(b + 8, nodes[0].self);
    sprb_w64(b + 16, one);
    sprb_w64(b + 24, two);
    sprb_w64(b + 32, three);
    deliver(encrypted(0, 1, b, 40));
}

static void room_limits(void) {
    begin(0);
    deliver(pending_ping());
    pop(DATA);
    send_room(2, 0, 0, 0);
    assert(nodes[1].error == SPRD_ERR_LOST);
    players(1);
    send_room(3, 0, nodes[1].self, 0);
    assert(nodes[1].error == SPRD_ERR_LOST);
    players(2);
    send_room(4, nodes[1].self, 0, nodes[2].self);
    assert(nodes[1].error == SPRD_ERR_LOST);
    players(1);
    Node *a = nodes + 1;
    unsigned frames = a->frames;
    for (uint32_t i = 3; i <= 11; i++) send_room(i, a->self, 0, 0);
    assert(a->frames == frames + 9 && a->room.epoch == 11);
    Session *s = a->c->sessions;
    uint64_t counter = s->room_counter;
    now = 999;
    for (uint32_t i = 12; i <= 200; i++) send_room(i, a->self, 0, 0);
    assert(s->room_counter == counter && a->frames == frames + 9 && !a->error);
    now = 1000;
    send_room(200, a->self, 0, 0);
    assert(a->room.epoch == 200 && a->frames == frames + 10);
}

static void router_checks(void) {
    // Hand-written in the game's byte order, independently of the fixture encoder and core.
    static const uint8_t lan[] = {0x53, 0x20, 0xc0, 0, 0x88, 0xb8, 0, 4, 0, 0, 0, 2, 't', 'e', 's', 't'};
    players(1);
    uint8_t msg[8 + sizeof lan];
    sprb_w64(msg, nodes[0].self);
    memcpy(msg + 8, lan, sizeof lan);
    game(1, SPRB_SEND_UNRELIABLE, msg, sizeof msg);
    drain();
    assert(nodes[0].messages[1] == 1 && !memcmp(nodes[0].last, lan, sizeof lan));
    uint8_t b[32] = {PIECE, 3, 0, 1, 2, 0, 0, 0, 5, 0, 0, 0, sizeof lan};
    memcpy(b + 16, lan, sizeof lan);
    now = 500;
    inject(b, sizeof b);
    deliver(encrypted(0, 1, b, sizeof b));
    assert(!count && !nodes[1].from);
    assert(session(1)->expires == 8000 && nodes[1].c->sessions[0].expires == 8000);
    b[1] = 0;
    b[2] = 1;
    inject(b, sizeof b);
    assert(session(1)->expires == 8000);
    inject((uint8_t[8]){PING, 0, 0, 0, 3}, 8);
    assert(session(1)->expires == 8000);
    // An empty allow-list entry must not match a zero player, even at the final emission boundary.
    route(nodes[1].c, 3, 1, lan, sizeof lan, now);
    assert(!nodes[1].from);

    send_msg(1, 0, 2000);
    Packet tail = queue[--count];
    drain();
    Session *s = session(1);
    uint8_t plain[1116];
    size_t n = tail.len - 32;
    assert(noise_open(plain, s->keys.rx, sprb_r64(tail.p + 8), tail.p, 16, tail.p + 16, n));
    sprb_w16(plain + 12, 2011);
    inject(plain, n - 1);
    assert(nodes[0].messages[1] == 1);
    deliver(tail);
    assert(nodes[0].messages[1] == 2);
    send_msg(1, 0, 2000);
    count--;
    drain();
    int partial = 0;
    for (int i = 0; i < 8; i++) partial += s->parts[i].mask != 0;
    assert(partial == 1);
    enter(2, 1);
    drain();
    for (int i = 0; i < 8; i++) assert(!s->parts[i].mask);
    send_msg(1, 0, 200);
    send_msg(0, 1, 200);
    assert(!count);
    uint8_t old[32] = {2, 0, 0, 0, 1};
    sprb_w64(old + 8, nodes[0].self);
    game(1, SPRB_SET_ALLOWED_PEERS, old, sizeof old);
    send_msg(1, 0, 200);
    assert(!count);
    allow(1, 1);
    send_msg(1, 0, 200);
    assert(count == 1);
    drain();
    assert(nodes[0].messages[1] == 2);
    Budget budget = {.started = 1};
    assert(!charge(&budget, 1, 12) && budget.bytes == 262144);
}

// One invitation for the whole squad: three arrivals at most, each with the host's answer, and over once the room is full.
static void squad(void) {
    Node *h = nodes;
    Invite *v;
    for (int confirm = 0; confirm < 2; confirm++) {   // the host is asked either way
        begin(confirm);
        issue_for(3);
        v = &h->c->invites[1];
        for (unsigned i = 1; i <= 3; i++) {
            assert(v->until && v->uses == 4 - i);
            enter(i, 0);
            drain();
            assert(h->knocks == i && h->knocked == nodes[i].self && nodes[i].code == h->code && !nodes[i].room.epoch);
            command(SPRD_ANSWER, (int)i, 1);
            assert(h->room.epoch == i + 1 && h->room.slots[i] == nodes[i].self);
        }
        assert(h->invites == 1 && !v->until && zero(v->noise, 32));
        for (unsigned i = 0; i <= 3; i++) allow(i, 1);
        for (unsigned i = 0; i <= 3; i++)
            for (unsigned j = 0; j <= 3; j++)
                if (i != j) send_msg(i, j, 40);
        drain();
        for (unsigned i = 0; i <= 3; i++)
            for (unsigned j = 0; j <= 3; j++) assert(nodes[i].messages[j] == (i != j));
        enter(4, 0);
        drain();
        assert(h->old && h->knocks == 3 && !nodes[4].room.epoch);
        // Everybody hears the goodbye, not only the last one who came with this invitation.
        game(0, SPRB_SHUTDOWN, NULL, 0);
        assert(h->c->closing == 3);
        drain();
        for (unsigned i = 1; i <= 3; i++) assert(nodes[i].gone);
        step(150);
        assert(direct_done(h->c));
    }

    // A refused friend costs one use; nobody comes back with the number of somebody who was here.
    begin(1);
    issue_for(3);
    v = &h->c->invites[1];
    enter(1, 0);
    drain();
    uint64_t gone = nodes[1].self;
    command(SPRD_ANSWER, 1, 0);
    assert(nodes[1].error == SPRD_ERR_REFUSED && v->uses == 2);
    create(5);
    nodes[5].c->self = gone;
    game(5, SPRD_JOIN, h->text, SPRD_INVITE_LEN);
    drain();
    assert(nodes[5].error == SPRD_ERR_REFUSED && h->knocks == 1 && v->uses == 1);
    enter(2, 0);
    drain();
    assert(h->knocks == 2 && !v->until);
    command(SPRD_ANSWER, 2, 1);
    assert(h->room.epoch == 2);

    // Full through another invitation: this one ends with a use left. Its time and the room end it as any other.
    begin(0);
    enter(1, 1);
    drain();
    issue_for(3);
    v = &h->c->invites[2];
    for (unsigned i = 2; i <= 3; i++) {
        enter(i, 0);
        drain();
        command(SPRD_ANSWER, (int)i, 1);
    }
    assert(h->room.epoch == 4 && !v->until && !v->uses);
    issue_for(3);
    assert(h->full && h->invites == 2);

    // Another invitation fills the room while the last friend's proof is on its way.
    begin(0);
    issue_for(3);
    enter(4, 0);
    deliver(pop(HELLO));
    deliver(pop(RETRY));
    deliver(pop(INIT));
    deliver(pop(RESP));
    Packet proof = pop(DATA);
    for (unsigned i = 1; i <= 3; i++) {
        enter(i, 1);
        drain();
    }
    assert(h->room.epoch == 4 && !h->c->invites[1].until);
    command(SPRD_REMOVE, 1, 0);
    deliver(proof);
    assert(!h->knocks && !count);
    begin(0);
    issue_for(2);
    enter(1, 0);
    drain();
    step(600000);
    assert(!h->c->invites[1].until && !h->c->invites[1].uses);

    // Two at once: the second waits for the first one's proof and comes in with its next try. A late copy of the first
    // one's INIT opens nothing and does not stand in the way.
    begin(0);
    issue_for(3);
    v = &h->c->invites[1];
    enter(1, 0);
    deliver(pop(HELLO));
    deliver(pop(RETRY));
    Packet init = pop(INIT);
    deliver(init);
    Packet resp = pop(RESP);
    enter(2, 0);
    drain();
    assert(!h->knocks && v->attempts == 1);
    deliver(resp);
    drain();
    assert(h->knocks == 1 && !v->attempts && v->uses == 2);
    deliver(init);
    assert(!count && !v->attempts);
    step(1000);
    assert(h->knocks == 2 && v->uses == 1);

    // Seven failures and one proof on each use, a second apart for the room's own budget.
    begin(0);
    issue_for(3);
    v = &h->c->invites[1];
    for (unsigned i = 1; i <= 3; i++) {
        enter(i, 0);
        deliver(pop(HELLO));
        deliver(pop(RETRY));
        init = pop(INIT);
        for (unsigned j = 1; j <= 7; j++) deliver(rewrite_init(init, 0, j));
        assert(!count && v->attempts == 7);
        deliver(init);
        assert(v->attempts == 8 && v->until);
        drain();
        assert(h->knocks == i && v->uses == 3 - i && (!v->until || !v->attempts));
        command(SPRD_ANSWER, (int)i, 0);
        step(1000);
    }
    assert(!v->until);

    // A replay after departure can reserve a pending session, but the old proof cannot open it or spend another use.
    begin(0);
    issue_for(3);
    v = &h->c->invites[1];
    enter(1, 0);
    deliver(pop(HELLO));
    deliver(pop(RETRY));
    init = pop(INIT);
    deliver(init);
    deliver(pop(RESP));
    proof = pop(DATA);
    deliver(proof);
    drain();
    command(SPRD_ANSWER, 1, 1);
    command(SPRD_REMOVE, 1, 0);
    deliver(init);
    pop(RESP);
    deliver(proof);
    assert(!count && h->knocks == 1 && v->uses == 2 && v->attempts == 1);
    step(5000);
    assert(!session(1) && v->until);
    enter(2, 0);
    drain();
    assert(h->knocks == 2 && v->uses == 1);

    // The ten minutes can end between RESP and the first proof.
    begin(0);
    issue_for(3);
    now = 599999;
    enter(1, 0);
    deliver(pop(HELLO));
    deliver(pop(RETRY));
    deliver(pop(INIT));
    deliver(pop(RESP));
    proof = pop(DATA);
    assert(session(1) && session(1)->expires == 600000);
    direct_tick(h->c, ++now);
    deliver(proof);
    assert(!h->knocks && !session(1) && !h->c->invites[1].uses && !count);

    // Fill the last arrival and goodbye slots as well. Refusals leave the room open for its whole lifetime.
    begin(0);
    for (unsigned id = 1; id <= SPRD_INVITE_ID_MAX; id++) {
        issue_for(SPRD_USES_MAX);
        for (unsigned use = 0; use < SPRD_USES_MAX; use++) {
            enter(1, 0);
            drain();
            assert(h->knocks == (id - 1) * SPRD_USES_MAX + use + 1);
            command(SPRD_ANSWER, 1, 0);
            step(1000);
        }
    }
    assert(h->c->arrived == ARRIVALS - 1 && h->c->players[ARRIVALS - 1] == nodes[1].self && !h->c->closing);
    issue_for(3);
    assert(h->full == 1 && h->invites == SPRD_INVITE_ID_MAX);
    reset();
}

int main(void) {
    router_checks();
    control_tests();
    room_limits();
    authenticated_handshake();
    integrity();
    network();
    admission();
    squad();
    load_test();
    sustained();
    routing();
    limits();
    boundaries();
    invalid_room();
    reset();
    puts("direct_core_test: ok");
    return 0;
}
