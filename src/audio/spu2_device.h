// spu2_device.h: the one SPU2 of the running game, and its sound output
// (decision D18, findings/23).
//
// What it is for
//   The SPU2 model (src/audio/spu2/spu2_model.h) is a plain class. The game
//   needs exactly one, shared by:
//     - the native libsd (src/iop/libsd_native.cpp), called by the IOP
//       modules (ALASD, CDARB) to set voices and move sound data;
//     - the native CDARB reads, which load sound banks into SPU2 RAM
//       (src/audio/spu2_memory.cpp);
//     - the host's audio thread, which plays what the chip produced.
//   Every access to the model goes through spu2Device(), which holds the
//   device's lock for as long as the returned object lives.
//
// Timing (findings/23 s.7)
//   The chip runs on the IOP's clock, not on the host's: before each libsd
//   call, spu2AdvanceTo(iop cycle) mixes the samples the chip produced since
//   the previous call (one sample every 768 IOP cycles, 36.864 MHz / 48 kHz).
//   So the driver sees the chip where the PS2 would show it: ALASD keys a
//   voice on, and 10 ms of IOP time later its envelope (ENVX) has risen.
//   Driving the chip from the host's audio callback instead let the IOP read
//   ENVX = 0 right after key on, and sounds were freed before they started.
//   The samples go into a ring buffer that a 48 kHz raylib stream plays
//   (raylib's device is opened by PS2Recomp's runtime). When the game runs
//   slower than real time the ring runs dry (silence fills the gap); when
//   it runs ahead, the oldest samples beyond ~170 ms are dropped.
//   BEN10_AUDIO_DUMP=<file.wav> writes every sample the chip produces.
#pragma once

#include "audio/spu2/spu2_model.h"

#include <cstdint>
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

    // Runs the chip up to this IOP cycle (36.864 MHz clock), queueing the
    // samples for the host.
    void spu2AdvanceTo(uint64_t iopCycle);

    // Starts the sound output once (later calls do nothing).
    void spu2StartOutput();
}
