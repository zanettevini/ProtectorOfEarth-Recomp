# 61. Slowdowns in busy scenes (Mount Rushmore), the 60/30 fps switch, and a log per level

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
- The translated VU0 blocks (14.5%) could get the fast VU math path that
  VU1 has (findings/57), as a second step.
- `[VU1 reserved lower] pc=0x370` in the logs, to look into next.
