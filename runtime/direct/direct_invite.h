// SPDX-License-Identifier: MIT
// An invitation to a direct connection as text, and which addresses one may name. Shared by the game, which checks what
// is pasted, and by spr-direct-bridge. Stands alone (C11 and C++), no secret leaves these functions.
//
// Text: "SPRD1-" and 104 characters of base64url without padding, 78 bytes:
//   0 version (1)   1 number of the invitation (1 to 127)   2 SPRD_KIND_*   3 zero
//   4 IPv4, most significant byte first   8 port, most significant byte first
//   10 the host's X25519 public key (32)   42 the secret of this invitation (32)   74 CRC-32 of bytes 0 to 73, little endian
// The CRC finds typing and copying mistakes only; the handshake proves the rest.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define SPRD_INVITE_PREFIX "SPRD1-"
enum {
    SPRD_INVITE_PREFIX_LEN = 6,
    SPRD_INVITE_RAW = 78,
    SPRD_INVITE_LEN = SPRD_INVITE_PREFIX_LEN + SPRD_INVITE_RAW / 3 * 4,   // 110, without the terminator
    SPRD_INVITE_VERSION = 1,
    SPRD_INVITE_ID_MAX = 127,
    SPRD_PORT_DEFAULT = 28472
};
enum { SPRD_KIND_INTERNET = 1, SPRD_KIND_HOME = 2 };   // HOME: the player's own network or a VPN between friends

typedef struct {
    uint8_t id, kind;
    uint32_t addr;          // host byte order: 192.168.1.2 is 0xc0a80102
    uint16_t port;
    uint8_t host_key[32], secret[32];
} SprdInvite;

enum { SPRD_ADDR_BAD, SPRD_ADDR_PUBLIC, SPRD_ADDR_PRIVATE, SPRD_ADDR_SHARED };   // SHARED 100.64/10: a provider's, or a VPN's

static inline int sprd_addr_class(uint32_t a) {
#ifdef DIRECT_TEST
    if (a >> 24 == 127) return SPRD_ADDR_PRIVATE;
#endif
    if (a >> 24 == 0 || a >> 24 == 127 || a >> 28 >= 14) return SPRD_ADDR_BAD;       // this network, itself, multicast, reserved
    if (a >> 16 == 0xa9fe || a >> 16 == 0x0af0) return SPRD_ADDR_BAD;                // link-local; 10.240/16 is the game's own
    if (a >> 8 == 0xc00000 || a >> 8 == 0xc00002 || a >> 8 == 0xc05863 || a >> 8 == 0xc63364 || a >> 8 == 0xcb0071 ||
        a >> 17 == 0xc612 >> 1)
        return SPRD_ADDR_BAD;                                                        // protocol, documentation, benchmarks
    if (a >> 24 == 10 || a >> 20 == 0xac1 || a >> 16 == 0xc0a8) return SPRD_ADDR_PRIVATE;
    if (a >> 22 == 0x6440 >> 6) return SPRD_ADDR_SHARED;
    return SPRD_ADDR_PUBLIC;
}

static inline int sprd_port_ok(uint32_t port) {   // 35000 and 49152 are LAN Play's own
    return port >= 1024 && port <= 65535 && port != 35000 && port != 49152;
}

static inline int sprd_endpoint_ok(uint32_t kind, uint32_t addr, uint32_t port) {
    int c = sprd_addr_class(addr);
    return sprd_port_ok(port) && ((kind == SPRD_KIND_INTERNET && c == SPRD_ADDR_PUBLIC) ||
                                  (kind == SPRD_KIND_HOME && c != SPRD_ADDR_BAD));
}

static inline void sprd_wipe(void *p, size_t n) {   // a plain memset before a return may be left out by the compiler
    volatile uint8_t *b = (volatile uint8_t *)p;
    while (n--) *b++ = 0;
}

static inline uint32_t sprd_crc32(const uint8_t *p, size_t n) {
    uint32_t c = 0xffffffffu;
    while (n--) {
        c ^= *p++;
        for (int i = 0; i < 8; i++) c = c >> 1 ^ (c & 1 ? 0xedb88320u : 0);
    }
    return ~c;
}

static inline int sprd_b64(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    return c == '-' ? 62 : c == '_' ? 63 : -1;
}

// 1 and the text with its terminator at out, or 0 when the invitation names something that is not allowed.
static inline int sprd_invite_write(const SprdInvite *v, char out[SPRD_INVITE_LEN + 1]) {
    static const char set[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    uint8_t b[SPRD_INVITE_RAW] = {SPRD_INVITE_VERSION, v->id, v->kind};
    out[0] = 0;
    if (!v->id || v->id > SPRD_INVITE_ID_MAX || !sprd_endpoint_ok(v->kind, v->addr, v->port)) return 0;
    for (int i = 0; i < 4; i++) b[4 + i] = (uint8_t)(v->addr >> (24 - 8 * i));
    b[8] = (uint8_t)(v->port >> 8), b[9] = (uint8_t)v->port;
    memcpy(b + 10, v->host_key, 32);
    memcpy(b + 42, v->secret, 32);
    uint32_t crc = sprd_crc32(b, 74);
    for (int i = 0; i < 4; i++) b[74 + i] = (uint8_t)(crc >> 8 * i);
    memcpy(out, SPRD_INVITE_PREFIX, SPRD_INVITE_PREFIX_LEN);
    char *p = out + SPRD_INVITE_PREFIX_LEN;
    for (int i = 0; i < SPRD_INVITE_RAW; i += 3) {
        uint32_t w = (uint32_t)b[i] << 16 | (uint32_t)b[i + 1] << 8 | b[i + 2];
        for (int k = 18; k >= 0; k -= 6) *p++ = set[w >> k & 63];
    }
    *p = 0;
    sprd_wipe(b, sizeof b);
    return 1;
}

// Reads exactly SPRD_INVITE_LEN characters at s. 1 when they are a whole, undamaged invitation to an allowed address.
static inline int sprd_invite_read(const char *s, SprdInvite *out) {
    uint8_t b[SPRD_INVITE_RAW] = {0};
    memset(out, 0, sizeof *out);
    if (memcmp(s, SPRD_INVITE_PREFIX, SPRD_INVITE_PREFIX_LEN)) return 0;
    s += SPRD_INVITE_PREFIX_LEN;
    for (int i = 0; i < SPRD_INVITE_RAW; i += 3) {
        uint32_t w = 0;
        for (int k = 0; k < 4; k++) {
            int d = sprd_b64(*s++);
            if (d < 0) {
                sprd_wipe(b, sizeof b);
                return 0;
            }
            w = w << 6 | (uint32_t)d;
        }
        b[i] = (uint8_t)(w >> 16), b[i + 1] = (uint8_t)(w >> 8), b[i + 2] = (uint8_t)w;
    }
    uint32_t crc = (uint32_t)b[74] | (uint32_t)b[75] << 8 | (uint32_t)b[76] << 16 | (uint32_t)b[77] << 24;
    uint32_t addr = (uint32_t)b[4] << 24 | (uint32_t)b[5] << 16 | (uint32_t)b[6] << 8 | b[7];
    uint16_t port = (uint16_t)(b[8] << 8 | b[9]);
    if (crc != sprd_crc32(b, 74) || b[0] != SPRD_INVITE_VERSION || !b[1] || b[1] > SPRD_INVITE_ID_MAX || b[3] ||
        !sprd_endpoint_ok(b[2], addr, port)) {
        sprd_wipe(b, sizeof b);
        return 0;
    }
    out->id = b[1], out->kind = b[2], out->addr = addr, out->port = port;
    memcpy(out->host_key, b + 10, 32);
    memcpy(out->secret, b + 42, 32);
    sprd_wipe(b, sizeof b);
    return 1;
}

// Finds the first valid invitation in a pasted text of len bytes, such as a whole chat message, and copies it to out.
static inline int sprd_invite_find(const char *text, size_t len, char out[SPRD_INVITE_LEN + 1]) {
    out[0] = 0;
    for (size_t i = 0; len >= SPRD_INVITE_LEN && i <= len - SPRD_INVITE_LEN; i++) {
        SprdInvite v;
        size_t end = i + SPRD_INVITE_LEN;
        if (text[i] != 'S' || (end < len && sprd_b64(text[end]) >= 0) || !sprd_invite_read(text + i, &v)) continue;
        sprd_wipe(&v, sizeof v);
        memcpy(out, text + i, SPRD_INVITE_LEN);
        out[SPRD_INVITE_LEN] = 0;
        return 1;
    }
    return 0;
}
