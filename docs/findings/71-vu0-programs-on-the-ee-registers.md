# 71. VU0 programs straight on the EE's registers

Follows findings/70: some 31,000 VU0 calls a frame in the Oil Derrick
fight, a third of the game thread's busy time.

## 1. Where they come from

One loop of the game's skinning (0x15F488-0x15F520, `FUN_0015f198`) makes
nearly all of them: two short programs in turn, at 0x38 and 0x140 of VU0's
code memory, for each pair of vertices. Both are a straight line of 31
pairs that only uses registers and loads from VU0 memory, then the E bit.
Between two calls the EE moves a few registers.

Each call still copied the whole register file into the VU model and back,
started the model, wrote its ready marks and closed its pipelines: 1,606
instructions, of them about 770 in the program's lean body, and a good part
of those for the model's bookkeeping.

## 2. The change

`tools/vu1_translate` writes such a program once more, as one function
between the EE's registers (`generated/vu1/vu0_programs.cpp`,
`src/vu/vu0_programs.h`): the pairs of the lean body's fast copy, word for
word, with the registers they use read from the `R5900Context` and the ones
they write put back there. The flags are those of the last FMAC. The caller
(`runOnContext` in vu_core_runner.cpp) sets what the end of a program
leaves: PC, R, the second clip register, VPU_STAT.

A program qualifies when it is a straight line up to the E bit, both last
pairs are empty, and the body has no store, FDIV or CLIP and reads no flag,
Q or TOP from before. Four do: the two above, the first of them entered one
pair later, and one of VU1's that VU0 never holds.

It runs with fast VU math, and only when the sticky Z and S bits of the
status flag are set, as the lean bodies need (findings/56); otherwise the
model runs the program as before. The program is looked up once for each
upload of VU0 code. `BEN10_VU0_PROGRAMS=0` turns it off.

The rounding scope of a VU run moved to `vu/core/vu_rounding.h`, unchanged.

These calls do not reach the VU model, so the log's VU0 numbers
(`[vu-native]`) no longer count them; the line now ends with their own
count ("programs on the EE's registers"). A `[VU0 reserved]` report no
longer lists them among the latest programs either.

## 3. Checks

- `ben10_vu1_replay --vu0 --native --direct` now compares every byte of
  the EE context (and VU0's memory) with the path through the unit and the
  model, starting from other values in the fields the end of a program
  sets. 6,000 random cases, 803 of them on the new path: 0 differ. The two
  programs at the game's own start addresses, 2,300 runs: 0 differ.
- The comparison does see errors: without the VPU_STAT line, or with a wrong
  end PC, every run on the new path differs.
- The game's way of looking a program up (kept until VU0 code is written
  again) with a real `PS2Memory`: found, found again, not used after one
  word was changed by a store, used again once it was put back.
- An independent review of the change found no state in which the two paths
  differ.
- The VU1 captures are unchanged, with fast math and without.
- ctest with findings/72 and 73 in: 136 of 136 (131 and five new ones of
  findings/73).

Instructions per call (callgrind, without the code lookup that the game has
cached): about 460. Before 1,606; before findings/70 2,636.

Not checked: the game, Windows.

## 4. Next

The loop itself, now that the calls are cheap: its own code was 5.5% of the
thread's busy time and its loads and stores go through the memory accessors.
