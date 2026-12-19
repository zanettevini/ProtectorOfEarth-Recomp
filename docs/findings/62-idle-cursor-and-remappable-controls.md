# 62. The idle mouse cursor and remappable controls

Two requests of the maintainer (2026-12-19): the mouse cursor should not
stay over the game's picture, and a player should be able to choose the
keys and gamepad buttons.

## 1. The cursor hides when the mouse is idle

What was seen: the window showed the system's cursor in the middle of the
picture for the whole session; the game is played with the keyboard or a
gamepad.

What it is: the window and its events belong to the SDL3 host
(`ps2_host_sdl3.cpp`, patch 0106). Its event pump (`ps2HostPumpEvents`)
runs on the window thread, where SDL's cursor functions belong.

What was changed:

- Patch 0119: `ps2HostSetCursorHideDelay(ms)` (any thread) stores a
  delay; the pump notes the time of each mouse motion, click or wheel
  event, calls `SDL_HideCursor` once the delay has passed without one, and
  `SDL_ShowCursor` at the next. SDL hides the cursor only while it is over
  the window. 0, the host's default, never hides it.
- `src/input/cursor_hide.cpp`: a game override (at the ELF's load) gives
  the host `BEN10_CURSOR_HIDE_MS`, 3000 by default; `cursor_hide` in
  `ben10_poe.ini`, and "Hide Mouse" (On = 3000, Off = 0) in PC Settings'
  Controls section, which changes it while the game runs (an applier).

## 2. Remappable keys and gamepad buttons

What was seen: the mapping was fixed in `src/input/players.cpp`
(PS2Recomp's, patches 0011 and 0017): arrows, WASD, X/C/Z/V, Q/E,
Shift, Enter, Tab; on a gamepad SDL's Xbox layout.

What it is:

- The keyboard went through raylib's key numbers
  (`IsKeyDown(KEY_...)`), which the SDL3 host turned into scancodes for a
  short list only (letters, digits, a few named keys). Any other key
  (F, Page Up, a numpad key past 1) could not be read.
- The gamepad goes through raylib's button numbers
  (`IsGamepadButtonDown(gamepad, GAMEPAD_BUTTON_...)`), which cover every
  SDL gamepad button the game can use; the triggers count past 10%.

What was changed:

- Patch 0119: `KEY_SCANCODE_BASE + scancode` is a key number for
  `IsKeyDown`/`IsKeyPressed`, and `ps2HostKeyFromName` turns SDL's
  scancode name ("Space", "Left Shift", "Keypad 0") into one.
- `src/input/controls.h`: the 24 inputs (16 buttons, 4 directions of each
  stick), each with `key_<id>`/`BEN10_KEY_<ID>` and `pad_<id>`/
  `BEN10_PAD_<ID>` and the old mapping as its default. A value is a
  comma-separated list of SDL scancode names or SDL gamepad names
  (`a`, `b`, `x`, `y`, `dpup` ..., `leftshoulder`, `lefttrigger`,
  `back`, `start`, `leftstick` ...); `none` binds nothing. The header has
  no dependencies: the launcher includes it too.
- `src/input/players.cpp` reads the bindings once and builds the pad
  frame from them: the keyboard for player 1, the gamepad bindings for
  every player's gamepad. A stick direction's key or button gives full
  tilt over the analog stick, as WASD did; both directions of an axis at
  once leave the stick as it is, as before. A gamepad's analog sticks stay
  its sticks. An unknown name is left out, with a `[controls]` line in the
  log.
- `live_settings.cpp`: the 48 names are settings (file only, not in the
  PC Settings menu), so `key_cross = J` works in `ben10_poe.ini` and the
  in-game menu keeps those lines when it saves.
- The launcher's Controls page (`launcher/src/controls_page.cpp`, a
  gamepad icon in the side rail): every input with its keys and gamepad
  buttons; a click waits for the next key or button (SDL events: the
  scancode's name, the gamepad button's name, a trigger past half way) and
  binds it; "No key"/"No button" and "Reset all to defaults". It writes a
  line only for a binding that differs from the default (a default removes
  its line), keeps every other line of the file, and makes the first
  start's file first if there is none yet.

## 3. How it was checked

- The game built on Linux with patch 0119 applied from a clean configure;
  ctest 130/130.
- The game started under Xvfb with `BEN10_KEY_CROSS="K, Bogus"`,
  `BEN10_PAD_CIRCLE="x, nope"` and `BEN10_CURSOR_HIDE_MS=1500`: the
  cursor override ran, and the log named the two unknown names and
  counted the two bindings taken from the settings. A key press reaching
  the game through a remapped key was not checked here.
- The launcher under Xvfb (`-DLAUNCHER_PREVIEW=ON`, `xdotool`): the page
  read `key_cross = J` and `pad_circle = x` from a test file; clicks and
  key presses wrote `key_cross = K` in place and added `key_triangle =
  Space` and `key_circle = Escape` under a heading, the other lines kept.
- Not yet run on Windows: the cursor hiding, the remapped keys in the
  game, and a real gamepad on the Controls page.

## 4. Open

- The in-game PC Settings menu does not show the bindings (the launcher
  does); a change needs a new start of the game.
- The keyboard is player 1's only, as before.
