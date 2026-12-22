# 68. VU1 loops inside their lean body, and XGKICK packets copied at once

Follows findings/67 s.5 and findings/66 s.3 (11-17 million block calls a
second in the Oil Derrick fight). The goal is 144 fps (findings/52 s.6),
where the VIF1 worker is the slowest thread by far.

## 1. Loops stay inside

A block that branches back to its own start used to leave the lean body on
every pass: registers stored, flags queued, ready marks written, the
branch and delay slot through the exact step, and everything read back.
Now the pass repeats inside the lean body (`for (;;)`), with the registers
in locals. What crosses from one pass to the next is carried in locals
too: the MAC and clip results that are still due, and the Q pipeline.
`NativeLean::canLoop` checks the cycle budget and PATH1 before each pass.
The translator works out when a pass would wait for the one before it, and
leaves such a loop out.

## 2. Whole blocks

- The branch pair and the delay slot run in the lean body, not through the
  exact step. Pairs with an E, D or T bit still do.
- With fast VU math stores go to VU memory as they are issued. The
  store-to-load checks and the guard are only needed by the copy that can
  still give up and run the exact body.
- More blocks: a branch target anywhere in the program starts one, and
  a run longer than 64 pairs continues in another. Before, those pairs ran
  one by one. Straight-line blocks have a lean body too.
- FCSET and XGKICK are in the lean body (one XGKICK per block).

Of 719 blocks (447 before) 648 have a lean body, 582 run whole in it, and
24 loops loop inside.

## 3. `advanceTo`

It goes to the cycle before the next event instead of stepping through
cycles in which nothing is due.

## 4. The packet at once

PATH1 reads a qword every second cycle while the program goes on. That was
an event for each qword, and a lean body could not start while one was
near: with the blocks of s.2 1,384 entries of about 5,100 were refused in
the captures.

`startXgkick` now copies the whole packet, and the one event left is the
cycle its last qword moves. The program may still write to a part that has
not moved: every store checks for that (`storeForPath1`), and
`updateEagerPacket` corrects the copy. If the store is to a GIFtag, the
packet is measured again from there. A packet that is bad, or longer than
VU memory, goes qword by qword as before, also when it only becomes bad
half way.

Inside a lean body a bad packet's steps run at the end of the body, so it
could take in a store made a few cycles later than its own. Good packets
are exact.

6 entries are refused now.

## 5. Checks

- `ben10_vu1_replay --sum --native` on the 30 Oil Derrick captures: the
  reference interpreter's checksums, with fast VU math and without.
- `ben10_xgkick_cases` (new): 1,000 random programs that store to a packet
  while it is sent, against PS2Recomp's interpreter: the same. The first
  version of s.4 failed 99 of them (a tag replaced by a bad one); the
  captures did not show it.
- `ben10_xgkick_cases --mix`: the 30 captures' registers with each other's
  data, 870 runs of the game's programs. Without fast VU math: the same.
  With it 69 differ (52 with the code of findings/67):
  - 52 as before: values at the end of the float range and the sign of
    zero (findings/57, 67);
  - 10 only in the sticky overflow bit of the status flag,
    which fast math does not make;
  - 7 in the word that says whether to draw a triangle, 0xFFFE for 0x8000.
    Looked at in one: a triangle with no area. The exact model leaves a
    tiny negative cross product and fast math leaves zero, and `FMEQ`
    compares the whole MAC flag. Both words say "do not draw", and such a
    triangle covers no pixel. Those two pairs ran exact before s.2.
- ctest: 131 of 131.

## 6. Measurement

callgrind instructions per pass over the 30 captures:

| | 0.1.0 | findings/67 | s.1 | s.1-s.2 | now |
|---|---|---|---|---|---|
| translated blocks | 3,491,237 | 2,448,558 | 1,353,331 | 1,531,946 | 1,414,979 |
| pairs run one by one | 527,018 | 527,018 | 527,018 | 44,392 | 42,301 |
| `vu::Core` | 814,305 | 814,576 | 654,709 | 465,254 | 178,251 |
| VU1 total | 4,832,560 | 3,790,152 | 2,535,058 | 2,041,592 | 1,635,531 (-66%) |
| GS front end | 1,230,572 | same | same | same | same |

Time for the whole replay (300 passes, three runs each, the GS front end
and the reset of memory between workloads included): 0.244-0.270 s with
findings/67, 0.183-0.192 s now, about a quarter less.

The captures are one scene. The generated
code grew with it, and so did its compile time.

Not checked: the game itself, Windows, VU0 captures, other levels.

## 7. Next

The GS front end (GIF packets to primitives) is now close to the VU1
programs in cost on the same thread. Moving it to a thread of its own, or
making it cheaper, comes before more VU1 work.
