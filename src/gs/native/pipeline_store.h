// pipeline_store.h: which Vulkan pipelines the native renderer makes, known before they are needed (findings/75).
//
// WHY
//   A driver compiles a pipeline the first time a draw needs its state. In
//   the middle of a level that is a frame of 15-150 ms. The states are few,
//   so they can be compiled while the game starts:
//     - commonPipelines(): the states the game is known to use, for a PC
//       that never ran it;
//     - the pipeline file: the states drawn in earlier runs, and the
//       driver's own cache (VkPipelineCache), with which the same pipelines
//       take a fraction of the time.
//
// WHAT IS HERE
//   Plain logic without Vulkan, tested in tests/runtime/
//   test_pipeline_store.cpp: a pipeline's state as a number (PipelineKey),
//   the list, the file, and when to write it. native_renderer.cpp turns a
//   key into a pipeline.
//
// THE FILE (pipeline-cache.bin in the working folder, BEN10_NATIVE_PIPELINE_CACHE)
//   Only a cache: deleting it is always safe. Nothing of the game is in it.
//     8 bytes  "BEN10PSO"
//     u32      version (kVersion)
//     u32      number of keys
//     u32      bytes of driver data
//     u32      0
//     u64      device tag: the GPU, its driver and the renderer's shaders
//     u32[]    the keys
//     u8[]     the driver data
//     u64      FNV-1a of everything before it
//   Written under another name and renamed, so a reader never sees half a
//   file. With another device tag (a new driver, a new version of the
//   shaders) the keys are used and the driver data is not.
//
// A DRIVER THAT CRASHES ON IT (pipeline-cache.bin.starting, PipelineTrial)
//   Such a crash cannot be caught. While the driver reads its data and the
//   first pipelines are compiled, a small text file counts the run as
//   stopped; a run that gets through, or is closed normally, takes that
//   back. What the next start does, for the same device tag:
//     one stopped run          the states are compiled ahead again, without
//                              the driver data (the likelier culprit)
//     two in a row             nothing is compiled ahead and no driver data
//                              is read or written
//     two, in all, that had    no driver data (the driver may choke on its
//     driver data in use       own cache but not on the states)
//   The last two hold until the device tag changes or the file is deleted.
//   A counter only a few seconds old belongs to another copy of the game
//   that is starting now: this run then leaves it and the driver data
//   alone and compiles nothing ahead.

#pragma once

#include <algorithm>
#include <chrono>
#include <cinttypes>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace ben10::native
{
    // The state of one pipeline of the primitives' two programs. The numbers
    // are Vulkan's (VkCompareOp, VkBlendFactor, VkBlendOp); viewport, scissor
    // and blend constants are not in it (dynamic state).
    struct PipelineKey
    {
        bool textured = false;   // prim.frag with TEXTURED
        bool colour = true;      // a colour target (R16G16B16A16_SFLOAT)
        bool depth = false;      // a depth target (D32_SFLOAT)
        bool depthTest = false;
        bool depthWrite = false;
        uint8_t depthCompare = 7; // VK_COMPARE_OP_ALWAYS
        bool blend = false;
        uint8_t src = 0;          // colour only: alpha is always (ONE, ZERO, ADD)
        uint8_t dst = 0;
        uint8_t op = 0;
        uint8_t writeMask = 0xF;  // bit 0 red ... bit 3 alpha

        static constexpr uint8_t kAlways = 7;

        // State that cannot change a pixel takes one value, so that states
        // that draw the same are one pipeline: the depth test without a
        // depth target, the blend equation when nothing is blended or no
        // channel is written.
        PipelineKey canonical() const
        {
            PipelineKey k = *this;
            if (!k.colour)
                k.writeMask = 0;
            if (!k.depth || !k.depthTest)
            {
                // Vulkan writes no depth either with the depth test off.
                k.depthTest = false;
                k.depthWrite = false;
                k.depthCompare = kAlways;
            }
            if (k.writeMask == 0)
                k.blend = false;
            if (!k.blend)
                k.src = k.dst = k.op = 0;
            return k;
        }

        uint32_t pack() const
        {
            return uint32_t(textured) | uint32_t(colour) << 1 | uint32_t(depth) << 2 | uint32_t(depthTest) << 3 |
                   uint32_t(depthWrite) << 4 | uint32_t(depthCompare & 7u) << 5 | uint32_t(blend) << 8 |
                   uint32_t(src & 31u) << 9 | uint32_t(dst & 31u) << 14 | uint32_t(op & 7u) << 19 |
                   uint32_t(writeMask & 15u) << 22;
        }

        static PipelineKey unpack(uint32_t v)
        {
            PipelineKey k;
            k.textured = v & 1u;
            k.colour = (v >> 1) & 1u;
            k.depth = (v >> 2) & 1u;
            k.depthTest = (v >> 3) & 1u;
            k.depthWrite = (v >> 4) & 1u;
            k.depthCompare = uint8_t((v >> 5) & 7u);
            k.blend = (v >> 8) & 1u;
            k.src = uint8_t((v >> 9) & 31u);
            k.dst = uint8_t((v >> 14) & 31u);
            k.op = uint8_t((v >> 19) & 7u);
            k.writeMask = uint8_t((v >> 22) & 15u);
            return k;
        }

        // A number read from a file: a state the renderer can ask for.
        static bool valid(uint32_t v)
        {
            const PipelineKey k = unpack(v);
            return k.pack() == v && k.canonical().pack() == v && (k.colour || k.depth) &&
                   k.src <= 14u && k.dst <= 14u && // the factors without a second source
                   k.op <= 2u;                     // ADD, SUBTRACT, REVERSE_SUBTRACT
        }

        std::string text() const
        {
            static const char *const kFactor[] = {"0",  "1",    "Cs",  "1-Cs", "Cd",  "1-Cd", "As", "1-As",
                                                  "Ad", "1-Ad", "FIXc", "1-FIXc", "FIX", "1-FIX", "sat"};
            static const char *const kCompare[] = {"never", "<", "=", "<=", ">", "!=", ">=", "always"};
            static const char *const kOp[] = {"+", "-", "rev-"};
            char line[160];
            char blending[48] = "off";
            if (blend && src < 15u && dst < 15u && op < 3u)
                std::snprintf(blending, sizeof(blending), "src*%s %s dst*%s", kFactor[src], kOp[op], kFactor[dst]);
            char testing[32] = "none";
            if (depthTest)
                std::snprintf(testing, sizeof(testing), "%s%s", kCompare[depthCompare & 7u], depthWrite ? ", written" : "");
            std::snprintf(line, sizeof(line), "%s, %s, depth %s, blend %s, channels %x", textured ? "textured" : "untextured",
                          colour ? (depth ? "colour and depth" : "colour") : "depth", testing, blending, unsigned(writeMask));
            return line;
        }
    };

    // The state of a draw that uses no depth buffer when it goes into a pass
    // that has one (findings/80 s.4); the same key for every other state.
    inline uint32_t insideDepthPass(uint32_t key)
    {
        PipelineKey k = PipelineKey::unpack(key);
        if (k.colour && !k.depth)
            k.depth = k.depthTest = true; // ALWAYS, no write
        return k.canonical().pack();
    }

    // The states compiled ahead on a PC that never ran the game: what the
    // census of findings/33 and the pipelines named in logs (findings/75)
    // show, over the targets and channels each can meet. Most used first.
    inline std::vector<uint32_t> commonPipelines()
    {
        constexpr uint8_t kZero = 0, kOne = 1, kSrcAlpha = 6, kOneMinusSrcAlpha = 7, kFix = 12, kOneMinusFix = 13;
        constexpr uint8_t kGreater = 6; // VK_COMPARE_OP_GREATER_OR_EQUAL, the 3D's test
        struct Blend
        {
            bool on;
            uint8_t src, dst;
        };
        static constexpr Blend kBlends[] = {
            {true, kFix, kZero},                  // (Cs-0)*FIX+0: opaque with FIX 128, 84% of the primitives
            {true, kSrcAlpha, kOneMinusSrcAlpha}, // (Cs-Cd)*As+Cd
            {true, kFix, kOneMinusFix},           // (Cs-Cd)*FIX+Cd: fades
            {true, kSrcAlpha, kOne},              // Cs*As+Cd: glows
            {true, kOne, kZero},                  // (0-0)*FIX+Cs
            {false, 0, 0},
        };
        struct Depth
        {
            bool target, write;
            uint8_t compare;
        };
        static constexpr Depth kDepths[] = {
            {true, true, kGreater},             // the 3D
            {true, false, kGreater},            // translucent, and the pixels an alpha test fails (AFAIL FB_ONLY)
            {false, false, PipelineKey::kAlways}, // 2D
            {true, false, PipelineKey::kAlways},  // 2D inside the 3D's pass
            {true, true, PipelineKey::kAlways},
        };
        std::vector<uint32_t> keys;
        auto add = [&](const PipelineKey &k) {
            const uint32_t v = k.canonical().pack();
            if (std::find(keys.begin(), keys.end(), v) == keys.end())
                keys.push_back(v);
        };
        for (const bool textured : {true, false})
            for (const Depth &d : kDepths)
                for (const uint8_t mask : {uint8_t(0xF), uint8_t(0x7)}) // 7: alpha kept (FBMSK, AFAIL RGB_ONLY)
                    for (const Blend &b : kBlends)
                    {
                        PipelineKey k;
                        k.textured = textured;
                        k.depth = d.target;
                        k.depthTest = d.target;
                        k.depthWrite = d.write;
                        k.depthCompare = d.compare;
                        k.blend = b.on;
                        k.src = b.src;
                        k.dst = b.dst;
                        k.writeMask = mask;
                        add(k);
                    }
        // The depth clear drawn as colour, and the clear of alpha alone
        // (findings/33 s.4).
        PipelineKey clear;
        clear.colour = false;
        clear.depth = clear.depthTest = clear.depthWrite = true;
        add(clear);
        PipelineKey alpha;
        alpha.writeMask = 0x8;
        add(alpha);
        alpha.blend = true;
        alpha.src = kFix;
        alpha.dst = kZero;
        add(alpha);
        // The same inside the 3D's pass (findings/80 s.4).
        alpha.depth = alpha.depthTest = true;
        add(alpha);
        alpha.blend = false;
        add(alpha);
        return keys;
    }

    inline uint64_t fnv1a(const void *data, size_t size, uint64_t hash = 14695981039346656037ull)
    {
        const auto *bytes = static_cast<const uint8_t *>(data);
        for (size_t i = 0; i < size; ++i)
            hash = (hash ^ bytes[i]) * 1099511628211ull;
        return hash;
    }

    class PipelineFile
    {
    public:
        static constexpr uint32_t kVersion = 1;
        static constexpr uint32_t kMaxKeys = 4096;
        static constexpr uint32_t kMaxDriverData = 64u << 20;

        struct Contents
        {
            std::vector<uint32_t> keys;
            std::vector<uint8_t> driverData;
        };

        // The name's bytes go to the C library as they are; the default name
        // is plain ASCII.
        explicit PipelineFile(std::string file) : m_file(std::move(file)) {}

        // False, and `out` empty, without a file that can be used.
        bool read(uint64_t deviceTag, Contents &out) const
        {
            out = Contents{};
            return read(m_file, deviceTag, out);
        }

        bool write(uint64_t deviceTag, const Contents &contents) const
        {
            if (contents.keys.size() > kMaxKeys || contents.driverData.size() > kMaxDriverData)
                return false;
            std::vector<uint8_t> bytes;
            bytes.reserve(kHeader + contents.keys.size() * 4u + contents.driverData.size() + 8u);
            auto put = [&](const void *data, size_t size) {
                const auto *p = static_cast<const uint8_t *>(data);
                bytes.insert(bytes.end(), p, p + size);
            };
            const uint32_t header[4] = {kVersion, uint32_t(contents.keys.size()), uint32_t(contents.driverData.size()), 0u};
            put(kMagic, sizeof(kMagic));
            put(header, sizeof(header));
            put(&deviceTag, sizeof(deviceTag));
            put(contents.keys.data(), contents.keys.size() * 4u);
            put(contents.driverData.data(), contents.driverData.size());
            const uint64_t sum = fnv1a(bytes.data(), bytes.size());
            put(&sum, sizeof(sum));

            std::error_code error;
            std::FILE *f = std::fopen(partial().c_str(), "wb");
            if (!f)
                return false;
            const bool written = std::fwrite(bytes.data(), 1, bytes.size(), f) == bytes.size();
            const bool closed = std::fclose(f) == 0;
            if (written && closed)
                std::filesystem::rename(partial(), m_file, error); // replaces the old file
            if (!written || !closed || error)
            {
                std::error_code ignored;
                std::filesystem::remove(partial(), ignored);
                return false;
            }
            return true;
        }

        const std::string &name() const { return m_file; }
        std::string partial() const { return m_file + ".new"; }

    private:
        static constexpr char kMagic[8] = {'B', 'E', 'N', '1', '0', 'P', 'S', 'O'};
        static constexpr size_t kHeader = sizeof(kMagic) + 4u * 4u + 8u;

        static bool read(const std::string &file, uint64_t deviceTag, Contents &out)
        {
            std::error_code error;
            const uintmax_t size = std::filesystem::file_size(file, error);
            if (error || size < kHeader + 8u || size > kHeader + kMaxKeys * 4u + uintmax_t(kMaxDriverData) + 8u)
                return false;
            std::vector<uint8_t> bytes(static_cast<size_t>(size));
            std::FILE *f = std::fopen(file.c_str(), "rb");
            if (!f)
                return false;
            const bool complete = std::fread(bytes.data(), 1, bytes.size(), f) == bytes.size();
            std::fclose(f);
            if (!complete || std::memcmp(bytes.data(), kMagic, sizeof(kMagic)) != 0)
                return false;
            uint64_t sum = 0;
            std::memcpy(&sum, bytes.data() + bytes.size() - 8u, 8u);
            if (sum != fnv1a(bytes.data(), bytes.size() - 8u))
                return false;
            uint32_t header[4];
            uint64_t tag = 0;
            std::memcpy(header, bytes.data() + sizeof(kMagic), sizeof(header));
            std::memcpy(&tag, bytes.data() + sizeof(kMagic) + sizeof(header), sizeof(tag));
            if (header[0] != kVersion || header[1] > kMaxKeys || header[2] > kMaxDriverData ||
                bytes.size() != kHeader + size_t(header[1]) * 4u + header[2] + 8u)
                return false;
            out.keys.resize(header[1]);
            if (header[1] != 0u)
                std::memcpy(out.keys.data(), bytes.data() + kHeader, size_t(header[1]) * 4u);
            for (const uint32_t key : out.keys)
                if (!PipelineKey::valid(key))
                {
                    out = Contents{};
                    return false;
                }
            if (tag == deviceTag)
            {
                const auto first = bytes.begin() + static_cast<std::ptrdiff_t>(kHeader + size_t(header[1]) * 4u);
                out.driverData.assign(first, first + static_cast<std::ptrdiff_t>(header[2]));
            }
            return true;
        }

        std::string m_file;
    };

    // Runs that stopped while the driver worked on the pipeline file or on
    // the first pipelines (see the top). One object for one run.
    class PipelineTrial
    {
    public:
        static constexpr unsigned kStoppedRuns = 2;
        static constexpr double kOtherCopySeconds = 15.0;

        enum class Verdict
        {
            Everything,   // driver data and states
            NoDriverData, // the states; a new cache is made and written
            NeverDriverData, // the states; no cache is written either
            Nothing,      // neither, until the device tag changes
            OtherCopy,    // neither, this time; nothing here is counted
        };

        explicit PipelineTrial(std::string file) : m_file(std::move(file)) {}

        // Counts this run as stopped until finish(), where the verdict lets
        // the driver work ahead. `driverData`: there is some to read.
        Verdict start(uint64_t deviceTag, bool driverData)
        {
            m_tag = deviceTag;
            read();
            if (m_before.inARow >= kStoppedRuns)
                return Verdict::Nothing;
            std::error_code error;
            const auto written = std::filesystem::last_write_time(m_file, error);
            if (m_before.inARow != 0u && !error)
            {
                const double age =
                    std::chrono::duration<double>(std::filesystem::file_time_type::clock::now() - written).count();
                if (age > -5.0 && age < kOtherCopySeconds) // file times are coarse
                    return Verdict::OtherCopy;
            }
            const bool never = m_before.withDriverData >= kStoppedRuns;
            const bool use = driverData && !never && m_before.inARow == 0u;
            write({m_before.inARow + 1u, m_before.withDriverData + (use ? 1u : 0u)});
            m_running = true;
            return never ? Verdict::NeverDriverData : (m_before.inARow != 0u ? Verdict::NoDriverData : Verdict::Everything);
        }

        // `through`: the first pipelines were all made. False: the run ends
        // normally before that, which says nothing: the counts from before.
        void finish(bool through)
        {
            if (!m_running)
                return;
            m_running = false;
            const Counts now{through ? 0u : m_before.inARow, m_before.withDriverData};
            if (now.inARow != 0u || now.withDriverData != 0u)
                write(now);
            else
            {
                std::error_code error;
                std::filesystem::remove(m_file, error);
            }
        }

        const std::string &name() const { return m_file; }

    private:
        struct Counts
        {
            unsigned inARow = 0;
            unsigned withDriverData = 0;
        };

        void read()
        {
            m_before = Counts{};
            std::FILE *f = std::fopen(m_file.c_str(), "rb");
            if (!f)
                return;
            char text[1024];
            const size_t size = std::fread(text, 1, sizeof(text) - 1, f);
            std::fclose(f);
            text[size] = '\0';
            uint64_t tag = 0;
            Counts counts;
            const char *line = std::strstr(text, "device ");
            if (line &&
                std::sscanf(line, "device %" SCNx64 ", stopped runs: %u, with driver data: %u", &tag, &counts.inARow,
                            &counts.withDriverData) == 3 &&
                tag == m_tag)
                m_before = counts;
        }

        void write(const Counts &counts) const
        {
            std::FILE *f = std::fopen(m_file.c_str(), "wb");
            if (!f)
                return;
            std::fprintf(f,
                         "Runs of the game that stopped while the graphics driver was making its first pipelines "
                         "(findings/75).\n"
                         "After %u in a row nothing is made ahead of time. Delete this file to try again.\n"
                         "device %016" PRIx64 ", stopped runs: %u, with driver data: %u\n",
                         kStoppedRuns, m_tag, counts.inARow, counts.withDriverData);
            std::fclose(f);
        }

        std::string m_file;
        uint64_t m_tag = 0;
        Counts m_before;
        bool m_running = false;
    };

    // When new pipelines are written to the file: kQuiet after the last one
    // (they come in groups), kLongest after the first at the latest. Times
    // in seconds, from any clock.
    class PipelineSaveRule
    {
    public:
        static constexpr double kQuiet = 5.0;
        static constexpr double kLongest = 30.0;

        void added(double now)
        {
            if (!m_pending)
                m_first = now;
            m_pending = true;
            m_last = now;
        }
        bool pending() const { return m_pending; }
        double due() const { return std::min(m_last + kQuiet, m_first + kLongest); } // only when pending
        bool isDue(double now) const { return m_pending && now >= due(); }
        void saved() { m_pending = false; }

    private:
        bool m_pending = false;
        double m_first = 0.0;
        double m_last = 0.0;
    };
}
