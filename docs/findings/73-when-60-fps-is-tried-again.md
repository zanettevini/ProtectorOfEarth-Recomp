# 73. When 60 fps is tried again after a fallback

The question: with the VU1 speedup (findings/68) the Oil Derrick fight ran
at 60 for whole stretches, yet 124 of its 145 s were held at 30 fps. Can the
port come back to 60 sooner without more switching (findings/64)?

## 1. What the logs show

The same fight on Windows, 0.1.0 (log A) and ffcbb7e (log B). In every
fallback line the game thread is 100% busy, so the speed gives the cost of a
VBlank at 60 fps: 1000 / (VBlanks per second).

| | log A | log B |
|---|---|---|
| fallbacks | 7 | 7 |
| speed when 60 was given up (VBlanks/s) | 33, 35, 37, 47, 31, 33, 36 | 52, 47, 43, 50, 38, 40, 51 |
| the same in ms per VBlank (16.7 fits) | 21-32 | 19-26 |
| early ends of a hold, and the busy share at 30 fps | 1, at 41% | 1, at 40% |
| that try | failed at 46.5 | failed at 46.5 |

- A failed try cost about a second. After the first failed early end, both
  fights waited for the holds' time only.
- Log B also has a try that ran well for about 11 s, from the end of the 8 s
  hold.
- **A hold outlives its level.** The last 30 s hold of log B went on through
  the map (8 of its 8 s at 30 fps) and the next level, Riverboat (14 of its
  15 s).
- The busy share at 30 fps is logged only when a hold ends early, so between
  two tries the logs do not say how heavy the scene was.

## 2. The simulation

A throwaway program (not in the repository) ran the rule's own header, old
and new, on a load over time. A VBlank takes 16.7 ms or its cost, whichever
is longer; a hold's windows carry a busy share, the first one 100% (it still
has 60 fps work in it); hitches are added where the logs have them.

- **Fitted:** the cost wherever a log shows it (at the tries), and one factor
  between that cost and the busy share at 30 fps (21.5 ms and 41%, the early
  ends of both logs).
- **Assumed:** the cost between two tries (a line plus random variation, 2.5
  ms standard deviation, 5 s time constant, 40 random seeds; 1.5 and 4 ms
  gave the same picture), and that the busy share follows the cost. Section 5
  says what happens when it does not.

Without the random part, the old rule gives 7 fallbacks in each fight.
Log B: at 1.9, 5.3, 26.1, 43.2, 74.6, 105.7 and 138.1 s (the log: 2, 6, 26,
43, 75, 106 and 138 s). Log A: within 2 s of the log's times.

What was tried, on log B with its load 10% lighter:

| Rule | s at 60 | slow s | fallbacks |
|---|---|---|---|
| old | 33.2 | 13.1 | 6.5 |
| longest hold 20 s instead of 30 | 40.2 | 15.1 | 7.6 |
| hold of 12 s at most after a near miss (48 VBlanks/s or more) | 43.5 | 16.9 | 8.5 |
| next hold halved after 10 s good | 35.0 | 14.1 | 7.2 |
| **the share learned from the failed try (s.3)** | **41.5** | **13.8** | **6.5** |

Every rule that shortens the holds buys time at 60 with more failed tries,
and pays most where 60 never fits: with a steady 19 ms load the near-miss
rule falls back 15 times in 3 minutes, the 20 s cap 11 times, the old rule 8.
Those were dropped.

## 3. The change

`src/overrides/frame_pace_rule.h`:

- A try at 60, early or on time, that falls back within 10 s shows by how
  much 60 missed. If the game thread was B busy at 30 fps before it and the
  try reached R VBlanks a second (the average of its slow windows, so one
  hitch does not stand for the whole try), an early end now needs B x R / 60
  or less (40% and 46.5 give 31%), instead of being off until 60 has run 30 s.
- Each further failure can only lower that share; 30 s at 60 put it back to
  42%. The holds' lengths (4, 8, 16, 30 s) did not change.
- B is an average over about the last three windows of the hold, started
  again with the run of windows light enough for an early end. A first
  version averaged the whole hold with a longer memory: its first window
  (near 100% busy) was still a fifth of the average when the hold ended early,
  the learned share came out above the load's own, and the same load ended
  further holds early (33% busy reaching 53 VBlanks/s: 2 early ends in 3
  minutes, 25%: 4, 10%: 8). A review found it. The simulation had missed it:
  it had no busy first window then.

`src/overrides/frame_rate_60.cpp`:

- When the game sets its 30 fps base interval again, which it does when it
  sets up a level (`FUN_0012e808`, findings/35), the rule starts anew: a hold
  does not go on into the next level. The two logs show it once after each of
  the three level starts and at no other time (the line's limit of 4 was not
  reached in either).
- **Not verified:** whether the game also does it on a retry or at a
  checkpoint. A rule younger than 60 s is therefore kept, so restarts during a
  heavy fight cannot add up to switching. The log line ("base flip interval 2
  -> 1") is now printed up to 32 times instead of 4, to show it.
- The fallback line gives the share before the try and the one now needed:
  `[60fps] 46.5 VBlanks per second (game thread 100% busy, 40% at 30 fps
  before): 30 fps for up to 8 s, less after 2 s under 31% busy`. That is the
  pair the simulation had to assume.

## 4. Before and after, simulated

Averages per run; the last column is the worst run. "Slow s": seconds under
95% speed, as in the level summary.

| Load | s at 60, old / new | slow s, old / new | fallbacks, old / new | most in 3 min |
|---|---|---|---|---|
| log A | 8.0 / 8.1 | 9.7 / 9.9 | 7.0 / 7.0 | 7 / 7 |
| log A, 10% lighter | 8.0 / 7.4 | 9.2 / 9.1 | 7.0 / 7.0 | 7 / 7 |
| log A, 20% lighter | 9.5 / 9.6 | 9.1 / 9.2 | 7.1 / 7.0 | 8 / 7 |
| log A, 30% lighter | 10.7 / 16.3 | 9.6 / 9.7 | 7.0 / 7.0 | 7 / 7 |
| log B | 20.7 / 23.2 | 11.4 / 11.8 | 7.0 / 7.0 | 7 / 8 |
| log B, 10% lighter | 33.2 / 41.5 | 13.1 / 13.8 | 6.5 / 6.5 | 7 / 8 |
| log B, 20% lighter | 68.0 / 75.8 | 12.4 / 12.5 | 5.0 / 5.1 | 6 / 7 |
| log B, 30% lighter | 110.9 / 115.1 | 12.6 / 12.5 | 3.3 / 3.3 | 6 / 6 |
| like findings/64 (162 s, 33% busy at 25 ms) | 9.3 / 10.0 | 9.5 / 9.5 | 7.9 / 8.0 | 8 / 8 |
| steady 24 ms, 3 min | 7.4 / 7.4 | 8.5 / 8.5 | 8.0 / 8.0 | 8 / 8 |
| steady 19 ms, 3 min | 7.9 / 7.9 | 8.1 / 8.1 | 8.0 / 8.0 | 8 / 8 |
| steady 16.2 ms, 3 min | 180.0 / 180.0 | 0.0 / 0.0 | 0.0 / 0.0 | 0 / 0 |
| 15 to 22 ms and back every 8 s, 3 min | 15.5 / 13.2 | 8.7 / 8.6 | 8.0 / 8.0 | 8 / 8 |
| the same every 20 s | 66.6 / 46.7 | 9.8 / 8.1 | 8.2 / 7.0 | 10 / 7 |
| the same every 40 s | 58.3 / 84.6 | 9.6 / 8.6 | 7.2 / 6.8 | 8 / 7 |
| the same, 216 periods from 6 to 60 s | 60.7 / 67.1 | 9.5 / 8.7 | 7.5 / 7.1 | 10 / 9 |
| one 400 ms hitch, 3 min | 180.0 / 180.0 | 0.6 / 0.6 | 0.0 / 0.0 | 0 / 0 |
| 20 min around 16 ms | 743.3 / 802.9 | 86.8 / 91.4 | 30.3 / 31.4 | 9 / 9 |
| 20 min around 18 ms | 419.6 / 466.5 | 85.1 / 90.8 | 36.6 / 37.8 | 10 / 10 |
| 20 min around 22 ms | 76.9 / 83.9 | 53.1 / 54.3 | 40.1 / 40.0 | 9 / 9 |

The new level's fresh rule is not in this table. In log B it would have ended
the hold at Riverboat's start, 14 s earlier.

## 5. Limits

- Nothing was run in the game. The gain is modest: the fight as logged stays
  mostly at 30, because its load does not fit; only a lighter load or a
  lighter moment gains.
- A constant load never switches more than before: over busy shares of 5 to 60%,
  30 to 53 VBlanks/s, seven values for the first window and 3 and 10
  minutes (12,144 cases, and 60,720 each with 3, 5 and 10% noise), the new
  rule never had more early ends or more fallbacks than the old one.
- It depends on the game thread's busy share falling when the scene gets
  lighter. With a fixed busy share (the cost all on the VIF1 worker) it gains
  nothing (66 s at 60 of log B 20% lighter, old and new). With a share that
  swings by 40% while the cost stays at 21 ms, it falls back 9.0 times in 3
  minutes instead of 8.2 (10 at worst, against 9).
- A load that alternates every 20 s loses time at 60 (the table), with fewer
  switches: a try that ends in the next heavy phase teaches too low a share.
- The findings/64 row is harsher than the real fight: without any limit the
  model falls back about 47 times where the log had 14.
- The map between levels keeps the last hold: it does not set the 30 fps base
  interval, which is how a new level is seen.

## 6. Checks

`tests/runtime/test_frame_pace_rule.cpp`: the 8 tests from before pass with
their expected values unchanged. 5 new ones: the lowered share after an early
and after an on-time try; one early end only for a load that never fits (33%
and 25% busy at 53 VBlanks/s, and a grid of 10-40% at 40-53 with four first
windows); a hitch in a failed try; the return to 42%. The grid and the hitch
test fail on the first version (s.3). Built alone with GoogleTest: 13 of 13.
`frame_rate_60.cpp` was only checked by the compiler's front end.

## 7. Next

- A Windows log of a busy fight: the pairs in the new fallback line say
  whether the busy share predicts the speed at 60, and so whether 42% itself
  is right.
- The second limit, the VIF1 worker, has no measure the rule can read. The
  runtime sums the EE's waits for the worker (`m_vif1WaitSeconds`) but keeps
  them private and clears them at each log line. A running total of the
  worker's busy time next to `ps2_pacing::waitedNanoseconds()` (patch 0116) is
  a few lines in `vif1WorkerLoop`; the rule would then use the larger of the
  two shares. The GS thread could do the same. Not done: it needs a runtime
  patch.
