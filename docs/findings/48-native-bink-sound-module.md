# 48. The Bink movie player's IOP sound module as native code; a scheduler loop in native stubs

## 1. What was asked

The movie player's IOP module was the last IOP module still run by the IOP
interpreter (KNOWN_ISSUES T1, findings/25). The goal: rewrite it as the
port's own code, like ALASD (findings/26), and check whether it had a part
in the freezes around movies (findings/46, 47).

## 2. The module

The IRX is inside the game's ELF (EE 0x00249580, 0x1C08 bytes). Its
`.iopmod` section names it `RAD_IOP_SIDE`, version 1.1 (RAD Game Tools
make Bink). Imports: intrman, ioman, sifcmd, sifman, sysclib, thbase,
thsemap, libsd, cdvdman. Routines by `.text` offset (read with a
disassembler; not reproduced here):

| offset | what it does |
|---|---|
| 0x000 | a small atoi (optional '-', digits) for argv |
| 0x06C | libsd block transfer interrupt of a core: sends the EE opcode 5 {core, IOP address of the half not playing} (bit 24 of `sceSdBlockTransStatus` = half 1 playing), then applies pending BVOL L/R |
| 0x174 | the alarm: sends opcode 4, returns the period (re-armed) |
| 0x1C0 | the SIF command handler (opcode at packet +0x0C, table below) |
| 0x4F4 | sends opcode 3 ("ready") |
| 0x55C | open: the name at an IOP address; `\...`, `?/...` and `cdrom0:...` go to `sceCdSearchFile` (reply {found, LSN \| 0x80000000, error, size}), others to ioman `open` + `lseek` |
| 0x728 | close: ioman `close`, reply opcode 2 |
| 0x7AC | read: a handle below 0x81000000 (signed) is a disc handle: `sceCdRead(block * 2, 2 sectors)`, retried 800 times 500 us apart (error 0xFFFF after); otherwise ioman `lseek` + `read`; the 4 KB go to the EE as the reply's extra data |
| 0x954 | the thread: command handler on the command number, "ready" until sent, a 6 s alarm, `sceSdInit(0)` if argv[2] is "1", then a loop: wait on the semaphore, then open, close, read for the flags set |
| 0xAA4 | start(argc, argv): argc must be 3; command number = atoi(argv[1]); pending BVOLs 0x3FFF; semaphore; thread (priority 0x1E, 8 KB stack); returns 2 (removable resident) |
| 0xBD4 | stop: both cores' block transfers stopped, alarm cancelled, semaphore and thread deleted, command handler removed |

Commands from the EE (fields from +0x10): 0 read {handle, EE destination,
IOP buffer, 4 KB block}; 1 open {name address}; 2 close {handle}; 3 alarm
period in ms (above 6000: 6 s); 4 PCM on/off {core, on, IOP buffer of
0x1000 bytes}: on = transfer handler, buffer cleared, `sceSdBlockTrans(core,
loop | write, buffer, 0x1000)`, pending BVOL applied at the next interrupt;
off = BVOL 0, transfer stopped; 5 volumes {core, MVOL L, MVOL R, BVOL L,
BVOL R}, -1 = unchanged.

Seen in the Linux runs: the player never sends open (opcode 1): it reads
with handles it computes itself (`0x80000000 | LSN`), and its block numbers
count 4 KB from the start of the disc. The read reply's byte count is
0x1000 only while the reply's second word is 0, which it stays because no
open writes it. The EE's handler of reply 0 (0x001B243C) treats a count of
0 as a failed read.

The EE's handler (0x001B23C8) answers the alarm (opcode 4) by walking a
list of timers at 0x00271C90; in the runs seen the list is empty.

## 3. The native module

`src/iop/bink_snd_native.cpp` is the module in C++, routine by routine,
with the original's state by its `.bss` offsets. Patch 0108 adds what
ps2xIOP lacked for it:

- `registerNativeModuleImage("RAD_IOP_SIDE", start, stop)`: the EE's
  `sceSifLoadModuleBuffer` of the image gets a module ID and calls the
  native start; nothing is copied to IOP RAM or run. Stopping the ID (the
  player's shutdown, `iop_module_unload.cpp`) calls the native stop.
- `setNativeSifCommandHandler`: the EE's commands on the module's number
  reach the native handler on the IOP clock.
- `NativeImportCall::sendSifCommand` and `findDiscFile`: replies (with
  extra data) and the disc lookup from native code.

The SPU2 side goes through the port's libsd (`libsd_api.h`), which gained a
native transfer interrupt handler (`setNativeTransIntrHandler`). The thread
is a native callback scheduled when a command sets a flag; the alarm is a
timed native callback. Disc reads use `readDisc` and complete at once, as
the emulated cdvdman did for the interpreted module.

Difference kept on purpose: the IOP emulator never called the interpreted
module's stop entry when the player unloaded it (it ends the module's
threads and forgets it), so the module's block transfer and alarm kept
running with handlers in freed IOP memory until the next movie's module
loaded at the same address. The native stop does what the module's own
stop does. Not rewritten: ioman files (the game reads its movies from the
disc); an ioman open is answered "not found" and logged.

Switches: `BEN10_NATIVE_BINK_SND=0` keeps the interpreted IRX;
`BEN10_TRACE_BINK_SND=1` logs commands and replies.

## 4. A freeze found on the way

The first run with the native module stopped during `HVSIntro.BIK` on
Linux, the same way as the maintainer's freezes: VBlanks crawling (39 in 10
s), no game frame, sound refills still arriving. The hang watch now logs
the EE threads from the scheduler's snapshot (`[hang] EE threads ...`):
the main thread's pc was 0x001C17B8 (`scePadRead`) with ra 0x0012376C, the
same in both copies 10 s apart, and debugger samples of the host thread
showed the scheduler calling the port's native `scePadRead` again and
again.

## 5. Why: native stubs that did not return to $ra

When the generated code reaches a `jal` while the scheduler wants control
(a checkpoint, a pending SIF command or interrupt), it leaves `ctx->pc` at
the call's target and returns to the scheduler. The scheduler later resumes
the thread by calling the function registered at `ctx->pc`. A generated
stub wrapper sets `ctx->pc = $ra` first. Some of the port's replacements
did not: the native libpad (`pad_native.cpp`, 13 functions), the vibration
functions (`vibration.cpp`, `scePadSetActAlign`, `scePadSetActDirect`), the
native CDARB entry points (`cdarb_native.cpp`) and the game's debug print
(`game_debug_print.cpp`, only with `BEN10_GAME_PRINT=1`). Called by `jal`
they work; resumed by the scheduler, `ctx->pc` stays on the function and
the scheduler calls it for ever, with interrupts and VBlanks still served
between calls: the game looks frozen and the PS2 clock crawls.

It needs the scheduler to take control exactly at one of those calls, so
it is rare and depends on timing: the movie player polls the pad every
frame while SIF commands arrive, and the native module's replies made it
happen in the same place on every run. The maintainer's second Area 51
freeze (findings/46) had the game thread at 0x001C1CD8
(`scePadSetActDirect`), one of these functions; the intro-skip freeze
(findings/47) happened while skipping movies, when the pad is read. Both
fit this cause; neither can be confirmed from the logs kept.

Fix: each of those functions sets `ctx->pc = $ra` first, as the generated
stubs do.

## 6. Tested

- Linux (debug build, native renderer): the five intro movies play with the
  native module (commands, reads, refills and the alarm traced), the
  module is stopped and unloaded after the last one, the title screen, New
  Game and the first level's cutscenes load the module again.
- Not compared by ear with the interpreted module (no audio device in the
  test machine); the SPU2 receives the PCM halves as before.
- Windows untested.

## 7. Open

- The 0x00271C90 timer list (opcode 4) was empty in every run: what fills
  it is not known.
- Other replaced functions should keep the `$ra` rule; a check in the
  scheduler (a native that leaves `ctx->pc` on itself) would catch the
  next one.
