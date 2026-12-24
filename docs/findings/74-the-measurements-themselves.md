# 74. Oil Derrick after findings/71-73: the picture's copy back and the VU1 capture were holding it

The maintainer played the Oil Derrick fight on Windows with 1606b00
(findings/70-73 in) and the profiler on. The average was 31.5 frames a
second, 33.4 with ffcbb7e: no better, though both threads now have less to
do. Two leftovers on that PC explain it, and neither is the code measured.

## 1. What the log and the profiles show

| | ffcbb7e | 1606b00 |
|---|---|---|
| game thread busy at 30 fps (`[60fps]` lines) | about 50% | 22-32% |
| calls on the EE's registers (findings/71) | - | about 9.3 million in 10 s |
| VBlanks per second when 60 fps was given up | 38-52 | 37-50 |

About 9 ms of work a frame on the game thread fits in a 60 fps frame. At 60
it was still "100% busy", because the `[60fps]` line counts every wait
except the one for the next VBlank as work. In the 10-second windows with a
try at 60, the profile puts the game thread in

- `native::onVBlank`, waiting for the native renderer to take a frame
  (up to 12.8% of a window), and
- `PS2Memory::syncVif1`, waiting for the VIF1 worker (up to 10.4%).

Without a try at 60 both are near 0.

## 2. The VU1 capture was still on

`BEN10_VU1_CAPTURE` had stayed in that PC's `ben10_poe.ini` since the
captures of findings/67. Every 257th resume writes three files, on the VIF1
worker. Windows 3-14 of the worker's profile:

| What | Share of the thread |
|---|---|
| waiting for work | 53% |
| the VU1 programs, unpacks and packets | about 26% |
| the capture's files | 20.7% |

So the capture was 44% of the worker's busy time. Without it the worker
needs about 9 ms a frame. The log line of the capture now says that it is
not for a speed measurement.

The setting was on in the ffcbb7e session too. Its "about 26%" (findings/70
s.1) matches the worker's work here without the capture's files, whose
samples end in system calls like the waits do; that profile was not read
again.

## 3. The picture was copied back to the CPU

Every log of that PC since 2026-12-19 says `presentation: copied back to
the CPU (the last run stopped while trying ...)`, while the runs of
2026-12-18 drew straight from the GPU and passed the trial. The marker file of
findings/37 s.6 was left on 2026-12-19 and stayed: nothing removed it
except 300 pictures shown by the shared path, which the marker itself kept
from starting. A window closed in the first seconds was enough to leave it.

The copy back is 8 MB a picture at 1920x1080, with the renderer waiting for
the GPU each time. It had already been the limit once (findings/35 s.16,
60 VBlanks a second after findings/37).

Changed (`src/gs/native/presentation_trial.h`):

- a normal close of the window removes the marker;
- the marker counts the runs in a row that stopped while trying; the copy
  back takes over after two, not one;
- a marker from before this change counts as one, so the shared path is
  tried once more on every PC that has one.

## 4. The two threads nobody sampled

The profiler followed the game thread and the VIF1 worker only. It now
follows the GS front end and the native renderer too, each into its own
file: this limit was on one of them.

## 5. Checks

- ctest: 141 of 141 (5 new, the marker's rule).
- The changed files compile with clang on Linux.

## 6. The same fight without the two leftovers

The maintainer's next run on the same PC (Radeon RX 6750 XT, Ryzen 7 5700X,
1920x1080, widescreen, profiler on), with 84e61fd and the capture's line
taken out:

| Oil Derrick | 0.1.0 | ffcbb7e | 1606b00 | 84e61fd |
|---|---|---|---|---|
| average frames per second | 30.9 | 33.4 | 31.5 | 59.9 |
| slowest second | 30 | 18 | 18 | 59 |
| fallbacks to 30 fps | 7 | 7 | 7 | 0 |

The log says `presentation: straight from the GPU` and `trial passed`; the
old marker file is gone. In the fight the game never waited for the
renderer. The maintainer had heard no wrong sound and seen no deformed
character in the 1606b00 run (findings/71, 72).

How much of this comes from findings/67-73 and how much from the two
leftovers was not separated: 0.1.0 without them was not run.

Busy share of each thread at 60 fps, middle of the fight (windows 5-12):

| Thread | Busy | Per frame |
|---|---|---|
| native renderer | 63-73% | 11-12 ms |
| VIF1 worker | 47-53% | about 8.5 ms |
| game thread | 41-44% | about 7 ms |
| GS front end | 31-35% | about 5.5 ms |

A frame at 144 fps is 6.9 ms, so the renderer is now the furthest from it.
A third of its busy time is `GraniteRenderer::emit` (the draws' vertices), and
about as much is textures written into and read from the GS memory copy
(`GSCpuBackend::UploadImage`, `GSMem::Write*`, `ReadTexture`).

## 7. Six more levels

A 16-minute session on the same PC and build and a shorter one, profiler on. The 60 fps option
never fell back to 30.

| Level | Time | Average | Slowest second |
|---|---|---|---|
| Challenge 35 | 1:38 | 59.9 | 53 |
| Space Needle | 3:13 | 59.9 | 54 |
| Redwood Forest | 6:07 | 60.0 | 58 |
| Challenge 55 | 1:05 | 60.0 | 58 |
| Canyon | 0:47 | 59.7 | 54 |
| Challenge 36 (a session of its own) | 1:46 | 59.9 | 53 |

The busiest 10 seconds of these levels, in milliseconds a frame: renderer
8.8, game thread 7.2, VIF1 worker 4.4, GS front end 4.2. So outside the
Oil Derrick fight all four are near a 120 fps frame (8.3 ms) already.

What is left are single long frames, ten of 47 to 165 ms in the session,
four of them as a level starts. From the profiles: a graphics pipeline
compiled when a new effect appeared (147 ms), Granite's shader and pipeline
tables being reorganised between two frames (about 115 ms, twice), and
reads of the disc image on the game thread. Three in Space Needle had no
clear cause; in two of those windows the profiler has about 100 samples of
the game thread fewer than of the others, as when a thread sits inside a
system call.

Not played: Mount Rushmore itself (level 32), the slow one of findings/61.
