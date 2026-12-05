# 31. paraLLEl-GS draws alone (decision D4 step 3)

Status: built and run on Linux (Mesa lavapipe, boot screens); Windows
untested.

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

## 5. Open

- Windows on a real GPU: the whole first level, the movies, saving and
  loading (a save thumbnail would be a local-to-host read: the status
  line's copy counter shows it), the frame rate and the CPU time saved.
- Later levels: any local-to-host transfer or GS event the first level
  did not use.
- The CPU GS frontend still parses every packet and builds draw batches
  for nothing; a lighter path is possible once paraLLEl-GS is the only GS.
