// What LAN Play over Steam needs from Steam, and nothing else: who I am, who is in my lobby, and messages to and from
// them. Written from scratch; no Steamworks header, type or constant is used. The virtual subnet router (lan_router.c)
// fills this table; a real adapter would do the same.
//
// This side knows no IPv4 address, port, broadcast or socket. The virtual subnet above it knows no Steam call. A message
// is opaque bytes here, and its sender is the identity Steam vouches for, never something read from the bytes.
//
// Threads: send_unreliable may be called from any thread, also while another function runs. All others are called by one
// thread at a time. The caller lets no send run during shutdown. No function calls back into the caller, except
// poll_callbacks, which may call the session filter.
#pragma once
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define STEAM_NET_ABI 1u

typedef uint64_t SteamNetId;      // a user's 64-bit Steam identity; 0 is nobody

enum {
    STEAM_NET_OK = 0,
    STEAM_NET_EAGAIN = -1,        // nothing to receive, or the send queue is full: the message is lost, as with UDP
    STEAM_NET_EOFFLINE = -2,      // not initialised, Steam is not running or the user is not signed in
    STEAM_NET_ENOLOBBY = -3,      // the user is in no lobby
    STEAM_NET_EPEER = -4,         // no such peer, not reachable, or the filter refuses it
    STEAM_NET_ETOOBIG = -5,       // longer than STEAM_NET_MESSAGE_MAX or than the buffer
    STEAM_NET_EINVAL = -6,
    STEAM_NET_EFAIL = -7
};

enum {
    STEAM_NET_MESSAGE_MAX = 65536,       // no message is longer; live transport takes less (STEAM_NET_LIVE_MESSAGE_MAX)
    STEAM_NET_LIVE_MESSAGE_MAX = 4108,   // 12-byte virtual router header + 4096-byte live payload
    STEAM_NET_SLOTS = 4,
    STEAM_NET_LOBBY_MAX = 250
};

// What poll_callbacks saw since its last call.
enum {
    STEAM_NET_EV_MEMBERS = 1,     // someone joined or left the lobby: read the members again
    STEAM_NET_EV_LOBBY_GONE = 2,  // the user is no longer in the lobby
    STEAM_NET_EV_PEER_LOST = 4,   // the session with a peer broke; the next send may open it again
    STEAM_NET_EV_OFFLINE = 8,     // Steam went away: only shutdown is useful now
    STEAM_NET_EV_SLOTS = 16       // the slot map changed: read it again (comes together with EV_MEMBERS)
};

// SteamNetSlotMap.flags: how the lobby is reached. Exactly one is set.
enum { STEAM_NET_LOBBY_FRIENDS_ONLY = 1, STEAM_NET_LOBBY_INVITE_ONLY = 2 };

// Who has which place, as the lobby's owner decided. A place gives the virtual address, so all members must agree.
// epoch starts at 1 and grows with every change. owner and the own place never change while the lobby lasts; a place
// may become free and may be given to someone else.
typedef struct {
    uint32_t epoch;
    uint32_t flags;
    SteamNetId owner;
    SteamNetId slots[STEAM_NET_SLOTS];   // 0: free
} SteamNetSlotMap;

// 1: talk to peer. Called on the pump thread only (from poll_callbacks or recv_message). Must not block or call the table.
typedef int32_t (*SteamNetFilter)(void *user, SteamNetId peer);

typedef struct SteamNetOps {
    uint32_t abi;                 // STEAM_NET_ABI
    uint32_t size;                // sizeof(SteamNetOps) of the implementation; new members go at the end
    void *ctx;                    // the first argument of every function

    // Connects to Steam. May block. why (cap bytes, may be NULL when cap is 0) gets a short English reason on failure.
    // Creates or joins no lobby: that is the player's act in Steam. After shutdown it may be called again.
    int32_t (*init)(void *ctx, char *why, uint32_t cap);
    // Ends all sessions, forgets the filter and drops what was not received. Harmless when not initialised.
    void (*shutdown)(void *ctx);

    // The own identity: STEAM_NET_OK or EOFFLINE. Does not change between init and shutdown.
    int32_t (*get_local_id)(void *ctx, SteamNetId *out);
    // All members, the own identity included, in no particular order. Writes at most cap, returns how many there are.
    int32_t (*get_lobby_members)(void *ctx, SteamNetId *out, int32_t cap);

    // Sends one whole message, unreliable and unordered, without delay. Never blocks. Copies p before it returns.
    // to must not be the own identity (EINVAL): the virtual subnet delivers to itself. STEAM_NET_OK or an error; OK
    // does not mean that it arrived.
    int32_t (*send_unreliable)(void *ctx, SteamNetId to, const void *p, uint32_t len);
    // Takes the next whole message. Never blocks. Returns its length, EAGAIN when there is none, or ETOOBIG (the message
    // is dropped). Messages from peers the filter has not accepted are never returned. An empty message is never sent.
    int32_t (*recv_message)(void *ctx, SteamNetId *from, void *p, uint32_t cap);

    // Runs Steam's callbacks. Waits up to ms for a message or an event and returns early when there is one; 0 does not
    // wait. Returns STEAM_NET_EV_* bits (0: none, a message may still be there) or an error.
    int32_t (*poll_callbacks)(void *ctx, uint32_t ms);
    // Who may talk to this user. Asked when a peer opens a session. NULL, the state after init, refuses everyone.
    // Setting it again closes the sessions with peers the new filter refuses, no later than the next poll_callbacks.
    int32_t (*set_session_filter)(void *ctx, SteamNetFilter filter, void *user);

    // The current map: STEAM_NET_OK, ENOLOBBY or EOFFLINE. Never blocks. NULL, or missing by size: this
    // implementation has no owner's map.
    int32_t (*get_slot_map)(void *ctx, SteamNetSlotMap *out);
} SteamNetOps;

// 1 when the table can be used.
static inline int steam_net_ops_ok(const SteamNetOps *o) {
    return o && o->abi == STEAM_NET_ABI && o->size >= offsetof(SteamNetOps, get_slot_map) && o->init && o->shutdown && o->get_local_id &&
           o->get_lobby_members && o->send_unreliable && o->recv_message && o->poll_callbacks && o->set_session_filter;
}

static inline int steam_net_has_slots(const SteamNetOps *o) {
    return steam_net_ops_ok(o) && o->size >= sizeof *o && o->get_slot_map;
}

#ifdef __cplusplus
}
#endif
