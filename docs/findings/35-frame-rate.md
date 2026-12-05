# 35. How the game paces its frames, and a 60 fps option

Status: the pacing is understood from the game's code and its state read
while running; `BEN10_60FPS=1` switches the game to 60 fps on Linux (the
values change as intended in the title screen and the first level); the
game's speed at 60 fps is untested (the Linux machine runs the port far
below full speed).

## 1. What was asked

The maintainer asked for 60 fps, after the higher resolution. The first
question: how the game holds 30 fps, and whether its logic depends on
the frame rate.

## 2. How it was found

- The VBlank handler `FUN_0012e5f8` (known from findings/15 s.12) was read
  in the generated code: besides counting VBlanks it flips the buffers
  only when a frame is ready (bits 0x2 and 0x4 of state+0x08) and at least
  state+0x1C VBlanks have passed since the last flip (state+0x10).
- Writes to state+0x1C, +0x18, +0x14 were looked for in every function
  that uses the state struct's address (0x00268540): the main loop
  `FUN_00144b88` and the mode set-up `FUN_0012e808`.
- The state was read while the game ran, from the port's process memory
  (`/proc/<pid>/mem`, RDRAM found by the ELF's code at guest 0x100000),
  in the title screen and in the first level.

## 3. What it is

The frame state (0x00268540):

| Offset | What | Title screen | First level |
|---|---|---|---|
| +0x0C | VBlank counter | | |
| +0x10 | VBlank of the last flip | | |
| +0x14 | frames in a row that were on time | | |
| +0x18 | base flip interval (VBlanks) | 1 | 2 |
| +0x1C | flip interval in use | 1 | 2 |
| +0x20 | logic ticks per frame at the base interval | 1 | 1 |

- `FUN_0012e808` runs when a mode starts (boot, then each level): it reads
  the base interval from a settings byte (settings + 0x822; the settings
  are at game object + 0x50, the game object being 0x00266C70) and sets
  the logic's time step at game object + 0x68 to (+0x18 / +0x20) / 60
  seconds: 1/60 s in the title screen, 1/30 s in the levels.
- The main loop `FUN_00144b88` (called once from main, `FUN_00133030`),
  each frame: when frames have been on time (+0x14 at least 4), the flip
  interval is the base and one logic tick runs; when they were late, it
  is twice the base with two ticks (the game halves its frame rate and
  keeps its speed); while a movie plays (`FUN_00118a20`: the Bink player
  is ready and in states 1-2, findings/25) it is the base alone. The
  ticks are calls of `FUN_00143950`.
- `FUN_00205c88` turns the VBlank counter into milliseconds (×20 in PAL,
  ×100/6 in NTSC): the game also keeps a VBlank-based clock.

So the game's logic is written for a time step, and the frame rate is a
per-mode setting: the menus already run at 60 fps, the levels at 30.

## 4. The option

`BEN10_60FPS=1` (`src/overrides/frame_rate_60.cpp`) wraps the logic tick
`FUN_00143950`: before each tick, a base interval of 2 becomes 1 and the
time step 1/60 s, which is what the title screen uses. The game then
flips every VBlank in the levels when it keeps up, and its own late-frame
rule falls back to 30 fps with two 1/60 s ticks when it does not.

Checked on Linux: in the first level the state reads base 1, interval 1,
time step 1/60 s (0x3C888889), and the log shows the switch once per
mode. Not checked:

- the game's speed at a real 60 fps: anything in the levels that counts
  frames or ticks instead of using the time step (animations, timers,
  physics constants) would run twice as fast;
- whether the port reaches 60 fps in the levels on the maintainer's PC
  (it holds 30 with a small margin, findings/20; 60 doubles the EE, VU1
  and GS work);
- cutscenes and movies (they set their own interval).

## 5. Open

- The Windows test: frame rate (`BEN10_FPS_LOG=1`), and whether
  movement, animations, the HUD's timers and cutscenes keep their speed.
- If some logic counts frames, find it and scale it, or limit the option
  to what is right.
