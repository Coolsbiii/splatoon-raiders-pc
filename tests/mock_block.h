// A switch of the stand-in helpers (mock_steam_bridge.c, mock_direct_bridge.c): no packet passes between the players for
// some seconds, while the room and its places stay. It shows whether the game's own room outlives a broken line.
//
// SPR_TEST_BLOCK names a file. Writing a number from 1 to 60 into it starts a break of that many seconds; the helper then
// deletes the file, so the next number starts the next one. One of the players having it is enough: nothing leaves or
// reaches that player.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

// 1 while a break lasts. now_ms: any monotonic clock.
static int mock_blocked(uint64_t now_ms) {
    static uint64_t until, next;
    if (now_ms < until) return 1;
    const char *path = getenv("SPR_TEST_BLOCK");
    if (!path || !*path || now_ms < next) return 0;
    next = now_ms + 100;
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    unsigned s = 0;
    int ok = fscanf(f, "%u", &s) == 1 && s >= 1 && s <= 60;
    fclose(f);
    if (!ok || remove(path)) return 0;   // still being written, or it cannot be deleted and would never end
    until = now_ms + 1000u * s;
    return 1;
}
