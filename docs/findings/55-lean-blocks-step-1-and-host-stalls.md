# 55. Lean blocks, step 1, and two host stalls in the hot VU1 blocks

Step 1 of the lean VU1 translation (findings/54 s.4): the translator now
reports which blocks a lean translation could run. Profiling the four hot
blocks for that work found two host-side stalls in the exact model's
translated code; both are fixed here, with the same checksums.

## 1. The lean-block analysis (step 1)

`ben10_vu1_translate` writes `lean_report.txt` next to the generated code
(`generated/vu1/`, not versioned) and prints a summary. A block is
counted as lean when every body pair (all pairs but the last, which ends
the block through the ordinary step, and the delay slot) is in the set
the lean code will support: every upper FMAC-pipeline instruction; for
the lower word NOP, LQ/SQ/LQI/SQI, ILW/ISW, the integer ALU, MOVE, MR32,
MTIR, MFIR, DIV/SQRT/RSQRT/WAITQ, the MAC and clip flag reads, or the I
bit. For each it gives the static schedule (the cycle of every body pair
from the first one, from the hazards between body pairs and the FDIV
unit, assuming no stall at entry) and counts of FMAC instructions,
loads, stores, flag reads and FDIV instructions.

On the game's ELF: 312 of 447 blocks (2,734 body pairs). The others have
XTOP/XITOP (82 blocks), XGKICK (47) or FCSET (6) in a body pair. The four
hot loops (`b14F8`, `b0E98`, `b3650`, `b39E8`) are all lean, and in all
four every body pair issues one cycle after the previous one: once a
block is entered without a stall, its whole timing is fixed at build
time. They have 17-32 body pairs, 9-24 FMAC instructions, 4-6 stores,
1-3 flag reads and one DIV each.

## 2. Two host stalls

A `perf` profile of `ben10_vu1_replay user/vu1_captures_fight --native`
annotated per instruction showed single instructions with far more
samples than the rest of their block:

| Block | Share of the block's samples | What |
|---|---|---|
| `b3650` | 27% | the instruction after a multiply |
| `b14F8` | 15% | the instruction after a multiply (MUL.xyz) |
| `b0E98` | 8% + 5% | a 16-byte load after smaller stores (OPMULA) |
| `b39E8` | 7% | a 16-byte load after 8-byte stores (MAX) |

**Microcode assists.** The host computes all four lanes of an FMAC
instruction and keeps only the DEST lanes. The lanes outside DEST often
hold integers (FTOI results, ADC bits moved in with MOVE.w), which are
denormal floats; a multiply with a denormal input takes a microcode
assist on many x86 CPUs (with no denormals-are-zero mode). In translated
code the operands the translator knows to be normalised were copied as
they were (findings/21 s.32), garbage lanes included; the others were
normalised in all four lanes, and a denormal outside DEST failed the
normalisation's fast check every time.

Now an instruction known at build time whose lanes are independent (the
FMAC arithmetic words, FTOI; not MAX/MINI, ITOF, ABS or CLIP, which read
their operands raw) keeps only its DEST lanes in its operand copies and
clears the others, and the fast check looks at the DEST lanes only
(`normalizeOperandLanes4`, `copyLanes4`, `upperOperandLanes`).
OPMULA/OPMSUB keep x, y and z (they combine them) and w for a w in DEST.
FT's broadcast lane, Q and I are read on their own, as before. Nothing
read from the cleared lanes is used: `applyDest`, the flag fast path and
the per-lane flag code all take DEST lanes only.

**Store-forwarding stalls.** A result built in pieces (scalar or 8-byte
stores) and then read as 16 bytes cannot be forwarded from the store
buffer: the load waits until the stores are written. OPMULA/OPMSUB wrote
x, y and z one by one and the flag code read the four lanes at once; now
they are computed four lanes at a time with shuffles (`crossOperands`).
MAX/MINI compared lane by lane through a function call; now four lanes
at a time (`vuRawMinMax4`, the same sign-magnitude order). `applyDest`
writes the register with one 16-byte store (the other lanes kept), so
the next instruction's 16-byte read of it is forwarded.

## 3. Checks and measurement

`ben10_vu1_replay --sum` gives the same checksums as the reference
interpreter on the level and fight workloads and on VU0, translated
(`--native`) and with the Core interpreter (`--core`). The new helpers
were also checked against the old code on millions of random and edge
values (zeros, denormals, infinities, NaN patterns, negative pairs):
identical bits.

The replay spends most of its time outside the VU code (the translated
code lookup at each workload's start, the GS), so the hot blocks were
measured by their `perf` samples (20 kHz, 100 repetitions of the fight
workloads), four interleaved runs of each build:

| Build | Samples in the four hot blocks (mean) |
|---|---|
| before | 3,622 |
| operand lanes, OPMULA/OPMSUB, MAX/MINI | 2,992 (-17%) |
| and `applyDest` with one store | 2,950 (-19%) |

The whole replay is about 5% faster. In the game the four blocks were
about 45% of the VIF1 worker in effect-heavy scenes (findings/54 s.1), so
this should take roughly 8% off the worker there; the Windows run
measures it. The gain depends on the CPU (how costly its assists and
failed store forwarding are).

## 4. Next

Step 2 (findings/54 s.4): lean code for the FMAC, integer and load
instructions. The analysis above gives what it needs: the four loops
have no internal stalls, so their per-pair hazard checks and cycle steps
can go once the entry check passes.
