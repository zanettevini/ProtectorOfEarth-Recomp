# Changelog

## Not released yet

- **Smooth Motion** (experimental) no longer guesses which part of the picture
  is which for the game's models: it knows by where each one is in the game's
  memory. Black outlines and equal enemies close together should no longer be
  mixed up, and textures that slide (water, energy) move between the game's
  frames too. Tried on test scenes only so far (findings/85, patch 0129).

## 0.1.3 (2026-12-31): nothing to compile

- **The game comes ready-made.** Install downloads the finished program
  (about 19 MB), checks it and is done: a few minutes and about 4 GB instead
  of 20 to 60 minutes and 20 GB, with no Visual Studio, Git or Python. Your
  own disc still gives the game's files. A game built on your PC keeps
  working, and its next update brings the ready-made one. The Development
  channel still builds on your PC (decision D24, findings/84).
- **The launcher checks the processor first** (AVX2), and an interrupted
  download goes on where it stopped.

- **Saves are always whole.** Closing or crashing the game while it saves
  can no longer damage a save: the old or the new one is there at the next
  start. The version before the last save is kept in
  `game/saves/mc0-previous`. The files are the same as before
  (findings/78; `BEN10_NATIVE_SAVES=0` turns it off).
- **Texture uploads** take a fraction of the CPU time they did, on the
  renderer's thread (findings/79, patch 0126).
- **Drawing** costs that thread less too, most of all with Close Gaps on,
  with the same picture (findings/80). Together, in the Oil Derrick fight on
  the maintainer's PC: 2.7 ms a frame on that thread, 11 to 12 before.
- **Smooth Motion** (experimental, off by default; PC Settings > Graphics):
  120, 144, 165, 240 or unlimited frames a second. The game itself keeps
  running at 60, so its physics and speed stay the same; the renderer draws
  the frames in between. The picture comes about one game frame later
  (findings/82, `BEN10_SMOOTH_MOTION`, patch 0128).
- **Light anti-aliasing (SMAA)**: PC Settings > Graphics > Anti-Aliasing.
  It smooths the edges of the finished picture instead of drawing 4 or 16
  times the pixels as 2x2 and 4x4 do, which stay for GPUs with time to
  spare. New installs start with it (findings/83, `antialiasing = smaa`).
- **Smooth Motion no longer slows the game down** when the GPU has no time
  left: the game's own frames go first (findings/83).
- **A lighter setting helps at once**: after a heavy one had been tried in PC
  Settings, a level could stay at 30 fps for half a minute (findings/83).
- **Controllers have a thread of their own**: one that disconnects or comes
  back no longer stops the game and the picture for 0.1 to 0.2 seconds
  (findings/81, patch 0127).

## 0.1.2 (2026-12-26): faster fights and fewer hitches

On the maintainer's PC (Ryzen 7 5700X, Radeon RX 6750 XT, 1080p) the Oil
Derrick boss fight went from 31 to 60 fps with the 60 fps option on, and
seven levels ran at 60 without falling back to 30 (findings/74). Part of it
is the first fix below. With the two hitch fixes no frame of five levels
took longer than 35 ms; before them there were ten of 47 to 165 ms in a
session as long. Building takes longer than with 0.1.1.

### Fixed

- **Closing the game within its first seconds** once made it copy every
  picture through the CPU from then on, which is slower. It now goes back
  to drawing straight from the GPU by itself (findings/74).
- **Hitches when something fades**: every step of a fade made the graphics
  driver compile a pipeline and could grow a table to hundreds of MB, with
  single frames of 100 to 165 ms. Fades no longer do either (findings/75).
- **Hitches from the disc**: music and ambience are read ahead of time on a
  thread of their own instead of holding up the game (findings/76, patch
  0123).

### Faster

- **Fast VU Math** does less work: the PS2's float range comes from the
  CPU's own rounding mode, effect loops stay in the fast code between
  passes and their packets are copied in one go: about a third of the VU1
  instructions of 0.1.0 in a heavy fight (findings/67, 68).
- **VU0 programs** of the skinning (some 31,000 calls a frame in a heavy
  fight) run straight on the game CPU's registers: about 460 instructions a
  call, 2,636 before (findings/70, 71).
- The runtime's scheduler and timers, the sound chip's mix, an idle IOP and
  the DMA buffers cost less, with the same results (findings/70, 72, 76;
  patches 0121-0123).
- **The drawing states the game is known to use** are prepared in the
  background while it starts, and kept with the graphics driver's cache in
  `pipeline-cache.bin` for the next start (findings/75).
- **60 fps option**: after a fallback to 30, a lighter scene ends the wait
  early again, and a new level does not inherit the last one's wait
  (findings/73).

### Log

- One `[hitch]` line for each frame of a level that took much longer than it
  should, with where its time went, and their number in the level's summary
  (findings/77; `BEN10_HITCH_LOG=0` turns the lines off).
- The profiler follows the graphics threads too and lists calls that held a
  thread for 10 ms or more (findings/74, 76).

## 0.1.1 (2026-12-23): launcher fix

Only the launcher changes; the game is the one of 0.1.0. The new launcher
comes in the zip: unzip it over the old one.

- **Launcher**: an error while it looks for the build tools no longer
  closes it without a message; if it does have to close, it says why and
  writes `launcher-crash.txt`. It also says when the game closed by itself,
  with the reason where it is known (findings/69).
- The requirements now say that the processor needs AVX2.

## 0.1.0 (2026-12-20): the first preview

The first release, as a setup kit (decision D20): the launcher builds the
port on the player's computer from their own disc. No game code or data is
in the download.

### What works

- The game from its boot movies and menus into the levels: many levels
  and boss fights played on Windows; it has not been played through to
  the end yet (please report how far you get).
- **The port's own Vulkan renderer** (D19): the game's triangles drawn at
  up to several times the PS2's 640x448, with anti-aliasing, sharper
  textures, full colour and no anti-flicker blur as options; borderless
  fullscreen with F11, any window size.
- **Widescreen** (the game's own 16:9 mode) and **60 fps** in the levels
  (falls back to 30 where the PC cannot keep up), as options.
- **PC Settings** inside the game's pause and options menus; most options
  change while playing. **Fast VU Math** (on by default; off gives the
  PS2's exact float math) does less work in effect-heavy scenes.
- **Controllers**: keyboard and any gamepad (SDL3), vibration, two-player
  co-op with a second gamepad.
- **Sound** from the port's own SPU2 model and native audio modules, with
  reverb; the Bink movies with picture and sound.
- **Saves** as memory-card folders in `game/saves`.
- **The launcher**: checks the disc image, installs the build tools,
  downloads and builds the source, starts the game, updates it to newer
  releases with "Update now" (a new launcher only when a release needs
  one); the install folder can be chosen; the first start uses
  widescreen, 60 fps and 3x resolution; one log per session in `logs/`.
- The version and commit in the window's title and the log's first line.
- A sharp picture by default: the PS2's anti-flicker blur (made for CRT
  TVs) is off and no longer in the PC Settings menu; `no_flicker_blur = 0`
  in `ben10_poe.ini` brings it back.
- Long frame lists are no longer cut: in the Hoover Dam boss fight the
  HUD, the boss bar and the pause menu stayed invisible or flickered
  (findings/60).
- Less work per animated object: scenes with many enemies (Mount
  Rushmore) spent much of the game thread on setting up each VU0 call
  (findings/61).
- **Fast VU Math** (now on by default, decision D22) also speeds up the animated
  characters' VU0 work, and covers more VU1 programs (findings/61 s.7,
  s.9).
- Less copying for each animated object's VU0 call (findings/61 s.10).
- The 60 fps option falls back to 30 sooner when the PC cannot keep up
  (about 0.75 s instead of 2 s of slow motion), and tries 60 again only
  when there is room for it.
- A more readable log: one section per level with a summary of how it
  ran (frame rate, slow motion, time at 30 fps), one line per message,
  and less noise from the memory card and Vulkan.
- "Build again" deletes the old build completely on Windows: it used to
  stop at git's read-only files and leave broken copies of the fetched
  libraries, so the next build failed ("not a git repository").
- Busy fights (the Oil Derrick boss) stay at 30 fps instead of switching
  back and forth with 60; the sound no longer slows down by up to 10% or
  crackles when the frame rate drops (findings/64).
- A VU1 program's remaining XGKICK is copied in one go when the program
  ends, instead of one qword every other cycle (findings/66).
- Less copying overhead in busy scenes: GIF packets and big VIF1 frame
  lists reuse their buffers instead of allocating new ones (findings/65,
  patch 0120).
- **Close Gaps** (experimental, off by default): closes the thin dark
  lines between polygons above 1x (the sky in Grand Canyon, the sea in Oil
  Derrick); in PC Settings' Graphics page (findings/65).
- **Skip Intro Videos**: the five logo movies at boot can be skipped (PC
  Settings, the launcher's Game tab).
- The launcher's Settings page has three tabs: General, **Game** (the
  game's options) and **Experimental** (fast VU math, renderer and
  performance switches, diagnostics for bug reports).
- **Controls** can be remapped: the launcher's Controls page binds any
  key or gamepad button to each PS2 button and stick direction
  (findings/62).
- The mouse cursor hides after 3 seconds without moving it ("Hide Mouse"
  in PC Settings).
- The launcher's PLAY button stays while an update waits to be built (or
  its build failed): it starts the build you had, and "Finish update"
  builds the new one. The button says BUILD instead of INSTALL when the
  game was built before. On the development channel only changes to the
  game count as updates (not documents, the launcher or its art).
- The launcher has its own icon (a green planet with a ring) in Explorer,
  the taskbar and its window; the game's executable a flat version of it.
- **A new launcher window**: a side rail (Home, Settings, Report a bug),
  a banner with a starfield, a big PLAY button (INSTALL before the first
  build) with the version, the running task and Update now beside it, and
  cards for this version, the last session and the folders; the setup
  steps and the install folder as cards before the install; Settings as
  cards (install folder, channel, updates, folders); Report a bug as a
  page; Windows' title bar dark. Its fonts (Inter, Space Grotesk; SIL Open
  Font License) are built in.
- **Report a bug** in the launcher: choose a game session (its levels and
  any freeze or error seen in its log are listed), say what happened, and
  the report reaches the project privately with that session's log (your
  user folder's name removed). Only logs as the game wrote them can be
  sent, and only as text. A copy stays in `reports/`.

### Known issues

See [docs/KNOWN_ISSUES.md](docs/KNOWN_ISSUES.md). The main ones:

- Fights with many effects (powers, explosions) can drop below 60 fps
  with the 60 fps option (B28): the VU1 work is the limit.
- A black bar at the bottom of a level's results screen (B32, being
  investigated, findings/65).
- Windows only for the launcher; Linux players build by hand
  ([docs/01-building.md](docs/01-building.md)).
- Only the USA disc (SLUS-21661, version 1.01) is supported.
