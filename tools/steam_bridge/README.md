# SPR Steam Bridge (Standalone Optional Helper)

An optional, standalone Steamworks helper process for SPR Recomp's `net_transport = steam` backend.

- **Process separation:** `spr-recomp` never links or bundles Steamworks SDK headers or binaries. The game starts this helper only when the user explicitly selects `net_transport = steam` (with the helper placed in `net/steam/` beside `spr-recomp` or named by the environment variable `TOTK_STEAM_BRIDGE`, never by the settings file), and speaks the MIT-licensed binary IPC protocol in `runtime/platform/steam_bridge_proto.h` over stdin/stdout pipes.
- **Not built automatically:** `tools/build_game.py` does not build, download, or install this helper. `tools/make_release.py --net <folder>` ships a helper built beforehand and `steam_appid.txt`, but never Valve's library: the player puts `steam_api64.dll` into `net/steam/` (`player_guide.txt`, in that folder as `READ ME.txt`).

Online Play asks whether to host for friends or join one by default (`steam_lobby = ask`). Join searches and accepts
invitations for 45 seconds. The host must be a direct Steam friend of each guest. Automatic (`auto`) still searches
for 12 seconds before hosting. The Network tab also offers fixed choices (`friends`, `invite` and `join`).

## Requirements

- A Steamworks SDK obtained by the developer under Valve's license terms (never commit SDK headers, libraries, redistributables, or credentials).
- A signed-in Steam client and a local `steam_appid.txt` (e.g. `480` for local testing) placed beside the compiled `spr-steam-bridge` executable.
- A C++17 compiler: MSVC on Windows (the interface of `steam_api64.dll` is C++ with MSVC's calling rules, and a MinGW build of the helper crashes in `steamclient64.dll`), `clang++` or `g++` on Linux.

## Building Manually (Example)

Windows (helper script, finds MSVC, links the C++ runtime statically, checks DLL imports, installs `net/steam/`, and builds a portable zip kit for a second PC):
```powershell
.\tools\steam_bridge\build_steam_bridge.ps1 `
    -SdkPath <path-to-steamworks-sdk> `
    -InstallTo .\build\raiders `
    -OutZip ..\..\releases\SPR-Steam-Bridge-Kit.zip
```

Linux / SteamOS:
```sh
clang++ -std=c++17 -O2 -Wall -Wextra -pthread -I runtime/platform -I <steamworks-sdk>/public \
    tools/steam_bridge/spr_steam_bridge.cpp -L <steamworks-sdk>/redistributable_bin/linux64 -lsteam_api \
    -Wl,-rpath,'$ORIGIN' -o spr-steam-bridge
```

## Installing Beside `spr-recomp`

Place these three files in `net/steam/` beside `spr-recomp.exe` (or open that folder from the F1 menu's **Network** tab):

- `spr-steam-bridge.exe` (or `spr-steam-bridge` on Linux with `chmod +x`)
- `steam_api64.dll` (or `libsteam_api.so` on Linux)
- `steam_appid.txt` (e.g. `480` for Spacewar test AppID)

Once all three files are present in `net/steam/`, the **Network** tab shows **Installed** and unlocks **Steam Networking** — so the whole game folder can be copied to another PC as-is.

## Security & Privacy Behavior

- **Relay-only SDR:** Sets `k_ESteamNetworkingConfig_P2P_Transport_ICE_Enable = 0` and verifies readback before creating or accepting any session. Fails with `SPRB_ERR_NO_RELAY` rather than falling back to direct peer IPs.
- **Secure lobbies:** Supports only 4-player friends-only (`k_ELobbyTypeFriendsOnly`) and invite-only (`k_ELobbyTypePrivate`) lobbies. The lobby owner admits only direct Steam friends (`k_EFriendRelationshipFriend`) into the authoritative `spr_slots` epoch map.
- **Search for a friend's room:** Many programs share AppID 480. The helper reads a lobby's data without joining and only enters one with this game's `spr_mode` and `spr_slots`, a free place and an owner who is a direct friend. A room that does not let the player in within 4 seconds is left again and retried after 5. It tells the game only numbers (friends in a 480 program, in a lobby, in a room of this game), for the log.
- **The game's own packets:** The helper and the router decide who may send; what an admitted player sends goes to the game's original network code, which is not sandboxed. Only play with people you trust.
- **Clean stdout framing:** Duplicates stdin/stdout to private non-inheritable descriptors and redirects standard `stdout`/`stdin` to the null device before `SteamAPI_Init()` so library prints cannot corrupt binary IPC frames.
- **No PII in logs:** Diagnostics map to fixed `SPRB_ERR_*` codes; SteamIDs, persona names, lobby IDs, and invitation links are never logged.

- **License:** `spr_steam_bridge.cpp` and `runtime/platform/steam_bridge_proto.h` are MIT-licensed so this standalone helper stays cleanly separated from `spr-recomp`'s GPL-3.0-or-later executable.
- **Known Steam lobby limit:** In Steam lobbies, another friend may invite a non-friend who occupies one of the four Steam lobby seats and can read the `spr_slots` lobby metadata, even though the lobby owner refuses to assign them a slot or accept networking sessions from them.

## Live Validation Notes

- Steam's overlay normally attaches to a rendering window (`ActivateGameOverlayInviteDialog`); if a headless helper cannot open the overlay, friends can still invite/join directly from the Steam Friends list while the helper is running.
