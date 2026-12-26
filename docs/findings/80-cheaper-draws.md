# 80. Cheaper draws: the gap closer, one vertex buffer a frame, fewer passes

The native renderer's thread is the furthest from a 144 fps frame (findings/74
s.6). This is its draw path and the recorder that feeds it. The pictures are
the same, bit for bit.

## 1. What was seen

Five levels at 60 fps on Windows (the PC of findings/74, version 0.1.2,
profile windows 3-12). The renderer's thread was 42% busy, 7 ms a frame:

| Share of the thread's time | What |
|---|---|
| 9.8% | `GraniteRenderer::emit`, its own code |
| 3.1% | `execute`, its own code, with `draw` inlined |
| 2.0% | the driver |
| 1.3% | `memcpy` |
| 0.5% | `allocate_vertex_data` and what it calls |

`emit` looked like a copy of vertices, but the copy is the `memcpy` row. Its
own code was **`GapCloser`**, inlined there: Close Gaps (findings/65) is off
by default and was on in that session. 1.6 ms a frame for about 45,000
vertices. Most of `execute`'s own samples are in a few short loops. By their
shape (the program itself was not at hand) those are the hashes of texture
memory and CLUTs, not the draws.

The renderer also began about 200 passes a VBlank for 400 draws.

## 2. The gap closer

`src/gs/native/gap_closer.h`, out of `native_renderer.cpp`. The rule is that
of findings/65 s.7, and the arithmetic is the same, operation by operation.
What changed:

- **Neighbours.** A strip's triangle has two corners and one edge of the
  triangle before it, and so has a fan's. They are taken from there: one hash
  lookup a triangle instead of three.
- **Edges without a hash.** Each vertex keeps its first four edges to
  vertices with a higher number, found with one comparison of four numbers. The
  middle of a fan has more; those are in a table.
- **Outline edges in one list.** An edge used once is where its triangle put
  it, so the list is already in the order the sums of normals need, and the
  second round of lookups is gone.
- **Four at a time** (SSE): the normals of the outline edges and the moves of
  the vertices.
- **No branch on "seen before?"**, which the processor cannot predict.
- **A smaller vertex table**: 8 bytes a slot, not 16 in three arrays.
- **One copy.** The new positions go into the GPU's memory together with the
  rest of the vertex, in order. Before: a copy to ordinary memory, the
  changes there, a second copy.
- **Once a draw.** A draw with a two-pass alpha test ran it twice.

SSE rather than AVX2: this library is built for SSE4.2 on every system
(`CMakeLists.txt`), and most of the time is in the lookups, which wider
registers do not help.

A wrong turn: with one set of meshes measured over and over the first version
looked only 40% slower, because the processor learns the branches. The
numbers below use 2,400 different meshes.

## 3. One vertex buffer a frame

Granite's `allocate_vertex_data` hands out blocks of 4 KB, about 110
vertices. A larger draw got a Vulkan buffer of its own, made for it and given
back every frame. Now `execute` fills one buffer from the start to the end and
a draw is a range of it (`firstVertex`). There are three, one per frame
context, used again when Granite has waited for that context. A frame that does
not fit falls back to the old way for the rest of its draws; the next buffer
is made larger.

## 4. Fewer passes

`beginPass` compared the colour and the depth buffer. A draw that neither
tests nor writes depth (2D and effects with ZTST ALWAYS and ZMSK) asks for no
depth buffer, so it ended the 3D's pass, and the next 3D draw ended that one.
Such a draw now goes into the open pass with the test ALWAYS and no write.
Its pipelines were already in `commonPipelines` (findings/75), but for two that
write only alpha, which were added.

That this is where the 200 passes come from is read from the code, not from
the game. Two causes stay, because the draws need them: another colour buffer,
and a texture that is a surface. The log line now says how many passes ended
one for another target and how many for a depth buffer.

Draws that follow each other with the same state but for the number of their
CLUT load (the recorder starts a new one after each load, upload or TEXFLUSH)
no longer set it again and become one draw call. The texture is still looked
up for each, so a changed one ends the run.

Not done: sending the GS's raw vertices and converting them in the shader. The
conversion is on the other thread and cheap now (s.5), the copy is 1.3%, and
the interpolated values would have to stay equal to the last bit on every
driver.

## 5. The recorder

On the GS front end's thread, for each primitive:

- the state is compared with the last one's bytes first; the 200-byte key is
  only made when they differ;
- the vertices are converted where they stay (`vertex_conversion.h`), with
  neighbouring fields moved together, not into an array and then copied;
- the lock is one atomic exchange instead of a `std::mutex` (0.6% of that
  thread's time on Windows was in its calls); a thread that finds it taken
  for long sleeps 50 microseconds at a time.

`GS::buildDrawBatch` still copies the whole state for every primitive, now a
fifth of the front end's instructions. That is PS2Recomp's code; left alone.

## 6. Measured on Linux

Lavapipe, one made-up scene like a level's frame: 403 draws, 17,000
triangles in strips over shared vertices, a tenth of the draws 2D. No game
data. Instructions a frame of the renderer's thread (callgrind):

| | before | after |
|---|---|---|
| `emit`, the gap closer, `memcpy` (Close Gaps on) | 12.2 M | 5.3 M |
| the same (Close Gaps off) | 1.35 M | 1.15 M |
| Granite's own code | 0.91 M | 0.45 M |
| the driver's recording | 0.85 M | 0.38 M |
| passes a frame | 77 | 3 |

The passes are few because of how the scene is made; the game's number is not
known yet.

| Time | before | after |
|---|---|---|
| gap closer and copy, draws of 3-180 triangles, GCC | 22.6 ns a vertex | 12.0 |
| the same, Clang | 17.3 | 10.1 |
| with draws of up to 3,600 triangles, GCC | 28.9 | 15.5 |
| the same, Clang | 20.5 | 15.3 |
| front end and recorder, a primitive, GCC | 145 ns | 105 ns |
| the same, Clang (varies between runs) | 125 ns | 93-121 ns |

## 7. The same pictures

Old and new renderer and recorder, each driven by the same throwaway program:
the recorded frame, every colour and depth surface (all bytes) and the
presented picture were hashed after each frame.

- 52 random scenes of 6 frames, 60-140 draws each: strips, fans, lists,
  sprites; Gouraud and flat, STQ and UV; every alpha test and AFAIL; 16 blend
  equations and random ones; channel masks; depth tests, 16- and 24-bit
  targets, dithering; scissors; mipmaps; textures from surfaces and from
  their own surface; the depth clear drawn as colour; uploads and CLUT loads
  between draws, and textures changed between two draws of the same state. 1x, 1.5x1.25, 2.25x, 3x, 3x2.41, 2x2 super-sampling,
  Close Gaps on and off, 16-bit and full colour. All identical.
- The level-like scene at 1x, 1.5x and 3x2.41, also built with Clang; two
  random scenes with a vertex buffer that is too small. Identical.
- The comparison notices mistakes: ignoring the texture when joining draws,
  or the depth buffer when keeping a pass, made it fail. The first of these
  went unnoticed until the scenes with changed textures were added.
- Recorder: 1.9 million primitives through `GS::processGIFPacket` and 360,000
  random ones, with GCC and Clang: the same frames.
- `tests/runtime/test_gap_closer.cpp` (the first version kept as the answer
  key: 3,000 random draws, and 4,000 with infinities, NaN, denormals and
  zeros of both signs), `test_vertex_conversion.cpp` (200,000 vertices against
  the field by field conversion), `test_pipeline_store.cpp`.
- Vulkan's validation layer: the same messages before and after. ThreadSanitizer
  on the recorder with a thread taking frames: nothing.
- The three files compile with MinGW for Windows.

- The review ran the merged findings/79 and 80: 44 runs of its own (frames
  back to back, buffers that grow and overflow, scale switches, evictions)
  and 91 more random scenes. One scene differed, and there lavapipe is
  wrong: a draw of one visible and two degenerate triangles, called alone,
  drew nothing; joined with the next one it draws. Without degenerate
  triangles all are identical.

## 8. Not checked

- The two changes apart (this one and findings/79) on Windows.
- How many passes and joined draws a level has now (the log line will say).
- Whether a pass with a depth buffer that some draws do not use costs the GPU
  anything. It should not; not measured on a real one.
- Pictures on a GPU: identical is from lavapipe.
- Fog: the renderer does not draw it yet, so the scenes only carry the bit.

## 9. On Windows (2026-12-26, 5b2b258)

Close Gaps on, profiler on, findings/79 in as well. Milliseconds of work a
frame at 60 fps, mean and the worst 10 seconds, Oil Derrick (level 44):

| Thread | mean | worst |
|---|---|---|
| Game | 6.3 | 7.3 |
| VIF1 worker | 7.8 | 8.6 |
| GS front end | 4.9 | 6.0 |
| Renderer | 2.7 (11-12 before) | 3.7 |

59.9 fps over 3:57, no fallback to 30. Levels 55, 35 and 25: 60.0 fps, no
frame over 35 ms, and at most 5.5 (game), 3.5 (VIF1), 2.9 (GS front end) and
1.6 ms (renderer).

So the renderer is no longer the limit. At 120 fps a frame has 8.3 ms: only
the VIF1 worker's worst seconds in Oil Derrick are over it. At 144 (6.9 ms)
the VIF1 worker and the game thread are.

The three long frames of that fight were the controller (findings/81).
