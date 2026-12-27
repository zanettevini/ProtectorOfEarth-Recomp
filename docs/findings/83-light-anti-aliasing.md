# 83. Why anti-aliasing made the game stutter, and a light one

With anti-aliasing on, the game stuttered on a PC (Radeon RX 6750 XT) that
otherwise shows a level at some 900 pictures a second with Smooth Motion. Why,
and what would be light?

## 1. What the log says (2026-12-26, 9f13801)

A window of 1220x686, level 35, Smooth Motion "Unlimited", 10 seconds each:

| Anti-aliasing | Pictures a second | The game | It waited for the renderer | Surfaces |
|---|---|---|---|---|
| off | 889 | 60 | 0 times | 68 MB |
| 2x2 | 380 to 526 | 60 | 0 | 274 MB |
| 4x4 | 96 | fell to 30 twice | 51 | 1097 MB |

The renderer thread spent about 85% of the 4x4 stretch blocked in the system,
waiting for the GPU. Two things add up:

- **Super-sampling** (all there was: `BEN10_NATIVE_SSAA`) draws every triangle
  of the frame into 4 or 16 times the pixels, in 8-byte colour with depth, and
  averages them at the end. From these numbers a frame at 4x4 takes the GPU
  about 7 ms in that window. In full screen (1920x1080) 4x4 is 7680x4320, 2.5
  times as many pixels: more than the 16.7 ms of a VBlank, with or without
  Smooth Motion.
- **Smooth Motion put its pictures in the GPU's queue ahead of the game's next
  frame**, up to three. The renderer waited for them with that frame, the game
  waited for the renderer, and the 60/30 rule took it for a slow PC.

## 2. SMAA: the picture's edges smoothed

`antialiasing = smaa` (PC Settings > Graphics > Anti-Aliasing > SMAA) leaves
the drawing alone and works on the finished picture, in three passes over the
screen's pixels (`src/gs/native/edge_smoother.h`): where the colour jumps, the
shape of each edge's steps, and the pixels beside it mixed with their
neighbour by what the real line would have covered. It is "SMAA: Enhanced
Subpixel Morphological Antialiasing" (Jimenez and others, 2012, MIT). The
shader and its two tables already come with Granite's download; nothing is
added to the repository but the shaders that call it.

Settings: SMAA 1x, colour edges, the steps of its HIGH preset with ULTRA's
threshold (0.05: many scenes are dark).

| | Pixels drawn (1080p) | Memory |
|---|---|---|
| off | 1x | |
| SMAA | 1x, and 3 passes of the screen | 21 MB |
| 2x2 | 4x | 4x the surfaces |
| 4x4 | 16x | 16x the surfaces |

It applies to every picture, those between frames too, before the picture is
stretched to the window. It also goes over the HUD: letters keep their shape
(looked at on Linux). What it cannot do: things thinner than a pixel, and
shimmering inside textures. 2x2 stays for that, for a GPU with time left.

First installs start with it (the launcher's settings file) instead of 2x2.

## 3. The game's frames first

`src/gs/native/gpu_share.h`, for Smooth Motion:

- At most one picture waits in the GPU's queue (two when they take under
  3 ms), by a fence for each.
- A picture costs about what the game's own frame does. When that takes over
  8 ms of a VBlank there is no time for one between: the game's own frames are
  shown for 4 seconds, then it tries again, the next time after 8, up to 20,
  or as soon as the time stays under 6 ms for 3 seconds.
  `[smooth] the GPU needs ... ms` in the log says so.

The GPU's times are measured (`gpu_times.h`) and are in the `[gs-native]`
line: `GPU 1.23 ms a VBlank, ... a picture between frames, ... to show one`.
The last one includes SMAA.

## 4. How it was tested (Linux, lavapipe)

- **A scene with a known answer**: 70 slanted shapes with a dark outline on a
  dark background, and letters, at 1920x1080, against the same scene drawn
  with 5x5 samples. Mean difference on the pixels at edges (of 255): off 43,
  SMAA 30, 2x2 12, 4x4 6. Elsewhere it hardly changes: 0.40 off, 0.45 SMAA.
  To the eye the outlines are smooth with SMAA; what is left of the difference
  is mostly where a one-pixel outline sits.
- Vulkan's validation layer: nothing, with SMAA switched on and off, the scale
  changed, 2x2 in between, with and without Smooth Motion.
- **A GPU with too much to do** (the game at 60, pictures without a limit, 9 s):

  | The GPU's time for a game frame | Frames a VBlank or more late, before | now |
  |---|---|---|
  | 2 to 6 ms | 0 | 0 (3 to 9% fewer pictures) |
  | 10 ms | 89 of 539 | 7 to 15 |
  | 12 ms | 331 of 539 | 43 |

- Smooth Motion's own checks (findings/82 s.5) again: 120.0 and 144.2
  pictures a second for those limits, no wrong frame.
- `tests/runtime/test_gpu_share.cpp`. ctest: 249 of 249. Windows: syntax
  checked (GCC and Clang, MinGW).

An independent review of the code found two things, both fixed: a picture
dropped when its image could not be shared left timestamps Granite would have
waited for without end, and the holds could last long after a heavy scene.

## 5. Not checked

- On a real GPU: what SMAA takes (expected well under a millisecond at
  1080p: about 13 texture reads a pixel), and how the game looks with it. The
  log's `ms to show one` tells the first.
- 4x4 in full screen stays too much for this GPU at 60 frames, by itself.
