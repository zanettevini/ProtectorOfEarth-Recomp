# 35. How the game paces its frames, and a 60 fps option

Status: the pacing is understood from the game's code and its state read
while running. `BEN10_60FPS=1` switches the game's settings to 60 fps; on
Windows that alone left it at 30 fps, because each VIF1 transfer ended only
at the next VBlank (s.6). With patch 0097 and a delivery limit, the game
finishes one frame per VBlank in the menus and the first level on Linux
(in the port's guest time; the Linux machine is far below full speed), and
an override of the port's own falls back to 30 fps when the PC cannot keep
up. The game's speed at 60 fps is untested.

## 1. What was asked

The maintainer asked for 60 fps, after the higher resolution. The first
question: how the game holds 30 fps, and whether its logic depends on
the frame rate.

## 2. How it was found

- The VBlank handler `FUN_0012e5f8` (known from findings/15 s.12) was read
  in the generated code: besides counting VBlanks it flips the buffers
  only when a frame is ready (bits 0x2 and 0x4 of state+0x08) and at least
  state+0x1C VBlanks have passed since the last flip (state+0x10).
- Writes to state+0x1C, +0x18, +0x14 were looked for in every function
  that uses the state struct's address (0x00268540): the main loop
  `FUN_00144b88` and the mode set-up `FUN_0012e808`.
- The state was read while the game ran, from the port's process memory
  (`/proc/<pid>/mem`, RDRAM found by the ELF's code at guest 0x100000),
  in the title screen and in the first level.

## 3. What it is

The frame state (0x00268540):

| Offset | What | Title screen | First level |
|---|---|---|---|
| +0x0C | VBlank counter | | |
| +0x10 | VBlank of the last flip | | |
| +0x14 | frames in a row that were on time | | |
| +0x18 | base flip interval (VBlanks) | 1 | 2 |
| +0x1C | flip interval in use | 1 | 2 |
| +0x20 | logic ticks per frame at the base interval | 1 | 1 |

- `FUN_0012e808` runs when a mode starts (boot, then each level): it reads
  the base interval from a settings byte (settings + 0x822; the settings
  are at game object + 0x50, the game object being 0x00266C70) and sets
  the logic's time step at game object + 0x68 to (+0x18 / +0x20) / 60
  seconds: 1/60 s in the title screen, 1/30 s in the levels.
- The main loop `FUN_00144b88` (called once from main, `FUN_00133030`),
  each frame: when frames have been on time (+0x14 at least 4), the flip
  interval is the base and one logic tick runs; when they were late, it
  is twice the base with two ticks (the game halves its frame rate and
  keeps its speed); while a movie plays (`FUN_00118a20`: the Bink player
  is ready and in states 1-2, findings/25) it is the base alone. The
  ticks are calls of `FUN_00143950`.
- `FUN_00205c88` turns the VBlank counter into milliseconds (×20 in PAL,
  ×100/6 in NTSC): the game also keeps a VBlank-based clock.

So the game's logic is written for a time step, and the frame rate is a
per-mode setting: the menus already run at 60 fps, the levels at 30.

## 4. The option

`BEN10_60FPS=1` (`src/overrides/frame_rate_60.cpp`) wraps the logic tick
`FUN_00143950`: before each tick, a base interval of 2 becomes 1 and the
time step 1/60 s, which is what the title screen uses. The game then
flips every VBlank in the levels when it keeps up, and its own late-frame
rule falls back to 30 fps with two 1/60 s ticks when it does not.

Checked on Linux: in the first level the state reads base 1, interval 1,
time step 1/60 s (0x3C888889), and the log shows the switch once per
mode. Not checked:

- the game's speed at a real 60 fps: anything in the levels that counts
  frames or ticks instead of using the time step (animations, timers,
  physics constants) would run twice as fast;
- whether the port reaches 60 fps in the levels on the maintainer's PC
  (it holds 30 with a small margin, findings/20; 60 doubles the EE, VU1
  and GS work);
- cutscenes and movies (they set their own interval).

## 5. First Windows test: still 30 fps

The maintainer's PC (2026-12-05), `BEN10_60FPS=1 BEN10_FPS_LOG=1`,
paraLLEl-GS: the switch happened in the first level (`[60fps] base flip
interval 2 -> 1`), but the log kept 30 game frames for 60 VBlanks, in the
menus as well as in the level, with the game thread busy about 10 ms per
frame: the PC had time to spare.

## 6. Why: each VIF1 transfer cost a VBlank

Found with an event trace added to the frame-rate log
(`BEN10_FPS_TRACE=N`, `BEN10_FPS_TRACE_FUNCS`): it prints the VBlank
handler, the VIF1 DMA end handler, the logic tick and chosen functions,
each with the frame flags (state+0x08) and the EE cycle count since the
last VBlank (the port's guest clock; a VBlank is 4.9 million cycles).

The frame flags (state+0x08), from the handlers' code:

| Bit | Set by | Meaning |
|---|---|---|
| 0x01 | `FUN_0014f270` (kicks a frame's VIF1 chain) | a frame's transfer in flight |
| 0x02 | the DMA end handler `FUN_0012e670` | that transfer ended: the frame can be shown |
| 0x04 | the game | a frame is ready (the VBlank handler flips when 0x02 and 0x04 are both set) |
| 0x08 | the flip `FUN_0014eb10` | the flip's own transfer in flight |
| 0x10 | `FUN_0014f218` | a finished frame waits for the transfer in flight; the DMA end handler kicks it |

One frame at 60 fps needs, within one VBlank: the flip (VBlank handler),
the end of the flip's transfer (which kicks the next frame's chain), the
end of that chain. The game's drawing function (`FUN_00143d58` in the
levels) spins until the previous chain has ended. The EE never idles
(the game spins on its flags, and its idle thread spins too).

With async VIF1 (D15, findings/21 s.22) a transfer ends for the EE at a
VIF1/DMA register access, when the EE idles, or at the next VBlank start.
The game touches neither while it spins, so every transfer ended at a
VBlank start: the flip's transfer at one, the frame's chain at the next.
The trace in the first level (60 fps settings, no limit) shows it:

```
vblank-before flags 05 ...                 (nothing ready: no flip)
tick-start flags 15 ee +136800 ...         (the logic, then the drawing)
143d58-start flags 15 ee +331976 ...
143d58-end flags 15 ee +4915400 ...        (spun until the VBlank)
dma-end-before flags 15 ee +4915408 ...    (the frame's chain ends at the VBlank)
vblank-before flags 16 ...                 (flip)
dma-end-before flags 1C ee +4915264 ...    (the flip's transfer ends at the next VBlank)
```

Two VBlanks per frame whatever the PC's speed: 30 fps. The menus were
also at 30 in the port (on the console they flip every VBlank), for the
same reason. The title screen plays a movie (s.3: the base interval alone
while a movie plays; the movie's own pace decides).

`BEN10_ASYNC_VU1_CYCLES` (a limit in EE cycles after the kick) did not
help by itself: the limit was only checked when the EE went back to the
scheduler's loop, which a spinning guest does not do.

## 7. The fix

- Patch 0097: the scheduler checks the delivery limit at every EE
  time-slice end (65,536 cycles), so a spinning guest returns to the
  scheduler's loop, which ends the transfer and runs the DMA end handler.
  Nothing changes without a limit.
- With `BEN10_60FPS`, the limit defaults to 300,000 EE cycles (about
  1 ms of the console's time; `src/vu/async_vu1_install.cpp`).
  `BEN10_ASYNC_VU1_CYCLES` still overrides it. When the worker thread has
  not finished a transfer by then, the EE waits for it.
- The game's late-frame rule cannot work in the port: it compares EE
  Timer 0 times (state+0x24 to +0x2A: the times of the logic, the drawing
  and the transfer) with the VBlank's 262 lines, and the port's Timer 0
  reads 0, so every frame counts as on time. When the port is too slow
  for 60, its VBlanks come late (they follow the EE's clock) and the game
  would run in slow motion. `src/overrides/frame_rate_60.cpp` has its own
  rule: every 20 VBlanks (a third of a second) it measures their host
  time; below 55 VBlanks a second it holds the on-time count (state+0x14)
  at 0, so the game's rule flips every second VBlank with two 1/60 s ticks
  (30 fps at full speed); after 2 s it tries 60 again, each failure
  doubling the hold up to 30 s, 30 s at 60 resetting it. A loading pause
  can trigger it once. (First version: 60 VBlanks, 56 a second, 5-80 s
  holds; it let the game run a few seconds in slight slow motion before
  acting, s.8.)

Checked on Linux (`BEN10_GS_GPU=cpu`): in the menus and in the first
level the game finishes one frame per VBlank (the frame-rate log shows as
many game frames as VBlanks); the Linux machine reaches about 10 VBlanks
a second, so the fallback engages and the log shows one frame per two
VBlanks.

## 8. Second Windows test

The maintainer's PC (2026-12-05), first level, with paraLLEl-GS and with
the native renderer at scale 3 and 2x2 super-sampling:

- 60 game frames for 60 VBlanks a second in the menus and in quiet parts
  of the level: the fix of s.7 works.
- In fights the VBlanks fell to 46-55 a second and the fallback held
  30 fps for 5, 10, 20, then 40 s (`[60fps] ... 30 fps for` lines); the
  frame rate felt uneven at the switches.
- What limits it: the game thread and the VIF1 worker (the VU1 programs)
  take 9-16 ms a frame each in fights, and at 60 fps the game waits for
  the worker (330 waits per 600 transfers, 6-10 ms on average): the
  frame's VU1 work and the game's work on the next frame no longer
  overlap enough. Faster VU1 code (native VU1 coverage, findings/20-22)
  is what would raise it.
- The maintainer reported that the character did not move left at
  60 fps. On Linux (`BEN10_60FPS=1 BEN10_60FPS_FALLBACK=0`, keyboard `A`
  and `D`, Ben and Heatblast in the first level) left and right both
  work: not reproduced; which input (stick, D-pad, keyboard) and where
  is asked.

A third run (native renderer at scale 3 with 2x2 super-sampling, after
the fix of findings/34 s.6), about two and a half minutes of the first
level: 60 fps for stretches of 10-40 s, 30 fps held by the fallback in
fights. Before the fallback acts, the game ran at 52-58 VBlanks a second
for a few seconds (slightly slow motion: frames equal VBlanks but fewer
than 60 a second). The game thread took 8-15 ms a frame and the VIF1
worker 6-13 ms; the game waited for the worker about once every two
frames (5.6-6.9 ms on average). The maintainer uses a controller; the
movement report happens at random moments at 60 fps, not at 30, and is
set aside for now.

To see where the time goes in fights, the Windows sampling profiler
(`BEN10_PROFILE`, findings/21) now takes several threads at once
(`BEN10_PROFILE_THREAD=GameThread,VIF1Worker,NativeRenderer`, one file
each); the native renderer's thread is named NativeRenderer.

`BEN10_60FPS_FALLBACK=0` (tests) turns the fallback off: on a PC too slow
for 60, the game then runs in slow motion, which lets the Linux machine
test the game's logic at 60 fps.

## 10. Where the time goes in fights at 60 fps, and four changes

A Windows profile (`run-profile-60fps.bat`: native renderer at 3x with 2x2
super-sampling, `BEN10_60FPS_FALLBACK=0`, `BEN10_PROFILE_THREAD=GameThread,
VIF1Worker,NativeRenderer`), about four minutes of the first level with
fights, 35-60 frames a second. Windows 8-20 (the fights):

- Game thread: 42.5% of its samples inside `PS2Memory::syncVif1`, waiting
  for the VIF1 worker; the game's drawing function `FUN_00143d58` 16.6%
  inclusive; the IOP emulation about 8% (`IopKernel::beginNextReady`
  3.8% self, the timers, DMA interrupts and callbacks: the IOP scheduler
  pass ran for 4 IOP cycles at a time); `PS2Memory::advanceEeTimers` 3.6%
  self (a map lookup of GIF_STAT on every call).
- VIF1 worker: busy about 55% of the time. 15% of all its samples (a
  quarter of its busy time) in `Recorder::UploadImage` ->
  `GSCpuBackend::UploadImage` (the swizzled writes `WriteP8`, `WriteCT32`):
  the native recorder's CPU copy of GS memory, which the game never
  reads. Translated VU1 blocks (`b0A68`, `b14F8`, `b3650`, `b0E98`,
  `b0508`) about 14%, the VU model helpers a few percent, the GS frontend
  and the recorder the rest.
- The native renderer's thread 5-8 ms a frame and the window thread 4-5
  ms: not on the game's path.

So at 60 fps the game's work and the VU1 work of a frame ran one after
the other for a large part: the drawing function spins until the
previous frame's VIF1 chain has ended, and the end of a transfer waited
for the worker to finish running it.

The changes:

1. **Decoupled completion** (patch 0098, on with `BEN10_60FPS`,
   `BEN10_ASYNC_VU1_DECOUPLED=0/1` overrides): the worker runs a queue of
   kicks; the cycle limit (s.7), the EE going idle and a new kick complete
   a transfer for the EE without waiting for the worker (its data was
   copied at kick time); the game waits for the worker only where its
   work must be done: the next VBlank start (so a frame's GS work is
   complete when the VBlank handlers flip and the picture is taken) and
   accesses to VIF1/GIF/DMA registers, VU1 memory and the GS CSR. A
   frame's VU1 work now overlaps the game's work on the next frame, as on
   the console. Checked on Linux (`BEN10_GS_GPU=native`, 60 fps without
   fallback): menus, New Game, the intro cutscene, the first level and the
   transformation look right; one game frame per VBlank. The game does
   not use the GIF DMA channel during the level's frames (traced:
   `FUN_001bf000`, which kicks it, is not called), so no GIF kick waits.
2. **The recorder's GS memory on a thread of its own** ("GSMirror",
   `src/gs/native/native_recorder.*`): uploads, CLUT loads and the rest go
   to a queue that the mirror thread applies in order; a question about
   GS memory (`ReadVram`, `SnapshotVram`, local-to-host bytes, the
   transfer state) waits for the mirror first.
3. **GIF_STAT's FIFO count** cleared only after a GIF kick set it (patch
   0099).
4. **The IOP in batches** of 128 IOP cycles (patch 0100).

## 12. The jump at 60 fps (first look)

Linux, first level, `BEN10_60FPS_SWITCH` to compare 30 and 60 fps in one
run, X presses scheduled by VBlank (the same game time in both modes):

- The player's height is at 0x01457F44 in this run (heap; also copied to
  0x002B6024 for ray casts). It is integrated by the script call
  `ass_WallCollision` (-> `FUN_00161b98` -> `FUN_0011db28`).
- A single jump is the same at 30 and 60 fps: peak 3.11 / 3.21 units over
  36 / 39 VBlanks. A rise timer at 0x01458080 goes from 1 down by 1/12 a
  tick at 30 and 1/24 at 60: 0.4 s in both.
- The game has a double jump. Presses at VBlanks 5, 15, 25: at 30 the
  third is ignored; at 60 it gives a third jump, and the double jump
  starts with one tick in which the height does not change (the "hang").
  So some part of the double-jump logic is per update, not per second.
- The objects ("strats") run threaded-code scripts: `FUN_00193b00` updates
  one object, its interpreter calls each instruction word as a function
  (`entry_00195244`: `jalr` on the word, the object in a0, the argument
  stack in a1); `ass_*` functions are instructions (corrected in s.14:
  a bytecode interpreter that calls `ass_*` functions). Its "wait N updates"
  instruction keeps N at object + 0x280 (a halfword); while not 0 the
  update only counts it down. `ass_SetDisplayFramesPerGameFrame` writes
  the frame state's +0x18 and `ass_SetStratUpdatesPerGameFrame` its +0x20
  (the scripts choose the level's 30 fps).
- `frame_rate_60.cpp` now keeps script waits in seconds at 60 fps (the
  count goes down every second tick). It does not change the double jump.
- Pad input is read per tick by `FUN_00123348` (libpad); the button words
  at 0x00267180-0x0026718C (previous, held, pressed, released) are clean
  at 60 fps: one press is one "pressed" tick.

## 13. Windows after s.10: mostly 60; short dips and sound gaps

The maintainer's run (2026-12-05, `run-profile-60fps.bat`, about four
minutes of the first level with fights): most seconds at 60 game frames
for 60 VBlanks; a few stretches of 50-57 VBlanks a second (the whole game
a few percent slow) with the sound breaking up. The game thread no longer
waits for the VIF1 worker during the frame (0.0 ms on average); in the dip
windows its time was mostly the wait for the next VBlank's host time
(`processDueDeadlines` 39% inclusive), the game's code, VU0 (14%) and the
kick's copy of the chain (`startVif1Job`: allocation and copy, about
10%). The VIF1 worker was busy about 67% there (VU1 blocks `b0A68` 10%,
`b14F8` 6%, the GS front end about 16%), 11-14 ms a frame on average:
the frames above 16.7 ms held the VBlank start, where the game waits for
the worker. The sound is mixed in the IOP's time (guest time), so a slow
stretch empties the host's buffer.

Two changes:

- **One frame of slack** (patch 0101, `src/vu/vblank_slack.h`): with
  `BEN10_60FPS`, decoupled completion and the native renderer, the VBlank
  start waits only for the kicks made before the previous VBlank start,
  so a frame's VU1/GS work may run into the next frame; the native
  renderer presents the previous VBlank's registers after the current
  VBlank's work (one VBlank, 16.7 ms, later on screen).
  `BEN10_VBLANK_SLACK=0` turns it off.
- **Audio rate adaptation** (`src/audio/spu2_device.cpp`): the host's
  audio callback keeps about 50 ms queued and plays up to 10% faster or
  slower (linear interpolation) to stay there; after an underrun it waits
  for 25 ms of sound before playing again.

The maintainer reports no added input delay with the picture one VBlank
later. Next run (about 21 minutes, first level, fights): after the menus,
every second at 60 game frames for 60 VBlanks except one stretch of 5 s
at 53-55 VBlanks a second (both the game thread and the VIF1 worker about
80% busy); the sound had no gap except about 0.2 s in that stretch.

## 14. The jump at 60 fps: leaving the ground

The objects' scripts are bytecode, not threaded calls as s.12 said:
`FUN_00193b00` reads one 32-bit instruction at a time from the object's
script position (object + 0x1F0); the top byte is the opcode (a table of
256 handlers in `FUN_00193b00`), the low three bytes name operands, slots
of 4 bytes in banks of 256 slots (the bank base at object + 0x1F8; one
opcode chooses which bank each operand byte uses). Some opcodes call a
native function whose address is the next word (`ass_*`, with the object
in a0 and pointers to the result and argument slots in a1/a2); one reads
an object property by number (`FUN_00185ba0`: 0x12 the height at
+0x1A4, 0x45 the ground height at +0x36C written by `ass_GroundCollision`
-> `FUN_00161ad8`, a ray from 1 unit above the object down 100 units).

How it was found: the player object is the a0 of `ass_WallCollision`
(gdb breakpoint on the recompiled function); a gdb breakpoint on
`dispatchGuestBranch` filtered to the VM's four call sites and that object
listed the `ass_*` calls of each update with their results and script
positions, at 30 and at 60 fps. At 30 a jump plays its take-off animation
for 8 updates, then the air loop, then the landing animation and sound on
landing. At 60 the second update already plays the air loop and then the
landing animation and sound, with the player still rising: the script's
"in the air" flag (a slot set to the negation of the result of its
physics subroutine) was never set. In that subroutine the object counts
as on the ground while height < ground height + 0.3. After the jump's
first update the player is 0.36 above the ground at 30 updates a second
and 0.19 at 60. Writing 0.15 into that constant in the running game made
the 60 fps jump match 30: in the air from the second update, no landing,
the third press ignored, peak 4.85 (4.82 at 30), landing after the same
time.

The fix (`src/overrides/frame_rate_60.cpp`): at 60 fps, when a script
reads the ground height (property 0x45, through a wrapper of
`FUN_00185ba0`) of an object that is rising (higher than at the start of
its update, or its update started higher than the previous one) and is
0.15-0.3 above the ground, the value it gets is 0.15 lower. For a rising
object the rule "leaves the ground when one update lifts it 0.3" becomes
a speed (9 units a second), the same at both rates; falling and standing
objects keep the 0.3 distance, so landings and small steps down behave as
before. The script data and the object's own ground height are not
changed. The wrapper of `FUN_00193b00` notes each object's height at the
start of its update: the update does not always end inside that call (the
interpreter's instructions can continue from the EE scheduler, seen in a
backtrace of the property read), so the note is kept per object and tick.
A first try that lowered the stored ground height around the update call
did nothing for that reason, and because the take-off and the check
happen in the same update.

Result on Linux (presses scheduled by VBlank at 5, 15, 25): Ben's double
jump peaks at 4.85 (4.82 at 30 fps), the third press is ignored, no
update without movement at the double jump, landing after 60 VBlanks
(about 60 at 30). Four Arms' first update lifts it 0.47 (already above
0.3 at 60): double jump peak 6.58 (6.63 at 30), third press ignored at
both rates.

## 15. Recycled chain buffers

In the dip windows of s.13 the game thread spent about a tenth of its
time in `startVif1Job` and the DMA chain walk allocating and growing
vectors (one insert per chain tag into a new vector, and a new vector
for each normal transfer of a kick). Patch 0103 keeps a pool of cleared
buffers (capacity kept, at most 64, none above 4 MiB): the chain walk
and `startVif1Job` take one, the VIF1 worker gives them back after
processing. Tested on Linux for correctness (the game to the first
level, ctest); the time saved is not measured (the Linux test machine
is not representative), to be seen in the next Windows profile.

## 16. The fall-back to 30 fps on short hitches

The maintainer's first widescreen run (2026-12-09,
`run-widescreen-1080p-60fps.bat`: 60 fps, widescreen, 3x scale, 2x2
anti-aliasing, the fall-back on) was felt as much slower than before:
of about 90 seconds most went at 30 fps. The log shows the fall-back of
s.7: windows of 20 VBlanks (a third of a second) at 48-52 VBlanks a
second, each followed by a hold at 30 fps of 2, 4, 8, 16 and 30 s; the
first came right after the level loaded. The earlier long run (s.13)
had the fall-back off (`BEN10_60FPS_FALLBACK=0`), so short dips there
stayed short. The game thread (about 400 ms a second) and the VIF1
worker (about 350) were not saturated in those windows; where the time
went (the GPU at 6x the PS2's pixels with the wider widescreen view is
one candidate) is not measured.

The rule now (`src/overrides/frame_rate_60.cpp`): windows of 30 VBlanks;
a window under 54 VBlanks a second is slow; the fall-back comes when 3
of the last 4 windows were slow (about 2 s of slow motion), with holds
of 4 s doubling to 30 s. A hitch of one window (a level loading, a busy
moment) no longer falls back. Tested on Linux only for the code path
(the test machine is always slow: it falls back as before).

The next run (`run-profile-widescreen-60fps.bat`, fall-back off,
widescreen, 3x scale, 2x2 anti-aliasing; GPU use about 70% by the
maintainer's reading): 45-60 VBlanks a second in the level. The game
thread's profile (`win_profile.py --waits`, which names the port's
function above the system calls): 31% of its time inside the native
renderer's VBlank hook (`native_install.cpp`, `onVBlank`), waiting for
room in the renderer's queue (3 VBlanks); the renderer's log: "game
waited" on about 60% of the VBlanks, 8,000 draws and up to 60 render
passes a VBlank. The renderer is the limit: each presented picture is
drawn, then copied back from the GPU while the renderer thread waits for
it (10 MB at 1920x1344), so the GPU and the CPU take turns. The wider
widescreen view draws more. Next measure: `BEN10_NATIVE_READBACK=async`
(the copy of the previous picture is read while the next one is drawn).

Follow-up: the copy back is gone when the window's OpenGL can import the
renderer's images; the picture then never leaves the GPU (findings/37).

Follow-up (findings/61 s.4.2): windows of 15 VBlanks, 3 slow of the last
4 (about 0.75 s); a hold ends early when the EE thread has been busy at
most 42% for 2 s at 30 fps (the scheduler's wait time, patch 0116). The
decision is in `src/overrides/frame_pace_rule.h`, with unit tests.

## 17. Open

- The triple jump and the stalled update at the first jump at 60 fps
  (the maintainer, 2026-12-05): fixed (s.14), confirmed on Windows by the
  maintainer (2026-12-09). Tool: `BEN10_60FPS_SWITCH=<file>` keeps the level at the
  game's own 30 fps settings while that file exists, to compare the same
  scene at 30 and 60 in one run.
- Other scripts may compare per-update distances or counts the same way;
  the aliens' moves are not checked yet.
- The left-movement report (s.8).
- Whether movement, animations, the HUD's timers and cutscenes keep their
  speed at 60 fps.
- If some logic counts frames, find it and scale it, or limit the option
  to what is right.
- Timer 0: the game times its frames with it; the port does not run it
  (the state's times read 0). Not needed by anything known.
