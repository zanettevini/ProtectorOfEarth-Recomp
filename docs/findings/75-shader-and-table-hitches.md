# 75. Two hitches of the native renderer: a pipeline per fade step, and a table of hundreds of MB

Two sessions on Windows (AMD, amdvlk64.dll) had single frames of 100 to 165
ms in levels that otherwise ran at 60. The game waited for the renderer's
thread in both kinds.

## 1. What was seen

- `[WARN]: Stalled compile (graphics, 081155733239f5a0): ... 146842.100 us`
  about 6 s into a level, and others of 10 to 36 ms.
- Twice in each session, `Device::next_frame_context` spent 100 to 130 of
  the profile's samples in `promote_read_write_caches_to_read_only`, in the
  resize of a `std::vector` (memcpy and memset). First session: windows 3 and
  8; second, another level: windows 3 and 5. The map names the type
  `TimestampInterval`; the linker folds identical functions, so that says
  nothing.

## 2. Which pipelines those were

The hash in the log line comes from Granite's own code, from the shaders and
the state only, so it can be made again on another PC. A throwaway program
gave Granite every state the renderer can set (targets, depth, blend, channel
mask, blend constants 0-255) and compared the hashes with the log's:

| Log | Program | Targets, depth | Blend | FIX |
|---|---|---|---|---|
| `b66479611a822605` (15 and 36 ms, the first picture) | textured | colour | off | - |
| `55af522498604f89` (10 ms) | textured | colour, RGB only | As\*src + dst | - |
| `081155733239f5a0` (147 ms) | textured | colour and depth, GEQUAL, written | FIX\*src + (1-FIX)\*dst | **122** |

The third is the 3D's usual state with an object fading, at one step of its
fade. The renderer gives FIX (ALPHA register) as a Vulkan blend constant, and
Granite writes the constants into the pipeline and its hash. **Every step of
every fade was a new pipeline**: up to 129 (FIX 0-128) for each state that
fades.

## 3. Why the table grew

Granite keeps each program's pipelines in `IntrusiveHashMapHolder`
(util/intrusive_hash_map.hpp): the slot is the low bits of the hash, at most
log2(size) - 1 slots are tried, and the whole table doubles until every entry
fits. Its hash step is `h = h * prime ^ value`: the high bits of a value
never reach the low bits of the hash. FIX / 128 as a float has at least 16
zero bits at the bottom, so all the pipelines of one fade have the same low
16 bits (in the test below every hash ended in `6431`). 16 of them do not fit
in any table of 2^16 slots or fewer.

Granite's class with the hashes of the third state above and FIX 0-128 added
one at a time (Linux, one order of four tried; the others are alike):

| Entries | Slots | Memory | Time of that insertion |
|---|---|---|---|
| 23 | 2^24 | 128 MB | 49 ms |
| 30 | 2^25 | 256 MB | 94 ms |
| 63 | 2^26 | 512 MB | 186 ms |
| 113 | 2^27 | 1 GB | 380 ms |

This is the stall of s.1: a few long ones per session, each when a new fade
level no longer fits, about the same length for the same doubling, whatever
the level. The memory stays taken until the game closes. How many fade levels
the two sessions really had is not in the logs.

A wrong turn: random scenes for comparing pictures (s.5) at first took all
the memory of the test machine with the old code. That was this table.

## 4. What was changed

1. **Blend constants are dynamic state** (`patches/granite/0001`):
   `vkCmdSetBlendConstants` instead of a pipeline per value. This removes
   most of the compilations and the keys that broke the table.
2. **The table mixes the hash** before taking its low bits
   (`patches/granite/0002`), so no other set of similar keys can do it again.
   The 129 pipelines above: 256 to 512 slots (2 to 4 KB).
   CMake applies both to the downloaded Granite, with a stamp, like the
   PS2Recomp patches.
3. **States that draw the same are one pipeline** (`PipelineKey::canonical`
   in `src/gs/native/pipeline_store.h`): the depth compare without a depth
   target, the blend equation with no channel written. The factors are also
   set without blending: left from a draw's first alpha-test pass, they made
   the second one another pipeline.
4. **The known states are compiled ahead**, on a thread of their own, from
   the renderer's creation on: 123 states from the census of findings/33 and
   s.2 (`commonPipelines`), after the ones of earlier runs. The renderer
   never waits for it; a draw that comes first compiles its pipeline as
   before.
5. **`pipeline-cache.bin`** in the working folder keeps the states drawn and
   the driver's `VkPipelineCache`. Written 5 s after the last new state (30 s
   after the first at the latest), under another name and then renamed.
   Checked by length and checksum; the GPU, driver version, cache UUID and
   shaders are in its tag, and with another tag only the states are used. It
   is also written after a start that added something to the driver's cache.
   `BEN10_NATIVE_PIPELINE_CACHE=0` and `BEN10_NATIVE_PIPELINES_AHEAD=0` turn
   5 and 4 off.
   - **Closing the game** (`Renderer::closing`, from the presenter's stop and
     a shutdown hook): the program ends with `std::_Exit`, so nothing is
     destroyed. States not saved yet are written with the driver data the
     file had, without waiting for a compilation in progress.
   - **A driver that crashes on it** (`PipelineTrial`,
     `pipeline-cache.bin.starting`): the run is counted as stopped until the
     first pipelines are made or the game is closed normally. After one
     stopped run the states are compiled again without the driver data, the
     likelier culprit; after two in a row nothing is compiled ahead and no
     driver data is used until the driver or the shaders change; after two
     in all with driver data in use, only that is left out. The file itself
     is never lost to a stopped run.
   - **Two copies of the game started together**: a count less than 15 s old
     is taken for the other copy's. The second one compiles nothing ahead
     and counts nothing. So does a start within 15 s of a crash.
6. **Log lines**: how many pipelines were made ahead and in what time, and
   each one that still took 4 ms or more while drawing, with its state and
   key (`[gs-native] pipeline made while drawing: ...`). Those are the ones
   to add to `commonPipelines`.

**A wrong colour fixed with it.** Granite left the constants out of the hash
when only `ONE_MINUS_CONSTANT` factors read them: (0-Cs)\*FIX+Cs and
(0-Cd)\*FIX+Cd. A second FIX value then drew with the first one's constant.
Neither equation is in the census; whether the game uses them is not known.

## 5. How it was checked

On Linux with Mesa's lavapipe, `native::Renderer` driven by a throwaway
program with made-up frames (no game data): fades, and random states over
both programs, blending, depth and alpha tests, channel masks, the depth
clear drawn as colour, render targets at two addresses. The 3D buffer and the
presented picture were hashed for every frame. Before means the old renderer
with patch 0002 alone: without it the random frames ran out of memory.

| Frames | Result |
|---|---|
| fade, 140 frames, 1x | identical (also to the old code without any patch) |
| random without the two equations above, 10 seeds, 270 frames, 1x and 2.25x | identical |
| random with them, 6 seeds | 5 seeds differ |
| the same and 4 more seeds (2 at 3x), old code with only that hash corrected | identical: that error is the whole difference |

| Fade test | Before | After | After, compiled ahead |
|---|---|---|---|
| compilations over 5 ms while drawing | 130 | 2 | 0 |
| longest frame | 114 ms | 39 ms (the first) | about 3-10 ms, on a busy machine |
| process memory | 1,249 MB | 137 MB | 384 MB (lavapipe's code for 123 pipelines) |

- The 123 states take 1.0 s of one core there.
- States outside the list drawn in one run (17 in one test) are all ready in the next.
- The file: a second run, a changed byte, driver data other than the
  driver's, a folder that does not exist, and each of the two switches.
- Runs that end with `_Exit` 0.3 s after the start, while pipelines are being
  compiled: with `closing()` first, the next start is a normal one and new
  states are in the file (it took 0 to 8 ms); without, one and two stopped
  runs do what s.4 says and the file stays. Two copies started 0.3 s apart.
- Vulkan's validation layer: the same messages before and after (structures
  newer than the layer). ThreadSanitizer: reports only inside lavapipe.
- `tests/runtime/test_pipeline_store.cpp`: the keys, the list, the file (cut
  at every length, every byte changed), when it is written, the count of
  stopped runs.
- The CMake step alone: a fresh download, no change, a changed set, a
  checkout with CRLF line endings, a damaged download, another pinned commit
  over a patched download and back.
- `native_renderer.cpp` and `native_install.cpp` compile with MinGW for
  Windows, and the changed Granite file passes its syntax check.

## 6. Not checked

- MSVC and clang-cl.
- Closing the real window: the hooks were called by the test program.
- Two copies of the game writing the file in the same moment: they share the
  temporary name; the checksum refuses a mixed file, which is then made again.
- Which states levels not played yet use beyond the census: the log lines
  of s.4 will tell.
- paraLLEl-GS uses the same patched Granite; three of its files were
  syntax-checked, it was not run.
- The first picture's pipelines (the first textured draw, the present
  shader) can still come before the thread, at start-up. The window's own
  presenter has another device and is unchanged.

## 7. On Windows

The maintainer's PC of findings/74 (Radeon RX 6750 XT), version 0.1.2
(6509ba3), profiler on: challenges 36, 56, 15, 16 and 46, about 6 minutes in
levels, and the map.

| | before (84e61fd) | 0.1.2 |
|---|---|---|
| frames over 45 ms in levels | 10 in 13 min, 2 more in Challenge 36 | 0 |
| longest frame in a level | 165 ms | 35 ms |
| Challenge 36, longest frame | 165 ms | 35 ms |
| average in levels of a minute or more | 59.7-60.0 | 60.0 |

- The 123 states took 215 ms (the longest 72 ms) beside the start of the
  game. No level compiled a pipeline of 4 ms or more while drawing. The
  first picture still did (18 ms).
- The file has 6 more states and 1,645 KB of driver cache.
- The table's reorganisation, over 100 samples twice a session before, has
  one sample at most in any 10 seconds.
- No `[hitch]` and no `[disc]` line, and no call that held a thread for
  10 ms or more (findings/76, 77). Space Needle, where the disc's long frames
  were seen, was not in this session.

The next start read the file: 131 states in 10 ms (the longest 0.6 ms),
with 1,773 KB of driver cache. One state was still compiled while drawing,
20 ms before the title screen (key 3c359e3). Challenge 55, 56 seconds: 60.0
on average, longest frame 34 ms.
