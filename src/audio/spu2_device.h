// spu2_device.h: the one SPU2 of the running game, and its sound output
// (decision D18, findings/23).
//
// What it is for
//   The SPU2 model (src/audio/spu2/spu2_model.h) is a plain class. The game
//   needs exactly one, shared by three kinds of callers on different
//   threads:
//     - the native libsd (src/iop/libsd_native.cpp), called by the IOP
//       modules (ALASD, CDARB) to set voices and move sound data;
//     - the native CDARB reads, which load sound banks into SPU2 RAM
//       (src/audio/spu2_memory.cpp);
//     - the host's audio thread, which asks for samples to play.
//   Every access goes through spu2Device(), which holds the device's lock
//   for as long as the returned object lives.
//
// Output
//   spu2StartOutput() opens a 48 kHz stereo raylib audio stream (raylib's
//   device is opened by PS2Recomp's runtime at start). The stream's
//   callback mixes the model on raylib's audio thread, so the SPU2 runs in
//   real time, as the chip does next to the game.
//   BEN10_AUDIO_DUMP=<file.wav> also writes everything mixed to a WAV file;
//   without a host audio device (a test machine) a thread mixes in real
//   time on its own, so the chip still runs and the dump has the sound.
#pragma once

#include "audio/spu2/spu2_model.h"

#include <mutex>

namespace ben10::audio
{
    class Spu2Lock
    {
    public:
        Spu2Lock(std::mutex &mutex, spu2::Model &model) : m_lock(mutex), m_model(model) {}
        spu2::Model *operator->() const { return &m_model; }
        spu2::Model &operator*() const { return m_model; }

    private:
        std::unique_lock<std::mutex> m_lock;
        spu2::Model &m_model;
    };

    // The game's SPU2, locked until the returned object goes away. Keep the
    // object short-lived (never call back into the game while holding it).
    Spu2Lock spu2Device();

    // Starts the sound output once (later calls do nothing).
    void spu2StartOutput();
}
