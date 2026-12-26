# 77. A log line for every hitch, saying where its time went

The question: a level's summary (findings/61) says "slowest second 53
frames/s", and `BEN10_FPS_LOG` says "longest 165 ms". Neither says why. The
sampling profiler could, but a player does not run it, and a single long
frame is lost in its 10 s windows. Can the log name the cause by itself?

## 1. What the logs show

Seven logs of the port on Windows with `BEN10_FPS_LOG` (2026-12-20 to 24)
have about 1480 seconds inside levels. In 20 of those seconds the longest
frame was past the limits of s.3, from 0 to 5 a level. Most levels run at a
steady 60 or 30 apart from them, so a line for each is short enough to be
always on.

Two things in the logs only hint at a cause: the native renderer's "game
waited N times" and the VIF1 worker's "the EE waited for the worker N times,
0.0 ms on average", both totals over 10 s.

## 2. What it writes

    [hitch] CANYON 0:35: a frame took 123 ms: 98 ms waiting for the renderer (shader compile 88 ms), 12 ms disc read, 13 ms other work

- The time counts from the level's first line, as the summary's does.
- The parts add up to the frame. The causes come first, the longest first.
- In brackets: what the renderer's thread did, at most as long as the wait.
- `other work`: the game thread was running in code that has no timer (the
  game itself, above all). `blocked in the system`: it neither ran nor
  waited in a place that is timed; the file system, a driver, a lock without
  a timer, or a PC with no core free. `other`: the CPU time was not
  available, so the two cannot be told apart.
- `waiting for the next VBlank`: the game thread had nothing to do. If this
  is the largest part, the game itself waited for something, such as a file
  the IOP side reads in PS2 time.
- `; meanwhile on other threads: ...`: timed work of 5 ms or more that the
  game did not wait for.
- At most 20 lines a level; the 20th says that the next ones are only
  counted. The summary ends with `, 5 hitches (longest 123 ms)` when there
  were any.

`BEN10_HITCH_LOG=0` turns it off.

## 3. What counts as a hitch

`src/diagnostics/hitch_rule.h`, without the game or a clock, with unit
tests. A frame is the time between two ends of a frame's VIF1 DMA
(`FUN_0012E670` with bit 0x08 of the game state's flags, findings/15 s.12).
It is a hitch when it is longer than all of:

- 45 ms, just under three VBlanks (50.05 ms). At 50 the rounding of a
  VBlank's edge would decide whether three VBlanks count;
- 1.75 times the frame time the game aims at: its flip interval, state
  +0x18 and +0x1C (findings/35 s.3). At 30 fps that is 58 ms, so three
  VBlanks do not count there and four do. The larger interval of this frame
  and the last one is used, for the switch between 60 and 30;
- 1.75 times the recent frames (a running average that one long frame moves
  by at most a sixteenth). On a PC that needs 100 ms for every frame, about
  ten lines come at the start and then none: that is slowness, which the
  summary shows.

Not looked at: the title screen, the map, the extras and the attract demo; a
level until the game sets up its mode (`FUN_0012E808`, findings/35 s.3),
with the frame that call is in; frames with a movie playing (0x0021E058 is
1, findings/36 s.3); two seconds after a PC Settings change; anything over a
minute (the PC slept).

That `FUN_0012E808` comes after the level's files are opened is from the
same logs and older ones: the 60 fps option's "base flip interval 2 -> 1"
line, printed at the first logic tick after it, follows the "starts" line of
every level (three levels of one log lack it: that version stopped printing
it after a few times). If it should not come, the level counts from 20 s
after its start.

## 4. Where the times come from

| Part | Measured in |
|---|---|
| waiting for the renderer | `native::onVBlank`'s wait for a free place in the queue; paraLLEl-GS's queue and memory reads |
| waiting for the GS front end | `GsFrontEndThread::sync` (`pgs_mirror.cpp`) |
| waiting for the VIF1 worker | `PS2Memory::syncVif1`, patch 0124 |
| memory card file | the `sceMc*` functions that use the host's files, patch 0124 |
| disc read | the IOP side's reads (`readHostFile`, patch 0124) and the EE's own (`cdarb_native.cpp`) |
| shader compile | the first draw with a pipeline (`native_renderer.cpp`, findings/75) |
| waiting for the GPU | the renderer's change to its next frame (`next_frame_context`) |
| waiting for the next VBlank | the scheduler's counter of patch 0116 |
| work or blocked | the thread's CPU time |

- `hitch_log::Scope` (`src/diagnostics/hitch_log.h`) is the timer: one line
  in the code to be named. It finds out itself whether it runs on the game
  thread. Nested ones count no time twice.
- PS2Recomp's runtime cannot include the port's headers, so patch 0124 adds
  `ps2_stall::Timer`, which reports to the same counters. A counter for the
  VIF1 wait existed (the `[vif1-async]` line), but it is private and starts
  again every 600 transfers.
- When times overlap all the same, each part gets at most what the parts
  before it left of the frame, so the sum stays the frame.
- CPU time on Windows: `GetThreadTimes` moves in steps of up to 15.6 ms, too
  coarse for a frame of 50 ms. `QueryThreadCycleTime` has no such steps, but
  Windows does not say how long a cycle is, so its cycles are divided by
  the time stamp counter's over the same frame and only the ratio is used.

## 5. The wrong turns

An excused frame was first "a frame that began before the excuse". Run
through Wine, a frame that began on the same clock tick as the excuse still
got its line; it is "before or at" now.

The new file moved the unity batches (32 files each), and two older files
with a registration on the same line number fell into one: the build would
have failed. The names no longer come from the line number (patch 0125).

## 6. Checks

- `tests/runtime/test_hitch_rule.cpp`, 18 tests: which frames count, the
  wording, 20000 random frames whose parts add up exactly, nested timers,
  time of other threads. All pass, compiled on their own (GCC, address and
  undefined-behaviour sanitizers).
- `hitch_log.cpp` and `level_log.cpp` compiled into a small test program
  that stands in for the runtime (not in the repository) and plays frames
  with known waits: each line gave the waits as they were made, to 1-2 ms;
  map, loading, set-up, movie and excused frames gave none; the 21st hitch
  and later ones were only in the summary. On Linux, and as a Windows
  program (MinGW) under Wine. Wine has no `QueryThreadCycleTime`, so there
  the line said `other`.
- Cost in that program, on Linux: about 0.26 microseconds a frame and 0.05
  a timer.
- The launcher's log reader finds the same levels and no problems in a log
  with these lines, and its anonymiser leaves them as they are. Nothing else
  in `launcher/` or `tools/` reads the summary line.
- The changed files compile (syntax only) with clang on Linux and MinGW for
  Windows. All patches apply in order on a clean checkout of the pinned
  PS2Recomp.
- With findings/75-77 together: ctest 185 of 185; the port's own unity
  batches and libraries compile and link on Linux (without the recompiled
  game code).

## 7. Not checked

- A hitch in the game: the first session on Windows (findings/75 s.7) had
  no frame over the limit in a level (longest 35 ms by the `[fps]` lines),
  and got no line. So what the lines say for a real one is not known, nor
  is it known that `FUN_0012E808`'s replacement is reached.
- The CPU time on real Windows (work or blocked), also on a processor with
  two kinds of cores.
- A level restarted or a checkpoint loaded: if the game loads files before
  it calls `FUN_0012E808` again, those frames would get lines.
- The window minimised: the presenter then stops drawing, and nothing the
  game thread waits for was found to depend on it, but it was not tried.

## 8. Still open

- A picture that comes late without the game's frame being long is not
  seen: the renderer may be up to three VBlanks behind before the game waits
  for it.
- The CPU GS has no timer: the game's wait for its threads shows as
  `blocked in the system`.
