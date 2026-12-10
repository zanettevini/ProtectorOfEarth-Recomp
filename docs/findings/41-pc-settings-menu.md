# 41. The PC Settings menu and the game's pause state

> **Superseded** by [44](44-pc-settings-in-the-pause-menu.md): the menu
> drawn over the game with Dear ImGui (s.3), its F1/Back keys and the
> input block were removed; the options are now a screen of the game
> itself, opened from a real item of the pause menu. The pause state
> (s.2), the options list (s.4) and the saving still hold.

## 1. What was asked

The port's options (resolution, vertical sync, vibration, ...) are
environment variables and lines of `ben10_poe.ini` (findings/38, 40). The
maintainer asked for a "PC Settings" entry in the game's pause menu that
lists the options added by the port and changes them during the game.

Two parts:

- an item in the game's own pause menu: needs the game's menu scripts,
  studied in [42](42-strat-scripts-pause-menu.md), not done yet;
- the settings screen itself, drawn by the port over the game: done here.
  Until the game's menu has the item, it opens with F1, or with the
  gamepad's Back button while the game is paused.

## 2. The game's pause state

Needed to offer the menu (and its hint) only while the game is paused.

How it was found:

1. New tool: `BEN10_RAM_DUMP=<folder>` (`src/diagnostics/ram_dump.cpp`):
   while the game runs, creating `<folder>/request` writes the 32 MB of EE
   RAM to `<folder>/ram_<n>.bin`.
2. Seven copies in the first level: two playing, three paused (cursor on
   the first item, then the second), two playing again.
3. New tool: `tools/analyzer/ram_diff.py` lists the words that hold one
   value in every copy of a group and another in every copy of the other.
   Playing vs paused: 32 words. Most are frame data (the text draw list's
   count at `0x00255420`, which is 0 without text) or a collision object.
4. The word at `0x00266CE4`, 0 playing and 1 paused, is the game object
   (`0x00266C70`) + 0x74. The only code that writes it is the script
   function `ass_PauseTextures` (`0x00170A20`): it stores (argument != 0).
   The pause script calls it with 1 when the menu opens and 0 when it
   closes ([42](42-strat-scripts-pause-menu.md) s.4 lists those calls).

Wrong turn: the word at `0x0026EE90` (3 playing, 1 paused) looked like a
mode, but it is the first field of the collision world object that
`FUN_0011EC20` registers objects into; it is not a pause state.

## 3. The menu (src/host/pc_settings.cpp)

- Drawn by the window's Vulkan presenter in the swapchain's render pass,
  after the game's picture: Dear ImGui (MIT, fetched at v1.92.9) for the
  layout and input, drawn with Granite by the port's own code (two small
  shaders, `src/host/shaders/overlay.*`; font atlas from ImGui's texture
  requests).
- Input: an SDL event watch queues the window's events; the host still
  gets them all. While the menu is open the game's controllers read as
  released (`settings::setGameInputBlocked`, checked by
  `src/input/players.cpp`). After the menu closes they stay released until
  every key and button is let go, so the key that closed the menu never
  reaches the game.
- Opens with F1, or the gamepad's Back while paused. Closes with Esc, Back,
  B (when no list is open) or the Close button. While paused and closed, a
  line at the bottom of the screen shows how to open it.
- Keyboard, gamepad (Dear ImGui's navigation) and mouse.
- `BEN10_PC_SETTINGS=0`: no menu. `BEN10_TRACE_PC_SETTINGS=1`: logs the
  pause state's changes.

## 4. The options and what changes at once

The list is `src/settings/live_settings.cpp`: each option's name in
`ben10_poe.ini`, its variable, label, choices and default. A part of the
port that can take a new value while the game runs registers an
"applier"; the menu marks the others with `*` (from the next start).

| Option | While the game runs |
|---|---|
| Fullscreen | yes (the same as F11) |
| Vertical sync | yes (Granite's present mode; the swapchain is recreated) |
| Picture scaling (automatic, sharp, smooth) | yes |
| Widescreen 16:9 | next start |
| 60 frames per second | off and on again when it was on at start; from off, next start (the VIF1 delivery limit and the VBlank slack are chosen at start, findings/35) |
| Renderer | next start |
| Resolution (a multiple, or "Screen": the picture's size on screen, findings/43), anti-aliasing, sharper textures (native renderer) | yes (the renderer's scale switch, as `BEN10_NATIVE_SCALE_FROM`; surfaces start again from GS memory) |
| No anti-flicker blur, full colour | next start |
| Vibration | yes (turned off: the motors stop at once) |
| Second player | next start |
| Player 1's / 2's gamepad | yes |

Closing the menu writes what changed to `ben10_poe.ini`: an existing line
for the option (or, in the default file, the commented one) is replaced,
other lines stay as they were, and the previous file is kept as
`ben10_poe.ini.bak`. A variable set by the environment (a `.bat` file)
still wins at the next start; the menu says so next to such an option.

The option list is a library of its own (`ben10_settings`) because the
game and the presenter (`ben10_native`) both use it. Appliers are
registered from other files' static constructors, so the list's own
containers are created on first use. A first version made the on/off
choices namespace-scope objects: the file loader's static constructor
copied them before they existed, and the on/off options were left out of
the menu.

## 5. Tests (Linux, Xvfb, lavapipe)

- The menu opens over the title screen with F1, at the window's size, and
  navigates with the arrow keys and Enter. A change was written to the
  build folder's `ben10_poe.ini` (one line added below the commented one,
  `.bak` kept, removed after the test). Esc closes it and the game's keys
  work again.
- The pause flag: the RAM comparison above (playing, paused, playing).

Not tested: the hint and the Back button in the pause menu during a level
(the scripted run did not reach the level in time; see the log of the
next run), live resolution and vertical sync changes on a real GPU,
gamepad navigation, Windows.

## 6. Open

- The item in the game's own pause menu ([42](42-strat-scripts-pause-menu.md)).
- More options could become live (widescreen, the native renderer's other
  settings) once their parts can switch while running.
