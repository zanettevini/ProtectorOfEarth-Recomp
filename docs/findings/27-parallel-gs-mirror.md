# 27: paraLLEl-GS beside the CPU GS (D4 step 1)

## 1. The question

Decision D4 (accepted 2026-12-03) moves the GS to the GPU through
paraLLEl-GS, behind an option, with the CPU GS kept as the default and the
reference until the GPU one matches. D4 listed the first checks: the
licence in paraLLEl-GS's own repository, how BT2 Recomp feeds it, and an
early run on an AMD RDNA GPU (KNOWN_ISSUES R2). Can paraLLEl-GS be built
into this port and fed the game's GS data, and how close is its picture to
the CPU GS's?

## 2. What was checked

- **paraLLEl-GS**: [github.com/Arntzen-Software/parallel-gs](https://github.com/Arntzen-Software/parallel-gs),
  commit `cc6184af7e0c` (2026-10-06, the newest). Its README and
  `COPYING.LGPLv3`: **LGPL-3.0 or later** ("dual-licensing may be
  possible"), compatible with this GPL-3.0 project. External contributions
  are not accepted for now; the repository is public for testing. Its
  minimum driver features: descriptor indexing, timeline semaphores, 8- and
  16-bit storage, `shaderInt16`, scalar block layout, full subgroup support
  and subgroup size control (sizes 4-64), 32 KB of shared memory. Tested by
  its author on RADV, AMDVLK and amdgpu-pro on RX 7600/6800, NVIDIA and
  Intel; not on AMD's Windows driver.
- **Granite** (its Vulkan layer, by the same author): MIT. Of its 18
  submodules, a standalone build (`PARALLEL_GS_STANDALONE`) needs two:
  `volk` (MIT) and the Khronos Vulkan headers (Apache-2.0). The shaders
  come precompiled as SPIR-V in `gs/shaders/slangmosh.hpp`: no shader
  compiler is needed.
- **BT2 Recomp** ([github.com/oric212/BT2-Recomp](https://github.com/oric212/BT2-Recomp),
  GPL-3.0, read, not copied): pins the same commit, fetches it with a
  script, keeps it off by default ("off until it matches the CPU model"),
  and feeds it GIF data in 128-bit units on path 3
  (`GSInterface::gif_transfer`), the privileged registers by index
  (`get_priv_register_state().qwords_lo[index * 2]`), scans out with
  `vsync` and reads the picture back with a buffer copy. It carries 21
  patches of its own to paraLLEl-GS and Granite (frame boundaries, queues,
  texture replacement...); none is needed for a first mirror.
- **The interface** (`gs/gs_interface.hpp`): `gif_transfer(path, data,
  size)`, `write_register`, the privileged register block, `vsync(VSyncInfo)`
  returning a Vulkan image, `map_vram_read` (flushes and waits), and
  `read_transfer_fifo` for local-to-host transfers.

## 3. Where the GS data passes in the runtime

- **GIF packets**: PATH1 (VU1 `XGKICK`), PATH2 (VIF1 `DIRECT`) and PATH3
  (GIF DMA) all go through `PS2Memory::submitGifPacket` into the runtime's
  `GifArbiter`, whose output function (set by
  `PS2Runtime::syncCoreSubsystems` when the runtime starts, before the game
  overrides) calls `GS::processGIFPacket`. The CPU GS parses each packet
  from its start, a GIFtag, to its end; EOP does not stop it.
- **Bypassing the arbiter**: two GIF DMA shortcuts
  (`PS2Memory::tryProcessNativeGifImageUploadChain`,
  `tryProcessNativeGifPackedChain`) call the GS directly, and the GS's
  memory can be written directly (`GS::WriteVram`, frame buffer clears).
  The GS's own counters show **0** shortcut uses in the runs of s.5.
- **Privileged registers** (PMODE, SMODE1/2, DISPFB, DISPLAY, BGCOLOR...):
  plain fields of `PS2Memory::gs()` (`GSRegisters`), in the PS2's order.
  **SMODE1 stays 0**: on a PS2 the BIOS's `SetGsCrt` writes it, and the
  runtime's `GsSetCrt` does not (the game asks for NTSC interlaced, frame
  mode: `GsSetCrt: interlaced=1, videoMode=2, frameMode=1` in the log).
  paraLLEl-GS rejects SMODE1 = 0 ("Unknown video format", no picture).

## 4. What was built

- **Build** (`CMakeLists.txt`): option `BEN10_PARALLEL_GS`, **off by
  default**. When on, configure fetches paraLLEl-GS, Granite, volk and the
  Vulkan headers with FetchContent, each pinned to the commit the level
  above records (paraLLEl-GS `cc6184af`, Granite `16e7395f`, volk
  `47cddf7e`, Vulkan-Headers `11d68983`), into the build folder, and builds
  paraLLEl-GS as a library (no window system). The port's two files are a
  static library of their own (`ben10_pgs`) that links paraLLEl-GS
  privately, so the generated code's compile flags do not change with the
  option (first try: linking paraLLEl-GS into the game directly put
  Granite's include folders and definitions on all 21,000 generated files,
  forcing a full rebuild). The linker keeps the mirror through one symbol
  (`ben10_pgs_mirror_anchor`); C runtime: the DLL one, as the game's.
- **`src/gs/pgs_device.cpp`** (behind `pgs_device.h`, plain C++ types):
  the Vulkan instance and device (Granite), paraLLEl-GS on it with its
  default options (1 sample per pixel, no hacks), progressive scan forced
  and anti-blur on at scanout, readback of the picture and of GS memory.
  The only file that includes Granite (and so, on Windows, `<windows.h>`).
- **`src/gs/pgs_mirror.cpp`**, a game override, active with
  `BEN10_GS_GPU=mirror`:
  - wraps the arbiter's output: each packet goes to the GPU queue and to
    the CPU GS, inside one lock;
  - wraps the game's VBlank handler (0x0012E5F8): copies the privileged
    registers (SMODE1 0 replaced by 0x4504: RC 4, LC 32 analog, T1248 1,
    CMOD 2 NTSC) and queues a scanout of the current field (CSR.FIELD);
  - runs paraLLEl-GS on a thread of its own; the queue holds at most
    64 MB, and the game waits when the GPU is further behind (counted);
  - every `BEN10_GS_GPU_CHECK_EVERY` VBlanks (default 300): under the feed
    lock, drains the CPU GS's queue and copies its memory, so that both
    sides stop at the same packet; compares the displayed frame buffer
    (first enabled circuit's DISPFB/DISPLAY, PSMCT32/24/16/16S read with
    the runtime's address functions) pixel by pixel, and all of GS memory
    by 8 KB page. With `BEN10_GS_GPU_DUMP=<folder>`, writes the CPU
    buffer, the GPU buffer and the GPU's scanout as `.bmp`;
  - a status line every 600 VBlanks: packets, bytes, packets that end
    inside a GIFtag, scanouts, queue size, waits, shortcut counters.
  The game still shows and reads the CPU GS: the mirror only watches.

## 5. Result (Linux, no GPU: Mesa's lavapipe, a CPU Vulkan driver)

- paraLLEl-GS's own sandbox ran on lavapipe (Vulkan 1.4, subgroup size 8,
  within the 4-64 range) and finished its frame, but hung at exit waiting
  for a pipeline compile thread (no CPU use). The mirror never tears the
  device down, so this does not affect it.
- The game with the mirror, idle through the boot screens and the intro
  movies (two runs, the same numbers both times):

| VBlank | Screen | Mean difference R/G/B | Pixels differing (by more than 8) | GS pages differing (of 512) |
|---|---|---|---|---|
| 300 | black | 0.02 | 0.23% (0.00%) | 8 |
| 600 | auto-save notice (text) | 7.68 | 8.31% (7.92%) | 179 |
| 1200 | legal text | 2.13 | 5.30% (3.96%) | 40 |
| 1500 | legal text | 8.30 | 15.10% (13.41%) | 60 |
| 1800 | Cartoon Network logo (movie) | 5.20 / 7.70 / 6.46 | 63.11% (28.89%) | 70 |

  The displayed buffer is 640x447, PSMCT16S. Side by side the pictures look
  the same; paraLLEl-GS's scanout (640x448) shows the notices, the legal
  text and the movie correctly.
- Where they differ: on the text, only the glyphs' edges (differences up
  to about 140 per channel, no pattern by position): the edges of the
  font's textured sprites are filtered or blended differently. On the
  movie, small steps of 8, 16, 24 (one, two, three 5-bit levels) over the
  whole picture, more often in columns 0 and 2 of each 4-pixel group: the
  pattern of dithering. The game sets DTHE; the runtime's CPU GS stores
  DTHE and DIMX but does not dither (`gs_cpu_backend.cpp`), paraLLEl-GS
  does. **Which one matches the PS2 is not known yet**: PCSX2's picture of
  the same frame is the next reference (AGENTS s.7).
- 0 packets ended inside a GIFtag; 0 shortcut uses.
- On lavapipe the GPU side is slower than the game: after the movies
  start, the game waited for it hundreds of times. Runs past about
  150-190 s were killed by the sandbox's 7 GB memory limit (lavapipe keeps
  paraLLEl-GS's 2.6 GB image slab in host memory, plus the game's own
  ~3 GB): the menus and the level were not reached with the mirror on.

## 6. Open

- **The AMD RDNA test on Windows** (R2): the build with the option on, and
  the mirror's numbers and pictures on the maintainer's GPU. Not built on
  Windows yet: Granite and paraLLEl-GS with clang-cl are untested
  (clang-cl takes paraLLEl-GS's GCC-style warning flags; `-Wall` there
  means all warnings, so the build log is long).
- The menus and the 3D of the first level, compared (needs a real GPU).
- Dithering and the text edges: compare with PCSX2's picture of the same
  frame; fix whichever side is wrong.
- SMODE1: written by the runtime's `GsSetCrt` instead of here.
- D4 step 2: the window shows paraLLEl-GS's picture (needs a hook in the
  runtime's presentation, a PS2Recomp patch); step 3: the CPU GS's work
  (reads of GS memory, local-to-host transfers, SIGNAL/FINISH/LABEL)
  answered by paraLLEl-GS, and the CPU GS off.
