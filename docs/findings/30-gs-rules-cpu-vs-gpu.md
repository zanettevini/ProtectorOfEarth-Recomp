# 30. The CPU GS and paraLLEl-GS compared offline: Gouraud colour, fog, textures

Status: in progress. Linux (Mesa lavapipe) and Windows (AMD RDNA2, s.7b, s.9).

## 1. The question

On Windows, with a real GPU, the mirror (findings/27 s.8) found that in the
game's 3D 12-16% of the displayed pixels differ between the CPU GS and
paraLLEl-GS, almost all by one 5-bit step, a few more at polygon edges.
Which side follows the GS? On Linux the mirror cannot get that far: the
game and paraLLEl-GS on lavapipe (a CPU Vulkan driver) run out of the
sandbox's 7 GB before the first level (findings/27, findings/29).

## 2. Tools

- **A recording of the GS's input** (`BEN10_GS_GPU=record`,
  `BEN10_GS_GPU_RECORD=<file>`, `src/gs/pgs_mirror.cpp`): the mirror's
  queue goes to a file instead of to paraLLEl-GS: every GIF packet the
  CPU GS received, every VBlank's privileged registers, and every
  `BEN10_GS_GPU_CHECK_EVERY` VBlanks (default 600) the game's own CPU GS
  memory. Format in `src/gs/pgs_view.h`. It is game data and stays out of
  the repository.
- **`ben10_pgs_compare`** (`tools/pgs_compare`): replays a recording into
  a fresh CPU GS (synchronous) and into paraLLEl-GS, without the game, and
  compares them; also checks the replayed CPU GS against the game's.
- **`pgs_synth.py`**: synthetic recordings with one kind of primitive
  (flat, Gouraud, blended, fogged, textured with UV or S/T/Q), to test one
  rule at a time.
- The display helpers shared by the mirror and the tool moved to
  `src/gs/pgs_view.cpp` (displayed buffer, comparison with a histogram of
  the differences, BMP and difference-map pictures).

## 3. First results on synthetic scenes (300 or 200 random triangles)

| Scene | Pixels differing (before patch 0094) |
|---|---|
| flat triangles | 0 (coverage identical since patch 0088) |
| Gouraud | 1.13%, all by one, paraLLEl-GS always higher |
| blended ((Cs - Cd) As + Cd) | 0.001% (4 pixels, by one) |
| fog (XYZF2, random FOGCOL) | 90.6%, by up to 3 |
| textured, UV (nearest) | 0.17% |
| textured, S/T/Q (nearest) | 0.41% |

(A first textured run put the texture inside the frame buffer, so the
triangles sampled the picture being drawn: undefined on both, and the
pictures disagreed everywhere. The texture now sits after the frame.)

## 4. Gouraud colour (patch 0094)

paraLLEl-GS computes a Gouraud channel as `floor(value + 1/256)`
(`compute_combined_color` in its ubershader, with the comment that
interpolated RGBA "seems to require a floor"); its author matched its
rules against the GS. The CPU GS truncated a float interpolation. With
the colour computed exactly from the rasteriser's integer edge values
(patch 0088) and a plain floor, the share stayed at 1.13%: the difference
is the 1/256, not float error. Values within 1/256 below an integer go up
on paraLLEl-GS. PS2Recomp patch 0094 computes, per channel,
`floor((256 N + |D|) / (256 |D|))` with `N = c0 e0 + c1 e1 + c2 e2` and
`|D| = e0 + e1 + e2`, in 64-bit integers. Gouraud scene after the patch:
0.002% (7 pixels, by one: paraLLEl-GS's own float rounding). New test in
PS2Recomp's suite; no other test changed.

## 5. Fog: left open

paraLLEl-GS rounds the interpolated fog coefficient to nearest
(`roundEven`) and computes `floor(FOGCOL + (C - FOGCOL) F / 256 + 0.5)`,
citing evidence that F = 255, FOGCOL = 128, C = 128 gives 128. The CPU GS
uses the GS manual's `(F C + (255 - F) FOGCOL) >> 8` with a truncated
coefficient, which gives 127 there; PS2Recomp's fog test checks the
manual's values. The two differ by up to 3 on most fogged pixels. Without
a capture from the hardware, the CPU GS keeps the manual's formula. The
game's use of fog (which levels, how far) is not measured yet.

## 6. Textures: tried, not adopted

Nearest sampling: 0.17% (UV) and 0.41% (S/T/Q) of the textured pixels
pick a different texel, coordinates on a texel boundary. Bilinear
(scenes `texbilfst`, `texbil`): 26.3% (UV) and 60.2% (S/T/Q) differ,
almost all by 1 to 7.

paraLLEl-GS snaps texture coordinates to sixteenths of a texel
(`floor(uv * 16 + 1/64)`, the GS's 4-bit sub-texel precision), lets the
Vulkan sampler filter between the four texels, and rounds
`255 * colour` to nearest, ties to even (ubershader `sample_texture`).
The CPU GS filters with the full float fraction and rounds half away
from zero. A version of the CPU GS with the same snap and integer
weights (sixteenths, `N / 256` rounded to even) gave: S/T/Q bilinear
60.2% -> 31.9%, UV bilinear 26.3% -> 28.8%, S/T/Q nearest 0.41% ->
0.53%; in the game's level frames (s.7) 12.3% -> 14.1%. On lavapipe the
filtering itself is done by llvmpipe's sampler, whose weights and
rounding are its own, so these numbers measure lavapipe as much as the
rule; a real GPU's sampler differs again. Not adopted: it needs a
reference that is not lavapipe (the mirror on a real GPU, or a capture
from the hardware).

## 7. The game

A recording from boot into the first level (`BEN10_GS_GPU=record`, about
200 seconds with the menus driven by key presses, 1.1 million packets,
2.6 GB with the game's GS memory every 300 VBlanks). Replaying it:

- The replayed CPU GS equals the game's CPU GS at every recorded VBlank
  (0 of 512 pages differ, 3000 to 4500): the recording holds everything
  the GS was given, and the band threads draw what the single-thread
  backend draws.
- paraLLEl-GS fed the whole stream on lavapipe grows by 50-80 MB a second
  until the sandbox stops it (it caches up to a third of what lavapipe
  reports as device memory, 2.6 GB, and more besides). Starting
  paraLLEl-GS a few VBlanks before each compared frame, seeded from the
  CPU GS (`--window 6`, see the tool's header), keeps it under 300 MB and
  also shows what the two draw differently from the same start.
- `ben10_pgs_compare` itself calls paraLLEl-GS's `flush()` before each
  `vsync()`, as paraLLEl-GS's own dump player does; the port's device
  (`pgs_device.cpp`, used by the mirror and the show mode) now does the
  same. It did not change the memory growth on lavapipe.

| VBlank | Screen | Displayed pixels differing (by 8 / more than 8) |
|---|---|---|
| 3000 | loading into the level | 0.007% (all by 8) |
| 3300 | level start | 1.14% (by 8: 1.13%) |
| 3600, 3900, 4200, 4500 | first level, walking | 12.0-12.5% (by 8: 11.0-11.4%, more: 1.0-1.2%, worst 128) |

These are with patch 0094 on both sides. The map of differences (BMPs
from `--dump`) shows scattered single-step pixels over the textured
surfaces and brighter lines on object edges (the camper van). In 16-bit
frame buffers a difference of one in 8-bit colour becomes a 5-bit step
(8) for the pixels near a step boundary, which is why almost every
difference is exactly 8. The level's draws (`--draws`) are triangle
strips with Gouraud colour, S/T/Q textures and alpha blending; TEX1 asks
for bilinear magnification and mipmapped minification (MXL 2, K
negative). Bilinear rounding (s.6) is the likely main source; on
lavapipe it cannot be settled.

Also seen with `--draws`: an upload of a PSMT8 image with DBW 1 (a
buffer width of 64 pixels; PSMT8 pages are 128 wide) lands at different
words of GS memory in the two GS. Each GS reads it back with its own
layout, so the texture looks the same; which layout the GS uses for an
odd PSMT8 buffer width is not checked.

## 7b. On a real GPU (Windows, 2026-12-04)

The mirror (`BEN10_GS_GPU=mirror`, a check every 300 VBlanks) on an AMD
RDNA2 GPU with patch 0094, menus and the first level:

| Screen | Pixels differing (more than 8) |
|---|---|
| boot notices, legal text | 0.00-0.55% (0.00%) |
| loading | 1.23% (0.01%) |
| first level, 3D | 11.6-16.7% (0.03-1.45%) |

Before patch 0094 the same screens of the level gave 12-16% (findings/27
s.8): the Gouraud rule was not the main source in the game. In the
pictures at VBlank 3600 and 4500, paraLLEl-GS is one step darker in about
three quarters of the differing pixels (31,268 lower, 10,116 higher, 109
mixed at 3600; 33,247 / 14,436 / 190 at 4500), spread evenly over the
textured ground and walls, with the higher ones mostly on object edges
and the HUD. A bias that one-sided points at a rounding rule applied to
most textured pixels (bilinear filtering, s.6, or the texture function),
not at coverage. The real GPU's sampler, unlike lavapipe's, is the
reference paraLLEl-GS was tuned on, so the bilinear experiment of s.6 is
worth repeating there (an A/B switch in the CPU GS, or `ben10_pgs_compare`
built on Windows).

## 8. Texture rules as switches (patch 0095)

PS2Recomp patch 0095 makes two of paraLLEl-GS's texture rules switchable
in the CPU GS (`GSCpuBackend::TextureRules`, off by default), set by
`BEN10_GS_TEX_RULES` in the game (`src/gs/gs_texture_rules.cpp`) and by
`--tex-rules` in `ben10_pgs_compare`:

- `sixteenths`: the s.6 experiment (coordinates snapped to sixteenths,
  bilinear weights in sixteenths, halves rounded to even).
- `mipmaps`: TEX1's level of detail. The CPU GS never read MIPTBP: it
  always sampled level 0, and chose bilinear whenever MMAG or a linear
  MMIN was set. With the switch, for S/T/Q textures: LCM 0 gives
  `ceil(-log2|Q| * 2^(L+4) + K) / 16`, LCM 1 gives `K >> 4`; a positive
  LOD uses MMIN's filter, otherwise MMAG's; MMIN's mipmap modes read the
  nearest level up to MXL from MIPTBP1/MIPTBP2. Without a mipmap mode MMAG
  alone decides, as in paraLLEl-GS. Not done: trilinear blending, MTBA,
  FST textures. The level's draws use TEX1 with MXL 2, LINEAR_MIPMAP_NEAREST
  and K = -4.19 (s.7).

The level frames of the recording (VBlanks 3600-4500, `--window 6`), on
lavapipe:

| CPU GS rules | Pixels differing | More than 8 | Worst | Mean (R) |
|---|---|---|---|---|
| default | 12.0-12.5% | 1.00-1.18% | 128 | 0.64-0.76 |
| sixteenths | 12.8-14.1% | 0.83-1.16% | 120 | 0.61-0.78 |
| mipmaps | 10.7-11.0% | 0.01-0.17% | 16-24 | 0.39 |
| both | 10.9-11.8% | 0.000% | 8 | 0.35-0.38 |

Mipmapping is what the game's 3D was missing: with it the differences
larger than one 5-bit step almost disappear and the mean halves, on any
sampler (choosing a level does not depend on the sampler's precision).
What remains is one step on about 11% of the pixels, the bilinear
rounding of s.6, which lavapipe cannot settle; with both switches no
pixel differs by more than one step. Next: the same table from the mirror
on a real GPU (Windows), to decide the defaults.

## 9. On a real GPU: both rules on by default

The maintainer ran the mirror on Windows (AMD RDNA2, Vulkan 1.4) four
times through the menus and the first level up to the second fight, with
`BEN10_GS_TEX_RULES` unset, `sixteenths`, `mipmaps` and `all` (a check
every 300 VBlanks; the runs are not frame-aligned, so rows of the same
VBlank are not the same scene):

| CPU GS rules | Boot, menus (VBlanks 300-1800) | First level (3D) | More than 8 in 3D |
|---|---|---|---|
| default | 0.00-0.55% | 10.0-15.1% | 0.00-1.34% |
| sixteenths | 0.00% | 1.6-4.6% | 0.01-1.41% |
| mipmaps | 0.01-0.63% (1.2-13% where 3D shows) | 9.1-14.5% | 0.00-0.09% |
| all | 0.00% | 0.5-1.7% | 0.00-0.01% |

On a real GPU's sampler the sixteenths rule removes most of the one-step
differences (lavapipe's sampler had pointed the other way, s.6 and s.8),
mipmapping removes the large ones, and with both the boot and menu
screens match exactly and the level differs in about 1% of the pixels,
by one step. The port now turns both rules on by default
(`src/gs/gs_texture_rules.cpp`); `BEN10_GS_TEX_RULES=none` (or one rule)
goes back, and `ben10_pgs_compare` uses the same default. PS2Recomp's own
default stays off (patch 0095), so its tests are unchanged.

GS memory still differs in 316-337 of 512 pages with both rules: render
targets and buffers that are not displayed, textures uploaded as PSMT8
with an odd DBW (s.7), and the remaining one-step pixels. Not looked at
yet.

## 8. Open

- Fog (s.5): needs a reference that is not lavapipe.
- ~~Bilinear rounding and mipmapping (s.6, s.8)~~: both on by default
  since s.9.
- The remaining ~1% of one-step pixels in 3D and the differing GS memory
  pages with both rules (s.9).
- Trilinear filtering, MTBA and FST textures under the mipmaps rule
  (s.8).
- The game's 3D compared after patch 0094 on a real GPU (the Windows
  mirror, `BEN10_GS_GPU=mirror`): the 12-16% measured before (findings/27
  s.8) against the same numbers after.
- PSMT8 uploads with an odd DBW (s.7).
