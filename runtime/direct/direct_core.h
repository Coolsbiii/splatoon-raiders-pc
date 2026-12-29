// The logic of spr-direct-bridge without any input or output: handshake, admission, places, passing on, limits.
// direct_main.c gives it packets, frames and the time, and does what it asks for. PROTOCOL.md is the specification.
// One thread. Nothing here blocks, prints or reads a clock. All memory is taken in direct_new.
#pragma once
#include "direct_proto.h"

enum { DIRECT_PACKET_MAX = 1200 };

typedef struct {
    uint32_t addr;                      // IPv4, host byte order
    uint16_t port;
} DirectAddr;

typedef struct {
    void *user;
    // Once, on SPRD_HOST (port: the one to open, peer NULL) or SPRD_JOIN (port 0, peer: the host). After it no other
    // socket is opened. 0, or the SPRD_ERR_* that goes to the game.
    int (*open)(void *user, uint16_t port, const DirectAddr *peer);
    void (*packet)(void *user, const DirectAddr *to, const uint8_t *p, size_t len);   // send one datagram; may be lost
    void (*frame)(void *user, const uint8_t *p, uint32_t len);                        // one whole frame to the game
    int (*random)(void *user, void *p, size_t len);                                   // 1, or 0: the core ends
} DirectIo;

typedef struct DirectCore DirectCore;

// now_ms: any monotonic clock, never 0 needed, the same one everywhere.
DirectCore *direct_new(const DirectIo *io, uint64_t now_ms);          // NULL: no memory or no random numbers
void direct_from_game(DirectCore *c, const SprbFrame *f, uint64_t now_ms);   // a frame sprd_next accepted
void direct_from_net(DirectCore *c, const DirectAddr *from, const uint8_t *p, size_t len, uint64_t now_ms);
void direct_tick(DirectCore *c, uint64_t now_ms);                     // at direct_next or later; more often does no harm
uint64_t direct_next(const DirectCore *c);                            // the time of the next direct_tick
void direct_quit(DirectCore *c, uint64_t now_ms);                     // the game is gone or said SHUTDOWN: says goodbye
int direct_done(const DirectCore *c);                                 // 1: nothing left to send, the program can end
void direct_free(DirectCore *c);                                      // wipes every key
