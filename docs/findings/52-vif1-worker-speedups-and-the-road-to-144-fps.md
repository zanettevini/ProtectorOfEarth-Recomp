# 52. VIF1 worker speed-ups, and what 144 fps needs

The maintainer's Windows run of 2026-12-13 (about 28 minutes: three
levels after Area 51, native renderer at 3x with 2x2 super-sampling,
60 fps, the GS front end on its own thread of findings/51 s.4, the
sample profiler on the game thread, the VIF1 worker and the renderer
thread) had no crash or freeze. It still dropped frames in effect-heavy
scenes. The goal set with it: the game later runs above 144 fps.

## 1. Where the frames went

The CPU monitor (`cpu-monitor-*.log`, per thread every 10 s):

| Stretch | fps | VIF1 worker | game thread | GSFrontEnd | renderer |
|---|---|---|---|---|---|
| most of the levels | 60 | 300-700 ms/s | 250-600 | 150-330 | 150-300 |
| short fights | 51-58 | 900-980 | 400-550 | 300-350 | 150-210 |
| a six-minute stretch (one level's effect-heavy part) | 33-44 | 950-990 | 260-350 | 300-400 | 300-400 |

The VIF1 worker (VU1 microprograms) is saturated in every stretch under
60 fps; no other thread is. The GS front end's 300-400 ms/s are now off
the worker (findings/51 s.4).

The worker's profile in the six-minute stretch (windows 73-109, 196,000
samples, the map of the same build):

| Share | What |
|---|---|
| 25% | translated block `b14F8_194` (34 pairs; an effect program's loop body) |
| 13% | block `b0E98_148` (findings/51 s.2) |
| 7% | block `b3650_421` |
| 7% | other translated blocks |
| 15% | VU model bookkeeping: XGKICK progress, FMAC flag slow path, pipelines |
| 10% | `GsFrontEndThread::push`: queuing the packets for the GS thread |
| 7.5% | `processVIF1Data` itself, mostly the general UNPACK loop |
| ~15% | idle |

Inside `b14F8_194` the samples spread over the whole body (no single
hot spot): about 900 bytes of x86 per VU pair, the FMAC arithmetic with
the exact model's operand normalisation, flag checks and flag entries,
and the timing model's ready cycles.

The game thread in fights (windows 40-70): 46% waiting for the next
frame, 11% waiting for the VIF1 worker at the VBlank (`syncVif1`), 18%
VU0 microprograms (`executeVU0Microprogram`; resetting the VU state for
every call is 3%), the rest the game's code and the runtime.

## 2. The GS queue's push (10% of the worker)

`push` (findings/51 s.4) grew a `std::vector` per packet with `resize`,
which zero-fills before the copy, and woke the GS thread for nearly every
packet (the thread slept after each batch): a kernel call per XGKICK, and
`notify_all` after every batch even with no one waiting.

Now: a byte buffer that grows without zero-filling (doubling, kept
between batches), a wake-up only when 16 KB are queued or a `sync`
waits, otherwise the GS thread picks the packets up within 1 ms
(`wait_for`), and `notify_all` only when a `sync` waits. The order and
the sync points are unchanged.

## 3. UNPACK without a division per vector (PS2Recomp patch 0112)

The hot instructions of `processVIF1Data` were the general UNPACK loop:
for every vector a division and a modulo by WL, a read of the
destination, a jump table on the format and two copies (an S-16 unpack
in the profile). Only V4-32 with CL == WL had a fast path.

`unpackPlain<VL, VN>` handles every format without a write mask, with
MODE 0 or 3 (no row addition) and CL >= WL: the format is a template
argument, the write position is counted, the destination is read only
for V2/V3 (the fields they do not write stay, as in the general loop).
A fuzz test against the general loop's code for those cases (162,475
random unpacks: every format, counts 1-256, CL/WL up to 255, sign and
zero extension, every start address) found no difference.

## 4. FMAC flags: an exact zero sum on the fast path

`applyFmacSlow` (4.4% of the worker) runs the exact model lane by lane
when a lane's result is outside the plain range (exponent 3-252). For
products a zero result was already on the fast path when an operand is
zero (findings/21 s.23); for ADD/SUB (and their bc, q, i and ACC forms)
every zero result went the slow way, and effects often add a vector to
its negation.

A sum or difference of two normalised operands (the executor normalises
them: no denormals reach it) is zero only when the exact value is zero:
a nonzero difference smaller than FLT_MIN is a multiple of 2^-149 and so
a denormal, never a zero, in any rounding mode (the host does not flush
to zero). Its sign is the exact value's (+0 unless both operands are -0,
the same rule in float and in `calculateFmacExactResult`'s long double
in the same rounding mode). The slow path gives Z and that sign for such
a lane and leaves the result bits as they are, so `fmacFlagsFast` now
takes zero lanes of a plain sum (`zeroSum`, only for words that are
neither a product nor a product-sum).

Checked with `ben10_vu1_replay --sum`: the 40 captured workloads, the
120 captured in a fight and the 60 VU0 workloads give the same checksums
(registers, flags, cycles, VU memory, GS memory) with the translated
code (`--native`), the port's core (`--core`) and the runtime's own
interpreter, which does not have the change.

## 5. Tested

On Linux (lavapipe, 1x, 60 fps), all three changes in one build: boot,
movies, title, New Game, the first level and attacks; pictures as
before, no error in the log. ctest 123/123. The gain on Windows is to be
measured in the same stretches (CPU monitor and the VIF1 worker's
profile).

## 6. What 144 fps needs

At 144 fps every thread has 6.9 ms per frame. Measured at 60 fps in
fights: the VIF1 worker needs 15-16 ms per game frame in the heavy
stretch (it is the limit even at 60), the game thread about 7 ms of
work, the renderer 5-6 ms. Running the game's logic more often also
runs its VU1 programs more often, so the VU1 work per second grows with
the frame rate. In the order of what they give:

1. **A lean VU1 translation for the effect programs.** The translated
   code is exact to the cycle (findings/21): per pair the hazard check,
   the issue and ready cycles, the flag pipeline, the exact-model
   normalisation and flag checks. A VU pair costs about 200 x86
   instructions; the arithmetic itself is a few. Most programs do not
   depend on that timing: the VU stalls on VF/VI hazards, so results do
   not depend on when a value landed; what does depend on timing is
   reading MAC/status/clip flags (they lag 4 cycles), Q and P before
   WAITQ/WAITP, and VU memory written while an XGKICK of it is still
   running. A translator pass can prove, per program, that none of
   these happen, and then emit plain SIMD code for it, checked against
   the exact code with `ben10_vu1_replay` on captures of every program.
   For the hot effect blocks this is likely 5-10x.
2. **VU0 microprogram calls cheaper** (game thread, 18%): no full reset
   of both VU0 states (the runtime's and the port's core) per call, and
   the same lean translation where it applies.
3. **The game thread's run loop** (findings/50 s.5 items 2, 4, 5).
4. **The renderer at high resolution** (findings/50 s.5 item 6): MSAA
   instead of 2x2 super-sampling, fewer render passes.
5. **The unlocked frame rate itself** (findings/50 s.6).
