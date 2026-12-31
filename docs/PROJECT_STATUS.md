# Project status

**Now (2026-12-31, 0.1.3): the game is playable from start to end** (the
maintainer, on Windows), at 60 fps, in widescreen and at the screen's
resolution; every PS2 piece on the README's board is the port's own code (28 of
28); Windows releases bring the finished program. Open: the small problems in
[KNOWN_ISSUES.md](KNOWN_ISSUES.md), a comparison with a PS2, a Linux release.
What follows is the history up to December 2026, oldest state first; later work
is in [CHANGELOG.md](../CHANGELOG.md) and the findings.

## How it started

**Phases 0 and 1: done. Phase 2 (recompiler): in progress. Phase 7 (first
execution): started.** The game's code is translated, compiles, links and
starts running on Linux and on Windows (MSVC Release, findings/19); the boot gets through SIF, RPC, CD init, the IOP
reboot, file I/O, IOP heap and module loading; it reads `GAME.DIR` and
`GAME.WAD`, loads the 8 IOP modules, sets the video mode, opens the pads,
reads the game's data through a native replacement of CDARB's EE reads,
finds the memory card (libmc bound to the runtime's card, findings/18),
creates its save, shows the title screen and the main menu, and loads the
first level, which now renders (findings/18 s.12): the last blocker was the
game's software skinning, broken by a wrong PROT3W translation and by VU0
macro-mode memory instructions that wrote EE RAM (patches 0009-0010), after
a VF0 fix (patch 0008). Ben walks from the keyboard (patch 0011). New Game reaches
the first level, which is playable (walking, combat, the Omnitrix). It runs
at about 9 fps in the menus and 3-4.4 fps in the first level on the 2-core
Linux test machine; the software GS renderer (on its own thread) and the
VU1 interpreter are the limits (findings/19-20, KNOWN_ISSUES B13). Saves
live in `game/saves/` (findings/18 s.14).
On the way, patch 0006 moved the runtime's own guest data to EE kernel RAM,
because the game's heap needs the memory the runtime kept at the top of RAM
(findings/15 s.15).

Read first: [INITIAL_AUDIT.md](INITIAL_AUDIT.md) (what is known about the
game) and the [README](../README.md#-going-native) board.

## Done

- Study, analysis of the disc, the ELF, the IRX modules and the VU
  microprograms ([findings/01](findings/01-ps2recomp.md)-[11](findings/11-vu-microprograms.md)).
- Headless Ghidra: 4,420 functions, script API named
  ([findings/12](findings/12-ghidra-analysis.md)).
- First recompilation: 0 unsupported instructions
  ([findings/13](findings/13-first-recompilation.md)).
- Repository in the Mind over Recomp format, PS2Recomp as a pinned
  submodule, 5 patches applied by CMake; full build; end-to-end
  per-instruction tests; 4 translator bugs found and fixed
  ([findings/14](findings/14-repository-build-and-tests.md)).
- First screen: the memory card warning, drawn by the game
  ([findings/15](findings/15-first-boot.md) s.16).
- First boot: 23 Sony library functions (libsif, libcdvd, IOP reboot)
  identified with evidence and bound to runtime handlers; the boot moved
  past 4 blockers ([findings/15](findings/15-first-boot.md)).
- Repository translated to English (D7).
- Main menu and the first level: memory card, menus, black models (patch
  0007), VF0 (0008), software skinning (0009-0010); the level renders
  ([findings/18](findings/18-memory-card-and-menus.md)).
- Per-instruction tests for the R5900-specific instructions the game uses
  (KNOWN_ISSUES R13): 109 cases, 104 passing, 5 disabled for documented
  differences; three more translator bugs found and fixed (128-bit HI/LO
  in MMI, FPU compare order, VU0 VDIV/VSQRT/VRSQRT; patches 0054-0056,
  [findings/14](findings/14-repository-build-and-tests.md) s.8).
- GS rasteriser per-pixel work -17.4% on the level recording since
  findings/20 s.34 (patches 0053, 0057-0062).
- GS bands in fights (findings/20 s.44): a race between bands fixed (a
  draw writing pages read earlier in its segment now ends the segment);
  segments handed to the bands without system calls while they keep
  coming; per-primitive setup skipped in bands a primitive misses
  (patch 0065).
- Windows built with clang-cl (D16, patch 0066): the translated VU1 code
  runs 43% faster than with MSVC; the first level's fights hold 29-31 fps
  (findings/19 s.12).
- GS: identical render-target passes left out (findings/20 s.47, patch
  0067): the first level's cave had ~1,800 barriers a second from one
  render target redrawn per surface; 94% of the passes repeat and are now
  skipped, with the same GS memory.
- VU: translated blocks run their instructions inline (findings/21 s.30,
  patches 0068-0069): -9.4% VU instructions on the fight workloads.
  Block bodies keep their ready cycles in locals (findings/21 s.31, patch
  0070, D17 step 1): -1.1% more. Hazard checks bounded at block entry
  and FMAC operands normalised once (findings/21 s.32, patches
  0071-0072): 107.5 M -> 92.8 M VU instructions on the fight workloads
  since s.30 (-13.7%). Delay slots inside blocks and one event check
  per VU cycle (s.33, patch 0073): 88.4 M (-17.8% since s.30). Flag
  elision and the VI branch backup decided at build time (s.34, patch
  0074): 85.5 M (-20.5% since s.30, -28% since s.29).
- VU: the translated programs run on the port's own VU model, `src/vu/core`
  (findings/21 s.35, patch 0075 plugs it into the runtime's units); the
  README board counts the VU programs as native. Same checksums as
  PS2Recomp's interpreter on every capture. Its step trimmed for translated code
  (s.36-37): 79.7 M VU instructions on the fight workloads (-25.9% since
  s.30, -32.9% since s.29).
- Windows (clang-cl), both levels played with the port's VU model
  (findings/21 s.38): 97.5% of the seconds at 30-31 fps; about ten seconds
  at 23-28 at the end of level 2 (the EE waiting for the VIF1 worker).
- Audio, why it is silent (findings/22): nothing models the SPU2; the
  game's driver ALASD (17 RPC functions, a 10 ms tick that turns voice
  changes into libsd parameter lists) and Sony's libsd run in the IOP
  interpreter and their register writes go nowhere. A command trace
  (`BEN10_TRACE_ALASD`). Plan: decision D18 (SPU2 model, native libsd,
  native ALASD).
- First sound (findings/23): the port's own SPU2 model (`src/audio/spu2`,
  12 tests in `ben10_audio_tests`) played through raylib's audio stream;
  libsd answered natively for the interpreted ALASD and CDARB through an
  IOP import hook (patch 0076). On Linux the title, the menus and the first
  level make sound; no reverb yet. First listening on Windows: left only
  and short effects missing or cut, fixed on Linux (patch 0077 for the IOP
  interpreter's LWL/LWR, the SPU2 run on the IOP's clock; findings/23 s.7).
- SPU2 reverb (findings/24): libsd's ten presets and effect areas as the
  game's LIBSD.IRX sets them, the reverb in the model; 3 tests. The
  maintainer reports it working on Windows (2026-12-02).
- Bink movies (findings/25, KNOWN_ISSUES B21): they were skipped. Seven
  causes in the IOP, SIF and EE layer fixed (patches 0078-0084: IOP heap,
  `sceSifLoadModuleBuffer` from IOP RAM, `start(argc, argv)`, EE-to-IOP
  SIF commands, `_wmemset` sizes, timed native callbacks, COP0 Count),
  `isceSifSendCmd` bound, the cores' PCM input added to libsd and the SPU2
  model (2 tests), and the player's frame wait loop made to count PS2
  time (`src/overrides/bink_wait.cpp`). On Linux the five boot logos play
  with picture and sound; cutscenes and Windows untested. After the last
  movie the player stops and unloads its IOP module: now done by the
  runtime (`src/overrides/iop_module_unload.cpp`, findings/25 s.8), so the
  game reaches the menus again, also when the movies are skipped.
- ALASD, the sound driver, as the port's own code (D18 step 3,
  findings/26): `src/iop/alasd_native.cpp` on the native libsd, a native
  RPC server and native disc reads for it (patch 0085). From boot to the
  first level, its 1,299 state-changing libsd calls are the same as the
  interpreted module's, in order; the music streams read the disc
  natively. Windows untested.
- paraLLEl-GS, the GS on the GPU (D4 step 1, findings/27): built behind
  the CMake option `BEN10_PARALLEL_GS` (off by default; fetched at a
  pinned commit) and run beside the CPU GS with `BEN10_GS_GPU=mirror`,
  which feeds it the same GIF packets, scans out at each VBlank and
  compares both GS memories. On Linux (lavapipe, no GPU) its scanouts show
  the boot screens and the intro movie. The comparison found two CPU GS
  bugs, now fixed: no DTHE dithering (patch 0087) and pixels sampled at
  their centres, without the top-left rule, with FST sprite UVs cut to
  whole texels (patch 0088); from the legal screens on, both GS memories
  are identical (findings/27 s.7). On Windows, on an AMD RDNA2 GPU, the
  mirror ran from boot to the first level's fights at 30 fps without
  holding the game back; in 3D, 12-16% of the pixels differ, almost all by
  one 5-bit step (findings/27 s.8).
- paraLLEl-GS draws the window (D4 step 2, findings/29): with
  `BEN10_GS_GPU=show` the window shows paraLLEl-GS's scanout, read back
  at each VBlank, through a host frame source added to the runtime (patch
  0090); the CPU GS still runs and answers the game's readbacks and
  events, and stays the default. On Linux (lavapipe) the boot notices,
  the legal text and the title screen appear drawn by the GPU GS;
  Windows untested. `BEN10_GS_GPU_READBACK=async` takes each picture one
  VBlank later without waiting for the GPU (findings/29 s.3).
- paraLLEl-GS draws alone (D4 steps 3-4, findings/31), the default since
  2026-12-05: the CPU GS draws nothing and its band threads are not
  started; the game reads no GS memory back up to the first level. On
  Windows (AMD RDNA2) 30 fps through the first level, a movie, a save and
  a load, picture right. Without a working Vulkan device, or with
  `BEN10_GS_GPU=cpu`, the CPU GS draws.
- 60 fps option (findings/35): `BEN10_60FPS=1` gives the levels the
  frame-rate settings the game's menus use (flip every VBlank, 1/60 s
  logic step). The first Windows test stayed at 30 fps: each VIF1
  transfer ended only at a VBlank; patch 0097 and a delivery limit fix
  that, and the port falls back to 30 fps by itself when the PC cannot
  keep up. On Windows, after patches 0098-0101 (s.10-13): 60 fps
  through about 21 minutes of the first level with fights, one 5 s dip
  to 53-55, sound good. Script waits in seconds (s.12) and the jump's
  ground check (s.14, confirmed on Windows). Not yet checked: the speed
  of every other part of the game at 60; a report of no movement to the
  left not reproduced.
- Widescreen option (findings/36): `BEN10_WIDESCREEN=1` turns on the
  game's own complete 16:9 mode (a settings flag no code sets, and the
  console's TV type) and shows the picture at 16:9, 4:3 movies at 4:3;
  nothing stretched in the menus, the first level, the HUD and the
  movies seen on Linux. Without it the picture is now shown at 4:3
  (patch 0102). Windows untested.
- Settings file: `ben10_poe.ini` (current folder or next to the
  executable) sets the options without a .bat file; the environment
  wins (docs/01-building.md s.6).
- Player 2: `BEN10_PLAYER2=1` makes a second host gamepad the controller
  in port 1 (patch 0104); off by default. Untested with real gamepads
  (the Linux test machine has none).
- Controllers as the port's code (findings/40): libpad answered by
  `src/iop/pad_native.cpp`, players 1-4 in `src/input/players.cpp` (a
  base for four players; the game has two), vibration on the gamepad's
  rumble (findings/39). PADMAN, MCMAN, MCSERV, LIBSD, CDARB, SIO2MAN and
  MTAPMAN IRXs are no longer loaded (findings/40 s.7).
  Linux: menus, memory card, first level; gamepads untested.
- PC Settings (findings/41, 44): an item of the game's own pause menu,
  added by patching the loaded pause script (strat bytecode, findings/42)
  at every pause; its screen is drawn with the game's text functions,
  layout, script globals, menu sounds and the options screen's bars
  (strat `HoverBoardUI`). The options are one list
  (`src/settings/live_settings.cpp`); every option changes while the
  game runs, the renderer included (native, paraLLEl-GS and the CPU GS
  switch at a VBlank with GS memory and registers handed over,
  findings/49). "Accept
  Settings" saves to `ben10_poe.ini`. The first version, a Dear ImGui
  menu drawn over the game (F1), was removed. Linux: first level with the
  keyboard; Windows and gamepads untested.
- A native renderer (decision D19, findings/33-34): the game's
  primitives drawn as Vulkan triangles through Granite at any scale of
  the PS2's resolution (`BEN10_GS_GPU=native`, `BEN10_NATIVE_SCALE`). On
  Linux it runs the game from boot to the first level; at 1x its pictures
  are within one 5-bit step of the CPU GS's in menus and logos, with 1-3%
  of pixels off by more than 8 in the first level. Opt-in. On Windows
  (AMD) 30 fps at scale 1, 3 (1920x1344) and 4 with 2x2 super-sampling,
  the game never waiting for the GPU. Above 1x, render targets tiled as
  textures were clamped (Heatblast's black hands): fixed on Linux.
  The picture goes to the window without leaving the GPU (findings/37):
  on Windows that held 60 VBlanks a second at 3x with 2x2 anti-aliasing.
  The window itself is now SDL3 with a Vulkan swapchain instead of
  raylib's OpenGL (findings/38, patch 0106): keyboard, gamepads and sound
  also go through SDL; SDL's 2D renderer is the fallback where Vulkan does
  not work. Linux-tested; Windows untested.
  It is now the default renderer and the only one in the PC Settings
  menu; paraLLEl-GS and the CPU GS stay for comparisons. Its render
  targets have a GPU memory budget with least-recently-used reuse: the
  Area 51 boss had made 81 of 94 MB each and froze the PC
  (findings/51). Linux-tested; the boss untested on Windows.
- Higher resolution and anti-aliasing (findings/32), off by default:
  `BEN10_GS_SSAA=8` draws 1280x896 (twice the PS2's) with anti-aliasing
  through paraLLEl-GS's super-sampling, high-resolution scanout and
  super-sampled render textures; the window grows with the picture,
  scales it bilinearly, and has borderless fullscreen (F11,
  `BEN10_FULLSCREEN`; patch 0096). Works on Linux (lavapipe); Windows
  untested.
- The runtime's `SetGsCrt` writes SMODE1 for NTSC and PAL as the BIOS
  does (patch 0091, findings/27 s.9); the CPU GS wraps colours when
  COLCLAMP is 0 (patch 0093, findings/27 s.10); with the native ALASD,
  ALASD.IRX is no longer loaded (patch 0092, findings/26 s.9).
- The CPU GS and paraLLEl-GS compared offline (findings/30): recordings
  of the GS's input (`BEN10_GS_GPU=record`) replayed by
  `tools/pgs_compare` into both. The replayed CPU GS equals the game's at
  every recorded VBlank. Gouraud colour now follows paraLLEl-GS's
  floor(value + 1/256) rule (patch 0094). In the first level 12% of the
  displayed pixels still differ, almost all by one 5-bit step; bilinear
  filtering and fog are the likely sources and need a reference other
  than lavapipe. Patch 0095 makes paraLLEl-GS's texture rules switchable
  (`BEN10_GS_TEX_RULES`); measured with the mirror on a real GPU, both
  (mip levels and sixteenths of a texel) are now the port's default: the
  first level's pictures from 10-15% of pixels differing to 0.5-1.7%,
  the menus to 0% (findings/30 s.9).
- The picture jumping one line at 60 Hz (maintainer, Windows): the game
  uses interlaced field mode with full frames; the host showed one
  field's lines doubled per VBlank. It now shows the whole frame (patch
  0089, findings/28); stable on Linux and on Windows.
- The cutscenes' colour stripes (maintainer, Windows): PINTH/PINTEH
  translated wrong, fixed by patch 0086 with two new instruction tests
  (findings/25 s.9); the movie frames are smooth on Linux.

## Tests run

| What | Where | Result |
|---|---|---|
| `ctest` (109 cases: 102 instruction + 2 memory layout active, 5 disabled on purpose, findings/14 s.8) | Linux, GCC 13 | **104/104 pass** |
| `ctest --preset linux-tests` with patches 0001-0095 (all suites, 128 cases, 5 disabled on purpose) | Linux, GCC 13 | **123/123 pass** (2026-12-04; EeTest.Pinth/Pinteh new, failing before 0086) |
| paraLLEl-GS mirror against the CPU GS (boot screens, intro movie) | Linux, lavapipe | with patches 0087/0088: GS memory identical at every check from the legal screens on, auto-save notice within 0.24% of pixels by at most 8 (before: mean difference up to 8.3 per channel; findings/27 s.5, s.7) |
| Native ALASD against the interpreted module, the same scripted run (boot, menus, first level) | Linux, Xvfb | the 1,299 state-changing libsd calls identical in order; stream transfers in the same per-stream shares (findings/26 s.7) |
| PS2Recomp's own `ps2x_tests` with patches 0001-0095 (built separately) | Linux, GCC 13 | **462/462 pass** (2026-12-04; new: SMODE1, native modules, COLCLAMP, Gouraud rule, texture rules; run from `ps2xTest/` or the submodule root; patch 0078 moves one test's heap bound, findings/25) |
| `ben10_audio_tests` (the SPU2 model: ADPCM, envelope, voices, mix, reverb, PCM input) | Linux, GCC 13 | **17/17 pass** (findings/23-25) |
| The same, before patches 0002-0005 | Linux | 24 passed, 8 failed (findings/14 s.5) |
| Full `ben10_poe` build, after each binding batch | Linux, GCC 13, `-O0` | compiles and links |
| Boot runs under Xvfb, sampled with gdb | Linux | moves past each bound blocker (findings/15) |
| `tools/ghidra_analyze.sh` | Linux | reproduces the same function list (20,234 identical entries) |
| Patches applied by CMake | Linux | 0001-0095 apply in order on a clean checkout of the pinned commit and give exactly the patched tree (`git apply` on a worktree); CMake resets the submodule and reapplies them all when the patch set changes (stamp file) |
| VU1 replay (`ben10_vu1_replay --sum`), 40 workloads from the first level | Linux | identical checksums before and after patch 0013 (findings/20 s.3) |
| VU replay after patches 0045-0046 (flag ring, flag results left out in blocks), 40 VU1 and 60 VU0 workloads | Linux | identical checksums interpreted, translated and translated without blocks; every flag read (cycle and value) the same interpreted and translated (findings/20 s.28) |
| GS replay (`ben10_gs_replay`), 15 s of the first level (695,840 backend calls) and random recordings (`ben10_gs_synth`) | Linux | 2, 3, 4, 6, 10 and 16 row bands give the same GS memory as PS2Recomp's GSCpuBackend on the level and on the random recordings, in repeated runs; before the fixes of findings/20 s.21, s.24 and s.44 they did not, and differed run to run |
| Windows, first level with `BEN10_ASYNC_VU1=1`, after patches 0037-0038 | Windows, MSVC, Release | builds (translated blocks included); 16.5-27 game frames per second; the VIF1 worker is no longer the limit, the GS bands are next (findings/21 s.26) |
| First level, under Xvfb | Linux | renders (screenshot 06); Ben walks with W (screenshot 07); reached from New Game too (findings/19 s.7); attacks and jumps (screenshot 09, findings/20 s.9); Omnitrix and the first fight (screenshot 10, s.10) |
| VU replay after the operand-lane and store-forwarding changes (findings/55), 40 level and 120 fight VU1 workloads, 60 VU0 workloads | Linux | identical checksums to the reference interpreter, translated and with the Core interpreter; about 18% fewer `perf` samples in the four hot VU1 blocks |
| VU replay with the lean loop bodies (`BEN10_VU1_LEAN=1`, findings/56), level, fight and VU0 workloads | Linux | identical checksums to the reference interpreter; 5.9% of lean bodies give up for the exact body; no faster than the exact bodies (+5% samples in the hot blocks) |
| Frame rate (`BEN10_FPS_LOG`) | Linux, game code `-O0` | menus: 3 fps before patch 0012, 8-9 now; first level: 1.4 before patch 0013, 4.4 now (findings/19-20) |
| Full `ben10_poe` build, `windows-release` | Windows, MSVC 17.14 | compiles and links; reaches the first level's Omnitrix tutorial (screenshot 08); 3-4 fps before patch 0012, 7 fps on the title screen after; New Game then stopped (B14, fixed since on Linux, not yet rebuilt on Windows) |
| `tools/collect_disc.ps1` (study version) | Windows | ok |

**Untested**: on Windows, `ghidra_analyze.ps1`, the repository version of
`collect_disc.ps1`, the `windows-debug` and `windows-tests` presets; the
first screen compared with PCSX2; the first level compared with PCSX2;
gameplay past the first steps.

## Unresolved

See [KNOWN_ISSUES.md](KNOWN_ISSUES.md): temporary debts T1 (interpreted
IOP) and T2 (interpreted VU), risks R10-R24.

## Next task

See [NEXT_TASK.md](NEXT_TASK.md).
