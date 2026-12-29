## v0.6.0: multiplayer, DLSS and FSR 3.1

# **Don't forget to follow me on X for news about the next releases: https://x.com/Lyriiiie**

# **Join the Discord for help, bug reports and release announcements: https://discord.gg/6XtgJrQ3RR**


SPR Recomp: a static recompilation of *Splatoon Raiders* (Switch 2) to a native Windows and Linux executable with a Vulkan renderer. It is an experimental fork of DKB Recomp (itself built on TotK Recomp).

## Thank you

- **[VitrelArc](https://github.com/VitrelArc)** wrote the multiplayer (pull request #100).
- **[eliasm4r](https://github.com/eliasm4r)** wrote everything else that is new in 0.6.0 (pull requests #95 to #99) and most of 0.5.0.

## New in 0.6.0

- **Multiplayer for up to four players** (pull request #100, issues #10 and #19) - **experimental**. At the radio in camp, choose *Local Play* or *Online Play*. See [Multiplayer](#multiplayer) below before you start.
- **DLSS and FSR 3.1** (pull request #99) - **experimental**. *Upscaler* (F1 menu, Screen) enlarges the 3D with AMD FSR 3.1 on any graphics card or with NVIDIA DLSS on an RTX card, and changes at once. FSR 1 stays the default. DLSS needs your own `nvngx_dlss.dll` next to `spr-recomp.exe`; no NVIDIA file is included. Tested on an RTX 4070 in the hub only: not in missions, not on AMD, Intel or Linux. Fast characters can show rough edges with FSR 3.1.
- **Gyro angle** (pull request #95) - **experimental**. If you play on a phone or a handheld held up to see its screen, set how far you raise it (F1 menu, Controls).
- **If you use frame generation, set *Presentation* to Mailbox** (F1 menu, Screen). With VSync the made pictures can hold up the game's own: in a test on an RTX 3050 with a 144 Hz screen, the game fell to between 30 and 55 fps with many long stutters. The stutters over 50 ms were gone in Immediate mode, but the game still stayed below 60 fps. Mailbox should avoid the same wait without Immediate's tearing, but was only tried briefly. If the picture is still uneven, turn frame generation off.
- **The F1 menu in seven more languages** (pull request #96): French, German, Spanish, Italian, Brazilian Portuguese, Japanese and Simplified Chinese. Only the French was read by a speaker, so please report mistakes. The new multiplayer texts are in English, Russian and Korean only.
- **The settings file is now `spr.ini`** (pull request #98). Your settings are copied from `dkb.ini` at the first start.
- **Settings in the environment start with `SPR_`** (pull request #97). The old `TOTK_` and `DKB_` names still work.

## Multiplayer

**Only play with people you trust**, whether you host or join. The game reads whatever the other players send, with network code that was made for a console. We know of no way to attack a PC through it, but we cannot rule one out. **Do not use Local Play on public or shared Wi-Fi.**

Nothing opens on the network until you choose Local Play or Online Play at the radio. The game never connects to Nintendo's servers.

| Way to play | At the radio | What you need | Who sees your IP address |
|---|---|---|---|
| **Home network** | Local Play | PCs on the same network. When Windows asks about the firewall, allow private networks only | Devices on your network |
| **Direct connection** | Online Play | The host has a public IPv4 address and forwards one UDP port (28472 by default). Friends need no router setup | The host and the friends see each other's |
| **Steam** (Windows only in this release) | Online Play | Steam running, everyone a direct Steam friend of the host, and Valve's `steam_api64.dll` (see below) | Valve only |
| **Epic** | Online Play | **Not included in this release**: you have to build its helper program yourself | Epic only |

Every player needs the same version of SPR Recomp and of the game. Pick the service in the F1 menu, Network, *Online Play uses*.

**To play over Steam**, each player adds one file from Valve, which this project does not include:

1. Sign in at https://partner.steamgames.com/downloads/list with your Steam account, accept Valve's agreement and download the Steamworks SDK.
2. From the zip, copy `sdk/redistributable_bin/win64/steam_api64.dll` into the `net/steam` folder next to `spr-recomp.exe` (F1 menu, Network, *Open the Steam folder*).
3. Start Steam, then the game. *Steam SDK file* in the Network tab should say *Installed*.

While you play, Steam shows you in *Spacewar*, Valve's example game, because this project has no page of its own on Steam. Valve may stop this at any time. This project is not affiliated with Valve, Epic Games or Nintendo.

**To start a raid:** the host opens the connection first and the friends join it. Then one player presses **Y** at the radio to create a room and the others pick it from the list. Hold **ZR** in the room list to close the connection. The [multiplayer guide](https://github.com/Elie-0066/SPR-Recomp-Project/blob/raiders/docs/multiplayer.md) has every step and the common problems.

**What was tested:** its author played Local Play and direct connections for one raid each with two players on this code, and Steam and direct connections over the internet with earlier versions of it. If something fails, please send `logs/spr.log` of both players, and say which way you played.

**No online play wanted?** Delete the `net` folder next to the game. Local Play is built in, but does nothing until you choose it.

If you have 0.5.0 or 0.5.1, *Update SPR Recomp* (F1 menu, Menu) can get this version; that button is still experimental.

## New in 0.5.1

- **3D below 720p** - **experimental**. *3D resolution* (F1 menu, Screen) has two smaller sizes, Balanced (59 %) and Performance (50 %, 960x540 at 1080p), and Ultra performance (33 %) at 4K. The HUD stays sharp and the change applies at once. For weak graphics cards; it does not help when the processor is the limit. Thanks to [VitrelArc](https://github.com/VitrelArc/SPR-Recomp-Vitrel), who found where the game picks that size. Needs update 65536.
- **720p and 900p output** - **experimental**. Two smaller choices in *Resolution* (after a restart). The HUD gets softer too, so try *3D resolution* first.
- **amiibo outfits**: changed it so you can only unlock amiibo outfits with your own amiibo.
- **Log**: with the fixed game speed on, `logs/spr.log` now says how long the game's own steps take, which helps with reports of slow fights.

## New in 0.5.0

Each entry says whether it is **tested** or **experimental**. Experimental means that the code is in, but the maintainer has no hardware or setup to confirm it, or has not played it for long: please report whether it works for you.

- **Update from the game** - **experimental**. *Update SPR Recomp* (F1 menu, Menu) looks for a new version, downloads its setup, checks it and starts it with your install folder filled in; press Install there. Saves and settings are kept, and your dump must still be where it was. The button is there from 0.5.0 on: from an older version, download this one by hand. The game asks GitHub for the newest version when you first open the menu; turn *Look for updates* off in the same tab if you do not want that. With RecompLauncher, update there.
- **Calibrate gyro** (issue #72) - **experimental**. If the camera slides by itself, keep the controller still, in the hand or on a table, and choose *Calibrate gyro* (F1 menu, Controls). It also takes out the sideways drift, and the result is kept for that controller.
- **No more lost sound with a DualSense on USB** (pull request #84) - **experimental** here: not tried with a real DualSense by the maintainer.
- **Frame generation: 120, 144 or 240 FPS** (pull request #85) - **experimental**, off by default. *Frame rate (frame generation)* (F1 menu, Game) makes pictures between the game's own 60, up to your screen's refresh rate. The motion looks smoother, but the controls answer about one frame later and fast edges can shimmer. In one test on an RTX 3050 the game's own rate fell to about 45 at times; if it does for you, set it back to 60 FPS. Use it with Mailbox, not VSync (see 0.6.0 above). Not tried on AMD, Intel or Linux.
- **Your own amiibo dumps** (issue #67, pull request #90) - **experimental**. Put the `.bin` dumps of your figures in the `amiibo` folder and choose one in the F1 menu, Controls.
- **Frames come out more evenly** (pull request #91), for about 15 ms of latency at 60 fps. `SPR_PRESENT_HOLD=0` is the old way.
- **Less processor work for each draw** (pull requests #92 and #93).
- **The setup** (pull requests #86, #87 and #94): it no longer asks for disk space for game files it keeps, extracts lost ones again, reads a settings file saved in a Windows code page, and leaves the game data whole when it runs while the game is open.
- **The log is now `logs/spr.log`** (pull request #89), not `dkb.log`.

**Not fixed yet:** big fights that drop well below 60 fps when the processor is the limit, the special gauge's fire in ultrawide, the green picture on RX 580 cards (issue #65), the black blocks on an RX 6650 XT (issue #77), AMD crashes (issues #28, #56, #64 and #80) and the flickering foliage on Intel Arc (issue #37).

## If a problem stays or a new one shows: what to send

The AMD and Linux memory fixes of 0.2.7 can be turned off one by one, which tells right away whether one of them is the cause. Start the game from the install folder (with RecompLauncher: the `game` folder inside the launcher's install folder), adding **one** of these at a time:

| Setting | What it does | Default |
|---|---|---|
| `SPR_POOL_LAZY=0` | Makes the GPU copy of the game's memory at once, as in 0.2.6 (Linux memory fix off) | on |
| `SPR_VERTEX_REPACK=0` / `=1` | Turns the vertex copy off, or on where it is off by default (Linux and NVIDIA) | on with AMD's Windows driver only |
| `SPR_BC_COPY_BUFFER=0` | Copies the small compressed pictures as in 0.2.6 (crash fix off) | on |

- Windows (Command Prompt): `set SPR_VERTEX_REPACK=0` then `spr-recomp.exe --boot`
- Windows (PowerShell): `$env:SPR_VERTEX_REPACK="0"; .\spr-recomp.exe --boot`
- Linux / Steam Deck: `SPR_VERTEX_REPACK=0 ./spr-recomp --boot`

Close the window or the terminal between two tries so a setting does not stay on.

**AMD on Linux (Mesa RADV) with streaks or white haze:** the vertex copy is off there, because Mesa may read those vertices correctly. Please try `SPR_VERTEX_REPACK=1` and say whether the streaks go.

**What to look for in `logs/spr.log`** (useful to say in the report, and to check that a fix is on):

- `vk: vertex data with misaligned fetches is repacked: on` - the vertex fix is on. Lines `vk: vertex stream ... repacked to ...` follow when the game draws such vertices (the first zone): if they show and the streaks stay, say so.
- `vk: BC render target level ... goes back through a buffer` - the crash fix was used.
- `vk: imported pools are imported on their first GPU use` - the memory fix is on.
- With `SPR_TRACE=perf`: `mem: shadow at frame ...` (Linux) gives the memory of those GPU copies, and `perf: frame ...` the video memory in use (`vram ... of ... MiB`). Send these for any memory problem or freeze on a handheld.
- After a crash: the lines starting with `vk: device lost: heap` (how full the GPU memory was) and `vk: GPU breadcrumbs` (where the GPU stopped).

**What to send** (in one comment on the issue, or a new issue):

1. **Your hardware**: GPU or handheld model, driver version (Adrenalin on Windows, Mesa on Linux; on SteamOS or Bazzite the system version), Windows version or Linux distribution, and the SPR Recomp version.
2. **A log made with the AMD options**, after playing until the glitch or the crash:
   - Windows (Command Prompt): `set SPR_CRUMB_BIND=1` then `set SPR_TRACE=perf` then `spr-recomp.exe --boot`
   - Windows (PowerShell): `$env:SPR_CRUMB_BIND="1"; $env:SPR_TRACE="perf"; .\spr-recomp.exe --boot`
   - Linux: `SPR_CRUMB_BIND=1 SPR_TRACE=perf ./spr-recomp --boot`

   Attach `logs/spr.log` (drag the file into the comment; do not paste it), and `spr.1.log` if you started the game again since.
3. **A screenshot** of the glitch, and where it shows (title, hub, which zone).
4. **Which of the settings above change it** (same, gone or different, with a screenshot if different). For graphics glitches, `SPR_NAN_GUARD=mark`, `SPR_FEEDBACK_SNAP=0`, `SPR_VEC_INDEX_FIX=0` and `SPR_DEMOTE=0` are still useful to try one at a time.
5. **If you can, a frame dump** of a frame with the glitch on screen: `SPR_DUMP=7200` for a glitch about 2 minutes after starting (the game counts about 60 frames a second). Zip the `dump` folder written next to the game and attach it, or a link to it.

Never attach game files, keys, your dump or anything from the setup's build folder: the log, screenshots and the `dump` folder are all that is needed.

Everything from 0.4.0 (normal game speed below 60 fps, the AMD streak and fog fixes and the crash fixes by [VitrelArc](https://github.com/VitrelArc/SPR-Recomp-Vitrel), the PlayStation button prompts), 0.3.1 (the mission 4 crash fix, the PC button prompts, Switch 2 controllers over Bluetooth, HD rumble), 0.3.0 (3D at full resolution, the mods folder), 0.2.7 (the AMD vertex fix, the Linux memory fix) and 0.2.6 (the GPU picked in the F1 menu kept by name, the gyro bias removed while the controller rests, the `romfs` folder found next to the game, HDR only when Windows has it on) is in this release too.

## Downloads

| File | System | How to start |
|---|---|---|
| `SPR-Setup-<version>-windows.zip` | **Windows** 10 or 11, x86-64 | Unpack into an empty folder and run `SPR-Setup.exe`. |
| `SPR-Setup-<version>-x86_64.AppImage` | **Linux** and **SteamOS**, x86-64, glibc 2.34 or later | `chmod +x SPR-Setup-*.AppImage`, then `./SPR-Setup-*.AppImage`. When the setup is done, start the game from the install folder with `./spr-recomp --boot`. **Experimental**: new in 0.2.0. |

Both hold the same setup, which builds the game on your machine; neither holds game data.

**A release would hold no game data.** You build the game on your own PC from your own dump, given as a `.nup` file or as an ExeFS folder and a complete RomFS folder.

**Game versions: update 65536 is the only tested version.** The base game (1.0.0) and other updates are accepted, but their support is **experimental**: nothing says they build, start or play correctly, and the setup warns when it sees one. Please check a problem on update 65536 before reporting it.

## State

- The title, the opening cutscene, the character creator, the hub and the first gameplay zone render and play at about 60 fps on an RTX 3050, with the player's body drawn.
- The game's neural-network upscaler is stood in for by FSR 1 EASU, or by FSR 3.1 or DLSS if you choose one.
- Resolution (F1 menu, Graphics, after restart): 720p, 900p, 1080p, 1440p or 4K docked; handheld renders 1280x720 up to 1080p and 1920x1080 above. The higher modes are the game's own and have not been played through whole missions yet.
- The settings that act on Bananza patch sets (render scale, real-time frame timing) are hidden in the Raiders menu: the build has no patch sets.

## Requirements

- A GPU with Vulkan 1.3 and a recent driver; tested on NVIDIA only. **AMD support is experimental**: no AMD GPU has been tested by the maintainer, every AMD fix so far is experimental, and reports from AMD owners, working or not, are welcome.
- An x86-64 CPU with AVX2; one with SSE4.2 only works too, more slowly (new in 0.2.4).
- 16 GB of RAM plus a large page file (the process commits about 11 GB), 32 GB is comfortable.
- About 6 GB free for the build, besides the dump, plus 13 GB for the RomFS when the install folder is on another disk than the dump.

On Linux the build needs the same RAM and disk space, and a Vulkan 1.3 driver (Mesa RADV or NVIDIA's). Linux 6.7 or later is faster (write watch).

## Reporting a bug

Open an issue on https://github.com/Elie-0066/SPR-Recomp-Project/issues with the log, your GPU and driver, your system (Windows version, or Linux distribution and kernel), the SPR Recomp version and what you did before it failed. **Never share generated files, keys, builds or game files.**

The log is `logs/spr.log` in the install folder, next to `spr-recomp.exe` (Windows) or `spr-recomp` (Linux); the four runs before it are `spr.1.log` to `spr.4.log`. With RecompLauncher, the install folder is the `game` folder inside the launcher's install folder. The setup's own log is in its work folder, shown at the end of the setup window.

**A more detailed log.** For a slowdown, stutter or low frame rate, start the game with the performance trace on. It adds a line every 60 frames with the frame time, what held the frame back and the GPU time:

- Windows (Command Prompt, in the install folder): `set SPR_TRACE=perf` then `spr-recomp.exe --boot`
- Windows (PowerShell, in the install folder): `$env:SPR_TRACE="perf"; .\spr-recomp.exe --boot`
- Linux (terminal, in the install folder): `SPR_TRACE=perf ./spr-recomp --boot`

**AMD: a log for a crash or a graphics glitch.** Start the game with the GPU breadcrumbs, which name in the log the last shaders the GPU ran before a crash, together with the performance trace:

- Windows (Command Prompt, in the install folder): `set SPR_CRUMB_BIND=1` then `set SPR_TRACE=perf` then `spr-recomp.exe --boot`
- Windows (PowerShell, in the install folder): `$env:SPR_CRUMB_BIND="1"; $env:SPR_TRACE="perf"; .\spr-recomp.exe --boot`
- Linux (terminal, in the install folder): `SPR_CRUMB_BIND=1 SPR_TRACE=perf ./spr-recomp --boot`

The game runs a little slower this way. Play until the crash or the glitch, then attach `logs/spr.log` (and `spr.1.log` if you started it again since) with a screenshot of the glitch, your GPU and driver version.

AMD owners can help test the recorder fence: the recorder thread (which records the GPU commands on a second thread, faster) is off by default on AMD because it crashed at launch in 0.1.8. Start the game the same way with `SPR_VK_RECORDER=1` instead of `SPR_TRACE=perf`, and say in an issue whether it still crashes.

Play until the problem shows, close the game, then attach `logs/spr.log`.
