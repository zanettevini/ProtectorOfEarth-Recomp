# 45. The freeze at the Area 51 "Loading": the heap ended one stack too early

## 1. What was seen

On Windows the game froze, every time, on the first "Loading" in the third
level (Area 51), a few seconds into the level, after a fight
(KNOWN_ISSUES B18). The picture stopped with "Loading" on screen; the log
stopped too, without a crash report. The last log line was the Bink
player's sound module being loaded (a movie was about to play). Closing
the window printed `Game thread returned. PC=0x1d5f88 RA=0x1d60f8`.

## 2. How it was found

- `0x001D5F88` is the back edge of a loop in `FUN_001D5CD8`, called from
  `FUN_001D5FB8`: a walk over a circular, doubly linked list (next at +0,
  prev at +4, the head embedded in an owner object) looking for an entry
  by a 12-byte key; when the key is not found, `FUN_001D6D68` creates the
  resource (RIFF chunks). It is the game's resource lookup.
- A Windows run with `BEN10_RAM_DUMP` and two RAM copies during the
  freeze (taken 20 s apart; 3 bytes differed). On the game thread's stack:
  the frame of `FUN_001D5CD8` (its saved `$ra` = 0x001D60F8) with the
  saved registers, giving the list owner (0x01F2F1C0).
- Walking the list: 2218 nodes, each `prev` correct, then the last node's
  `next` was 0xAC, and the head's `prev` was 0x2EC. Address 0 onward held
  objects of the same kind: vtable 0x002378B8 at 0x7C, 0xF8, 0x174, ...,
  linked with each other and to the list's head. The walk reached address
  0, whose `next` is 0: the loop never ends.
- The objects are sound samples (the name at +0x1C, e.g.
  `VoiceCalls_Defeat_12_Vilgax.wav`; +0x4C is the pack they belong to).
  Their registration (0x0027C4B8, vtable 0x00238078) holds the pool size
  0x100 and the count made, 0x106 = 262: the first pool of 256 is at
  0x01F58A00 (0x7C bytes each), and the second pool's block came back NULL,
  so six samples were built at 0 + n x 0x7C, over low RAM.
- The block is 256 x 0x7C = 31 KB from the game's newlib heap. Its sbrk
  (`FUN_001C54B0`) keeps the break at 0x00229248 and refuses to pass
  `EndOfHeap()`: the break was 0x01FDB000 and the runtime's heap limit
  0x01FE0000. 0x01FDB000 + 0x7C00 = 0x01FE2C00 does not fit.

Wrong turns: the module of the Bink player (loaded just before the freeze,
and loaded five times by then, each at a higher IOP address because a
stopped module's memory is not given back) and the native sound driver
were suspected first. The same sample counts came with the interpreted
ALASD.IRX (`BEN10_NATIVE_ALASD=0`) in the first level, so the driver does
not hold samples longer. The duplicates (`Select.wav` five times, etc.) are
the game's design: each loaded pack has its own copy (packs 0, -1, 1, 3 and
-3, the one being loaded in Area 51).

## 3. What it is

The game's crt0 (0x001001A4) calls `SetupThread(gp, stack = -1, size =
0x10000, ...)` and `SetupHeap(_end = 0x00285FCC, -1)`. The console kernel
keeps an automatic main stack in [RAM end - size, RAM end), returns a stack
pointer 0x2A0 bytes below its top, and ends a size -1 heap at the stack's
base (Play!'s `PS2OS` `sc_SetupThread` / `sc_SetupHeap`, `STACKRES =
0x2A0`; ps2tek's description of syscalls 3Ch/3Dh gives the same heap end).
For Ben 10 the heap may reach 0x01FF0000.

PS2Recomp returned `RAM end - size` (0x01FF0000) as the stack pointer and
then counted the stack below it, so the heap ended at 0x01FE0000: 64 KB
less than on the console. The first level stays below that (break
0x01FD7000 with the level loaded); Area 51 loads a second level pack while
the first is still there and passes it.

## 4. What changed and how it was verified

Patch 0107 (`patches/ps2recomp/0107-main-stack-at-top-of-ram.patch`):
SetupThread with stack = -1 records the stack base `RAM end - size`,
returns `RAM end - 0x2A0` and ends the heap at the base. The runtime's
test `EeMemoryLayout.HeapReachesTheMainStack` checks the stack pointer, the
heap end (0x01FF0000) and that it covers Area 51's need (0x01FE2C00);
PS2Recomp's own test expects the new stack pointer.

Verified: the tests (`ctest --preset linux-tests`, all passing). Not
verified yet: a run of the game with the patch (Linux or Windows), and
Area 51 itself, which needs the maintainer's save (Windows).

## 5. Open

- The game's heap still ends 64 KB before the RAM end, as on the console:
  no margin was added.
- The IOP memory of a stopped module is not given back (each Bink movie
  loads its module 0x1200 bytes higher). It did not cause this freeze; it
  can, after many movies.
