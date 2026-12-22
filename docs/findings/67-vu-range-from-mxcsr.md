# 67. The PS2's float range from MXCSR: the lean VU1 bodies a third cheaper

Follows findings/52 s.6 (what 144 fps needs) and findings/66 s.5 (a hot
block is 84% lean body). The question was whether the hot effect blocks
can be made much faster, first by a hand-written version of one of them.

## 1. What was seen

Reading `b14F8_194`, the hottest block: with fast VU math every FMAC word
still ran `norm()` on its result (exponent 255 to the largest finite
value, exponent 0 to the signed zero), about 9 instructions for one add or
multiply, and AND masks on its operands, a store and a reload for each
broadcast lane, and three logic instructions for each partial write.

## 2. The range costs nothing in the right mode

The VU run already rounds toward zero (MXCSR bits 13-14, findings/61). In
that mode an overflow gives the largest finite value with the sign, not an
infinity: the PS2's clamp. With FTZ (bit 15) a denormal result becomes the
signed zero, and with DAZ (bit 6) a denormal operand is read as zero: the
PS2's rule too. So `VuRoundingScope` now sets 0xE040 instead of 0x6000
when fast VU math is on, and `NativeLean::fmacFast` has no `norm()`.

What is left is an infinity or NaN operand: a value of VU memory or from
before the block. The translator already knows which operands hold an FMAC
result (`kKnownNormal`, findings/21 s.32); a word with any other operand
clamps its result with `minps` and `maxps`.

Also, for both copies of the lean bodies: `blendps` for partial writes,
one shuffle for a broadcast lane, MAX/MINI with `blendvps`, CLIP on three
lanes at once.

Where fast VU math now differs from its first version: a product that is a
denormal is zero before the ACC is added to it (it was added as it was),
and a NaN operand gives the positive largest value. With Fast VU Math off
MXCSR is as before and results are exact.

## 3. Less bookkeeping per pass

- The lean body wrote all its issue cycles to `issue[]` for the ready
  marks after it: 32 stores and as many loads. The translator now writes
  those marks a second time for the lean body, with `c0 + constant`.
- A store's DEST mask was looked up at run time at the commit; it is a
  template constant now, and the address is not checked twice.

## 4. Checks and measurement

- Old and new `fmac` (13 word and operand-knowledge combinations, 400,000
  random operand sets each), MAX/MINI, CLIP, FTOI and partial writes
  (1,000,000 sets): the same bits, sums with a denormal product left out
  (s.2). The same test with FTZ and DAZ off reports differences, so it can
  see them.
- `ben10_vu1_replay --sum` on the 30 Oil Derrick captures: the reference
  interpreter's checksums, with fast VU math and without.
- callgrind instructions per pass over the 30 captures:

| | before | s.2 | s.2 and s.3 |
|---|---|---|---|
| `b14F8_194` | 1,245,228 | 829,224 | 743,364 (-40%) |
| `b0E98_148` | 1,081,417 | 795,345 | 704,413 (-35%) |
| `b3650_421` | 373,878 | 310,616 | 283,460 (-24%) |
| `b39E8_434` | 229,686 | 176,914 | 158,282 (-31%) |
| all translated blocks | 3,491,237 | 2,671,798 | 2,448,558 (-30%) |

Instructions are not time: this machine's timings are noisy (the replay
went from 0.79 s to 0.74 s with s.2, its own set-up included). AVX2 code
(`-mavx2`) gave 3% more; not used.

Not checked: the game itself (no game files on this machine), VU0
captures (the animations' programs run through the same `Core::run`, so
with FTZ and DAZ too), captures of other levels, Windows.

## 5. What is left in a pass

In `b14F8_194` the arithmetic is now about a quarter of the pass. The
rest: the branch pair and the delay slot pair through the exact step
(15%), loading and storing the registers, the entry checks, the flag queue
and the ready marks. So keeping the loop inside the lean body
(findings/66 s.3) is worth more than findings/66 s.5 said: up to about
half of what a hot block costs now. Straight-line VU1 blocks have no lean
body at all (`b2DC8_394` for one), and with the pairs run one by one they
are over a third of what is left of the translated code.
