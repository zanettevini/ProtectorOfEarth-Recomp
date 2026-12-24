# 70. Oil Derrick after findings/68: the game thread is the limit, and VU0 calls cost more than their maths

The maintainer played the Oil Derrick fight on Windows with ffcbb7e
(findings/67 and 68 in) and the profiler on: a log, the two profiles and
the map of that build. Compared with the 0.1.0 session of 2026-12-20 in
the same fight.

## 1. What findings/67-68 gave

| | 0.1.0 | ffcbb7e |
|---|---|---|
| VIF1 worker not waiting (its share in the fight) | about 65% | about 26% |
| lean bodies per 10 s | about 40 million | about 75 million |
| translated VU1 calls per 10 s | 69-149 million | 26-66 million |
| VBlanks per second when 60 fps was given up | 31-47 | 38-52 |
| seconds at 55 fps or more | 2 of 138 | 13 of 145 |
| average | 30.9 | 33.8 |

The first row is at about 30 fps in both. The worker now needs roughly
8 ms per frame, so it would fit in a 60 fps frame (16.7 ms). Lean bodies
are refused about 300,000 times in 75 million.

## 2. Why the fight still runs at 30 most of the time

The game thread is 50% busy at 30 fps: about 16 ms per frame, all of a
60 fps frame. When 60 is tried it falls short, and after a failure the
switch waits up to 30 s before the next try (findings/61).

Its busy time (windows 3-15):

| What | Share of busy |
|---|---|
| VU0 microprogram calls (about 9.4 million in 10 s, some 31,000 a frame) | 36.5% |
| of which the two programs' own maths (b0038, b0140) | 11% |
| the scheduler's events and checkpoints | about 10% |
| the hottest game function (it makes most of the VU0 calls), own code | 5.5% |

So two thirds of a VU0 call is around the maths: clearing the VU model's
queues at every start (7% in `memcpy` from `execute` alone), scanning them
at the end, and copying the registers in and out.

## 3. The change

- A program that ended normally leaves every queue empty (`m_quiet`). The
  next start on VU0 only sets the few fields a program could still see
  (`Core::restartScheduler`) instead of clearing the tables. The cycle
  count goes forward by the longest latency, so results of the last
  program count as ready, as after a clear. A program stopped by the cycle
  limit, a reset, and VU1 still get the full clear.
- The end of a program looks at the queues' bit masks instead of scanning
  every entry, and when only marks are left it goes to the last one's
  cycle at once.
- The registers are read from the EE context without zeroing the state
  first.

The rest of the runtime's own work on this thread (patch 0121):

- The scheduler's event passes, the interrupt dispatch and the kernel
  snapshots keep their buffers instead of allocating new ones (4% of the
  thread was `operator new`).
- The EE timers were advanced at every checkpoint (32 EE cycles) with two
  divisions each (3%). Now the cycle of the first compare match or wrap is
  known, and until then the cycles are only added up.
- The address translation and bounds check of the memory accessors are
  small enough to be inlined; their rare paths are functions apart.

## 4. Checks

- `tools/vu1_replay/vu0_cases.py` (new) makes VU0 workloads from the game's
  ELF and random registers: 900 of them, against PS2Recomp's interpreter
  without fast VU math and against the code before with and without it: the
  same registers, memory and cycles. `--direct` (now with a full reset on
  the unit's side) runs them one after another on one unit, as the game
  does, light restart against full clear: 0 of 2,700 runs differ, with fast
  math and without.
- VU1: the 30 captures and the 1,000 cases of findings/68 are unchanged.
- The first set of cases also had VU1's programs: 144 of 900 differ between
  translated code and interpreter on the VU0 unit (its 4 KB of memory),
  before this change too. The same programs on the VU1 unit, 900 random
  starts: 0 differ. The game does not run them on VU0.
- Patch 0121, old against new code: 9 random seeds, each with 8 million
  timer steps and about 5.5 million accessor calls (not the I/O registers),
  and 200 random runs of the scheduler on a simulated clock: the same
  output. A checkpoint's timer step went
  from 170 to 12 instructions, and the scheduler runs allocate about 82% less
  (they are heavier on events than the game).
- ctest with both changes: 131 of 131.

Instructions per VU0 call (callgrind, the two calls the game makes, without
the code lookup that the game has cached): 2,636 before, 1,606 now (-39%),
of them about 770 in the programs.

Not checked: the game, Windows.

## 5. Next

Measure on Windows. If the game thread still does not hold 60 here: the
register copies (whole register file in and out per call, while a program
reads and writes a part of it), then the 60/30 switch's 30 s wait, which
is long now that a frame is close to fitting.
