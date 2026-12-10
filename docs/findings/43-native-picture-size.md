# 43. The native renderer's picture: a bar on the left, and drawing at the screen's size

## 1. What was seen

On Windows, native renderer at scale 3 with 2x2 super-sampling, the
game's widescreen mode, borderless fullscreen on a 1920x1080 screen:

- a very thin dark bar along the left edge of the picture;
- the picture did not look like 1920x1080.

## 2. The bar

The native renderer places a PS2 position x at target position
(x + 0.5) x scale (prim.vert, findings/34 s.2.1): the PS2 covers a pixel
when its integer position is inside a primitive, Vulkan when the pixel's
centre is, and the half pixel makes the two agree. Above 1x this puts
each PS2 pixel's sample point on the centre of its block of
scale x scale target pixels, which is right for the 3D (edges at
1/16-pixel positions are cut where the PS2 cuts them).

For a sprite whose left edge is at x = 0, the same rule puts the edge at
0.5 x scale target pixels: the first half block of columns is never
drawn. The game draws its pictures with such sprites (the copy of the 3D
buffer and the 2D screens), so the picture had 0.5 x scale undrawn
columns on the left and rows at the top, 1.5 presented pixels at scale 3.
At 1x the rule gives exactly the PS2's pixels, which is why it was not
seen before.

Measured with `ben10_pgs_compare --native --native-scale 3 --dump` on the
first-level recording of findings/30, the presented picture at VBlank
3600:

| | column 0 | column 1 | row 0 |
|---|---|---|---|
| before | black | darker | about half as bright |
| after | as column 2 | as column 2 | as row 1 |

The fix (`src/gs/native/shaders/prim.vert`, `prim.frag`): sprites carry a
flag (`FLAG_SPRITE`, from the draw's PRIM) and are placed at
x x scale + 0.5 instead, so their edges land on block boundaries; their
interpolated values (UV, STQ, colour) are moved back by
-(scale - 1) / 2 target pixels with the screen-space derivatives, so each
target pixel samples the texture where it did before (exact: the values
are linear in screen space). Triangles keep their rule. At 1x both rules
are the same, so nothing changes there.

Wrong turn: the first version moved every primitive to the sprite rule.
The 3D then differed more from the CPU GS at the blocks' centres (pixels
off by more than 8: 3.4% against 0.12% before), its edges moved by a
third of a PS2 pixel. With the rule for sprites only, the 3D buffer is
again identical to before (0.123% off by more than 8, mean 0.58).

## 3. A picture of the screen's size

The renderer drew at a multiple of the PS2's 640x448: scale 3 is
1920x1344, then scaled to the 1920x1080 the picture fills (16:9). 1344
lines into 1080 is not a 1080p picture, and with nearest scaling, which
the first PC Settings menu could set (s.4), whole lines were dropped.

The renderer now takes one scale across and another down
(`RendererOptions::scaleY`; surfaces, scissors, the vertex scale, render
targets sampled as textures and the presentation all use both).
`BEN10_NATIVE_SCALE=screen` (the menu's "Screen"): the presenter reports
the rectangle the picture fills once it has been stable for half a second
(`host::setPictureAreaListener`), and the renderer draws at exactly that
size: 1920x1080 in the 16:9 mode on a 1080p screen (3 x 2.41), 1440x1080
at 4:3. The picture then reaches the screen pixel for pixel; super-sampling
still works on top. It follows the window when it is resized or switched
to fullscreen. Mip bias "auto" uses the geometric mean of the two scales.

`ben10_pgs_compare --native-scale SxSY` replays a recording at two
scales (`3x2.4107` is 1920x1080).

## 4. The scaling filter

The first PC Settings menu (findings/41) wrote `bilinear` for the smooth
filter, but the window code only knew `linear`: choosing "Smooth" gave
nearest scaling. The option is now `auto` (default: what the GS mode
picks, bilinear for pictures larger than the PS2's), `nearest` or
`linear`; `bilinear` is read as `linear`.

## 5. Tests

- Linux, `ben10_pgs_compare`, first-level recording: the bar (s.2); the
  3D buffer at scale 3 unchanged. At `3x2.4107` the presented picture is
  1920x1080 and looks right; against the CPU GS 3.1% of the sampled
  pixels are off by more than 8, at edges: with 2.41 target lines per PS2
  line the sampled pixels' centres are up to a fifth of a PS2 line away
  from the PS2's sample points.
- Not tested: Windows; the game with `BEN10_NATIVE_SCALE=screen` beyond
  the build (lavapipe is too slow at these sizes to reach a level here).
