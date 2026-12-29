// LAN Play over a direct connection (lan_direct_bridge.c), for the menu. An invitation is all that is needed to knock at
// a room, and the internet address is the player's own business: both stay out of the settings file, the log and the
// system info. Any thread; no call waits for the helper program.
#pragma once
#include <stddef.h>
#include <stdint.h>

#include "direct/direct_invite.h"

#ifdef __cplusplus
extern "C" {
#endif

enum { DIRECT_PASTE_CAP = 513, DIRECT_INVITE_CAP = SPRD_INVITE_LEN + 1, DIRECT_PLACES = 4, DIRECT_KNOCKS = 3 };

// ---- the invitation to join with. In memory only, and forgotten when it is used.
int direct_bridge_set_invite(const char *text);   // a pasted text with an invitation in it: 1. Else 0, and there is none now
int direct_bridge_have_invite(void);
void direct_bridge_clear_invite(void);

// ---- the question before a room: Online Play waits while the menu asks (net_page.cpp)
enum { DIRECT_ASK_NONE, DIRECT_ASK_ROOM, DIRECT_ASK_HOST, DIRECT_ASK_JOIN };   // host or join; host: only the warning; join: an invitation
enum { DIRECT_ANSWER_HOST = 1, DIRECT_ANSWER_JOIN, DIRECT_ANSWER_BACK };
int direct_bridge_asking(void);           // DIRECT_ASK_*
void direct_bridge_answer(int answer);    // ignored when nobody waits
int direct_bridge_warned(void);           // the player accepted that addresses are shown
void direct_bridge_accept_warning(void);

// ---- this player's internet address, kept in net/direct/local.txt
int direct_bridge_parse_address(const char *text, uint32_t *addr);   // SPRD_ADDR_*, blanks around it do no harm
int direct_bridge_address(uint32_t *addr);        // SPRD_ADDR_*; SPRD_ADDR_BAD and 0: none was given
int direct_bridge_set_address(uint32_t addr);     // 0 forgets it. 0 when the file could not be written: it holds until the game ends

// ---- the room
enum { DIRECT_IDLE, DIRECT_CONNECTING, DIRECT_WAITING, DIRECT_HOSTING, DIRECT_JOINED };
typedef struct {
    uint64_t player;
    uint64_t since_ns;                    // plat_now_ns when it came
    uint32_t code;                        // six digits, the friend sees the same
} DirectKnock;
typedef struct {
    unsigned room;                        // another number for every try to open or join one, never 0 after the first
    int state;                            // DIRECT_*
    uint32_t code;                        // WAITING: the own code
    uint64_t place[DIRECT_PLACES];        // HOSTING, JOINED: who is where, 0: free. HOSTING: the first is this player
    int players;
    int knocks;
    DirectKnock knock[DIRECT_KNOCKS];     // HOSTING: who waits for an answer, the longest wait first
    unsigned old_invites;                 // HOSTING: how often somebody came with an invitation that no longer counts
    unsigned invites_full, invites_refused;   // HOSTING: go up when the asked invitation is not made
    int invite_uses;                      // HOSTING: how many friends the last asked one is for
    const char *ended;                    // IDLE: why the last room broke off, a fixed English text, or NULL when it was left
} DirectView;
void direct_bridge_view(DirectView *out);
void direct_bridge_tick(void);            // now and then: tells an open room that direct_confirm changed

// For the room the player looked at, DirectView.room: when that is over, nothing is sent, whatever came after it.
enum { DIRECT_INVITE_ASKED, DIRECT_INVITE_NO_ROOM, DIRECT_INVITE_NO_ADDRESS, DIRECT_INVITE_BUSY };
// SPRD_KIND_*. For one friend, or with direct_squad for a whole squad; then the host is asked about each of them.
int direct_bridge_new_invite(unsigned room, int kind);   // ASKED: direct_bridge_take_invite has it soon. BUSY:
                                                         // the last one is still on its way or was not taken
// Takes the invitation and its use count together. Returns its SPRD_KIND_*, or 0 for none. uses may be NULL.
int direct_bridge_take_invite(char out[DIRECT_INVITE_CAP], int *uses);
int direct_bridge_let_in(unsigned room, uint64_t player, int yes);   // answers a knock; 0: not sent, or the question is over
int direct_bridge_remove(unsigned room, uint64_t player);

#ifdef __cplusplus
}
#endif
