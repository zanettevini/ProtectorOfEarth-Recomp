# 61. Slowdowns in busy scenes (Mount Rushmore), the 60/30 fps switch, a log per level, Fast VU Math for VU0

## 1. What was seen

At Mount Rushmore (level 32), with the 60 fps option on, the game slowed
down when many enemies and effects were on screen. The log showed the
port's fallback to 30 fps (findings/35 s.7) three times in a few
minutes, at 49.1, 48.4 and 43.2 VBlanks per second (holds of 4, 8 and
16 s). Each fallback came after about 2 s of slow motion, and each retry
of 60 on a scene still too busy gave about another second of it.

The log itself was hard to read: no sign of which level a line belongs
to, Granite's Vulkan `[INFO]` lines, one `[MC]` line per memory-card
call, and PS2Recomp's `RUNTIME_LOG` lines written to stdout without
line ends, glued to the next message.

## 2. How it was found

The Windows sampling profiler (`BEN10_PROFILE`, `BEN10_PROFILE_THREAD`,
read with `tools/perf/win_profile.py`) ran on the game thread, the VIF1
worker and the GS front end while the same stretch of Mount Rushmore was
played, then the busy windows (40-90 s, 25,884 game-thread samples) were
broken down by caller and callee.

- The VIF1 worker was idle 59% of that time and the GS front end 87%:
  neither the GPU nor the VU1 work was the limit in this scene (unlike
  the effect-heavy fights of B28).
- The game thread was idle about 31% (the scheduler's pacing wait:
  `_Cnd_timedwait` 28.5%), so it was the thread that ran out of time.
- `PS2Runtime::executeVU0Microprogram` took **38.4%** of all its
  samples, inclusive. It is called from `FUN_0015f198` (31.5%),
  `entry_0015f488` (5.4%) and `FUN_00121388` (1.4%). The chain
  `FUN_00133280` → `FUN_0010dd30` → `FUN_001611b8` → `FUN_0015f198`
  runs once per animated object (name TBD; likely skinning or animation
  through VU0 macro calls, VCALLMS), so the cost grows with the number of
  enemies.
- Inside those calls, the translated VU0 blocks themselves (the real
  work) were about 14.5%. About as much again was per-call overhead:
  - `ucrtbase` called from `Core::run`, 6.4%: `std::fegetround` and
    `std::fesetround(FE_TOWARDZERO)` on every run. They are library
    calls, and on Windows they also set the x87 unit.
  - `VU1Interpreter::reset`, 3.3%, and `Core::reset`, 3.2%: PS2Recomp
    reset VU0 before every call, clearing the interpreter's and the VU
    model's state and pipeline tables (memset and memcpy).
  - the pipeline clear in `Core::execute`, 2.1%, and the call's own
    state copies, about 3.4%.
- The rest of the game thread was spread out: the game's own code 11.3%,
  the EE runtime 9.3% (timers, address translation, memory reads), SPU2
  about 1%.

## 3. What it is

- The VU rounding mode: the VU rounds toward zero, so every
  `Core::run` switches the host's rounding mode and puts it back. With
  hundreds of VU0 calls a frame, the library calls cost more than many of
  the microprograms.
- The VU0 reset: `executeVU0Microprogram` called `m_vu0.reset()`, and
  the call then did the same work again. `copyVu0ContextToState` clears
  the whole state and sets every register from the EE's copy, and
  `execute()` clears the pipelines. The only other effect of the reset
  was setting the cycle count back to 0, and after the pipeline clear
  every register is ready at any cycle.

## 4. What was changed

### 4.1 VU0 calls (approved items 1-3)

- `Core::run` (src/vu/core/vu_core.cpp) sets the SSE control register's
  rounding bits (MXCSR bits 13-14) directly on x86-64, and only when
  they are not set already. The port's float math is SSE only there.
  Other hosts keep `std::fesetround`. This also helps every VU1 run on
  the VIF1 worker.
- Patch 0115: no `m_vu0.reset()` before a VU0 call. This removes both
  resets above and one of the two pipeline clears.
- The state copies (`copyVu0ContextToState`, the runner's two copies)
  stay. They are small, and removing them would mean changing the
  runner's interface.

Expected effect: about 13% of the game thread's time in busy scenes
(6.4 + 3.3 + 3.2). That is an estimate from the profile, not a
measurement; the Windows re-run is in s.6.

### 4.2 The 60/30 fps switch (findings/35 s.7)

`src/overrides/frame_pace_rule.h` holds the decision, unit-tested
(`tests/runtime/test_frame_pace_rule.cpp`):

- Windows of 15 VBlanks (a quarter of a second) instead of 30. A
  fallback needs 3 slow windows of the last 4 (under 54 VBlanks/s), about
  0.75 s of slow motion instead of 2 s. A single slow window (a streaming
  hitch) is still not enough.
- Trying 60 again: patch 0116 adds `ps2_pacing::waitedNanoseconds()`,
  the host time the EE thread has waited in the scheduler. At 30 fps the
  game does the same logic (two 1/60 s ticks a frame) and draws half the
  frames, so its work at 60 is at most twice its busy share at 30. After
  at least 2 s at 30, 2 s in a row at 42% busy or less end the hold
  early. Otherwise the hold runs its length (4 s, doubled up to 30 s,
  back to 4 s after 30 s at 60 fps), so a retry on a scene without room
  no longer comes every few seconds.
- The log lines now give the busy share: `[60fps] 47.3 VBlanks per second
  (game thread 96% busy): 30 fps for up to 4 s` and `[60fps] game thread
  35% busy at 30 fps for 2 s: 60 fps again`.

### 4.3 The log

- `src/diagnostics/level_log.cpp`: a section per level. The game prints
  `Opening %s (%s) ...` (format at 0x00248408) through its empty debug
  print `FUN_00205600` each time it opens a level file: the code `NN_MM`
  and the file `NN_MM.pss`. `game_debug_print.cpp` now always replaces
  that function and passes these messages on. It prints the other
  messages only with `BEN10_GAME_PRINT`. A level opens all its areas'
  files at once when it starts, so the area of the moment cannot be told
  this way; only the level number is used:
  - 99_91 is the title screen, 99_04 the map, 99_02 the attract demo;
  - 05 is the extras;
  - the shared files (MM 97-99) and the other 99 files are ignored.

  The names are the real places the levels are set in (11 Canyon,
  12 Mesa Verde, 13 Area 51, 14 Hoover Dam, 21 San Francisco, 22 Redwood
  Forest, 23 Crater Lake, 24 Space Needle, 31 Effigy Mounds, 32 Mount
  Rushmore, 33 Chicago, 34 Chicago Pier, 41 Historic Battlefield,
  43 New Orleans, 44 Oil Derrick, 45 Riverboat, 51 Washington DC,
  52 Cape Canaveral, 54 Vilgax Ship). The challenge levels are
  `CHALLENGE NN`, and 42 is `LEVEL 42` (place TBD).
- Each section ends with a summary when the level changes and at exit:
  - the time in the level;
  - frames drawn per second, on average and in the slowest second;
  - the game's speed (VBlanks/s ÷ 59.94) and the seconds under 95% of it;
  - the seconds and times the 60 fps option held 30.

  The counters are new: `frame_counters.h`, counted in the hang watch's
  VBlank and DMA-end hooks.
- `src/diagnostics/log_sink.cpp`: stdout (PS2Recomp's `RUNTIME_LOG`,
  written to `std::cout` without line ends) goes to stderr one line at a
  time, unbuffered. A message starting with `[` after unfinished text
  starts a new line. `[MC]` lines are dropped unless `BEN10_TRACE_MC` is
  set; `BEN10_RAW_STDOUT=1` turns all of this off.
- `src/host/vulkan_log_filter.h`: Granite's `[INFO]` lines are dropped
  on the renderer and presenter threads unless `BEN10_VULKAN_LOG` is set;
  warnings and errors stay.

## 5. How it was verified

- ctest: 130 of 130, including the 7 new `FramePaceRule` tests.
  Patches 0115-0117 apply in order on a freshly reset submodule.
- Linux (the CPU GS under Xvfb, too slow for full speed on the test
  machine): boot to the title screen and its menus, then a stop.
  - The log had the `[TITLE SCREEN] starts` and `[MAP] starts` sections,
    and each ended with a summary, the last one at the stop (patch 0117).
    An example: `[TITLE SCREEN] summary: 1 min 2 s, 13.2 frames/s on
    average, slowest second 12 frames/s, game speed 22%, under full
    speed 61 s`.
  - The runtime's untagged lines are on their own lines ("ELF file
    loaded ...", "Starting execution ...", "Game thread returned ...").
  - No `[MC]` lines.
  - Exit code 0.
- Not run on Linux: a level at 60 fps (the 60/30 switch's log lines),
  the native renderer's log filter.

## 6. Still open

- Windows: Mount Rushmore again, with the same profile, to measure what
  the VU0 changes saved, and whether the 60/30 switch behaves as above.

## 7. Fast VU Math for the VU0 programs

The two hot VU0 blocks of s.2 (b0038_6 and b0140_17, 31 body pairs each,
about 7% of the game thread each) had no lean body (findings/56, 57), so
the Fast VU Math option did nothing for them. Two reasons:

- lean bodies were made only for loop bodies, and these programs run
  straight through, once per animated object;
- the lean scheme assumed body pairs issue one cycle apart, and both
  blocks have one static stall (pair 28 reads a result one cycle before
  it is due).

The changes (`tools/vu1_translate`):

- Straight-line blocks that VU0 code can run get a lean body when they
  have at least 16 body pairs (`kLeanVu0MinPairs`).
- The lean body follows a static schedule, `T[i]`, the issue cycle of
  each body pair after the entry. A pair issues one cycle after the one
  before it, or later when it reads a lane an earlier body pair has not
  finished writing, or when the FDIV unit is busy. Every cycle the
  generated code used to take from the pair index now comes from `T`:
  - the entry checks;
  - which flag result and which Q value a pair sees;
  - when the flag results and Q are queued after the body;
  - the cycle the block's last pair runs at (`Tend`).
- Result: 49 blocks have a lean body (1,213 body pairs), up from 38 with
  the first change alone. Some loop bodies that were refused for an
  internal wait get one too.

Checks (`ben10_vu1_replay --sum`, against the reference interpreter):

| Captures | Workloads | exact | lean (`BEN10_VU1_LEAN=1`) | fast (`BEN10_VU_FAST_MATH=1`) |
|---|---|---|---|---|
| VU0 (`vu0_captures --vu0`) | 60 | 0 differ | 0 differ | 0 differ |
| level (`vu1_captures`) | 40 | 0 differ | 0 differ | 0 differ |
| fights (`vu1_captures_fight`) | 120 | 0 differ | 0 differ | 0 differ |

On the VU0 captures the lean bodies ran for every workload and never
gave up.

Instruction counts (`callgrind`, VU0 captures, 200 repetitions): b0038_6
went from 16.5 M to 9.2 M instructions, and b0140_17 from 16.5 M to
9.2 M (-44%; about 2,750 to 1,540 instructions a call). Applied to the
s.2 profile, Fast VU Math should take about 6% off the game thread in
busy scenes. That is an estimate, not a measurement: the option stays
off by default.

The replay itself spends most of its time elsewhere: it loads the
captures from disk, and it looks the code up again on every run because
its VU memory has no generation counter. The game resolves VU0 code
only when the code changes.

## 8. `[VU1 reserved lower] pc=0x370 instruction=0xfffffffb`

- **What was seen**: one such line in most sessions since 2026-12-18,
  and, in the session that lost its scenery (B29, before patch 0114),
  many at other addresses (0x19c8, 0x1978, 0x3bb8).
- **When**: always right after the Bink module is loaded in the middle
  of a level. That is a video started during play: the Hoover Dam boss
  fight about 100 s in, and a Mount Rushmore cutscene. It does not happen
  at the boot videos or at a level's intro video.
- **What it is**: the word 0xFFFFFFFB appears nowhere in the game's VU
  code. Every `.vutext` chunk was checked, including the eight that load
  at VU1 0x0 and cover 0x370, and no other section of the ELF has it as
  the lower word of a pair. So at that moment VU1 micro memory held
  something other than the game's program, and a program ran into it.
  The VU model stops a program at a reserved instruction (the
  interpreter's rule). PCSX2 treats an unknown lower opcode as a no-op
  and runs on. So at most one VU1 program's drawing is cut short, in the
  frame the video starts, behind the video.
- **The B29 lines**: those came from DMA chains cut at 4096 tags, whose
  lost microprogram uploads left old code in micro memory (findings/60
  s.5). Patch 0114 fixed that, and the maintainer confirmed on Windows
  that the scenery no longer vanishes.
- **Not reproduced on Linux**: the Hoover Dam video needs about 100 s of
  real fighting, and the CPU GS runs at about a fifth of full speed on
  the test machine.
- **The report now says more**: the line is followed by the unit's
  latest program starts (`start at 0x...` or `resume at 0x...`, with
  their cycles). With `BEN10_VU_RESERVED_DUMP=<folder>`, the micro and
  data memory are written, for the first 4 reports: they show what was
  loaded there, and the program addresses show which program ran into
  it. These files are the game's code and data: never commit them.
- **Open**: what loads the data, Bink (if it uses VU1) or a transfer the
  port runs out of order; a session with the dump answers it. The impact
  is at most one cut-short VU1 program per video.


## 9. XTOP and XITOP in lean bodies

82 translated VU1 blocks had no lean body only because they read TOP or
ITOP (XTOP/XITOP). These instructions are a plain read of a value fixed
for the whole run, written to an integer register like the integer ALU
ops. `NativeLean::top` and `itop` return them (10 bits, as the lower
executor does), and `kLowerXtop`/`kLowerXitop` emit them in lean bodies.
That gives 21 more blocks a lean body; the rest stay out for other
reasons (mostly that they are not loops).

The replay checksums still match the reference everywhere (VU0, level
and fight captures; exact, lean and fast). The new lean bodies are not
hot in the fight captures, though: lean entries went from 7,758 to
7,759. The fights' VU1 time is in one block, b3650_421, which already
had a lean body.

Lean bodies for every long straight-line block, VU1 included, were also
tried. They gave no measurable change on the fight captures (0.04%
fewer instructions) and a larger build, so straight-line lean bodies
stay limited to blocks VU0 code runs. XGKICK in lean bodies (47 blocks)
was not attempted: the hot blocks do not need it.

## 10. VU0 calls straight on the EE context (patch 0118)

Before, each VCALLMS went:

1. from the EE context into the runtime's interpreter state;
2. into the port's VU model (a full copy);
3. through the run;
4. back into the interpreter state (a full copy);
5. back into the context.

Patch 0118 moves the two context conversions into
`runtime/ps2_vu0_state.h` and adds `ps2_vu0::runner()`. The port's
runner (`vu_core_runner.cpp`, installed with the VU0 model) converts
the context straight into the model's state and back, so the two full
copies are gone. `coreOf(runtime.vu0())` returns the runner's model, so
the coverage report (`BEN10_FPS_LOG`) counts its calls.

Checks:

- `ben10_vu1_replay user/vu0_captures --vu0 --native --direct` runs every
  captured call both ways, from EE contexts, one after another, and
  compares the contexts and memories: 0 of 180 differ (3 repetitions),
  exact and fast.
- The check is not blind: starting the direct runner one pair late made
  19 of 60 differ.
- ctest: 130 of 130.
- In the game on Linux (Hoover Dam, Fast VU Math on), about 107,000 VU0
  calls per 10 s went through the runner. The VU0 lean bodies entered
  on 99% of them and never gave up. The skinned characters of the
  in-engine cutscene drew correctly.
