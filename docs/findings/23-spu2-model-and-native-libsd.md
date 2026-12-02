# 23: the port's SPU2 model and a native libsd (first sound)

## 1. The question

The game is silent because nothing models the sound chip, the SPU2
([22](22-audio-alasd.md) s.3). Decision D18 steps 1 and 2: give the port
its own SPU2 and answer Sony's libsd natively on it, while the game's
driver ALASD still runs in the IOP interpreter. Does the game then make
sound, and is it the right sound?

## 2. The SPU2 model (`src/audio/spu2/`)

A plain C++ class (`spu2::Model`, library `ben10_spu2`), no PS2 code and no
dependency on the runtime:

- 2 MB of sound RAM; 2 cores x 24 voices.
- ADPCM decoding (16-byte blocks: shift, filter 0-4, flags, 28 nibbles),
  the loop flags (loop start sets the loop address unless LSAX was
  written since key on; loop end jumps to it and sets the voice's ENDX
  bit; loop end without repeat stops the voice).
- Pitch (0x1000 = 48 kHz, at most 0x3FFF), pitch modulation by the
  previous voice (PMON), the noise generator (NON, the core's noise clock).
- 4-point interpolation with the hardware's "gaussian" weights. The table
  is rebuilt at start from the closed-form fit by Near (credited to nocash
  and Ryphecha) that PCSX2 documents; a test checks it against the first
  and last entries of the hardware table printed in psx-spx (s.5).
- The ADSR envelope and the volume slides, with the shared step rule
  (counter += 0x8000 >> max(0, shift - 11); level += step << max(0, 11 -
  shift); exponential increase 4x slower above 0x6000; exponential decrease
  scaled by the level).
- Key on (clears ENDX, restarts the decoder at SSA), key off (release).
- The mix: VMIXL/VMIXR per voice into each core's dry mix; core 0 through
  its master volume into core 1's external input (AVOL); core 1's dry voices
  and external input (MMIX gates) through its master volume to the output.
  Register defaults after reset as PCSX2 records them (MMIX 0xFF0/0xFFC,
  ENDX all set, AVOL/BVOL full, master volume 0).

References: psx-spx "Sound Processing Unit" (the SPU2's cores extend the
PS1 SPU) and PCSX2's `pcsx2/SPU2` (Mixer.cpp, ADSR.cpp, spu2sys.cpp),
read, not copied (CREDITS.md).

Not modelled at first: reverb (added later, [24](24-spu2-reverb.md)), the
cores' PCM input (`sceSdBlockTrans`, added later for the Bink movies,
[25](25-bink-movies.md) s.5), the SPU2 interrupt (IRQA), the capture
buffers the hardware writes at the start of RAM, DMA timing (transfers are
instant).

## 3. Sound output (`src/audio/spu2_device.cpp`)

One model for the game, behind one lock. `spu2StartOutput()` (called by
`sceSdInit`) opens a 48 kHz stereo raylib audio stream (raylib's device is
opened by PS2Recomp's runtime). `BEN10_AUDIO_DUMP=<file.wav>` writes every
sample the chip produces to a WAV file.

The first version mixed the model in the stream's callback, on the host's
clock; that was wrong (s.7). The chip now runs on the IOP's clock: before
each libsd call the model mixes the samples due since the previous call
(one every 768 IOP cycles), into a ring buffer (8,192 frames, ~170 ms) that
the stream callback empties. If the game runs slower than real time the
callback finds the ring empty and plays silence; if it runs ahead, the
oldest frames are dropped. A `[spu2]` line every 30 s of chip time counts
both.

The SPU2 RAM the native CDARB fills (findings/17 s.7) is now the model's
RAM (`src/audio/spu2_memory.cpp`).

## 4. libsd answered natively (`src/iop/libsd_native.cpp`, patch 0076)

- Patch 0076 adds to `ps2xIOP` a registry of native import libraries: when
  an interpreted module calls an import of a registered library, the
  program's handler runs (arguments, IOP RAM, return value, and a guest
  callback scheduled a little later, for transfer-complete handlers).
- The port registers `libsd`. ALASD's and CDARB's libsd calls (ordinals
  4-27, PS2SDK's numbering, which matches the game's `LIBSD.IRX` export
  table) go to the model. `LIBSD.IRX` is still loaded; nothing calls into
  it any more. `BEN10_NATIVE_LIBSD=0` turns this off;
  `BEN10_TRACE_LIBSD=1` logs the first calls of each kind.
- Entry decoding: `core | voice << 1 | register << 8`; registers 0-7 voice
  parameters, 8 MMIX, 9-0x12 the core volumes, 0x13-0x1B the switches,
  0x1C-0x1F the core addresses, 0x20-0x22 the voice addresses.
- `sceSdProcBatchEx`: an entry whose voice field is 0x3E goes to every
  voice of the mask, with the voice in bits 1-5. That is what the game's
  `LIBSD.IRX` does (`.text+0x35E8`: `(entry & 0xFFC1) | (voice << 1)`);
  PS2SDK's open-source libsd writes `1 << (voice + 1)` there instead,
  which would be wrong for this game: ALASD sends one list per hardware
  voice this way ([22](22-audio-alasd.md) s.7).
- Transfers (`sceSdVoiceTrans`) copy at once between IOP RAM and the
  model's RAM; `sceSdVoiceTransStatus` always answers "done". ALASD sets
  no transfer handler (it passes 0) and waits with the status call.

## 5. Tests (`tests/audio/test_spu2_model.cpp`, `ben10_audio_tests`)

12 tests, all passing on Linux: ADPCM filters and shifts against values
worked out by hand from psx-spx's rule; the interpolation table against
psx-spx's printed entries (`gauss[000h] = -001h`, `gauss[1F8h] = 5997h`,
`gauss[1FFh] = 59B3h`) and the 0x7F80 sum of each phase; linear and
exponential envelope phases, release to stop; fixed and sliding volumes;
a voice that stops at a loop end without repeat (ENDX set), one that
repeats from the loop-start flag, a written LSAX winning over the flag,
key off, double pitch consuming samples twice as fast, core 0 reaching the
output through core 1's external input.

One expectation was wrong in the first version of the tests: a decay at
shift 0 takes its first step before checking the sustain target, so the
level halves even with sustain level 15. PCSX2 does the same; the test
setup now uses a slow decay.

## 6. First sound

Linux run from boot to the first level (`/tmp/golevel.sh`, no input in the
level), `BEN10_AUDIO_DUMP` on, 726 s of output:

| Time | Output |
|---|---|
| 0-28 s | silence (boot, logos) |
| 28-35 s, 43-277 s | sound, peaks about 5,000, RMS 1,300-1,800 (the title and menu screens); left channel only, see s.7 (an earlier version of this note said "stereo": it compared the two channels' difference, not their levels) |
| 277-558 s | silence (after New Game, until the level; what plays there on a PS2 is to be checked) |
| 558-726 s | sound (the first level) |

The libsd trace: `sceSdInit(0)`, ALASD's voice setup (ADSR 0x1AFF/0x1FC7 on
each voice), the effect calls (no reverb yet), key on of core 1 voices 22
and 23 (a stereo stream) and `sceSdVoiceTrans` of 0x400-byte stream halves
to 0x11010/0x13010 and on (CDARB/ALASD streaming). Few `sceSdProcBatchEx`
calls (13 in the run): nothing was played in the level.

Not verified yet: that it sounds right. Nobody has listened to the dump on
the test machine; the maintainer listens on Windows (s.7). The game still
runs and reaches the first level with the native libsd.

## 7. First listening on Windows, and two fixes

The maintainer played the build on Windows (2026-11-29) and reported:
all sound on the left only; no menu sounds (the Omnitrix sounds); no
Omnitrix sounds in the level; no sound of the arrow that shows the way;
some enemies silent when destroyed; some sounds not playing at the same
time as others.

**Left only.** The dump of s.6 had the same: the right channel was 0. A
full libsd trace (`BEN10_TRACE_LIBSD=all`, every batch entry) showed every
voice's VOLR written as 0. ALASD copies a voice's two volumes (4 bytes at
+0x0A of the EE's SetVoice entry, findings/22 s.7) with an unaligned
`lwl`/`lwr` pair (`.text+0x7A8`). On the R3000A the second instruction,
in the first one's load delay slot, merges with the value still being
loaded; PS2Recomp's IOP interpreter merged with the register's old
contents, so the upper half (the right volume) was lost. Patch 0077 fixes
the interpreter. After it, both channels carry sound (RMS left/right
1,357/1,326 at 30 s, 1,595/1,606 at 60 s).

**Missing and cut sounds.** The trace showed the menu sound effects keyed
on and keyed off again almost at once (about 80 libsd calls later, within
one or two of ALASD's 10 ms ticks). ALASD reads each playing voice's
envelope (ENVX, `.text+0x27F8`) every tick into the status block the EE
reads (findings/22 s.7); the EE frees a voice whose envelope reads 0. With
the model mixed on the host's clock, the IOP could run its next tick
before the audio thread had mixed a single sample after the key on: ENVX
still 0, so the sound was "finished" and freed before it started. That
fits every report except the left-only one (menu, Omnitrix, arrow and
enemy sounds are short one-shot effects; "not at the same time" is a voice
freed early). With the chip on the IOP's clock (s.3), the same menu sounds
now read 0x7FFF while they play and are keyed off only after their
envelope ends (93 and 135 envelope reads later in the run).

Checked on Linux first (no audio device there: the dump), then by the
maintainer on Windows (clang-cl build, 2026-11-29): "the sound is good
now". Between New Game and the level the output is still silent
(IOP time 120-230 s of that run).

## 8. Open

- A side-by-side comparison with the game on a PS2 or PCSX2 (same scene).
- The silence between New Game and the level (s.6).
- The SPU2 interrupt (reverb: [24](24-spu2-reverb.md); PCM input:
  [25](25-bink-movies.md)).
- The silent stretch between New Game and the level (s.6): in the Linux run
  it is the loading screen with a gameplay tip, waiting for a button; the
  maintainer says a cutscene plays there; whether it has sound in the port
  is to be checked.
- ALASD itself as a native service (D18 step 3), compared with this step.
