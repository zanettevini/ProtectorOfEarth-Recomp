# 81. A long frame each time a controller goes away or comes back

The Oil Derrick fight on Windows with 5b2b258 (findings/78-80 in) had three
`[hitch]` lines (findings/77), 185, 141 and 220 ms, nearly all "blocked in
the system". Is one of the new changes to blame?

## 1. What the log and the profile say

No. The lines around them:

| Level time | Line before | The frame |
|---|---|---|
| 1:56 | `[host] gamepad 0 disconnected` | 185 ms, 178 blocked |
| 3:23 | `[host] gamepad 0 connected: Xbox One S Controller` | 141 ms, 133 blocked |
| 3:25 | (2 s after it) | 220 ms, 213 blocked |

They are the only controller changes during the level. In the game thread's
profile the two 10-second windows with them have 94 and 183 samples (about a
millisecond each) in the calls below; no other window has more than one.

`padRead` <- `input::read` <- `GetGamepadAxisMovement` <- `SDL_GetGamepadAxis`
<- `SDL_LockJoysticks`.

So SDL held its joystick lock while Windows dealt with the controller, and
the game waited for the lock to read a stick. SDL's update runs inside
`SDL_PollEvent`, on the window thread, which the profiler does not sample; the
test in s.3 shows that it stands still as well.

The `[hitch]` line said it was a wait, the line before it named the cause,
the profile the place.

## 2. What changed (patch 0127)

A thread named "Gamepads" does everything SDL does with gamepads: starting
the subsystem, updating them every 4 ms, looking for new ones every 100 ms,
opening, closing, vibration. The game and the window read a copy, under a
lock that is never held during a call to SDL. The event pump no longer
updates joysticks (`SDL_HINT_AUTO_UPDATE_JOYSTICKS=0`).

For those up to 0.2 s the game goes on with the state before: a stick held
when the controller vanished counts as held until SDL says it is gone.

## 3. How it was tested

A program with SDL's virtual gamepads, 19 checks, the same with the code
before and after. One gamepad's update sleeps 200 ms:

| | before | now |
|---|---|---|
| longest read by the game | 200 ms | 0.02 ms |
| longest event pump | 200 ms | 0.1 ms |

ThreadSanitizer: no report. ctest: 224 of 224 (`linux-tests`).

## 4. Not checked

- A real controller on Windows going away, or coming back in a level (coming
  at the start: s.5).
- Why this one went away for 87 seconds (battery, radio, Windows): not the
  port's doing as far as the log shows.

## 5. On Windows (2026-12-26, 67e0c6b)

The Xbox One S controller connected about three seconds after the start, with
the game drawing at 60 fps: the longest frame of that second was 19 ms (141 and
220 ms before the change). The 116 ms frame in the second after it is not the
controller's: the same frame, 116 ms, is in the fourth second of the three
sessions before, where the controller was there from the start.

No sample of the game thread waits for SDL's joystick lock any more. In 81
seconds of level 35 no frame was reported as a hitch, 60.0 fps.

The log said "player 1: keyboard only" and nothing more, though the controller
worked once it was there: the line is now written again when the device
changes.
