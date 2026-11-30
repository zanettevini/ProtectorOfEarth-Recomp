// spu2_device.cpp: the game's SPU2 and its output (see spu2_device.h).

#include "spu2_device.h"

#include "raylib.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <vector>

namespace ben10::audio
{
    namespace
    {
        constexpr uint64_t kIopCyclesPerSample = 768u;  // 36.864 MHz / 48 kHz
        constexpr uint64_t kMaxCatchUpFrames = 48000u;  // after a longer gap (a pause), skip ahead
        constexpr size_t kRingFrames = 8192u;           // ~170 ms
        constexpr int kStreamFrames = 1024;             // raylib buffer: 21 ms, two of them

        // Created on first use and never destroyed: raylib's audio thread
        // may still call the stream callback while the program exits.
        struct Device
        {
            std::mutex mutex; // the model
            spu2::Model model;
            bool clockStarted = false;
            uint64_t lastCycle = 0;
            std::vector<int16_t> scratch;

            std::mutex ringMutex; // the samples waiting for the host
            std::vector<int16_t> ring = std::vector<int16_t>(kRingFrames * 2u);
            size_t readFrame = 0, writeFrame = 0, queued = 0;
            uint64_t dropped = 0, missing = 0;
        };

        Device &device()
        {
            static Device *instance = new Device();
            return *instance;
        }

        std::atomic<bool> g_started{false};
        AudioStream g_stream{};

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

        // raylib's audio thread asks for 'frames' stereo 16-bit frames.
        void streamCallback(void *buffer, unsigned int frames)
        {
            Device &d = device();
            int16_t *out = static_cast<int16_t *>(buffer);
            std::lock_guard<std::mutex> lock(d.ringMutex);
            for (unsigned int f = 0; f < frames; ++f)
            {
                if (d.queued == 0u)
                {
                    // The game is behind real time: silence for the gap.
                    out[2u * f] = 0;
                    out[2u * f + 1u] = 0;
                    ++d.missing;
                    continue;
                }
                out[2u * f] = d.ring[2u * d.readFrame];
                out[2u * f + 1u] = d.ring[2u * d.readFrame + 1u];
                d.readFrame = (d.readFrame + 1u) % kRingFrames;
                --d.queued;
            }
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

        if (IsAudioDeviceReady())
        {
            SetAudioStreamBufferSizeDefault(kStreamFrames);
            g_stream = LoadAudioStream(spu2::kSampleRate, 16, 2);
            SetAudioStreamCallback(g_stream, &streamCallback);
            PlayAudioStream(g_stream);
            std::fprintf(stderr, "[spu2] sound output started (48 kHz stereo)\n");
        }
        else
        {
            // The chip still runs on the IOP's clock; nothing plays it.
            std::fprintf(stderr, "[spu2] no host audio device: the SPU2 runs without output\n");
        }
    }
}
