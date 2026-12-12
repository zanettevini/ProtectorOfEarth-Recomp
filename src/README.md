# src/

The port's **own** native code: what replaces, piece by piece, the parts of
the PS2 that PS2Recomp still emulates. The executable uses PS2Recomp's
`main` and runtime; every `.cpp` under `src/` is built into it (CMake
globs the folder), and game overrides register themselves with
`PS2_REGISTER_GAME_OVERRIDE`.

Today:

| File | What |
|---|---|
| `src/iop/cdarb_native.cpp` | the EE's disc reads through CDARB, done natively from `GAME.WAD` (findings/17 s.7) |
| `src/iop/pad_native.cpp` | the game's libpad (13 of its 15 functions) as the port's own code, state per port and multitap slot; PADMAN.IRX, MTAPMAN.IRX and SIO2MAN.IRX are not loaded (findings/40); `BEN10_NATIVE_PADMAN=0` for PS2Recomp's stubs |
| `src/iop/memory_card_modules.cpp` | MCMAN.IRX and MCSERV.IRX not loaded: the memory card is PS2Recomp's handlers on the EE side (findings/40); `BEN10_NATIVE_MCSERV=0` loads them |
| `src/audio/spu2/` | the port's SPU2 model, library `ben10_spu2` (findings/23): voices, ADPCM, envelope, interpolation, mixing, reverb (findings/24), the cores' PCM input (findings/25); tested by `tests/audio` |
| `src/audio/spu2_device.h`, `spu2_device.cpp` | the game's one SPU2 behind a lock, played through a 48 kHz SDL audio stream that keeps about 50 ms queued and plays up to 10% faster or slower to stay there (findings/35 s.13); `BEN10_AUDIO_DUMP=<file.wav>` writes the output to a file |
| `src/audio/spu2_memory.cpp` | the SPU2's 2 MB sound RAM (the model's), filled by the native CDARB |
| `src/iop/libsd_native.cpp`, `libsd_api.h` | Sony's libsd as native functions on the SPU2 model, answering CDARB and the Bink sound module through the IOP import hook (patches 0076, 0082) and the native ALASD through direct calls (`libsd_api.h`); `BEN10_NATIVE_LIBSD=0`, `BEN10_TRACE_LIBSD=1` (`=all` adds the polls) |
| `src/iop/alasd_native.cpp` | ALASD, the game's sound driver (voices, streams, the 10 ms tick, the status block the EE reads), as a native RPC server for SID 0x01212121 on the native libsd, with its streams read straight from the disc (D18 step 3, findings/26, patch 0085); `BEN10_NATIVE_ALASD=0` keeps the interpreted ALASD.IRX, `BEN10_TRACE_ALASD_NATIVE=1` logs its calls |
| `src/diagnostics/display_trace.cpp` | `BEN10_TRACE_DISPLAY=<first>:<last>`: the display registers (PMODE, SMODE2, DISPFB1/2, DISPLAY1/2) and CSR.FIELD after the game's VBlank handler, for those VBlanks (findings/28) |
| `src/diagnostics/alasd_trace.cpp` | with `BEN10_TRACE_ALASD` set, logs the EE's commands to ALASD (findings/22) |
| `src/diagnostics/game_debug_print.cpp` | with `BEN10_GAME_PRINT` set, replaces the game's empty debug print function (`FUN_00205600`) with a native printf, so the game's own messages appear as `[game] ...` (findings/25); off by default |
| `src/diagnostics/call_trace.cpp` | with `BEN10_TRACE_CALLS=0xADDR,...` (up to 8 game functions), logs each call's arguments, return address and `$v0` as `[call] ...` (`$v0` can mislead for functions that block and resume); off by default |
| `src/diagnostics/ram_dump.cpp` | with `BEN10_RAM_DUMP=<folder>`, writes the EE RAM to `<folder>/ram_<n>.bin` each time `<folder>/request` appears (for `tools/analyzer/ram_diff.py` and `strat_dump.py`, findings/41, 42); off by default |
| `src/diagnostics/hang_watch.cpp` | notices a freeze (the game's VBlank handler stops for 8 s) and writes `[hang]` lines and two RAM copies (`BEN10_HANG_DIR`); logs every allocation the game's sbrk refuses (findings/45, 46); `BEN10_HANG_WATCH=0` off |
| `src/gs/gs_async_backend.cpp`, `gs_async_backend.h`, `gs_async_install.cpp` | runs PS2Recomp's CPU rasteriser off the game thread, in order, behind a bounded queue, optionally in N row bands (`BEN10_GS_THREADS=N`); readers of GS memory wait for it (findings/20 s.4, s.7); a `[gs-async]` line every 10 s says where its time goes (s.21); the dispatcher polls an empty queue before sleeping (`BEN10_GS_IDLE_SPIN_US`, s.42); `BEN10_GS_SYNC=1` turns it off |
| `src/gs/native/` | the native renderer (decision D19, findings/34), library `ben10_native`: `native_recorder` (a `GSRasterBackend` recording each VBlank's primitives, uploads and CLUT loads; its CPU copy of GS memory is kept by a "GSMirror" thread), `native_renderer` (Vulkan through Granite: surfaces by GS address, textures decoded from a CPU copy of GS memory, PS2 blending, presentation), `native_install` (`BEN10_GS_GPU=native` in the game, and the hand-over of shared pictures to the window), `shaders/` (GLSL, compiled to SPIR-V at build time by glslang) |
| `src/host/` | the window's Vulkan presenter (findings/38), in library `ben10_native`: `vk_presenter` draws the picture into PS2Recomp's SDL3 window (patch 0106) through a Granite WSI swapchain, from the runtime's pixels or straight from the native renderer's GPU memory (imported images and semaphores); `shaders/` its blit shaders (GLSL, compiled to SPIR-V at build time). `BEN10_PRESENTER=sdl` leaves it out |
| `src/gs/pgs_device.h`, `pgs_device.cpp`, `pgs_mirror.h`, `pgs_mirror.cpp` | with the CMake option `BEN10_PARALLEL_GS` (on by default; library `ben10_pgs`): paraLLEl-GS, the GS on the GPU through Vulkan (D4). With `BEN10_GS_GPU=mirror` it runs beside the CPU GS: the same GIF packets, a scanout at each VBlank, and every `BEN10_GS_GPU_CHECK_EVERY` VBlanks a comparison of both GS memories (pictures in `BEN10_GS_GPU_DUMP=<folder>`); the game still shows the CPU GS (findings/27). With `BEN10_GS_GPU=show` the window shows paraLLEl-GS's scanout instead, through the runtime's host frame source (patch 0090, findings/29); paraLLEl-GS draws alone by default (`BEN10_GS_GPU=gpu`; `GpuOnlyBackend`: the CPU GS draws nothing, GS memory reads are copied from the GPU; `setUp()` in `pgs_mirror.h` runs once for both overrides; findings/31); with `BEN10_GS_GPU=record` and `BEN10_GS_GPU_RECORD=<file>` the GS's input goes to a file for `tools/pgs_compare` (findings/30). In `gpu` and `show` modes, `BEN10_GS_SSAA`, `BEN10_GS_HIRES` and `BEN10_GS_SSAA_TEXTURES` set super-sampling and the high-resolution scanout (`pgs::Options`, findings/32) |
| `src/gs/gs_texture_rules.cpp` | turns on paraLLEl-GS's texture rules in the CPU GS (patch 0095): mip levels from TEX1's level of detail, coordinates and bilinear weights in sixteenths; `BEN10_GS_TEX_RULES=none`, `sixteenths`, `mipmaps` or `all` (default) chooses (findings/30 s.8-9) |
| `src/gs/pgs_view.h`, `pgs_view.cpp` | in `ben10_pgs`: the displayed frame buffer read from a GS memory copy, picture comparison with a histogram, BMP and difference-map pictures, the recording format; shared by the mirror and `tools/pgs_compare` (findings/30) |
| `src/gs/gs_record.h`, `gs_record.cpp` | with `BEN10_GS_RECORD=<file>`, records GS memory and every GS backend call for `tools/gs_replay` (findings/20 s.21); off by default |
| `src/overrides/draw_wait.cpp` | the game's frame wait loop (`FUN_0012e580`) natively, with a 1024-cycle time step per turn instead of 32 (findings/20 s.8); `BEN10_DRAW_WAIT_STEP` |
| `src/overrides/bink_wait.cpp` | the movie player's frame wait loop: each "next frame not due yet" from the Bink wait function (`FUN_001aa828`) charges 0.25 ms of PS2 time, so the timer, VBlank and the movie's sound advance as on the PS2 (findings/25 s.4 item 9; `BEN10_BINK_WAIT_STEP`) |
| `src/overrides/iop_module_unload.cpp` | the game's IOP module stop and unload calls (`0x001C9F88`, `0x001CA190`), done by the runtime instead of through the loader's RPC server, which is never published; the movie player calls them after each movie (findings/25 s.8) |
| `src/saves/save_location.cpp` | memory cards in `game/saves/` (or `BEN10_SAVE_DIR`) instead of directly next to the ELF, copying old cards there on first run (findings/18 s.14) |
| `src/settings/settings_file.cpp` | `ben10_poe.ini`: the options as `name = value` lines (short names or `BEN10_...`), set as environment variables before the port reads them; the environment wins; a commented default is written next to the executable when none exists (docs/01-building.md s.6) |
| `src/settings/live_settings.cpp` | library `ben10_settings`: every option as one list (name in the file, variable, label, choices, default), the "appliers" that change an option while the game runs, saving changes into `ben10_poe.ini` (findings/41, 44) |
| `src/menus/pause_pc_settings.cpp` | the "PC Settings" item in the game's pause menu: patches the loaded pause script (strat bytecode) at each pause with an item, a case that spawns the options screen's bars and calls the screen every frame through the game's native-call opcode, and three empty `ass_Pc*` script functions replaced by the port's (findings/42, 44); `BEN10_PAUSE_PC_SETTINGS=0` leaves the menu as it is |
| `src/menus/pc_settings_screen.cpp` | the PC Settings screen, drawn with the game's own text functions, layout, script globals and menu sounds; reads the controller, changes and saves the options (findings/44) |
| `src/menus/guest_ram.h` | the port's corner of guest RAM (`0x000C0000`-`0x000FFFFF`) for script blocks and text objects, and guest memory helpers through the runtime's accessors (findings/42 s.5) |
| `src/vu/async_vu1_install.cpp` | on by default (`BEN10_ASYNC_VU1=0` turns it off, D15): VIF1 and the VU1 programs run on a worker thread beside the game thread (patch 0034, findings/21 s.22, findings/20 s.41); `BEN10_ASYNC_VU1_CYCLES=N` adds an EE-cycle limit for completion, checked at every EE time-slice end (patch 0097); 300,000 cycles by default with `BEN10_60FPS` (findings/35 s.7); with `BEN10_60FPS` also decoupled completion (patch 0098, `BEN10_ASYNC_VU1_DECOUPLED`, findings/35 s.10) and, with the native renderer, one frame of slack at the VBlank (patch 0101, findings/35 s.13) |
| `src/vu/vblank_slack.h` | `vblankSlackOn()`: one frame of VIF1/VU1 slack at the VBlank, on with `BEN10_60FPS`, the native renderer and decoupled completion (`BEN10_VBLANK_SLACK=0` turns it off); the native renderer then presents one VBlank late (findings/35 s.13) |
| `src/vu/vu1_native.h`, `vu1_native_resolver.cpp`, `vu1_native_install.cpp` | translated VU code (D14 phase 1, findings/21): the tables `tools/vu1_translate` generates into `generated/vu1/`, the resolvers that match them to the VU1 and VU0 code memory pair by pair (s.19), and the override that installs them (`BEN10_VU1_NATIVE=0` turns both off, `BEN10_VU0_NATIVE=0` only VU0, `BEN10_VU1_BLOCKS=0` the translated blocks, s.24) |
| `src/vu/vu_coverage.h`, `vu_coverage.cpp` | the `[vu-native]` line printed every 10 s with the frame-rate log: how many VU1 and VU0 calls went to translated code and how many pairs still ran in the interpreter, with the busiest PCs (findings/21 s.27) |
| `src/diagnostics/frame_rate.cpp` | with `BEN10_FPS_LOG` set, logs the game's finished frames per second to stderr (`[fps] ...`), to measure speed; with `BEN10_FPS_TRACE=N` too, prints N frame events (VBlank, VIF1 DMA end, logic tick, the functions in `BEN10_FPS_TRACE_FUNCS`) with the frame flags and EE cycles (findings/35 s.6); off by default |
| `src/overrides/frame_rate_60.cpp` | with `BEN10_60FPS=1`, the levels get the menus' frame-rate settings (flip every VBlank, 1/60 s logic step), and the port's own fallback to 30 fps when the PC cannot keep up (`BEN10_60FPS_FALLBACK=0` turns it off, for tests; findings/35); script waits kept in seconds (s.12) and the ground distance of rising objects halved, so a jump leaves the ground as at 30 (s.14); off by default |
| `src/overrides/widescreen.cpp` | with `BEN10_WIDESCREEN=1`, the game's own 16:9 mode: its settings flag set where the game reads it, the console's TV type 16:9 (`sceScfGetAspect`), the picture shown at 16:9 and 4:3 movies at 4:3; without it the picture is shown at 4:3 (`BEN10_ASPECT=source` for the pixels' 10:7; findings/36) |
| `src/overrides/second_player.cpp` | with `BEN10_PLAYER2=1` (settings: `player2 = 1`), a second host gamepad is the controller in port 1 for the game's co-op (patch 0104); off by default |
| `src/overrides/vibration.cpp` | the game's two motors (`scePadSetActAlign`, `scePadSetActDirect`) on the player's gamepad rumble through SDL3 (findings/39); `BEN10_VIBRATION=0` off |
| `src/input/players.h`, `players.cpp` | players 1-4: where the game sees each (port, multitap slot), which host gamepad (and the keyboard for player 1) drives it, its DualShock 2 frame and its rumble (findings/40); `BEN10_PLAYERS`, `BEN10_PLAYER<n>_GAMEPAD` |
| `src/diagnostics/key_log.cpp` | with `BEN10_KEY_LOG` set, logs the mapped keys the host (SDL3) sees as held and the window focus (`[keys] ...`), to diagnose keyboard input (findings/20 s.16); off by default |
| `src/diagnostics/sample_profiler.cpp` | Windows only: with `BEN10_PROFILE` set (to an output file, or `1` for `profile.txt`), samples the game thread's call stack about every millisecond (`BEN10_PROFILE_THREAD` picks another named thread); `tools/perf/win_profile.py` reads it with the build's `ben10_poe.map` (findings/21 s.7); off by default |

Each subject goes in its own folder once it exists, as in Mind over Recomp,
for example:

| Folder (planned) | What |
|---|---|
| `src/iop/` | native services that answer for the IOP modules (findings/10) |
| `src/vu/` | VU microprograms translated at build time (findings/11) |
| `src/gs/` | the Vulkan renderer |
| `src/input/`, `src/audio/`, `src/saves/` | pads (SDL3), sound, saves on the PC |
| `src/overrides/` | game functions replaced with native code, by address |

Every time a piece becomes code here, update `tools/native_progress.py` and
run `python3 tools/native_progress.py --readme` (AGENTS.md s.6).
