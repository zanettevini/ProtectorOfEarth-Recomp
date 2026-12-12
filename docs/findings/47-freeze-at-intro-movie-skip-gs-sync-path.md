# 47. A freeze when skipping the intro movies: the sceGsSyncPath crawl

## 1. What was seen

On Windows, pressing Cross to skip the intro movies froze the game at the
start of `D3.BIK` (the third intro movie, after `CN.BIK` was skipped). The
hang watch (findings/46 s.3) wrote:

    [hang] no game frame for 8 s; heap break 0x01FAF000 limit 0x01FF0000 (260 KB free); sbrk refusals 0

and two RAM copies, 10 s apart. The log before it: `CN.BIK` stopped and its
Bink sound module unloaded (module id 1), the module loaded again for
`D3.BIK` (id 2), then nothing from the game within about 1.5 s.

The heap was fine (260 KB free, nothing refused): not the Area 51 problem
of findings/45.

## 2. What the two RAM copies show

Compared with each other (`tools/analyzer/ram_diff.py`):

- the VBlank counter the game's handler keeps (0x0026854C) advanced by 7
  in 10 s of host time: the PS2's clock was crawling, not stopped;
- the Bink player's file position advanced by about 20 KB, and the SIF
  command packets in EE RAM show the Bink sound module's half-buffer
  refills arriving: the movie's sound was still being fed, slowly;
- the spu2 log line said the host waited for audio about 2.4 million frames
  in 30 s: the audio output starved, which is what a crawling PS2 clock
  looks like from the audio side.

The main thread's stack (frames read from the copy, each return address
checked against a call site): `0x00100260` -> `FUN_00133030` ->
`FUN_00143660` (returns at 0x00143894) -> `FUN_0014FB70` (returns at
0x0014FC64) -> `FUN_001BF478`.

`FUN_001BF478` is libgraph's `sceGsSyncPath(mode, timeout)` (its own
messages name it, findings/09), here with mode 0: it spins until DMA
channel 1, DMA channel 2, VIF1, VU1 and the GIF are idle, one after the
other, each loop giving up after 0x1000000 turns.

## 3. Why it crawls

The generated code charges 32 EE cycles per loop turn at a checkpoint, and
each checkpoint also steps the interpreted IOP. What ends the wait (an
async VIF1 transfer delivered, a VU1 program done) happens at an EE-time
point, so the PS2's clock moves in 32-cycle steps, each paying the
checkpoint's fixed cost. It is the same pattern as the frame wait
(findings/20 s.8, `draw_wait.cpp`) and the Bink wait (findings/25 s.4).
With a movie starting (a new IOP module loading, its thread and alarm, the
disc reads) the IOP's share of each step is larger, and on the user's
Windows machine the game thread ran 7 VBlanks in 10 s.

## 4. Is the Bink movie player the cause?

Not directly. The game thread was not in the Bink player's code or waiting
for the Bink sound module: it was in libgraph's GS wait, and the module's
refills kept arriving. The movie is where it happens because a movie start
is a moment when the game resets its graphics state (the call through
`FUN_0014FB70`) while the IOP has the most to do. The Bink sound module is
still interpreted (KNOWN_ISSUES T1), which makes each IOP step dearer; a
native one (findings/48) removes that cost.

## 5. The fix: `src/overrides/gs_sync_path.cpp`

The five loop heads of `sceGsSyncPath` (0x001BF4B0, 0x001BF4F0, 0x001BF540,
0x001BF570, 0x001BF5B0) are replaced by native loops that read the same
registers the same way (through the runtime's memory accessors, which also
complete an async VIF1 transfer), but count 1024 EE cycles per turn
(`BEN10_GS_SYNC_STEP`) and advance the turn counter by step / 32, so a
loop still gives up after the same PS2 time. A busy bit clears at the same
EE-time point as before, reached with 32 times fewer checkpoints. A wait of
100 ms of host time or more is logged:
`[gs-sync] sceGsSyncPath waited N ms ... for <path>`.

## 6. Tested

- Linux (debug build, plain settings): the five intro movies play, the
  title screen is reached; no `[gs-sync] ... waited` line, no `[hang]`.
- The freeze was not reproduced on Linux before the fix either (skipping
  movies every 2 s, every 0.6 s, and 0.3 s after `D3.BIK` starts), so
  this is the fix the analysis points to, not yet confirmed on Windows.
  If it happens again, the `[gs-sync]` line says which path the game was
  waiting for.

## 7. Later

findings/48 s.4-5 found a freeze of the same look (PS2 clock crawling at a
movie) caused by native libpad functions that did not return to `$ra`; the
pad is read while movies are skipped, so it is a likely cause here too. The
`sceGsSyncPath` change stays: it removes the crawl of that wait either way.
