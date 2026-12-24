# 72. The sound chip and the IOP's clock on the game thread

The Windows profile of findings/70 (the Oil Derrick fight) also shows the
sound and IOP side of the game thread. This is what it does there and what
was made cheaper, with the same samples and the same IOP timing.

## 1. What the profile shows

Shares of the thread's busy time, each with what it calls unless noted:

| What | Share |
|---|---|
| `IopEmulator::runCycles` | 3.7% |
| `servicePendingGuestCallbacks`, called by it | 2.6% |
| `spu2AdvanceTo` | 2.2% |
| `Model::mixCore` | 1.7% |
| `libsd::blockTransStatus` | 2.0% |
| `VolumeSlide::tick`, own code | 0.8% |
| `IopEmulator::runEeCycles`, own code | 0.9% |

These are mostly one thing seen from several places. The native ALASD runs
a tick every 10 ms as an IOP callback. Each libsd call first lets the SPU2
catch up (findings/23 s.7), so the first call of the tick mixes the 480
samples of those 10 ms, and `blockTransStatus` is one of the first. The
function itself only reads two fields.

- The mix did the full work of all 48 voices for every sample: two calls
  for the volume slides and the position of a stopped voice, and for a
  playing one the envelope's rate worked out again from its registers.
- The IOP is not run at every checkpoint: patch 0100 collects 128 IOP
  cycles first. But each checkpoint (32 EE cycles) went through three calls
  to add its cycles up, and each batch looked at every thread, timer and
  callback even when none was due.

## 2. The change

SPU2 (`src/audio/spu2/`). Registers are only written between two `mix`
calls, so what they decide is worked out once per call:

- `gatherVoices` lists the voices with work to do. A stopped voice with
  fixed volumes and no pitch modulation gives 0 and only moves the fraction
  of its position, which is added in one step. It cannot start again before
  a key on, and that comes between two calls.
- Most envelope ticks only add to a counter. `Envelope::quietStep` gives
  what they add; the full tick runs when the counter is full, or when the
  level already is where the phase ends.
- A volume that does not slide is an inline test of one bit. A sliding one
  runs as before, also on a stopped voice: VOLXL/VOLXR can be read, and the
  counter carries over to the next slide.
- The noise generator's rate and the VMIX bits are read once per call; a
  sample inside an ADPCM block skips the code for the block's flags; the
  reverb divides an address only when it passes the end of its area.
- `spu2AdvanceTo` returns before taking the lock when less than one sample
  is due (the other libsd calls of a tick).

The order within a sample is as before (voices, noise, reverb, core 0 before
core 1), because the reverb writes sound RAM that a voice may play.

IOP (patch 0122):

- `IopSubsystem::runEeCycles` is an inline add and compare; the batches
  start and end at the same cycles.
- When `runCycles` ends with no thread ready, it keeps the cycle at which
  the next thing is due. A batch that ends at or before it only moves the
  clock. The clock is never left behind, so a libsd call or an RPC reads the
  same cycle as before. Whatever can change what is due (RPC, SIF command,
  module load or stop, reset) forgets that cycle.

## 3. Checks

Old and new code in one program, on Linux:

- SPU2: 400 random seeds of 800 steps (59.5 million samples, 86% of them
  not 0): ADSR, slides, pitch and its modulation, noise, loops, key on and
  off, writes to ENVX, NAX and sound RAM, reverb, PCM input, 0 to 1,200
  samples per call. After each call the samples, every register libsd can
  read and the hidden state (counters, positions, decoder, noise, reverb)
  are the same; sound RAM too, compared every 64 steps. Seven deliberate
  mistakes were each found.
- `spu2AdvanceTo`: 20 random sequences of cycles, small and large, also
  backwards: the same WAV dump and registers.
- IOP: 600 random seeds of 400 steps with threads, semaphores, event flags,
  vblank waits, timers, DMA interrupts, callbacks, RPCs, SIF commands,
  module stop, reset, and EE cycles accounted inside the IOP's callbacks:
  the same cycle for every call, log, instruction count and IOP RAM. Five
  deliberate mistakes were each found.
- `test_spu2_model.cpp`: 17 of 17. PS2Recomp's four IOP test programs: the
  same results as before the change (two of them fail one case each, before
  it too).

Instructions (callgrind, clang -O2):

| | before | after |
|---|---|---|
| one sample, no voice playing | 2,588 | 440 |
| one sample, 6 voices playing on each core | 4,387 | 1,778 |
| one sample, 12 on each core | 6,171 | 3,083 |
| one sample, 24 on each core | 9,925 | 5,817 |
| one sample, 6 on each core, reverb on | 6,982 | 4,271 |
| one checkpoint, IOP idle, three sleeping threads | 25.2 | 9.1 |

The voice counts are examples, not measured in the game.

## 4. Not done, not checked

- The model has no SPU2 interrupt (IRQA only keeps its value), so there is
  no address check to keep or to test.
- Mixing voice by voice over many samples would be cheaper still, but
  changes the order of the reverb's writes and the voices' reads.
- Not checked: the game, Windows, and the full test build.
