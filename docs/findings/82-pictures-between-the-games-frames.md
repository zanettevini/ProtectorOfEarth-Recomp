# 82. Pictures between the game's frames: any frame rate without touching the game's speed

Asked for: 120 or 144 fps, and that the game's physics stop depending on the
frame rate, so that an unlocked rate is possible one day.

## 1. Two ways, and why this one

**The logic at 120.** The game's time step is a variable, and at 60 fps the
port already runs it at 1/60 s instead of 1/30. But not everything uses it:
script waits count updates, and leaving the ground was a distance per update
(a third jump in the air, findings/35 s.12, s.14). Each such rule has to be
found by playing and fixed one by one, again for every rate. The game's own
threads would also need twice the time: the VIF1 worker is at 8.6 ms a frame
in the Oil Derrick fight, over the 8.3 ms of 120 fps (findings/80 s.9).

**Pictures in between.** The logic stays at the rate that works and the
renderer draws more pictures than the game makes frames: each one shows
everything part of the way from its place in the last frame to its place in
the new one. The physics cannot change, because nothing of the game does.
Any rate works, also one that is not a multiple of 60, and only the renderer's
thread (2.7 ms) and the GPU have more to do.

The second one, then: "Smooth Motion", `BEN10_SMOOTH_MOTION=<n>|max`, off by
default (decision D23).

Its price: a picture between two frames needs the second one, so everything is
shown one game frame later (16.7 ms at 60), plus some milliseconds to draw and
compare it. And it shows more pictures, not more physics: a button still acts
at the game's next frame.

## 2. What a game frame is

The renderer gets the GS's work cut at VBlanks, anywhere in a frame. But the
game draws its picture at 0x50 and ends with a copy of it into the displayed
buffer (findings/33 s.4). So a game frame ends at the first draw that goes
elsewhere after one or more into the page DISPFB shows. When the VIF1 worker
falls behind, a VBlank has no copy and the next has two; the first then counts
for the VBlank before (`GraniteRenderer::finishFrames`).

Every draw of a frame is kept with what its GS state led to: surfaces,
texture, vertices, key (`ResolvedDraw`, `GameFrame`). It can then be drawn
again without GS memory, uploads or CLUT loads. `draw()` is in two parts for
that: finding those things, and the Vulkan commands (`issue`).

The pictures in between go into **twins**, images of the same size beside the
game's surfaces, so the game's next frame finds its buffers as it left them.

## 3. Where each vertex was (`frame_motion.h`)

The frames are lists of triangles in screen space, with no names. A triangle
is found again by what does not move:

- its draw state, without the addresses (what was uploaded before moves them);
- its texture coordinates. The VU1 programs send S, T and Q divided by the
  distance; S/Q and T/Q are the model's own, multiples of 1/4096, the same in
  every frame. Untextured ones: by colour.

Many look alike: tiles, black outlines with one coordinate, enemies of one
model, particles. So the sure ones come first and guide the rest:

1. looks that are there once in each frame, and pieces of alike triangles that
   are as long in both frames and move as one;
2. their neighbours in the order of drawing, which a mesh keeps;
3. from those, how the picture moves around each place at each depth;
4. what is left, in three rounds, the best fits first; when two fit alike,
   none.

Each point then has one motion, by the vote of its triangles, so neighbours
stay joined. A triangle whose corners would come from two different things goes
its own way: no triangle is ever stretched further than one that turns or
comes closer. What has no match follows its points, its mesh, or the picture
around it; the HUD (no depth test) stays. When under 40% of a frame is found
(a camera cut, another screen) nothing moves and the frame is shown as it is.
Clears and copies of whole buffers never move.

Position, depth, colour and S, T, Q go straight from one place to the other.
S/Q stays exact on the way, so textures do not swim.

It runs on a thread of its own ("Motion"): 9 ms for 88,000 vertices on the
2-core test machine; an average frame of the maintainer's last long session
had some 50,000. The search among alike triangles, the slow part, has a limit
for each frame, and when the thread still falls behind, frames go without motion
until it has caught up.

## 4. When each picture is shown (`smooth_clock.h`, `native_install.cpp`)

- A frame's time is its VBlank's, smoothed (a thread wakes up to 2 ms late).
  The delay beyond one frame follows the slowest of the last frames, 1 to
  25 ms.
- A VBlank's work always goes first; pictures are drawn in the time left. The
  game never waits for them.
- One is drawn only when the window has taken the last, and the window waits
  for it instead of looking 240 times a second (patch 0128). With vertical sync
  the display sets the pace.
- A PC with no time left for any shows the game's own frames after 50 ms, as
  with the option off. Found by testing: the first version showed nothing
  then.
- When the game makes no frame for 4 VBlanks (loading) the VBlank's picture is
  shown, as before.

It also works with the 60 fps option off or fallen back to 30: the way between
two frames is then two VBlanks long.

## 5. How it was tested (Linux, lavapipe)

No game here, so a scene like its frames: depth clear drawn as colour, a
textured ground, two equal boxes, additive particles, a HUD, the copy to 0x173,
the display copy, the background's clear; the camera moves and turns.

- **Against the truth**: the pictures at 1/4, 1/2 and 3/4 of the way, compared
  with the scene drawn at that very moment and at others near it. The nearest
  one was always the right moment. Mean difference 3 of 255 between frames,
  against 45 from one frame to the next.
- **The end of the way** is the game's own picture, byte for byte: 24 of 24
  over 1x, 2.5x, 3x, super-sampling, Close Gaps.
- **Frames cut anywhere**, VBlanks with two copies or none, the option off and
  on, the scale changed: 8 random runs, always the right frame, whole and in
  order. (Before a fix, a frame kept from its middle on came out half empty.)
- **Pace**, the real thread code fed at 60: 120.0 and 144.0 pictures a second
  for those limits, the middle gap 8.34 and 6.94 ms, 98% of them within 2.5 ms
  of that; a display of 144 Hz took 139.9; from a game at 30, 144.0.
- ThreadSanitizer: nothing in the port's code (the first version). ctest: 244 of 244,
  20 of them for this (`test_frame_motion.cpp`). Windows: syntax checked (GCC and Clang, MinGW).
  That missed a build failure with Microsoft's headers: Granite includes
  `<windows.h>` only for them, and it clashes with `ThreadNaming.h`. For files
  that include Granite the check needs `-DSTRICT -include windows.h`, which
  gives the same two errors.

## 6. Not checked

- The second version of the matching (s.7) in the game.
- How it looks in other levels, with two players, in the bosses' effects.
  `BEN10_SMOOTH_SAVE=logs/motion` keeps the worst pair of frames of every two
  seconds (vertices only) to look at here.
- Known to be shown at the new frame's place at once: scrolling textures
  (their coordinates change; they follow what is around them), numbers that
  change on the HUD.
- Particles that all look the same: one in five to seven may start from
  another's place when many are close together.
- Whether the picture repeated for one frame now and then (57 times in 55 s of
  play in the recording, never twice in a row) is the recorder's or ours: the
  log had over 300 pictures a second at the time.

## 7. First session on Windows (2026-12-26, 9f13801)

Radeon RX 6750 XT, Ryzen 7 5700X, 1080p, Close Gaps on, "Unlimited".

| | pictures a second | the game |
|---|---|---|
| Level 35 | 580 to 840 | 60.0 |
| Level 55 (recorded at the same time) | 305 to 340 | 60.0 |
| Menus and map | 910 to 950 | 60 |

The game never waited for the renderer, no frame was cut in a level's play but
at its start, 92 to 99% of the triangles were found. Presentation went straight
from the GPU.

The recording showed what the first version of the matching did wrong, for
one frame at a time: olive and red sheets stretched between robots of one
model, black slivers from outlines and ground decals, scenery torn while the
camera shook. It took, among triangles of the same looks, the nearest one, and
let the first match decide for a shared point.

A scene with a known truth (tiled ground, rocks and outlines that share their
coordinates, five close enemies of one model, particles, a camera that shakes)
gave it numbers. Share of triangles over 3 pixels from the truth, strongest
shake:

| | first version | now |
|---|---|---|
| ground | 63% | 2.0% |
| rocks | 4.6% | 0.1% |
| outlines | 34% | 2.7% |
| enemies | 15% | 0.4% |
| particles | 53% | 19% |
| stretched | 16% | 0.2% |

An independent review of the code found ten more things, all fixed: frames
that could pile up when the matching was slow, a depth below zero for scenery
that just came into view, the twins' memory taken from the game's surfaces,
an image given back while a kept frame knew it, two waits of the window that
could stop waiting, a queue at shutdown, a name `<windows.h>` defines, and in the new matching a
limit that left part of the work out and a step that grew with the square of
the pieces.
