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

Not modelled yet: reverb (the wet mix is computed and dropped), the cores'
PCM input (`sceSdBlockTrans`), the SPU2 interrupt (IRQA), the capture
buffers the hardware writes at the start of RAM, DMA timing (transfers are
instant).

## 3. Sound output (`src/audio/spu2_device.cpp`)

One model for the game, behind one lock. `spu2StartOutput()` (called by
`sceSdInit`) opens a 48 kHz stereo raylib audio stream (raylib's device is
opened by PS2Recomp's runtime); the stream's callback mixes the model on
raylib's audio thread, in 1024-frame buffers, so the chip runs in real
time. Without a host audio device (the Linux test machine under `xvfb`) a
thread mixes in real time anyway, so voices still end and stream positions
move. `BEN10_AUDIO_DUMP=<file.wav>` writes everything mixed to a WAV file.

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
| 28-35 s, 43-277 s | sound: stereo (left and right differ), peaks about 5,000, RMS 1,300-1,800 (the title and menu screens) |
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

## 7. Open

- Listening on Windows: music, sound effects, voices; compare with the
  game on a PS2 or PCSX2 (same scene).
- The silence between New Game and the level (s.6).
- Reverb (the game sets effect attributes on both cores), the PCM input,
  the SPU2 interrupt.
- ALASD itself as a native service (D18 step 3), compared with this step.
