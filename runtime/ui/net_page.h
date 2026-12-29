// Multiplayer settings and optional network framework installer (runtime/ui/net_page.cpp).
// Returns true while the confirmation popup consumes menu navigation.
#pragma once

bool net_tab(float scale, bool pad_held = false);

// Online Play waits for a room choice or the host's answer to a knock. Drawn in place of the menu. False: answered.
bool net_asking(void);
// pad_held includes a direction or button already down when the menu opened, which ImGui never saw pressed.
bool net_ask_draw(float scale, bool pad_held);
bool net_ask_back(void);   // true when the press came too soon and the question stays open
// Every frame, also with the menu closed: shows and copies the room code or invitation when a room opens, and says who
// comes, goes or knocks.
void net_code_tick(void);
bool net_knocking(void);   // a player waits for this host's answer, which the Network tab takes
