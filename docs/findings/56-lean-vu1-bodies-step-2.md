# 56. Lean VU1 block bodies (step 2): exact, but no faster

Step 2 of the lean VU1 translation (findings/54 s.4, findings/55): the
translator now gives the loop blocks a second body, run from host locals,
with the same results as the exact body. It works (identical checksums on
every capture), but measured no faster: the exact model's per-instruction
checks, not the per-pair machinery, are where the time goes. The lean
bodies are therefore off by default (`BEN10_VU1_LEAN=1` turns them on).

## 1. What was built

`src/vu/vu1_lean.h` (`NativeLean`) and the translator's `emitLean`. For a
block that loops back to its own start (27 of the game's 447 blocks, among
them the four hot vertex loops), when every body pair is in the supported
set (findings/55 s.1) and the translator can show that no body pair waits
for an earlier one (every in-flight result a pair reads, the FDIV unit
included, is due by its issue cycle), the generated block gets, after its
entry check:

- an entry test: lean bodies on; no stop request; no PATH1 step inside the
  body's cycles; no EFU result or delayed store queued; sticky Z/S already
  set; and, for each pair that reads something written before the block
  (or uses the FDIV unit), the exact body's own masked ready cycle at most
  the entry cycle plus its index;
- the body pairs on locals: VF/VI/ACC/I loaded once, each upper word
  computed before the lower word and written after it (both read the
  registers as they were before the pair), stores kept in a list, loads
  from a stored qword setting `guard`;
- every FMAC result through the same arithmetic and the same fast-path test
  as `fmacFlagsFast` (with `applyFmacDest`'s second tries folded in); a DEST
  lane outside the fast path sets `guard`;
- flag results only where read: each FMAND/FMEQ/FMOR and FCAND/FCEQ/FCOR/
  FCGET sees the latest body result due by its cycle (known at build time)
  or, if none, the queue from before the block read without changing it;
  Q reads likewise see the latest FDIV result due;
- at the end, with `guard` clear, the commit: registers back, stores in
  order, the flag queue applied up to the end cycle, the latest due MAC and
  clip results applied, the ones still in flight queued with their exact
  cycles, the FDIV result committed or left pending, the cycle count, the
  pipeline event cycles, the VI branch backup. With `guard` set nothing has
  been changed and the exact body runs. Then the block's own code after the
  body (the ready cycles of the last writes, the branch pair) runs as
  before.

Counters (`NativeCoverage::leanBlocks/leanRejected/leanGuard`) are printed
by `ben10_vu1_replay` and in the game's VU coverage line.
`BEN10_VU1_LEAN_TRACE=1` prints which pairs gave up.

## 2. Checks

`ben10_vu1_replay --sum` with `BEN10_VU1_LEAN=1`: the same checksums as the
reference interpreter on the level (40 workloads) and fight (120) VU1
captures and the VU0 captures. On the fight captures the lean bodies ran
7,303 times per pass, were not entered 2 times and gave up 428 times
(5.9%): the OPMSUB of the loops' back-face test when the cross product
cancels (the exact model takes its slow path there too: result much
smaller than the product, or an exact zero from nonzero operands).

A first version zeroed every kept store at entry (`rep stos`), a quarter of
the body's time; only `valid` is initialised now.

## 3. Measurement

`perf` samples in the four hot blocks, `--reps 300` of the fight captures,
two interleaved runs each, same binary:

| Bodies | Samples |
|---|---|
| exact (`BEN10_VU1_LEAN` unset) | 8,306 |
| lean, exact checks | 8,701 (+5%) |
| lean, experiment: no fast-path tests and no operand normalisation (wrong results, timing only) | 5,285 (-36% from exact) |

In the lean body the FMAC helper was 41% of the samples and operand
normalisation 13%. The exact body spends the same share on the same tests
(findings/55 s.2 measured `fmacFlagsFast` at 35% and normalisation at 17%
of `b14F8`); what the lean body removes (per-pair ready checks, the cycle
step, flag queue appends, memory round trips) was smaller than what it
adds (register pressure: 30 VF locals spill).

So the plan's estimate (findings/54 s.3) does not hold while every FMAC
result is checked for the PS2's float edge cases: those tests are the
cost, and they are needed per instruction for exact results. Without
them the same lean structure is 1.6 times faster in these blocks, which
is what a mode that gives up exactness would gain.

## 4. Open

- Cheaper exact tests (fewer operations for the range and product checks,
  one test for a whole body when its operands are known to be in a safe
  range) could make the exact lean body worth it; not tried.
- An optional non-exact VU math mode would use the
  lean bodies without the tests. It changes results in edge cases
  (overflow, denormals, double rounding of products), so it would be a
  setting, off by default. Done: findings/57.
