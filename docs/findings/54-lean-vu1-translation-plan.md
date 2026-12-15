# 54. A lean VU1 translation: measurements and plan

The VIF1 worker (VU1 microprograms) is the limit in effect-heavy scenes
(findings/51 s.2, findings/52 s.1), and 144 fps needs VU1 work several
times cheaper (findings/52 s.6). This finding measures where the
translated code's time goes and sets out how a leaner translation keeps
results exact.

## 1. The hot blocks are vertex loops

The four blocks that lead the Windows profiles (`b14F8_194`, `b0E98_148`,
`b3650_421`, `b39E8_434`; 45% of the worker in the effect-heavy stretch)
are also the four hottest blocks of the fight captures
(`user/vu1_captures_fight`, `ben10_vu1_replay --native`). Read with
`tools/analyzer/vu_disasm.py` (described here, not pasted), each is the
body of a software-pipelined loop that handles one vertex per iteration,
19-34 pairs long:

- loads of the vertex (LQ) and stores of the output (SQ, ISW) at fixed
  offsets from one VI pointer, which the loop advances by 3 each
  iteration and compares with an end pointer (IBNE back to the start);
- a 4x4 transform (MULA/MADDA/MADD on ACC), a perspective divide (DIV Q
  issued near the end of one iteration, MULq reading Q in the next), float
  to fixed point conversions (FTOI4/FTOI0/ITOF12/ITOF0);
- culling decided from flags: CLIP and FCAND/FCGET (clip flags), and
  FMAND/FMEQ reading the MAC flags of an earlier FMAC result (the sign of
  an OPMULA/OPMSUB cross product, or a MUL into VF00 kept only for its
  flags), combined with IAND/IOR into the vertex's ADC bit.

So results depend on the VU's timing in three places, all inside these
loops: Q (a MULq before the DIV's 7 cycles are over reads the old Q, as
the loop intends), the MAC flags (an FMAND reads the flags of the FMAC
instruction four cycles back) and the clip flags (CLIP's pipeline).
Status flags are never read: no FSAND, FSEQ, FSOR or FSSET in any VU
program of the ELF (`.vutext`), while FMAND (64), FMEQ (12), FCAND (48),
FCEQ (6), FCOR (1), FCSET (23) and FCGET (65) are.

## 2. Where the time goes

`ben10_vu1_replay user/vu1_captures_fight --native --reps 200` (120
workloads, 58.9 M VU cycles; best of 7 runs on the test machine, whose
timings vary by about 30%):

| Build | Time |
|---|---|
| as it is | 0.84 s |
| experiment: no operand normalisation, no FMAC flags or range checks (wrong results, timing only) | 0.62 s |

A `perf` profile of the replay splits the 0.84 s roughly as: the
translated-code lookup when a workload starts (`resolveFor` and its
`memcmp`, 30%; the replay starts every workload from a fresh code copy,
the game far less often), the GS front end and CPU rasteriser of the
replay (about 8%), the VU code (about 62%: 0.52 s). The experiment takes
0.22 s off that: the exact FMAC model (normalised operands, range checks,
flag entries) is about 40% of the VU work, the per-pair machinery (ready
cycles, the cycle step and its events, PATH1, register traffic) and the
lower instructions the other 60%.

Per VU pair the hot blocks run about 100 host instructions; the
arithmetic of a pair is a handful. A loop iteration (one vertex, ~34
pairs) costs about 3,400 host instructions.

## 3. The plan: lean blocks, exact by construction

A block is translated a second time, as a lean block, when its
instructions are in the supported set (the FMAC and integer instructions
of these loops, loads and stores, DIV/WAITQ, CLIP and the flag reads).
The lean block computes the same results the exact model would, with the
timing worked out at build time:

1. **Static schedule.** Inside a block every stall follows from the
   pairs before it (the translator already computes them,
   findings/21 s.31). The lean block knows the cycle of every pair
   relative to its entry. At entry it reads what came from before the
   block: the ready cycles of the registers the first pairs read, the
   pending FDIV result and when it lands, the last four MAC flag
   entries, the clip flags. If an entry stall is needed or anything is in
   a state the lean block does not model (an EFU result in flight, a
   queued write), it runs the exact block instead.
2. **Registers in host registers.** VF, VI, ACC, Q and I live in locals for
   the whole block and go back to the state at its end.
3. **Flags only where read.** MAC flags are computed for the FMAC results
   an FMAND/FMEQ/FMOR in the block (or the four entries left at its end)
   can see; status flags only as the sticky bits the exact model keeps
   (nothing reads them, s.1, but the state stays exact); clip flags from
   CLIP as the pipeline holds them.
4. **Exact arithmetic with a guard.** Operands and results go through
   plain SSE; every operand that is not a normal number and every result
   outside the exact fast range (findings/21 s.10) sets a bit in one
   accumulator, with no branch. Stores to VU memory and XGKICK are
   buffered (a load reads the buffer first). At the block's end, with the
   accumulator clear, everything is applied: the stores in order, each
   after PATH1 has moved on to that store's cycle, then the registers, the
   flag pipeline and the cycle count. With a bit set, nothing has been
   applied, and the exact block runs from the same entry state: the
   rare lanes go the slow way, as now.
5. **Loops.** A loop block (findings/21 s.37) runs its next iteration as
   a lean block again while the entry conditions hold.

Checked with `ben10_vu1_replay --sum` against the reference interpreter:
the same checksums (registers, flags, cycles, VU memory, GS memory) on
the level, fight and VU0 workloads, block by block as each kind of
instruction is added.

## 4. Steps

1. The translator's lean-block analysis: the supported set, the static
   schedule, which flag results are read, the entry conditions; a
   count of the hot blocks it covers (the four loops first).
2. Lean code for the FMAC, integer and load instructions, without stores
   or XGKICK in the block; checksums.
3. Stores, PATH1 at commit, flags read inside the block; checksums;
   the four loops.
4. FDIV and Q across iterations, clip flags; loops without the run loop.
5. Windows measurement in the same effect-heavy stretch.

The estimate for the four loops is several times fewer host instructions
per vertex; the replay measures each step.

## 5. Progress

Step 1 is done (findings/55 s.1): 312 of 447 blocks are in the supported
set, the four hot loops among them, and none of the four stalls inside its
body. Profiling them for step 2 also found two host stalls in the exact
model's code (denormal assists, failed store forwarding), fixed in
findings/55 s.2.
Step 2 is done (findings/56), for the loop blocks, with stores, flags and
FDIV included (steps 3-4 except PATH1 in flight): exact, but measured no
faster, because the exact FMAC checks, not the per-pair machinery, take
the time. The estimate in s.3 does not hold for an exact translation.
