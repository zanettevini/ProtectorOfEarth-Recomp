# Findings: what is known so far

Reverse-engineering notes about the game and the port, one file per
investigation, in the order they happened. Like almost all of the project,
they were written with an AI assistant; every conclusion was checked with
tools (readelf, Ghidra, the recompiler itself, tests), and the wrong turns
stay in the text because they are part of how the answer was found.
Corrections are welcome.

Findings 01-13 were written in the study phase, before the repository
existed: an extraction folder or "study folder" there corresponds today to
`game\` and `out\disc\` (see docs/01-building.md).

Each file is one investigation. Look here before investigating something
again. Format of each finding: see [AGENTS.md](../../AGENTS.md) s.3.

| # | Subject | State |
|---|---|---|
| [01](01-ps2recomp.md) | PS2Recomp: what it does, what is stubbed, licence, fit with the master prompt | study, later checked against the code |
| [02](02-reference-projects.md) | PS2 ports already done with PS2Recomp (Gitaroo Man, DBZ BT2, DBZ BT3) and what to copy from them | study |
| [03](03-the-game.md) | The game: versions, serials, Quantum3 engine, `GAME.DIR`, debug options | study + disc confirmed |
| [04](04-ps2-hardware.md) | Map of the PS2 hardware and what each part demands from the runtime | study |
| [05](05-vulkan-renderer.md) | Vulkan renderer options for the GS (paraLLEl-GS and alternatives) | study |
| [06](06-master-prompt-conflicts.md) | Where the master prompt conflicts with what the other ports do | decided (temporary) |
| [07](07-phase0-environment.md) | Phase 0: development environment and what is missing | measured |
| [08](08-tools.md) | Tools: Ghidra + EE extension, PCSX2 as a reference, ISO extraction | study |
| [09](09-executable.md) | The `SLUS_216.61` ELF: layout, sections, instruction distribution, hardware, strings, `ass_*` API | measured |
| [10](10-iop-modules.md) | The disc's 15 IRX, the 8 the game loads, `IOPRP300.IMG` | measured |
| [11](11-vu-microprograms.md) | VU microprograms in `.vutext` and the `.DVP.ovlytab` table | measured |
| [12](12-ghidra-analysis.md) | Headless Ghidra: 4,420 functions, the script API table (1,586), the 20 KB data region | measured |
| [13](13-first-recompilation.md) | First recompilation with PS2Recomp: 0 unsupported instructions, the C++ compiles (sample) | measured |
| [14](14-repository-build-and-tests.md) | Repository, full build (links), per-instruction tests; 4 translator bugs fixed | measured |
| [15](15-first-boot.md) | First boot: Sony libraries identified by RPC SID and bound to runtime handlers, one blocker at a time | in progress |
| [16](16-game-dir-and-wad.md) | `GAME.DIR` / `GAME.WAD`: the index layout (423 entries of 72 bytes), sector-aligned archive, what is inside | measured |
| [17](17-cdarb-and-alasd.md) | The game's IOP modules: CDARB (disc streaming, SID 0x01212122) and ALASD (sound engine, SID 0x01212121); CDARB's RPC table; what a native replacement needs | in progress |
| [18](18-memory-card-and-menus.md) | The memory card library (libmc, XMCSERV numbers) bound; title screen and menus; two function-list gaps (a split switch, an empty virtual method); the first level: black models (VU1 MAX), VF0 writes, the game's software skinning (PROT3W, VU0 macro memory ops); the level renders; the keyboard drives the left stick | in progress |
| [19](19-windows-build-and-speed.md) | The first Windows (MSVC) build; a frame-rate counter; the EE and the IOP numbered the disc differently, so CDARB retried a failed audio read ~2,000 times a second (patch 0012); the software GS renderer is now the bottleneck; New Game stopped at a switch resumed through a narrower entry (fixed in the Ghidra export); in the level the VU1 interpreter is the largest cost (patch 0013 speeds it up) | in progress |
| [20](20-vu1-census-and-gs-thread.md) | VU1 census of the first level (group F, the hot resume PCs); an offline VU1 replay with checksums; a faster VU interpreter with identical results (patch 0013); the GS rasteriser on its own thread and in row bands; the frame wait loop with a longer time step; the first level at about 4.4 fps | in progress |
| [21](21-vu1-translation.md) | The VU microprograms translated at build time from `.DVP.ovlytab` (D14 phase 1): one C++ function per instruction pair running the interpreter's own step with the pair decoded as a constant; same checksums as the interpreter; the next phases | in progress |
| [22](22-audio-alasd.md) | Why the game is silent (nothing models the SPU2); the audio driver ALASD: its 17 RPC functions and the batch, the EE side, memory heaps, voice and stream records, the 10 ms tick that turns voice changes into libsd parameter lists; a command trace (`BEN10_TRACE_ALASD`); what a native replacement needs | in progress |
| [23](23-spu2-model-and-native-libsd.md) | The port's own SPU2 model (ADPCM, gaussian interpolation, envelope, volume slides, loop flags, core mixing; 12 tests); libsd answered natively through an IOP import hook (patch 0076); the game makes sound (title, menus, first level), not yet checked by ear | in progress |
| [24](24-spu2-reverb.md) | The SPU2 reverb: how the game sets it (ALASD init, SetReverb from `FUN_001eb728`), libsd's presets and effect area (LIBSD.IRX matches PS2SDK's table), the reverb in the model (half-rate, resampling filters, reflections, combs, all-pass); 3 tests | in progress |
| [25](25-bink-movies.md) | The Bink movies were skipped: the player's IOP sound module (heap, `sceSifLoadModuleBuffer`, `start(argc, argv)`, EE-to-IOP SIF commands, `_wmemset`, `isceSifSendCmd`), its command protocol, the cores' PCM input (`sceSdBlockTrans`) in libsd and the SPU2 model, COP0 Count, the frame wait loop's PS2 time, the module's stop and unload after the last movie; 3 tests | logos play with picture and sound on Linux; cutscenes and Windows untested |
| [26](26-alasd-native.md) | ALASD, the sound driver, as the port's own code (D18 step 3): its records, functions by `.text` offset, the tick, streams, the status block; a native RPC server and disc reads for IOP services (patch 0085); compared with the interpreted module call by call (1,299 state-changing libsd calls identical) | done on Linux; Windows untested |
| [27](27-parallel-gs-mirror.md) | paraLLEl-GS (D4 step 1): licence (LGPL-3.0+), how BT2 Recomp feeds it, where GIF data and the privileged registers pass in the runtime; built behind `BEN10_PARALLEL_GS` and run beside the CPU GS as a mirror (`BEN10_GS_GPU=mirror`) with pixel and memory comparisons; on lavapipe the comparison found two CPU GS bugs, dithering and where pixels are sampled (patches 0087, 0088), after which the boot screens match byte for byte | in progress; Windows/AMD untested |
| [28](28-interlace-presentation.md) | The picture jumping one line at 60 Hz: the game runs in interlaced FIELD mode with full frames and the anti-flicker merge; the host doubled one field's lines per VBlank; now shows the whole frame (patch 0089); `BEN10_TRACE_DISPLAY` logs the display registers | done; confirmed on Windows |
| [29](29-parallel-gs-show.md) | paraLLEl-GS draws the window (D4 step 2): where the window's picture comes from, a host frame source in the runtime (patch 0090), `BEN10_GS_GPU=show` (scanout read back at each VBlank, newest frame to the window, CPU GS still answering readbacks and events) | in progress; Windows untested |
| [30](30-gs-rules-cpu-vs-gpu.md) | The CPU GS and paraLLEl-GS compared offline: recordings of the GS's input (`BEN10_GS_GPU=record`), `tools/pgs_compare` (replay into both, seeded windows), synthetic scenes; Gouraud colour rule fixed (patch 0094); texture rules switchable (patch 0095) and on by default after the real-GPU mirror (mipmaps, sixteenths: the level from 10-15% of pixels differing to 0.5-1.7%, menus to 0%); fog left open | in progress |
| [31](31-parallel-gs-alone.md) | paraLLEl-GS draws alone (D4 step 3): the game reads no GS memory back and waits on no GS event up to the first level; `BEN10_GS_GPU=gpu` with a backend that draws nothing and copies GPU memory for CPU reads; works on Windows through the first level, a movie, a save and a load; the default since 2026-12-05 (s.6) | works |
| [32](32-higher-resolution.md) | Higher resolution and anti-aliasing: paraLLEl-GS's super-sampling (`BEN10_GS_SSAA`) and high-resolution scanout (twice the PS2's, 1280x896); the game copies its 3D through a render target, so super-sampled render textures are needed; the window grows with the picture, bilinear scaling, `BEN10_WINDOW`, `BEN10_FULLSCREEN`, F11 (patch 0096); off by default | works on Linux; Windows untested |
| [33](33-gs-usage-census.md) | What the game asks of the GS, for a native renderer (D19): `ben10_pgs_compare --census` and `--passes`; PSMCT32 buffers, five blend equations, two alpha tests, PSMT8/PSMT4/PSMCT32 textures, no fog or lines; one frame's passes (a depth clear drawn as colour, the 3D, an alpha clear, copies, the display copy into a 16-bit buffer) | done for the first level |
| [34](34-native-renderer.md) | The native renderer (D19): recorder backend, Granite/Vulkan renderer with surfaces by address, the game's depth-clear and copy tricks, textures from a CPU copy of GS memory, PS2 blending and alpha test, 16-bit dithering, CRT presentation; `BEN10_GS_GPU=native`, `BEN10_NATIVE_SCALE`; checked against the CPU GS with `pgs_compare --native`; tiled render targets above 1x (Heatblast's black hands) fixed; tools `BEN10_NATIVE_SCALE_FROM`, `BEN10_NATIVE_PIXEL` | works on Linux; Windows: 30 fps at scale 1-4 with SSAA |
| [35](35-frame-rate.md) | How the game paces its frames: a flip interval per mode (1 VBlank in the menus, 2 in the levels), a time step of interval/60 s for the logic, a late-frame rule that halves the rate and doubles the ticks; `BEN10_60FPS=1` gives the levels the menus' settings; each VIF1 transfer ended only at a VBlank (two per frame, 30 fps), fixed by a delivery limit checked at time-slice ends (patch 0097); the port's own fallback to 30 fps; on Windows 60 in quiet parts, 30 in fights (VU1 work) | Windows: works, fights fall back; game speed untested |
| [36](36-widescreen.md) | Widescreen: the game's own complete 16:9 mode (3D aspect x4/3, 2D x3/4, HUD, menus, movies), keyed by a settings flag no code sets and the console's TV type (`sceScfGetAspect`); `BEN10_WIDESCREEN=1` sets both, shows the picture at 16:9 and 4:3 movies at 4:3; without it the picture is now shown at 4:3 (patch 0102) | works on Linux; Windows untested |
