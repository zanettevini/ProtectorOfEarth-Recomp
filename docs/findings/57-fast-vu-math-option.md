# 57. The fast VU math option: lean VU1 bodies without the FMAC checks

The lean VU1 bodies of findings/56 were exact but no faster: the
per-instruction checks for the PS2's float edge cases cost what the lean
structure saved. This finding adds the option that drops those checks,
off by default at first (AGENTS.md s.6: the original's behaviour unless
the player chooses); **on by default since 2026-12-19** (s.5, decision D22).

## 1. What was built

- `BEN10_VU_FAST_MATH=1` (`fast_vu_math = 1` in `ben10_poe.ini`, "Fast VU
  Math" in the PC Settings screen's Graphics section; read once, so a
  change takes effect at the next start). It turns the lean bodies on
  (`NativeLean::enabled()`), and `NativeLean::fastMath()` chooses their
  fast copy.
- The translator (`tools/vu1_translate`) now writes each lean body twice:
  `fmac<..., kFast = true>` and `kFast = false`, chosen once per block
  entry. The exact copy is the body of findings/56, unchanged.
- `NativeLean::fmac` with `kFast` (`src/vu/vu1_lean.h`):
  - the operands are used as they are (no `normalizeOperands4`);
  - no fast-path tests, so an FMAC word never makes the body give up
    (other guards, FDIV for example, stay);
  - the result is put in the PS2's range with the same function that
    normalises operands (`norm`: exponent 255 becomes the largest finite
    value with its sign, exponent 0 the signed zero);
  - the MAC flags (zero, sign) and the status entry come from that result.
    The overflow and underflow flags are not produced.

Where it can differ from the exact model: the last bits of a product or
sum in the cases the exact model takes its slow path for (cancellation,
double rounding of a product), an infinity, NaN or denormal operand loaded
from VU memory (it is used as the host's IEEE value), and the O/U flags. No
microprogram was seen reading O/U (findings/54 s.2: status flags are never
read).

## 2. Checks

`ben10_vu1_replay --sum` with `BEN10_VU_FAST_MATH=1`:

| Captures | Workloads | Differing checksums |
|---|---|---|
| level (`vu1_captures`) | 40 | 0 |
| fights (`vu1_captures_fight`) | 120 | 0 |
| VU0 (`vu0_captures --vu0`) | all | 0 (VU0 has no lean bodies; since findings/61 s.7 it has, still 0) |

The fight checksums are also equal to the reference interpreter's
(`--sum` without `--native`). On the fight captures the lean bodies ran
7,731 times per pass and never gave up (the exact copy gives up 428 times,
the cancelling OPMSUB of findings/56 s.2): the inputs of these captures
reach no case where the two models disagree.

A first version kept the operand normalisation; it gave the same
checksums and a smaller gain, so the final version drops it.

The game (Linux, Debug build, llvmpipe) started with the option and ran to
the memory card question; a level was not played with it.

## 3. Measurement

This machine is a virtual machine with noisy timings and no hardware
counters, so the comparison uses instruction counts (`valgrind
--tool=callgrind`, `--native --reps 3` of the fight captures), which do
not depend on the machine's load:

| | The four hot loop blocks (inclusive) |
|---|---|
| exact | 54.6 M instructions |
| fast | 39.9 M instructions (-27%) |

The VU1 work as a whole (the replay's capture loading left out) went from
about 1,141 M to 1,021 M instructions (-10%). Timed runs (`--reps 300`,
seven interleaved runs each) agreed in direction: median 1.19 s exact,
1.02 s fast, with the replay's own set-up (`resolveFor`, about a quarter
of its time, not part of the game) included.

So on the fight workloads the option removes about a tenth of the VU1
work; in the game the VIF1 worker (B28) spends most of its time in VU1
microprograms (findings/52), so effect-heavy scenes should gain a little
under that. Not measured in the game.

## 4. Open

- A measurement in the game on Windows (`BEN10_FPS_LOG=1`, the same fight
  with the option on and off).
- The exact lean body: cheaper exact tests (findings/56 s.4) would give
  part of this gain without the option.
- Lean bodies for more blocks than the 27 self-loop ones.

## 5. On by default (2026-12-19)

The maintainer chose to have the option on for every player (decision
D22), after the VU0 programs got the same fast path (findings/61 s.7) and
the replays kept giving the same checksums with it. The default is now on
when `BEN10_VU_FAST_MATH` is unset or empty; `0` (`fast_vu_math = 0` in
`ben10_poe.ini`, or "Fast VU Math: Off" in PC Settings) gives the exact
model. `NativeLean::fastMath()` reads it, `live_settings.cpp` has "1" as
the menu's default, and the settings files the game and the launcher write
show `# fast_vu_math = 0` as the way back to the exact math. Still not
measured in the game (s.4).
