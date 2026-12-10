# 34. The native renderer (decision D19)

Status: draws the game on Linux (Mesa lavapipe) from boot to the first
level, at 1x close to the CPU GS and at any scale; opt-in
(`BEN10_GS_GPU=native`); on Windows (AMD) 30 fps at scale 1, 3 and 4 with
2x2 super-sampling (s.5). Render targets tiled as textures were clamped
above 1x (Heatblast's black hands, s.6): fixed.

## 1. What was asked

The maintainer chose to draw the game's primitives as GPU triangles at
any resolution instead of emulating the GS pixel by pixel (D19), with
Vulkan. [findings/33](33-gs-usage-census.md) lists what the game asks of
the GS: the renderer covers that.

## 2. How it is built

| Part | File | What it does |
|---|---|---|
| Recorder | `src/gs/native/native_recorder.*` | a `GSRasterBackend`: PS2Recomp's GS frontend still parses the GIF stream; every primitive (with its draw state), upload and CLUT load is recorded, in order, into a frame (`native_frame.h`) |
| Renderer | `src/gs/native/native_renderer.*` | replays a frame with Vulkan through Granite on its own thread, presents the CRT output |
| Shaders | `src/gs/native/shaders/` | GLSL compiled to SPIR-V headers at build time by glslang 16.7.0 (fetched by CMake) |
| Game set-up | `src/gs/native/native_install.*` | `BEN10_GS_GPU=native`: recorder as the GS backend, renderer thread, the game's VBlank handler hands it each VBlank's work, the picture goes to the window (host frame source, patch 0090) |
| Offline check | `tools/pgs_compare --native` | replays a recording (findings/30) into the CPU GS and the native renderer and compares them |

### 2.1 Vertices

Positions in PS2 pixels (XYOFFSET subtracted, 1/16-pixel precision kept),
half a pixel added before scaling: the GS covers a pixel when its integer
position is inside the primitive, Vulkan when its centre is, so the two
agree at 1x and PS2 pixel centres stay on target pixel centres at any
scale. Depth is Z × 2^-32 for every depth format (exact in a float for
Z24 and Z16). Flat shading takes the last vertex's colour; sprites become
two triangles. S, T, Q, U, V and colour are interpolated linearly in
screen space (`noperspective`) and S/Q, T/Q divided per pixel, as the GS
does. Sprites are placed differently above 1x (edges on block
boundaries), see [43](43-native-picture-size.md) s.2.

### 2.2 Buffers (surfaces)

One Vulkan image per GS buffer, found by address. A buffer whose address
lies a whole number of page rows inside another of the same width, within
the lines drawn into it so far, is that one from a lower line (a row
offset), unless it would not fit; a buffer starting exactly at the
address is preferred. A new surface takes over the surfaces of the same
width that start inside it. Colour surfaces are
R16G16B16A16_SFLOAT holding RGB / 255 and alpha / 128: alpha 128 is 1.0,
so the GS blend factor As is the plain SRC_ALPHA factor and stored alpha
keeps the GS value. Depth surfaces are D32_SFLOAT.

The tricks of findings/33 s.4:

- Colour drawn at a depth surface's address writes that depth (the
  game's depth clear: colour 0 into the top half of its depth buffer
  while the same sprites write depth 0 into the bottom half). On the
  first frame the clear comes before the depth buffer exists; the colour
  surface it created becomes the depth surface.
- A host upload ends a colour surface drawn at those pages (the pages
  hold the upload now). Depth surfaces stay: the game uploads a full-screen
  picture into its depth buffer's memory between 3D frames and clears the
  depth before the next.
- A texture at a colour surface's address samples that surface, at the
  renderer's scale, wrapped as the draw's CLAMP register says (REPEAT
  tiles it; s.6).
- The images of ended surfaces are kept in a small pool and reused: the
  game uploads textures into the pages of its frame copy (0x173) every
  frame, which ends that surface each time (7 images allocated up to
  VBlank 4200 of the recording instead of one a frame).

### 2.3 Textures

The renderer keeps its own copy of GS memory by replaying the uploads
through PS2Recomp's CPU backend (its swizzling), loads the CLUT itself
(CLD rules, CSM1 order) and decodes textures (PSMCT32/24/16, PSMT8 and
PSMT4 through the CLUT, TEXA) into RGBA8 images. The cache keys on the
texture's registers and the CLUT's contents; after an upload touches its
pages, a texture is checked against its GS memory (a hash) before reuse.
The game uploads most textures again every frame and reloads the same
CLUT with every TEX0: keying on the load instead decoded 75,928 textures
up to VBlank 4200 of the recording; now 1,622, with 31,378 found
unchanged after an upload.

### 2.4 Pixels

- Blending: (A-B)·C+D mapped to Vulkan blend factors and operations
  (every combination of the census exactly; a few unused ones are
  approximated and counted). Alpha is written unblended (the GS writes As).
- Alpha test in the shader; AFAIL FB_ONLY, ZB_ONLY and RGB_ONLY as a second
  draw of the failing pixels with depth or colour writes off.
- Depth test NEVER/ALWAYS/GEQUAL/GREATER; ZMSK; FBMSK as a colour write
  mask per channel; scissor.
- Texture functions MODULATE/DECAL/HIGHLIGHT/HIGHLIGHT2 in the GS's 128 =
  1.0 scale; REPEAT, CLAMP, REGION_CLAMP, REGION_REPEAT; bilinear when
  TEX1 MMAG is set.
- Mipmaps as the GS picks them: LOD = K + 2^L · log2(1/Q) (or K with
  LCM), in 1/16 steps rounded up, the filter by its sign (MMAG/MMIN), the
  nearest level; levels from MIPTBP1/2, decoded into the texture's mip
  levels. `BEN10_NATIVE_MIP_BIAS` adds levels (an option).
- Anti-aliasing (an option, `BEN10_NATIVE_SSAA=N`): everything drawn at N
  times the scale, N×N samples averaged per presented pixel.
- 16-bit buffers keep 5 bits per channel, with DIMX dithering when DTHE
  is set, as on the PS2 (the game's display buffer). Option: full colour.

### 2.5 Presentation

The CRT circuits read their display buffer (DISPFB, DISPLAY) from the
surfaces and PMODE merges them (ALP or circuit 1's alpha; SLBG). The game
shows its display buffer through both circuits one line apart merged 50%
(findings/28); option: one circuit only. The picture is copied back and
given to the window (10 MB a frame at 1920x1344 with 4-byte pixels). A
VBlank with no new work and the same CRT registers keeps the last
picture without presenting again. `BEN10_NATIVE_READBACK=async` copies
the picture back without waiting: each presentation hands over the
previous one, and a VBlank with nothing new hands over the copy still in
flight (the game draws at 30 fps, so about
every other VBlank). Without Python at configure time (glslang's build
needs it) the renderer is not built and `BEN10_GS_GPU=native` falls back
to paraLLEl-GS with a log line.

## 3. Checked (Linux, lavapipe)

`ben10_pgs_compare game.pgsr --cpu-only --native` on the first-level
recording of findings/30:

| What is compared | Where | Result |
|---|---|---|
| frame buffer 0x50 (the 3D) just before the game copies it | menus, logos (VBlanks 601-3003) | identical |
| | first level (VBlanks 3301-4201) | mean difference 0.1-0.5 per channel; 0.009-0.08% of pixels off by more than 8, worst 30; alpha identical |
| the presented picture (`--native-sharp`) against the CPU GS's display buffer | menus, logos | 0.04-32% of pixels off by one 5-bit step (dithering of colours that differ by one before quantisation), none by more |
| | first level | 0.01-0.2% of pixels off by more than one step, worst 24 |

At `--native-scale 3` the picture is 1920x1344 with geometry drawn at
that resolution. The game itself (`BEN10_GS_GPU=native` under Xvfb)
boots to the title screen and plays the first cutscene; no primitive was
skipped, no transfer other than uploads, no GS memory read by the game.

## 4. Wrong turns

- The first comparison showed the 3D 256 lines too low: the draws into
  buffer 0x50 had gone into a surface created for buffer 0x0 (one
  primitive draws there), 0x50 being 8 page rows into it, beyond its 512
  lines. Surfaces now only match when the buffer fits, and an exact
  address is preferred.
- At 3x the copies of the 3D (sprites sampling buffer 0x50) were read on
  the PS2's texel grid, undoing the scale: render targets are now sampled
  at their own resolution.
- Textures were decoded again after every CLUT load and every upload
  (s.2.3).
- With the base level only, 1.6-1.8% of the 3D's pixels were off by more
  than 8; with the GS's mipmap rule, 0.3%.
- The last large differences (black patches of ground beside the park
  sign, up to 255) were the ground texture at page 0x185 read from the
  128x128 render target at page 0x169: 0x185 is 14 page rows into that
  surface's 512-line capacity, below the 128 lines ever drawn. Found by
  tracing one pixel through the frame on both sides (`--passes V --pixel
  X,Y` lists the CPU GS's draws over a pixel and its value after each);
  a texture's CLUT and GS memory were the same on both sides. Containing
  surfaces now match only within their drawn lines: 0.08% off by more
  than 8, worst 30.

## 5. Windows

The maintainer's PC (AMD RX 6750 XT, Vulkan 1.4.315), 2026-12-05, with
`BEN10_NATIVE_SSAA=2`, `BEN10_NATIVE_MIP_BIAS=auto`, `BEN10_NATIVE_SHARP=1`,
`BEN10_NATIVE_FULL_COLOUR=1`, fullscreen:

| Scale | Picture | Result |
|---|---|---|
| 3 | 1920x1344, drawn at 3840x2688 | 30 fps steady (the game's own rate) past VBlank 6000, "game waited 0 times", no primitive skipped, no GS memory read |
| 4 | 2560x1792, drawn at 5120x3584 | the same, past VBlank 9000 |

The first run at scale 1 used an executable built before the renderer;
the second one (the same day) ran at 30 fps from the menus into the first
level. A video of the first level at scale 3 with `BEN10_60FPS` showed
Heatblast's hands black (s.6) and black patches elsewhere.

## 6. Heatblast's black hands: a tiled render target clamped

Reproduced on Linux at any scale above 1 (1.5 and 2 included, with or
without super-sampling or mip bias), never at 1. Two tools were added to
find it (both off unless set):

- `BEN10_NATIVE_SCALE_FROM=<file>`: the renderer draws at 1x, the fast
  way to reach a scene on lavapipe, and each time the file is written it
  switches to the "scale ssaa bias" in it (`BEN10_NATIVE_SCALE_FROM=<V>`:
  to the options, at VBlank V).
- `BEN10_NATIVE_PIXEL=x,y`: every 300 VBlanks, the draws whose bounding
  box holds that pixel of their buffer, with their state.

The draws over a hand: Heatblast's body (879 vertices) and hands (45) are
textured with the 128x128 render target at page 0x169 (TBP0 0x2D20,
PSMCT32), which the game draws its fire into; CLAMP is 0, REPEAT on both
axes, and the texture coordinates go beyond one tile. Above 1x such a
texture is sampled from the surface at its own resolution
(`sampleRenderTarget`, s.4), which clamped every coordinate to the
texture's edges: REPEAT was lost and the hands read the tile's black
edge. At 1x the surface goes through the normal texture path, which
wraps. Now the render-target path wraps each axis as WMS/WMT say (REPEAT
tiles, CLAMP and REGION_CLAMP clamp; REGION_REPEAT is clamped to its
region), for nearest and bilinear sampling. Checked: the hands glow at
1.5x, 3x and 3x with 2x2 super-sampling as at 1x; `pgs_compare --native`
at 1x unchanged (first level 0.08% of pixels off by more than 8, worst
30), at 2x only edge differences.

The other black patches in the video may be the same fault (anything
else textured from a tiled render target); not checked one by one.

## 7. Open

- Windows (AMD): the picture after the fix of s.6, and whether black
  patches remain.
- Fog and points/lines are not drawn (not in the census).
- The copy back to the window (a shared image instead, D19).
- Improvements: super-sampling anti-aliasing (`BEN10_NATIVE_SSAA`) and a
  mip bias (`BEN10_NATIVE_MIP_BIAS`) are in; widescreen and anisotropic
  filtering are not.
