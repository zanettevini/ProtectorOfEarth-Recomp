# 32. Higher resolution and anti-aliasing with paraLLEl-GS

Status: works on Linux (Mesa lavapipe, a recording of the first level and
the boot screens in the game); Windows untested.

## 1. What was asked

The maintainer asked for the game to run at 1920x1080 or more, with
anti-aliasing. The PS2 picture is 640x448 (findings/28). Since
paraLLEl-GS draws alone (findings/31), the resolution is whatever
paraLLEl-GS scans out.

## 2. What paraLLEl-GS offers

paraLLEl-GS (pinned at `cc6184af`) has two settings for this:

| Setting | Where | What it does |
|---|---|---|
| `GSOptions::super_sampling` (`SuperSampling::X1` to `X16`) | `GSInterface::init` | every primitive is drawn with 1, 2, 4, 8 or 16 samples per PS2 pixel. GS memory keeps one sample per pixel (what the CPU side reads), the extra samples are kept apart |
| `GSOptions::super_sampled_textures` | `GSInterface::init` | a texture the game rendered itself (a render target) is sampled at the matching sample, not at the single-sample pixel |
| `VSyncInfo::high_resolution_scanout` | each `vsync()` | the scanout reads the samples as a picture twice as wide and twice as high. Needs at least 4 samples and `force_progressive`; with 8 or 16 samples the samples left over (2 or 4 per output pixel) are averaged: anti-aliasing |

So paraLLEl-GS's own limit is twice the PS2's resolution, 1280x896.
More than that is scaling by the window. On a 1920x1080 screen the picture
is drawn at its own aspect ratio, 1543x1080 (the runtime keeps the
source's aspect, as for the 640x448 picture before).

## 3. What the game needs: super-sampled render textures

With 4 samples and the high-resolution scanout on a recording of the
first level (`tools/pgs_compare --ssaa 4 --hires`, findings/30), the
scanout was 1280x896 but every 2x2 block had one colour: odd and even
columns and rows were identical (mean difference 0.0). The game draws its
3D into a render target and copies it to the displayed buffer with a
textured sprite (the anti-flicker merge of findings/28 reads that buffer
too). A copy through a single-sampled texture gives every sample the same
colour, so the scanout is pixel-doubled.

With `super_sampled_textures` (`--ssaa-textures`) the copy keeps the
samples: odd and even columns differ by 4.6 on average, rows by 5.4, and
the ladder, the antennas and the fence of the first level have twice the
detail. With 16 samples the edges are also smoothed (2x2 samples per
output pixel); 4 samples give the higher resolution without
anti-aliasing.

GS memory still holds one sample per pixel. In this mode it differs from
the CPU GS's in about 45% of the displayed pixels (one sample is kept,
not the PS2's single draw); up to the first level the game reads no GS
memory back (findings/31 s.2), so nothing on the CPU side sees it.
Comparisons of the two GS (mirror, record, `pgs_compare` without
`--ssaa`) keep one sample.

## 4. What changed

- `src/gs/pgs_device.h/.cpp`: `pgs::Options` (`superSampling`,
  `highResolution`, `superSampledTextures`), passed to
  `Device::create`; `Device::options()` gives what the GPU accepted. A
  device that refuses super-sampling is created again without it.
- `src/gs/pgs_mirror.cpp`: in `gpu` and `show` modes (not `mirror` or
  `record`) the options come from `BEN10_GS_SSAA` (1, 2, 4, 8, 16),
  `BEN10_GS_HIRES` (0 or 1) and `BEN10_GS_SSAA_TEXTURES` (0 or 1). The
  default is the PS2's picture (1 sample; AGENTS.md s.6: enhancements go
  behind an option). With `BEN10_GS_SSAA` at 4 or more the high
  resolution is on unless `BEN10_GS_HIRES=0`; with more than 1 sample
  render textures keep their samples unless `BEN10_GS_SSAA_TEXTURES=0`;
  `BEN10_GS_HIRES=1` with fewer than 4 samples uses 4. So
  `BEN10_GS_SSAA=8` alone gives 1280x896 with anti-aliasing. With more
  than one sample the picture is scaled to the window bilinearly, and with
  the high resolution the window opens at 1280x896. The log line
  `[gs-gpu] picture: ...` gives the settings in effect.
- PS2Recomp patch 0096 (the window): the window texture grows to the
  size of a host frame source's picture instead of clipping it to
  640x512; `setPresentationFilter`, `setHostWindowSize`,
  `setHostFullscreen`; F11 toggles borderless fullscreen.
- `src/gs/gs_async_install.cpp`: `BEN10_WINDOW=<width>x<height>`,
  `BEN10_FULLSCREEN=1` and `BEN10_PRESENT_FILTER=linear|nearest`.
- `tools/pgs_compare`: `--ssaa N`, `--ssaa-textures`, `--hires`; with
  `--dump`, `_scanout.bmp` is the scanout picture.

## 5. Checked (Linux, lavapipe)

- `pgs_compare` on the first-level recording, VBlanks 3600 and 4200,
  4 and 16 samples: scanout 1280x896, detail and smoothed edges as in s.3.
- The game under Xvfb (1920x1080 screen) with 4 and with 8 samples: the
  log reports the samples, high resolution, super-sampled render textures;
  the window opens at 1280x896 and shows the boot notice drawn at that
  size. F11 switches to 1920x1080 borderless and back (a key held for at
  least one host frame; lavapipe runs few frames a second).
- The CPU GS (`BEN10_GS_GPU=cpu`) is not affected: the window keeps its
  640x512 texture and nearest-pixel scaling.

Not checked: speed on a real GPU (16 samples cost the most), the rest
of the game (menus, movies, other levels) at the higher resolution.

## 6. Open

- Windows: speed with 8 and 16 samples on the AMD GPU; any part of the
  game that looks wrong at the higher resolution (half-pixel lines at
  the edge of copied buffers, blurred or shifted HUD).
- ~~The picture's aspect ratio: the runtime scaled by the source's ratio
  (10:7 for 640x448 and 1280x896); a TV showed it at 4:3.~~ Now shown at
  4:3 (1440x1080 on a 1080p screen), or 16:9 in the widescreen mode
  (findings/36, patch 0102); `BEN10_ASPECT=source` keeps the 10:7.
- More than twice the resolution is not in paraLLEl-GS.
