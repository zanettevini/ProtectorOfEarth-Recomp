// xgkick_cases.cpp: makes random VU1 workloads for vu1_replay where the
// program stores to a GIF packet while PATH1 sends it (findings/68 s.5).
//
// WHAT IT IS FOR
//   The port's VU model copies a packet at its XGKICK and corrects the copy
//   when a later store reaches a qword that has not moved yet. Captures of
//   the game hardly have such stores. PS2Recomp's interpreter moves the
//   packet qword by qword, so it is the reference.
//
// USAGE
//   out/build/linux-rel/ben10_xgkick_cases user/xgkick_cases
//   out/build/linux-rel/ben10_vu1_replay user/xgkick_cases --sum > a
//   out/build/linux-rel/ben10_vu1_replay user/xgkick_cases --sum --core > b
//   The checksum lines must be the same. (GS memory stays from one workload
//   to the next, so after a difference the ones that follow may differ too:
//   look at the first.)
//
//   ben10_xgkick_cases --mix user/vu1cap user/vu1mix
//   Pairs each capture's registers with the data memory of every other one
//   with the same code: the game's own programs (so the translated code) on
//   inputs the captures do not have. Compare --sum with --sum --native, with
//   BEN10_VU_FAST_MATH=0 (with fast math such inputs differ, findings/68 s.5).
//
// The programs are made here, none of them is the game's. The --mix output
// is game data: it stays in user/.

#include "runtime/ps2_vu1.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <random>
#include <string>
#include <vector>

namespace
{
    using Bytes = std::vector<uint8_t>;
    constexpr size_t kMemory = 16384;
    constexpr uint32_t kUpperNop = 0x000002FFu;
    constexpr uint32_t kLowerNop = 0x8000033Cu;
    constexpr uint32_t kEndBit = 0x40000000u;

    std::mt19937 g_random(12345); // the same workloads on every run
    uint32_t below(uint32_t n) { return static_cast<uint32_t>(g_random() % n); }

    struct Qword
    {
        uint64_t lo;
        uint64_t hi;
    };
    Qword gifTag(uint32_t nloop, bool eop, uint32_t format, uint32_t nreg = 1u, uint64_t registers = 0xEu)
    {
        return {nloop | static_cast<uint64_t>(eop) << 15 | static_cast<uint64_t>(format) << 58 |
                    static_cast<uint64_t>(nreg) << 60,
                registers};
    }

    // Lower words.
    uint32_t lq(uint32_t ft, uint32_t is, uint32_t imm) { return 15u << 21 | ft << 16 | is << 11 | (imm & 2047u); }
    uint32_t sq(uint32_t dest, uint32_t fs, uint32_t it, uint32_t imm)
    {
        return 1u << 25 | dest << 21 | it << 16 | fs << 11 | (imm & 2047u);
    }
    uint32_t isw(uint32_t dest, uint32_t it, uint32_t is, uint32_t imm)
    {
        return 5u << 25 | dest << 21 | it << 16 | is << 11 | (imm & 2047u);
    }
    uint32_t iaddiu(uint32_t it, uint32_t is, uint32_t imm)
    {
        return 8u << 25 | ((imm >> 11) & 15u) << 21 | it << 16 | is << 11 | (imm & 2047u);
    }
    uint32_t xgkick(uint32_t is) { return 0x40u << 25 | is << 11 | 0x6FCu; }

    Bytes read(const std::string &path)
    {
        std::ifstream in(path, std::ios::binary);
        return Bytes(std::istreambuf_iterator<char>(in), {});
    }
    std::string prefix(const std::string &folder, int n)
    {
        char name[16];
        std::snprintf(name, sizeof(name), "/%03d_", n);
        return folder + name;
    }
    void write(const std::string &folder, int n, const Bytes &code, const Bytes &data, const VU1State &state)
    {
        const auto file = [&](const char *name, const void *bytes, size_t size)
        {
            std::ofstream out(prefix(folder, n) + name, std::ios::binary);
            out.write(static_cast<const char *>(bytes), static_cast<std::streamsize>(size));
        };
        file("code.bin", code.data(), code.size());
        file("data.bin", data.data(), data.size());
        file("state.bin", &state, sizeof(state));
    }

    enum class Kind
    {
        Data,  // stores to the packet's data
        Tags,  // to its GIFtags as well, with other valid tags
        Broken // with random tags, so packets that are bad or too long
    };

    void makeCase(const std::string &folder, int n, Kind kind)
    {
        Bytes data(kMemory);
        std::vector<Qword> memory(kMemory / 16u);
        for (Qword &q : memory)
            q = {static_cast<uint64_t>(g_random()) << 32 | g_random(), static_cast<uint64_t>(g_random()) << 32 | g_random()};

        // A packet that uploads an image, so that every qword of it shows in
        // GS memory; one in four goes round the end of VU memory.
        const uint32_t base = below(4) != 0u ? below(300) : 900u + below(124);
        const uint32_t nloop = 1u + below(below(3) != 0u ? 24u : 120u);
        uint32_t size = 0;
        const auto add = [&](Qword q) { memory[(base + size++) & 1023u] = q; };
        add(gifTag(4u, false, 0u));
        add({static_cast<uint64_t>(below(8)) << 37 | 1ull << 48, 0x50}); // BITBLTBUF
        add({0u, 0x51});                                                 // TRXPOS
        add({64ull | 64ull << 32, 0x52});                                // TRXREG
        add({0u, 0x53});                                                 // TRXDIR
        const uint32_t firstImage = size;
        std::vector<uint32_t> tags;
        const uint32_t images = 1u + below(3);
        for (uint32_t i = 0; i < images; ++i)
        {
            tags.push_back(size);
            add(gifTag(nloop, i + 1u == images, 2u));
            size += nloop;
        }
        for (uint32_t i = 0; i < 6u; ++i) // the tags to store: VF9-VF14
            memory[600u + i] = kind == Kind::Broken
                                   ? gifTag(below(200), below(2) != 0u, below(4), below(16), g_random())
                                   : gifTag(below(nloop + 20u), true, 2u);
        std::memcpy(data.data(), memory.data(), data.size());

        std::vector<uint32_t> lower;
        for (uint32_t i = 0; i < 8u; ++i)
            lower.push_back(lq(1u + i, 0u, 500u + i));
        for (uint32_t i = 0; i < 6u; ++i)
            lower.push_back(lq(9u + i, 0u, 600u + i));
        lower.push_back(iaddiu(1u, 0u, base));
        lower.push_back(iaddiu(2u, 0u, below(2048)));
        lower.insert(lower.end(), 5u, kLowerNop);
        const uint32_t kicks = 1u + below(3);
        for (uint32_t k = 0; k < kicks; ++k)
        {
            for (uint32_t i = below(6); i > 0u; --i) // just before it
                lower.push_back(sq(1u + below(15), 1u + below(8), 1u, tags.back() + 1u + below(nloop)));
            lower.push_back(xgkick(1u));
            const uint32_t pairs = below(2u * size + 10u);
            for (uint32_t i = 0; i < pairs; ++i)
            {
                // Most stores near the qword that moves in this cycle.
                uint32_t at = below(3) == 0u ? below(size + 4u) : i / 2u + below(9);
                at = at >= 4u ? at - 4u : 0u;
                bool isTag = at < firstImage;
                for (const uint32_t tag : tags)
                    isTag = isTag || tag == at;
                const uint32_t what = below(10);
                if (what < 5u && !isTag)
                    lower.push_back(sq(1u + below(15), 1u + below(8), 1u, at));
                else if (what < 5u && kind != Kind::Data && at >= firstImage)
                    lower.push_back(sq(15u, 9u + below(6), 1u, at));
                else if (what >= 5u && what < 7u && !isTag)
                    lower.push_back(isw(1u << below(4), 2u, 1u, at));
                else if (what == 7u && kind != Kind::Data && below(3) == 0u)
                    lower.push_back(sq(15u, 9u + below(6), 1u, tags[below(static_cast<uint32_t>(tags.size()))]));
                else
                    lower.push_back(kLowerNop);
            }
        }
        if (lower.size() > 2040u)
            lower.resize(2040u);

        std::vector<uint32_t> words(kMemory / 4u);
        for (size_t i = 0; i < words.size() / 2u; ++i)
        {
            words[2u * i] = i < lower.size() ? lower[i] : kLowerNop;
            words[2u * i + 1u] = kUpperNop | (i == lower.size() ? kEndBit : 0u);
        }
        Bytes code(kMemory);
        std::memcpy(code.data(), words.data(), code.size());
        VU1State state{};
        state.vf[0][3] = 1.0f;
        write(folder, n, code, data, state);
    }

    int mix(const std::string &from, const std::string &to)
    {
        std::vector<Bytes> codes, datas, states;
        for (int n = 0;; ++n)
        {
            Bytes code = read(prefix(from, n) + "code.bin");
            Bytes data = read(prefix(from, n) + "data.bin");
            Bytes state = read(prefix(from, n) + "state.bin");
            if (code.size() != kMemory || data.size() != kMemory || state.size() != sizeof(VU1State))
                break;
            codes.push_back(std::move(code));
            datas.push_back(std::move(data));
            states.push_back(std::move(state));
        }
        int made = 0;
        for (size_t a = 0; a < codes.size(); ++a)
            for (size_t b = 0; b < codes.size(); ++b)
            {
                if (a == b || codes[a] != codes[b])
                    continue;
                VU1State state{};
                std::memcpy(static_cast<void *>(&state), states[a].data(), sizeof(state));
                if (below(2) != 0u) // the buffers that go with the data
                {
                    VU1State other{};
                    std::memcpy(static_cast<void *>(&other), states[b].data(), sizeof(other));
                    state.top = other.top;
                    state.itop = other.itop;
                }
                write(to, made++, codes[a], datas[b], state);
            }
        return made;
    }
}

int main(int argc, char **argv)
{
    const bool mixing = argc == 4 && std::strcmp(argv[1], "--mix") == 0;
    if (!mixing && argc != 2)
    {
        std::fprintf(stderr, "usage: %s <folder> | --mix <captures> <folder>\n", argv[0]);
        return 2;
    }
    const std::string folder = argv[argc - 1];
    std::filesystem::create_directories(folder);
    int made = 0;
    if (mixing)
        made = mix(argv[2], folder);
    else
        for (; made < 1000; ++made)
            makeCase(folder, made, made < 500 ? Kind::Data : made < 900 ? Kind::Tags : Kind::Broken);
    std::printf("%d workloads in %s\n", made, folder.c_str());
    return made > 0 ? 0 : 1;
}
