<!-- SPDX-License-Identifier: MIT -->
# SPR EOS Bridge (Standalone Optional Helper)

An optional, standalone Epic Online Services (EOS) P2P helper process for SPR Recomp's `net_transport = eos` backend.

- **Process separation:** `spr-recomp` never links or bundles proprietary EOS SDK headers, binaries, or credentials. The game launches `spr-eos-bridge` only when the user explicitly selects `net_transport = eos` (with files in `net/eos/` beside `spr-recomp` or overridden via the environment variable `TOTK_EOS_BRIDGE`, never by the settings file), and speaks the shared MIT binary IPC protocol in `runtime/platform/steam_bridge_proto.h` over stdin/stdout pipes.
- **Not built automatically:** `tools/build_game.py` never builds or downloads this helper. `tools/make_release.py --net <folder>` ships a helper built beforehand, but never an `eos_config.ini` (every group registers its own Epic product) and never Epic's library: the player gets that with one press on **Epic SDK** in the F1 menu's **Network** tab (`runtime/net_install.c` pins its address, size and SHA-256).

## Requirements

- An Epic Online Services C SDK obtained from the Epic Games Developer Portal under Epic's SDK terms (never commit SDK headers, libraries, DLLs, or credentials).
- An EOS Product / Sandbox / Deployment with a Client Policy permitting **Device ID** (`Connect`), **Lobby**, and **P2P** (no Epic Account sign-in is required).
- A local `eos_config.ini` (see `eos_config.example.ini`) placed in `net/eos/` beside `spr-eos-bridge`.
- A C++17 compiler (MSYS2 UCRT64 `clang++`, MSVC, or Linux `clang++`/`g++`).

## Building Manually

Windows (recommended helper script: links the C++ runtime statically, verifies zero MSYS2 DLL imports via `objdump`, installs into `net/eos/`, and optionally builds a credential-free portable zip kit):

```powershell
.\tools\eos_bridge\build_eos_bridge.ps1 `
    -SdkPath <path-to-eos-sdk> `
    -ConfigPath <path-to-eos_config.ini> `
    -InstallTo .\build\raiders `
    -OutZip ..\..\releases\SPR-EOS-Bridge-Kit.zip
```

Linux / SteamOS:

```sh
clang++ -std=c++17 -O2 -Wall -Wextra -pthread -I runtime/platform -I <eos-sdk>/SDK/Include \
    tools/eos_bridge/spr_eos_bridge.cpp -L <eos-sdk>/SDK/Bin -lEOSSDK-Linux-Shipping \
    -Wl,-rpath,'$ORIGIN' -o spr-eos-bridge
```

## Installing Beside `spr-recomp`

Place these three files in `net/eos/` beside `spr-recomp.exe` (or open that folder from **F1 → Network**):

- `spr-eos-bridge.exe` (or `spr-eos-bridge` on Linux with `chmod +x`)
- `EOSSDK-Win64-Shipping.dll` (or `libEOSSDK-Linux-Shipping.so` on Linux)
- `eos_config.ini` (populated from `eos_config.example.ini`)

## Playing with Room Codes

1. Choose **Online Play** at the radio in camp. With `eos_lobby = ask` (the default) the game asks whether to host or to join. Which service Online Play uses is set in **F1 → Network**.
2. **Host:** the 12-character room code (`XXXX-XXXX-XXXX`) is shown and copied to the clipboard. **F1 → Network** copies it again.
3. **Joiner:** copy the full code with both dashes before choosing **Join with a code**, then check it and press
   **Join**. You can also paste the code, type it, or pick the characters with the controller.
4. `eos_lobby = host` and `join` skip the question; `join` takes the code pasted in **F1 → Network**.
5. Hold ZR in the game's room list to end it and choose again.
6. Room codes stay in memory only — they are never saved to `totk.ini`, logged, or included in system info.

## Security & Privacy Behavior

- **Relay-only P2P:** Forces `EOS_RC_ForceRelays` and verifies readback via `EOS_P2P_GetRelayControl` at login, before accepting incoming peer connections, and on every 2-second health tick. Fails with `SPRB_ERR_NO_RELAY` rather than exposing peer IP addresses.
- **Hardened room-code derivation & mutual proof:** Derives separate search and proof keys from the 60-bit room code via PBKDF2-HMAC-SHA256 (600,000 iterations, salted with the group's deployment ID) to resist offline brute-forcing of the public `spr_code` search digest. The host publishes a keyed owner proof (`spr_owner`) that joiners verify before joining (blocking spoofed lobbies), and joiners publish a keyed member proof (`spr_proof`) bound to the lobby ID and authenticated ProductUserId before receiving a slot. Members without a valid proof are kicked after 6 seconds and cannot come back to that room. `spr_slots` and `spr_proof` are public attributes: the SDK's own texts disagree on whether members see private ones, and neither holds the code.
- **Persistent Device ID identity:** EOS Connect Device ID creates a persistent pseudonymous ProductUserId for the local PC that other members of lobbies you join can see through EOS. It is never logged or linked to an Epic Account.
- **Known lobby limit:** Another client of the same EOS deployment who discovers an advertised lobby could temporarily occupy an un-admitted EOS lobby seat for up to 6 seconds before being kicked, though they receive no slot in `spr_slots` and all P2P connections from them are refused.
- **Packet fragmentation:** Automatically fragments and reassembles up to 4,108-byte router messages into <= 1,024-byte EOS P2P payloads with per-peer fragment rate limiting (1,500/s, burst 480), bounded per-peer reassembly (8 slots, 250 ms expiry), and message rate limiting (300/s, burst 96).
- **The game's own packets:** The helper and the router decide who may send; what an admitted player sends goes to the game's original network code, which is not sandboxed. Only play with people you trust.
- **License:** `spr_eos_bridge.cpp`, `build_eos_bridge.ps1`, and `runtime/platform/steam_bridge_proto.h` are MIT-licensed so this helper stays cleanly separated from `spr-recomp`'s GPL-3.0-or-later executable. Confirm Epic's EOS SDK redistribution terms before sharing `EOSSDK-Win64-Shipping.dll`.
