// vu1_translate.cpp: translates the game's VU microprograms into C++ at build time (D14, findings/21).
//
// WHAT IT IS FOR
//   The VU1 microprograms run in PS2Recomp's VU1 interpreter (KNOWN_ISSUES
//   T2), the largest cost of the game thread in the first level
//   (findings/20 s.6, s.14). The programs are a closed list in the ELF
//   (findings/11), so they can be translated before the game runs.
//
// WHAT IT DOES (phase 1: same results as the interpreter by construction)
//   1. Reads the ELF's .DVP.ovlytab (entries of 12 bytes: name offset, LMA
//      in .vutext, VMA in VU micro memory) and .vutext. Each entry's chunk
//      runs from its LMA to the next entry's LMA, at most 0x800 bytes (the
//      8 bytes between two chunks of a group are the VIF tag of the next
//      one; a group's last chunk ends with a few bytes that are not code,
//      which are translated too and simply never match at run time).
//   2. Decodes every 64-bit instruction pair with the interpreter's own
//      decoder (Native::decode), once per distinct (address, pair).
//   3. Writes, for each distinct upper word, a function that runs that one
//      upper instruction (the interpreter's upper executor, forced inline
//      with the word as a constant: only that instruction's code is kept,
//      with its FMAC result and flag logic), and, for each pair, the decoded
//      pair as a constexpr object and a function that runs the interpreter's
//      per-pair step (forced inline) with it and with its upper word's
//      function. The compiler drops every branch the step takes on the
//      decoded fields. The upper functions are shared: 6,727 pairs use
//      about 1,600 distinct upper words, which keeps the build time down.
//      Likewise one function per distinct lower word (the lower executor,
//      vu/core/vu_core_lower_inl.h, inlined for that word).
//      Everything is spread over kFileCount (32) files (parallel
//      compilation) plus an index file with the tables of src/vu/vu1_native.h.
//   4. Splits each chunk into blocks (findings/21 s.24): straight-line runs
//      of pairs from a leader (chunk start, static branch target, after a
//      branch's or an E bit's delay slot) up to a branch, an E/D/T pair or
//      the next leader. A block function runs its body pairs one after
//      another (Native::blockPair*: no PC/branch/end tail, and a
//      hazard check only on the read lanes not settled at build time, see
//      MaskedTiming) and its last pair through the ordinary step. 32 more
//      files, vu1_native_blocks_N.cpp, with the block tables.
//   5. Marks the body pairs whose FMAC flag result (MAC and status) no flag
//      instruction can read before the next FMAC result replaces it
//      (findings/20 s.28): they run with kElide, and their flag entry is
//      left out when it could change nothing (its only sticky bits, Z and
//      S, already set). Every block starts only when its body cannot run
//      out of the run's cycle budget (blockCanEnterWithin, findings/20
//      s.29). Body pairs that never write VF0 or VI0 skip the step's reset
//      of those two registers (findings/20 s.33).
//
// USAGE
//   ben10_vu1_translate <game ELF> <output folder>
//   CMake runs it (target ben10_vu1_native) into generated/vu1/. The output
//   is the game's code, translated: never versioned.

#include "vu/core/vu_core.h"
#include "vu/vu1_lean.h"
#include "runtime/gs/gs_frontend.h"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <sstream>
#include <string>
#include <tuple>
#include <vector>

using ben10::vu::Core;
using ben10::vu::Native;

namespace
{
    // A file that already holds this text is not written again: its
    // modification time stays, so the build does not compile it again
    // (findings/58; patch 0113 does the same for the recompiler).
    void writeIfChanged(const std::filesystem::path &path, const std::string &text)
    {
        // Text mode both ways, as the files were always written ("\r\n" on
        // Windows compares equal).
        {
            std::ifstream in(path);
            if (in)
            {
                const std::string old((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                if (old == text)
                    return;
            }
        }
        std::ofstream(path) << text;
    }

    // Many small files: MSVC compiles each translated file slowly (every pair
    // inlines the step), so the work is spread over as many cores as there are.
    constexpr int kFileCount = 32;
    constexpr uint32_t kChunkMax = 0x800u;
    constexpr uint32_t kVuCodeSize = 0x4000u;

    struct Section
    {
        std::string name;
        uint32_t addr = 0, offset = 0, size = 0;
    };

    uint32_t u32(const std::vector<uint8_t> &d, size_t o)
    {
        uint32_t v = 0;
        std::memcpy(&v, d.data() + o, 4);
        return v;
    }
    uint16_t u16(const std::vector<uint8_t> &d, size_t o)
    {
        uint16_t v = 0;
        std::memcpy(&v, d.data() + o, 2);
        return v;
    }

    std::vector<Section> readSections(const std::vector<uint8_t> &elf)
    {
        // ELF32 header: e_shoff at 0x20, e_shentsize 0x2E, e_shnum 0x30, e_shstrndx 0x32.
        const uint32_t shoff = u32(elf, 0x20);
        const uint16_t shentsize = u16(elf, 0x2E), shnum = u16(elf, 0x30), shstrndx = u16(elf, 0x32);
        std::vector<Section> out(shnum);
        for (uint16_t i = 0; i < shnum; ++i)
        {
            const size_t h = shoff + static_cast<size_t>(i) * shentsize;
            out[i].name = std::to_string(u32(elf, h)); // name offset, resolved below
            out[i].addr = u32(elf, h + 0x0C);
            out[i].offset = u32(elf, h + 0x10);
            out[i].size = u32(elf, h + 0x14);
        }
        const uint32_t strOff = out[shstrndx].offset;
        for (auto &s : out)
        {
            const char *n = reinterpret_cast<const char *>(elf.data() + strOff + std::stoul(s.name));
            s.name = n;
        }
        return out;
    }

    const Section *find(const std::vector<Section> &secs, const char *name)
    {
        for (const auto &s : secs)
            if (s.name == name)
                return &s;
        return nullptr;
    }

    void usage(std::ostream &o, const Core::InstructionUsage &u)
    {
        o << "{.vfRead = {{{" << +u.vfRead[0].reg << "u, " << +u.vfRead[0].lanes << "u}, {"
          << +u.vfRead[1].reg << "u, " << +u.vfRead[1].lanes << "u}}}, "
          << ".vfWrite = {" << +u.vfWrite.reg << "u, " << +u.vfWrite.lanes << "u}, "
          << ".vfReadCount = " << +u.vfReadCount << "u, "
          << ".viRead = 0x" << std::hex << u.viRead << "u, .viWrite = 0x" << u.viWrite << std::dec << "u, "
          << ".accRead = " << +u.accRead << "u, .accWrite = " << +u.accWrite << "u, "
          << ".latency = " << +u.latency << "u, .vfLatency = " << +u.vfLatency << "u, .viLatency = " << +u.viLatency << "u, "
          << ".pipeline = static_cast<Core::Pipeline>(" << +static_cast<uint8_t>(u.pipeline) << "), "
          << ".waitQ = " << (u.waitQ ? "true" : "false")
          << ", .waitP = " << (u.waitP ? "true" : "false")
          << ", .readsClip = " << (u.readsClip ? "true" : "false")
          << ", .writesClip = " << (u.writesClip ? "true" : "false")
          << ", .delaysNextBranchRead = " << (u.delaysNextBranchRead ? "true" : "false")
          << ", .reserved = " << (u.reserved ? "true" : "false") << "}";
    }
}

int main(int argc, char **argv)
{
    if (argc != 3)
    {
        std::fprintf(stderr, "usage: %s <game ELF> <output folder>\n", argv[0]);
        return 2;
    }
    std::ifstream in(argv[1], std::ios::binary);
    if (!in)
    {
        std::fprintf(stderr, "vu1_translate: cannot open %s\n", argv[1]);
        return 1;
    }
    const std::vector<uint8_t> elf((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    const auto secs = readSections(elf);
    const Section *tab = find(secs, ".DVP.ovlytab");
    const Section *vutext = find(secs, ".vutext");
    if (!tab || !vutext)
    {
        std::fprintf(stderr, "vu1_translate: no .DVP.ovlytab or .vutext in %s\n", argv[1]);
        return 1;
    }

    // Overlay entries: +0 name offset, +4 LMA, +8 VMA.
    struct Entry
    {
        uint32_t lma, vma;
    };
    std::vector<Entry> entries;
    std::set<uint32_t> lmas;
    for (uint32_t o = 0; o + 12 <= tab->size; o += 12)
    {
        const Entry e{u32(elf, tab->offset + o + 4), u32(elf, tab->offset + o + 8)};
        entries.push_back(e);
        lmas.insert(e.lma);
    }
    const uint32_t vutextEnd = vutext->addr + vutext->size;

    // Distinct (address, lower, upper) pairs, in a stable order.
    std::set<std::tuple<uint32_t, uint32_t, uint32_t>> pairs;
    for (const Entry &e : entries)
    {
        auto next = lmas.upper_bound(e.lma);
        const uint32_t end = next != lmas.end() ? *next : vutextEnd;
        const uint32_t size = std::min(kChunkMax, end - e.lma);
        for (uint32_t p = 0; p + 8 <= size; p += 8)
        {
            const uint32_t pc = e.vma + p;
            if (pc + 8 > kVuCodeSize)
                break;
            const size_t off = vutext->offset + (e.lma - vutext->addr) + p;
            pairs.emplace(pc, u32(elf, off), u32(elf, off + 4));
        }
    }

    const std::filesystem::path outDir(argv[2]);
    std::filesystem::create_directories(outDir);
    std::vector<std::ostringstream> files(kFileCount);
    std::vector<std::ostringstream> tables(kFileCount);
    std::vector<size_t> counts(kFileCount, 0);
    for (auto &f : files)
        f << "// Generated by tools/vu1_translate from the game's ELF: do not edit, do not version.\n"
             "#include \"vu/vu1_native.h\"\n"
             "#include \"vu/core/vu_core_lower_inl.h\"\n\n"
                "using ben10::vu::Core;\nusing ben10::vu::Native;\nusing ben10::vu::NativeLower;\n\n"
             "#if defined(_MSC_VER)\n#define BEN10_VU1_NOINLINE __declspec(noinline)\n#else\n"
             "#define BEN10_VU1_NOINLINE __attribute__((noinline))\n#endif\n\n"
             "@UPPER_DECLS@"
             "namespace\n{\n"
             "    using Pair = Native::Pair;\n"
             "    using Frame = Native::Frame;\n"
             "    using Result = Native::Result;\n";

    // Distinct upper words, each with the file that defines its function.
    std::map<uint32_t, int> upperFile;
    for (const auto &[pc, lower, upper] : pairs)
        if (!upperFile.count(upper))
        {
            const int f = static_cast<int>(upperFile.size() % kFileCount);
            upperFile.emplace(upper, f);
        }
    std::vector<std::ostringstream> upperDecls(kFileCount);
    std::vector<std::ostringstream> lowerDecls(kFileCount);
    std::vector<std::set<uint32_t>> usedUppers(kFileCount);
    for (const auto &[upper, f] : upperFile)
    {
        char name[32];
        std::snprintf(name, sizeof(name), "u%08X", upper);
        files[f] << "\n    // upper 0x" << std::hex << upper << std::dec << "\n"
                 << "    }\n    namespace ben10::vu1_native::upper\n    {\n"
                 << "    BEN10_VU1_NOINLINE void " << name << "(Core &vu) { Native::execUpperWord<0x"
                 << std::hex << upper << std::dec << "u>(vu); }\n"
                 << "    }\n    namespace\n    {\n";
    }

    // Distinct lower words (pairs with the I bit hold an immediate there, not
    // an instruction), each with the file that defines its function.
    std::map<uint32_t, int> lowerFile;
    for (const auto &[pc, lower, upper] : pairs)
        if ((upper & 0x80000000u) == 0u && !lowerFile.count(lower))
        {
            const int f = static_cast<int>(lowerFile.size() % kFileCount);
            lowerFile.emplace(lower, f);
        }
    std::vector<std::set<uint32_t>> usedLowers(kFileCount);
    for (const auto &[lower, f] : lowerFile)
    {
        char name[32];
        std::snprintf(name, sizeof(name), "l%08X", lower);
        files[f] << "\n    // lower 0x" << std::hex << lower << std::dec << "\n"
                 << "    }\n    namespace ben10::vu1_native::lower\n    {\n"
                 << "    BEN10_VU1_NOINLINE void " << name
                 << "(Core &vu, uint8_t *vuData, uint32_t dataSize, GS &gs, PS2Memory *memory, uint32_t upper)"
                 << " { NativeLower::execLowerWord<0x" << std::hex << lower << std::dec
                 << "u>(vu, vuData, dataSize, gs, memory, upper); }\n"
                 << "    }\n    namespace\n    {\n";
    }

    // The interpreters (about 230 KB each) and the GS (about 115 KB) are on
    // the heap: four interpreters and a GS on the stack passed Windows'
    // default 1 MB main-thread stack ("Stack overflow", findings/19 s.11).
    const auto vuOwner = std::make_unique<Core>(Core::Unit::VU1);
    Core &vu = *vuOwner;
    // The same pairs decoded as VU0 code: a pair may run on VU0 only if it
    // decodes the same there (the EFU instructions, XGKICK and opcode 0x64
    // do not exist on VU0 and decode as reserved).
    const auto vu0Owner = std::make_unique<Core>(Core::Unit::VU0);
    Core &vu0 = *vu0Owner;
    std::vector<uint8_t> code(kVuCodeSize, 0);
    size_t n = 0;
    size_t vu0Pairs = 0; // pairs that may also run on VU0
    // Per pair, for the blocks below: its decode and whether it is valid on VU0.
    struct PairInfo
    {
        Core::DecodedInstructionPair decoded;
        bool vu0 = false;
    };
    std::map<std::tuple<uint32_t, uint32_t, uint32_t>, PairInfo> pairInfo;
    for (const auto &[pc, lower, upper] : pairs)
    {
        std::memcpy(code.data() + pc, &lower, 4);
        std::memcpy(code.data() + pc + 4, &upper, 4);
        const Core::DecodedInstructionPair d = Native::decode(vu, code.data(), pc);
        bool vu0Same = false;
        if (pc + 8u <= 0x1000u) // VU0 micro memory is 4 KB
        {
            const Core::DecodedInstructionPair d0 = Native::decode(vu0, code.data(), pc);
            std::ostringstream a, b;
            usage(a, d.lowerUsage);
            usage(a, d.upperUsage);
            usage(b, d0.lowerUsage);
            usage(b, d0.upperUsage);
            vu0Same = a.str() == b.str() && d.iBit == d0.iBit && d.eBit == d0.eBit && d.mBit == d0.mBit &&
                      d.dBit == d0.dBit && d.tBit == d0.tBit && d.upperVfShadowReg == d0.upperVfShadowReg &&
                      d.suppressedLowerVf == d0.suppressedLowerVf;
            if (vu0Same)
                ++vu0Pairs;
        }
        pairInfo[{pc, lower, upper}] = PairInfo{d, vu0Same};
        const int f = static_cast<int>(n % kFileCount);
        char id[32];
        std::snprintf(id, sizeof(id), "p%04X_%zu", pc, n);
        std::ostringstream &o = files[f];
        o << "\n    // 0x" << std::hex << pc << ": lower 0x" << lower << ", upper 0x" << upper << std::dec << "\n";
        o << "    constexpr Pair k_" << id << "{.lower = 0x" << std::hex << d.lower << "u, .upper = 0x" << d.upper << std::dec << "u,\n"
          << "        .lowerUsage = ";
        usage(o, d.lowerUsage);
        o << ",\n        .upperUsage = ";
        usage(o, d.upperUsage);
        o << ",\n        .iBit = " << (d.iBit ? "true" : "false") << ", .eBit = " << (d.eBit ? "true" : "false")
          << ", .mBit = " << (d.mBit ? "true" : "false") << ", .dBit = " << (d.dBit ? "true" : "false")
          << ", .tBit = " << (d.tBit ? "true" : "false")
          << ", .upperVfShadowReg = " << +d.upperVfShadowReg << "u, .suppressedLowerVf = " << +d.suppressedLowerVf << "u};\n";
        char upperName[32];
        std::snprintf(upperName, sizeof(upperName), "u%08X", upper);
        if (usedUppers[f].insert(upper).second && upperFile[upper] != f)
            upperDecls[f] << "    void " << upperName << "(Core &vu);\n";
        if ((upper & 0x80000000u) != 0u)
        {
            // I bit: the lower word is an immediate, no lower instruction.
            o << "    Result " << id << "(Core &vu, Frame &frame) { return Native::execPairUpper<&ben10::vu1_native::upper::"
              << upperName << ", k_" << id << ">(vu, k_" << id << ", frame); }\n";
        }
        else
        {
            char lowerName[32];
            std::snprintf(lowerName, sizeof(lowerName), "l%08X", lower);
            if (usedLowers[f].insert(lower).second && lowerFile[lower] != f)
                lowerDecls[f] << "    void " << lowerName
                              << "(Core &vu, uint8_t *vuData, uint32_t dataSize, GS &gs, PS2Memory *memory, uint32_t upper);\n";
            o << "    Result " << id << "(Core &vu, Frame &frame) { return Native::execPairUpperLower<&ben10::vu1_native::upper::"
              << upperName << ", &ben10::vu1_native::lower::" << lowerName << ", k_" << id << ">(vu, k_" << id << ", frame); }\n";
        }
        tables[f] << "        {0x" << std::hex << pc << "u, 0x" << lower << "u, 0x" << upper << std::dec << "u, &" << id
                  << ", " << (vu0Same ? "true" : "false") << "},\n";
        ++counts[f];
        ++n;
    }

    // The block bounds (blockCanEnterWithin) assume no result takes longer
    // than kMaxPipelineLatency cycles.
    for (const auto &[key, info] : pairInfo)
    {
        const auto &d = info.decoded;
        const uint32_t latency = std::max<uint32_t>({d.upperUsage.latency, d.upperUsage.vfLatency, d.lowerUsage.latency,
                                                     d.lowerUsage.vfLatency, d.lowerUsage.viLatency});
        if (latency > Native::kMaxPipelineLatency)
        {
            std::fprintf(stderr, "vu1_translate: pair at 0x%x has latency %u, above kMaxPipelineLatency\n",
                         std::get<0>(key), latency);
            return 1;
        }
    }

    // The longest time from a pair's issue until a VF, VI or ACC result it
    // writes is due (the cycle it marks in m_vfReady/m_viReady/m_accReady),
    // over every instruction the decoder knows, for VU1 and VU0
    // (findings/21 s.32). The latency fields depend only on the opcode
    // fields, so one word per opcode is enough: every lower opcode (bits
    // 31:25, and the 11 special bits of the 0x40 form) with a NOP upper, and
    // every upper opcode (bits 10:0 hold the opcode and the special bits)
    // with a NOP lower, the other fields set to registers 1-3 and all lanes.
    // A result written before a block is entered is then due at most
    // kMaxWriteLatency - 1 cycles after the block's first pair can issue.
    uint32_t kMaxWriteLatency = 1u; // ACC: forwarded to the next pair
    {
        std::vector<uint8_t> probeCode(16u, 0u);
        const auto writeLatency = [&](const Core &unit, uint32_t lower, uint32_t upper)
        {
            std::memcpy(probeCode.data(), &lower, 4);
            std::memcpy(probeCode.data() + 4, &upper, 4);
            const Core::DecodedInstructionPair d = Native::decode(unit, probeCode.data(), 0u);
            uint32_t m = 0;
            const auto vfLat = [](const Core::InstructionUsage &u)
            { return u.vfLatency != 0u ? u.vfLatency : u.latency; };
            if (d.lowerUsage.vfWrite.reg != 0u)
                m = std::max<uint32_t>(m, vfLat(d.lowerUsage));
            if (d.upperUsage.vfWrite.reg != 0u)
                m = std::max<uint32_t>(m, vfLat(d.upperUsage));
            if ((d.lowerUsage.viWrite & 0xFFFEu) != 0u)
                m = std::max<uint32_t>(m, d.lowerUsage.viLatency != 0u ? d.lowerUsage.viLatency : d.lowerUsage.latency);
            return m;
        };
        constexpr uint32_t kNopUpper = 0x000002FFu, kNopLower = 0x8000033Cu;
        constexpr uint32_t kLowerFields = (1u << 21) | (2u << 16) | (3u << 11); // dest/ft-it/fs-is
        constexpr uint32_t kUpperFields = (0xFu << 21) | (2u << 16) | (1u << 11);
        for (const Core *unit : {static_cast<const Core *>(&vu), static_cast<const Core *>(&vu0)})
        {
            for (uint32_t op = 0; op < 128u; ++op)
                for (uint32_t low = 0; low < (op == 0x40u ? 2048u : 1u); ++low)
                {
                    const uint32_t lowBits = op == 0x40u ? low : 0x1u; // 0x1: a small immediate
                    kMaxWriteLatency = std::max(kMaxWriteLatency,
                                                writeLatency(*unit, (op << 25) | (0xFu << 21) | (2u << 16) | (3u << 11) | lowBits, kNopUpper));
                    kMaxWriteLatency = std::max(kMaxWriteLatency,
                                                writeLatency(*unit, (op << 25) | kLowerFields | lowBits, kNopUpper));
                }
            for (uint32_t low = 0; low < 2048u; ++low)
                kMaxWriteLatency = std::max(kMaxWriteLatency, writeLatency(*unit, kNopLower, kUpperFields | low));
        }
        if (kMaxWriteLatency > Native::kMaxPipelineLatency)
        {
            std::fprintf(stderr, "vu1_translate: a write latency of %u is above kMaxPipelineLatency\n", kMaxWriteLatency);
            return 1;
        }
    }

    // The upper words execUpperT runs through applyFmacDest/applyFmacDestAcc
    // (FMAC arithmetic: the ADD/SUB/MUL/MADD/MSUB families and OPMULA/
    // OPMSUB), with the operands they read (findings/21 s.32).
    struct FmacForm
    {
        bool arith = false;
        bool opForm = false;   // OPMULA/OPMSUB
        bool fullFt = false;   // reads FT in every lane it writes
        int broadcast = -1;    // reads FT's lane (component) only
        bool readsAcc = false; // MADD/MSUB families, OPMSUB
    };
    const auto fmacForm = [](uint32_t upperWord)
    {
        FmacForm f;
        const uint32_t op = upperWord & 0x3Fu;
        const bool special = op >= 0x3Cu;
        const uint32_t o = special ? ((upperWord & 3u) | ((upperWord >> 4) & 0x7Cu)) : op;
        // The same opcode numbers in both groups, except OPMSUB (0x2E,
        // reads ACC) and OPMULA (special 0x2E, does not).
        const bool bc = o <= 0x0Fu || (o >= 0x18u && o <= 0x1Bu);
        const bool qi = o == 0x1Cu || o == 0x1Eu || (o >= 0x20u && o <= 0x27u);
        const bool full = o == 0x28u || o == 0x29u || o == 0x2Au || o == 0x2Cu || o == 0x2Du || o == 0x2Eu;
        if (!(bc || qi || full))
            return f;
        f.arith = true;
        f.opForm = o == 0x2Eu;
        f.fullFt = full;
        if (bc)
            f.broadcast = static_cast<int>(o & 3u);
        f.readsAcc = (o >= 0x08u && o <= 0x0Fu) || o == 0x21u || o == 0x23u || o == 0x25u || o == 0x27u || o == 0x29u ||
                     o == 0x2Du || (o == 0x2Eu && !special);
        return f;
    };

    // ---- Blocks (findings/21 s.24) ----------------------------------------
    // A block is a straight-line run of pairs of one overlay chunk, starting
    // at a leader: the chunk's first pair, a static branch target, or the
    // pair after a branch's delay slot or after an E bit's delay slot (where
    // the run loop next dispatches). Its body pairs (no branch, no E/D/T
    // bit, no reserved instruction) run inline one after another
    // (Native::blockPair*); its last pair runs through the
    // ordinary per-pair step, which sets the PC and handles branches and
    // ends. A block needs at least one body pair.
    constexpr size_t kBlockMax = 64; // pairs per block
    struct Block
    {
        uint32_t pc = 0;
        std::vector<std::pair<uint32_t, uint32_t>> words; // (lower, upper) per pair
        bool vu0 = true;
        // The last word is the delay slot of the branch or E bit that ends
        // the block, run in the block after it (findings/21 s.33).
        bool delay = false;
    };
    std::map<std::pair<uint32_t, std::vector<std::pair<uint32_t, uint32_t>>>, Block> blocks;
    // Where static branches go, in every chunk: a program longer than one
    // chunk (256 pairs) branches into another one, whose blocks would not
    // start there (findings/68). Such a target starts a block of its own in
    // every chunk that has the address, without ending the block that runs
    // through it.
    std::set<uint32_t> farTargets;
    for (const Entry &e : entries)
    {
        auto next = lmas.upper_bound(e.lma);
        const uint32_t end = next != lmas.end() ? *next : vutextEnd;
        const uint32_t size = std::min(kChunkMax, end - e.lma);
        for (uint32_t p = 0; p + 8 <= size && e.vma + p + 8 <= kVuCodeSize; p += 8)
        {
            const size_t off = vutext->offset + (e.lma - vutext->addr) + p;
            const uint32_t lower = u32(elf, off), upper = u32(elf, off + 4), pc = e.vma + p;
            const uint32_t op = lower >> 25;
            if ((upper & 0x80000000u) != 0u || op == 0x24u || op == 0x25u ||
                pairInfo.at({pc, lower, upper}).decoded.lowerUsage.pipeline != Core::PipelineBranch)
                continue;
            int32_t imm = static_cast<int32_t>(lower & 0x7FFu);
            if (imm & 0x400)
                imm -= 0x800;
            const uint32_t target = (pc + 8u + static_cast<uint32_t>(imm * 8)) & 0x3FFFu;
            if (target < e.vma || target >= e.vma + size)
                farTargets.insert(target);
        }
    }
    for (const Entry &e : entries)
    {
        auto next = lmas.upper_bound(e.lma);
        const uint32_t end = next != lmas.end() ? *next : vutextEnd;
        const uint32_t size = std::min(kChunkMax, end - e.lma);
        struct Item
        {
            uint32_t pc, lower, upper;
            const PairInfo *info;
        };
        std::vector<Item> seq;
        for (uint32_t p = 0; p + 8 <= size; p += 8)
        {
            const uint32_t pc = e.vma + p;
            if (pc + 8 > kVuCodeSize)
                break;
            const size_t off = vutext->offset + (e.lma - vutext->addr) + p;
            const uint32_t lower = u32(elf, off), upper = u32(elf, off + 4);
            seq.push_back({pc, lower, upper, &pairInfo.at({pc, lower, upper})});
        }
        const auto isBranch = [](const Item &it)
        { return it.info->decoded.lowerUsage.pipeline == Core::PipelineBranch; };
        const auto endsBody = [&](const Item &it)
        {
            const auto &d = it.info->decoded;
            return isBranch(it) || d.eBit || d.dBit || d.tBit || d.upperUsage.reserved || d.lowerUsage.reserved;
        };
        std::set<size_t> leaders{0u};
        for (size_t i = 0; i < seq.size(); ++i)
        {
            const auto &d = seq[i].info->decoded;
            if (isBranch(seq[i]) || d.eBit)
                leaders.insert(i + 2);
            if (d.dBit || d.tBit || d.upperUsage.reserved || d.lowerUsage.reserved)
                leaders.insert(i + 1);
            // B, BAL and the IBxx compares: PC-relative, known here (JR/JALR
            // are not). target = pc + 8 + imm11 * 8, as the lower executor.
            const uint32_t op = seq[i].lower >> 25;
            if ((seq[i].upper & 0x80000000u) == 0u && isBranch(seq[i]) && op != 0x24u && op != 0x25u)
            {
                int32_t imm = static_cast<int32_t>(seq[i].lower & 0x7FFu);
                if (imm & 0x400)
                    imm -= 0x800;
                const uint32_t target = (seq[i].pc + 8u + static_cast<uint32_t>(imm * 8)) & 0x3FFFu;
                if (target >= seq.front().pc && target <= seq.back().pc)
                    leaders.insert((target - seq.front().pc) / 8u);
            }
        }
        std::set<size_t> starts = leaders;
        for (uint32_t t : farTargets)
            if (!seq.empty() && t >= seq.front().pc && t <= seq.back().pc)
                starts.insert((t - seq.front().pc) / 8u);
        // (a std::set: a start added below, after l, is still visited)
        for (const size_t l : starts)
        {
            if (l >= seq.size())
                continue;
            // Body: l, l+1, ... while the pair can be a body pair and the
            // next one exists, is not a leader and the block is not full.
            size_t last = l;
            while (last + 1 < seq.size() && !endsBody(seq[last]) && !leaders.count(last + 1) &&
                   last + 1 - l + 1 <= kBlockMax)
                ++last;
            // A block that is full: the next one goes on after it.
            if (last + 1u - l >= kBlockMax && !endsBody(seq[last]) && last + 1u < seq.size())
                starts.insert(last + 1u);
            if (endsBody(seq[last]) && (seq[last].info->decoded.upperUsage.reserved || seq[last].info->decoded.lowerUsage.reserved))
                --last; // never run a reserved pair from a block (falls back)
            if (last <= l)
                continue; // no body pair: nothing to gain
            Block b;
            b.pc = seq[l].pc;
            // A branch or an E bit ends the block: its delay slot pair runs
            // next, through the run loop's checks and the ordinary step;
            // the block runs it itself (not a reserved pair: those fall
            // back to the interpreter).
            const auto &ld = seq[last].info->decoded;
            size_t end = last;
            if ((isBranch(seq[last]) || ld.eBit) && !ld.dBit && !ld.tBit && last + 1 < seq.size() &&
                !seq[last + 1].info->decoded.upperUsage.reserved && !seq[last + 1].info->decoded.lowerUsage.reserved)
            {
                end = last + 1;
                b.delay = true;
            }
            for (size_t i = l; i <= end; ++i)
            {
                b.words.emplace_back(seq[i].lower, seq[i].upper);
                b.vu0 = b.vu0 && seq[i].info->vu0;
            }
            auto key = std::make_pair(b.pc, b.words);
            blocks.emplace(std::move(key), std::move(b));
        }
    }

    // ---- Lean blocks, step 1: the analysis (findings/54 s.3-4) --------------
    // Which blocks a lean translation could run: every body pair (all but
    // the last pair, which ends the block through the ordinary step, and
    // the delay slot) made of instructions the lean code will support.
    // Upper: every FMAC-pipeline instruction (arithmetic, MAX/MINI, ABS,
    // FTOI/ITOF, CLIP, OPMULA/OPMSUB, NOP). Lower: NOP, LQ/SQ/LQI/SQI,
    // ILW/ISW, the integer ALU (IADD, ISUB, IADDI, IADDIU, ISUBIU, IAND,
    // IOR), MOVE/MR32/MTIR/MFIR, DIV/SQRT/RSQRT/WAITQ, the MAC and clip
    // flag reads (FMEQ/FMAND/FMOR, FCEQ/FCAND/FCOR/FCGET) and the I-bit
    // immediate; not XGKICK, the EFU, FCSET or the status flag
    // instructions, ILWR/ISWR, LQD/SQD, the random unit or MFP. XTOP/XITOP
    // (reads of TOP and ITOP) are supported since findings/61 s.9.
    // For each eligible block the static schedule: the cycle offset of each
    // body pair from the first, from the hazards between body pairs (a
    // read waits until the latest write of the lane is due; the FDIV unit
    // takes one DIV/SQRT/RSQRT at a time; WAITQ waits for it), assuming no
    // stall at entry (the lean block checks that). The report
    // (lean_report.txt next to the generated code) lists them; nothing
    // runs them yet.
    {
        const auto lowerSupported = [](uint32_t lower, uint32_t upper) -> const char *
        {
            if ((upper & 0x80000000u) != 0u)
                return nullptr; // I bit: an immediate, no lower instruction
            if (lower == 0u || lower == 0x8000033Cu)
                return nullptr; // NOP
            const uint32_t op = (lower >> 25) & 0x7Fu;
            switch (op)
            {
            case 0x00: case 0x01: case 0x04: case 0x05: case 0x08: case 0x09:
            case 0x10: case 0x12: case 0x13: case 0x18: case 0x1A: case 0x1B: case 0x1C:
                return nullptr;
            case 0x40:
            {
                const uint32_t funct = lower & 0x3Fu;
                if (funct == 0x30u || funct == 0x31u || funct == 0x32u || funct == 0x34u || funct == 0x35u)
                    return nullptr;
                if (funct >= 0x3Cu)
                {
                    const uint32_t funct2 = (lower & 3u) | ((lower >> 4) & 0x7Cu);
                    switch (funct2)
                    {
                    case 0x30: case 0x31: case 0x34: case 0x35: case 0x38: case 0x39: case 0x3A: case 0x3B:
                    case 0x3C: case 0x3D: case 0x68: case 0x69:
                        return nullptr;
                    case 0x6C: return "XGKICK";
                    case 0x36: case 0x37: return "LQD/SQD";
                    case 0x3E: case 0x3F: return "ILWR/ISWR";
                    case 0x40: case 0x41: case 0x42: case 0x43: return "random unit";
                    case 0x64: return "MFP";
                    case 0x7B: return "WAITP";
                    default: return funct2 >= 0x70u ? "EFU" : "other special";
                    }
                }
                return "other";
            }
            case 0x11: return "FCSET";
            case 0x14: case 0x15: case 0x16: case 0x17: return "status flags";
            default: return op >= 0x20u && op <= 0x2Fu ? "branch" : "other";
            }
        };
        std::ostringstream report;
        size_t leanBlocks = 0, leanPairs = 0;
        std::map<std::string, size_t> reasons;
        for (const auto &[key, block] : blocks)
        {
            const size_t count = block.words.size() - (block.delay ? 1u : 0u);
            const size_t body = count - 1u; // body pairs: 0 .. count - 2
            const char *why = nullptr;
            for (size_t i = 0; i < body && !why; ++i)
                why = lowerSupported(block.words[i].first, block.words[i].second);
            if (why)
            {
                ++reasons[why];
                continue;
            }
            // Static schedule of the body pairs.
            uint64_t vfReady[32][4]{}, viReady[16]{}, accReady[4]{};
            uint64_t fdivReady = 0, cycle = 0;
            size_t fmacOps = 0, flagReads = 0, stores = 0, loads = 0, divs = 0, stalls = 0;
            std::ostringstream offsets;
            for (size_t i = 0; i < body; ++i)
            {
                const uint32_t pc = block.pc + static_cast<uint32_t>(i) * 8u;
                const auto &[lower, upper] = block.words[i];
                const auto &d = pairInfo.at({pc, lower, upper}).decoded;
                uint64_t ready = i == 0 ? 0u : cycle + 1u;
                const uint64_t earliest = ready;
                const auto readVf = [&](const Core::VfAccess &a)
                {
                    for (uint32_t bit = 0; bit < 4u; ++bit)
                        if (a.reg != 0u && (a.lanes & (1u << bit)) != 0u)
                            ready = std::max(ready, vfReady[a.reg][3u - bit]);
                };
                for (uint32_t k = 0; k < d.upperUsage.vfReadCount; ++k)
                    readVf(d.upperUsage.vfRead[k]);
                for (uint32_t k = 0; k < d.lowerUsage.vfReadCount; ++k)
                    readVf(d.lowerUsage.vfRead[k]);
                for (uint32_t r = 1; r < 16u; ++r)
                    if (((d.upperUsage.viRead | d.lowerUsage.viRead) & (1u << r)) != 0u)
                        ready = std::max(ready, viReady[r]);
                for (uint32_t bit = 0; bit < 4u; ++bit)
                    if (((d.upperUsage.accRead | d.lowerUsage.accRead) & (1u << bit)) != 0u)
                        ready = std::max(ready, accReady[3u - bit]);
                const bool fdiv = d.lowerUsage.pipeline == Core::PipelineFdiv;
                if (fdiv || d.lowerUsage.waitQ)
                    ready = std::max(ready, fdivReady);
                if (ready > earliest)
                    ++stalls;
                cycle = ready;
                offsets << (i ? " " : "") << cycle;
                const auto vfLatency = [](const Core::InstructionUsage &u)
                { return u.vfLatency != 0u ? u.vfLatency : u.latency; };
                const auto writeVf = [&](const Core::VfAccess &w, uint32_t latency)
                {
                    for (uint32_t bit = 0; bit < 4u; ++bit)
                        if (w.reg != 0u && (w.lanes & (1u << bit)) != 0u)
                            vfReady[w.reg][3u - bit] = cycle + latency;
                };
                writeVf(d.lowerUsage.vfWrite, vfLatency(d.lowerUsage));
                writeVf(d.upperUsage.vfWrite, vfLatency(d.upperUsage));
                const uint32_t viLatency = d.lowerUsage.viLatency != 0u ? d.lowerUsage.viLatency : d.lowerUsage.latency;
                for (uint32_t r = 1; r < 16u; ++r)
                    if ((d.lowerUsage.viWrite & (1u << r)) != 0u)
                        viReady[r] = cycle + viLatency;
                for (uint32_t bit = 0; bit < 4u; ++bit)
                    if ((d.upperUsage.accWrite & (1u << bit)) != 0u)
                        accReady[3u - bit] = cycle + 1u; // kAccForwardLatency
                if (fdiv)
                {
                    fdivReady = cycle + d.lowerUsage.latency;
                    ++divs;
                }
                if (fmacForm(upper).arith)
                    ++fmacOps;
                const uint32_t op = (lower >> 25) & 0x7Fu;
                if ((upper & 0x80000000u) == 0u)
                {
                    if (op == 0x10u || op == 0x12u || op == 0x13u || op == 0x18u || op == 0x1Au || op == 0x1Bu || op == 0x1Cu)
                        ++flagReads;
                    if (op == 0x01u || op == 0x05u || (op == 0x40u && (lower & 0x3Fu) >= 0x3Cu &&
                                                       ((lower & 3u) | ((lower >> 4) & 0x7Cu)) == 0x35u))
                        ++stores;
                    if (op == 0x00u || op == 0x04u || (op == 0x40u && (lower & 0x3Fu) >= 0x3Cu &&
                                                       ((lower & 3u) | ((lower >> 4) & 0x7Cu)) == 0x34u))
                        ++loads;
                }
            }
            ++leanBlocks;
            leanPairs += body;
            report << "0x" << std::hex << block.pc << std::dec << ": " << body << " body pairs, " << cycle + 1u
                   << " cycles (" << stalls << " stalls), FMAC " << fmacOps << ", loads " << loads << ", stores " << stores
                   << ", flag reads " << flagReads << ", FDIV " << divs << "; issue " << offsets.str() << "\n";
        }
        std::ostringstream head;
        head << "lean blocks (findings/54 step 1): " << leanBlocks << " of " << blocks.size() << " blocks, " << leanPairs
             << " body pairs\n";
        for (const auto &[why, n] : reasons)
            head << "  not lean (" << why << " in a body pair): " << n << " blocks\n";
        std::ofstream(outDir / "lean_report.txt") << head.str() << report.str();
        std::fprintf(stderr, "%s", head.str().c_str());
    }

    // Block files: the decoded pairs again as constants (each file is its
    // own translation unit), one function per block, and the block table.
    std::vector<std::ostringstream> blockFiles(kFileCount);
    std::vector<std::ostringstream> blockTables(kFileCount);
    std::vector<std::set<uint32_t>> blockUppers(kFileCount), blockLowers(kFileCount);
    std::vector<size_t> blockCounts(kFileCount, 0);
    size_t blockPairs = 0;
    size_t elidedPairs = 0;
    size_t noZeroResetPairs = 0;
    size_t knownNormalPairs = 0;
    size_t delayBlocks = 0;
    size_t selfLoopBlocks = 0;
    // Whether a pair can write VF0 or VI0, asked of the interpreter's own
    // executors (Native::upperLowerMayWriteZeroRegs).
    const auto probeGsOwner = std::make_unique<GS>();
    GS &probeGs = *probeGsOwner;
    std::vector<uint8_t> probeData(16384u, 0u);
    const auto zeroProbeOwner = std::make_unique<Core>(Core::Unit::VU1);
    Core &zeroProbe = *zeroProbeOwner;
    std::map<std::pair<uint32_t, uint32_t>, bool> zeroMemo;
    const auto mayWriteZero = [&](uint32_t lower, uint32_t upper)
    {
        auto it = zeroMemo.find({lower, upper});
        if (it == zeroMemo.end())
            it = zeroMemo.emplace(std::make_pair(lower, upper),
                                  Native::upperLowerMayWriteZeroRegs(zeroProbe, probeGs, probeData.data(),
                                                                              static_cast<uint32_t>(probeData.size()), lower, upper))
                     .first;
        return it->second;
    };
    // Whether an upper word queues an FMAC flag entry, asked once per word
    // of the interpreter itself (Native::upperQueuesFmacFlags).
    const auto probeOwner = std::make_unique<Core>(Core::Unit::VU1);
    Core &probe = *probeOwner;
    std::map<uint32_t, bool> queuesFmacMemo;
    const auto queuesFmac = [&](uint32_t upper)
    {
        auto it = queuesFmacMemo.find(upper);
        if (it == queuesFmacMemo.end())
            it = queuesFmacMemo.emplace(upper, Native::upperQueuesFmacFlags(probe, upper)).first;
        return it->second;
    };
    // ---- Lean block bodies (findings/56) ---------------------------------
    // What the body loop below records of each body pair for the lean body.
    struct LeanPair
    {
        uint32_t lower = 0, upper = 0;
        uint8_t known = 0; // execUpperT's kKnownNormal bits 0-2
        uint8_t u0 = 0, u1 = 0, l0 = 0, l1 = 0, acc = 0;
        uint16_t vi = 0;
        std::set<std::pair<size_t, uint32_t>> extra; // in-flight body writes read: (index, latency)
    };
    size_t leanBlocks = 0, leanBodyPairs = 0;
    std::map<std::string, size_t> leanNot; // why blocks got no lean body
    // The lean body of a block as C++ (inserted after the block's entry
    // check), or "" when the block does not qualify. Every decision the
    // exact body takes per pair at run time is taken here (src/vu/
    // vu1_lean.h explains the scheme): the issue cycle of every body pair
    // (entry + its offset in the static schedule T, with the waits for
    // earlier body pairs in it, findings/61 s.7; the wait for what came
    // before is checked at entry), which flag result
    // each flag read sees, which Q value each Q read sees, which flag
    // results are left for after the body.
    constexpr size_t kLeanVu0MinPairs = 16; // body pairs of a straight-line VU0 block given a lean body
    std::vector<std::string> leanIssue; // each body pair's issue cycle in the last lean body emitted
    // Called twice per block: `fast` (the fast VU math option, findings/57)
    // and not. The fast copy of a loop body also keeps looping by itself
    // (findings/68): while the block's branch is taken, the branch pair and
    // the delay slot pair run as lean pairs too (lp's last two entries), the
    // registers stay in locals, and what is in flight at the end of a pass
    // (flag results, Q) is carried to the next one in locals, at cycles
    // known here. Only the last pass commits its state and runs the exact
    // tail. `edges`: the reads of the next pass that a write of this one
    // could delay; bound: the block's cycle bound (blockCanEnterWithin).
    struct LeanEdge
    {
        size_t reader = 0, writer = 0;
        uint32_t latency = 0;
    };
    size_t leanLoops = 0;
    std::map<std::string, size_t> leanLoopNot; // why loop bodies do not loop inside
    std::map<std::string, size_t> leanTailNot; // why blocks run the exact tail
    size_t leanFull = 0;
    constexpr size_t kLeanStraightMinPairs = 6;
    // A VU0 program in one straight line, from the lean body emitted last
    // (vu/vu0_programs.h, findings/71): the body's pairs only, between the
    // EE's registers.
    std::ostringstream vu0Programs, vu0ProgramTable;
    size_t vu0ProgramCount = 0;
    const auto emitLean = [&](const Block &block, size_t count, const char *bid, bool selfLoop, const std::vector<LeanPair> &lp,
                              const std::vector<LeanEdge> &edges, uint64_t bound, bool fast) -> std::string
    {
        using NL = ben10::vu::NativeLean;
        const size_t n = count - 1; // body pairs
        const auto refuse = [&](const char *why)
        {
            if (fast)
                ++leanNot[why];
            return std::string();
        };
        // Loop bodies, where the VU1 time goes (findings/54 s.1), and the
        // long straight-line blocks VU0 code can run: the game calls its
        // VU0 programs (the skinning, findings/21 s.19) once per animated
        // object, so their bodies run hundreds of times a frame without
        // looping (findings/61 s.7). Each lean body adds to the build, so
        // short blocks get none.
        // (VU1's straight-line blocks: the fast copy only, findings/68.)
        // With `full` the fast copy runs the whole block: also its last
        // pair, or its branch and the delay slot, and leaves with the next
        // PC set (findings/68). Without it the body only, and then the exact
        // tail.
        bool full = fast && lp.size() > n;
        const auto bodyOnly = [&]() -> const char *
        {
            if (n < 5u)
                return "fewer than 5 body pairs";
            if (!selfLoop && !(block.vu0 ? n >= kLeanVu0MinPairs : (fast && n >= kLeanStraightMinPairs)))
                return "short straight-line block";
            return nullptr;
        };
        if (lp.size() < n || (!full && bodyOnly() != nullptr))
            return refuse("short, tail not known");
        if (full && lp.size() < 3u)
            return refuse("2 pairs");
        bool loop = full && selfLoop;
        const auto noLoop = [&](const char *why)
        {
            if (loop)
                ++leanLoopNot[why];
            loop = false;
        };
        size_t m = full ? lp.size() : n; // the pairs the lean code runs
        const auto fs = [](uint32_t w) { return (w >> 11) & 0x1Fu; };
        const auto ft = [](uint32_t w) { return (w >> 16) & 0x1Fu; };
        const auto fd = [](uint32_t w) { return (w >> 6) & 0x1Fu; };
        const auto vis = [](uint32_t w) { return (w >> 11) & 0xFu; };
        const auto vit = [](uint32_t w) { return (w >> 16) & 0xFu; };
        const auto vid = [](uint32_t w) { return (w >> 6) & 0xFu; };
        // What each pair is, and whether the lean code runs it.
        std::vector<NL::UpperInfo> ui(m);
        std::vector<NL::LowerKind> lk(m);
        std::vector<bool> ibit(m), fmacQ(m), clipQ(m);
        for (size_t i = 0; i < m; ++i)
        {
            const uint32_t pc = block.pc + static_cast<uint32_t>(i) * 8u;
            const auto &d = pairInfo.at({pc, lp[i].lower, lp[i].upper}).decoded;
            const char *why = nullptr;
            ibit[i] = (lp[i].upper & 0x80000000u) != 0u;
            if (!NL::upperSupported(lp[i].upper))
                why = "upper word not supported";
            else
            {
                ui[i] = NL::upperInfo(lp[i].upper);
                // (the branch itself: the condition below)
                lk[i] = (ibit[i] || (i == n && block.delay)) ? NL::kLowerNop : NL::lowerKind(lp[i].lower);
                if (lk[i] == NL::kLowerNone)
                    why = "lower word not supported";
                else if (d.suppressedLowerVf != 0u ||
                         (d.lowerUsage.vfWrite.reg != 0u && d.lowerUsage.vfWrite.reg == d.upperUsage.vfWrite.reg))
                    why = "both words write one VF register";
                fmacQ[i] = ui[i].kind == NL::kUpperFmac;
                clipQ[i] = ui[i].kind == NL::kUpperClip || lk[i] == NL::kLowerFcset;
                if (why == nullptr && ui[i].kind == NL::kUpperClip && lk[i] == NL::kLowerFcset)
                    why = "CLIP and FCSET in one pair";
                if (why == nullptr && lk[i] == NL::kLowerXgkick)
                {
                    // (the exact copy keeps its stores until the commit)
                    if (!fast)
                        why = "XGKICK";
                    noLoop("XGKICK in the body");
                }
                if (why == nullptr && fmacQ[i] != queuesFmac(lp[i].upper))
                    why = "flag entry not as expected";
            }
            if (i >= n && why == nullptr)
            {
                if (d.eBit || d.dBit || d.tBit)
                    why = "E, D or T bit in the tail";
                else if ((d.lowerUsage.pipeline == Core::PipelineBranch) != (i == n && block.delay))
                    why = "a branch in the delay slot, or none before it";
                else if (loop && NL::lowerIsFdiv(lk[i]))
                    noLoop("FDIV in the delay slot");
            }
            if (why == nullptr)
                continue;
            if (i < n)
                return refuse(why);
            full = false;
            ++leanTailNot[why];
            break;
        }
        // B, JR and the IBxx compares (not BAL and JALR, which write a VI).
        const bool branch = full && block.delay;
        const uint32_t branchOp = branch ? lp[n].lower >> 25 : 0u;
        if (branch && branchOp != 0x20u && branchOp != 0x24u && branchOp != 0x28u && branchOp != 0x29u &&
            !(branchOp >= 0x2Cu && branchOp <= 0x2Fu))
        {
            full = false;
            ++leanTailNot["BAL or JALR"];
        }
        if (!full)
        {
            noLoop("tail not lean");
            if (const char *why = bodyOnly())
                return refuse(why);
            m = n;
            for (auto *v : {&ibit, &fmacQ, &clipQ})
                v->resize(n);
            ui.resize(n);
            lk.resize(n);
        }
        // The static schedule (findings/61 s.7): the issue cycle of each body
        // pair after the entry, T[i]. A pair issues one cycle after the one
        // before it, or later when it reads a lane an earlier body pair
        // writes that is not due yet (issue + latency), or when it is a DIV,
        // SQRT, RSQRT or WAITQ and an earlier body FDIV is still busy. The
        // wait for what came before the block is the entry check
        // (readyMasked against these cycles). Tend: the cycle after the
        // last body pair, where the block's last pair runs.
        std::vector<uint32_t> T(m, 0u);
        for (size_t i = 0; i < m; ++i)
        {
            uint32_t t = i == 0 ? 0u : T[i - 1] + 1u;
            for (const auto &[k, latency] : lp[i].extra)
                if (k < i)
                    t = std::max(t, T[k] + latency);
            if (NL::lowerIsFdiv(lk[i]) || lk[i] == NL::kLowerWaitq)
                for (size_t k = 0; k < i; ++k)
                    if (NL::lowerIsFdiv(lk[k]))
                        t = std::max(t, T[k] + NL::fdivLatency(lk[k]));
            T[i] = t;
        }
        const uint32_t Tend = T[m - 1] + 1u;
        const uint32_t period = T[m - 1] + 1u; // of a pass that loops
        if (loop)
        {
            for (const LeanEdge &e : edges)
                if (T[e.writer] + e.latency > period + T[e.reader])
                    noLoop("a pass waits for the one before");
            for (size_t i = 0; i < m && loop; ++i)
                if (NL::lowerIsFdiv(lk[i]) || lk[i] == NL::kLowerWaitq)
                    for (size_t k = 0; k < m; ++k)
                        if (NL::lowerIsFdiv(lk[k]) && T[k] + NL::fdivLatency(lk[k]) > period + T[i])
                            noLoop("a pass waits for the FDIV of the one before");
        }
        const auto at = [&](uint32_t cycles) { return "c0 + " + std::to_string(cycles) + "u"; };
        // Which flag result each flag read sees: the latest one of the body
        // due by its cycle (issue + 4), or the one from before the block.
        const auto latestDue = [&](const std::vector<bool> &q, uint32_t cycle) -> long
        {
            long k = -1;
            for (size_t j = 0; j < m && T[j] + 4u <= cycle; ++j)
                if (q[j])
                    k = static_cast<long>(j);
            return k;
        };
        std::vector<bool> needMac(m, false);
        // Reads that see a result of the pass before (or from before the
        // block, in the first pass): reader -> the pair of that pass, or -1
        // when the loop queues none.
        std::map<size_t, long> macIn, clipIn;
        for (size_t i = 0; i < m; ++i)
        {
            const bool readsMac = NL::lowerReadsMac(lk[i]);
            if (!readsMac && !NL::lowerReadsClip(lk[i]))
                continue;
            const std::vector<bool> &q = readsMac ? fmacQ : clipQ;
            if (const long k = latestDue(q, T[i]); k >= 0)
            {
                if (readsMac)
                    needMac[static_cast<size_t>(k)] = true;
            }
            else if (loop)
            {
                const long k2 = latestDue(q, period + T[i]);
                if (k2 < 0 && std::find(q.begin(), q.end(), true) != q.end())
                    noLoop("a flag read sees a result two passes back");
                (readsMac ? macIn : clipIn)[i] = k2;
                if (readsMac && k2 >= 0)
                    needMac[static_cast<size_t>(k2)] = true;
            }
        }
        const long lastDueFmac = latestDue(fmacQ, Tend);
        const long lastDueClip = latestDue(clipQ, Tend);
        // (the last pass commits flags from its own results only)
        if (loop && ((lastDueFmac < 0 && std::find(fmacQ.begin(), fmacQ.end(), true) != fmacQ.end()) ||
                     (lastDueClip < 0 && std::find(clipQ.begin(), clipQ.end(), true) != clipQ.end())))
            noLoop("no flag result due within the body");
        if (lastDueFmac >= 0)
            needMac[static_cast<size_t>(lastDueFmac)] = true;
        for (size_t k = 0; k < m; ++k)
            if (fmacQ[k] && T[k] + 4u > Tend)
                needMac[k] = true;
        // Registers the body touches.
        std::set<uint32_t> vfUsed, vfWritten, viUsed, viWritten;
        bool accWritten = false, iWritten = false, anyClip = false;
        std::vector<size_t> fdivPairs;
        std::vector<size_t> storeAt(m, SIZE_MAX);
        size_t stores = 0;
        std::vector<uint32_t> storeMask; // each store's DEST field
        std::vector<uint32_t> storeCycle; // and its pair's cycle
        for (size_t i = 0; i < m; ++i)
        {
            const uint32_t pc = block.pc + static_cast<uint32_t>(i) * 8u;
            const auto &d = pairInfo.at({pc, lp[i].lower, lp[i].upper}).decoded;
            for (uint32_t k = 0; k < d.upperUsage.vfReadCount; ++k)
                vfUsed.insert(d.upperUsage.vfRead[k].reg);
            for (uint32_t k = 0; k < d.lowerUsage.vfReadCount; ++k)
                vfUsed.insert(d.lowerUsage.vfRead[k].reg);
            // (every register field an executor reads, whatever the usage
            // tables say: the locals must exist)
            vfUsed.insert(fs(lp[i].upper));
            vfUsed.insert(ft(lp[i].upper));
            vfUsed.insert(fd(lp[i].upper));
            if (!ibit[i])
            {
                vfUsed.insert(fs(lp[i].lower));
                vfUsed.insert(ft(lp[i].lower));
                viUsed.insert(vis(lp[i].lower));
                viUsed.insert(vit(lp[i].lower));
                viUsed.insert(vid(lp[i].lower));
                viUsed.insert(1u);
            }
            if (d.upperUsage.vfWrite.reg != 0u)
                vfWritten.insert(d.upperUsage.vfWrite.reg);
            if (d.lowerUsage.vfWrite.reg != 0u)
                vfWritten.insert(d.lowerUsage.vfWrite.reg);
            for (uint32_t r = 1; r < 16u; ++r)
                if ((d.lowerUsage.viWrite & (1u << r)) != 0u)
                    viWritten.insert(r);
            accWritten = accWritten || d.upperUsage.accWrite != 0u;
            iWritten = iWritten || ibit[i];
            anyClip = anyClip || clipQ[i];
            if (NL::lowerIsFdiv(lk[i]))
                fdivPairs.push_back(i);
            if (NL::lowerIsStore(lk[i]))
            {
                storeAt[i] = stores++;
                storeMask.push_back((lp[i].lower >> 21) & 0xFu);
                storeCycle.push_back(T[i]);
            }
        }
        // The written registers as the executors write them (the usage
        // tables and the fields agree: checked).
        for (size_t i = 0; i < m; ++i)
        {
            const uint32_t u = lp[i].upper;
            uint32_t w = 0;
            switch (ui[i].kind)
            {
            case NL::kUpperFmac: w = ui[i].toAcc ? 0u : fd(u); break;
            case NL::kUpperMinMax: w = fd(u); break;
            case NL::kUpperFtoi: case NL::kUpperItof: case NL::kUpperAbs: w = ft(u); break;
            default: break;
            }
            if (w != 0u && !vfWritten.count(w))
                return refuse("register usage not as expected");
        }
        const auto V = [](uint32_t r) { return "v" + std::to_string(r); };
        const auto I = [](uint32_t r) { return "i" + std::to_string(r); };
        std::ostringstream c;
        char hex[16];
        const auto H = [&](uint32_t w)
        {
            std::snprintf(hex, sizeof(hex), "0x%08Xu", w);
            return std::string(hex);
        };
        c << "            uint64_t c0 = NativeLean::cycle(vu);\n"
          << "            if (NativeLean::canEnter<" << Tend << "u>(vu)";
        // (the block's entry check may not cover its last pair)
        if (full)
            c << " && c0 + " << (bound + 16u) << "u < frame.budgetEnd";
        size_t kicks = 0;
        for (size_t i = 0; i < m; ++i)
            if (lk[i] == NL::kLowerXgkick)
            {
                if (++kicks > 1u) // (it would wait for the first one)
                    return refuse("two XGKICKs");
                c << " &&\n                NativeLean::pathFree(vu, " << at(T[i]) << ")";
            }
        for (size_t i = 0; i < m; ++i)
        {
            const bool masks = (lp[i].u0 | lp[i].u1 | lp[i].l0 | lp[i].l1 | lp[i].acc | lp[i].vi) != 0u;
            if (masks || NL::lowerIsFdiv(lk[i]) || lk[i] == NL::kLowerWaitq)
            {
                char m[160];
                std::snprintf(m, sizeof(m), ", 0x%Xu, 0x%Xu, 0x%Xu, 0x%Xu, 0x%Xu, 0x%Xu", lp[i].u0, lp[i].u1, lp[i].l0, lp[i].l1,
                              lp[i].vi, lp[i].acc);
                c << " &&\n                NativeLean::readyMasked<k_" << bid << "_" << i << m << ">(vu) <= " << at(T[i]);
            }
        }
        c << ")\n            {\n";
        // Locals.
        for (uint32_t r : vfUsed)
            c << "                " << (r == 0u || !vfWritten.count(r) ? "const " : "") << "__m128 " << V(r)
              << " = _mm_loadu_ps(NativeLean::vf(vu, " << r << "u));\n";
        for (uint32_t r : viUsed)
            c << "                " << (r == 0u || !viWritten.count(r) ? "[[maybe_unused]] const " : "") << "int32_t " << I(r)
              << " = NativeLean::vi(vu)[" << r << "];\n";
        c << "                __m128 vacc = _mm_loadu_ps(NativeLean::acc(vu));\n"
          << "                float fi = NativeLean::iReg(vu);\n"
          << "                [[maybe_unused]] float qState = NativeLean::qReg(vu);\n"
          << "                [[maybe_unused]] NativeLean::FdivState fdv = NativeLean::fdivState(vu);\n"
          << "                [[maybe_unused]] uint32_t wc = NativeLean::workingClip(vu);\n";
        if (loop)
        {
            c << "                uint32_t passes = 1u;\n";
            if (!fdivPairs.empty())
                c << "                uint32_t qDi = 0u, stickyDi = 0u; // of the Q results the passes before took\n";
            for (const auto &[i, k] : macIn)
                c << "                uint32_t macIn" << i << " = NativeLean::macAt(vu, " << at(T[i]) << ");\n";
            for (const auto &[i, k] : clipIn)
                c << "                uint32_t clipIn" << i << " = NativeLean::clipAt(vu, " << at(T[i]) << ");\n";
            c << "                for (;;)\n                {\n";
        }
        c << "                [[maybe_unused]] uint32_t guard = 0u;\n";
        // (the fast copy never gives up, so its stores go to VU memory at
        // their pair, as the exact step's do: a later load sees them)
        for (size_t k = 0; k < stores && !fast; ++k)
            c << "                NativeLean::Store st" << k << ";\n";
        int32_t branchViReg = -1, lastViReg = -1;
        const auto emitPair = [&](size_t i)
        {
            const uint32_t u = lp[i].upper, l = lp[i].lower;
            const uint32_t pc = block.pc + static_cast<uint32_t>(i) * 8u;
            const auto &d = pairInfo.at({pc, l, u}).decoded;
            const uint32_t dest = (u >> 21) & 0xFu;
            c << "                // pair " << i << "\n";
            // The VI branch backup: the last body pair's (execPairWith with
            // recordBranchBackup).
            // Also the block's last pair's, for a branch right after it.
            if ((i + 1u == n || i + 1u == m) && !ibit[i])
            {
                const uint32_t viWrites = d.lowerUsage.viWrite & 0xFFFEu;
                if (viWrites != 0u && d.lowerUsage.delaysNextBranchRead)
                {
                    const int32_t reg = std::countr_zero(viWrites);
                    if (i + 1u == n)
                        branchViReg = reg;
                    if (i + 1u == m)
                        lastViReg = reg;
                    c << "                const int32_t viBackup" << i << " = " << I(static_cast<uint32_t>(reg)) << ";\n";
                }
            }
            // Upper: computed first (both words read the registers as they
            // were before the pair), written after the lower word.
            std::string upperWrite;
            switch (ui[i].kind)
            {
            case NL::kUpperFmac:
            {
                std::string q = "0.0f";
                if (ui[i].src == NL::kSrcQ)
                {
                    long dq = -1;
                    for (size_t k : fdivPairs)
                        if (k < i && T[k] + NL::fdivLatency(lk[k]) <= T[i])
                            dq = static_cast<long>(k);
                    q = dq >= 0 ? "fd" + std::to_string(dq) + ".value"
                                : "((fdv.valid && fdv.readyCycle <= " + at(T[i]) + ") ? fdv.value : qState)";
                }
                if (needMac[i])
                    c << "                uint32_t mac" << i << " = 0u, st" << i << "s = 0u;\n";
                c << "                const __m128 ur" << i << " = NativeLean::fmac<" << H(u) << ", " << unsigned(lp[i].known) << "u, "
                  << (needMac[i] ? "true" : "false") << ", 0x" << std::hex << (1u << (i % 32u)) << std::dec << "u, " << (fast ? "true" : "false") << ">(guard, " << V(fs(u)) << ", " << V(ft(u)) << ", vacc, " << q
                  << ", fi, " << (needMac[i] ? "&mac" + std::to_string(i) : std::string("nullptr")) << ", "
                  << (needMac[i] ? "&st" + std::to_string(i) + "s" : std::string("nullptr")) << ");\n";
                if (ui[i].toAcc)
                    upperWrite = "NativeLean::write<" + std::to_string(dest) + "u>(vacc, ur" + std::to_string(i) + ");";
                else if (fd(u) != 0u)
                    upperWrite = "NativeLean::write<" + std::to_string(dest) + "u>(" + V(fd(u)) + ", ur" + std::to_string(i) + ");";
                break;
            }
            case NL::kUpperMinMax:
                c << "                const __m128 ur" << i << " = NativeLean::minMax<" << H(u) << ">(" << V(fs(u)) << ", " << V(ft(u))
                  << ", fi);\n";
                if (fd(u) != 0u)
                    upperWrite = "NativeLean::write<" + std::to_string(dest) + "u>(" + V(fd(u)) + ", ur" + std::to_string(i) + ");";
                break;
            case NL::kUpperFtoi:
            case NL::kUpperItof:
            case NL::kUpperAbs:
                if (ui[i].kind == NL::kUpperFtoi)
                    c << "                const __m128 ur" << i << " = NativeLean::ftoi<" << H(u) << ", " << unsigned(lp[i].known) << "u>("
                      << V(fs(u)) << ");\n";
                else if (ui[i].kind == NL::kUpperItof)
                    c << "                const __m128 ur" << i << " = NativeLean::itof<" << H(u) << ">(" << V(fs(u)) << ");\n";
                else
                    c << "                const __m128 ur" << i << " = NativeLean::abs<" << unsigned(lp[i].known) << "u>(" << V(fs(u))
                      << ");\n";
                if (ft(u) != 0u)
                    upperWrite = "NativeLean::write<" + std::to_string(dest) + "u>(" + V(ft(u)) + ", ur" + std::to_string(i) + ");";
                break;
            case NL::kUpperClip:
                // queueClip: the working clip flag shifts at issue.
                c << "                wc = ((wc << 6) | (NativeLean::clipBits(" << V(fs(u)) << ", " << V(ft(u))
                  << ") & 0x3Fu)) & 0xFFFFFFu;\n"
                  << "                const uint32_t clip" << i << " = wc;\n";
                break;
            default:
                break;
            }
            // Lower.
            const auto viW = [&](uint32_t r, const std::string &e)
            {
                if (r != 0u)
                    c << "                " << I(r) << " = NativeLean::vi16(" << e << ");\n";
            };
            const auto addrCheck = [&](const std::string &a)
            {
                for (size_t k = 0; k < i && !fast; ++k)
                    if (storeAt[k] != SIZE_MAX)
                        c << "                    NativeLean::checkStore(guard, st" << storeAt[k] << ", " << a << ", 0x" << std::hex
                          << (1u << (i % 32u)) << std::dec << "u);\n";
            };
            const std::string macSrc = [&]
            {
                const long k = latestDue(fmacQ, T[i]);
                return k >= 0 ? "mac" + std::to_string(k)
                       : loop ? "macIn" + std::to_string(i)
                              : "NativeLean::macAt(vu, " + at(T[i]) + ")";
            }();
            const std::string clipSrc = [&]
            {
                const long k = latestDue(clipQ, T[i]);
                return k >= 0 ? "clip" + std::to_string(k)
                       : loop ? "clipIn" + std::to_string(i)
                              : "NativeLean::clipAt(vu, " + at(T[i]) + ")";
            }();
            const std::string imm24 = H(l & 0xFFFFFFu);
            switch (lk[i])
            {
            case NL::kLowerLq:
            case NL::kLowerIlw:
                c << "                {\n                    const uint32_t a = NativeLean::offsetAddress<" << H(l) << ">(" << I(vis(l))
                  << ", frame.dataSize);\n";
                addrCheck("a");
                if (lk[i] == NL::kLowerLq && ft(l) != 0u)
                    c << "                    NativeLean::lq<" << H(l) << ">(" << V(ft(l)) << ", a, frame);\n";
                if (lk[i] == NL::kLowerIlw && vit(l) != 0u)
                    c << "                    NativeLean::ilw<" << H(l) << ">(" << I(vit(l)) << ", a, frame);\n";
                c << "                }\n";
                break;
            case NL::kLowerLqi:
                c << "                {\n                    const uint32_t a = NativeLean::postAddress(" << I(vis(l)) << ", frame.dataSize);\n";
                addrCheck("a");
                if (ft(l) != 0u)
                    c << "                    NativeLean::lq<" << H(l) << ">(" << V(ft(l)) << ", a, frame);\n";
                c << "                }\n";
                viW(vis(l), I(vis(l)) + " + 1");
                break;
            case NL::kLowerSq:
                c << "                NativeLean::sq" << (fast ? "Now" : "") << "<" << H(l) << ">("
                  << (fast ? "vu, " : "st" + std::to_string(storeAt[i]) + ", ") << V(fs(l))
                  << ", NativeLean::offsetAddress<" << H(l) << ">(" << I(vit(l)) << ", frame.dataSize), frame"
                  << (fast ? ", " + at(T[i]) : std::string()) << ");\n";
                break;
            case NL::kLowerSqi:
                c << "                NativeLean::sq" << (fast ? "Now" : "") << "<" << H(l) << ">("
                  << (fast ? "vu, " : "st" + std::to_string(storeAt[i]) + ", ") << V(fs(l)) << ", NativeLean::postAddress("
                  << I(vit(l)) << ", frame.dataSize), frame" << (fast ? ", " + at(T[i]) : std::string()) << ");\n";
                viW(vit(l), I(vit(l)) + " + 1");
                break;
            case NL::kLowerIsw:
                c << "                NativeLean::isw" << (fast ? "Now" : "") << "<" << H(l) << ">("
                  << (fast ? "vu, " : "st" + std::to_string(storeAt[i]) + ", ") << I(vit(l))
                  << ", NativeLean::offsetAddress<" << H(l) << ">(" << I(vis(l)) << ", frame.dataSize), frame"
                  << (fast ? ", " + at(T[i]) : std::string()) << ");\n";
                break;
            case NL::kLowerIaddiu:
                viW(vit(l), I(vis(l)) + " + NativeLean::imm15(" + H(l) + ")");
                break;
            case NL::kLowerIsubiu:
                viW(vit(l), I(vis(l)) + " - NativeLean::imm15(" + H(l) + ")");
                break;
            case NL::kLowerIadd: viW(vid(l), I(vis(l)) + " + " + I(vit(l))); break;
            case NL::kLowerIsub: viW(vid(l), I(vis(l)) + " - " + I(vit(l))); break;
            case NL::kLowerIaddi: viW(vit(l), I(vis(l)) + " + NativeLean::imm5(" + H(l) + ")"); break;
            case NL::kLowerIand: viW(vid(l), I(vis(l)) + " & " + I(vit(l))); break;
            case NL::kLowerIor: viW(vid(l), I(vis(l)) + " | " + I(vit(l))); break;
            case NL::kLowerMove:
                if (ft(l) != 0u)
                    c << "                NativeLean::write<" << ((l >> 21) & 0xFu) << "u>(" << V(ft(l)) << ", " << V(fs(l)) << ");\n";
                break;
            case NL::kLowerMr32:
                if (ft(l) != 0u)
                    c << "                NativeLean::write<" << ((l >> 21) & 0xFu) << "u>(" << V(ft(l)) << ", NativeLean::mr32(" << V(fs(l))
                      << "));\n";
                break;
            case NL::kLowerMtir: viW(vit(l), "NativeLean::mtir(" + V(fs(l)) + ", " + std::to_string((l >> 21) & 0x3u) + "u)"); break;
            case NL::kLowerFcset: // queueFcset
                c << "                wc = " << imm24 << ";\n                const uint32_t clip" << i << " = wc;\n";
                break;
            case NL::kLowerXgkick: c << "                NativeLean::kick(vu, " << I(vis(l)) << ", " << at(T[i]) << ");\n"; break;
            case NL::kLowerXtop: viW(vit(l), "NativeLean::top(vu)"); break;
            case NL::kLowerXitop: viW(vit(l), "NativeLean::itop(vu)"); break;
            case NL::kLowerMfir:
                if (ft(l) != 0u)
                    c << "                NativeLean::write<" << ((l >> 21) & 0xFu) << "u>(" << V(ft(l)) << ", NativeLean::mfir(" << I(vis(l))
                      << "));\n";
                break;
            case NL::kLowerDiv:
            case NL::kLowerSqrt:
            case NL::kLowerRsqrt:
                c << "                const NativeLean::FdivResult fd" << i << " = NativeLean::fdiv<" << H(l) << ">(vu, " << V(fs(l)) << ", "
                  << V(ft(l)) << ");\n";
                break;
            case NL::kLowerFmeq:
                viW(vit(l), "((" + macSrc + " & 0xFFFFu) == static_cast<uint32_t>(static_cast<uint16_t>(" + I(vis(l)) + "))) ? 1 : 0");
                break;
            case NL::kLowerFmand:
                viW(vit(l), "static_cast<int32_t>(" + macSrc + " & static_cast<uint32_t>(static_cast<uint16_t>(" + I(vis(l)) + ")))");
                break;
            case NL::kLowerFmor:
                viW(vit(l), "static_cast<int32_t>(" + macSrc + " | static_cast<uint32_t>(static_cast<uint16_t>(" + I(vis(l)) + ")))");
                break;
            case NL::kLowerFceq: viW(1u, "((" + clipSrc + " & 0xFFFFFFu) == " + imm24 + ") ? 1 : 0"); break;
            case NL::kLowerFcand: viW(1u, "((" + clipSrc + " & " + imm24 + ") != 0u) ? 1 : 0"); break;
            case NL::kLowerFcor: viW(1u, "((" + clipSrc + " | " + imm24 + ") == 0xFFFFFFu) ? 1 : 0"); break;
            case NL::kLowerFcget: viW(vit(l), "static_cast<int32_t>(" + clipSrc + " & 0x0FFFu)"); break;
            default:
                break;
            }
            if (!upperWrite.empty())
                c << "                " << upperWrite << "\n";
            if (ibit[i])
            {
                // execPairWith: I = normalizeOperand(the lower word as a float).
                c << "                {\n                    const uint32_t b = " << H(l) << ";\n                    float t;\n"
                  << "                    std::memcpy(&t, &b, sizeof(t));\n                    fi = NativeLean::normScalar(t);\n"
                  << "                }\n";
            }
        };
        const size_t pairsAt = c.str().size();
        for (size_t i = 0; i < n; ++i)
            emitPair(i);
        // The E bit's pair and its delay slot, both without an instruction,
        // after a body that does not need the VU's own state (memory stores,
        // flags or Q from before, TOP): a whole program on its own.
        const auto nop = [&](size_t i, uint32_t bits)
        {
            return block.words[i].first == 0x8000033Cu && block.words[i].second == (0x2FFu | bits);
        };
        if (fast && !full && !loop && block.vu0 && block.words.size() == n + 2u && nop(n, 0x40000000u) && nop(n + 1u, 0u) &&
            fdivPairs.empty() && stores == 0u && !anyClip)
        {
            const std::string pairs = c.str().substr(pairsAt);
            bool alone = true;
            for (const char *state : {"(vu", "vu,", "fdv", "qState", "wc", "return", "goto"})
                alone = alone && pairs.find(state) == std::string::npos;
            if (alone)
            {
                auto &o = vu0Programs;
                o << "\n    const uint32_t kWords" << vu0ProgramCount << "[] = {" << std::hex;
                for (const auto &[lower, upper] : block.words)
                    o << "0x" << lower << "u, 0x" << upper << "u, ";
                o << "};\n    // VU0 0x" << block.pc << std::dec << ", " << block.words.size() << " pairs\n"
                  << "    void program" << vu0ProgramCount << "(R5900Context &ctx, uint8_t *data, uint32_t dataSize)\n    {\n"
                  << "                Core::RunFrame frame;\n                frame.vuData = data;\n"
                  << "                frame.dataSize = dataSize;\n                uint32_t guard = 0u;\n";
                for (uint32_t r : vfUsed)
                    o << "                [[maybe_unused]] " << (r == 0u || !vfWritten.count(r) ? "const " : "") << "__m128 " << V(r) << " = "
                      << (r == 0u ? std::string("_mm_set_ps(1.0f, 0.0f, 0.0f, 0.0f)") : "ctx.vu0_vf[" + std::to_string(r) + "]") << ";\n";
                for (uint32_t r : viUsed)
                    o << "                [[maybe_unused]] " << (r == 0u || !viWritten.count(r) ? "const " : "") << "int32_t " << I(r) << " = "
                      << (r == 0u ? std::string("0") : "static_cast<int16_t>(ctx.vi[" + std::to_string(r) + "])") << ";\n";
                o << "                [[maybe_unused]] __m128 vacc = ctx.vu0_acc;\n"
                  << "                [[maybe_unused]] float fi = ctx.vu0_i;\n" << pairs;
                for (uint32_t r : vfWritten)
                    o << "                ctx.vu0_vf[" << r << "] = " << V(r) << ";\n";
                for (uint32_t r : viWritten)
                    o << "                ctx.vi[" << r << "] = static_cast<uint16_t>(" << I(r) << ");\n";
                if (accWritten)
                    o << "                ctx.vu0_acc = vacc;\n";
                if (iWritten)
                    o << "                ctx.vu0_i = fi;\n";
                // The flags of the last FMAC; the sticky bits the earlier
                // ones could set are set (the caller's check).
                for (size_t k = m; k-- > 0u;)
                    if (fmacQ[k])
                    {
                        o << "                ctx.vu0_mac_flags = mac" << k << ";\n"
                          << "                ctx.vu0_status = static_cast<uint16_t>((ctx.vu0_status & 0xFF0u) | st" << k << "s);\n";
                        break;
                    }
                o << "                (void)guard;\n    }\n";
                vu0ProgramTable << "        {0x" << std::hex << block.pc << std::dec << "u, " << block.words.size() << "u, kWords"
                                << vu0ProgramCount << ", &program" << vu0ProgramCount << "},\n";
                ++vu0ProgramCount;
            }
        }
        if (branch)
        {
            // Taken? The branch's condition (a VI register the last body
            // pair wrote is read as it was before it, readBranchVi), the
            // cycle budget and PATH1, as the block's entry checks them.
            const uint32_t w = lp[n].lower;
            const auto B = [&](uint32_t r)
            {
                return r == 0u ? std::string("int16_t{0}")
                               : "static_cast<int16_t>(" + (branchViReg == static_cast<int32_t>(r) ? "viBackup" + std::to_string(n - 1u) : I(r)) + ")";
            };
            std::string taken = "true";
            switch (branchOp)
            {
            case 0x28: taken = B(vis(w)) + " == " + B(vit(w)); break;
            case 0x29: taken = B(vis(w)) + " != " + B(vit(w)); break;
            case 0x2C: taken = B(vis(w)) + " < 0"; break;
            case 0x2D: taken = B(vis(w)) + " > 0"; break;
            case 0x2E: taken = B(vis(w)) + " <= 0"; break;
            case 0x2F: taken = B(vis(w)) + " >= 0"; break;
            default: break;
            }
            c << "                const bool taken = " << taken << ";\n";
            if (branchOp == 0x24u)
                c << "                const uint32_t jump = static_cast<uint32_t>(static_cast<uint16_t>(" << B(vis(w)) << ")) * 8u;\n";
        }
        for (size_t i = n; i < m; ++i)
            emitPair(i);
        if (loop)
        {
            // Another pass: within the cycle budget and with PATH1 idle, as
            // the block's entry checks them.
            c << "                if (taken && NativeLean::canLoop(vu, frame, " << at(period) << ", " << bound << "u, "
              << (period + Tend) << "u + c0))\n                {\n";
            // What the next pass sees of this one's flag results.
            for (const auto &[i, k] : macIn)
                c << "                macIn" << i << " = "
                  << (k >= 0 ? "mac" + std::to_string(k) : "NativeLean::macAt(vu, " + at(period + T[i]) + ")") << ";\n";
            for (const auto &[i, k] : clipIn)
                c << "                clipIn" << i << " = "
                  << (k >= 0 ? "clip" + std::to_string(k) : "NativeLean::clipAt(vu, " + at(period + T[i]) + ")") << ";\n";
            // Q: each FDIV takes over from the one before it, which is due
            // by then (it waited for it).
            for (size_t k : fdivPairs)
                c << "                if (fdv.valid)\n                {\n                    qState = fdv.value;\n"
                  << "                    qDi = fdv.statusDi;\n                    stickyDi |= qDi;\n                }\n"
                  << "                fdv = {" << at(T[k] + NL::fdivLatency(lk[k])) << ", fd" << k << ".value, fd" << k
                  << ".statusDi, true};\n";
            if (!fdivPairs.empty() && T[fdivPairs.back()] + NL::fdivLatency(lk[fdivPairs.back()]) <= period)
                c << "                qState = fdv.value;\n                qDi = fdv.statusDi;\n                stickyDi |= qDi;\n"
                  << "                fdv.valid = false;\n";
            c << "                c0 += " << period << "u;\n                ++passes;\n                continue;\n                }\n";
        }
        // Commit.
        c << "                if (guard == 0u) [[likely]]\n                {\n                    NativeLean::countRun(vu"
          << (loop ? ", passes" : "") << ");\n";
        for (uint32_t r : vfWritten)
            c << "                    _mm_storeu_ps(NativeLean::vf(vu, " << r << "u), " << V(r) << ");\n";
        for (uint32_t r : viWritten)
            c << "                    NativeLean::vi(vu)[" << r << "] = " << I(r) << ";\n";
        if (accWritten)
            c << "                    _mm_storeu_ps(NativeLean::acc(vu), vacc);\n";
        if (iWritten)
            c << "                    NativeLean::iReg(vu) = fi;\n";
        c << "                    NativeLean::commitBegin(vu, " << at(Tend) << ");\n";
        for (size_t k = 0; k < stores && !fast; ++k)
            c << "                    NativeLean::commitStore<" << unsigned(storeMask[k]) << "u>(vu, st" << k << ", " << at(storeCycle[k]) << ");\n";
        if (lastDueFmac >= 0)
            c << "                    NativeLean::applyFmacFlags(vu, mac" << lastDueFmac << ", st" << lastDueFmac << "s);\n";
        if (lastDueClip >= 0)
            c << "                    NativeLean::applyClip(vu, clip" << lastDueClip << ");\n";
        for (size_t k = 0; k < m; ++k)
        {
            if (T[k] + 4u <= Tend)
                continue;
            if (fmacQ[k])
                c << "                    NativeLean::queueFmacFlags(vu, " << at(T[k] + 4u) << ", mac" << k << ", st" << k << "s);\n";
            else if (clipQ[k])
                c << "                    NativeLean::queueClip(vu, " << at(T[k] + 4u) << ", clip" << k << ");\n";
        }
        if (anyClip)
            c << "                    NativeLean::setWorkingClip(vu, wc);\n";
        if (fdivPairs.empty())
            c << "                    if (fdv.valid && fdv.readyCycle <= " << at(Tend) << ")\n"
              << "                        NativeLean::commitQ(vu, fdv.value, fdv.statusDi);\n";
        else
        {
            if (loop)
                c << "                    if (passes > 1u)\n                        NativeLean::commitLoopQ(vu, qState, qDi, stickyDi);\n";
            // (a body FDIV waited for the earlier result: the entry check)
            c << "                    if (fdv.valid)\n                        NativeLean::commitQ(vu, fdv.value, fdv.statusDi);\n";
            for (size_t k : fdivPairs)
            {
                if (T[k] + NL::fdivLatency(lk[k]) <= Tend)
                    c << "                    NativeLean::commitQ(vu, fd" << k << ".value, fd" << k << ".statusDi);\n";
                else
                    c << "                    NativeLean::pendQ(vu, " << at(T[k] + NL::fdivLatency(lk[k])) << ", fd" << k << ".value, fd" << k
                      << ".statusDi);\n";
            }
        }
        c << "                    NativeLean::commitEnd(vu, " << H(lp[m - 1].upper) << ");\n";
        if (lastViReg >= 0)
            c << "                    NativeLean::recordBranchVi(vu, " << lastViReg << "u, viBackup" << (m - 1u) << ");\n";
        // (@READY@: the ready cycles the body leaves, with the issue cycles
        // written out; the caller fills it in, findings/67 s.3)
        leanIssue.clear();
        for (size_t i = 0; i < m; ++i)
            leanIssue.push_back(at(T[i]));
        if (full)
        {
            ++leanFull;
            const uint32_t next = block.pc + static_cast<uint32_t>(m) * 8u;
            c << "@READYFULL@";
            if (branch)
            {
                int32_t imm = static_cast<int32_t>(lp[n].lower & 0x7FFu);
                if (imm & 0x400)
                    imm -= 0x800;
                const uint32_t target = block.pc + static_cast<uint32_t>(n) * 8u + 8u + static_cast<uint32_t>(imm * 8);
                c << "                    if (taken)\n                        Native::blockSetPc(vu, frame, "
                  << (branchOp == 0x24u ? std::string("jump") : H(target)) << " & (frame.codeSize - 1u));\n"
                  << "                    else\n    ";
            }
            c << "                    Native::blockSetPc(vu, frame, " << H(next) << ");\n"
              << "                    return Result::Continue;\n";
        }
        else
            c << "@READY@                    goto lean_done;\n";
        c << "                }\n                NativeLean::countGuard(vu, 0x" << std::hex << block.pc
          << std::dec << "u, guard);\n";
        if (loop)
        {
            c << "                break;\n                }\n"; // (never reached: the fast copy has no guard)
            ++leanLoops;
        }
        c << "            }\n            else\n                NativeLean::countRejected(vu);\n";
        return c.str();
    };
    size_t b = 0;
    for (const auto &[key, block] : blocks)
    {
        const int f = static_cast<int>(b % kFileCount);
        std::ostringstream &o = blockFiles[f];
        char bid[32];
        std::snprintf(bid, sizeof(bid), "b%04X_%zu", block.pc, b);
        o << "\n    // block at 0x" << std::hex << block.pc << std::dec << ", " << block.words.size() << " pairs\n";
        for (size_t i = 0; i < block.words.size(); ++i)
        {
            const uint32_t pc = block.pc + static_cast<uint32_t>(i) * 8u;
            const auto &[lower, upper] = block.words[i];
            const auto &d = pairInfo.at({pc, lower, upper}).decoded;
            o << "    constexpr Pair k_" << bid << "_" << i << "{.lower = 0x" << std::hex << d.lower << "u, .upper = 0x" << d.upper << std::dec << "u,\n"
              << "        .lowerUsage = ";
            usage(o, d.lowerUsage);
            o << ",\n        .upperUsage = ";
            usage(o, d.upperUsage);
            o << ",\n        .iBit = " << (d.iBit ? "true" : "false") << ", .eBit = " << (d.eBit ? "true" : "false")
              << ", .mBit = " << (d.mBit ? "true" : "false") << ", .dBit = " << (d.dBit ? "true" : "false")
              << ", .tBit = " << (d.tBit ? "true" : "false")
              << ", .upperVfShadowReg = " << +d.upperVfShadowReg << "u, .suppressedLowerVf = " << +d.suppressedLowerVf << "u};\n";
            blockUppers[f].insert(upper);
            if ((upper & 0x80000000u) == 0u)
                blockLowers[f].insert(lower);
        }
        o << "    const uint32_t kWords_" << bid << "[] = {";
        for (const auto &[lower, upper] : block.words)
            o << "0x" << std::hex << lower << "u, 0x" << upper << "u, " << std::dec;
        o << "};\n";
        // The ordinary per-pair step of pair i (the last pair, or the first
        // one when the block cannot be entered).
        const auto ordinaryStep = [&](std::ostream &o, size_t i)
        {
            const auto &[lower, upper] = block.words[i];
            char un[16], ln[16];
            std::snprintf(un, sizeof(un), "u%08X", upper);
            std::snprintf(ln, sizeof(ln), "l%08X", lower);
            if ((upper & 0x80000000u) != 0u)
                o << "Native::execPairUpper<BEN10_VU1_U(" << (un + 1) << "), k_" << bid << "_" << i
                  << ">(vu, k_" << bid << "_" << i << ", frame);\n";
            else
                o << "Native::execPairUpperLower<BEN10_VU1_U(" << (un + 1)
                  << "), BEN10_VU1_L(" << (ln + 1) << "), k_" << bid << "_" << i << ">(vu, k_" << bid << "_" << i << ", frame);\n";
        };
        // Pairs up to the one that ends the block (the delay slot pair, if
        // any, comes after them).
        const size_t count = block.words.size() - (block.delay ? 1u : 0u);
        // Flag results left out (findings/20 s.28). Body pair i's FMAC
        // result (MAC, status, sticky) is due 4 cycles after it issues and
        // stays in the flag registers until the next FMAC result j replaces
        // it, 4 cycles after j issues. Pairs issue at least one cycle apart,
        // so only a flag read in pairs i+1 .. j+3 can see i's MAC or status
        // (FSEQ/FSAND/FSOR, FMEQ/FMAND/FMOR; FSSET also changes the queued
        // entries, so it counts too; the clip-flag instructions do not read
        // them). If none of those pairs reads them, and they are all body
        // pairs (the block cannot stop before them: blockCanEnterWithin),
        // pair i runs with kElide: its entry is left out when the only
        // sticky bits it could add are set already (fmacFlagsFast). j is the
        // next pair whose upper word always queues an FMAC entry
        // (upperQueuesFmacFlags); if j is left out too, the same holds for
        // it with its own next one, so the registers are right whenever an
        // instruction can read them.
        std::vector<bool> elide(count, false);
        // With its delay slot pair in the block (and no D or T bit there),
        // the block's last two pairs are known too: the cycle bound below
        // then covers them as well, so the run cannot stop for its budget
        // before them either, and a flag read in them is seen here
        // (findings/21 s.34). The window may then reach the delay slot.
        const auto &tailInfo = pairInfo.at({block.pc + static_cast<uint32_t>(block.words.size() - 1u) * 8u,
                                            block.words.back().first, block.words.back().second})
                                   .decoded;
        const bool tailKnown = block.delay && !tailInfo.dBit && !tailInfo.tBit;
        const size_t windowEnd = tailKnown ? count : count - 2u; // last index a window may reach
        {
            const auto reads = [&](size_t k)
            {
                const auto &[lower, upper] = block.words[k];
                if ((upper & 0x80000000u) != 0u)
                    return false; // I bit: the lower word is an immediate
                const uint32_t opHi = (lower >> 25) & 0x7Fu;
                return opHi == 0x14u || opHi == 0x15u || opHi == 0x16u || opHi == 0x17u || opHi == 0x18u ||
                       opHi == 0x1Au || opHi == 0x1Bu;
            };
            for (size_t i = 0; i + 1 < count; ++i)
            {
                if (!queuesFmac(block.words[i].second) || reads(i))
                    continue;
                size_t j = i + 1;
                while (j < block.words.size() && !queuesFmac(block.words[j].second))
                    ++j;
                if (j >= block.words.size() || j + 3 > windowEnd)
                    continue;
                bool read = false;
                for (size_t k = i + 1; k <= j + 3 && !read; ++k)
                    read = reads(k);
                if (!read)
                {
                    elide[i] = true;
                    ++elidedPairs;
                }
            }
        }
        // The body's cycle bound for blockCanEnterWithin (findings/20 s.29):
        // a body pair issues one cycle after the previous one, or when a
        // result it waits for is due, either from an earlier body pair (at
        // most that pair's latency after it issued) or from before the
        // block (at most kMaxPipelineLatency, or an XGKICK transfer:
        // kMaxXgkickWait). By induction the body ends within its pair count
        // plus that wait plus the sum of its pairs' latencies.
        uint64_t bodyBound = 0;
        bool bodyXgkick = false;
        for (size_t i = 0; i < (tailKnown ? block.words.size() : count - 1u); ++i)
        {
            const uint32_t pc = block.pc + static_cast<uint32_t>(i) * 8u;
            const auto &[lower, upper] = block.words[i];
            const auto &d = pairInfo.at({pc, lower, upper}).decoded;
            const bool xgkick = d.lowerUsage.pipeline == Core::PipelineXgkick;
            bodyXgkick = bodyXgkick || xgkick;
            // (at least 1: the ACC result, forwarded to the next pair)
            const uint32_t latency = std::max<uint32_t>({1u, d.upperUsage.latency, d.upperUsage.vfLatency, d.lowerUsage.latency,
                                                         d.lowerUsage.vfLatency, d.lowerUsage.viLatency});
            bodyBound += 1u + (xgkick ? Native::kMaxXgkickWait : latency);
        }
        bodyBound += bodyXgkick ? Native::kMaxXgkickWait : Native::kMaxPipelineLatency;
        // The function goes to fb; the table of the body's writes (for a
        // body left early) is written before it.
        std::ostringstream fb;
        // A block whose last pair branches back to its start (a loop body,
        // its delay slot included) runs again without going back to the
        // run loop (findings/21 s.37): the run loop would run its checks
        // (loopHead) and take this same function from the table, which is
        // where this call came from.
        bool selfLoop = false;
        if (block.delay)
        {
            const auto &[ll, lu] = block.words[count - 1];
            const uint32_t lop = ll >> 25;
            const uint32_t lpc = block.pc + static_cast<uint32_t>(count - 1) * 8u;
            const auto &ld = pairInfo.at({lpc, ll, lu}).decoded;
            if ((lu & 0x80000000u) == 0u && ld.lowerUsage.pipeline == Core::PipelineBranch && lop != 0x24u && lop != 0x25u)
            {
                int32_t imm = static_cast<int32_t>(ll & 0x7FFu);
                if (imm & 0x400)
                    imm -= 0x800;
                selfLoop = ((lpc + 8u + static_cast<uint32_t>(imm * 8)) & 0x3FFFu) == block.pc;
            }
        }
        if (selfLoop)
            ++selfLoopBlocks;
        fb << "    Result " << bid << "(Core &vu, Frame &frame)\n    {\n";
        if (selfLoop)
            fb << "    again:\n";
        fb
           << "        // A branch, delay slot or end pending, a body that could run past\n"
           << "        // the cycle budget, or a VF/VI/ACC write queued by an interpreted\n"
           << "        // pair: the first pair alone, as the run loop would run it.\n"
           << "        if (!Native::blockCanEnterWithin<" << bodyBound << "u>(vu, frame) ||\n"
           << "            !Native::noQueuedWrites(vu))\n";
        fb << "            return ";
        ordinaryStep(fb, 0);
        // Ready cycles in locals (findings/21 s.31): the body pairs run with
        // localMarks, so the latest write of each VF lane, VI register and
        // ACC lane by an earlier body pair is known here only: its index and
        // latency. A read of a lane with such a write leaves the lane out of
        // the hazard check (MaskedTiming); if the write may still be in
        // flight (fewer pairs back than its latency; pairs issue at least
        // one cycle apart) the pair waits for issue[index] + latency
        // instead (`extra`), the cycle m_*Ready would have held. Reads with
        // no write in the block yet depend on the state at entry: kept for
        // the first pairs only. A write from before the block issued at
        // least a cycle before the block's first pair and is due at most
        // kMaxWriteLatency cycles after it issued; pair j issues at least j
        // cycles after the first one, so from j = kMaxWriteLatency - 1 on
        // such a read cannot stall (findings/21 s.32).
        struct LastWrite
        {
            bool valid = false;
            size_t index = 0;
            uint32_t latency = 0;
        };
        LastWrite vfLast[32][4]{}, viLast[16]{}, accLast[4]{};
        const auto settled = [](const LastWrite &w, size_t j)
        { return w.valid && j - w.index >= w.latency; };
        // (index, latency) of the in-flight writes a pair reads.
        std::set<std::pair<size_t, uint32_t>> extra;
        const auto note = [&](const LastWrite &w, size_t j)
        {
            if (w.valid && !settled(w, j))
                extra.insert({w.index, w.latency});
        };
        const auto vfMask = [&](const Core::VfAccess &a, size_t j)
        {
            uint8_t keep = 0;
            for (uint32_t bit = 0; bit < 4u; ++bit) // lane bit b is component 3 - b
            {
                if ((a.lanes & (1u << bit)) == 0u || a.reg == 0u)
                    continue;
                const LastWrite &w = vfLast[a.reg][3u - bit];
                if (w.valid)
                    note(w, j);
                else if (j + 1u < kMaxWriteLatency)
                    keep |= static_cast<uint8_t>(1u << bit);
            }
            return keep;
        };
        // For a set of (index, latency): the latest cycle, as an expression
        // (for one latency the latest pair is enough: they issue in order).
        const auto latest = [](const std::set<std::pair<size_t, uint32_t>> &terms)
        {
            std::map<uint32_t, size_t> byLatency;
            for (const auto &[index, latency] : terms)
                byLatency[latency] = std::max(byLatency[latency], index);
            std::vector<std::string> parts;
            for (const auto &[latency, index] : byLatency)
                parts.push_back("issue[" + std::to_string(index) + "] + " + std::to_string(latency) + "u");
            if (parts.empty())
                return std::string("0u");
            if (parts.size() == 1u)
                return parts[0];
            std::string e = "std::max({";
            for (size_t k = 0; k < parts.size(); ++k)
                e += (k ? ", " : "") + parts[k];
            return e + "})";
        };
        struct Row
        {
            size_t pair;
            uint32_t kind, reg, lanes, latency;
            bool pending;
        };
        std::vector<Row> rows;
        // Pending-mark writes: (index, latency).
        std::vector<std::pair<size_t, uint32_t>> pendingWrites;
        // Lanes known to hold a normalised value (findings/21 s.32): VF0,
        // and the lanes an FMAC arithmetic instruction of this block wrote
        // last (applyFmacDest: its result is normalised, or within the
        // normal range). Nothing is known about the others at entry.
        bool knownVf[32][4]{};
        bool knownAcc[4]{};
        for (uint32_t c = 0; c < 4u; ++c)
            knownVf[0][c] = true;
        fb << "        [[maybe_unused]] uint64_t issue[" << (count - 1) << "];\n";
        // The lean body (findings/56) goes here, once the loop below has
        // worked out what it needs of each pair.
        const std::string leanAt = fb.str();
        std::vector<LeanPair> leanPairs;
        // What the pairs run so far (`done` of them) leave in m_*Ready: each lane's latest write; and the
        // pending mark: the in-flight writes (a ready cycle or pending mark
        // already passed behaves as any other passed one: the fields are
        // only compared with the current cycle or maxed).
        const auto readyText = [&](size_t done)
        {
            std::ostringstream r0;
            for (uint32_t r = 1; r < 32u; ++r)
            {
                std::map<std::pair<size_t, uint32_t>, uint32_t> groups; // (index, latency) -> lanes
                for (uint32_t c = 0; c < 4u; ++c)
                    if (vfLast[r][c].valid)
                        groups[{vfLast[r][c].index, vfLast[r][c].latency}] |= 0x8u >> c;
                for (const auto &[w, lanes] : groups)
                    r0 << "        Native::setVfReady<" << r << "u, 0x" << std::hex << lanes << std::dec << "u>(vu, issue["
                       << w.first << "] + " << w.second << "u);\n";
            }
            for (uint32_t r = 1; r < 16u; ++r)
                if (viLast[r].valid)
                    r0 << "        Native::setViReady<" << r << "u>(vu, issue[" << viLast[r].index << "] + "
                       << viLast[r].latency << "u);\n";
            {
                std::map<std::pair<size_t, uint32_t>, uint32_t> groups;
                for (uint32_t c = 0; c < 4u; ++c)
                    if (accLast[c].valid)
                        groups[{accLast[c].index, accLast[c].latency}] |= 0x8u >> c;
                for (const auto &[w, lanes] : groups)
                    r0 << "        Native::setAccReady<0x" << std::hex << lanes << std::dec << "u>(vu, issue[" << w.first
                       << "] + " << w.second << "u);\n";
            }
            std::set<std::pair<size_t, uint32_t>> inFlight;
            for (const auto &[index, latency] : pendingWrites)
                if (done - index < latency)
                    inFlight.insert({index, latency});
            if (!inFlight.empty())
                r0 << "        Native::notePending(vu, " << latest(inFlight) << ");\n";
            return r0.str();
        };
        // The same is worked out for the block's last pair, or the branch and
        // its delay slot pair, for the lean body only (findings/68): the state
        // after the body is put back afterwards.
        // (a block without a delay slot: its last pair)
        const size_t analysed = !block.delay ? count : tailKnown ? count + 1u : count - 1u;
        elide.resize(count + 1u, false);
        struct AfterBody
        {
            decltype(vfLast) vf;
            decltype(viLast) vi;
            decltype(accLast) acc;
            std::string text;
            size_t rows = 0, pending = 0, noZero = 0, known = 0;
        } afterBody;
        const auto keepAfterBody = [&]
        {
            std::copy(&vfLast[0][0], &vfLast[0][0] + 32 * 4, &afterBody.vf[0][0]);
            std::copy(std::begin(viLast), std::end(viLast), std::begin(afterBody.vi));
            std::copy(std::begin(accLast), std::end(accLast), std::begin(afterBody.acc));
            afterBody.text = fb.str();
            afterBody.rows = rows.size();
            afterBody.pending = pendingWrites.size();
            afterBody.noZero = noZeroResetPairs;
            afterBody.known = knownNormalPairs;
        };
        for (size_t i = 0; i < analysed; ++i)
        {
            if (i + 1u == count)
                keepAfterBody();
            const uint32_t pc = block.pc + static_cast<uint32_t>(i) * 8u;
            const auto &[lower, upper] = block.words[i];
            char un[16], ln[16];
            std::snprintf(un, sizeof(un), "u%08X", upper);
            std::snprintf(ln, sizeof(ln), "l%08X", lower);
            const auto &d = pairInfo.at({pc, lower, upper}).decoded;
            extra.clear();
            const uint8_t u0 = d.upperUsage.vfReadCount > 0u ? vfMask(d.upperUsage.vfRead[0], i) : 0u;
            const uint8_t u1 = d.upperUsage.vfReadCount > 1u ? vfMask(d.upperUsage.vfRead[1], i) : 0u;
            const uint8_t l0 = d.lowerUsage.vfReadCount > 0u ? vfMask(d.lowerUsage.vfRead[0], i) : 0u;
            const uint8_t l1 = d.lowerUsage.vfReadCount > 1u ? vfMask(d.lowerUsage.vfRead[1], i) : 0u;
            uint16_t vi = 0;
            for (uint32_t r = 1; r < 16u; ++r)
            {
                if (((d.upperUsage.viRead | d.lowerUsage.viRead) & (1u << r)) == 0u)
                    continue;
                if (viLast[r].valid)
                    note(viLast[r], i);
                else if (i + 1u < kMaxWriteLatency)
                    vi |= static_cast<uint16_t>(1u << r);
            }
            uint8_t acc = 0;
            for (uint32_t bit = 0; bit < 4u; ++bit)
            {
                if (((d.upperUsage.accRead | d.lowerUsage.accRead) & (1u << bit)) == 0u)
                    continue;
                if (accLast[3u - bit].valid)
                    note(accLast[3u - bit], i);
                else if (i + 1u < kMaxWriteLatency)
                    acc |= static_cast<uint8_t>(1u << bit);
            }
            const std::string extraExpr = latest(extra);
            // Operands of this pair's upper instruction known to be normalised
            // (execUpperT's kKnownNormal), in the lanes it writes.
            const FmacForm form = fmacForm(upper);
            uint8_t knownNormal = 0;
            if (form.arith)
            {
                const uint32_t destMask = (upper >> 21) & 0xFu;
                const uint32_t need = form.opForm ? 0xFu : destMask; // OPMULA/OPMSUB: lanes permuted
                const auto knownLanes = [&](const bool lanes[4])
                {
                    for (uint32_t c = 0; c < 4u; ++c)
                        if ((need & (0x8u >> c)) != 0u && !lanes[c])
                            return false;
                    return true;
                };
                const uint32_t fsReg = (upper >> 11) & 0x1Fu, ftReg = (upper >> 16) & 0x1Fu;
                if (need != 0u && knownLanes(knownVf[fsReg]))
                    knownNormal |= 0x1u;
                if (form.broadcast >= 0 ? knownVf[ftReg][form.broadcast] : (form.fullFt && need != 0u && knownLanes(knownVf[ftReg])))
                    knownNormal |= 0x2u;
                if (form.readsAcc && need != 0u && knownLanes(knownAcc))
                    knownNormal |= 0x4u;
                if (knownNormal != 0u)
                    ++knownNormalPairs;
                // Whether its flag entry may be left out, known here
                // (findings/21 s.34): execUpperT's bits 3 and 4.
                knownNormal |= elide[i] ? 0x8u : 0x10u;
            }
            char upperRef[64];
            if (knownNormal != 0u)
                std::snprintf(upperRef, sizeof(upperRef), "BEN10_VU1_UN(%08X, %u)", upper, knownNormal);
            else
                std::snprintf(upperRef, sizeof(upperRef), "BEN10_VU1_U(%08X)", upper);
            // Then this pair's writes, as markPairWritesConst marks them
            // (lower first, then upper, VI, ACC), and which of them raise
            // the pending mark in execPairWith (in-place VF writes: not the
            // lower one when the upper writes the same register, nor the
            // upper one then, whose writeVfNow still raises it itself; the
            // VI write of latency above 1).
            size_t firstRow = rows.size();
            const auto markVf = [&](const Core::VfAccess &w, uint32_t latency, bool pending)
            {
                for (uint32_t bit = 0; bit < 4u; ++bit)
                    if ((w.lanes & (1u << bit)) != 0u)
                        vfLast[w.reg][3u - bit] = {true, i, latency};
                rows.push_back({i, 0u, w.reg, static_cast<uint32_t>(w.lanes & 0xFu), latency, pending});
                if (pending)
                    pendingWrites.push_back({i, latency});
            };
            const auto lw = d.lowerUsage.vfWrite;
            const auto uw = d.upperUsage.vfWrite;
            const bool hasUpperWrite = uw.reg != 0u;
            if (lw.reg != 0u && d.suppressedLowerVf != lw.reg)
                markVf(lw, d.lowerUsage.vfLatency != 0u ? d.lowerUsage.vfLatency : d.lowerUsage.latency,
                       (!hasUpperWrite || lw.reg != uw.reg) && lw.lanes != 0u);
            if (hasUpperWrite)
                markVf(uw, d.upperUsage.vfLatency != 0u ? d.upperUsage.vfLatency : d.upperUsage.latency,
                       lw.reg != uw.reg && uw.lanes != 0u);
            const uint32_t viLatency = d.lowerUsage.viLatency != 0u ? d.lowerUsage.viLatency : d.lowerUsage.latency;
            const uint32_t viWrites = d.lowerUsage.viWrite & 0xFFFEu;
            for (uint32_t r = 1; r < 16u; ++r)
                if ((viWrites & (1u << r)) != 0u)
                {
                    viLast[r] = {true, i, viLatency};
                    // (execPairWith writes only the lowest one at issue)
                    const bool pending = r == static_cast<uint32_t>(std::countr_zero(viWrites)) && viLatency > 1u;
                    rows.push_back({i, 1u, r, 0u, viLatency, pending});
                    if (pending)
                        pendingWrites.push_back({i, viLatency});
                }
            if ((d.upperUsage.accWrite & 0xFu) != 0u)
            {
                for (uint32_t bit = 0; bit < 4u; ++bit)
                    if ((d.upperUsage.accWrite & (1u << bit)) != 0u)
                        accLast[3u - bit] = {true, i, 1u}; // kAccForwardLatency
                // (its pending mark, issue + 1, has passed by the next pair)
                rows.push_back({i, 2u, 0u, static_cast<uint32_t>(d.upperUsage.accWrite & 0xFu), 1u, false});
            }
            const bool writes = rows.size() != firstRow;
            // Whether the pair can write VF0 or VI0 (the step resets them
            // after such a pair only; findings/20 s.33).
            const bool zeroWrite = mayWriteZero(lower, upper);
            if (!zeroWrite)
                ++noZeroResetPairs;
            // The VI branch backup (recordViWriteForBranch) is read only by a
            // branch, and the next pair resets it unless it records one
            // itself: only the last body pair (whose next pair can be a
            // branch) records it, so after the first pair (which resets
            // whatever was there before the block) it stays not valid
            // (findings/21 s.34).
            const bool resetBranch = i == 0u;
            const bool recordBranch = i + 2u == count;
            // What this pair leaves normalised (findings/21 s.32, s.36), from
            // what was known before it (both instructions read the registers
            // as they were before the pair):
            // - upper: an FMAC arithmetic result, ITOF (a converted integer
            //   is a normal number or zero, also after the 2^-4..2^-15
            //   scaling), ABS (of the normalised operand); MAX/MINI with
            //   FT or its broadcast lane (not I) give one of their raw
            //   operands, known if both are;
            // - lower: MOVE and MR32 copy known lanes; anything else it
            //   writes is not known;
            // - a register both write is not known.
            bool upperKnown[4] = {false, false, false, false};
            {
                const uint32_t op = upper & 0x3Fu;
                const bool special = op >= 0x3Cu;
                const uint32_t o = special ? ((upper & 3u) | ((upper >> 4) & 0x7Cu)) : op;
                const uint32_t fsReg = (upper >> 11) & 0x1Fu, ftReg = (upper >> 16) & 0x1Fu;
                for (uint32_t c = 0; c < 4u; ++c)
                {
                    if (form.arith || (special && ((o >= 0x10u && o <= 0x13u) || o == 0x1Du)))
                        upperKnown[c] = true;
                    else if (!special && o >= 0x10u && o <= 0x17u) // MAXbc/MINIbc
                        upperKnown[c] = knownVf[fsReg][c] && knownVf[ftReg][o & 3u];
                    else if (!special && (o == 0x2Bu || o == 0x2Fu)) // MAX/MINI
                        upperKnown[c] = knownVf[fsReg][c] && knownVf[ftReg][c];
                }
            }
            bool lowerKnown[4] = {false, false, false, false};
            if ((upper & 0x80000000u) == 0u && ((lower >> 25) & 0x7Fu) == 0x40u && (lower & 0x3Cu) == 0x3Cu)
            {
                const uint32_t funct2 = (lower & 3u) | ((lower >> 4) & 0x7Cu);
                const uint32_t vfS = (lower >> 11) & 0x1Fu;
                // (not when the upper instruction writes the source too)
                for (uint32_t c = 0; c < 4u && d.upperUsage.vfWrite.reg != vfS; ++c)
                {
                    if (funct2 == 0x30u) // MOVE
                        lowerKnown[c] = knownVf[vfS][c];
                    else if (funct2 == 0x31u) // MR32: lane c from lane c + 1
                        lowerKnown[c] = knownVf[vfS][(c + 1u) & 3u];
                }
            }
            const auto lw2 = d.lowerUsage.vfWrite;
            const auto uw2 = d.upperUsage.vfWrite;
            if (lw2.reg != 0u)
                for (uint32_t c = 0; c < 4u; ++c)
                    if ((lw2.lanes & (0x8u >> c)) != 0u)
                        knownVf[lw2.reg][c] = lowerKnown[c] && lw2.reg != uw2.reg;
            if (uw2.reg != 0u)
                for (uint32_t c = 0; c < 4u; ++c)
                    if ((uw2.lanes & (0x8u >> c)) != 0u)
                        knownVf[uw2.reg][c] = upperKnown[c] && lw2.reg != uw2.reg;
            for (uint32_t c = 0; c < 4u; ++c)
                if ((d.upperUsage.accWrite & (0x8u >> c)) != 0u)
                    knownAcc[c] = form.arith;
            for (uint32_t c = 0; c < 4u; ++c)
                knownVf[0][c] = true; // VF0 is reset to (0, 0, 0, 1) after a write
            leanPairs.push_back({lower, upper, static_cast<uint8_t>(knownNormal & 0x7u), u0, u1, l0, l1, acc, vi, extra});
            char masks[192];
            std::snprintf(masks, sizeof(masks), ", 0x%Xu, 0x%Xu, 0x%Xu, 0x%Xu, 0x%Xu, 0x%Xu, BEN10_VU1_ELIDE(%s), %s, %s, %s", u0, u1, l0,
                          l1, vi, acc, elide[i] ? "true" : "false", zeroWrite ? "true" : "false", resetBranch ? "true" : "false",
                          recordBranch ? "true" : "false");
            if ((upper & 0x80000000u) != 0u)
                fb << "        if (const uint8_t r = Native::blockPairLocalUpper<" << upperRef << ", k_" << bid << "_" << i
                   << ", 0x" << std::hex << pc << std::dec << "u, " << (i == 0 ? "true" : "false") << masks << ">(vu, frame, "
                   << extraExpr << "); r != Native::kPairGo) [[unlikely]]\n";
            else
                fb << "        if (const uint8_t r = Native::blockPairLocalUpperLower<" << upperRef
                   << ", BEN10_VU1_L(" << (ln + 1) << "), k_" << bid << "_" << i
                   << ", 0x" << std::hex << pc << std::dec << "u, " << (i == 0 ? "true" : "false") << masks << ">(vu, frame, "
                   << extraExpr << "); r != Native::kPairGo) [[unlikely]]\n";
            // Left early (findings/21 s.36): pair i ran and a stop is
            // requested (kPairStopAfter), or it did not run: the writes of
            // the pairs that ran, from the table (all of the block's writes,
            // applied up to that pair).
            if (writes || firstRow > 0u)
                fb << "        {\n            issue[" << i << "] = Native::lastIssueCycle(vu);\n"
                   << "            Native::applyMarkRows(vu, kRows_" << bid << ", sizeof(kRows_" << bid << ") / sizeof(kRows_" << bid
                   << "[0]), issue, " << i << "u + (r == Native::kPairStopAfter ? 1u : 0u));\n            return Result::Break;\n        }\n";
            else
                fb << "            return Result::Break;\n";
            if (writes)
                fb << "        issue[" << i << "] = Native::lastIssueCycle(vu);\n";
        }
        // The lean body, if the block qualifies (findings/56).
        // The next pass's reads of what this pass (its tail included) wrote
        // last, for the pairs that could have to wait for it.
        std::vector<LeanEdge> edges;
        std::string readyFull;
        if (analysed >= count)
        {
            readyFull = readyText(analysed);
            for (size_t i = 0; i < analysed && selfLoop; ++i)
            {
                const uint32_t pc = block.pc + static_cast<uint32_t>(i) * 8u;
                const auto &d = pairInfo.at({pc, block.words[i].first, block.words[i].second}).decoded;
                const LeanPair &q = leanPairs[i];
                const auto edge = [&](const LastWrite &w)
                {
                    if (w.valid)
                        edges.push_back({i, w.index, w.latency});
                };
                const auto lanes = [&](uint32_t reg, uint8_t mask)
                {
                    for (uint32_t bit = 0; bit < 4u; ++bit)
                        if ((mask & (1u << bit)) != 0u)
                            edge(vfLast[reg][3u - bit]);
                };
                lanes(d.upperUsage.vfRead[0].reg, q.u0);
                lanes(d.upperUsage.vfRead[1].reg, q.u1);
                lanes(d.lowerUsage.vfRead[0].reg, q.l0);
                lanes(d.lowerUsage.vfRead[1].reg, q.l1);
                for (uint32_t r = 1; r < 16u; ++r)
                    if ((q.vi & (1u << r)) != 0u)
                        edge(viLast[r]);
                for (uint32_t bit = 0; bit < 4u; ++bit)
                    if ((q.acc & (1u << bit)) != 0u)
                        edge(accLast[3u - bit]);
            }
            std::copy(&afterBody.vf[0][0], &afterBody.vf[0][0] + 32 * 4, &vfLast[0][0]);
            std::copy(std::begin(afterBody.vi), std::end(afterBody.vi), std::begin(viLast));
            std::copy(std::begin(afterBody.acc), std::end(afterBody.acc), std::begin(accLast));
            fb.str(afterBody.text);
            fb.seekp(0, std::ios::end);
            rows.resize(afterBody.rows);
            pendingWrites.resize(afterBody.pending);
            noZeroResetPairs = afterBody.noZero;
            knownNormalPairs = afterBody.known;
        }
        std::string leanCode;
        {
            // A lean body has its own copy of the ready marks, its issue
            // cycles being c0 + a constant: through issue[] they were 32
            // stores and as many loads a pass (findings/67 s.3).
            const auto withReady = [&](std::string t)
            {
                for (const auto &[mark, text] : {std::pair<std::string, std::string>{"@READYFULL@", readyFull},
                                                 std::pair<std::string, std::string>{"@READY@", readyText(count - 1u)}})
                    for (size_t at = t.find(mark); at != std::string::npos; at = t.find(mark))
                    {
                        std::string ready = text;
                        for (size_t k = ready.find("issue["); k != std::string::npos; k = ready.find("issue[", k))
                        {
                            const size_t close = ready.find(']', k);
                            ready.replace(k, close + 1 - k, leanIssue.at(std::stoul(ready.substr(k + 6, close - k - 6))));
                        }
                        t.replace(at, mark.size(), ready);
                    }
                return t;
            };
            const std::string fastCopy = withReady(emitLean(block, count, bid, selfLoop, leanPairs, edges, bodyBound, true));
            const std::string exactCopy = withReady(emitLean(block, count, bid, selfLoop, leanPairs, edges, bodyBound, false));
            if (!fastCopy.empty())
                leanCode = "#if BEN10_VU1_LEAN_ON\n"
                           "        // Lean body (findings/56): the body pairs from locals, issued at the\n"
                           "        // cycles of the static schedule; the exact body below if the state at\n"
                           "        // entry or a result is outside what the lean code models. Two copies:\n"
                           "        // with the fast VU math option (findings/57, 67; a loop body then loops\n"
                           "        // inside, findings/68) and without.\n"
                           "        if (NativeLean::fastMath())\n        {\n" + fastCopy + "        }\n" +
                           (exactCopy.empty() ? std::string()
                                              : "        else if (NativeLean::enabled())\n        {\n" + exactCopy + "        }\n") +
                           "#endif\n";
        }
        if (!leanCode.empty())
        {
            ++leanBlocks;
            leanBodyPairs += count - 1;
        }
        fb << readyText(count - 1u);
        const std::string leanText = leanCode;
        if (leanCode.find("goto lean_done") != std::string::npos)
        {
            fb << "#if BEN10_VU1_LEAN_ON\n    lean_done:;\n#endif\n";
        }
        if (!rows.empty())
        {
            o << "    const Native::MarkRow kRows_" << bid << "[] = {";
            for (const Row &r : rows)
                o << "{" << r.pair << "u, " << r.kind << "u, " << r.reg << "u, 0x" << std::hex << r.lanes << std::dec << "u, "
                  << r.latency << "u, " << (r.pending ? 1 : 0) << "u}, ";
            o << "};\n";
        }
        {
            std::string body = fb.str();
            if (!leanCode.empty())
                body.insert(leanAt.size(), leanText);
            o << body;
        }
        // The last pair: the run loop's checks, then the ordinary step.
        {
            const size_t i = count - 1;
            const uint32_t pc = block.pc + static_cast<uint32_t>(i) * 8u;
            o << "        Native::blockSetPc(vu, frame, 0x" << std::hex << pc << std::dec << "u);\n"
              << "        if (Native::loopHead(vu, frame) == Result::Break)\n"
              << "            return Result::Break;\n";
            if (!block.delay)
            {
                o << "        return ";
                ordinaryStep(o, i);
            }
            else
            {
                // Then the delay slot pair, as the run loop would run it next:
                // its checks, then the ordinary step (the function the
                // resolver puts at that address does the same: the per-pair
                // step, or a block that cannot be entered with a branch or
                // E bit pending). The step that continued left the PC at the
                // next pair, inside code memory (the resolver checked the
                // block's words there).
                o << "        if (";
                std::ostringstream step;
                ordinaryStep(step, i);
                std::string st = step.str();
                st.pop_back(); // the newline
                st.pop_back(); // the semicolon
                o << st << " == Result::Break)\n"
                  << "            return Result::Break;\n"
                  << "        if (Native::loopHead(vu, frame) == Result::Break)\n"
                  << "            return Result::Break;\n";
                if (!selfLoop)
                {
                    o << "        return ";
                    ordinaryStep(o, count);
                }
                else
                {
                    std::ostringstream ds;
                    ordinaryStep(ds, count);
                    std::string dt = ds.str();
                    dt.pop_back();
                    dt.pop_back();
                    o << "        if (" << dt << " == Result::Break)\n"
                      << "            return Result::Break;\n"
                      << "        if (!Native::atPc(vu, 0x" << std::hex << block.pc << std::dec << "u))\n"
                      << "            return Result::Continue;\n"
                      << "        if (Native::loopHead(vu, frame) == Result::Break)\n"
                      << "            return Result::Break;\n"
                      << "        goto again;\n";
                }
                ++delayBlocks;
            }
        }
        o << "    }\n";
        blockTables[f] << "        {0x" << std::hex << block.pc << std::dec << "u, " << block.words.size() << "u, kWords_" << bid << ", &" << bid
                       << ", " << (block.vu0 ? "true" : "false") << "},\n";
        ++blockCounts[f];
        blockPairs += count;
        ++b;
    }
    for (int f = 0; f < kFileCount; ++f)
    {
        std::ostringstream head;
        head << "// Generated by tools/vu1_translate from the game's ELF: do not edit, do not version.\n"
                "// Translated blocks (findings/21 s.24).\n"
                "#include \"vu/vu1_native.h\"\n"
                "#include \"vu/vu1_lean.h\"\n"
                "#include \"vu/core/vu_core_lower_inl.h\"\n\n"
                "using ben10::vu::Core;\nusing ben10::vu::Native;\nusing ben10::vu::NativeLower;\n\n"
                "// Lean block bodies (findings/56): x86-64, with the inline executors.\n"
                "#if BEN10_VU1_LEAN && !(defined(_MSC_VER) && !defined(__clang__))\n"
                "#define BEN10_VU1_LEAN_ON 1\nusing ben10::vu::NativeLean;\n"
                "#else\n#define BEN10_VU1_LEAN_ON 0\n#endif\n\n"
                "// The block bodies run each pair's upper and lower instruction inline\n"
                "// (findings/21 s.30); MSVC calls the shared per-word functions instead,\n"
                "// which keeps its memory per file within bounds (findings/19 s.11).\n"
                "#if defined(_MSC_VER) && !defined(__clang__)\n"
                "#define BEN10_VU1_U(w) &ben10::vu1_native::upper::u##w\n"
                "#define BEN10_VU1_UN(w, n) &ben10::vu1_native::upper::u##w\n"
                "#define BEN10_VU1_L(w) &ben10::vu1_native::lower::l##w\n"
                "#define BEN10_VU1_ELIDE(e) e\n"
                "#else\n"
                "namespace ben10::vu1_native::inl\n{\n"
                "    template <uint32_t W>\n"
                "    inline __attribute__((always_inline)) void u(Core &vu) { Native::execUpperWord<W>(vu); }\n"
                "    template <uint32_t W, uint8_t N>\n"
                "    inline __attribute__((always_inline)) void un(Core &vu) { Native::execUpperWordKnown<W, N>(vu); }\n"
                "    template <uint32_t W>\n"
                "    inline __attribute__((always_inline)) void l(Core &vu, uint8_t *d, uint32_t s, GS &gs, PS2Memory *m, uint32_t up)\n"
                "    {\n        NativeLower::execLowerWord<W>(vu, d, s, gs, m, up);\n    }\n"
                "}\n"
                "#define BEN10_VU1_U(w) &ben10::vu1_native::inl::u<0x##w##u>\n"
                "#define BEN10_VU1_UN(w, n) &ben10::vu1_native::inl::un<0x##w##u, n>\n"
                "// (the executor knows whether the flag entry may be left out: N bit 3)\n"
                "#define BEN10_VU1_ELIDE(e) false\n"
                "#define BEN10_VU1_L(w) &ben10::vu1_native::inl::l<0x##w##u>\n"
                "#endif\n\n"
                "namespace ben10::vu1_native::upper\n{\n";
        for (uint32_t u : blockUppers[f])
        {
            char un[16];
            std::snprintf(un, sizeof(un), "u%08X", u);
            head << "    void " << un << "(Core &vu);\n";
        }
        head << "}\nnamespace ben10::vu1_native::lower\n{\n";
        for (uint32_t l : blockLowers[f])
        {
            char ln[16];
            std::snprintf(ln, sizeof(ln), "l%08X", l);
            head << "    void " << ln << "(Core &vu, uint8_t *vuData, uint32_t dataSize, GS &gs, PS2Memory *memory, uint32_t upper);\n";
        }
        head << "}\n\nnamespace\n{\n"
                "    using Pair = Native::Pair;\n"
                "    using Frame = Native::Frame;\n"
                "    using Result = Native::Result;\n";
        std::ostringstream blocksText;
        blocksText << head.str() << blockFiles[f].str() << "}\n\nnamespace ben10::vu1_native\n{\n    extern const NativeBlock kBlocks" << f
                   << "[];\n    const NativeBlock kBlocks" << f << "[] = {\n" << blockTables[f].str()
                   << (blockCounts[f] == 0 ? "        {0u, 0u, nullptr, nullptr, false},\n" : "") << "    };\n}\n";
        writeIfChanged(outDir / ("vu1_native_blocks_" + std::to_string(f) + ".cpp"), blocksText.str());
    }

    std::ostringstream index;
    index << "// Generated by tools/vu1_translate from the game's ELF: do not edit, do not version.\n"
             "#include \"vu/vu1_native.h\"\n\nnamespace ben10::vu1_native\n{\n";
    for (int f = 0; f < kFileCount; ++f)
    {
        files[f] << "}\n\nnamespace ben10::vu1_native\n{\n    extern const NativePair kPairs" << f << "[];\n"
                 << "    const NativePair kPairs" << f << "[] = {\n" << tables[f].str() << "    };\n}\n";
        index << "    extern const NativePair kPairs" << f << "[];\n";
        std::string text = files[f].str();
        const std::string decls = "namespace ben10::vu1_native::upper\n{\n" + upperDecls[f].str() + "}\n"
                                  "namespace ben10::vu1_native::lower\n{\n" + lowerDecls[f].str() + "}\n\n";
        text.replace(text.find("@UPPER_DECLS@"), 13, decls);
        writeIfChanged(outDir / ("vu1_native_" + std::to_string(f) + ".cpp"), text);
    }
    for (int f = 0; f < kFileCount; ++f)
        index << "    extern const NativeBlock kBlocks" << f << "[];\n";
    index << "    const NativeBlockTable kBlockTables[] = {\n";
    for (int f = 0; f < kFileCount; ++f)
        index << "        {kBlocks" << f << ", " << blockCounts[f] << "u},\n";
    index << "    };\n    const size_t kBlockTableCount = " << kFileCount << ";\n";
    index << "    const NativeTable kTables[] = {\n";
    for (int f = 0; f < kFileCount; ++f)
        index << "        {kPairs" << f << ", " << counts[f] << "u},\n";
    index << "    };\n    const size_t kTableCount = " << kFileCount << ";\n}\n";
    writeIfChanged(outDir / "vu1_native_index.cpp", index.str());

    // (vu/vu0_programs.h)
    std::ostringstream programs;
    programs << "// Generated by tools/vu1_translate from the game's ELF: do not edit, do not version.\n"
                "#include \"ps2_runtime.h\"\n#include \"vu/vu0_programs.h\"\n#include \"vu/vu1_native.h\"\n#include \"vu/vu1_lean.h\"\n\n"
                "#if BEN10_VU1_LEAN && !(defined(_MSC_VER) && !defined(__clang__))\n"
                "using ben10::vu::Core;\nusing ben10::vu::NativeLean;\n\nnamespace\n{" << vu0Programs.str()
             << "}\n\nnamespace ben10::vu1_native\n{\n    const Vu0Program kVu0Programs[] = {\n" << vu0ProgramTable.str()
             << "        {0u, 0u, nullptr, nullptr},\n    };\n    const size_t kVu0ProgramCount = " << vu0ProgramCount
             << ";\n}\n#else\nnamespace ben10::vu1_native\n{\n    const Vu0Program kVu0Programs[] = {{0u, 0u, nullptr, nullptr}};\n"
                "    const size_t kVu0ProgramCount = 0;\n}\n#endif\n";
    writeIfChanged(outDir / "vu0_programs.cpp", programs.str());
    std::printf("vu1_translate: %zu whole VU0 programs on the EE's registers (findings/71)\n", vu0ProgramCount);

    std::printf("vu1_translate: longest VF/VI write latency %u cycles\n", kMaxWriteLatency);
    std::printf("vu1_translate: %zu block body pairs with operands known to be normalised\n", knownNormalPairs);
    std::printf("vu1_translate: %zu blocks run their delay slot pair, %zu of them loop back to their start\n", delayBlocks,
                selfLoopBlocks);
    std::printf("vu1_translate: %zu blocks with a lean body (findings/56), %zu body pairs\n", leanBlocks, leanBodyPairs);
    std::printf("vu1_translate: %zu loop bodies loop inside their lean body (findings/68)\n", leanLoops);
    std::printf("vu1_translate: %zu blocks whole in their lean body\n", leanFull);
    for (const auto &[why, tailsNot] : leanTailNot)
        std::printf("vu1_translate:   exact tail (%s): %zu\n", why.c_str(), tailsNot);
    for (const auto &[why, loopsNot] : leanLoopNot)
        std::printf("vu1_translate:   not looping inside (%s): %zu\n", why.c_str(), loopsNot);
    for (const auto &[why, blocksNot] : leanNot)
        std::printf("vu1_translate:   no lean body (%s): %zu blocks\n", why.c_str(), blocksNot);
    std::printf("vu1_translate: %zu overlay entries, %zu distinct pairs (%zu also valid on VU0), %zu upper and %zu lower words, "
                "%zu blocks of %zu pairs (%zu with flag results left out, %zu body pairs without the VF0/VI0 reset) -> %s\n",
                entries.size(), n, vu0Pairs, upperFile.size(), lowerFile.size(), blocks.size(), blockPairs, elidedPairs,
                noZeroResetPairs, outDir.string().c_str());
    return 0;
}
