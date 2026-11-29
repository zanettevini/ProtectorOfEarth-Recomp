# 22: why the game is silent, and the audio driver ALASD

## 1. The question

The game plays without sound (KNOWN_ISSUES B17). Native audio is the next
piece of work (decision D17 update). Why is it silent, what does the
game's audio driver `ALASD.IRX` do, and what does a native replacement need
to provide?

## 2. How it was studied

- `tools/analyzer/irx_imports.py --annotate` on an `llvm-objdump
  --triple=mipsel -d -r` listing of `ALASD.IRX` (import names from a PS2SDK
  checkout), and the module's `.rodata`/`.data` with their relocations.
- A new diagnostic override, `src/diagnostics/alasd_trace.cpp`
  (`BEN10_TRACE_ALASD=1`): it wraps the EE function that sends ALASD's RPC
  calls and logs every call, every batched command and the reply word.
  One Linux run from boot to the first level.
- The generated C++ of the EE functions around the RPC call (their
  disassembly comments).
- Only addresses, sizes, layouts and roles are written here, not the
  module's code.

## 3. Why there is no sound

1. ALASD is the game's sound driver. It runs in the IOP interpreter
   (temporary debt T1) and drives the sound chip, the SPU2, only through
   Sony's `LIBSD.IRX`, which is interpreted too.
2. libsd writes the SPU2's registers (`0x1F900000`-`0x1F9007FF` in IOP
   space). PS2Recomp's IOP memory keeps those writes in a plain map of
   hardware registers: **nothing models the SPU2**, so nothing turns the
   voices into samples.
3. PS2Recomp's own audio backend only serves a different sound driver
   (Sony's `sdrdrv`, RPC SID `0x80000701`) with a heuristic sample player;
   this game never uses that SID.

So every sound command the game sends is accepted and runs (ALASD's init
succeeds, voices and streams are allocated, sound banks are loaded into
the port's SPU2 RAM model, `src/audio/spu2_memory.cpp`), but no audio is
ever produced. On Linux under `xvfb` the host has no playback device
either (raylib logs "Failed to initialize playback device"); that is the
test machine, not the cause.

A string seen earlier, `ALASD: alMemAlloc[%s] failed [%d/%d]`, is only a
message in ALASD's `.rodata`; the trace shows the init and every memory
request succeeding (s.6).

## 4. ALASD at a glance

- Name `Argonaut_Audio_Driver`, version 4.06, built 26 Sep 2006 (strings
  in the module). `.text` 0x4F94 bytes, `.bss` 0x2540.
- Imports: sysmem (`AllocSysMemory`, `QueryMaxFreeMemSize`...), intrman,
  sifman, sifcmd (RPC server), stdio, sysclib, thbase, thsemap, timrman (a
  hardware timer), libsd, and `CDArb:4` / `CDArb:6` (findings/17 s.4).
- RPC server: SID `0x01212121`, registered by its RPC thread
  (`.text+0x190C`), handler at `.text+0x17F8`, receive buffer at
  `.bss` `0x5530`, reply buffer `0x51F0` (0x340 bytes).
- State: one 0x140-byte block allocated from its own IOP heap at init
  (pointer in `.data` `0x5118`); +0xB8 = the reply buffer.
- A 10 ms tick: init starts a thread and a hardware timer
  (`.text+0x49A0`, period = argument x 1000 us, called with 10). The timer
  handler (`.text+0x4798`) signals the thread (`.text+0x47F0`), which per
  tick: serves the audio streams (`.text+0x1110`), updates the voices
  (`.text+0x43A4`, which calls `.text+0x3F08` per voice), then sends each
  SPU2 core's pending parameter list with `sceSdProcBatchEx`
  (`.text+0x25C8`). The time spent goes to reply +0x0C.

## 5. The RPC protocol (SID `0x01212121`)

Handler `.text+0x17F8`: RPC function numbers 0-16 call an entry of a
17-entry table (`.data` `0x5124`, 8 bytes per entry: function, name) with
the receive buffer as the only argument. Function 17 (0x11) is a batch:
the buffer holds entries `(u16 command, u16 length in halfwords, payload)`
run one after another while the command is below 17; the end marker's
payload is a word stored in reply +0x08 when non-zero (the EE sends a
counter). The reply buffer always comes back (0x340 bytes); single results
go to reply +0x34 (and +0x38).

| # | Name (from the table) | Entry | What it does (read so far) | Seen in the trace |
|---|---|---|---|---|
| 0 | Init | `.text+0x0` | args: u16 flags (bit: libsd already initialised), IOP heap size, a word kept at state+0xE4. Allocates its IOP heap (QueryMaxFreeMemSize, AllocSysMemory), creates the two heaps (s.6), sets up libsd and the two SPU2 cores, the voice and stream pools, the tick | once at boot: heap 0x48000 |
| 1 | Quit | `.text+0x20C` | stops the tick, frees everything | no |
| 2 | MemAlloc | `.text+0x2A8` | (heap, size, a word) -> address | yes |
| 3 | MemGetState | `.text+0x37C` | (heap) -> two words (s.6) | yes |
| 4 | MemSetDirection | `.text+0x2F8` | (heap, direction): allocate from the bottom or the top | yes |
| 5 | MemGetDirection | `.text+0x334` | (heap) -> direction | no |
| 6 | MemRestore | `.text+0x3E4` | (heap, direction, two words): put a heap back to a saved state (the EE frees a level's sounds this way) | yes |
| 7 | VoiceAlloc | `.text+0x48C` | takes a voice from the free list (state+0xC4); returns its IOP address as the handle | 48 at boot (the 2 x 24 SPU2 voices) |
| 8 | VoiceFree | `.text+0x504` | returns a voice to the free list | no |
| 9 | StreamAlloc | `.text+0x540` | (0) takes a stream from state+0xD4, (1) a voice plus an IOP buffer (`.text+0x3D90`); returns a handle | 4 at boot |
| 10 | StreamFree | `.text+0x618` | the reverse | no |
| 11 | SetVoice | `.text+0x690` | (handle, u16 change mask, u16 voice flags, fields): stores the changed fields in the voice and marks them for the next tick (s.7) | yes, the only batched command seen |
| 12 | SetReverb | `.text+0x7E4` | per core (0/1): effect mode, depth, delay, feedback; applied at the next tick | no |
| 13 | Transfer | `.text+0x8DC` | `sceSdVoiceTrans` (IOP RAM to SPU2 RAM) | no |
| 14 | MasterVol | `.text+0x988` | `sceSdSetParam` of the master volume | no |
| 15 | BlockTrans | `.text+0x9E8` | `sceSdBlockTrans` (the cores' PCM input) | no |
| 16 | BlockVol | `.text+0xA8C` | `sceSdSetParam` of the PCM input volume | no |

"No" means: not sent between boot and the first level in that run, not
"never".

The EE side (`SLUS_216.61`):

- `FUN_001ebe08` binds the client (client data `0x00234958`).
- Two send buffers of 0x2000 bytes at `0x0027CB40` (current index in
  `0x00234980`, bytes used in `0x0023498C`, entry count in `0x00234988`).
- `FUN_001eb928(command, data, bytes)` appends one batch entry.
- `FUN_001eb840(data, bytes)` copies the arguments of a direct call to the
  buffer; `FUN_001ebb00` sends what is pending first.
- `FUN_001eb9f0(function, mode)` waits for the previous call, adds the
  end marker for function 0x11 (with the counter at `0x00234950`), calls
  `sceSifCallRpc` (receive buffer `0x00280B40`, 0x340 bytes; mode 1 = do
  not wait, used for batches), then switches buffers.
- `FUN_001eb900` reads the result word of the reply.
- Callers by function number: Init from `FUN_001ebe08`; MemAlloc from
  `FUN_002087f0`; the batch flush from `FUN_001ec9e8`; the others from
  `FUN_001ec228`, `FUN_001ec4c8`, `FUN_001ec7e8`, `FUN_001ecf08`,
  `FUN_001ed018`, `FUN_00208908`-`FUN_00208ad8`.

## 6. Memory

- Two heaps (`.bss` `0x75B0`, 0x1C bytes each): heap 0 = SPU2 sound RAM
  from `0x5010` to `0x200000`; heap 1 = IOP RAM, the block allocated at
  init (heap 1 is also where ALASD's own state comes from).
- The EE manages sound memory itself through MemAlloc / MemSetDirection /
  MemRestore, then loads the sound banks with CDARB reads of kind 2 (SPU2
  RAM, findings/17 s.7) to the addresses it was given. In the first run:
  MemAlloc(0, 0x20800) -> `0x15010`, the first bank's address seen in
  findings/17 s.7.
- MemGetState(heap) answers two words: for heap 0 the lowest free address
  and the top (`0x15010`, `0x1E0000` after the stream buffers were taken);
  for heap 1 IOP addresses (`0x1CE080`, `0x1EE280`).

## 7. Voices, streams and the tick

- A voice handle is the IOP address of a voice record (0xB4 bytes apart) (the EE
  only passes it back). A record can drive one or two SPU2 voices
  (+0x10 and +0x14: two for stereo, voice flag bit 0).
- SetVoice (batched): +0x00 handle, +0x04 change mask, +0x06 voice flags
  (stored at record +0x92), then the fields:
  - mask 0x01: volumes (+0x0A, 4 bytes: left and right)
  - mask 0x02: pitch (+0x08)
  - mask 0x04: envelope (+0x0E, +0x10: the SPU2's ADSR1/ADSR2)
  - mask 0x08: start: sample address and loop/stream data (+0x14..+0x24)
  - mask 0x10: key on; 0x20: key off; 0x40: a release; 0x80: +0x12
    (signed; name TBD)
  The first in-game commands use mask 0x1B (volume, pitch, start, key
  on): four stream voices (music or ambience, voice flags 0x13 and 0x17,
  stereo; their handles are the StreamAlloc results) sent again every
  ~190 flushes, and single sounds (flags
  0x10).
- The tick turns the marked fields into SPU2 parameters: each hardware
  voice keeps a small cache of its registers and appends only changed ones
  to its core's list (`.text+0x2C0C`: entries of libsd's batch format,
  command 1 = `sceSdSetParam`, 3 = `sceSdSetAddr`, with parameter codes
  0x0000 VOLL, 0x0100 VOLR, 0x0200 PITCH, 0x0300 ADSR1, 0x0400 ADSR2,
  0x2000 SSA, 0x2100 LSAX); volume changes become SPU2 volume slides
  (`.text+0x23FC`, modes 0x8000-0xB000 with a rate); key on/off and the
  end flags (ENDX) go through the switch registers. `sceSdProcBatchEx`
  sends each list.
- Streams (`.text+0x1110`, `.text+0x3398`, `.text+0x31E0`): ALASD asks
  CDARB for disc data with `CDArb:6` (kind 8 = into its IOP buffer), then
  moves it to SPU2 RAM with `sceSdVoiceTrans` (double buffering in SPU2
  RAM). Not read in detail yet.
- The reply buffer is also a status block: +0x0C the tick's duration;
  from +0x3C one 12-byte record per hardware voice (ALASD writes 0xFFFF in
  +0x04 when a voice is freed, 0 when it ends); from +0x27C the record
  pointers of the stream voices. Which EE code reads these is open.

## 8. What a native replacement needs

All of this is the port's own code, not an interpreter:

1. **An SPU2 model** (the sound chip): 2 cores x 24 voices, ADPCM decoding
   from the port's SPU2 RAM, pitch, the ADSR envelope, volume and volume
   slides, key on/off, loop and end flags, the cores' reverb, mixed to
   48 kHz stereo and played through the host's audio device.
2. **libsd as a native API** on that model: the calls ALASD makes
   (`sceSdInit`, `SetParam`/`GetParam`, `SetSwitch`/`GetSwitch`,
   `SetAddr`/`GetAddr`, `SetCoreAttr`, `ProcBatchEx`, `VoiceTrans`,
   `BlockTrans`, the effect calls).
3. **ALASD as a native service**: the 17 functions and the batch, the
   voice and stream records, the 10 ms tick, the reply status block, the
   streams read from `GAME.WAD` directly (as the EE's reads already are,
   findings/17 s.7), answering the EE's `sceSifCallRpc` for SID
   `0x01212121` (or replacing `FUN_001eb9f0`, as was done for CDARB).

When that works, `LIBSD.IRX`, `ALASD.IRX` and `CDARB.IRX` no longer need
to run in the IOP interpreter (debt T1 for audio).

## 9. Open

- The stream service in detail (`.text+0x1110`, `.text+0x3398`,
  `.text+0x31E0`, `.text+0x362C`) and SetVoice's start fields (+0x14..+0x24).
- SetReverb, Transfer, BlockTrans, MasterVol, BlockVol: not seen yet; a
  trace of more of the game will tell.
- Which EE code reads the reply's status block (+0x3C records, +0x27C).
- Mask 0x80's field (+0x12).
