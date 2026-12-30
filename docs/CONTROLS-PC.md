# Keyboard + mouse and controller controls — Splatoon Raiders PC

**Turn the game's own Motion Controls OFF first.** In Splatoon Raiders' in-game Options menu (not the F1 menu),
set **Motion Controls** to **Off**. With it ON, the right stick only turns left and right — vertical aim is gyro
only — so a mouse or a pad without a gyro cannot aim up or down at all. The F1 menu's `motion = 0` only stops
the host sending gyro data; the game keeps its own option.

The install's settings file is `spr.ini`, next to `spr-recomp.exe` in the install folder. `Setup-Raiders-PC.ps1`
appends the `[pc]` defaults from `spr-pc.ini` to it (keyboard prompts, mouse orbit, dead zone, AMD knobs).

## Keyboard and mouse

Keys work while the game window is in front; `Esc` opens the F1 menu and releases the mouse cursor, and a click
in the game window captures it again.

| Switch input | Key / mouse | Gamepad (by position) |
|---|---|---|
| Left stick | `W` `A` `S` `D` | left stick |
| Right stick (camera) | mouse | right stick |
| A | `E` | east (Xbox B, PS circle) |
| B | `Space` | south (Xbox A, PS cross) |
| X | `Left Shift` | north (Xbox Y, PS triangle) |
| Y | `F` | west (Xbox X, PS square) |
| ZL | right mouse button, `Z` | left trigger |
| ZR | left mouse button, `X` | right trigger |
| L / R | `Q` / `R` | left / right shoulder |
| Plus / Minus | `Tab` / `M` | start / back |
| D-pad left/up/right/down | `1` `2` `3` `4` | d-pad |
| Left stick click | `Left Ctrl` | left stick click |
| Right stick click | `C` | right stick click |
| — | arrow keys are a second camera source | — |

Window keys (never sent to the game): `F1` or `Esc` settings menu, `F10` performance overlay, `F11`
windowed/fullscreen. In the F1 menu the arrow keys or left stick move, `Enter` or `A` selects, `Q`/`E` (or `L`/`R`)
switch tabs, `Esc` or `B` goes back.

**Prompts as keycaps.** `pad_layout = pc_prompts` makes the game draw the keys and mouse buttons above (the
game's own pictogram font and key-guide textures, rewritten by `tools/raiders_pc_prompts.py`, which the
installer runs). They apply at the next start; a binding changed later is redrawn in the background for the next
start. Without the `romfs-patches-pc` folder the F1 menu says the prompts are missing and the Switch letters stay.

**Mouse camera.** Raiders uses its direct orbit (`runtime/raiders_mouse.c`): raw mouse counts turn the camera,
`0.064 * mouse_sens` degrees a count, no smoothing or acceleration; the game's camera collision and limits still
apply. F1 > Controls shows **Invert mouse Y** and **Mouse sensitivity** when the orbit is active. The direct
orbit needs the update 65536 camera hooks; the installer's Lift step matches them and logs
`warn.spr_direct_mouse_unavailable` when a build has no hooks — then the generic mouse camera is used and the
**Direct mouse camera** toggle is shown on Raiders so it can be turned on. `mouse_sens = 0` turns the mouse
camera off and releases the cursor.

**Dead zone.** `stick_deadzone = 8` percent hides a resting stick's drift; raise it if a pad walks by itself.
`camera_sens_x` / `camera_sens_y` scale stick and mouse turn speed per axis.

## Controllers

- **Xbox and PlayStation pads**: SDL3, the first pad is picked up within a second (plug in or connect after
  start). `pad_layout = auto` follows the pad's labels: PS cross is A, Xbox A is B; `xbox` / `ps_prompts` force
  the Xbox / PlayStation button prompts (PS prompts drawn by the installer too: `romfs-patches-ps`).
  `xbox_prompts` swaps the game's A/B and X/Y prompt letters for a pad played by Nintendo positions.
- **Switch 2 controllers (Pro Controller 2, Joy-Con 2) over Bluetooth**: `switch2 = 1` in `spr.ini` (F1 >
  Controls, applied at the next start); hold the controller's Sync button until the lights sweep while the game
  runs. Buttons, sticks with calibration, gyro, player lights and HD rumble work. One Joy-Con alone is held
  sideways; a left and a right together are one controller. Do not pair it in Windows' Bluetooth settings.
- **Switch 2 controllers over USB**: SDL 3.4 with libusb: the controller's **Interface 1** on WinUSB once with
  Zadig (never Interface 0), and `libusb-1.0.dll` beside `spr-recomp.exe`. The setup package's SDL3 is not built
  with libusb, so the Bluetooth path above is the one that needs no extra files.
- **Gyro aiming** (any pad with a gyro): leave the game's Motion Controls ON for it, and keep the pad still a
  moment at start: the host learns the gyro's bias while it rests (`motion: gyro bias ... learnt`) and F1 >
  Controls has **Calibrate gyro** (hold still for 3 s; *It moved: try again* if it turned). The bias is saved
  in `spr.ini` as `gyro_bias` for that pad. **Gyro angle** (`motion_tilt`) suits a pad held tilted.
- **A pad without a gyro** (Xbox, or an Xbox-mode multi-mode pad) aims up and down only with the game's Motion
  Controls **Off** — the right stick then drives both axes.

## F1 Controls tab — what each row does

Every row is wired and works with a keyboard:

1. **Button layout** (`pad_layout`): auto, Nintendo, Xbox, Xbox prompts, PC prompts (keyboard and mouse),
   PlayStation prompts. Prompts apply at the next start; the row says *prompts change after restart* or which
   prompts are in use.
2. **Motion controls** (`motion`), **Gyro angle** (`motion_tilt`) and **Calibrate gyro** (shown while motion is
   on): see above.
3. **Rumble strength / curve / triggers** and **Adaptive triggers** (DualSense).
4. **Amiibo** (Raiders): a `.bin` dump from your own amiibo, never written.
5. **Switch 2 controllers (Bluetooth)** (`switch2`, next start), **Stick dead zone**, **Camera horizontal /
   vertical sensitivity**, **Invert mouse Y** and **Mouse sensitivity** (when the direct orbit is active).
6. **Key bindings** — one row per Switch button and per stick direction, three cells: key 1, key 2, pad button.
   Select a cell and press `Enter` or `A`; the press is captured from the device itself (the menu's own keys
   bind too), `Esc` or 5 s cancels, `Delete` / `Backspace` / `X` clears. A key another action has moves to the
   new one; a pad button swaps with the one it replaces. **Reset all buttons** puts every binding back.
   Changes apply at once and are saved to `spr.ini` as `bind_<BUTTON> = key:<name>, pad:<name>` lines.
   F1, F8, F10, F11 and Esc cannot be bound.
7. **Advanced tab**: every setting back to its default (confirmation modal), sysinfo copy, and the diagnostics.

Binding lines can also be typed into `spr.ini`, e.g. `bind_ZR = pad:zr, key:mouse_l, key:X`. Pad names are
physical (`south east west north l r zl zr start back lstick rstick dpad_left dpad_up dpad_right dpad_down
lpaddle1 rpaddle1 lpaddle2 rpaddle2`); key names are the `spr.ini.example` list.

## What the CI play test covers, and what needs a pad in hand

- Covered on every push (`raiders-ci.yml`): boot to the first mission with keyboard and mouse scripted input
  (A, sticks, ZR, RSTICK aim), the title/route screenshots, the report, and a virtual gamepad
  (`TOTK_TEST_PAD`) whose presses and stick are recorded reaching the game (`pad-record.txt`).
- Needs the physical pad (two minutes on your PC): Switch 2 Bluetooth pairing, HD rumble, gyro bias learn and
  Calibrate gyro, Xbox/PS layout labels.
