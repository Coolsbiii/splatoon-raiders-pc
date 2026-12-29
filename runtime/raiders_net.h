// What the multiplayer hooks of Splatoon Raiders (raiders_net.c) know, for the menu. Any thread.
#pragma once

#ifdef __cplusplus
extern "C" {
#endif

// 1 from the start of a raid until the radio in the camp is used again: longer than the raid, never shorter. For what must
// not take the controller away in the middle of one.
int raiders_net_in_raid(void);

#ifdef __cplusplus
}
#endif
