# 65. The Oil Derrick boss profiled; buffer copies without allocations; black lines and a black bar

The maintainer replayed the Oil Derrick boss fight (level 44) on Windows
on 2026-12-19 with the changes of findings/64 and the profiler on (game
thread and VIF1 worker, 10 s windows, `ben10_poe.map` from the same build
to name the addresses).

## 1. The level's summary, before and after findings/64

| | findings/64 run | this run |
|---|---|---|
| length | 2 min 42 s | 2 min 27 s |
| frames/s on average | 35.5 | 30.9 |
| under full speed | 30 s | 12 s |
| 60 fps fell back to 30 | 14 times, 122 s | 7 times, 137 s |
| slowest second | | 30 frames/s |

The switching is down to half and the fight runs steadily at 30. The
`[spu2]` line still counts about 77,000 frames the host waited for in the
fight (about 1.6 s); how it sounded is to be asked.

## 2. Where the time goes (windows 2-15, the fight)

**VIF1 worker**: idle (waiting for work) 27-42% of each window, so it is
busy about 65% at 30 fps. That is about 22 ms of work per game frame;
60 fps would need it under 16.7 ms. Of all its samples:

| What | Share |
|---|---|
| waiting (ntdll) | 47% |
| VU1 microprograms (`Core::resume`/`run`, translated blocks) | 49% |
| of that, the four hot loop blocks (b3650, b0E98, b14F8, b39E8; all with lean bodies, so Fast VU Math applies) | about 26% |
| XGKICK and pipelines (`progressXgkick`, `flushPipelines`, `xgkickEvent`) | about 12% inclusive |
| GIF packets to the arbiter (`submitGifPacket`) | 4% inclusive, a vector allocation per packet among it |
| UNPACK (`processVIF1Data` itself and `unpackPlain`) | about 4% |

**Game thread**: waiting 57-66% of each window at 30 fps (46% of its
samples in `_Cnd_timedwait` under `EeScheduler::processDueDeadlines`).
Of its busy time:

- VU0 microprogram calls: 17% of all samples (`executeVU0Microprogram`,
  `runVu0Direct`).
- Copying the VIF1 DMA chains at the kick (`writeIORegister` ->
  `std::vector::insert`): 6.4% of all samples, about a sixth of the busy
  time, almost all of it in `memcpy` and the heap. The chain buffers kept
  for reuse were freed above 4 MB and a new one grew by doubling, so each
  big frame list allocated again and touched fresh pages.
- The scheduler's event vector insert: 1.9%.

So 60 fps in this fight is limited by the VU1 work of its effects (spray,
rain, sea), as findings/64 concluded from the log. The VU1 code is already
the fast lean bodies; what is left is findings/52 s.6 and findings/56 s.4
(lean bodies for more blocks, cheaper XGKICK handling), not a change for
the first release.

## 3. The change (patch 0120)

1. `GifArbiter` keeps its packet entries after `drain()` and reuses their
   buffers (`assign`, no zero fill before the copy); `m_count` says how
   many are queued. Packets submitted while draining still run after the
   sorted ones, as before. Buffers above 4 MB are released after a drain.
2. Chain buffers up to 32 MB are kept for reuse (at most 64 buffers and
   96 MB together). A chain's buffer is reserved for the largest chain so
   far (`PendingTransfer::isChain`); the direct copies in `startVif1Job`
   reserve their exact size.

Expected: a few per cent of the VIF1 worker and a good part of the game
thread's chain copy. Not enough for 60 fps in this fight (s.2); to be
measured with the profiler in the same fight.

Tested: Linux build, ctest, the game to the title screen with pictures as
before (llvmpipe). Not run on Windows yet.

## 4. Black lines in the sea and a black bar on a menu

Seen on the same day (screenshots): in Oil Derrick, rows of evenly spaced
black dots along the edges of the sea's grid and long thin black lines
across it, also in other levels; on the level's results screen ("Replay
Location / Next Location") the bottom of the picture is black from about
85% of its height down, with the panel's green frame still drawn over it.

What the pictures say:

- The dots and lines follow polygon edges of the sea (rows of the grid
  and a diagonal), are one target pixel thin, and show what is behind the
  sea (black). This is a sub-pixel gap between neighbouring polygons whose
  shared edge does not have exactly the same vertices: at 640x448 a gap of
  1/16 pixel rarely contains a pixel centre, at 3x scale (1080p) it does
  every few pixels, hence the regular dot pattern. The native renderer's
  rasterisation (prim.vert: PS2 pixel + 0.5, then scaled) does not open
  gaps between polygons with identical vertices, so the vertices differ.
  Two candidates: (a) the game's data itself (patches transformed
  separately; the PS2 at 1x shows it rarely or never), the usual case of
  lines when emulators upscale; (b) Fast VU Math: the lean fast copy and
  the exact block (run when a lean body cannot enter) can round a vertex
  differently in the last bit, so the same vertex computed in two batches
  can land 1/16 pixel apart.
- The black bar: everything but the frame's lines is missing below one
  line, so the lower layer of that screen (the map picture and the panel's
  fill) is not drawn there. The maintainer plays with the game's own 16:9
  mode on (`widescreen = 1`), a mode the game's developers never switched
  on (findings/36); its path for this screen is a candidate, as are the
  native renderer's copies (findings/59).

The checks that separate them, in the launcher's Settings, one at a time,
at the same places:

1. Fast VU Math off: if the sea's lines go, (b).
2. Resolution 1x: if they go only there, (a).
3. Widescreen off, on the results screen: if the bar goes, the game's
   16:9 path.
4. Renderer "CPU GS" (Experimental) on the results screen: if the bar
   goes, the native renderer.

## 5. Check 2 done: it comes with the resolution (2026-12-19)

The maintainer compared one spot at the start of the Grand Canyon level
(standing still, the PC Settings Graphics page open over it), Fast VU Math
on both times: at "Screen" (1920x1080) a thin dark line runs down the sky
from the top edge to the horizon, slightly slanted and made of straight
pieces, each a different edge of the sky's polygons; at 1x the same
picture has no line. So the gaps exist in the vertex positions and the PS2
resolution hides them (none contains a PS2 sample point); the larger
picture samples between them. Check 1 (Fast VU Math off at "Screen", the
same spot) still decides between the game's data and the fast VU math.

If it is the game's data, a fix in the native renderer: above 1x, push the
edges of opaque triangles out by about half a target pixel (on the CPU,
where `Recorder::Submit` turns each primitive into its own three
vertices), so gaps narrower than a target pixel close; blended draws keep
their exact edges (an overlap would show as a brighter seam).

## 6. Check 1 done: the game's data; gaps closed above 1x

With Fast VU Math off the sky's line at "Screen" stays (the maintainer,
2026-12-19), so the gaps are in the game's vertex positions, not in the
VU math. The same run kept the results screen's black bar with
widescreen off, so the game's 16:9 path is not its cause either (s.4).

The fix (`pushEdgesOut` in `src/gs/native/native_renderer.cpp`, applied in
`emit`): above 1x, every edge of an opaque triangle is pushed out by half
a target pixel, so gaps up to one target pixel wide close. Each vertex
moves along the miter of its two edges in target pixels (limited to 3 at
sharp corners); colours, depth and texture coordinates stay with the
vertex. Not for blended draws (ABE: an overlap would show as a seam),
sprites (2D, already edge-aligned, findings/43), or colour drawn into a
depth buffer. At 1x nothing changes. Option: "Close Gaps"
(`close_gaps`, `BEN10_NATIVE_CLOSE_GAPS`, on; 0 turns it off, next start),
in the PC Settings Graphics page and the launcher's Experimental tab.

Side effects: opaque objects are half a target pixel larger at their
outlines (a sixth of a PS2 pixel at 3x), and the texture of each triangle
stretches by that much.

Tested: the arithmetic on two triangles with a 0.05 pixel gap at 3x (both
windings; the gap closes, each edge moves 1/6 PS2 pixel); the game on
Linux at 3x to the boot screens. A 3D level was not reached here; the
lines are to be checked on Windows at the Grand Canyon sky and the Oil
Derrick sea.

## 7. The first version did not close the sky's line; outlines only

The maintainer ran build b10d2d6 with `close_gaps = 1` at "Screen"
(2026-12-20): the sky's line in Grand Canyon stayed. The first version
skipped blended draws (ABE), and the likely reason is that the sky is
drawn with blending on; not traced (BEN10_NATIVE_PIXEL would show it).

Blended draws could not simply be included: pushing every edge out makes
the triangles of a mesh overlap along the edges they share inside (a
quad's diagonal), which a translucent mesh would draw twice. The second
version (`GapCloser` in `native_renderer.cpp`) moves only each draw's
mesh outline:

1. Vertices with exactly the same position get one id.
2. An edge used by two triangles of the draw is inside the mesh and stays.
   A gap is always between edges that are not shared (shared ones have the
   same vertices), so every gap has outline edges on both sides.
3. Each outline vertex moves once, for all its triangles, to where its two
   outline edges meet after each has moved out by 0.6 target pixels
   (limited to three times that at sharp corners); a vertex with more or
   fewer outline edges moves 0.6 along the sum of their normals. Inner
   vertices do not move, so the mesh stays closed inside.
4. Every non-sprite draw above 1x, blended or not.

Side effects: a draw's outline is 0.6 target pixels larger (objects, and
translucent effects at their edges); where two separate meshes met with a
gap they now overlap by up to about a target pixel, which a translucent
pair draws twice there.

Tested: two quads of two triangles each with a 0.05 PS2 pixel gap, one
draw, 3x: the diagonals stay shared, the outline moves 0.2 PS2 pixels, the
gap closes. The renderer compiled on Linux (`ben10_native`); the game was
not run here this time (no game files in this environment). To check on
Windows at the Grand Canyon sky and the Oil Derrick sea.

## 8. The second version was slow; flat tables, and off by default

With build e38cd2e (`close_gaps = 1`) Grand Canyon ran at 10.6 frames/s
on average (game speed 30%; 8-9 VBlanks/s, "game waited" 966 times per
600 VBlanks), against 58.1 the night before with the first version at the
same place. The cost was the `std::unordered_map` tables of `GapCloser`:
`clear()` walks every bucket, the tables kept the buckets of the largest
draw, and a frame has thousands of draws (114,349 per 600 VBlanks there),
most of them small.

The tables are now open-addressing arrays reused from draw to draw; a slot
counts as used when its stamp equals the current generation, so a draw
costs only its own vertices. Measured on Linux (`-O2`): a draw of 30,000
triangles plus 200 small draws, 4.8 ms per frame; that scene sends about
7,000 triangles per VBlank. The results of the two-quad check are the
same.

Close Gaps is off by default now (`close_gaps = 0`) until it is seen on
Windows to close the sky's line without the slowdown; a settings file
that has `close_gaps = 1` keeps it on.

## 9. Still slow with flat tables: the reads were from GPU memory

Build bc1eba0, Grand Canyon at 6x (2026-12-20): with `close_gaps = 1`
8.8 frames/s (game speed 23%); with `close_gaps = 0` 42.2 frames/s (game
speed 97%). So the table change of s.8 was not the cause. `emit` ran the
gap closer on the vertex buffer itself, which Granite maps from GPU memory
write-combined: writes are fast, reads uncached and many times slower,
and the gap closer reads every vertex several times. (The first version,
which also read there, touched only the opaque draws.) It now works on a
copy in ordinary memory (`m_gapScratch`) and copies the result into the
buffer.

The 42 frames/s with the option off is the cost of 6x (3840x2688 inside,
four times the pixels of "Screen"); the same place ran at 58 frames/s at
"Screen" with b10d2d6.

Tested: the renderer compiled on Linux; the game was not run here.

## 10. Speed back; the sky's line only partly closed

Build 9504b17, Grand Canyon at "Screen" with `close_gaps = 1`: 59.1
frames/s, game speed 99% (2026-12-20), so s.9 removed the slowdown. The
sky's line is now broken into dashes, one per row of the sky's polygons:
the lower part of each row's gap is closed, the top part (dark, fading
downwards) is not. The gap is wider at the top of each row than the 0.6
target pixels by which each side moves (1.2 together).

`BEN10_NATIVE_CLOSE_GAPS_PX` (0.1 to 3, a line in `ben10_poe.ini`) sets
how far the outlines move, to find what closes it; outlines grow by the
same amount, so the smallest that works is wanted. Close Gaps stays off
by default for the first release.

## 11. 1.0 target pixel closes it

With `BEN10_NATIVE_CLOSE_GAPS_PX = 1.0` the sky's line in Grand Canyon is
gone at "Screen" and the level ran at 57.0 frames/s, game speed 99%
(the maintainer, 2026-12-20). 1.0 is now the default distance. Still to
see: the sea in Oil Derrick, and whether outlines look thicker anywhere.
