# 51. The Area 51 boss froze the PC (GPU memory); slowdowns with many effects

The maintainer's Windows run (2026-12-13, about 12 minutes: the first
level to the Area 51 boss; native renderer at 3x with 2x2 super-sampling,
60 fps, the sample profiler on the game thread, the VIF1 worker and the
renderer thread) played without crashes or freezes up to the boss.
Two problems remained:

- **The boss fight froze the whole PC** within seconds;
- **scenes with many effects** (Ben's powers, explosions) ran below 60
  fps.

The decision that came with the report: the native renderer is the
game's renderer; the CPU GS and paraLLEl-GS stay only for comparisons
(s.3).

## 1. The boss: the native renderer's render targets filled the GPU

In the log, the renderer's status line (every 600 VBlanks) kept 4-5
surfaces (render targets) and about 240 images made since the start for
the whole game until the boss; in the next 600 VBlanks (10 s) it had 81
surfaces and 504 images made. A surface is as wide as the game's buffer
(640 pixels for a 10-page buffer) and 512 PS2 lines tall, at the scale
times the super-sampling: 3840x3072 at 3x with 2x2, in RGBA16F, 94 MB.
81 of them asked for 25 GB on a 12 GB card; Granite's allocator logged
"Will exceed memory budget" 512 times, the driver moved memory to the
PC's RAM (everything stalls, the PC with it), then an allocation failed
(`Failed to allocate image memory`, 94 MB) and the renderer thread
crashed on the null image (access violation at 0x28).

Why the boss makes so many is not known yet: the surfaces were not
removed by the existing rules, which drop a surface after 600 frames
unused, or when a new one of the same width starts at an address inside
it. Something in that fight draws into a new 640-wide target at another
address every few frames (an effect), 26 new images a second.

The fix (`src/gs/native/native_renderer.cpp`):

- **A memory budget for the surfaces**: a quarter of the GPU's own
  memory, at least 768 MB and at most 4 GB (`BEN10_NATIVE_SURFACE_MB`
  sets it; the log says which at the start, `[gs-native] surfaces: N MB
  at most`). A new surface that would pass it takes over the image of
  the least recently used surface of the same size (no new allocation);
  otherwise the least recently used surfaces are freed until it fits.
  Surfaces drawn or read in the current frame are never freed. A freed
  surface loses what was drawn in it: the game redraws its targets every
  frame, so a surface unused for frames is not shown again; at worst an
  effect's old picture is gone.
- **No crash when the GPU has no memory**: the draw is dropped, every
  surface not used in this frame is freed, and the log says so (`no GPU
  memory for a WxH surface: draw dropped`, first 8 times).
- **The pattern logged**: while 12 or more surfaces exist, the first 48
  new ones are logged with their address, width and format (`[gs-native]
  new colour surface at page ...`); `BEN10_NATIVE_SURFACE_LOG=1` logs
  every one. The status line shows the surfaces' memory and how many
  were freed for the budget (`N surfaces (M MB, I images made, F freed
  for memory)`).

On Linux (lavapipe, 2x2 super-sampling, `BEN10_NATIVE_SURFACE_MB=24`, so
that the budget is reached all the time) the boot, the logos, the movies
and the title screen ran with surfaces being freed and their images
reused (8 freed in 7,200 VBlanks); no crash, the pictures right. The
first try crashed on a barrier recorded inside a render pass (the reuse
path did not end the pass first): fixed. The first level was not reached
in that run (the test machine is too slow at 2x2); the level and the
boss are to be tested on Windows.

## 2. Effects: the VIF1 worker is the limit

The CPU monitor of the run (`cpu-monitor-*.log`, per thread every 10 s)
shows the VIF1 worker (VU1 microprograms, and the GS front end that
parses their output) at 500-750 ms a second in most of the level and at
850-980 ms in the heavy stretches: the seconds under 60 fps (54-58) are
those where it is saturated, and the log's `vif1-async` lines show the
game waiting for it at the VBlank (200-300 waits, 5-8 ms each). The game
thread (250-700 ms) and the renderer (100-300 ms) had room.

Where the worker's time went in the saturated stretch (windows 59-66 of
`profile-VIF1Worker.txt`, 42,000 samples, today's map):

| Share | What |
|---|---|
| 78% | VU1 microprograms (`vu::Core::run`) |
| 26% | of which one translated block, `b0E98_148` (22% in itself): a 26-pair loop body of an effect microprogram, run once per particle |
| 15% | of which the VU model's bookkeeping: FMAC flag slow paths (`applyFmacSlow`, `calculateFmacExactResult`), pipelines (`flushPipelines`, `commitReadyPipelines`, `materializeFlags`), XGKICK progress |
| 13% | the GS front end on the worker (`submitGifPacket` → `GS::processGIFPacket` → the native renderer's `Recorder`) |
| 5% | `processVIF1Data` itself (VIF commands, UNPACK) |
| 15% | idle (waiting for work) |

Three ways to give the worker room, largest first:

1. **The GS front end on its own thread** (13%, findings/50 s.5 item 3):
   the worker hands each XGKICK packet to a queue and goes on with VU1.
   Done: s.4.
2. **The effect's block**: `b0E98_148` runs every pair through the
   cycle-accurate pair executor (`blockPairLocalUpperLower`: stall
   checks, issue cycles, flag pipelines). A whole-block fast path when
   the block's inputs are ready (no stall possible) and its flags are
   not read before they are overwritten would run it as plain float
   code.
3. **The FMAC flags' slow path** (`applyFmacSlow`, 5%): taken when a
   lane leaves the plain range (denormals, overflow); the effect's
   values (alpha fades towards zero) likely hit it often.

## 3. The native renderer is the default

`BEN10_GS_GPU` unset (or empty) is now the native renderer; the PC
Settings menu no longer has the Renderer option, and the Graphics
options' descriptions no longer say "Native renderer:". `gpu`
(paraLLEl-GS) and `cpu` (the CPU GS) still work from the environment or
the settings file, for comparisons; the CPU GS is still the fall-back
when the native renderer cannot start (no Vulkan device). The one-frame
slack of findings/35 s.13 (`src/vu/vblank_slack.h`) now counts an unset
`BEN10_GS_GPU` as native. A settings file saved with `renderer = gpu`
keeps paraLLEl-GS: the line has to be removed by hand.

## 4. The GS front end on its own thread

With the renderer switch (every renderer a player can choose), the GIF
arbiter's process function now only copies each packet into a queue
(`GsFrontEndThread` in `src/gs/pgs_mirror.cpp`); a thread of its own,
`GSFrontEnd`, takes the queue a batch at a time and hands the packets to
`GS::processGIFPacket` in the same order, under the switch's feed lock as
before. The arbiter already orders the paths (the VIF1 worker's XGKICKs
and DIRECT transfers, the game thread's GIF DMA), and each packet is
appended under one lock, so the GS sees the same sequence.

What needs the GS up to date waits for the queue (`sync`: every packet
queued before the call processed):

- the VBlank hook, after the game's own handler and before the frame is
  cut for the renderer or a renderer switch hands GS state over, so a
  frame holds the same packets as before;
- the runtime's GIF DMA fast paths in `kickGifDmaChainFromMMIO`
  (`tryProcessNativeGifImageUploadChain`, `tryProcessNativeGifPackedChain`),
  which write the GS directly and only checked that the arbiter was
  empty: PS2Recomp patch 0111 adds `PS2Memory::setGsSyncHook` and calls it
  there.

Not synchronised, and why that is enough for this game: CSR's SIGNAL and
FINISH bits are set when the packet is processed, a little later than
before; the game polls them, so it waits a little longer. Local-to-host
transfers (the EE reading GS memory) go through the same front end; the
native renderer's status line counted none in the whole run to the boss
(`0 GS memory reads`). The runtime's own GS syscall stubs (`sceGs*` in
`Kernel/Stubs/GS.cpp`) write the GS directly too, but none is bound in
`ben10_poe.toml` (the game's libgraph is recompiled).

`BEN10_GS_THREAD=0` processes the packets where they arrive, as before.

Tested on Linux (lavapipe, 1x, 60 fps): boot, logos, movies, title,
menus, New Game, the first level's opening and a few attacks; pictures
as before. Thread CPU time over 22 s of the first level with attacks:
VIF1 worker 1.7 s, `GSFrontEnd` 0.9 s, which the worker did itself
before. ctest with patch 0111: all pass. The gain on Windows, where
the worker was the limit, is to be measured (`cpu-monitor` and
`[fps]` lines in the same fight).
