// The question of LAN Play over Steam (lan_steam_bridge.c), for the menu. Any thread; no call blocks.
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// steam_lobby = ask: Online Play waits while the menu asks the player to host or to join a friend (net_page.cpp).
enum { STEAM_ASK_NONE, STEAM_ASK_WAITING, STEAM_ASK_HOST, STEAM_ASK_JOIN, STEAM_ASK_BACK };
int steam_bridge_asking(void);          // 1 while an answer is waited for
void steam_bridge_answer(int answer);   // HOST, JOIN or BACK; ignored when nobody waits

#ifdef __cplusplus
}
#endif
