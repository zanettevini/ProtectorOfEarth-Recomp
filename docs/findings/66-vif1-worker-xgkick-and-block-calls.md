# 66. The VIF1 worker in the Oil Derrick fight: XGKICK's tail in one go, and the cost of block calls

Follows findings/65 s.2. The maintainer profiled the Oil Derrick boss
fight (level 44) again on 2026-12-20 with build 0d29874 (game thread and
VIF1 worker, 10 s windows, the `ben10_poe.map` of the same build), then
ran it once more with the frame-rate log on for the VU counters.

## 1. The profile

The level: 2 min 30 s, 30.9 frames/s on average, game speed 99%, 60 fps
fell back to 30 for 140 s. In the attempts at 60 the log shows the EE
waiting for the VIF1 worker about 50 times per 10 s, 10 ms each.

VIF1 worker, windows 2-15 (84,290 samples, about a third of them idle):

| What | Share of all samples |
|---|---|
| waiting for work | 35% |
| translated VU1 blocks (b3650 12%, b0E98 8.8%, b14F8 7.7%, b39E8 2.9%, the rest about 10%) | about 42% |
| `progressXgkick` (inclusive) | 7.5% |
| `flushPipelines` (inclusive; mostly the XGKICK left at a program's end) | 6.1% |
| `xgkickEvent` from the run loop (inclusive) | 3.4% |
| GIF packets (`submitGifPacket`, `GifArbiter::drain`, the GS queue's `push`) | about 3% |
| `processVIF1Data` and the UNPACK loops | about 5% |

Game thread: 57% waiting at 30 fps; VU0 microprograms 18% of its
samples. The chain copy at the kick (findings/65 s.2) is gone from it
(patch 0120); `operator new` is now mostly the scheduler's event vector
(1.7%).

## 2. The rest of an XGKICK in one go

When a VU1 program ends with an XGKICK still running, `flushPipelines`
stepped the cycles one by one and moved a qword every second cycle. No VU
instruction runs any more then, so nothing writes VU memory before the
transfer ends: `Core::drainXgkickAtOnce` reads the rest of the packet at
once (whole tags, `memcpy`, wrapping at the end of VU memory as before),
sets the cycle to that of the last qword (the first at
`max(m_cycle + 1, m_xgkickNextCycle)`, then two apart) and submits the
packet. When the step by step code would report a bad tag or an
overflowing packet, it changes nothing and the old loop runs.

Checked: the two copied into a test program and run on 18,812 random
packets (1-4 tags of every format, VU memory of 4 and 16 KB, transfers
wrapping around it, started mid-packet, flushes starting at or after the
next step's cycle): the same packet bytes, the same final cycle, the same
reports. The library compiled on Linux. Not run in the game here (no game
files in this environment).

Expected: most of `flushPipelines`' 6%; the XGKICK steps while a program
still runs (3.4%) stay, since stores can change the bytes still to send.

## 3. The lean bodies do enter; the cost is the number of block calls

The frame-rate log's `[vu-native]` line in the fight, per 10 s:

| VU1 translated calls | lean bodies | not entered | given up |
|---|---|---|---|
| 136,055,856 | 39,835,265 | 7,764 | 0 |
| 167,760,449 | 34,120,876 | 0 | 0 |
| 114,945,990 | 39,670,334 | 6,540 | 0 |

The lean bodies are almost never refused (an XGKICK in flight blocks them
in `canEnter`, but that is rare), so they are not the problem. The worker
makes 11-17 million block calls a second, 3-4 million of them lean
bodies, at about two thirds of one core: of the order of 200 cycles per
call. A loop body that runs as a lean body is still one call per pass:
the entry checks, loading the VF and VI registers it uses, writing back
what it changed, the commit, the block's exact tail (the branch pair) and
the return to the run loop that looks up the next block.

What would cut that: keep looping inside the lean body while the loop
branches back to itself, with the registers in locals, writing them back
and committing once at the exit (the per-pass guards and flags as now).
That is a translator change (tools/vu1_translate), to be checked with
`ben10_vu1_replay --sum` against the reference on the level and fight
captures before it is used, so it is not for the first release.

## 4. Captures from the game itself (for the next step)

The lean loop change has to be checked with `ben10_vu1_replay --sum`
against the reference on captures of the fight. The gdb script of
tools/vu1_replay needs Linux; the game now saves the same files itself
with `BEN10_VU1_CAPTURE=<folder>` (`vu_core_runner.cpp`, before each VU1
resume): every 257th resume (`BEN10_VU1_CAPTURE_EVERY`), the code and data
memories and the registers with the resume's TOP/ITOP, in a ring of 240,
so the folder keeps the last 240 when the game closes.

## 5. Where a hot block's time goes (replay, before the change)

The first captures from the game (30 VU1 workloads from the end of an Oil
Derrick fight, `BEN10_VU1_CAPTURE`): `ben10_vu1_replay --sum` gives the
same checksums with the reference interpreter and with the translated
code (lean bodies on, 811 lean bodies run). Optimised build
(RelWithDebInfo), `--native --reps 300` with fast VU math: 87.6 M VU
cycles/s (the reference interpreter: 11.7 M).

callgrind with per-instruction costs on block `b14F8_194` (34 body
pairs), each instruction's cost given to the generated line it came from
(`addr2line -i`): the lean body 84%, the block's tail (the ready cycles,
the branch pair and the delay slot pair through the exact step, the
checks before `goto again`) 15%, the entry checks 1%; the functions it
calls add about 6% more. Inside the lean body most of the cost is the
FMAC code itself (the fast mode's result clamping and flags, lane
blends), then the per-pass loads and stores of the registers, the store
commits and the ready-cycle updates.

So keeping the loop inside the lean body (s.3) can save at most the tail
and the per-pass loads, stores and checks: of the order of a third of a
hot block's time, about 15% of the VIF1 worker in the fight. The
arithmetic stays.
