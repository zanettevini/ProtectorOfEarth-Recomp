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
- Stack samples of the running game with gdb (`thread apply all bt`,
  25 samples during a movie) showed where the game thread spent its time
  (cause 9). Screenshots: raylib's F12 key, sent with xdotool to the port
  running on Xvfb.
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
8. **The player's clock stood still.** Its millisecond timer
   (`0x001B3790`) is COP0 Count / 294,912 (Count runs at the EE clock;
   it adds 0x38E4 ms when Count wraps). The recompiler translated
   `MFC0 Count` as a read of a context field nothing ever advanced.
   Patch 0084: Count reads the EE scheduler's cycle counter.
9. **Waiting for the next frame took far too long in PS2 time.** The
   player's frame loop (`FUN_00117960`, from `0x001179D0`) asks the Bink
   wait function (`FUN_001aa828`, name TBD; 1 = the next frame is not due
   yet) up to 50,000 times without yielding. Each turn is a few hundred
   EE cycles on the PS2 but the generated code charges only the
   scheduler's 8 cycles per call, so the PS2 clock (the timer, VBlank, the
   IOP and its sound) crawled while the host spun: on Linux 21 of 25 stack
   samples of the game thread were in this loop, and the movies ran at a
   few frames per second with choppy sound (the maintainer saw the same on
   Windows: black picture, audio at a very low rate). The port's override
   `src/overrides/bink_wait.cpp` charges 73,728 EE cycles (0.25 ms) for
   each "not yet" (`BEN10_BINK_WAIT_STEP`), the way `draw_wait.cpp` does
   for the frame-DMA wait (findings/20 s.8). The scheduler still holds
   each VBlank until its real-time deadline.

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

Linux debug build, 2 cores, `BEN10_GAME_PRINT=1`:

- Before (2026-12-01): `CBinkPlayer::playing full screen movie` and the
  game went on without the movie.
- With causes 1-7 fixed (2026-12-02): the logos ran to their end, but at
  3-4 frames per second, black (the player printed `Dropped Frame` for
  nearly every frame) and silent.
- With 8 and 9 fixed (2026-12-03): `Play`, `Playing...`, `Stopped` for
  `ESRB.BIK`, `Legal.BIK`, `CN.BIK`, `D3.BIK` and `HVSIntro.BIK`, no
  `Dropped Frame`. Screenshots of the port show the ESRB screen, the legal
  text and the Cartoon Network logo animation. The sound output
  (`BEN10_AUDIO_DUMP`) has the logos' sound from the Cartoon Network logo
  on; in 28 s of it, 84 of 2,800 10-ms windows are silent, in two
  stretches (0.3 s and 0.5 s) at the joins between movies.
- Disc data: all 69 Bink files in `GAME.WAD` are 640x448 with one audio
  track (header fields at +0x14/+0x18 and +0x28).
- Tests: `ben10_audio_tests` 17/17 (two new `Spu2Input` tests); ps2xTest
  455/455 (a new code generator test for Count).

## 7. Open

- The story cutscenes and the Windows build (the maintainer).
- How the player puts its frames on the screen (textured sprites, seen
  in stack samples) is not studied.
- Other busy-wait loops in the game may undercount PS2 time the same way
  (cause 9); a general fix would charge each generated block its real
  cycle cost.
- The module's alarm (IOP to EE opcode 4, period set by EE opcode 3) was
  not seen in the Linux runs; what the EE does with it is not known.
- Opcodes 0 and 2 of the module and the EE handler's opcodes are named
  from their code only, not from any symbol.

## 8. After the last intro movie: the module's stop and unload

- Seen: with the movies playing (s.6), the game stopped on the last frame
  of the last intro movie (`HVSIntro.BIK`), with either sound driver;
  pressing a button during a movie stopped it on that movie. The log ended
  with `CBinkPlayer::Shutting Down...`, `Stopping...`, `Stopped`.
- Found with gdb stack samples of the game thread: it looped in the
  delay loop at 0x001C9CB0 of 0x001C9BF0, the module loader's bind
  (`sceSifBindRpc` on SID 0x80000006, retried until the server answers).
  The player's shutdown (0x001B2AF8) stops and unloads its IOP module
  with 0x001C9F88 (`sceSifStopModule(id, arg_len, args, &result)`,
  loader function 7) and 0x001CA190 (`sceSifUnloadModule(id)`, function
  8), and both bind the loader first. The loader is in the IOP ROM and is
  never published: the runtime loads modules itself, and only the two load
  entry points were bound (ben10_poe.toml, findings/15 s.9, where this
  exact spin was predicted). Before the movies played, the shutdown never
  got that far.
- Fix: `src/overrides/iop_module_unload.cpp` replaces both functions.
  Stop calls `PS2Runtime::stopIopModule` (ends the module's threads,
  removes its RPC servers and exports, forgets it) and writes the result;
  unload returns the id (the runtime's stop already unloaded it). The
  shutdown ignores both results.
- Result (Linux): the game goes on after the last movie to the memory
  card check, the title screen, the menus and the first level
  (`[iop-module] stop id=9 -> stopped`, `unload id=9`; the module is
  loaded again later, id 10, and unloaded the same way). Skipping the
  movies with Start/Cross: each skip stops and unloads the module, and the
  run reaches the first level in under three minutes.

## 9. The cutscenes' colours: PINTEH

- Seen (maintainer, Windows, the first level played through): the story
  cutscenes play smoothly but with odd colours, "like a CRT TV filter".
  The same is in the Cartoon Network logo captured on Linux by the
  paraLLEl-GS mirror ([27](27-parallel-gs-mirror.md)): vertical stripes
  across the whole picture, in steps of two screen pixels (one movie
  pixel, the movie is drawn at twice its width): one grey, one coloured
  (for example 136,136,136 next to 112,80,104).
- The CPU GS and paraLLEl-GS draw the same stripes, so the frame was wrong
  before the GS: in the movie player's own colour conversion. Grey every
  other pixel means one pixel of each pair got no chroma.
- The conversion: three functions, 0x001B59D0, 0x001B5D40 and 0x001B6170
  (one per output format; the last packs 16-bit pixels with PPAC5), the
  only MMI-heavy code near the movie player. They use 20 kinds of MMI
  operation; ten of them had no instruction test. Reading the
  translations: PS2_PINTH and PS2_PINTEH (the runtime's macros) unpacked
  the low (PINTH) or high (PINTEH) four halfwords of both registers. On the
  EE, PINTH interleaves rt's lower halfwords with rs's **upper** ones, and
  PINTEH takes the **even** halfwords of both (PCSX2 `MMI.cpp`). The
  conversion uses PINTEH to pair each chroma value with its two pixels.
- Fix: patch 0086 (both macros). New end-to-end tests `EeTest.Pinth` and
  `EeTest.Pinteh` failed with the old macros (PINTEH gave the upper
  halfwords: `{2004, 1004, 2005, 1005, ...}` for `{2000, 1000, 2002,
  1002, ...}`) and pass with the new ones; ctest 123/123.
- Only the movie functions above use PINTH/PINTEH in the executable.
- Result (Linux): the intro movies' frames have smooth colours, no
  stripes (a row through the button-press shot changes gradually, where
  before it alternated grey and colour every movie pixel). Not yet checked
  on Windows, nor in the story cutscenes there.

## 10. The IPU is not used

- Question: the executable links Sony's libipu and resets the IPU DMA
  channels when the player starts ("Resetting toIPU and fromIPU DMA
  channels", findings/09); does the player decode with the IPU?
- Measured on Linux (debug build): breakpoints on the runtime's IPU
  register branches (writes and reads of 0x10002000-0x10002030, in
  `PS2Memory::writeIORegister` and `readIORegister`) with a hit counter,
  through the five intro movies: no hit. Without IPU commands the IPU does
  nothing, and the runtime models no more than those registers, yet the
  movies show the right picture.
- So the Bink frames are decoded by the game's own code (EE and VU), and
  the "IPU / MPEG" item of the README board is "not used" (left out of the
  count, named in its "Not counted" line).
- Not measured: the story cutscenes and the in-level movies; the same
  player plays them, so the same is expected.
