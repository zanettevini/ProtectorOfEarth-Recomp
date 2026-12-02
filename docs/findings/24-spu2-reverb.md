# 24: the SPU2 reverb

## 1. The question

The port's SPU2 model ([23](23-spu2-model-and-native-libsd.md)) had no
reverb: the voices' wet mix was computed and dropped. Does the game use
the reverb, how does it set it up, and what must the model do?

## 2. How the game sets the reverb

- At init, ALASD (`.text+0x1A28`) calls, per core:
  `sceSdClearEffectWorkArea(core, core, 8)` (the delay mode's area, the
  largest), `sceSdSetEffectAttr(core, {mode 0, depth 0/0})`, and the core's
  effect enable: off on core 0, on on core 1 (libsd trace, Linux run).
  Core 1's effect area ends at the top of RAM (`sceSdSetAddr(EEA,
  0x1FFFFF)`).
- During play the EE sends ALASD's SetReverb (batched command 12, 0x14
  bytes) from `FUN_001eb728`: an object that fades its two depths toward a
  target by 0x80 per call (+0x58/+0x5A toward +0x64/+0x66) and sends
  `{core, mode, depth L, depth R, delay, feedback}` when something changed.
  ALASD's tick (`.text+0x28A4`-`0x2990`) then calls `sceSdSetEffectAttr`
  when the mode changed, or only `sceSdSetParam(EVOLL/EVOLR)` when only the
  depth changed, and sets the voices' wet switches (VMIXEL/VMIXER).
- No SetReverb was sent between boot and the start of the first level in
  the Linux runs (no input in the level): which places use which mode is
  still to be seen in play.

## 3. libsd's effect setup (`sceSdSetEffectAttr`, LIBSD.IRX `.text+0xC2C`)

Read from the game's `LIBSD.IRX` and compared with PS2SDK's open-source
`iop/sound/libsd/src/effect.c`:

- Ten modes (off, room, studio A/B/C, hall, space, echo, delay, pipe). The
  module's table has 17 words per mode: a register mask (0 in every entry:
  write all registers) and 16 words = 32 halfwords of register values,
  identical word for word to PS2SDK's `EffectParams`. Just before it, the
  area size of each mode in units of 8 bytes (PS2SDK's `EffectSizes << 1`).
- The attribute struct is 20 bytes: `{int core; int mode; short depth_L;
  short depth_R; int delay; int feedback}` (the port's first version copied
  16).
- The work area ends at the core's EEA and starts at `EEA - (size * 8 -
  1)` (`.text+0xD08`; PS2SDK writes `- 2`, the module `- 1`).
- Echo and delay: the delay moves six address registers by `(delay + 1) <<
  5` and the feedback becomes vWALL (`((f << 7) + f) << 1`), in both modes
  (`.text+0xE40`, `.text+0xF30`).
- Depths go to EVOLL/EVOLR as they are. Address registers get the preset
  value v as `v * 4` words (the register pair is written `v >> 14`, `v <<
  2`).
- Effects are turned off while the registers change and back on after; mode
  bit 0x100 clears the old and the new areas (`sceSdClearEffectWorkArea`,
  `.text+0x97C`: zeroes `size * 8` bytes from the area start).

## 4. The reverb in the model

`spu2::Model::reverbTick`, after PCSX2's `Reverb.cpp` and
`ReverbResample.cpp` and psx-spx's "SPU Reverb Formula":

- Each core has an effect area (ESA, and EEA of which only address bits
  17-20 are a register) used as a ring of words; every register is an
  offset into it from a position that moves one word every two ticks.
- The reverb runs at half rate: left on even ticks, right on odd ones. Its
  input (the core's wet mix: voices with VMIXEL/VMIXER and MMIX 0x200/0x100,
  plus core 1's external input with MMIX 0x2/0x1) first goes through a
  39-tap half-band low-pass; the output (one channel per tick, 0 for the
  other) through the same filter at twice the gain.
- Same-side and different-side reflections (an IIR with vIIR/vWALL), four
  comb taps, two all-pass stages. The area is written only while the core's
  ATTR bit 7 (effects on) is set; the output is mixed in with EVOL either
  way.
- Products are computed in 64 bits before the `>> 15` (PCSX2 uses 32-bit
  products, which can overflow for extreme values; the results are the same
  otherwise).
- A core with effects off and EVOL 0 skips the work.

## 5. Tests

`tests/audio/test_spu2_model.cpp`, 3 new tests (15 in all, passing): a
hand-made register set (only the same-side reflection and one comb tap)
makes a left-only impulse come back on the left only, after the 200 ticks
its offsets give, and writes the area; with effects off the area stays 0
and nothing comes out; an empty area (start >= end) gives no output.

The game's own presets are not tested against a reference output: no
PCSX2 recording of the same scene yet.

## 6. Heard in the game

The maintainer played on Windows (2026-12-02): the reverb works.

## 7. Open

- A comparison with PCSX2's output for one preset.
