// spu2_device.cpp: the game's SPU2 and its output (see spu2_device.h).

#include "spu2_device.h"

#include <SDL3/SDL.h> // the host's sound output (SDL3 host, findings/38)

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

namespace ben10::audio
{
    namespace
    {
        constexpr uint64_t kIopCyclesPerSample = 768u;  // 36.864 MHz / 48 kHz
        constexpr uint64_t kMaxCatchUpFrames = 48000u;  // after a longer gap (a pause), skip ahead
        constexpr size_t kRingFrames = 8192u;           // ~170 ms
        constexpr int kStreamFrames = 1024;             // SDL device buffer: 21 ms
        // The host's audio thread keeps about kTargetFrames queued (80 ms)
        // and plays the samples slightly faster or slower to stay there:
        // when the game runs a little slow for a few seconds (VBlanks come
        // late, findings/35 s.13), the sound goes on instead of breaking up.
        // At most 2% (about a third of a semitone; it was 10%, which made
        // the sound audibly slower and lower in slow scenes, findings/64).
        // After an underrun it waits for half the target before playing
        // again, and the sound fades out and back in over kFadeFrames
        // instead of jumping to silence and back (the jumps were heard as
        // crackling).
        constexpr double kTargetFrames = 3840.0;
        constexpr double kMaxRateChange = 0.02;
        constexpr double kFadeFrames = 96.0; // 2 ms

        // Created on first use and never destroyed: SDL's audio thread
        // may still call the stream callback while the program exits.
        struct Device
        {
            std::mutex mutex; // the model
            spu2::Model model;
            // Only spu2AdvanceTo uses these two, on the IOP's thread.
            bool clockStarted = false;
            uint64_t lastCycle = 0;
            std::vector<int16_t> scratch;

            std::mutex ringMutex; // the samples waiting for the host
            std::vector<int16_t> ring = std::vector<int16_t>(kRingFrames * 2u);
            size_t readFrame = 0, writeFrame = 0, queued = 0;
            double readFraction = 0.0; // between readFrame and the next frame
            bool refilling = true;     // after an underrun (or at the start)
            double gain = 0.0;         // the fade: 0 silent, 1 full (host thread)
            double lastLeft = 0.0, lastRight = 0.0; // the last frame played, faded out on an underrun
            uint64_t dropped = 0, missing = 0;
        };

        Device &device()
        {
            static Device *instance = new Device();
            return *instance;
        }

        std::atomic<bool> g_started{false};
        SDL_AudioStream *g_stream = nullptr;

        // ------------------------------------------------ WAV dump (optional)
        std::mutex g_dumpMutex;
        std::FILE *g_dump = nullptr;
        uint32_t g_dumpFrames = 0;

        void writeLe32(std::FILE *f, uint32_t v)
        {
            const uint8_t b[4] = {static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8),
                                  static_cast<uint8_t>(v >> 16), static_cast<uint8_t>(v >> 24)};
            std::fwrite(b, 1, 4, f);
        }

        void writeLe16(std::FILE *f, uint16_t v)
        {
            const uint8_t b[2] = {static_cast<uint8_t>(v), static_cast<uint8_t>(v >> 8)};
            std::fwrite(b, 1, 2, f);
        }

        // A 44-byte PCM WAV header; the sizes are rewritten as the file grows.
        void writeWavHeader(std::FILE *f, uint32_t frames)
        {
            const uint32_t dataBytes = frames * 4u;
            std::fseek(f, 0, SEEK_SET);
            std::fwrite("RIFF", 1, 4, f);
            writeLe32(f, 36u + dataBytes);
            std::fwrite("WAVEfmt ", 1, 8, f);
            writeLe32(f, 16u);          // fmt chunk size
            writeLe16(f, 1u);           // PCM
            writeLe16(f, 2u);           // stereo
            writeLe32(f, spu2::kSampleRate);
            writeLe32(f, spu2::kSampleRate * 4u); // bytes per second
            writeLe16(f, 4u);           // bytes per frame
            writeLe16(f, 16u);          // bits per sample
            std::fwrite("data", 1, 4, f);
            writeLe32(f, dataBytes);
            std::fseek(f, 0, SEEK_END);
        }

        void dumpFrames(const int16_t *samples, size_t frames)
        {
            std::lock_guard<std::mutex> lock(g_dumpMutex);
            if (!g_dump)
                return;
            for (size_t i = 0; i < frames * 2u; ++i)
                writeLe16(g_dump, static_cast<uint16_t>(samples[i]));
            const uint32_t before = g_dumpFrames;
            g_dumpFrames += static_cast<uint32_t>(frames);
            // Keep the header right every second, so a killed run still
            // leaves a playable file.
            if (before / spu2::kSampleRate != g_dumpFrames / spu2::kSampleRate)
            {
                writeWavHeader(g_dump, g_dumpFrames);
                std::fflush(g_dump);
            }
        }

        void pushFrames(Device &d, const int16_t *samples, size_t frames)
        {
            std::lock_guard<std::mutex> lock(d.ringMutex);
            for (size_t f = 0; f < frames; ++f)
            {
                if (d.queued == kRingFrames)
                {
                    // The game ran ahead of the host: drop the oldest frame.
                    d.readFrame = (d.readFrame + 1u) % kRingFrames;
                    --d.queued;
                    ++d.dropped;
                }
                d.ring[2u * d.writeFrame] = samples[2u * f];
                d.ring[2u * d.writeFrame + 1u] = samples[2u * f + 1u];
                d.writeFrame = (d.writeFrame + 1u) % kRingFrames;
                ++d.queued;
            }
        }

        // Fills 'frames' stereo 16-bit frames for the host (SDL's audio thread).
        void streamCallback(void *buffer, unsigned int frames)
        {
            Device &d = device();
            int16_t *out = static_cast<int16_t *>(buffer);
            std::lock_guard<std::mutex> lock(d.ringMutex);
            // The rate for this callback, from how full the ring is.
            double rate = 1.0 + kMaxRateChange * (static_cast<double>(d.queued) - kTargetFrames) / kTargetFrames;
            rate = std::clamp(rate, 1.0 - kMaxRateChange, 1.0 + kMaxRateChange);
            const double step = 1.0 / kFadeFrames;
            for (unsigned int f = 0; f < frames; ++f)
            {
                if (d.refilling && static_cast<double>(d.queued) >= kTargetFrames / 2.0)
                    d.refilling = false;
                if (d.refilling || d.queued < 2u)
                {
                    // The game is behind real time: the last frame fades to
                    // silence, which lasts until the ring is refilled.
                    d.refilling = true;
                    d.gain = std::max(0.0, d.gain - step);
                    out[2u * f] = static_cast<int16_t>(d.lastLeft * d.gain);
                    out[2u * f + 1u] = static_cast<int16_t>(d.lastRight * d.gain);
                    ++d.missing;
                    continue;
                }
                const size_t next = (d.readFrame + 1u) % kRingFrames;
                const double a = 1.0 - d.readFraction, b = d.readFraction;
                d.lastLeft = a * d.ring[2u * d.readFrame] + b * d.ring[2u * next];
                d.lastRight = a * d.ring[2u * d.readFrame + 1u] + b * d.ring[2u * next + 1u];
                d.gain = std::min(1.0, d.gain + step); // fades in after a refill
                out[2u * f] = static_cast<int16_t>(d.lastLeft * d.gain);
                out[2u * f + 1u] = static_cast<int16_t>(d.lastRight * d.gain);
                d.readFraction += rate;
                while (d.readFraction >= 1.0 && d.queued > 1u)
                {
                    d.readFraction -= 1.0;
                    d.readFrame = (d.readFrame + 1u) % kRingFrames;
                    --d.queued;
                }
                if (d.readFraction >= 1.0)
                    d.readFraction = 0.0;
            }
        }
    }

    namespace
    {
        // SDL's audio thread asks for `additional` more bytes of the stream.
        void SDLCALL sdlStreamCallback(void *, SDL_AudioStream *stream, int additional, int)
        {
            static thread_local std::vector<int16_t> buffer;
            if (additional <= 0)
                return;
            const unsigned int frames = static_cast<unsigned int>(additional) / 4u; // 2 channels x 16 bits
            buffer.resize(size_t(frames) * 2u);
            streamCallback(buffer.data(), frames);
            SDL_PutAudioStreamData(stream, buffer.data(), static_cast<int>(frames * 4u));
        }
    }

    Spu2Lock spu2Device()
    {
        Device &d = device();
        return Spu2Lock(d.mutex, d.model);
    }

    void spu2AdvanceTo(uint64_t iopCycle)
    {
        Device &d = device();
        // Every libsd call comes here first, many of them in the same IOP
        // cycle: less than one sample since the last time, nothing to do.
        if (d.clockStarted && iopCycle >= d.lastCycle && iopCycle - d.lastCycle < kIopCyclesPerSample)
            return;
        size_t frames = 0;
        {
            std::lock_guard<std::mutex> lock(d.mutex);
            if (!d.clockStarted || iopCycle < d.lastCycle)
            {
                d.clockStarted = true;
                d.lastCycle = iopCycle;
                return;
            }
            uint64_t pending = (iopCycle - d.lastCycle) / kIopCyclesPerSample;
            d.lastCycle += pending * kIopCyclesPerSample;
            if (pending > kMaxCatchUpFrames)
                pending = kMaxCatchUpFrames;
            frames = static_cast<size_t>(pending);
            if (frames == 0u)
                return;
            d.scratch.resize(frames * 2u);
            d.model.mix(d.scratch.data(), frames);
        }
        // d.scratch is only used here, on the IOP's thread.
        pushFrames(d, d.scratch.data(), frames);
        dumpFrames(d.scratch.data(), frames);

        // Every 30 s of chip time: how often the host and the game disagreed.
        static uint64_t producedFrames = 0;
        const uint64_t before = producedFrames;
        producedFrames += frames;
        if (before / (30u * spu2::kSampleRate) != producedFrames / (30u * spu2::kSampleRate))
        {
            std::lock_guard<std::mutex> lock(d.ringMutex);
            std::fprintf(stderr, "[spu2] %llu s produced; host waited for %llu frames, %llu frames dropped (game ahead)\n",
                         static_cast<unsigned long long>(producedFrames / spu2::kSampleRate),
                         static_cast<unsigned long long>(d.missing), static_cast<unsigned long long>(d.dropped));
        }
    }

    void spu2StartOutput()
    {
        if (g_started.exchange(true))
            return;

        if (const char *path = std::getenv("BEN10_AUDIO_DUMP"); path && *path)
        {
            std::lock_guard<std::mutex> lock(g_dumpMutex);
            g_dump = std::fopen(path, "wb");
            if (g_dump)
            {
                writeWavHeader(g_dump, 0u);
                std::fprintf(stderr, "[spu2] writing the sound output to %s\n", path);
            }
            else
            {
                std::fprintf(stderr, "[spu2] cannot open %s for the sound dump\n", path);
            }
        }

        if (SDL_WasInit(SDL_INIT_AUDIO) != 0u)
        {
            // 48 kHz stereo 16-bit, as the chip makes it: SDL converts to the
            // device's own format if it differs.
            SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, std::to_string(kStreamFrames).c_str());
            const SDL_AudioSpec spec{SDL_AUDIO_S16, 2, static_cast<int>(spu2::kSampleRate)};
            g_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, &sdlStreamCallback, nullptr);
            if (g_stream && SDL_ResumeAudioStreamDevice(g_stream))
                std::fprintf(stderr, "[spu2] sound output started (48 kHz stereo, %s)\n",
                             SDL_GetCurrentAudioDriver() ? SDL_GetCurrentAudioDriver() : "?");
            else
                std::fprintf(stderr, "[spu2] no sound output (%s): the SPU2 runs without output\n", SDL_GetError());
        }
        else
        {
            // The chip still runs on the IOP's clock; nothing plays it.
            std::fprintf(stderr, "[spu2] no host audio device: the SPU2 runs without output\n");
        }
    }
}
