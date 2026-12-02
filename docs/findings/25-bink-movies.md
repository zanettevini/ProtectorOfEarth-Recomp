# 25: the Bink movies (why they were skipped)

## 1. What was seen

The game skipped every Bink movie: the ESRB and publisher logos at boot
and the story cutscenes. Nothing was shown and nothing was heard; the game
went straight on. The maintainer saw the same on Windows (2026-12-01).

## 2. How it was found

- The game's debug print function `FUN_00205600` is empty in the shipped
  ELF. The port's `BEN10_GAME_PRINT=1` (src/diagnostics/game_debug_print.cpp)
  replaces it with a native printf, which showed the movie player's own
  messages: `CBinkPlayer::playing full screen movie`, `File Found
  ESRB.BIK`, `CBinkPlayer::Play(ESRB.BIK)`.
- `BEN10_TRACE_CALLS=0xADDR,...` (src/diagnostics/call_trace.cpp) logs the
  arguments and return value of up to 8 game functions; it was used on the
  player's init, the IOP module loader and `Play`.
- The causes came one after the other: each fix let the player go one step
  further and fail at the next. They are listed in s.4 in that order.

## 3. The movie player

- `CBinkPlayer` init (`FUN_00118320`) sets the "ready" flag
  (`[0x0021E058] = 1`) only if `sceSifAllocIopHeap(0x2000)` succeeds and
  `FUN_001b2730` succeeds. Without the flag, `Play` (`FUN_00118508`, called
  from the script function `FUN_0017cdb0`) returns at once: the movie is
  skipped.
- `FUN_001b2730(tracks, cid, iopBuffer, flags)` sends the player's own IOP
  module, embedded in the ELF (EE `0x00249580`, 0x1C08 bytes), to the IOP
  heap block with `sceSifSetDma`, and loads it with
  `sceSifLoadModuleBuffer(iopBuffer, 4, args)`. The two arguments are the
  SIF command number in decimal (`"1"` in the game) and a cold-init flag
  (`"0"` when bit 0x10 of `flags` is set, as in the game; `"1"` would make
  the module call `sceSdInit(0)`, which resets the SPU2 under the sound
  driver). The EE registers a SIF command handler (`0x001B23C8`) for the
  same command number.
- The module (name TBD; 0x1C08 bytes, imports libsd, sifcmd, sifman,
  thbase, thsemap, intrman, cdvdman, ioman, sysclib) is the movie's
  sound side. Its `start(argc, argv)` checks `argc == 3`, sets up SIF
  commands, creates a thread and stays resident. Its command handler
  (`.text+0x1C0`) takes the opcode at `+0x0C` of the packet:

  | opcode | what it does (fields from `+0x10`) |
  |---|---|
  | 0 | stream parameters (four words), wakes the thread |
  | 1 | file name pointer (an IOP address): the thread opens the file |
  | 2 | one word: the thread closes/stops (name TBD) |
  | 3 | period of its alarm, in microseconds (at most 6,000,000) |
  | 4 | audio on/off for a core: on = `sceSdSetTransIntrHandler`, clear the 0x1000-byte buffer (`_wmemset`), `sceSdBlockTrans(core, 0x10, buffer, 0x1000)`; off = BVOL 0, `sceSdBlockTrans(core, stop)` |
  | 5 | volumes: MVOL L/R now, BVOL L/R at the next transfer interrupt (-1 = unchanged) |

  It sends the EE: opcode 3 once it is ready, opcode 4 from its alarm, and
  from its transfer interrupt handler (`.text+0x6C`) opcode 5 `{core,
  IOP address of the half to refill}`: bit 24 of `sceSdBlockTransStatus`
  says which half is playing, and the EE (`0x001B2218`) sends the other
  half's 0x800 bytes of sound with `sceSifSetDma`.

## 4. The causes, in order

1. **IOP heap exhausted.** ps2xIOP served `sceSifAllocIopHeap` from a
   fixed 832 KB region above the modules, never reused freed blocks, and
   it was full; the player's 0x2000-byte request got 0. Patch 0078: one
   arena for modules and allocations, first fit.
2. **`sceSifLoadModuleBuffer` read EE memory.** The address it gets is an
   IOP address (the EE has already sent the module there). It found no
   ELF and returned -1. Patch 0079: read the image from IOP RAM.
3. **Wrong `start` arguments.** ps2xIOP called the module's entry with
   (argument byte count, raw bytes) instead of `(argc, argv)`. The module
   saw argc 4, returned 1 (do not stay resident) and was gone. Patch 0080.
4. **EE to IOP SIF commands went nowhere.** The runtime's EE
   `sceSifSendCmd` read its fifth and sixth arguments from the stack (the
   EE ABI passes them in `$t0`/`$t1`), and ps2xIOP kept no command
   handlers, so the module never got a command. Patch 0081: the EE side
   reads the right registers, copies the extra data to IOP RAM, and the
   packet goes to the handler the IOP module registered.
5. **`_wmemset` wrote four times too much.** sysclib's `_wmemset` and
   `_wmemcopy` take their size in bytes; ps2xIOP used it as a word count.
   Clearing the 0x1000-byte audio buffer wrote 16 KB, over the module
   itself, which never reached `sceSdBlockTrans`. Patch 0083. None of the
   eight disc modules imports these two functions.
6. **No PCM input in the SPU2.** The port's native libsd answered
   `sceSdBlockTrans` with "not modelled". Now (s.5) it streams the buffer
   into the core's input.
7. **The read requests stopped after two.** The EE reads the movie file
   through the IOP module, 4 KB at a time (opcode 0 `{file handle = LSN |
   0x80000000, EE destination, IOP buffer, 4 KB block number}`; the module
   reads two sectors with `sceCdRead` and sends them back as the extra
   data of its reply). The first two requests go out with `sceSifSendCmd`;
   after that the player's read-completion handler (around `0x001B21C4`)
   sends the next one from interrupt context with `isceSifSendCmd`
   (`0x001C7A30`), which was still game code: it built the packet and sent
   it with `isceSifSetDma`, a plain copy that no IOP handler sees. The
   player's open function (`0x001A9120` loop) waited for that read
   forever. `ben10_poe.toml` now binds `0x001C7A30` to the runtime's
   `sceSifSendCmd` too (it does not block, so it serves both).

## 5. The cores' PCM input (sceSdBlockTrans)

- **libsd** (src/iop/libsd_native.cpp): `sceSdBlockTrans(core, 0x10 =
  write | loop, buffer, size)` plays the buffer as two halves, forever.
  When a half starts, its frames are read from IOP RAM into the core's
  input queue, the module's transfer interrupt handler is called, and the
  next boundary is scheduled `frames * 768` IOP cycles later (one frame
  per SPU2 tick). The boundaries are timed native callbacks, a hook added
  by patch 0082. `sceSdBlockTransStatus` returns the half in progress in
  bit 24 and its address in the low 24 bits; mode 2 stops the transfer
  and returns where it was. A cold `sceSdInit` stops it too.
- **Layout of a half**: blocks of 0x200 bytes of left samples followed by
  0x200 bytes of right samples (256 frames per block), the SPU2's input
  format; a 0x800-byte half is 512 frames, 10.7 ms.
- **Model** (src/audio/spu2): each core has a queue of up to 4096 stereo
  frames, one played per tick, scaled by BVOL (sound data input volume)
  and sent by MMIX bits 0x80/0x40 (dry L/R) and 0x20/0x10 (wet L/R)
  (PCSX2 spu2sys.cpp REG_P_MMIX). On the hardware the input sits in sound
  RAM at 0x2000-0x27FF; nothing in the game reads it back, so the model
  keeps it apart.
- **Tests**: tests/audio/test_spu2_model.cpp `Spu2Input.*` (BVOL and the
  gates, the empty queue, the capacity).

## 6. Result

Linux debug build, 2 cores, `BEN10_GAME_PRINT=1`, 2026-12-02:

- Before: `CBinkPlayer::playing full screen movie` and nothing else; the
  game went on without the movie (before the fixes of s.4) or, part way
  through them, stayed on a black screen in the movie.
- After: the player prints `Play(ESRB.BIK)`, `Playing...`, `Stopping...`,
  `Stopped`, then the same for `Legal.BIK` and `CN.BIK`: the logos run to
  their end one after the other. The module's audio transfer runs (one
  refill request from the IOP every 10.7 ms of SPU2 time, answered by the
  EE), the EE's read requests continue to the end of each file.
- The picture stays black and the audio halves the EE sends are all zero
  in this build: the movies run at 3-4 frames per second here (the
  player prints `Dropped Frame` for nearly every frame). Whether the
  picture and the sound come out at full speed is not known yet.
- Disc data: all 69 Bink files in `GAME.WAD` are 640x448 with one audio
  track (header fields at +0x14/+0x18 and +0x28).
- Tests: `ben10_audio_tests` 17/17 (two new `Spu2Input` tests).

## 7. Open

- Picture and sound at full speed (the maintainer, on Windows). If the
  picture stays black there too: how the player puts its frames on the
  screen (name TBD) is not studied yet.
- The module's alarm (IOP to EE opcode 4, period set by EE opcode 3) was
  not seen in the Linux runs; what the EE does with it is not known.
- Opcodes 0 and 2 of the module and the EE handler's opcodes are named
  from their code only, not from any symbol.
