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

Several can look alike (a model drawn twice, particles): first the one after
the previous triangle's match, if it moved like it; else the nearest from where
the previous motion leads. Then one motion for each point, shared by every
triangle with a corner there: neighbours stay joined, and a wall drawn twice
moves as one. A triangle without a match (it faced away a frame ago) follows
the points it shares, else its mesh. When under 40% of a frame is found (a
camera cut, another screen) nothing moves and the frame is shown as it is.
Clears and copies of whole buffers never move.

Position, depth, colour and S, T, Q go straight from one place to the other.
S/Q stays exact on the way, so textures do not swim.

It runs on a thread of its own ("Motion"): 4.5 ms for 88,000 vertices on the
2-core test machine; an average frame of the maintainer's last long session
had some 50,000.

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
- ThreadSanitizer: nothing in the port's code. ctest: 236 of 236, 12 of them new
  (`test_frame_motion.cpp`). Windows: syntax checked (GCC and Clang, MinGW).
  That missed a build failure with Microsoft's headers: Granite includes
  `<windows.h>` only for them, and it clashes with `ThreadNaming.h`. For files
  that include Granite the check needs `-DSTRICT -include windows.h`, which
  gives the same two errors.

## 6. Not checked

- **The game.** How many of its triangles are found, and what is wrong in
  effects, is for the first session: the `[smooth]` line says how many
  pictures, triangles found, moved with a neighbour, not moved.
  `BEN10_SMOOTH_SAVE=logs/motion` keeps the worst pair of frames of every two
  seconds (vertices only) to look at here.
- Pictures straight from the GPU to the window: lavapipe cannot export
  memory, so only the path through the CPU ran. The code is the same but for
  which image is copied.
- Known to be shown at the new frame's place at once: scrolling textures
  (their coordinates change; they follow their neighbours, if any), numbers
  that change on the HUD.
- The GPU's extra work: a whole frame's drawing for each picture.
