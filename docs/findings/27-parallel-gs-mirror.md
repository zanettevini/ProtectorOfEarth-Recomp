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
- The last difference on the auto-save notice (s.7): 0.24% of the pixels,
  by at most 8.
- ~~COLCLAMP = 0 (wrap) in the CPU GS (the game writes 1).~~ Done, s.10.
- ~~SMODE1: written by the runtime's `GsSetCrt` instead of here.~~ Done, s.9.
- D4 step 2: the window shows paraLLEl-GS's picture (needs a hook in the
  runtime's presentation, a PS2Recomp patch); step 3: the CPU GS's work
  (reads of GS memory, local-to-host transfers, SIGNAL/FINISH/LABEL)
  answered by paraLLEl-GS, and the CPU GS off.

## 7. The two differences, found and fixed in the CPU GS

The mirror's comparison made both measurable, and pointed at the CPU GS
(paraLLEl-GS follows the hardware; PCSX2's software renderer was read as
the second reference, never run).

- **Dithering** (patch 0087). The game writes DIMX
  `0x6071243571603524` once (the usual PS2 matrix: rows -4 2 -3 3 /
  0 -2 1 -1 / -3 3 -4 2 / 1 -1 0 -2), COLCLAMP 1, and turns DTHE on and
  off around its draws (logged with a temporary trace). The CPU GS stored
  DTHE and DIMX without using them. Now, for 16-bit frame buffers, the
  entry at (y & 3, x & 3) is added to R, G and B after blending, before
  the clamp and the 5-bit cut, as PCSX2 does (GSDrawScanline WriteFrame).
- **Where a pixel is sampled** (patch 0088). A temporary trace of the
  game's textured primitives on the boot screens: the text is drawn as
  1:1 quads of STQ triangles (TEX1 = 0x60: bilinear) at x = .0 or .5 and
  integer y, with texel-aligned S and T; the legal screens are images
  drawn as 20 sprites of 32x448 pixels with FST UVs half a texel in
  (V + 8). Wrong turn: moving the triangles to integer sampling alone made
  the auto-save text closer (mean 7.68 to 2.19) but the legal text worse
  (8.30 to 15.21): the sprites still sampled at pixel centres, and their
  FST UVs had lost their fraction (`u >> 4`), which centre sampling had
  been making up for. With all three fixed (triangles at integer
  positions with the top-left rule, sprites covering left <= x < right
  and interpolating at integer positions, FST UV with its fraction):

| VBlank | Screen | Before 0087/0088: mean R/G/B, pixels differing, pages | After |
|---|---|---|---|
| 300 | black | 0.02, 0.23%, 8 | 0.00, 0.00%, 7 |
| 600 | auto-save notice | 7.68, 8.31%, 179 | 0.02, 0.24% (none by more than 8), 158 |
| 1200 | legal text | 2.13, 5.30%, 40 | 0.00, 0.00%, **0** |
| 1500 | legal text | 8.30, 15.10%, 60 | 0.00, 0.00%, **0** |
| 1800 | Cartoon Network logo | 5.20/7.70/6.46, 63.11%, 70 | 0.00, 0.00%, **0** |
| 2100 | intro movie | (not reached before) | 0.00, 0.00%, **0** |

  From the legal screens on, the two GS memories are identical byte for
  byte at each check. (The pages counted at 300-900 hold buffers outside
  the displayed one.)
- In the first level (CPU GS, Linux), the picture shows no seams or
  holes. The GS's raster thread, busy all the time in both cases, drew
  about 890,000 primitives per 10 s against 600,000-690,000 with the old
  code in a similar stretch of the level (not the same frames, so only a
  sign that the integer edge test is not slower).
- The same fixes change how every game drawn with PS2Recomp's CPU GS
  looks; PS2Recomp's own GS tests were adjusted where they relied on the
  old rules (patch 0088's header).

## 8. First run on Windows with an AMD RDNA2 GPU

The maintainer ran the clang-cl build with the option on and
`BEN10_GS_GPU=mirror` (2026-12-04), from the boot to fights in the first
level:

- paraLLEl-GS built with clang-cl and ran on AMD's Vulkan driver (Vulkan
  1.4) with no error: KNOWN_ISSUES R2 does not affect this GPU generation.
- 2.33 million GIF packets (3.8 GB) mirrored, 4,799 scanouts, none empty;
  the GPU never held the game back (0 waits, queue at 4 MB) and the game
  kept its 30 frames per second.
- Boot screens: as on Linux, the two GS memories agree (at most 0.61% of
  the displayed pixels differ, none by more than 8).
- The first level (3D): 12-16% of the displayed pixels differ, almost all
  by exactly one 5-bit step (8); more than 8 on 0.00-0.67%. Side by side
  the pictures look the same. The one-step differences are spread over
  the 3D surfaces (rounding of the interpolated colour and texture
  coordinates); the larger ones sit on some polygon edges.
- Not yet compared: which side's rounding matches the hardware in 3D.

## 9. SMODE1 from the runtime's SetGsCrt

The mirror filled in SMODE1 because the runtime's `GsSetCrt` never wrote
it (s.3). PS2Recomp patch 0091 makes `GsSetCrt` write it as the BIOS
does for Sony's mode numbers 2 (NTSC) and 3 (PAL): 0x0000000740804504 and
0x0000000740806504. The values come from NetBSD's PS2 GS driver
(`sys/arch/playstation2/ee/gs.c`, table `gs_crt_param`, field layout from
`gsreg.h`): VCKSEL 1, SLCK2 1, NVCK 1, CLKSEL 1, SPML 4, CMOD 2 (NTSC) or
3 (PAL), T1248 1, LC 32, RC 4, with PRST and SINT cleared as that driver
leaves them after starting sync. The game calls `SetGsCrt(1, 2, 1)`
(interlaced, NTSC, frame); the runtime's comment had the mode numbers as
0 = NTSC, 1 = PAL, corrected. VESA and DTV modes keep SMODE1 as it was
(not modelled). The mirror's fill-in (0x4504, the same CMOD, LC, RC and
T1248) stays only for VBlanks before the game's `SetGsCrt`. New test in
PS2Recomp's suite (458/458).

## 10. COLCLAMP = 0 in the CPU GS

COLCLAMP.CLAMP chooses what the GS does with a blended colour outside
0-255: 1 saturates it, 0 keeps its low 8 bits (GS manual, COLCLAMP). The
CPU GS always saturated. PCSX2 (GSDrawScanline, WriteFrame: a mask with
0xFF when COLCLAMP is 0) and paraLLEl-GS (ubershader: `fract(colour /
256)` when the bit is clear) both wrap, after blending and after the DIMX
dither is added. PS2Recomp patch 0093 does the same in the CPU GS: the
SIMD blend masks each channel to 8 bits before its saturating packs, and
the scalar paths use a helper that masks or clamps. The game writes
COLCLAMP = 1, so its picture does not change; the register's reset value
stays 0, as before and as in paraLLEl-GS (its registers start at zero).
New test (CT32 additive blend: 0xFFFFE0 clamped, 0x2000E0 wrapped; a CT16
dither below 0: 0 clamped, 31 per channel wrapped); no other PS2Recomp
test changed (460/460).

