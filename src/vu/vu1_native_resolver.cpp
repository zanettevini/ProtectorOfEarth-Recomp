// vu1_native_resolver.cpp: picks, for each pair of the VU1 (or VU0) code
// memory, the translated function that matches it (see vu1_native.h). For
// VU0 only pairs that decode the same as VU0 code are used.
//
// Built into the ben10_vu1_native library (with the generated tables), not
// into ben10_poe's own sources, so the offline replay (tools/vu1_replay) can
// use it too.

#include "vu/vu0_programs.h"
#include "vu/vu1_native.h"

#include <cstring>
#include <mutex>
#include <vector>

namespace ben10::vu1_native
{
    namespace
    {
        // Candidates per pair slot (pc / 8): the overlay groups overlap in
        // VU memory, so one address has several possible pairs.
        std::vector<std::vector<const NativePair *>> g_byPc;
        // Blocks by their first pair's slot (findings/21 s.24).
        std::vector<std::vector<const NativeBlock *>> g_blocksByPc;
        std::once_flag g_once;
        bool g_blocksEnabled = true;

        void buildIndex()
        {
            g_byPc.assign(0x4000u / 8u, {});
            for (size_t t = 0; t < kTableCount; ++t)
                for (size_t i = 0; i < kTables[t].count; ++i)
                {
                    const NativePair &p = kTables[t].pairs[i];
                    if ((p.pc >> 3) < g_byPc.size())
                        g_byPc[p.pc >> 3].push_back(&p);
                }
            g_blocksByPc.assign(0x4000u / 8u, {});
            for (size_t t = 0; t < kBlockTableCount; ++t)
                for (size_t i = 0; i < kBlockTables[t].count; ++i)
                {
                    const NativeBlock &b = kBlockTables[t].blocks[i];
                    if (b.fn != nullptr && (b.pc >> 3) < g_blocksByPc.size())
                        g_blocksByPc[b.pc >> 3].push_back(&b);
                }
        }
    }

    size_t pairCount()
    {
        size_t n = 0;
        for (size_t t = 0; t < kTableCount; ++t)
            n += kTables[t].count;
        return n;
    }

    void setBlocksEnabled(bool enabled)
    {
        g_blocksEnabled = enabled;
    }

    size_t blockCount()
    {
        size_t n = 0;
        for (size_t t = 0; t < kBlockTableCount; ++t)
            for (size_t i = 0; i < kBlockTables[t].count; ++i)
                n += kBlockTables[t].blocks[i].fn != nullptr ? 1u : 0u;
        return n;
    }

    size_t vu0PairCount()
    {
        size_t n = 0;
        for (size_t t = 0; t < kTableCount; ++t)
            for (size_t i = 0; i < kTables[t].count; ++i)
                n += kTables[t].pairs[i].vu0 ? 1u : 0u;
        return n;
    }

    namespace
    {
        // Fills table[pc / 8] with the function of the translated pair that
        // has exactly the code memory's words at pc (only pairs marked vu0
        // when vu0Only).
        void resolveFor(const uint8_t *vuCode, uint32_t codeSize,
                        ben10::vu::Core::NativePairFn *table, uint32_t entries, bool vu0Only)
        {
            std::call_once(g_once, buildIndex);
            for (uint32_t slot = 0; slot < entries && slot < g_byPc.size(); ++slot)
            {
                const uint32_t pc = slot * 8u;
                if (pc + 8u > codeSize)
                    break;
                uint32_t lower = 0, upper = 0;
                std::memcpy(&lower, vuCode + pc, 4);
                std::memcpy(&upper, vuCode + pc + 4, 4);
                for (const NativePair *p : g_byPc[slot])
                    if (p->lower == lower && p->upper == upper && (!vu0Only || p->vu0))
                    {
                        table[slot] = p->fn;
                        break;
                    }
            }
            if (!g_blocksEnabled)
                return;
            // A block replaces its first pair's function when all its pairs
            // are in code memory as translated (the longest one if several).
            for (uint32_t slot = 0; slot < entries && slot < g_blocksByPc.size(); ++slot)
            {
                const NativeBlock *best = nullptr;
                for (const NativeBlock *b : g_blocksByPc[slot])
                {
                    if (vu0Only && !b->vu0)
                        continue;
                    if (b->pc + b->count * 8u > codeSize || slot + b->count > entries)
                        continue;
                    if (std::memcmp(vuCode + b->pc, b->words, b->count * 8u) != 0)
                        continue;
                    if (best == nullptr || b->count > best->count)
                        best = b;
                }
                if (best != nullptr)
                    table[slot] = best->fn;
            }
        }
    }

    void resolveVu0(const uint8_t *vuCode, uint32_t codeSize,
                    ben10::vu::Core::NativePairFn *table, uint32_t entries)
    {
        resolveFor(vuCode, codeSize, table, entries, true);
    }

    void resolve(const uint8_t *vuCode, uint32_t codeSize,
                 ben10::vu::Core::NativePairFn *table, uint32_t entries)
    {
        resolveFor(vuCode, codeSize, table, entries, false);
    }

    const Vu0Program *findVu0Program(const uint8_t *code, uint32_t codeSize, uint32_t pc)
    {
        for (size_t i = 0; i < kVu0ProgramCount; ++i)
        {
            const Vu0Program &p = kVu0Programs[i];
            // (one that ended at the top of memory would leave its PC at 0)
            if (p.pc == pc && p.pc + p.count * 8u < codeSize && std::memcmp(code + p.pc, p.words, p.count * 8u) == 0)
                return &p;
        }
        return nullptr;
    }
}
