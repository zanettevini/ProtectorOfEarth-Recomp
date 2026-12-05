# 33. What the game asks of the GS: a census for a native renderer

Status: measured on the first-level recording of findings/30 (boot to the
first level's fights, 4,702 VBlanks, 6.7 million primitives). Menus,
movies and later levels are only partly in it.

## 1. What was asked

The maintainer chose a native renderer (decision D19): the game's
primitives drawn as GPU triangles at any resolution, instead of emulating
the GS pixel by pixel (paraLLEl-GS, findings/31-32). A native renderer has
to reproduce every GS feature the game uses, and only those. This finding
lists them.

## 2. How it was measured

`ben10_pgs_compare FILE --cpu-only --census` replays the recording through
PS2Recomp's GS frontend with a counting backend in front of the CPU
rasteriser (`tools/pgs_compare/gs_census.h`): every primitive's state is
counted (primitive type, frame and depth buffer, blend equation, tests,
texture format and filtering, clamp modes), and textures whose address
was drawn into earlier are reported as render targets read as textures.
`--passes V` lists the runs of primitives with the same state between
VBlank V-1 and V (one frame).

The replay takes 5.5 minutes on Linux for the whole recording.

## 3. The census (whole recording)

| What | Values seen | Share |
|---|---|---|
| Primitives | triangle strips (STQ, Gouraud, blend on) | 95% |
| | sprites (untextured: clears; UV: copies) | 4% |
| | triangle fans, untextured strips, triangles | 1% |
| | points, lines, fog, AA1 | none |
| Frame buffers | all PSMCT32, except the display buffer (PSMCT16S) | |
| Depth buffers | PSMZ24 (the 3D), PSMZ32 (a clear trick, s.4) | |
| Blend (A-B)*C+D | (Cs-0)*FIX+0, FIX 128 (= Cs, opaque) | 84% |
| | (Cs-Cd)*As+Cd (alpha blending) | 11% |
| | (Cs-Cd)*FIX+Cd, FIX 128 (= Cs) | 0.7% |
| | (Cs-0)*As+Cd (additive) | 0.5% |
| | (0-0)*FIX+Cs (= Cs) | 0.2% |
| Alpha test | off; GEQUAL 64 or 96 with AFAIL FB_ONLY (colour written, depth not) | |
| Depth test | GEQUAL (3D), ALWAYS (2D); destination alpha test never | |
| Textures | PSMT8 and PSMT4 with a PSMCT32 CLUT (CSM1), PSMCT32; 8x8 to 512x512 | |
| Texture function | TFX 0 (modulate) almost always; 1 (decal) and 2 (highlight) in copies | |
| Filtering | bilinear; mipmaps (MXL 2, LINEAR_MIPMAP_NEAREST) on 16% of textured primitives | |
| Clamp | REPEAT, CLAMP, REGION_CLAMP | |
| Other | COLCLAMP 1; dithering only in the final copy; no PABE, FBA, SCANMSK | |
| Uploads | host-to-local only (no local-to-host, no local-to-local) | |

## 4. One frame (VBlank 3601)

The game draws at 30 fps (every other VBlank). Buffer addresses are in
pages (FBP, ZBP) and blocks (TBP0):

1. **Depth clear.** 20 untextured sprites, 32 pixels wide, draw colour 0
   into frame buffer 0xDC (640x224, PSMCT32) with depth buffer 0x122
   (PSMZ32) and depth 0. 0xDC is the 3D's depth buffer and 0x122 is
   0xDC + 70 pages: the top half of the 640x448 depth buffer is cleared
   as colour, the bottom half as depth, in one pass.
2. **The 3D** into frame buffer 0x50 (640x448, PSMCT32) with depth buffer
   0xDC (PSMZ24, GEQUAL), with textures uploaded just before each group
   of strips (PSMT8/PSMT4 levels and their CLUT).
3. Some strips use texture 0x2D20, a 128x128 PSMCT32 render target the
   game drew into (frame buffer 0x169, blend (0-0)*FIX+Cs) on another
   frame.
4. **Alpha clear.** Sprites over frame buffer 0x50 with FBMSK 0xFFFFFF
   (only alpha written) set its alpha to 0; then the shadows (black
   strips with an 8x8 texture).
5. **A copy** of frame buffer 0x50 (as texture 0xA00, TFX decal, point
   sampling) into frame buffer 0x173, in 20 sprites.
6. Depth clear again (as in 1).
7. **The display copy.** Frame buffer 0x50 (texture 0xA00, TFX highlight,
   blend = Cs) into the display buffer 0x0 (PSMCT16S, dithered) in 20
   sprites.
8. **Background clear** of frame buffer 0x50 to (64, 138, 255) for the
   next frame (scissor to 512 lines).

The display reads frame buffer 0x0 through both circuits (DISPFB1 with
DBY 1, DISPFB2 with DBY 0, PMODE merge 50%): the anti-flicker blend of
findings/28. A full-screen 640x448 PSMCT32 image is sometimes uploaded and
drawn into 0x50 with a sprite (595 times in the recording).

## 5. What this means for a native renderer

- Few buffers, all known: the 3D frame buffer and its depth buffer, the
  display buffer, one 128x128 render texture, and the copy at 0x173.
- The tricks a renderer must recognise: the depth clear drawn as colour
  into the depth buffer's address (s.4 step 1), the alpha-only clear
  (FBMSK), render targets sampled as textures (0xA00, 0x2D20), and the
  final copy into a 16-bit buffer.
- Every blend equation maps to standard GPU blending with the PS2's alpha
  scale (128 = 1.0); alpha-test FB_ONLY needs two draws (pass with depth
  write, fail without).
- Textures need GS memory decoding (swizzled PSMT8/PSMT4/PSMCT32 and the
  CLUT) and a cache invalidated by uploads.

## 6. Open

- The pass that draws the 128x128 render texture (frame buffer 0x169) and
  what it is.
- What the copy into 0x173 is for (uploads later overwrite part of it).
- How often source alpha exceeds 128 in alpha blending (the PS2 then
  blends with a factor above 1).
- Menus, movies, the other levels and two-player mode: not in this
  recording.
