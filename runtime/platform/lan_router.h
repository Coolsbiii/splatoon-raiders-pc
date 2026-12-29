// Virtual 10.240.0.0/16 subnet router for online play.
// Every online bridge transport (Steam, EOS, Direct) attaches its SteamNetOps table here via bridge_client.c with
// live_policy = 1, enforcing authoritative lobby-owner slot maps, v2 epoch framing, per-peer rate limits, and
// discovery/session port and payload caps.
// The in-process bus and 127.0.0.1 loopback "steam_mock" transport are compiled in only under SM_TEST or SPR_STEAM_MOCK.
#pragma once

#include "lan.h"
#include "steam_net_abi.h"

enum {
    SM_PEERS = 4,
    SM_SOCKETS = 32,

    SM_QUEUE = 256,
    SM_PEER_QUEUE = SM_QUEUE / (SM_PEERS - 1),
    SM_QUEUE_BYTES = 256 * 1024,
    SM_BUFFER_MAX = 1 << 20,

    SM_HEADER = 12,
    SM_ENVELOPE = 24,
    SM_MAX_PAYLOAD = 65507 - SM_HEADER - SM_ENVELOPE,

    SM_LIVE_MAX_PAYLOAD = 4096,
    SM_BROADCAST_FANOUT_MAX = 4,

    SM_DISCOVERY_PORT = 35000,
    SM_SESSION_PORT = 49152,

    SM_PUMP_MAX_MESSAGES = 32,
    SM_PUMP_MAX_BYTES = 64 * 1024,

    SM_EBADF = 9
};

typedef struct {
    uint64_t received;
    uint64_t dropped_full;
    uint64_t dropped_memory;
    unsigned queued;
    size_t bytes;
} SmStats;

typedef struct {
    uint64_t rejected_sender;
    uint64_t rejected_frame;
    uint64_t rejected_lobby;
    uint64_t send_errors;

    uint64_t rejected_epoch;
    uint64_t rejected_port;
    uint64_t rejected_payload;
    uint64_t rejected_rate;
    uint64_t rejected_muted;
    uint64_t rejected_map;

    uint64_t peer_mutes;
    uint64_t fanout_limited;
    uint64_t pump_budget_hits;
    uint64_t shutdown_timeouts;
} SmWireStats;

// Attaches any SteamNetOps implementation to the virtual subnet router.
// live_policy = 1 requires get_slot_map, authoritative lobby-owner epochs, per-peer rate limits, port/payload caps.
int sm_attach_ops_ex(const SteamNetOps *ops, int live_policy, LanNet *out, char *why, size_t why_cap);

// Nonblocking leave for LanTransport.leave; sm_stop performs bounded synchronous teardown outside ov_lan.c's lock.
void sm_leave_async(void);
void sm_stop(void);
int sm_is_up(void);

int sm_open(const LanNet *net, LanSock *out);
void sm_wake(LanSock s);
void sm_close(LanSock s);
int sm_reuse(LanSock s);
int sm_buffer(LanSock s, int receive, int bytes);
int sm_bind(LanSock s, const LanNet *net, uint16_t *port);

int sm_send(LanSock s, const LanNet *net, const void *p, size_t len, uint32_t to, uint16_t port);
int sm_recv(LanSock s, const LanNet *net, void *p, size_t len, uint32_t *from, uint16_t *port);
int sm_wait(LanSock s, uint32_t ms);

int sm_stats(LanSock s, SmStats *out);
void sm_wire_stats(SmWireStats *out);

#if defined(SM_TEST) || defined(SPR_STEAM_MOCK)
// Test/mock-only API: in-process bus, 127.0.0.1 loopback SteamNetOps, non-live attach, and inspection hooks.
// The roster stays fixed until sm_stop, including the slots of members who left.
int sm_bus(const uint64_t *ids, unsigned count);
int sm_loop(const char *lobby, const char *peer, const char *ports, LanNet *out);
int sm_attach_ops(const SteamNetOps *ops, LanNet *out, char *why, size_t why_cap);
int sm_leave(uint64_t id);
int sm_net(uint64_t id, LanNet *out);
uint64_t sm_id(uint32_t addr);
void sm_cancel(LanSock s);
#endif
