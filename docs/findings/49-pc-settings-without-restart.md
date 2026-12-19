# 49. Every PC Settings option while the game runs, the renderer included

## 1. What was asked

The in-game PC Settings screen (findings/44) saved every option, but five
of them only took effect at the next start ("Some changes need a restart of
the game"): Renderer, Widescreen, Anti-Flicker, Full Colour and Second
Player. 60 FPS took effect at once only when the game had started with it.
The maintainer asked for every option to apply without restarting.

## 2. How the options apply

`settings::change` (src/settings/live_settings.cpp) sets the option's
environment variable, then calls the applier the part of the port that
owns the option registered. The screen runs inside a native call of the
pause script, so appliers run on the game thread, inside the game's code.
An option without an applier is saved and applies at the next start.

A tools variable drives the same calls without the menu, for tests:
`BEN10_SETTINGS_SCRIPT=<vblank>:<VARIABLE>=<value>;...` and
`BEN10_SETTINGS_FILE=<file>` (its `VARIABLE=value` lines are applied each
time the file changes), in `src/diagnostics/settings_script.cpp`.

## 3. The simple ones

- **Anti-Flicker, Full Colour** (`BEN10_NATIVE_SHARP`,
  `BEN10_NATIVE_FULL_COLOUR`): the native renderer reads both per frame
  from its options; `requestPictureOptions` hands new values over (an
  atomic), taken at the renderer's next frame.
  Since 2026-12-18 Anti-Flicker is no longer in the menu and the merge
  is off unless the .ini says `no_flicker_blur = 0` (the maintainer's
  choice: on a PC screen the two-line blend only blurs the picture).
- **Second Player** (`BEN10_PLAYER2`): the player count in
  `src/input/players.cpp` was read once; it now has a value set while the
  game runs (`setPlayerCount`). The native libpad reads it at every pad
  read, so the game sees a controller in port 1 from its next read.
  PS2Recomp's pad backend (used with `BEN10_NATIVE_PADMAN=0`) follows too.
- **60 FPS** (`BEN10_60FPS`): `frame_rate_60.cpp` installs its wrappers
  whatever the option (off, they call the originals). The VIF1 delivery
  limit, decoupled completion and the VBlank slack, chosen at start before,
  are set again by `async_vu1::applyFrameRate` after the transfers in
  flight end (`PS2Memory::syncVif1`).

## 4. Widescreen

`src/overrides/widescreen.cpp` installed its hooks only with the option on.
Now they are always installed and follow its current value: the flag
readers write the game's flag (settings + 4) from it, `sceScfGetAspect`
answers 16:9 or calls the original, and the window's aspect follows.

The HUD needed one more step. Its panels get their x scale from the
scripts' `ass_SetPanelScaleWideScreen` and `ass_SetPanelScaleNormWideScreen`
(0x001799D0, 0x00179AB0), which multiply it by 4/3 only when the flag is
on, and only when the panel is made. Read in the generated code: argument
slots +0 the panel handle, +4 x scale, +8 y scale, +0xC "widescreen-aware";
the handle's low 9 bits index the panel table at 0x0026FA60 (8 bytes: the
handle, the panel); the panel's +0x14 is its transform: +0x14 x scale,
+0x18 y scale, +0x48 a "changed" word (`FUN_0018ef00`, which the natives
call). The wrappers note each widescreen-aware call (handle, the script's
x scale); a change of the option writes the new x scale into the panels
still alive (the handle still in its table entry) and sets their "changed"
word. In the first level 18 panels were rescaled.

## 5. The renderer

### 5.1 Before

`BEN10_GS_GPU` was read once by `pgs_mirror.cpp`'s set-up: paraLLEl-GS
(`gpu`, the default), the native renderer (`native`) or the CPU GS (`cpu`).
Each installed itself: its backend as the GS frontend's raster backend
(`GS::setRasterBackend`), a wrapper of the game's VBlank handler, the GIF
arbiter's tap (paraLLEl-GS), the window's frame source.

### 5.2 What PS2Recomp already gives

`GS::setRasterBackend` replaces the backend under the frontend's state lock
and hands GS memory over: the old backend's `SnapshotVram` goes into the
runtime's GS memory buffer, and the new backend is initialised on it. The
frontend keeps the register state the CPU-side backends draw with. What it
did not keep is the raw register words a GPU GS that parses the GIF stream
itself needs: patch 0109 stores the last raw value of each register
address and `GS::copyRegisterState` returns them.

### 5.3 The switch (`pgs_mirror.cpp`)

- Each renderer is made the first time it is needed and kept (their
  threads live until the process exits, as before): the CPU GS's band
  backend (`gs_async_install.cpp` registers a factory), paraLLEl-GS (the
  mirror in GPU-only mode with its `GpuOnlyBackend`), the native renderer
  (`native_install.h`: create, backend, setActive, onVBlank, takePicture).
- Hooks installed once, at start, for all three: the VBlank wrapper (the
  original, a pending switch, the active renderer's VBlank work), the GIF
  arbiter (every packet to the frontend; to paraLLEl-GS too while it is
  active; under a feed lock), the frame source (the active renderer's
  picture; the CPU GS's latched frame once per VSync for the CPU renderer).
- The frontend holds a forwarding backend (`BorrowedBackend`), so replacing
  it does not delete a renderer the switch keeps.
- The menu's applier makes the renderer at once (the game thread waits for
  its Vulkan device, under a second) and asks for the switch; the next
  VBlank does it, under the feed lock: `setRasterBackend`, then the new
  renderer takes GS memory from the runtime's buffer: the CPU GS draws in
  it, paraLLEl-GS gets it (`Device::writeVram`, through `map_vram_write`)
  and the registers as one A+D packet (vertex kicks, TRXDIR, HWREG and the
  event registers left out), the native renderer gets a `LoadVram` command
  (its own copy of GS memory replaced, its surfaces dropped).
- The window's automatic filter follows (bilinear for a picture larger
  than the PS2's), and the VIF1 slack (findings/35 s.13) is on only with
  the native renderer, which presents one VBlank late; the native
  renderer now reads that from the runtime per VBlank.
- The native renderer's shared pictures (findings/37) go to the presenter
  only while it is active (`takeShared` answers "pixels" otherwise); the
  presenter reads the source pointer atomically, since it can now be set
  after start.

What a GPU renderer drew is not in its CPU-side copy of GS memory (the
native renderer keeps only uploads there; paraLLEl-GS's copy is complete).
The game draws every frame again, so at most one frame can show old
contents after a switch.

The comparison modes (`mirror`, `show`, `record`) keep their set-up and
have no switch.

## 6. Tested (Linux, debug build, Mesa's lavapipe)

- Title screen (`BEN10_SETTINGS_FILE`): native, CPU, native, widescreen on,
  Anti-Flicker off and Full Colour on, paraLLEl-GS, native again: the title
  drawn by each renderer after each switch, in 4:3 and 16:9.
- Intro movies (`BEN10_SETTINGS_SCRIPT`, every 600 VBlanks): native to
  paraLLEl-GS (the autosave notice), to the CPU GS (a movie), to native.
- First level: widescreen on (the view wider, the "Closed" sign at the
  right in view, 18 HUD panels rescaled), 60 FPS and Second Player on
  ("[vif1-async] 60 fps on ..."; the level switched to a 1/60 s step; this
  machine is too slow to hold it, the fall-back held 30), widescreen off,
  60 FPS and Second Player off, the CPU GS, native: each picture right.
- paraLLEl-GS on lavapipe used over 4 GB of memory within two minutes in
  every run, with or without a switch (shader compilation on the CPU);
  the test machine's limit stopped those runs. On a GPU this is video
  memory; after a switch both GPU renderers keep their resources.
- The first level toggled to widescreen while running, compared with a
  run started in widescreen, same spot: the same view and the same HUD
  (the Omnitrix dial and the health bar at the same sizes and places).
- ctest 123/123 with patch 0109.
- Not tested: Windows; gamepads.

## 7. Open

- The inactive GPU renderer keeps its device and memory for a later switch.
  Freeing it (and making it again) would need a clean Vulkan teardown,
  which neither renderer has.
- A failure to make a renderer at switch time (no Vulkan device) leaves the
  old renderer and the menu's "needs a restart" line.
