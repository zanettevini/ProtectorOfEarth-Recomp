# 39. Controller vibration

## 1. What was seen

The port never vibrated. The game's two libpad actuator functions,
`scePadSetActAlign` (0x001C1DA0) and `scePadSetActDirect` (0x001C1CD8),
were bound to PS2Recomp's pad stubs, which drop the values. And with a
tracing replacement of both installed, the game never called them at all.

## 2. Why the game never called them

The game's pad update (`FUN_00123348`) sets the motors up only after
checking the controller's actuators with `scePadInfoAct(port, slot, act,
term)` (0x123620-0x1236B0):

| call | the game requires |
|---|---|
| `InfoAct(-1, 0)` | 2 (two motors) |
| `InfoAct(0, 1)`, `InfoAct(1, 1)` | 1 (term 1, function: a vibration motor) |
| `InfoAct(0, 3)` | 0 (term 3, size: the small motor is on/off) |
| `InfoAct(1, 3)` | 1 (the large motor takes a strength byte) |

Then it calls `scePadSetActAlign` with the alignment at 0x0021E490 and
moves on. PS2Recomp's `scePadInfoAct` answered 1 for any term of motors 0
and 1, so `InfoAct(0, 3)` failed the check and the game treated the
controller as one without vibration.

## 3. What changed

- `scePadInfoAct` (now the port's own, `src/iop/pad_native.cpp`,
  findings/40) answers by term: 2 motors; term 1 = 1; term 3 = 0 for motor
  0 and 1 for motor 1; terms 2 and 4 (not read by the game) = 0.
- `src/overrides/vibration.cpp` replaces `scePadSetActAlign` (keeps the
  six-byte alignment per player) and `scePadSetActDirect` (reads the six
  values, picks the small motor's byte, alignment 0, and the large motor's,
  alignment 1). They go to the player's host gamepad through PS2Recomp's
  SDL3 host (`ps2HostRumble`, patch 0106): the large motor to SDL's
  low-frequency motor at value / 255, the small one to the high-frequency
  motor, full while its byte is not 0.
- The PS2 keeps a motor running until the next command. The rumble is
  sent when the values change, for two seconds, and sent again every
  second while a motor runs (on the game's next `SetActDirect` call), so a
  motor also stops by itself within two seconds if the game stops sending.
- `BEN10_VIBRATION=0` (settings file: `vibration = 0`) leaves the stubs in
  place: no vibration. `BEN10_TRACE_VIBRATION=1` logs the alignment and
  every change of the motor values.

## 4. Verified

- Linux: after the `InfoAct` change the game sets the motors up at boot:
  `[vibration] player 1 align 00 01 FF FF FF FF` (byte 0 the small motor,
  byte 1 the large one, the DualShock 2's usual alignment).
- s.6: the game vibrates while fighting in the first level.
- Windows (a real gamepad): untested at the time of writing.

## 5. Open

- When the game vibrates and how strongly (to compare with a PS2).
- With `BEN10_NATIVE_PADMAN=0` (PS2Recomp's stubs) `InfoAct` keeps the old
  answer and the game sets no motors up.

## 6. First level (Linux)

A run into the first level with attack and movement keys sent to the
window (`xdotool`, `BEN10_TRACE_VIBRATION=1`): four vibrations while
attacking, each on the large motor only, from 255 down to 0 in steps of
16 (a fade of 16 values); the small motor stayed off. Each step went to
the host as a rumble command (no gamepad in the sandbox to feel it).
