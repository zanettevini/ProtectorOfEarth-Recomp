# Next task

## For the agent

**Release 0.1.0 by 2026-12-20 (the maintainer's plan, 2026-12-16).** A
setup kit (decision D20): the launcher (`launcher/`) builds the port from
the player's disc. Done: the function list versioned (`data/`), the
launcher (disc, tools through winget, source, build, play, updates), the
release workflow (`.github/workflows/launcher.yml`), README and
CHANGELOG; the Windows path checked under Wine with stand-in tools
(detection, the vcvars environment, CMake/Ninja/link.exe, the build
phases; not the junction, winget or a real compiler). Also done: the
version in the window's title and log, the fast VU math option
(findings/57, to be measured in a fight on Windows with it on and off).
Also done (findings/63): Skip Intro Videos; the launcher's Settings tabs (Game, Experimental) from one option table shared with the game.
Also done (findings/62): the idle mouse cursor hides, the controls are remappable (the launcher's Controls page); Fast VU Math is on by default (D22). To check on Windows: the cursor, a remapped key and a gamepad on the Controls page.
Also done: the launcher's new window (side rail, banner, cards; `launcher/src/ui.cpp`), checked on Linux in every state with `-DLAUNCHER_PREVIEW=ON`, not yet on Windows (the dark title bar, Segoe UI for other scripts, DPI scaling).
To do: the launcher run end to end on Windows by the maintainer (a MinGW
build was sent for it); the Windows confirmations of
B27/B29/B30 and the playthrough logs (B30, the Hoover Dam HUD and pause
menu, is fixed on Linux by patch 0114: DMA chains are no longer cut at
4096 tags, findings/60; B29, the scenery that vanished in Crater Lake and
the third level, is open: check first whether a chain was cut there); 0.1.0 released on 2026-12-20 (VERSION.txt, tag v0.1.0). 0.1.1 (the launcher fix only, findings/69) was released from the branch `release/0.1.1`. The bug report relay
is published and a report from the Windows launcher reached the Discord
channel (D21). **0.1.3 is released (2026-12-31; D24, findings/84) with the finished program, made on Windows with the packing tool; installing it there from the release works (the maintainer); to check: a PC without the build tools, and the update to the next version. The game has been played from start to end by the maintainer.** **Smooth Motion knows the meshes by their address (findings/85, patch 0129), not yet seen in the game: read the `names:` part of the `[smooth]` line (findings/85 s.5); then particles and a shorter, steadier delay (s.6).** **Now:** after 0.1.0, performance toward 144 fps: the lean VU1 loops are in (findings/68; Windows to check and measure), cheaper VU0 calls, scheduler, sound and IOP and a better 60/30 rule are in (findings/70-73). Measured on Windows: 59.9 fps in the Oil Derrick fight, no fallback, and in six more levels (findings/74 s.6-7). The single long frames seen there are gone in five more levels (findings/75 s.7; causes in findings/75, 76). 0.1.2 is released (tag `v0.1.2` on `main`). Still to play: Space Needle and Mount Rushmore (level 32), reading `[hitch]` (findings/77), `[gs-native] pipeline made while drawing` (add its keys to `commonPipelines()`) and `[disc]`. Since 0.1.2: the renderer thread went from 11-12 to 2.7 ms a frame in Oil Derrick (findings/79, 80 s.9), 59.9 fps, and that session's three long frames were a controller leaving and coming back (findings/81, fixed by patch 0127; a controller connecting at the start no longer costs a frame on Windows; to check: one leaving and coming back in a level). The memory card is the port's own (findings/78): saving and loading confirmed on Windows, so no PS2 piece is emulated any more (28 of 28). More than 60 fps: Smooth Motion (findings/82, D23), pictures between the game's frames, is in and off by default; played on Windows (305 to 950 pictures a second, the game at 60.0); its first matching tore and stretched triangles, the second (findings/82 s.7) is to be seen in the game: groups of equal enemies, camera shake, particles; `BEN10_SMOOTH_SAVE=logs/motion` for the worst frames. The game's own threads no longer limit the picture's rate. Anti-aliasing: SMAA (`antialiasing = smaa`, findings/83) instead of 4 or 16 times the pixels, costs 0.2 ms on Windows, two levels at 60.0. Smooth Motion leaves the GPU to the game first, judged by whether the GPU is late (findings/83 s.6: its second version, to be seen on Windows: 144 of 144 pictures, no `[smooth] the GPU does not keep up` with SMAA). the results screen's black bar (B32: the CPU GS renderer and 1x/2x checks, findings/65 s.4); Close Gaps on by default once the Oil Derrick sea is understood (findings/65 s.11). **Before (Windows,
findings/61):** Mount Rushmore again with the same profile
(`BEN10_PROFILE`) to measure the VU0 call changes (rounding through
MXCSR, patch 0115) and to check the new 60/30 switch (patch 0116); the
new log sections and summaries. Then: the translated VU0 blocks could
take the fast VU math path (findings/57); the
`[VU1 reserved lower] pc=0x370` line in the logs. Each later release:
raise `launcher/REQUIRED_LAUNCHER.txt` to the new version only if the
launcher's own work changed (D20); otherwise launchers already out update
to it with "Update now".

**Playable from start to end (the maintainer's goal, 2026-12-13).** The
first run to the Area 51 boss had no crash or freeze until the boss,
which froze the PC: the native renderer's render targets filled the
GPU's memory (findings/51 s.1). Now: a memory budget with reuse of the
least recently used targets, no crash on a failed allocation, the native
renderer as the default (s.3). **Now (Windows):** the boss again; the
`[gs-native] new colour surface ...` lines the boss writes tell which
effect makes the targets. The slowdowns with many effects: the VIF1
worker is saturated (findings/51 s.2); the GS front end now runs on its
own thread (s.4, patch 0111: a full rebuild), to be measured in the same
fights. The next run (findings/52): the VIF1 worker
still saturated in effect-heavy stretches (33-44 fps for six minutes of
one level); the GS queue push, UNPACK and the FMAC zero sums are now
cheaper (patch 0112), to be measured. **Next (toward 144 fps):** the lean
VU1 translation, planned in findings/54 (the timing the hot loops depend
on is modelled at build time, not dropped): step 1, the translator's
lean-block analysis, is done (findings/55: the four hot loops qualify);
two host stalls in the hot blocks fixed on the way (about 18% fewer
samples there, to be measured on Windows). Step 2 (findings/56) built
lean bodies for the loop blocks: exact, but no faster (the FMAC checks are
the cost), so they are off. Open decision: an optional non-exact VU math
mode (1.6x in those blocks), or cheaper exact checks, or other
bottlenecks first (a Windows profile of the latest build).

**60 fps** ([findings/35](findings/35-frame-rate.md)): `BEN10_60FPS=1`.
Works on Windows since patch 0097: 60 fps in menus and quiet parts, the
port's fallback to 30 in fights (VU1 work limits it, s.8). The report
that the character sometimes would not move left at 60 fps (controller,
random moments, not at 30) is set aside by the maintainer for now. The
maintainer's goal: 60 fps everywhere without falling back, then
widescreen. Done: a quicker fallback (20-VBlank window); the profile of
a fight (s.10) and four changes: decoupled VIF1 completion (patch 0098),
the recorder's GS memory on its own thread, GIF FQC (0099), the IOP in
batches (0100). The maintainer's run after these: mostly 60, short dips
to 50-57 with the sound breaking up (s.13). Then one frame of VIF1/VU1
slack at the VBlank with the native renderer presenting one VBlank late
(patch 0101, `BEN10_VBLANK_SLACK`) and audio rate adaptation (s.13).
The maintainer's run after that: 60 everywhere except one 5 s stretch at
53-55, sound good, no added input delay. The triple jump at 60 fps: a
ground-distance check in the player's script (s.14), fixed on Linux.
The jump at 60 fps confirmed on Windows (the maintainer, 2026-12-09).
Widescreen (findings/36): the game's own 16:9 mode turned on with
`BEN10_WIDESCREEN=1`; works on Linux. The maintainer's widescreen run at
3x scale with 2x2 anti-aliasing dipped to 45-60: the renderer's copy back
of every picture was the limit (findings/35 s.16). The picture is now
shown straight from the GPU (findings/37): 60 VBlanks a second on
Windows. The window then moved from raylib (OpenGL) to SDL3 with a
Vulkan swapchain (findings/38, patch 0106; Linux-tested). **Now
(Windows):** a full rebuild (SDL3 is downloaded at configure time), then
`run-profile-widescreen-60fps.bat`: the `[host] presenter: ...` and
`[gs-native] presentation: ...` lines, the VBlank rate, GPU use, the
keyboard, the gamepad, the sound, F11 and resizing the window; then
`run-widescreen-1080p-60fps.bat` (menus, the level, the movies, the
HUD); then the rest of the road to a first release: the whole game from
start to end (B18 at the third level), saves as files, controller
options, packaging. Done on Linux: the settings file `ben10_poe.ini`;
an optional second gamepad for player 2 (`BEN10_PLAYER2`, patch 0104);
recycled DMA chain buffers for the 60 fps dips (patch 0103); vibration
(findings/39); libpad as the port's code with players 1-4 as a base for
four players, and five fewer IRXs (findings/40); "PC Settings" as a real
item of the game's pause menu with a screen in the game's style, its
bars and sounds; the ImGui menu over the game removed (findings/42, 44).
**Now (Windows):** Area 51 past its first "Loading" with patch 0107
(the freeze of KNOWN_ISSUES B18, findings/45); skipping the intro
movies with Cross (B25: the `sceGsSyncPath` crawl, `gs_sync_path.cpp`,
findings/47; a `[gs-sync]` line names the path if it waits again) and
the random freezes of B26 (native stubs that did not return to `$ra`,
findings/48: the Area 51 ladder freeze of findings/46 too); the movies'
sound with the native Bink module (findings/48); then in a level: pause, "PC
Settings", each section, a change (each takes effect at once now, the
Renderer included: findings/49), "Accept Settings", and Triangle out;
a profile of the first level's fights with `run-profile-60fps.bat` after
patch 0110 (findings/50 s.4-5), the input for the unlocked frame rate
(findings/50 s.6);
with a gamepad too. Open for the
controllers: button remapping; the game's own four-player logic
(findings/40 s.5). Packaging needs a decision first: the
build needs Ghidra's function list of the game (`functions.csv`), which
is not in the repository (AGENTS.md s.2); every player would have to run
Ghidra, or the list would have to be published.

**Current work: the native renderer (decision D19).** The game's
primitives drawn as Vulkan triangles (through Granite) at any resolution, as a
`GSRasterBackend` in `src/gs/native/`. Done: the census of what the game
asks of the GS ([findings/33](findings/33-gs-usage-census.md)); steps 1-3
on Linux ([findings/34](findings/34-native-renderer.md)): recorder,
renderer, textures, the game's buffer tricks, presentation;
`BEN10_GS_GPU=native` with `BEN10_NATIVE_SCALE`, `BEN10_NATIVE_SSAA`,
`BEN10_NATIVE_MIP_BIAS`, `BEN10_NATIVE_SHARP`, `BEN10_NATIVE_FULL_COLOUR`;
mipmaps; at 1x within 0.08% of the CPU GS's pixels (more than 8 off) in
the first level. On Windows (AMD) 30 fps at scale 1, 3 and 4 with
`BEN10_NATIVE_SSAA=2`, the game never waiting (findings/34 s.5). Above 1x
tiled render targets were clamped (Heatblast's black hands, s.6): fixed.
**Now (Windows):** the picture after that fix, other black patches.
Done: widescreen through the game's own mode (findings/36); the picture
shown from a shared image instead of the copy back (findings/37,
Windows untested). **Next:** the default. paraLLEl-GS's higher resolution (findings/32) stays
available meanwhile.

0. **Now: native audio (decisions D18, D12; KNOWN_ISSUES B17).**
   Steps 1 and 2 of D18 are done ([findings/23](findings/23-spu2-model-and-native-libsd.md)):
   the port's SPU2 model (`src/audio/spu2`, `ben10_audio_tests`) and libsd
   answered natively through patch 0076; the game makes sound on Linux
   (dumped with `BEN10_AUDIO_DUMP=<file.wav>`). First listening on Windows:
   left only, short effects missing or cut; both fixed on Linux (patch 0077,
   the SPU2 on the IOP's clock; findings/23 s.7); the maintainer reports
   the sound good on Windows. Reverb added (findings/24); the maintainer
   reports it working (2026-12-02). The Bink movies were skipped
   (KNOWN_ISSUES B21, findings/25): fixed through patches 0078-0084, an
   `isceSifSendCmd` binding in `ben10_poe.toml`, the cores' PCM input
   (`sceSdBlockTrans`) in libsd and the SPU2 model, and the frame wait
   override `src/overrides/bink_wait.cpp`; on Linux the logos now play
   with picture and sound. After the last movie the game stopped in the
   module loader's bind: fixed by `src/overrides/iop_module_unload.cpp`
   (findings/25 s.8). D18 step 3 done on Linux
   ([findings/26](findings/26-alasd-native.md)): ALASD is the port's own
   code (`src/iop/alasd_native.cpp`, patch 0085); from boot to the first
   level its 1,299 state-changing libsd calls match the interpreted
   module's call by call, and the music streams read the disc natively.
   **Now:** the maintainer runs codegen and a full clang-cl build (patch
   0085 resets the submodule), then checks the logos, skipping them, the
   cutscene after New Game, and the sound in the menus and the first level
   (`BEN10_NATIVE_ALASD=0` gives the interpreted driver for comparison).
   D4 step 1 done on Linux ([findings/27](findings/27-parallel-gs-mirror.md)):
   paraLLEl-GS builds behind `BEN10_PARALLEL_GS` and runs beside the CPU
   GS (`BEN10_GS_GPU=mirror`), comparing their pictures; on lavapipe the
   boot screens and the movie now match byte for byte, after two CPU GS
   fixes the comparison found: dithering (patch 0087) and where pixels
   are sampled (patch 0088; findings/27 s.7). **Now (same Windows build):** configure with
   `-DBEN10_PARALLEL_GS=ON`, run the mirror on the AMD GPU (KNOWN_ISSUES
   R2) through the menus and the first level, and send the `[gs-gpu]`
   lines and the pictures, and look at the CPU GS's picture with patches
   0087/0088 (text, menus, the level). On Windows (2026-12-04, without
   the mirror: the variable was set in another window and did not reach
   the game) the colours and text looked right, the paraLLEl-GS option
   built with clang-cl, and the game held 30 fps; the picture jumped one
   line at 60 Hz, fixed by patch 0089 (findings/28), confirmed. Then the
   mirror on Windows (findings/27 s.8): it runs on an AMD RDNA2 GPU at 30
   fps without holding the game back; in 3D, 12-16% of the pixels differ,
   almost all by one 5-bit step. The
   maintainer played the first level on
   Windows: the cutscenes run well but had colour stripes, fixed by patch
   0086 (PINTH/PINTEH, findings/25 s.9); to check in the next Windows
   build (full rebuild: the patch set changed). D4 step 2 built on
   Linux ([findings/29](findings/29-parallel-gs-show.md)): with
   `BEN10_GS_GPU=show` the window shows paraLLEl-GS's picture (patch 0090,
   a host frame source in the runtime); the CPU GS stays the default.
   Since then (Linux): SMODE1 from the runtime's `SetGsCrt` (patch 0091),
   COLCLAMP 0 in the CPU GS (patch 0093), ALASD.IRX no longer loaded
   with the native driver (patch 0092), and an asynchronous readback
   option (`BEN10_GS_GPU_READBACK=async`).
   **Now (Windows, full rebuild: the patch set changed):** run with
   `BEN10_GS_GPU=show` on the AMD GPU through the menus and the first
   level; check the picture (3D, text, cutscenes, no line jump), the
   frame rate, the sound (ALASD.IRX is no longer loaded) and the
   `[gs-gpu]` lines (`shown: ... uploaded by the window`, `readback
   (wait): mean wait ...`); then once more with
   `BEN10_GS_GPU_READBACK=async` to compare the waits and the feel; and
   the mirror (`run-mirror.bat`) through the first level's fights, to
   compare the `check` lines with findings/27 s.8 (12-16% differing in
   3D before patch 0094; findings/30 has the offline numbers).
   Done on Windows (findings/29 s.5b, findings/30 s.7b): show mode at
   30 fps, readback waits about 2 ms, async felt the same (default stays
   `wait`); the mirror still finds 12-17% of the level's pixels differing,
   paraLLEl-GS mostly one step darker over textured surfaces. **Next:**
   repeat the bilinear-rule experiment of findings/30 s.6 against the
   real GPU (an A/B switch in the CPU GS), then D4 step 3.
   The switch exists (patch 0095, `BEN10_GS_TEX_RULES`, findings/30 s.8;
   on lavapipe mipmapping removes the large differences). **Now
   (Windows, full rebuild):** the mirror through the first level four
   times, with `BEN10_GS_TEX_RULES` unset, `sixteenths`, `mipmaps` and
   `all`; compare the `check` lines; make the rules that win the CPU GS's
   default (a patch that turns them on and updates the tests).
   Done (findings/30 s.9): with both rules the level differs in 0.5-1.7%
   of pixels (was 10-15%), the menus in 0%; both are the port's default
   now (src/gs/gs_texture_rules.cpp; PS2Recomp's default stays off).
   **Next:** D4 step 3 (paraLLEl-GS answers the game's readbacks and
   events; the CPU GS off).
   Built ([findings/31](findings/31-parallel-gs-alone.md)): `BEN10_GS_GPU=gpu`.
   **Now (Windows, quick rebuild: port code only):** play with
   `run-gpu.bat` through the first level, a movie, a save and a load;
   check the picture, the frame rate, the CPU use against `run-clang.bat`,
   and the `[gs-gpu]` lines (`GPU memory copied for the CPU side`,
   `direct writes not seen by the GPU`). Then decide whether the GPU GS
   becomes the default.
   Done on Windows (findings/31 s.4b): 30 fps steadier than the CPU GS,
   0 GPU waits, 0 copies, 0 direct writes; picture right (3D, text,
   movies, save menu). CPU time against the CPU GS not compared yet.
   Done: paraLLEl-GS is the default (findings/31 s.6, D4 step 4).
   **Now (Windows):** `git pull`, `cmake --preset windows-clang` (the
   option is on by default now), `build-clang.bat`, run with
   `run-clang.bat` (no GS variable): the log must say "paraLLEl-GS draws
   alone". **Next, in order:** ~~measure the CPU time saved~~ (findings/31 s.4c:
   0.6 cores against 4.3); a lighter GS
   frontend when the GPU draws alone; ~~options (higher resolution through
   paraLLEl-GS's super-sampling, off by default)~~ built on Linux
   ([findings/32](findings/32-higher-resolution.md), patch 0096):
   **now (Windows, full rebuild: the patch set changed)** run with
   `BEN10_GS_SSAA=8` (and 16) and `BEN10_FULLSCREEN=1`; check the frame
   rate, the `[gs-gpu] picture:` line, and the menus, movies, HUD and the
   first level for anything wrong at 1280x896; then 60 fps (how the game
   paces its 30 fps); B18 (the third level);
   the IOP modules still interpreted (pad, multitap, SIO2, memory card). **Then:** D4 step 3 (paraLLEl-GS answers readbacks and
   events; the CPU GS off).
   Earlier VU history: the complete VU block rewrite (findings/21 s.30,
   steps 1-8 of D17); steps 1-6 done (s.31-34), step 8 started (s.35-38).

1. **Next: faster translated VU code (decision D14, findings/21 s.11).**
   Windows after patches 0045-0063 (findings/20 s.41): the first level
   runs at the game's own 30 fps almost all the time, in a fight with
   several enemies too; dips to 24-28 when
   the EE waits for the VIF1 worker, which is the first limit again
   (translated VU1 code 40%, interpreter helpers 10%, XGKICK/GIF 11%),
   then GS band 0. The maintainer's target (25-30 fps) is reached.
   VIF1/VU1 on the worker thread is now the default (D15;
   `BEN10_ASYNC_VU1=0` turns it off).
   Two full levels on Windows (s.43): the first level runs 21-27 fps
   for most of its length, limited by the GS (producers held by the
   queue limit 30-60% of the time); the second ran too fast (VBlank
   catch-up, fixed by patch 0064). With `BEN10_GS_THREADS=10`
   (s.44) fights still ran 19-26 fps: the VIF1 worker waited for the GS
   queue 25% of its time, and the EE waited for the worker once a frame
   (11-13 ms). Done in s.44: a race between bands fixed, segments handed
   over by polling (`BEN10_GS_BAND_SPIN_US`), patch 0065 (no setup in
   bands a primitive misses). **Now:** the maintainer runs
   `run-gs10.bat` again through the first level's fights; compare the
   `[gs-async]` lines (band 0 time, held time, CLUT loads) and the
   worker's samples with s.44. Then the worker's VU1 work.
   Measured since (findings/20 s.44 run, findings/21 s.29, findings/19
   s.12): the GS no longer holds the worker; the worker's VU1 work limits
   the fights, and MSVC runs the translated VU1 code at about half the
   per-clock speed of GCC/Clang. **Now:** the maintainer builds with
   clang-cl (`build-clang.bat`, patch 0066), runs `vu-bench.bat` (both
   builds' VU speed) and `run-clang.bat` through the fights. Done
   (findings/19 s.12, D16): clang-cl +43% on the VU code, fights at 29-31
   fps with one short dip to 27. Two full levels (findings/20 s.46): the
   cave of level 1 was GS-bound (one render target redrawn ~1,800 times a
   second, a barrier each time), fixed by leaving out identical passes
   (s.47, patch 0067): the maintainer rebuilds (`build-clang.bat`) and
   plays both levels again (`run-clang.bat`). Then the end of level 2 is
   VU-bound: findings/21 s.30 made the translated blocks run their
   instructions inline (-9.4% VU instructions, patches 0068-0069); next,
   block code that keeps the pipeline state in locals and computes FMAC
   flags only where they are read (s.30, last point).
   Next on the worker (s.41): the GS dispatcher now polls before sleeping,
   so pushes skip the wake-up call (s.42, to measure on Windows); then the
   VU1 helpers (`materializeFlags`, `normalizeOperand`, `applyFmacSlow`,
   about 10%) and the XGKICK/GIF path (11%), and the resolver after VU
   code uploads (0.9%).
   Every VU1 pair is translated (`tools/vu1_translate`, `generated/vu1/`,
   `src/vu/`); patches 0019-0026 brought the translated code from 793 M to
   159 M instructions on the replay (patches 0027-0031: about 290 per VU cycle). On Windows the
   game thread limits the first level (findings/21 s.7: one core at 100%,
   9-10 game frames per second), and a profile (s.8) shows it is almost all
   VU time. The target agreed with the maintainer: test again when the
   first level can reach about 25-30 frames per second. Next, in order
   (s.11): flags as a history read on demand; no per-cycle commit when
   nothing is due; PATH1 progressed in batches; straight-line pair code;
   then the GS bands (they alone would cap the level near 20 per second).
   Done: the VU0 microprograms run translated too (s.19, patch 0032; game
   thread 86 -> 75 ms per frame on Linux); their per-call overhead is the
   next thing to look at there. FMAC flags four lanes at a time (s.20,
   patch 0033, -4% VU). VIF1/VU1 on a worker thread, opt-in
   (`BEN10_ASYNC_VU1=1`, s.22, patch 0034): the game thread drops from
   about 76 to 31 ms of CPU per frame on Linux, the worker takes 40 ms
   beside it; the 2-core Linux machine cannot show the frame-rate gain.
   On Windows (s.22): 9-18 -> 12.7-23.9 game frames per second in the
   first level; the worker (VU1) is now the limit when enemies are on
   screen, then the busiest GS band. Patch 0035 (s.23): VU work -14%
   since patch 0032 on the replay. GS (findings/20 s.20): the
   dispatcher's page sets memoised (the busiest band), `lround` inline in
   the bilinear filter (patch 0036). Translated blocks (s.24, patch
   0037): VU work 20.0 M host instructions on the replay, -30% since
   s.20; patch 0038 (s.25): 16.95 M, -40%. On Windows (s.26): 16.5-27
   game frames per second; the worker no longer limits, the game thread
   waits for it at every other VBlank because it waits for the GS queue;
   the six GS bands run at about 80% each. GS (findings/20 s.21): a
   `[gs-async]` line every 10 s says what the bands and producers wait
   for; `BEN10_GS_RECORD` and `tools/gs_replay` record and replay the GS
   command stream (every GS change must give the same hashes as `--sync`);
   a race between bands fixed (one area used as Z buffer and colour
   buffer in the same segment); transfers that touch no page in use no
   longer end the segment. Windows with those counters (findings/20
   s.22): the GS holds the producers 33-53% of the time in the level; the
   dispatcher thread (band 0 plus dispatching) is the busiest; nearly all
   GS work is per pixel. Patch 0039: the bilinear filter four channels at
   once (same bits; -16% on the GS replay); measured on Windows in a
   heavier fight: 15.7-22.8 fps, the GS still the limit. Patch 0040 and
   texture rows from texture coordinates (findings/20 s.23): about -10%
   per pixel, texture barriers -79%, segments -47% on the replay;
   Windows: 22.9-25.7 fps with enemies. Random recordings
   (`ben10_gs_synth`, s.24) found four holes in the band rule, closed
   (draws that overlap themselves are made whole on the main backend);
   patch 0041: triangle edges four pixels at a time (-10%); patch 0042
   (s.25): per-primitive setup, per-pixel steps inlined, -22.5% of the
   drawing instructions. Windows after 0042 (s.26): 28-32 fps when quiet,
   19-26 with enemies: there the VIF1 worker (VU1) passes the 33 ms
   budget again. Done: the GS queue no longer allocates per draw; the fps
   log shows frame pacing; the worker is named (patch 0043). The worker
   in a fight (s.27): VU1 code and its flag helpers about 55% of its
   samples, UNPACK 6.5% (patch 0044: fast paths), the push into the GS
   queue 11% (the queue limit). Done (s.28): a compact flag ring (patch
   0045) and FMAC flag results left out in translated blocks where no
   flag instruction can read them (patch 0046 and the translator's step
   5): VU work on the replay -10.6%, FMAC entries queued -67%; to be
   measured on Windows in a fight (`run-worker.bat`). Patch 0047 (s.29):
   block bodies without budget checks, -1.8%. Patch 0052 (s.33): no
   VF0/VI0 reset after block pairs that cannot write them, -1.1%. Patch 0048 (findings/21
   s.27): the `[vu-native]` line of the frame-rate log counts the VU
   pairs still run by the interpreter (0 on the replay). Next on the VU
   side: the rest of the per-FMAC cost (operand normalisation and the
   fast-path checks, s.28), the block bodies' per-pair bookkeeping;
   on the GS side
   the VRAM accesses (done, patch 0049, s.30: -0.9% only), the transfer
   barriers (done, s.32: uploads into pages queued draws read run ahead
   with page copies, segments -44% on the level recording; to measure on
   Windows), per-pixel work (s.34, patch 0053: -8%; s.35, patch 0057: the alpha blend, -2.7%; s.36, patch 0058: the palette, -4.1%; s.37, patch 0059: C32 quads inline, -0.8%; s.38, patch 0060: wrap modes, -0.3%; s.39, patch 0061: indexed quads inline, -1.0%; s.40, patch 0062: bitsPerPixel table, -1.7%; -17.4% since s.34; inline frame/Z addresses were slower, s.38), maybe a dispatcher that draws no band itself;
   measure with `ben10_gs_replay --limit N` under callgrind; check every
   GS change with `ben10_gs_replay --sync` hashes on the level and on
   random recordings, and the band counts against it;
   and on the VU side the upper words (about 50 per VU cycle),
   PATH1 in batches (s.11 item 3) and more static scheduling in blocks;
   the IOP scheduler walks its threads once per step (patch 0050,
   findings/20 s.31; speed not measured);
   the async option is the default since D15. Profile the game thread with
   `perf` (`linux-tools`): `perf record -t <GameThread tid>`. VU0 checks: `capture_vu0.gdb` and
   `ben10_vu1_replay user/vu0_captures --vu0 --sum [--native]`. After each step
   `ben10_vu1_replay user/vu1_captures --sum --native` must print the same
   checksums as without `--native`; measure with `callgrind` on the replay
   and `tools/perf/cpu_per_frame.sh` in the game (the Linux test machine's
   frame rate varies by up to 20% between runs); on Windows with
   `BEN10_PROFILE` and `tools/perf/win_profile.py`. Patch 0025 (MSVC) is not
   built on Windows yet; the maintainer's build script stops any compiler
   process above 6 GB. Then play on (the maintainer reached the first Sumo
   Slammer card on Windows, findings/20 s.17) and fix the next thing that
   breaks. Key presses in scripted runs: hold 2.5 s.
2. **Native CDARB, the rest (D12):** counts <= 0 and the init call
   (findings/17 s.7-8); then ALASD (the sound engine) natively, which also
   frees CDARB from the interpreter.
3. Keep going one blocker at a time; record each in findings/15. Update the
   "Boot" milestone in `tools/native_progress.py` when it changes.
4. More per-instruction tests for the game's instructions still untested
   (KNOWN_ISSUES R13): VLQI/VSQI, CFC2/CTC2 and VCALLMS (they need VU0
   memory or the runtime in the test). Done (findings/14 s.8):
   LDL/LDR/SDL/SDR, QFSRV, MTSAH, RSQRT.S, MADD.S/MSUB.S, C.*.S,
   MAX.S/MIN.S, PMFHL, every 128-bit HI/LO MMI instruction, pipeline 1
   (MULT1, DIV1, MADD1, HI1/LO1 moves), MADD/MADDU, PEXT5/PPAC5 and the
   common VU0 macro operations (patches 0054-0056 fixed what they
   found). R27 (PCSX2 and the runtime disagree on exponent-255 floats)
   waits for the ps2autotests results.
5. Send patches 0002-0075 upstream to PS2Recomp.

## For the maintainer (when testing on Windows)

0. **After pulling patches 0054-0056, build `ben10_codegen` again before
   `ben10_poe`** (`cmake --build --preset windows-release --target ben10_codegen`,
   then the normal build): the game's generated code must
   call the new MMI helpers, and an old `generated\default` stops with
   "'PS2_PMFHL_UW' was not declared" (findings/14 s.8).

1. Clone the repository with its submodules
   (`git clone --recursive ...`).
2. Follow [01-building.md](01-building.md), the Windows parts, with the
   `windows-release` preset (tested, findings/19 s.1). Ghidra on Windows
   and the tests preset are not tested yet: if a step fails, keep the whole
   error message.
3. Copy `GAME.WAD` into `game\` (it is not copied by `collect_disc.ps1`).
4. After pulling these changes, the function list must be exported again
   (the Ghidra export gained a rule, findings/19 s.7; without it New Game
   stops): run `tools\ghidra_analyze.ps1`, or copy a `functions.csv`
   exported on Linux into `generated\ghidra\`, then build `ben10_codegen`
   and `ben10_poe` again. Configure resets and repatches the submodule by
   itself (patch stamp, findings/20).
5. Speed settings to try, from a prompt in the game folder (one run each,
   with `BEN10_FPS_LOG=1` to print frames per second):
   - `BEN10_GS_THREADS=1`, `2`, `4`, `6`: GS row bands (findings/20 s.7;
     measured in s.18, 6 is now the default on 8+ hardware threads);
   - `BEN10_GS_SYNC=1`: the original synchronous rasteriser, to compare;
   - `BEN10_DRAW_WAIT_STEP=32`: the original wait-loop step (s.8).
   Note the frames per second in the first level for each.
6. Saves now live in `game\saves\mc0` (findings/18 s.14); the first run
   copies `game\mc0` there and keeps the old folder. Check that the save
   is found (the game goes from the autosave notice straight to the title
   screen) and that the log shows the `[saves] memory card 0: ...` line.
