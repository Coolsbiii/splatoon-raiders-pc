// Bounded remote -> (local IPv4, interface index) table for host IP_PKTINFO replies.
// Filled or renewed only when the core sends to that remote address, so unauthenticated floods never evict live peers.
#pragma once
#include <stdint.h>
#include <string.h>

#include "direct_core.h"

enum { DIRECT_ROUTE_CAP = 16 };

typedef struct {
    uint32_t local_addr;   // IPv4, host byte order
    uint32_t ifindex;      // OS interface index (0 if unspecified)
    int valid;
} DirectLocal;

typedef struct {
    DirectAddr remote;
    DirectLocal local;
    uint64_t seq;
    int used;
} DirectRouteEntry;

typedef struct {
    DirectRouteEntry entries[DIRECT_ROUTE_CAP];
    uint64_t next_seq;
} DirectRouteTable;

static inline void direct_route_init(DirectRouteTable *t) {
    memset(t, 0, sizeof *t);
}

static inline void direct_route_remember(DirectRouteTable *t, const DirectAddr *remote, const DirectLocal *local) {
    if (!t || !remote || !local || !local->valid || !local->local_addr) return;
    int free_i = -1, lru_i = 0;
    for (int i = 0; i < DIRECT_ROUTE_CAP; i++) {
        DirectRouteEntry *e = &t->entries[i];
        if (e->used && e->remote.addr == remote->addr && e->remote.port == remote->port) {
            e->local = *local;
            e->seq = ++t->next_seq;
            return;
        }
        if (!e->used) {
            if (free_i < 0) free_i = i;
        } else if (t->entries[lru_i].used && e->seq < t->entries[lru_i].seq) {
            lru_i = i;
        }
    }
    int slot = free_i >= 0 ? free_i : lru_i;
    t->entries[slot].remote = *remote;
    t->entries[slot].local = *local;
    t->entries[slot].seq = ++t->next_seq;
    t->entries[slot].used = 1;
}

static inline int direct_route_lookup(DirectRouteTable *t, const DirectAddr *remote, DirectLocal *out) {
    if (out) memset(out, 0, sizeof *out);
    if (!t || !remote) return 0;
    for (int i = 0; i < DIRECT_ROUTE_CAP; i++) {
        DirectRouteEntry *e = &t->entries[i];
        if (e->used && e->remote.addr == remote->addr && e->remote.port == remote->port && e->local.valid) {
            e->seq = ++t->next_seq;
            if (out) *out = e->local;
            return 1;
        }
    }
    return 0;
}
