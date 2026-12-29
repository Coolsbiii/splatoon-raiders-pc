// Read-only network overrides shared by the network layer and the F1 menu.
// Kept out of cfg.c's editable metas[] so Reset All never wipes custom paths or adapter overrides.
#pragma once
#include <stddef.h>

#include "cfg.h"
#include "direct/direct_invite.h"

// Direct settings can contain private text even under a familiar name. Copy only values the menu can produce.
static inline const char *net_direct_report(const char *key, const char *value) {
    if (!strcmp(key, "DIRECT_LOBBY"))
        return !strcmp(value, "ask") || !strcmp(value, "host") || !strcmp(value, "join") ? value : "(invalid)";
    if (!strcmp(key, "DIRECT_CONFIRM") || !strcmp(key, "DIRECT_POPUP") || !strcmp(key, "DIRECT_SQUAD"))
        return !strcmp(value, "0") || !strcmp(value, "1") ? value : "(invalid)";
    if (!strcmp(key, "DIRECT_PORT")) {
        uint32_t port = 0;
        for (int i = 0; value[i]; i++) {
            if (i >= 5 || value[i] < '0' || value[i] > '9') return "(invalid)";
            port = port * 10 + (unsigned)(value[i] - '0');
        }
        return sprd_port_ok(port) ? value : "(invalid)";
    }
    return "(set)";
}

// Known values only for the online room/transport settings, so a room code or lobby ID pasted there stays out of reports.
static inline const char *net_online_report(const char *key, const char *value) {
    if (!strcmp(key, "NET_TRANSPORT"))
        return !strcmp(value, "lan") || !strcmp(value, "steam") || !strcmp(value, "eos") || !strcmp(value, "direct")
                   ? value : "(invalid)";
    if (!strcmp(key, "STEAM_LOBBY"))
        return !strcmp(value, "ask") || !strcmp(value, "auto") || !strcmp(value, "friends") ||
                       !strcmp(value, "invite") || !strcmp(value, "join")
                   ? value : "(invalid)";
    if (!strcmp(key, "EOS_LOBBY"))
        return !strcmp(value, "ask") || !strcmp(value, "host") || !strcmp(value, "join") ? value : "(invalid)";
    return NULL;
}

static inline const char *net_lan_addr(void) {
    const char *s = cfg_get("TOTK_LAN_ADDR");
    return s && *s ? s : NULL;
}

// The program a transport starts instead of the one in net/. From the environment only: a settings file travels between
// players, and a line in it must not name a program to run.
static inline const char *net_bridge_override(void) {
    const char *s = cfg_env("TOTK_STEAM_BRIDGE");
    return s && *s ? s : NULL;
}

static inline const char *net_eos_bridge_override(void) {
    const char *s = cfg_env("TOTK_EOS_BRIDGE");
    return s && *s ? s : NULL;
}

static inline const char *net_direct_bridge_override(void) {
    const char *s = cfg_env("TOTK_DIRECT_BRIDGE");
    return s && *s ? s : NULL;
}
