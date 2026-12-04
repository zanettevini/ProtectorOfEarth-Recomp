# 26: ALASD, the game's sound driver, as the port's own code

## 1. The question

Decision D18 planned native audio in three layers: the SPU2 model
([23](23-spu2-model-and-native-libsd.md)), libsd as native functions (23),
and the sound driver ALASD as a native service (step 3). Until now ALASD.IRX
ran in the IOP interpreter (debt T1). What does the whole module do, in
enough detail to rewrite it, and does the rewrite drive the SPU2 the same
way?

## 2. How it was studied

- An `llvm-objdump -d -r` listing of `ALASD.IRX` with the import names
  (`tools/analyzer/irx_imports.py --annotate`), read function by function;
  [22](22-audio-alasd.md) had the outline (the RPC table, the tick, the
  status block).
- The module's `.data` (the RPC table and the version word) and `.rodata`
  (its strings).
- The comparison: the same boot run with the interpreted module
  (`BEN10_NATIVE_ALASD=0`) and with the native one, every libsd call logged
  (`BEN10_TRACE_LIBSD=all`), the two logs compared call by call (s.7).
- Only offsets, sizes, layouts and behaviour are written here; the module's
  code is not.

## 3. The records

| Record | Size | Where | What it holds |
|---|---|---|---|
| heap | 0x1C | `.bss` 0x75B0 (SPU2 RAM), 0x75CC (IOP RAM) | bottom, current bottom, top, current top, id, direction (1 = allocate from the bottom) |
| state | 0x140 | the first 0x140 bytes of heap 1 (`.data` 0x5118 points to it) | the two cores (+0x00, +0x5C), the reply pointer (+0xB8), the record lists (+0xC4 free voices, +0xCC voices in use, +0xD4 free streams, +0xDC streams in use), Init's flag word (+0xE4), the tick thread, timer and semaphore (+0xEC-+0x118), the stream serial (+0x11C), the disc request queues (+0x120 pending, +0x12C free) and their semaphore (+0x138) |
| core | 0x5C | in the state | magic `0xFEEDFACE`, the free and busy lists of hardware voices (+0x04, +0x0C), a lock count (+0x14: no flush while an RPC runs), the core number (+0x18), the keyed-on, key-on-due and key-off-due masks (+0x1C, +0x20, +0x24), effect flags and the reverb-send voice mask (+0x28), and on core 0 the transfer thread's queues (+0x2C done, +0x38 free, +0x44 to do) and semaphores (+0x50, +0x54) |
| hardware voice | 0x84 | 24 per core, from heap 1 | the voice and core numbers, a cache of the registers last sent (volumes, pitch, ADSR, SSA, LSAX), the volume targets and slide states, the last ENVX and NAX, and a list of up to 8 libsd batch entries (+0x24 count, +0x28 entries) sent with `sceSdProcBatchEx` at the next flush |
| voice | 0xB4 | 48, from heap 1 | the EE's handle is its IOP address. Type word at +0x08: `VVCE` (plain voice), `VVCS` (stream, with an IOP ring of 0x8000 bytes from heap 1 and an SPU2 ring of 0x4000 bytes from heap 0), `VVCA` (a stream made from a plain voice, with its own buffers). Its one or two hardware voices (+0x10, +0x14), the two rings (+0x18, +0x38), runtime flags (+0x58), a state (+0x5C: 0 idle, 1 started, 2 keyed on, 3 keyed off), the sample address and size (+0x64, +0x68), the changes waiting for the tick (+0x90) and the values the EE set (+0x92-+0x9E) |
| reply | 0x340 | `.bss` 0x51F0 | the RPC reply and status block (s.5) |

## 4. What each part does

- **Init** (RPC 0, `.text+0x0`): takes an IOP block of the size asked
  (limited by `QueryMaxFreeMemSize`) as heap 1; heap 0 is SPU2 RAM from
  0x5010 to 0x200000. Cold-initialises libsd when its flag halfword is 0.
  Per core (`.text+0x1A28`): 24 hardware voices with their current
  volumes and pitch read back and ADSR 0x1AFF/0x1FC7 written; master volume
  0x3FFF, PCM input and effect volumes 0; core 1 takes core 0's output
  (AVOL 0x7FFF) and gets a 128 KB effect area at the top of SPU2 RAM with
  effects on; core 0 gets no effect area. Then the 48 voice records (the
  first N, N = Init's second halfword, are streams), the disc request nodes
  (4 per stream) and the 10 ms tick.
- **The RPC handler** (`.text+0x17F8`): functions 0-16 from the table at
  `.data` 0x5124; any larger number is a batch of
  `(u16 command, u16 length in halfwords, payload)` entries. Each call holds
  the cores' lock and the tick off.
- **SetVoice** (11): stores what the EE set and marks it for the tick. A
  start (mask 0x08) needs a size and a valid third word, or the whole call
  is ignored. Quirk kept: both envelope halfwords are stored at +0x9A, so
  the second becomes ADSR1 and ADSR2 is never set from the EE.
- **The tick** (`.text+0x47F0`): skipped while an RPC runs. Disc reads that
  completed are handed to their streams (`.text+0x1110`); every voice and
  stream in use is updated (`.text+0x43A4`, per record `.text+0x3F08`);
  each unlocked core is flushed (`.text+0x25C8`).
- **The per-voice update**: a start takes one hardware voice (two for a
  stereo stream; the preferred core first, `.text+0x1F74`), and sets SSA
  and LSAX (a stream loops over its SPU2 ring; a one-shot sound gets LSAX
  0x5000, silence, unless it loops). Volume changes on a voice not playing
  go straight into its batch; on a playing voice they become volume slides
  computed at each flush (`.text+0x23FC`, rates from `.text+0x23B4`). Key
  on sets the core's key-on mask; a stream starts paused (pitch 0) until
  its SPU2 ring is full. Key off sets the key-off mask and LSAX 0x5000.
  Mask 0x80 turns a voice's reverb send on or off (core 1 only).
- **The flush**: the finished ring transfers, the PCM input position
  (`sceSdBlockTransStatus`) into the reply, key off, then per busy
  hardware voice the volume slides, its batch (`sceSdProcBatchEx` with the
  voice's mask), and its ENVX and play position into the status block;
  then effect volume, effect attributes, reverb send masks, key on.
- **Streams**: the EE gives a disc byte position and size. When half the
  IOP ring is free, ALASD asks CDARB (`CDArb:6`) for 16 KB; when it
  arrives, the ADPCM blocks that will land at the start and the end of the
  SPU2 ring get the loop-start and loop-end flags (the last data gets
  "end"); then a transfer thread copies the ring to SPU2 RAM with
  `sceSdVoiceTrans`, and the tick follows the voice's NAX to know how much
  was played. An underrun pauses the voice until the ring is full again.
- **The other functions**: MemAlloc / MemGetState / MemSetDirection /
  MemGetDirection / MemRestore manage the two heaps; VoiceAlloc,
  VoiceFree, StreamAlloc, StreamFree move records between the lists;
  SetReverb (12), Transfer (13, `sceSdVoiceTrans`), MasterVol (14),
  BlockTrans (15) and BlockVol (16) pass straight to libsd.

## 5. The reply's status block

| Offset | Content |
|---|---|
| +0x00 | version 0x0406 |
| +0x08 | the batch's end marker word (the EE's counter) |
| +0x0C | the tick's duration in ms (0 unless Init's flag 0x20 starts a 1 ms timer) |
| +0x10, +0x14 | each heap's size |
| +0x18, +0x1C | each heap's free bytes |
| +0x20, +0x24 | each core's `sceSdBlockTransStatus` |
| +0x34, +0x38 | the last function's results |
| +0x3C | 48 records of 12 bytes, one per hardware voice (core x 24 + voice): the voice record's address; a halfword ENVX (0xFFFF just keyed on, 0 ended) with bit 18 of the word set while disc data is on the way; the play position (NAX past SSA, x 4096 / size) |
| +0x27C | 48 words: the record address of every started voice, by record index |

## 6. The native driver

`src/iop/alasd_native.cpp` (D18 step 3) is the same driver in C++, with
the same allocators (handles are IOP addresses in its heap, laid out as
in the original), the same list orders and the same libsd calls in the same
order. It serves SID 0x01212121 through a native RPC server (patch 0085), which
the IOP side asks before the interpreted module's server, so ALASD.IRX
stays loaded but idle (its tick starts only from its Init). The driver
calls the native libsd directly (`src/iop/libsd_api.h`). Its buffers
stay in IOP RAM as in the original (the EE writes sample data there by SIF
DMA, and `sceSdVoiceTrans` reads from there). Disc data comes from
`NativeImportCall::readDisc` (patch 0085) instead of CDARB. Two timing
differences, both within one tick: a disc read completes at once and is
handed over at the next tick; the transfers of the transfer thread run at
the end of the tick.

`BEN10_NATIVE_ALASD=0` keeps the interpreted module;
`BEN10_TRACE_ALASD_NATIVE=1` logs its RPC calls and disc requests.

## 7. Result

Two runs of the same scripted session on Linux (Xvfb, keys sent with
`xdotool` only after the intro movies: the notices, the title screen, the
menus, the first level's loading screen and about two minutes in the
level), one with `BEN10_NATIVE_ALASD=0` (the interpreted module), one with
the native driver, every libsd call logged:

| Calls | Interpreted | Native |
|---|---|---|
| `sceSdProcBatchEx` | 367 | 367 |
| `sceSdSetSwitch` (key on / off, effect sends) | 155 | 155 |
| `sceSdSetParam` | 148 | 148 |
| everything that changes SPU2 state, in order, results left out | 1,299 calls | **identical, call by call** |
| `sceSdVoiceTrans` (stream data to SPU2 RAM) | 4,728 | 4,250 |

- The 1,299 calls compared are every libsd call except the polls
  (`sceSdGetParam` ENVX/NAX, `sceSdGetAddr`, `sceSdBlockTransStatus`),
  the stream transfers and the movie module's own block transfers, with
  each batch's entries included.
- The stream transfers differ only in how the four streams interleave
  (which stream's ring needs data first depends on the time each tick
  runs) and in how far each run got in its 450 s; per stream, the share
  is the same (ring 0: 1,966 / 1,768, ring 1: 2,280 / 2,050, ring 2:
  232 / 182, ring 3: 250 / 250).
- The sound output (`BEN10_AUDIO_DUMP`): the same level in each 10 s
  window up to the end of the movies (RMS 176, 144, 867, 374, 642 against
  177, 144, 867, 373, 642), then the same range in the menus and the level
  (the key presses land at different moments).
- The music streams play from the disc through the native path: four
  streams, 273 disc requests of 8 sectors (16 KB) or fewer at the end of a
  file.

While testing this, the game was found to stop after the last intro
movie with either driver: the movie player unloads its IOP module, and
the game's stop/unload calls spun binding the loader's RPC server. Fixed
by `src/overrides/iop_module_unload.cpp` ([25](25-bink-movies.md) s.8).

Untested: Windows; a full level with its combat sounds; the reverb send
(mask 0x80) and the voice-to-stream case (`VVCA`), which the session above
did not reach (no such call in either log).

## 8. Open

- The disc reads complete at once (s.6). If a stream ever needs the
  original's timing (the request's latency), `NativeImportCall::readDisc`
  can be given one.
- CDARB still serves the other IOP disc users; ALASD no longer goes
  through it.
- ~~`ALASD.IRX` is still loaded (the game loads it by name) and runs its
  start entry, but its RPC server is never called, so its tick never
  starts. Skipping the load would free its memory; not done yet.~~ Done,
  s.9.
- The movie module loads 0x1900 bytes lower in IOP memory than with the
  interpreted driver (the heap blocks are taken differently); nothing
  depends on that address.

## 9. ALASD.IRX no longer loaded

With the native driver, the game still loaded `ALASD.IRX` by name
(`sceSifLoadModule("cdrom0:\MODULES\ALASD.IRX;1")`) and the IOP
interpreter ran its start entry, although nothing called it afterwards.
PS2Recomp patch 0092 adds `registerNativeModule(name)`: the IOP subsystem
then gives a registered module an ID the way it does for its own HLE
modules (start result 0, reference-counted, stoppable) without loading
or starting the IRX. `alasd_native.cpp` registers `ALASD.IRX` next to its
RPC server; with `BEN10_NATIVE_ALASD=0` nothing is registered and the
IRX runs as before.

This is only safe for a module nobody links against: `ALASD.IRX` has no
export library (`tools/analyzer/irx_imports.py`: imports only), and none
of the game's other modules (CDARB, CDVDSTM, LIBSD, MCMAN, MCSERV,
MTAPMAN, PADMAN, SCREAM, SIO2MAN, STREAM, USBD, USBKB) imports from it.

Checked on Linux (2026-12-04): the log shows `[IOP:native]` for the
module and the game gets module ID 0x40000000 (the HLE range); from boot
to the first level the native driver's libsd calls (BEN10_TRACE_LIBSD=all,
state-changing calls, without results) are identical to the interpreted
driver's over the 310 calls both runs reached. The movie module and
the native driver's heap now sit in memory the IRX used to take.

