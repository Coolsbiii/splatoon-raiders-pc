# Splatoon Raiders on Windows PC — quick start

Splatoon Raiders (Switch 2, update 65536) running natively on Windows: the game's ARM64 code lifted to C
and compiled with Clang, NVN 2 answered through Vulkan. This is
[Coolsbiii/splatoon-raiders-pc](https://github.com/Coolsbiii/splatoon-raiders-pc), a fork of
[Elie-0066/SPR-Recomp-Project](https://github.com/Elie-0066/SPR-Recomp-Project) (itself on DKB Recomp and TotK
Recomp); the full upstream guide is [README.md](README.md), the scrubbed-in details
[docs/raiders-plan.md](docs/raiders-plan.md). Licences and credits are untouched: GPL-3.0-or-later,
LICENSE-MIT for TotK Recomp files, THIRD_PARTY_NOTICES.md for everyone else.

**Turn the game's own Motion Controls OFF.** In the game's Options menu (not the F1 menu), set **Motion
Controls** to **Off**. With it ON the right stick only turns left and right; vertical aim is gyro only, so a
mouse or an Xbox pad cannot aim up or down. The full control table is [docs/CONTROLS-PC.md](docs/CONTROLS-PC.md).

## Five steps

1. **Unzip** `raiders-pc-setup-<version>.zip` from the
   [latest release](https://github.com/Coolsbiii/splatoon-raiders-pc/releases/latest) anywhere with space,
   e.g. `C:\RaidersPC-setup`.
2. **Double-click `Setup.bat`** in the unzipped folder. One window opens and does everything by
   itself, with a red/green status row for each stage and one big button:
   - **1. Game files** — if the PC has no Splatoon Raiders files yet, it downloads them (about
     13 GB, from this project's `raiders-dump` release) and unpacks them into `RaidersDump\`.
     If you have your own dump, press **Use my own dump...** instead and pick its folder (`base\`
     and `updates\65536\`, or `exefs\` + `romfs\`, or a `.nup` file).
   - **2. Build the game** — the bundled installer lifts, compiles and prepares the shader
     caches into `.\RaidersPC` (about 15-25 minutes; needs ~6 GB free). Ninja's object count
     drives the bar. If it stops, press **RETRY** and it resumes.
   - **3. Play** — the button turns **PLAY**; it starts `RaidersPC\Play.bat`. You can close the
     window at any time: the work keeps going and `Setup.bat` shows where it is when reopened.
   From PowerShell the same build is
   `powershell -ExecutionPolicy Bypass -File .\Setup-Raiders-PC.ps1 -Dump "<dump folder>"`.
   (`Get-Dump.bat` opens the same window.)
   **Controls & devices...** on the setup window opens a second window: pick what you play with
   (keyboard + mouse, Xbox pad, PlayStation pad, Switch pad), controller motion and Switch 2
   Bluetooth, see every button and stick direction with what it is bound to, and change any key or
   controller button (saved to `RaidersPC\spr.ini`, the same lines the F1 menu writes).
3. **Start the game** with `RaidersPC\Play.bat`.
4. **In the game's own Options**, set **Motion Controls** to **Off** (once; it is saved in your save).
5. **F1** opens the PC menu (Controls, Screen, Game tabs); the controls are [docs/CONTROLS-PC.md](docs/CONTROLS-PC.md).
   The log is `RaidersPC\logs\spr.log`; settings are `RaidersPC\spr.ini`.

The setup appends the PC defaults in [scripts/setup/spr-pc.ini](scripts/setup/spr-pc.ini) to `spr.ini`:
`pad_layout = pc_prompts` (the game's own prompts drawn as keys and mouse buttons), the direct mouse orbit,
a stick dead zone, and the AMD Radeon knobs (recorder thread off, vertex repack, feedback snapshot, cube
block views off, NaN guard, signed zero, `bc_copy_buffer`). Delete a line to go back to the built-in default.

## Keyboard and mouse

`WASD` move, mouse look, left mouse = ZR (fire), right mouse = ZL, `E` = A (confirm), `Space` = B (cancel),
`Shift` = X, `F` = Y, `Q`/`R` = L/R, `1`-`4` d-pad, `Tab` = Plus, `M` = Minus, `C` = right stick click,
`Left Ctrl` = left stick click, arrow keys a second camera source. `Esc` opens the F1 menu and releases the
cursor; click the window to capture it again. The direct mouse orbit needs the update 65536 camera hooks: the
installer matches them on 65536 and warns (`warn.spr_direct_mouse_unavailable`) on another version, where the
generic mouse camera toggle is used instead (F1 > Controls > Direct mouse camera).

## Controllers

Xbox and PlayStation pads work through SDL3 (sign in with either, the first pad is picked up within a second;
`pad_layout = auto` follows the pad's labels). Switch 2 controllers (Pro Controller 2, Joy-Con 2) pair over
Bluetooth with `switch2 = 1` in `spr.ini` (hold Sync while the game runs). A controller **with** a gyro aims up
and down with Motion Controls **On** (leave the pad still a moment at start, or use F1 > Controls > Calibrate
gyro); a controller **without** a gyro (Xbox, or an Xbox-mode pad) aims up and down only with Motion Controls
**Off** — the bold line at the top. Details and the USB/Zadig note are in [docs/CONTROLS-PC.md](docs/CONTROLS-PC.md).

## What is verified, and what is still open

One dry line each:

- **Verified in CI on every push** (GitHub Windows runner, no GPU: Mesa lavapipe as the Vulkan 1.3 device):
  update 65536 ExeFS SHA-256 checked against `tools/data/expected-raiders.json`, installer build with the
  repository's MSVC/Clang toolchain, and the scripted play test in `scripts/playtest/` with the shots and
  `report.txt` on the `raiders-playtest` release — see the run's artifacts for the latest state.
- **Not yet run on an RX 7900 GRE**: the AMD knobs shipped are the documented defaults for RDNA 3 from
  upstream reports on other cards; a log from your card (`RaidersPC\logs\spr.log`) is what settles them.
- **Gamepad gyro, Switch 2 Bluetooth pairing, HD rumble**: the runtime's code paths are upstream's, the CI
  proves input through a virtual pad only; the two-minute physical checks are in
  [docs/CONTROLS-PC.md](docs/CONTROLS-PC.md).
- **Frame rate below 60**: `raiders_tick = auto` in `spr.ini` keeps the game's speed when frames dip
  (experimental, restart needed).
