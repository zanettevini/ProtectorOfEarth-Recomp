# 76. Disc reads that stop the game thread

A 16 minute session on Windows at 60 fps had single long frames in SPACE
NEEDLE (level 24): 72, 55, 107, 87 and 123 ms at about 201, 202, 208, 221
and 224 s. This is what held the game thread there and what was changed.
A frame of 165 ms at about 81 s is another matter: the thread waited for the
renderer (`native::onVBlank`).

## 1. What the profile shows

The profiler (`BEN10_PROFILE`) stops the thread about 585 times a second and
notes where it is. Every sampled thread has a sampler of its own.

| Window (10 s) | Samples missing against the other threads | `NtReadFile` samples | Long frames |
|---|---|---|---|
| 20 (about 200 s) | 115, about 195 ms | 43 | 72, 55, 107 ms |
| 22 (about 220 s) | 132, about 225 ms | 8 | 87, 123 ms |
| the other 95 | 12 on average, 46 at most | 0 to 11 | |

- **Missing samples are time too.** `GetThreadContext` waits until the
  thread has really stopped, and Windows does not stop a thread in some
  parts of the kernel, a file read that waits for the disk among them. The
  sampler then waits as well, and the whole wait leaves one sample, at the
  return from the system call. The missing time is close to what the long
  frames lost (about 185 and 175 ms).
- **What is at the return.** The innermost address of the samples names the
  call: in `ntdll.dll`, system call 6 (`NtReadFile`). All of these samples are
  `PS2IopHostAdapter::readHostFile` <- `IopCdvd::readVirtualSector` <-
  `IopCdvd::readDisc` <- the tick of the native ALASD (findings/26): the
  music and ambience streams.
- **The other candidates.** In the two windows the only other system calls
  under the game's own work are `NtFreeVirtualMemory` and
  `NtAllocateVirtualMemory` (s.4), which every window has. No sample is in the
  log, the memory card, the save folder or an opened file.

So window 20 shows the disc reads directly. For window 22 (87 and 123 ms) it
is the likely cause, not a proven one: 8 samples of reads is more than in the
windows around it (1 to 3), but other windows have as many and no long frame.
`FUN_00120168`/`FUN_00121388`, which rise there too, are ordinary work per
frame (up to 332 samples in windows without a long frame) and are sampled as
running.

## 2. Why one read could take that long

ALASD asks for 16 KB at a time, every few hundred milliseconds per stream.
The port did the read inside the tick, on the game thread:

- `readVirtualSector` read one 2048-byte sector: a seek and an `fread`
  through the C runtime's 4 KB buffer, eight times per request. While the
  data is in Windows' file cache this costs microseconds. When it is not,
  each of the eight can wait for the disk in turn.
- The file is opened once and stays open; that was not the problem.

The emulated machine does not need the data then. The driver signals it at
its next tick, 10 ms later, and the request after that is known in advance:
streams are read from start to end, or around in a loop.

## 3. The change

- **One read per request.** `IopCdvd::readVirtualRun` reads the sectors that
  lie together in one file at once (patch 0123).
- **Read-ahead.** `HostReadAhead` (patch 0123, `host_read_ahead.h`) is a
  thread that loads 64 KB blocks of a host file into a cache of 2 MB. A read
  copies from it when all its bytes are there, or waits for a load already
  running; otherwise the caller reads the file as before. Failed and short
  loads are never kept, so errors and the end of the file are the caller's
  own.
- **ALASD** (`src/iop/alasd_native.cpp`) says what it needs: the request, the
  32 KB after it (`prefetchAhead`), and a stream's first 32 KB as soon as the
  EE starts it. It copies the requested sectors into IOP RAM at the start of
  the next tick (`finishDiscReads`) instead of at the request.

For the guest nothing moves. The signal comes at the same tick as before,
and everything that could look at the ring in between copies first: the
RPCs except the four that only change registers, a preload from IOP RAM, and
a transfer to the SPU2 out of a requested part. The last one happens only
when a stream of a few sectors uses up the driver's request nodes; its later
requests then run past the end of the ring, into the next one.
A request that runs past its ring's end is copied on the spot: the memory
behind the last ring is the EE's, which writes it by SIF DMA without asking
the driver, and the disc's data must not come after that. (Found in the
review, with a made-up preload; the game's streams known so far do not do
it.)

The EE's own requests (`cdarb_native.cpp`) still read on the spot: the game
gets its data and its callback inside the call. In this session they appear
around level changes and menus.

## 4. Buffers of the DMA chains

Outside its frame wait the game thread spent 6% in `NtFreeVirtualMemory` and
`NtAllocateVirtualMemory`, under the register write that starts a DMA. Patch
0120 keeps the chain buffers for reuse, but only VIF1's came back. A GIF or
VIF0 chain took one too, reserved for the largest chain so far, and freed it;
the next VIF1 chain then had to get as much from the system again, with fresh
pages. Now all of them come back (patch 0123). This is steady work and not
known to have caused a long frame.

## 5. How it was tested

On Linux, with the old and the new code built from the same test program (the
IOP library, the native ALASD and libsd, the SPU2 model, the host adapter)
and a disc of random bytes made for it:

- 125 seeds of 400 to 700 random steps: streams started, restarted, stopped
  and freed, lengths from one byte to 430 KB, loops, stereo, preloads, own
  buffers, reads across the end of the file and outside the disc, several
  streams at once, driver quit and start, direct disc reads with and without
  hints, and any time between the calls; as files and as one disc image, with
  a fast disk and with random delays. The same RPC replies, IOP RAM, sound
  samples and cycles. A first version, without the two extra cases of s.3
  (preload and overlapping transfer), failed 3 of 12 seeds.
- Four streams for 20 s in real time with 25 ms added to every host read:
  frames held for more than 5 ms 164 before, 7 after (stream starts), the
  longest 606 and 62 ms. The delay is worse than a real disk for the old
  code, whose small reads would often find their data in the system's cache.
- `test_host_read_ahead.cpp`: 10 of 10, also with the thread and the address
  sanitizer: seeks back, reads over two blocks, the file's end, a file
  removed, replaced or cut short, closing with loads queued and running.
- 600 frames of GIF and VIF1 chains: the same packets; 2,900 allocations of
  512 KB or more before (after the first 20 frames), none after.
- PS2Recomp's four IOP test programs give the same output as before (two of
  them fail one case each, before it too).

## 6. Seeing it next time

- The log says when the game waited 10 ms or more for the disc:
  `[disc] the game waited N ms for ...`, for the IOP's reads and the EE's.
- The profile has a line for each stop that took 10 ms or more, with the
  stack that held the thread, and `win_profile.py` lists them ("blocked").
  With these a long frame can be put down to its cause instead of counted
  from missing samples.

## 7. Not done, not checked

- One session on Windows (findings/75 s.7) built with clang-cl and had no
  read that held the game for 10 ms. Space Needle, the level of s.1, was not
  played again.
- Whether the frames of 87 and 123 ms go away: see s.1.
- A stream's first data can still hold the game when the disk needs longer
  than the time from the EE's start call to the second tick after it (10 to
  20 ms).
- The movie sound module reads 4 KB at a time without a hint; no long frame
  was seen there.
- Save screens check and create the save folder on the game thread
  (`ensureMcRootExists`, a few samples per screen). Left as it is.
- A game file changed on disk while the game runs may be seen up to 2 MB
  late.
