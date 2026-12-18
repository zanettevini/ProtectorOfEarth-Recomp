# 59. Draws that sample their own render target: drawn from a copy

## 1. What was seen

A Windows run of the Hoover Dam boss fight (2026-12-18): parts of the
textures flickered, the HUD vanished again and again, and so did the
boss's health bar. The native renderer's periodic line counts "feedback
draws skipped": 1 from the title screen on, then, in the boss fight, 618
-> 1,400 -> 4,480 -> 6,646 within about 10,000 VBlanks. A run through
the first two levels counted 131 in the first level and 456 in the
second, in bursts.

## 2. What they are

`NativeRenderer` samples a texture from a render target (a surface) when
the texture's address lies in the lines drawn into that surface. When
that surface is also the draw's colour target, the draw reads the buffer
it writes. On the PS2 this is ordinary: the GS reads GS memory as it was
before the draw's pixels land (art kept below the picture in the same
buffer, or the picture itself for an effect). Vulkan cannot sample an
image that is the current colour attachment, and the renderer skipped
these draws ("needs a copy (not done)").

Which of the boss fight's elements read their own surface was not traced
(the HUD pieces and the boss bar are the likely ones, by what vanished);
the counts rise exactly in the scenes where things vanished.

## 3. The change

`feedbackCopy` (src/gs/native/native_renderer.cpp): the render pass
ends, the rows and columns the texture can address (TEX0 TW/TH from the
texture's row in the surface, scaled to the surface's pixels) are copied
from the surface to a scratch image of the surface's size, at the same
place, and the draw samples the scratch image with the same coordinates.
The pass then starts again. The draw is still skipped (and counted as
before) only if the scratch image cannot be made. The periodic line now
says "N feedback draws from a copy, M feedback draws skipped".

The copy is what the GS would read for texels the draw does not itself
write; texels a draw both reads and writes are read from before the draw
(the GS reads through its texture cache, so this is the usual result too).

## 4. Tested

Linux (llvmpipe): the title screen's one feedback draw now goes through
the copy ("1 feedback draws from a copy, 0 skipped"), the picture is as
before. The boss fight is not reproducible here: to be checked on
Windows (the HUD and the boss bar should stay, and the line should show
copies and no skips).

## 5. Open

- The cost: each such draw ends the render pass and copies its texture's
  rows. A burst of many per frame at a high resolution may cost frame
  rate; not measured.
