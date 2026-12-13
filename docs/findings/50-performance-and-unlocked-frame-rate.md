# 50. Performance: where the time goes, a scheduler fast path, and what an unlocked frame rate needs

## 1. What was asked

The maintainer asked for an investigation of what can still make the game
run faster, with a goal: the game should soon accept an unlocked frame
rate (above 60 frames a second).

## 2. How the frame rate works today

From findings/35 (s.3, s.4):

- The runtime's scheduler raises the PS2's VBlank 60 times a second of EE
  time (`EeScheduler.cpp`: `kVBlankPeriod` 16,667 us, `kVBlankPeriodCycles`
  the same in EE cycles), paced to the host clock; a late VBlank is not
  paid back.
- The game flips its buffers only in its VBlank handler, every "flip
  interval" VBlanks (frame state 0x00268540: +0x18 base, +0x1C in use), and
  moves its logic by a time step (game object + 0x68) of interval / 60 s.
  The levels use 2 VBlanks (30 fps), the menus 1.
- `BEN10_60FPS` sets the levels' base to 1 and the step to 1/60 s; two
  places that counted updates instead of time were fixed (script waits,
  the ground distance of a rising object; findings/35 s.12, s.14). The
  port falls back to 30 when VBlanks come late (s.16).

So the game can never show more frames than VBlanks, and VBlanks are fixed
at 60 a second: an unlocked rate needs the VBlank rate to change.

## 3. What limits the frame rate (data so far)

Windows, the maintainer's desktop (findings/35 s.8, s.10, s.13, s.16):

- At 60 fps in fights the game thread took 8-15 ms a frame and the VIF1
  worker (VU1 programs, the GS front end) 6-13 ms; the game waited for the
  worker in about half the frames before decoupled completion (patch 0098).
- After patches 0098-0103: 60 everywhere except short stretches at 50-57
  with both threads about 80% busy.
- In widescreen at 3x with 2x2 super-sampling the native renderer was the
  limit: about 8,000 draws and up to 60 render passes a VBlank, the game
  waiting for room in the renderer's queue on 60% of the VBlanks.
- Game-thread profile (s.10): the game's drawing function `FUN_00143d58`
  16.6% inclusive, VU0 14%, the kick's chain copy (`startVif1Job`) about
  10% (patch 0103 since), the IOP about 8% (all IOP modules are native
  since findings/48: what remains is the native modules' timed callbacks),
  `advanceEeTimers` 3.6% (patch 0099 since). `processDueDeadlines` 39%
  inclusive in the dip windows was read then as the wait for the next
  VBlank's host time.

## 4. New: the scheduler's per-dispatch cost

Linux, debug build (generated code at -O0, the runtime at -O2), first
level, standing, native renderer: `perf record --call-graph dwarf` on the
game thread for 12 s (617 samples):

| inclusive | where |
|---|---|
| 47% | `EeScheduler::processPendingEvents` |
| 18% | of it: `processDueDeadlines` (event mutex, `steady_clock::now`) |
| 21% | of it: mutex lock and unlock (three pairs per call) |
| 9% | of it: constructing and destroying a `std::deque` per call |
| 20% | `PS2Runtime::dispatchGuestBranch` (jumps the generated code leaves to the loop) |
| 11% | `entry_00193bac` (the strat scripts' interpreter, findings/42) |
| 8% | `FUN_00143d58` (the game's drawing function) |

The run loop calls `processPendingEvents` before every dispatch, that is
every time guest code comes back to the loop. The strat interpreter comes
back often (an object's update continues from the loop, findings/35 s.14),
so the loop's fixed cost, not the game's code, was half the thread. That
cost does not depend on the GPU or the build's optimisation level: three
mutex pairs, a host clock read and an allocation per dispatch.

Patch 0110 adds a fast path: when no event is posted, no EE timer
interrupt is pending and the next deadline's cycle has not come, nothing
can be due (deadlines are only looked at once their cycle has come), and
the call returns after `applyPendingPreemption`. Measured after it (same
route, same machine): see s.8.

On the maintainer's PC the share will differ (Windows' locks and
`QueryPerformanceCounter`, an -O2 build of the generated code), but the
same calls are made at the same rate. The Windows profile's 39% of
`processDueDeadlines` in the dips (s.3) may partly have been this cost.

## 5. What else can be made faster

Ranked by what they are likely to give at 60 fps and above, with what each
costs. "Measure" means a Windows profile (`BEN10_PROFILE`,
`tools/perf/win_profile.py`) before and after.

1. **Scheduler fast path** (patch 0110, done). Measure the game thread on
   Windows in fights.
2. **Fewer trips through the run loop.** `dispatchGuestBranch` was 20% of
   the game thread: jumps to an address the generated function does not
   contain go back to the loop (the strat interpreter's opcode handlers,
   jump tables). Two ways: let `dispatchGuestBranch` call the target
   directly when it is a known function and no checkpoint is due (it
   returns to the loop now); or replace the strat interpreter's main loop
   (`FUN_00193b00`, 256 opcode handlers) with a native one that calls the
   handlers directly (large, but the interpreter runs every object's
   script every tick).
3. **The GS front end off the VIF1 worker.** The worker runs the VU1
   programs and also parses their GIF output and records it (the GS front
   end was about 16% of the worker, findings/35 s.13). A queue of
   XGKICK packets to a GS front-end thread would let the worker do only
   VU1 work, the part that cannot be split. Cost: the GS frontend's state
   then lives on another thread; reads of GS state (CSR, readbacks) must
   wait for it, as they wait for the worker now.
4. **VU0 on the game thread** (14% in fights): the COP2 macro instructions
   the generated code calls one by one could be inlined by the recompiler,
   as the VU1 translation does for microprograms (findings/21).
5. **Per-checkpoint accounting** (`accountCycles`: the EE timers and the
   IOP's batch check at every back edge of a loop, every 32 EE cycles):
   compute the next timer interrupt's cycle once and compare, instead of
   advancing four timers each time.
6. **The native renderer at high resolution** (GPU-bound in widescreen at
   3x with 2x2 super-sampling): fewer render passes (60 a VBlank in
   fights: passes split at every target change), MSAA instead of
   super-sampling for anti-aliasing (a quarter of the shaded samples at
   2x2), and present the newest picture without waiting (mailbox).
7. **Generated code quality** (PS2Recomp): every branch writes `ctx->pc`,
   `in_delay_slot` and `branch_pc`; every memory access checks for special
   addresses (`isSpecialAddress` was 5% at -O0). Large changes in the
   recompiler; measure on the -O2 build first.

## 6. An unlocked frame rate: what it needs

"Unlocked" in this game means more VBlanks a second, since the game shows
at most one frame per VBlank. Two levels of it:

- **A fixed higher rate** (90, 120, 144, 165 Hz, or the monitor's refresh
  read from SDL): the VBlank period becomes 1/rate, the levels' time step
  1/rate. This is the 60 fps option generalised.
- **Truly variable** (each frame as soon as it is ready, with VRR on the
  monitor): the VBlank comes when the frame is done and the time step of
  each tick is the time it took. Everything in the first level is needed
  first, plus a game that tolerates a varying step.

Steps, in order:

1. **Runtime (PS2Recomp patch)**: the VBlank period settable while the game
   runs (an atomic used where the next VBlank is scheduled, in EE cycles and
   host time). The EE clock stays 294.912 MHz, so EE timers, the IOP and the
   sound (made in IOP time) keep their speed.
2. **The game's clocks**: the virtual function at 0x00205C88 turns the
   VBlank counter into milliseconds (x100/6 in NTSC): at another rate it
   must be the counter x 1000 / rate. Other counters of VBlanks: to be
   found (the frame state's +0x0C readers).
3. **The game's logic per tick**: generalise `frame_rate_60.cpp` from 2:1
   to N:1. The time step 1/rate; script waits stretched by rate/30 (undo
   the decrement on rate/30 - 1 of each rate/30 updates); the ground rule
   for rising objects: the 0.3 distance scaled by 30/rate; the port's
   fall-back thresholds scaled to the rate (it already halves: the game's
   own rule doubles the interval). Then look for more logic that counts
   updates: the jump, combos, enemy timers, animation blends, camera
   smoothing, particle lifetimes; compare at 30 and at the new rate in the
   same scenes (the Linux machine can do this in slow motion with the
   fall-back off, as for 60: findings/35 s.8).
4. **Movies and cutscenes**: the Bink player paces itself by COP0 Count
   (EE time, findings/25) and flips at the base interval: check that a
   movie keeps its speed when VBlanks are faster.
5. **Presentation**: the window's presenter with mailbox or immediate
   present when the rate is above the monitor's, and VRR.
6. **Performance**: at 120 Hz each frame has 8.3 ms. The game thread
   (8-15 ms a frame in fights at 60 before s.4) and the VIF1 worker (6-13
   ms) must both get under it: items 1-5 of s.5, measured on Windows. The
   native renderer at 1x draws far below that; at 3x with super-sampling
   the GPU needs item 6.

Interpolating extra frames between the game's own (drawing 120 from 60)
is not practical: the port sees triangles, not objects with positions it
could move between two frames.

## 7. Tested

- Patch 0110: ctest 123/123; boot to the first level, widescreen, 60 FPS and
  Second Player on and off, the CPU GS and back (findings/49 s.6) on the
  patched build.
- The measurements of s.4 and s.8 on the Linux test machine only.

## 8. After patch 0110

The same route and measurement on the patched build (586 samples):
`processPendingEvents` 0.7% inclusive (47% before); no mutex, host clock
or deque left among the hot entries. The game thread's time is now the
game's own work: its code called through `dispatchGuestBranch` (62%
inclusive), the frame wait (`draw_wait`, 11%), the drawing function
(6%). Among single functions: the VU0 microprograms' translated blocks
(`b0140_17` 4.4%, `b0038_6` 3.6%), `ben10::vu::Core::resetScheduler`
(5.6%) and `VU1Interpreter::resetScheduler` (3.6%), memmove (3.8%),
`advanceEeTimers` (2.2%), the address checks of the -O0 generated code.

The frame rate on this machine did not change (13.3 VBlanks a second at
60 fps in the first level before and after): here the limit is Mesa's
lavapipe, which draws on the same two CPU cores (66% of all the
process's samples were its threads). The gain shows as game-thread time,
which on the maintainer's PC is one of the two limits at 60 fps and
above.

Two more items for s.5 from this profile:

- **VU0 calls reset the VU scheduler** each time (`resetScheduler`, 9% of
  the game thread together): a VU0 microprogram started from the EE
  (VCALLMS) clears the VU model's pipeline state first; keeping it when
  the previous program ended cleanly would save most of it.
- `advanceEeTimers` is still 2% (s.5 item 5).
