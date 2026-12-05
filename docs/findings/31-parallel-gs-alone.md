# 31. paraLLEl-GS draws alone (decision D4 step 3)

Status: works on Linux (Mesa lavapipe, boot screens) and on Windows (AMD
RDNA2, the first level with a movie, a save and a load).

## 1. What was asked

D4 moves the GS to the GPU in three steps: step 1 compares paraLLEl-GS
with the CPU GS ([findings/27](27-parallel-gs-mirror.md)), step 2 shows its
picture ([findings/29](29-parallel-gs-show.md)), step 3 (this finding) lets
it answer everything the CPU GS answered, so the CPU GS can stop drawing.

## 2. What the game asks of the GS besides drawing

The recording of findings/30 (boot into the first level, 1.1 million GIF
packets, 4,702 VBlanks) was scanned for every A+D write:

| Register | Writes | What it would need |
|---|---|---|
| TRXDIR 0 (host to local) | 73,111 | nothing: the upload reaches paraLLEl-GS through the tap |
| TRXDIR 1 (local to host) | 0 | GS memory read back by the CPU |
| TRXDIR 2 (local to local) | 0 | nothing (paraLLEl-GS copies) |
| SIGNAL, FINISH, LABEL | 0 | CSR events the game waits on |

So, up to the first level, the game never reads GS memory back and never
waits on a GS event: everything it needs from the GS is the picture. The
runtime's own shortcuts that bypass the tap (native image uploads, packed
packets) count 0 in the mirror's status lines, and the libgraph functions
the runtime could replace (`sceGsSwapDBuffDc` and the other stubs that
clear or read GS memory directly) are not bound by `ben10_poe.toml`: the
game runs its own recompiled copies, which send GIF packets.

## 3. The GPU-only mode

`BEN10_GS_GPU=gpu` (`src/gs/pgs_mirror.cpp`):

- Everything of show mode (findings/29): the tap, the VBlank hook, the
  scanout read back at each VBlank into the window. No comparisons (there
  is no CPU picture to compare with).
- `GpuOnlyBackend` becomes the GS frontend's raster backend
  (`GS::setRasterBackend`). The frontend still parses every packet
  (registers, the transfer state, CSR), and calls the backend, which draws
  nothing: draws, CLUT loads, uploads and flushes are paraLLEl-GS's.
- `gs_async_install.cpp` leaves out the CPU GS's band threads in this mode
  (only in builds with paraLLEl-GS; `BEN10_HAS_PARALLEL_GS` is defined for
  that one file).
- What the CPU side might still read: a local-to-host transfer (TRXDIR 1),
  `GS::ReadVram`, a VRAM snapshot (debug panel, screenshots). For those
  the backend first copies paraLLEl-GS's memory into the runtime's GS
  memory buffer (a Sync item in the GPU thread's queue: it waits for the
  work queued before it, then `Device::readVram`), only if packets were
  queued since the last copy, and serves the request there with a
  `GSCpuBackend` that is never asked to draw. Direct GS memory writes and
  clears (`GS::WriteVram`, `ClearFramebuffer`) are not seen by paraLLEl-GS:
  counted. Both counters are in the status line.

## 4. Checked

On Linux with lavapipe (2026-12-04), from boot: the log shows the band
threads left out and the GPU-only mode on; the window showed the
"Loading" notice and the legal text drawn by paraLLEl-GS; the status
lines count 0 copies of GPU memory for the CPU side and 0 direct writes.
lavapipe is too slow and grows too large to reach the level (findings/29,
findings/30). The default run (no variable) still starts its band threads.

## 4b. Windows (2026-12-04)

Run by the maintainer with `BEN10_GS_GPU=gpu` on an AMD RDNA2 GPU (Vulkan
1.4, clang build), about 10.5 minutes: boot, the first level, a movie, a
save and a load (the log shows the memory card directory read and
listed).

- The game ran at 30 frames a second: mean 30.3 over 621 one-second
  samples, 3 seconds below 29, none below 25. The CPU-GS run of
  2026-12-03 (`run-clang.bat`, same build options otherwise) had 25
  seconds below 29 and 4 below 25 over 535.
- The GPU kept up: the game waited for it 0 times, the queue was empty
  at every status line; 28.6 million packets (37.6 GB) in all, none
  ending inside a GIFtag, no runtime shortcut bypassing the tap.
- The scanout readback waited 1.84 ms on average per VBlank (worst
  15.6 ms); the window uploaded 95% of the scanouts.
- GPU memory copied for the CPU side: 0 times; direct GS memory writes
  not seen by the GPU: 0. Saving and loading read nothing back from the
  GS either.
- The maintainer saw the picture right: 3D, text, movies and the save
  menu. The CPU time saved was not compared.

## 4c. CPU time (Windows, 2026-12-05)

Two runs by the maintainer of the same stretch (boot into the first
level and a fight, about two minutes each, clang build, 10 GS bands
configured), with `cpu-monitor.ps1` (CPU time per thread every 10 s; it
lists the 10 busiest threads above 20 ms/s, so the CPU GS figure is a
lower bound):

| | paraLLEl-GS alone (default) | CPU GS (`BEN10_GS_GPU=cpu`) |
|---|---|---|
| Frame rate (mean of the 10 s samples) | 28.9 | 29.3 |
| CPU time of the listed threads, mean | 0.6 cores (600 ms/s) | 4.3 cores (4,292 ms/s) |
| CPU time of the listed threads, worst sample | 1.1 cores | 5.3 cores |
| Window thread ("main") | 50-75 ms/s | 420-455 ms/s |
| GS band threads | none | 9 threads at 400-720 ms/s each in the level |

With the GPU drawing, the game uses about one seventh of the CPU time it
used with the CPU GS, at the same frame rate. The window thread also
drops, because it no longer converts and copies the CPU GS's frame. What
is left is the game thread (110-430 ms/s) and the VIF1/VU1 worker
(up to 400 ms/s in fights).

## 6. The default (decision D4 step 4, 2026-12-05)

With the picture confirmed on Windows (s.4b), paraLLEl-GS becomes the
default:

- `BEN10_PARALLEL_GS` is on by default in `CMakeLists.txt` (paraLLEl-GS
  and the parts of Granite it needs are downloaded at configure time, as
  before; `-DBEN10_PARALLEL_GS=OFF` builds the CPU GS alone).
- Without `BEN10_GS_GPU` the mode is `gpu`. `BEN10_GS_GPU=cpu` keeps
  paraLLEl-GS off; `mirror`, `show` and `record` stay for comparisons.
- When no Vulkan device works, the log says why and the CPU GS draws, with
  its band threads, as before.
- Order: `gs_async_install.cpp` (the CPU GS's band threads) and
  `pgs_mirror.cpp` are both game overrides, applied in no fixed order. The
  band set-up now asks `ben10::pgs_mirror::setUp()` (`pgs_mirror.h`),
  which does the GPU set-up once, whichever override comes first, and
  says whether paraLLEl-GS draws alone.

Checked on Linux (lavapipe): without the variable, paraLLEl-GS draws
alone and no band thread starts; with `VK_ICD_FILENAMES` pointing at no
driver, "paraLLEl-GS off: no usable Vulkan device", then the CPU GS with
its band threads; with `BEN10_GS_GPU=cpu`, the CPU GS with its band
threads. The README board counts the four GS pieces as replaced.

## 5. Open

- ~~Windows on a real GPU: the first level, the movies, saving and
  loading, the frame rate~~ (s.4b) ~~and the CPU time saved~~ (s.4c).
- Later levels: any local-to-host transfer or GS event the first level
  did not use.
- The CPU GS frontend still parses every packet and builds draw batches
  for nothing; a lighter path is possible once paraLLEl-GS is the only GS.
