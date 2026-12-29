// SPDX-License-Identifier: MIT
// What the game and spr-direct-bridge say to each other beyond platform/steam_bridge_proto.h, whose frame, rules and
// common types stay as they are: the helpers for Steam and Epic never see the types below. Stands alone with that header
// (C11 and C++). Frame, byte order and the malformed-frame rule are the same.
//
//   HELLO -> HELLO_ACK, then SPRD_HOST or SPRD_JOIN in place of CREATE_LOBBY, JOIN_LOBBY and JOIN_CODE, which this helper
//   refuses. A host gets LOBBY_STATE at once. A friend gets SPRD_STATUS until the host lets them in, then LOBBY_STATE.
//   The mode in LOBBY_STATE is always SPRB_LOBBY_INVITE. OPEN_INVITE_UI, LOBBY_CODE and SEARCH are not used.
#pragma once
#include "../platform/steam_bridge_proto.h"
#include "direct_invite.h"

enum {
    // game to helper
    SPRD_HOST = 0x20,           // u32 port to open, u32 SPRD_HOST_*
    SPRD_JOIN = 0x21,           // char invitation[SPRD_INVITE_LEN]
    SPRD_NEW_INVITE = 0x22,     // u32 SPRD_KIND_*, u32 IPv4 (host byte order), u32 port friends use, u32 how many friends it
                                // is for, 1 to SPRD_USES_MAX; answered by INVITE
    SPRD_ANSWER = 0x23,         // u64 player who knocked, u32 1 let in, 0 refuse
    SPRD_REMOVE = 0x24,         // u64 player in the room
    SPRD_SET_CONFIRM = 0x25,    // u32 1 ask before letting somebody in, 0 do not
    // helper to game
    SPRD_INVITE = 0xA0,         // char invitation[SPRD_INVITE_LEN]
    SPRD_STATUS = 0xA1,         // u32 SPRD_ST_*, u32 number
    SPRD_KNOCK = 0xA2,          // u64 player, u32 code: somebody with a valid invitation asks to come in (host only)
    SPRD_KNOCK_END = 0xA3       // u64 player: the question is over without an answer of the game
};

enum { SPRD_HOST_CONFIRM = 1 };
enum { SPRD_USES_MAX = 3 };     // the places of a room without the host's

enum {
    SPRD_ST_CONNECTING = 1,     // friend: looking for the host
    SPRD_ST_WAITING = 2,        // friend: the host is asked; number: the six-digit code the host sees too
    SPRD_ST_OLD_INVITE = 3,     // host: number of arrivals with an invitation of this room that is no longer valid
    SPRD_ST_INVITES_FULL = 4,   // host: NEW_INVITE was refused, room full for a squad, or no invitation left
    SPRD_ST_INVITE_REFUSED = 5  // host: NEW_INVITE named an address, port or number that is not allowed; the room goes on
};

// SPRB_ERROR carries these too; they start where steam_bridge_proto.h is far from.
enum {
    SPRD_ERR_PORT_USED = 32,    // another program has the port
    SPRD_ERR_SOCKET = 33,       // the network could not be used
    SPRD_ERR_BAD_INVITE = 34,   // not an invitation, or to an address that is not allowed
    SPRD_ERR_NO_ANSWER = 35,    // closed port, wrong address or old invitation: the friend cannot know which
    SPRD_ERR_REFUSED = 36,      // the host said no, or did not answer in time
    SPRD_ERR_FULL = 37,
    SPRD_ERR_REMOVED = 38,      // the host removed this player
    SPRD_ERR_LOST = 39,         // the connection broke
    SPRD_ERR_SANDBOX = 40       // the helper could not give up its rights, so it does not go online
};

static inline int sprd_type(uint16_t type) { return (type & 0x7f) >= 0x20 && (type & 0x7f) <= 0x2f; }

static inline int sprd_body_ok(uint16_t type, uint32_t len) {
    switch (type) {
    case SPRD_JOIN: case SPRD_INVITE: return len == SPRD_INVITE_LEN;
    case SPRD_NEW_INVITE: return len == 16;
    case SPRD_ANSWER: case SPRD_KNOCK: return len == 12;
    case SPRD_HOST: case SPRD_REMOVE: case SPRD_STATUS: case SPRD_KNOCK_END: return len == 8;
    case SPRD_SET_CONFIRM: return len == 4;
    default: return 0;
    }
}

// sprb_next, which also knows the types above.
static inline int sprd_next(const uint8_t *buf, size_t have, int from_bridge, SprbFrame *out) {
    if (have < SPRB_HEADER || sprb_r32(buf) != SPRB_MAGIC || sprb_r16(buf + 4) != SPRB_VERSION ||
        !sprd_type(sprb_r16(buf + 6)))
        return sprb_next(buf, have, from_bridge, out);
    uint16_t type = sprb_r16(buf + 6);
    uint32_t len = sprb_r32(buf + 8);
    if (((type & SPRB_FROM_BRIDGE) != 0) != (from_bridge != 0) || !sprd_body_ok(type, len)) return SPRB_EFRAME;
    if (have - SPRB_HEADER < len) return 0;
    out->type = type, out->len = len, out->body = buf + SPRB_HEADER;
    return (int)(SPRB_HEADER + len);
}

// Writers: SPRB_FRAME_MAX bytes at out, the frame's size back, or 0 when the arguments fit no frame.
static inline uint32_t sprd_put(uint8_t *out, uint16_t type, const void *body, uint32_t len) {
    if (!sprd_body_ok(type, len) || !body) return 0;
    sprb_w32(out, SPRB_MAGIC);
    sprb_w16(out + 4, SPRB_VERSION);
    sprb_w16(out + 6, type);
    sprb_w32(out + 8, len);
    memcpy(out + SPRB_HEADER, body, len);
    return SPRB_HEADER + len;
}

static inline uint32_t sprd_put_u32s(uint8_t *out, uint16_t type, const uint32_t *v, uint32_t n) {   // HOST, NEW_INVITE,
    uint8_t b[16];                                                                                  // SET_CONFIRM, STATUS
    if (n > 4) return 0;
    for (uint32_t i = 0; i < n; i++) sprb_w32(b + 4 * i, v[i]);
    return sprd_put(out, type, b, 4 * n);
}

static inline uint32_t sprd_put_player(uint8_t *out, uint16_t type, uint64_t player, uint32_t v) {   // ANSWER, KNOCK; v is
    uint8_t b[12];                                                                                   // left out of REMOVE
    sprb_w64(b, player);                                                                             // and KNOCK_END
    sprb_w32(b + 8, v);
    return player ? sprd_put(out, type, b, type == SPRD_ANSWER || type == SPRD_KNOCK ? 12 : 8) : 0;
}
