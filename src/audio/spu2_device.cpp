// spu2_device.cpp: the game's SPU2 and its output (see spu2_device.h).

#include "spu2_device.h"

#include "raylib.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

namespace ben10::audio
{
    namespace
    {
        // Created on first use and never destroyed: raylib's audio thread
        // may still call the stream callback while the program exits.
        struct Device
        {
            std::mutex mutex;
            spu2::Model model;
        };

        Device &device()
        {
            static Device *instance = new Device();
            return *instance;
        }

        // Frames per stream buffer: 1024 at 48 kHz = 21 ms. raylib keeps two.
        constexpr int kStreamFrames = 1024;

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
            g_dumpFrames += static_cast<uint32_t>(frames);
            // Keep the header right every second, so a killed run still
            // leaves a playable file.
            if ((g_dumpFrames % spu2::kSampleRate) < frames)
            {
                writeWavHeader(g_dump, g_dumpFrames);
                std::fflush(g_dump);
            }
        }

        void mixInto(int16_t *out, size_t frames)
        {
            {
                Device &d = device();
                std::lock_guard<std::mutex> lock(d.mutex);
                d.model.mix(out, frames);
            }
            dumpFrames(out, frames);
        }

        // raylib's audio thread asks for 'frames' stereo 16-bit frames.
        void streamCallback(void *buffer, unsigned int frames)
        {
            mixInto(static_cast<int16_t *>(buffer), frames);
        }

        // Without a host audio device: mix in real time anyway.
        void headlessLoop()
        {
            std::vector<int16_t> buffer(480u * 2u); // 10 ms
            auto next = std::chrono::steady_clock::now();
            for (;;)
            {
                mixInto(buffer.data(), 480u);
                next += std::chrono::milliseconds(10);
                std::this_thread::sleep_until(next);
            }
        }
    }

    Spu2Lock spu2Device()
    {
        Device &d = device();
        return Spu2Lock(d.mutex, d.model);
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
            // The chip still has to run (voices end, ENDX and NAX move), so a
            // thread mixes in real time and drops the samples (or dumps them).
            std::fprintf(stderr, "[spu2] no host audio device: the SPU2 runs without output\n");
            std::thread(&headlessLoop).detach();
        }
    }
}
