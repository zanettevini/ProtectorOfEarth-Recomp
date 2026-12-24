// Imported from PS2Recomp (src/lib/vu/ps2_vu1_core.cpp, ps2_vu1_upper.cpp, ps2_vu1_lower.cpp, as patched by
// patches/ps2recomp/0001-0074) by tools/vu_core_import (findings/21 s.35):
// the port's own VU model, GPL-3.0. Changed here from now on.
#include "vu/core/vu_core.h"
#include "runtime/gs/ps2_gif_arbiter.h"
#include "runtime/gs/gs_frontend.h"
#include "runtime/ps2_memory.h"
#include "vu/core/vu_core_detail.h"
#include <algorithm>
#include <atomic>
#include <cfenv>
#if defined(__x86_64__) || defined(_M_X64)
#include <xmmintrin.h>
#endif
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <bit>
#include <cstring>
#include <filesystem>
#include <limits>
#include <ps2_log.h>
#include "vu/core/vu_core_lower_inl.h"
#include "vu/vu1_lean.h"

// ---- from src/lib/vu/ps2_vu1_core.cpp
namespace ben10::vu
{

namespace
{
    constexpr uint8_t laneForComponent(uint32_t component)
    {
        return static_cast<uint8_t>(1u << (3u - component));
    }
}

void Core::addVfRead(InstructionUsage &usage, uint8_t reg, uint8_t lanes)
{
    if (lanes == 0u)
        return;
    for (uint32_t index = 0; index < usage.vfReadCount; ++index)
    {
        if (usage.vfRead[index].reg == reg)
        {
            usage.vfRead[index].lanes |= lanes;
            return;
        }
    }
    if (usage.vfReadCount < usage.vfRead.size())
        usage.vfRead[usage.vfReadCount++] = {reg, lanes};
}

void Core::addVfWrite(InstructionUsage &usage, uint8_t reg, uint8_t lanes)
{
    if (reg == 0u || lanes == 0u)
        return;
    if (usage.vfWrite.reg == 0u)
        usage.vfWrite = {reg, lanes};
    else if (usage.vfWrite.reg == reg)
        usage.vfWrite.lanes |= lanes;
}

uint8_t Core::vfReadLanes(const InstructionUsage &usage, uint8_t reg)
{
    for (uint32_t index = 0; index < usage.vfReadCount; ++index)
    {
        if (usage.vfRead[index].reg == reg)
            return usage.vfRead[index].lanes;
    }
    return 0u;
}

Core::Core(Unit unit)
    : m_unit(unit)
{
    reset();
}

void Core::resetScheduler()
{
    m_flagPipeline = {};
    m_fdiv = {};
    m_efu = {};
    m_storePipeline = {};
    m_vfWritePipeline = {};
    m_viWritePipeline = {};
    m_accWritePipeline = {};
    m_xgkick.resetControl();
    m_xgkickNextCycle = UINT64_MAX;
    m_vfReady = {};
    m_viReady = {};
    m_accReady = {};
    m_vfLatestWrite = {};
    m_viLatestWrite = {};
    m_accLatestWrite = {};
    m_nextWriteSequence = 0;
    m_nextCommitCycle = 0;
    m_nextEventCycle = 0;
    m_immediatePendingUntil = 0;
    m_flagHead = 0;
    m_flagCount = 0;
    m_efuValid = 0;
    m_storeValid = 0;
    m_vfValid = 0;
    m_viValid = 0;
    m_accValid = 0;
    m_efuResourceReady = 0;
    m_workingClip = m_state.clip;
    m_viBranchBackupValue = 0;
    m_viBranchBackupReg = 0;
    m_viBranchBackupValid = false;
    m_stopRequested = false;
    m_pendingHaltD = false;
    m_pendingHaltT = false;
}

void Core::restartScheduler()
{
    // The last program ended with its pipelines flushed (m_quiet): every
    // queue is empty, so only what a new program could still see is set.
    // - The entries' other fields are written when they are queued.
    // - The ready cycles left in m_*Ready are at most kMaxPipelineLatency
    //   after the last pair, so from here on they are all past, as the
    //   zeros of resetScheduler would be. (The cycle count itself only
    //   matters as a difference.)
    // - m_*LatestWrite are compared with the sequence of a queued write,
    //   and the sequence goes on counting.
    m_cycle += kMaxPipelineLatency;
    m_fdiv = {};
    m_nextCommitCycle = 0;
    m_nextEventCycle = 0;
    m_immediatePendingUntil = 0;
    m_flagHead = 0;
    m_flagCount = 0;
    m_workingClip = m_state.clip;
    m_viBranchBackupValue = 0;
    m_viBranchBackupReg = 0;
    m_viBranchBackupValid = false;
    m_stopRequested = false;
    m_pendingHaltD = false;
    m_pendingHaltT = false;
}

void Core::reset()
{
    std::memset(&m_state, 0, sizeof(m_state));
    m_state.vf[0][3] = 1.0f;
    m_state.q = 1.0f;
    m_state.r = 0x3F800000u;
    m_cycle = 0;
    m_quiet = false;
    resetScheduler();
}

// broadcast, normalizeResult and the FMAC result/flag helpers (applyDest ...
// applyFmacDestAcc) are inline in vu/core/vu_core_fmac_inl.h.


// readBranchVi: inline in vu/core/vu_core.h.

// recordViWriteForBranch: inline in vu/core/vu_core.h.

void Core::queueFsset(uint16_t immediate)
{
    // An FMAC result issued in this same cycle (the pair's upper
    // instruction) does not write the status flag.
    for (uint32_t i = 0; i < m_flagCount; ++i)
    {
        FlagPipelineEntry &entry = m_flagPipeline[(m_flagHead + i) & (kMaxFlagEntries - 1u)];
        if (entry.readyCycle == m_cycle + kFmacLatency)
            entry.writes = static_cast<uint8_t>(entry.writes & ~kFlagWritesStatus);
    }

    if (FlagPipelineEntry *entry = appendFlagEntry(0xFFFFFFFEu, false))
    {
        entry->status = static_cast<uint32_t>(immediate) & 0xFC0u;
        entry->writes = kFlagWritesSticky;
        m_flagStickyIssued = (entry->status >> 6) & 0xFu;
    }
}

void Core::queueClip(uint32_t clip)
{
    m_workingClip = ((m_workingClip << 6) | (clip & 0x3Fu)) & 0xFFFFFFu;
    if (FlagPipelineEntry *entry = appendFlagEntry(0xFFFFFFFDu, true))
    {
        entry->clip = m_workingClip;
        entry->writes = kFlagWritesClip;
    }
}

void Core::queueFcset(uint32_t clip)
{
    m_workingClip = clip & 0xFFFFFFu;
    // A CLIP result issued in this same cycle does not write the clip flag.
    for (uint32_t i = 0; i < m_flagCount; ++i)
    {
        FlagPipelineEntry &entry = m_flagPipeline[(m_flagHead + i) & (kMaxFlagEntries - 1u)];
        if (entry.readyCycle == m_cycle + kFmacLatency)
            entry.writes = static_cast<uint8_t>(entry.writes & ~kFlagWritesClip);
    }
    if (FlagPipelineEntry *entry = appendFlagEntry(0xFFFFFFFAu, false))
    {
        entry->clip = m_workingClip;
        entry->writes = kFlagWritesClip;
    }
}

void Core::queueQ(float value, uint32_t latency, uint32_t statusDi)
{
    uint32_t ignoredFlags = 0u;
    value = normalizeResult(value, ignoredFlags);
    m_fdiv.valid = true;
    m_fdiv.readyCycle = m_cycle + latency;
    notePipelineReady(m_fdiv.readyCycle);
    m_fdiv.value = value;
    m_fdiv.statusDi = statusDi & 0x30u;
}

void Core::queueP(float value, uint32_t latency)
{
    uint32_t ignoredFlags = 0u;
    value = normalizeResult(value, ignoredFlags);
    for (ScalarPipelineEntry &entry : m_efu)
    {
        if (!entry.valid)
        {
            entry.valid = true;
            m_efuValid |= 1u << static_cast<uint32_t>(&entry - m_efu.data());
            entry.readyCycle = m_cycle + latency;
            notePipelineReady(entry.readyCycle);
            entry.value = value;
            // EFU throughput is one cycle shorter than result visibility.
            m_efuResourceReady = m_cycle + (latency > 0u ? latency - 1u : 0u);
            return;
        }
    }
    reportReservedInstruction(false, 0xFFFFFFF9u);
}

void Core::queueStore(uint32_t address, const uint32_t words[4], uint8_t laneMask)
{
    for (PendingStore &store : m_storePipeline)
    {
        if (!store.valid)
        {
            store.valid = true;
            m_storeValid |= 1u << static_cast<uint32_t>(&store - m_storePipeline.data());
            store.readyCycle = m_cycle + 1u;
            notePipelineReady(store.readyCycle);
            store.address = address;
            store.laneMask = laneMask;
            std::copy(words, words + 4, store.words.begin());
            return;
        }
    }
    reportReservedInstruction(false, 0xFFFFFFFCu);
}

void Core::queueVfWrite(uint8_t reg, uint8_t laneMask,
                                  const float value[4], uint32_t latency)
{
    if (reg == 0u || laneMask == 0u)
        return;
    for (PendingVfWrite &write : m_vfWritePipeline)
    {
        if (!write.valid)
        {
            write = {};
            write.valid = true;
            m_vfValid |= 1u << static_cast<uint32_t>(&write - m_vfWritePipeline.data());
            write.readyCycle = m_cycle + latency;
            notePipelineReady(write.readyCycle);
            write.sequence = ++m_nextWriteSequence;
            write.reg = reg;
            write.laneMask = laneMask;
            std::copy(value, value + 4, write.value.begin());
            for (uint32_t component = 0; component < 4u; ++component)
            {
                if ((laneMask & laneForComponent(component)) != 0u)
                    m_vfLatestWrite[reg][component] = write.sequence;
            }
            return;
        }
    }
    reportReservedInstruction(false, 0xFFFFFFF7u);
}

void Core::queueViWrite(uint8_t reg, int32_t value, uint32_t latency)
{
    if (reg == 0u)
        return;
    for (PendingViWrite &write : m_viWritePipeline)
    {
        if (!write.valid)
        {
            write = {};
            write.valid = true;
            m_viValid |= 1u << static_cast<uint32_t>(&write - m_viWritePipeline.data());
            write.readyCycle = m_cycle + latency;
            notePipelineReady(write.readyCycle);
            write.sequence = ++m_nextWriteSequence;
            write.reg = reg;
            write.value = value;
            m_viLatestWrite[reg] = write.sequence;
            return;
        }
    }
    reportReservedInstruction(false, 0xFFFFFFF6u);
}

void Core::queueAccWrite(uint8_t laneMask, const float value[4], uint32_t latency)
{
    if (laneMask == 0u)
        return;
    for (PendingAccWrite &write : m_accWritePipeline)
    {
        if (!write.valid)
        {
            write = {};
            write.valid = true;
            m_accValid |= 1u << static_cast<uint32_t>(&write - m_accWritePipeline.data());
            write.readyCycle = m_cycle + latency;
            notePipelineReady(write.readyCycle);
            write.sequence = ++m_nextWriteSequence;
            write.laneMask = laneMask;
            std::copy(value, value + 4, write.value.begin());
            for (uint32_t component = 0; component < 4u; ++component)
            {
                if ((laneMask & laneForComponent(component)) != 0u)
                    m_accLatestWrite[component] = write.sequence;
            }
            return;
        }
    }
    reportReservedInstruction(true, 0xFFFFFFF5u);
}

uint64_t Core::earliestPendingReadyCycle() const noexcept
{
    uint64_t earliest = UINT64_MAX;
    auto consider = [&earliest](bool valid, uint64_t readyCycle)
    {
        if (valid && readyCycle < earliest)
            earliest = readyCycle;
    };
    // Flag entries already due count as committed (materializeFlags
    // applies them when the flags are read).
    consider(true, firstPendingFlagCycle());
    consider(m_fdiv.valid, m_fdiv.readyCycle);
    for (const ScalarPipelineEntry &entry : m_efu)
        consider(entry.valid, entry.readyCycle);
    for (const PendingStore &store : m_storePipeline)
        consider(store.valid, store.readyCycle);
    for (const PendingVfWrite &write : m_vfWritePipeline)
        consider(write.valid, write.readyCycle);
    for (const PendingViWrite &write : m_viWritePipeline)
        consider(write.valid, write.readyCycle);
    for (const PendingAccWrite &write : m_accWritePipeline)
        consider(write.valid, write.readyCycle);
    // Results written at issue (writeVfNow): only the latest due cycle is
    // kept, which is enough for the one user (flushPipelines asks whether
    // anything other than XGKICK is pending).
    consider(m_cycle < m_immediatePendingUntil, m_immediatePendingUntil);
    return earliest;
}

void Core::commitReadyPipelines()
{
    // Nothing can be ready before the earliest queued readyCycle: skip the
    // pass. Otherwise only the valid slots are visited (the m_*Valid bit
    // masks), in slot order, so entries commit in the same order and on the
    // same cycle as with a full scan on every cycle. The pass also finds the
    // earliest readyCycle of the entries it leaves queued.
    if (m_cycle < m_nextCommitCycle)
        return;

    uint64_t earliest = UINT64_MAX;
    auto keep = [&earliest](uint64_t readyCycle)
    {
        if (readyCycle < earliest)
            earliest = readyCycle;
    };
    auto slot = [](uint32_t mask)
    {
        return static_cast<uint32_t>(std::countr_zero(mask));
    };

    // Flag entries are not committed here: materializeFlags() applies the
    // due ones when the flags are read (lower flag instructions, the FDIV
    // status update below, the end of run()).

    if (m_fdiv.valid)
    {
        if (m_fdiv.readyCycle <= m_cycle)
        {
            materializeFlags(); // flag entries due this cycle came first
            m_state.q = m_fdiv.value;
            const uint32_t currentDi = m_fdiv.statusDi & 0x30u;
            m_state.status = (m_state.status & 0xFCFu) | currentDi | (currentDi << 6);
            m_fdiv.valid = false; // queueQ sets every field
        }
        else
            keep(m_fdiv.readyCycle);
    }

    for (uint32_t mask = m_efuValid; mask != 0u; mask &= mask - 1u)
    {
        const uint32_t index = slot(mask);
        ScalarPipelineEntry &entry = m_efu[index];
        if (entry.readyCycle <= m_cycle)
        {
            m_state.p = entry.value;
            entry.valid = false; // queueP sets every field the commit reads
            m_efuValid &= ~(1u << index);
        }
        else
            keep(entry.readyCycle);
    }

    for (uint32_t mask = m_storeValid; mask != 0u; mask &= mask - 1u)
    {
        const uint32_t index = slot(mask);
        PendingStore &store = m_storePipeline[index];
        if (store.readyCycle > m_cycle)
        {
            keep(store.readyCycle);
            continue;
        }
        if (m_activeVuData && store.address + 16u <= m_activeVuDataSize)
        {
            uint32_t oldWords[4]{};
            std::memcpy(oldWords, m_activeVuData + store.address, sizeof(oldWords));
            for (uint32_t component = 0; component < 4u; ++component)
            {
                if ((store.laneMask & laneForComponent(component)) != 0u)
                    oldWords[component] = store.words[component];
            }
            std::memcpy(m_activeVuData + store.address, oldWords, sizeof(oldWords));
            storeForPath1(store.address, m_cycle - 1u); // seen by this cycle's qword
        }
        store.valid = false; // the insert resets the whole entry
        m_storeValid &= ~(1u << index);
    }

    for (uint32_t mask = m_vfValid; mask != 0u; mask &= mask - 1u)
    {
        const uint32_t index = slot(mask);
        PendingVfWrite &write = m_vfWritePipeline[index];
        if (write.readyCycle > m_cycle)
        {
            keep(write.readyCycle);
            continue;
        }
        for (uint32_t component = 0; component < 4u; ++component)
        {
            if ((write.laneMask & laneForComponent(component)) != 0u &&
                m_vfLatestWrite[write.reg][component] == write.sequence)
            {
                m_state.vf[write.reg][component] = write.value[component];
            }
        }
        write.valid = false; // the insert resets the whole entry
        m_vfValid &= ~(1u << index);
    }

    for (uint32_t mask = m_viValid; mask != 0u; mask &= mask - 1u)
    {
        const uint32_t index = slot(mask);
        PendingViWrite &write = m_viWritePipeline[index];
        if (write.readyCycle > m_cycle)
        {
            keep(write.readyCycle);
            continue;
        }
        if (m_viLatestWrite[write.reg] == write.sequence)
            m_state.vi[write.reg] = static_cast<int16_t>(write.value);
        write.valid = false; // the insert resets the whole entry
        m_viValid &= ~(1u << index);
    }

    for (uint32_t mask = m_accValid; mask != 0u; mask &= mask - 1u)
    {
        const uint32_t index = slot(mask);
        PendingAccWrite &write = m_accWritePipeline[index];
        if (write.readyCycle > m_cycle)
        {
            keep(write.readyCycle);
            continue;
        }
        for (uint32_t component = 0; component < 4u; ++component)
        {
            if ((write.laneMask & laneForComponent(component)) != 0u &&
                m_accLatestWrite[component] == write.sequence)
            {
                m_state.acc[component] = write.value[component];
            }
        }
        write.valid = false; // the insert resets the whole entry
        m_accValid &= ~(1u << index);
    }

    m_nextCommitCycle = earliest;
}

void Core::progressXgkick()
{
    if (!m_xgkick.active || !m_activeVuData || m_activeVuDataSize == 0u)
        return;

    ++m_xgkick.cycleCredit;
    while (m_xgkick.active && m_xgkick.cycleCredit >= 2u)
    {
        m_xgkick.cycleCredit -= 2u;
        if (m_xgkick.copiedBytes > XgkickPipeline::kBufferSize - 16u)
        {
            reportReservedInstruction(false, 0xFFFFFFFBu);
            m_xgkick.active = false;
            return;
        }

        const uint32_t qwordOffset = m_xgkick.copiedBytes;
        // (VU memory is 4 or 16 KB: a mask instead of a division when its
        // size is a power of two, the same value; findings/21 s.37)
        const uint32_t sourceOffset = m_xgkick.sourceAddress + m_xgkick.copiedBytes;
        const uint32_t firstSource = (m_activeVuDataSize & (m_activeVuDataSize - 1u)) == 0u
                                         ? (sourceOffset & (m_activeVuDataSize - 1u))
                                         : sourceOffset % m_activeVuDataSize;
        if (firstSource + 16u <= m_activeVuDataSize)
        {
            // The qword does not wrap around VU memory: one copy.
            std::memcpy(m_xgkick.packet.data() + m_xgkick.copiedBytes, m_activeVuData + firstSource, 16u);
        }
        else
        {
            for (uint32_t i = 0; i < 16u; ++i)
            {
                const uint32_t source = (m_xgkick.sourceAddress + m_xgkick.copiedBytes + i) % m_activeVuDataSize;
                m_xgkick.packet[m_xgkick.copiedBytes + i] = m_activeVuData[source];
            }
        }
        m_xgkick.copiedBytes += 16u;

        if (m_xgkick.currentTagEnd == 0u)
        {
            uint64_t tagLo = 0;
            std::memcpy(&tagLo, m_xgkick.packet.data() + qwordOffset, sizeof(tagLo));
            const uint32_t nloop = static_cast<uint32_t>(tagLo & 0x7FFFu);
            const uint32_t format = static_cast<uint32_t>((tagLo >> 58) & 0x3u);
            uint32_t nreg = static_cast<uint32_t>((tagLo >> 60) & 0xFu);
            if (nreg == 0u)
                nreg = 16u;

            uint64_t tagBytes = 16u;
            if (format == 0u)
                tagBytes += static_cast<uint64_t>(nloop) * nreg * 16u;
            else if (format == 1u)
                tagBytes += ((static_cast<uint64_t>(nloop) * nreg + 1u) & ~1ull) * 8u;
            else if (format == 2u || format == 3u) // FLG=3 ("disabled" in the GS manual) behaves exactly like IMAGE: NLOOP qwords of image data.
                tagBytes += static_cast<uint64_t>(nloop) * 16u;
            else
            {
                reportReservedInstruction(false, 0xFFFFFFF8u);
                m_xgkick.active = false;
                return;
            }

            if (tagBytes > XgkickPipeline::kBufferSize - qwordOffset)
            {
                reportReservedInstruction(false, 0xFFFFFFFBu);
                m_xgkick.active = false;
                return;
            }
            m_xgkick.currentTagEnd = qwordOffset + static_cast<uint32_t>(tagBytes);
            m_xgkick.currentTagEop = ((tagLo >> 15) & 1u) != 0u;
            if (m_xgkick.currentTagEop)
                m_xgkick.totalBytes = m_xgkick.currentTagEnd;
        }

        if (m_xgkick.copiedBytes >= m_xgkick.currentTagEnd)
        {
            if (m_xgkick.currentTagEop)
                finishXgkick();
            else
            {
                // The next transferred qword is another GIFtag.
                m_xgkick.currentTagEnd = 0u;
                m_xgkick.currentTagEop = false;
            }
        }
    }
}

void Core::finishXgkick()
{
    if (!m_xgkick.active)
        return;

    if (m_activeMemory)
        m_activeMemory->submitGifPacket(GifPathId::Path1, m_xgkick.packet.data(), m_xgkick.totalBytes);
    else if (m_activeGs)
        m_activeGs->processGIFPacket(m_xgkick.packet.data(), m_xgkick.totalBytes);
    m_xgkick.active = false;
}

void Core::startXgkick(uint32_t qwordAddress)
{
    if (m_unit != Unit::VU1 || !m_activeVuData || m_activeVuDataSize < 16u)
        return;

    const uint32_t sourceAddress = (qwordAddress * 16u) % m_activeVuDataSize;
    m_xgkick.resetControl();
    m_xgkick.active = true;
    m_xgkick.sourceAddress = sourceAddress;
    m_xgkick.cycleCredit = 1u; // XGKICK's issue cycle counts toward PATH1.
    m_xgkick.issueCycle = m_cycle;
    m_xgkickNextCycle = m_cycle + 1u; // its credit reaches two at the next cycle
    // The packet at once, instead of a qword every second cycle while the
    // program goes on (findings/68 s.4): the event left is the cycle its
    // last qword moves, and a store to a qword that has not moved yet goes
    // to the copy too (storeForPath1). Step by step when the packet is bad
    // or longer than VU memory.
    if ((m_activeVuDataSize & (m_activeVuDataSize - 1u)) == 0u)
    {
        uint64_t qwords = 0;
        if (takeRestOfPacket(qwords) && m_xgkick.totalBytes <= m_activeVuDataSize)
        {
            m_xgkick.eager = true;
            m_xgkickNextCycle = m_cycle + 1u + 2u * (qwords - 1u);
        }
        else
        {
            m_xgkick.copiedBytes = 0u;
            m_xgkick.currentTagEnd = 0u;
            m_xgkick.currentTagEop = false;
            m_xgkick.totalBytes = 0u;
        }
    }
    m_nextEventCycle = std::min(m_nextEventCycle, m_xgkickNextCycle);
}

void Core::xgkickEvent()
{
    if (!m_xgkick.active)
    {
        m_xgkickNextCycle = UINT64_MAX;
        return;
    }
    if (m_xgkick.eager)
    {
        finishXgkick();
        m_xgkick.eager = false;
        m_xgkickNextCycle = UINT64_MAX;
        return;
    }
    if (!m_activeVuData || m_activeVuDataSize == 0u)
    {
        // No VU memory: a cycle adds nothing (as progressXgkick); look again
        // at the next one.
        m_xgkickNextCycle = m_cycle + 1u;
        return;
    }
    // The cycles since the last qword (or the start) added their credit:
    // one before this cycle, as with a step on every cycle.
    m_xgkick.cycleCredit = 1u;
    progressXgkick(); // this cycle's credit, then the qword
    m_xgkickNextCycle = m_xgkick.active ? m_cycle + 2u : UINT64_MAX;
}


bool Core::takeRestOfPacket(uint64_t &qwords)
{
    const uint32_t size = m_activeVuDataSize;
    const bool powerOfTwo = (size & (size - 1u)) == 0u;
    // Copies `bytes` (a multiple of 16) of the packet from `offset` on,
    // wrapping around VU memory as progressXgkick does.
    const auto copyRange = [&](uint32_t offset, uint32_t bytes)
    {
        while (bytes > 0u)
        {
            const uint32_t sourceOffset = m_xgkick.sourceAddress + offset;
            const uint32_t source = powerOfTwo ? (sourceOffset & (size - 1u)) : sourceOffset % size;
            if (source + 16u > size)
            {
                // A qword across the end of VU memory (only when the size is
                // not a multiple of 16): byte by byte, as progressXgkick.
                for (uint32_t i = 0; i < 16u; ++i)
                    m_xgkick.packet[offset + i] = m_activeVuData[(m_xgkick.sourceAddress + offset + i) % size];
                offset += 16u;
                bytes -= 16u;
                continue;
            }
            uint32_t chunk = std::min(bytes, size - source);
            chunk &= ~15u;
            std::memcpy(m_xgkick.packet.data() + offset, m_activeVuData + source, chunk);
            offset += chunk;
            bytes -= chunk;
        }
    };

    uint32_t copied = m_xgkick.copiedBytes;
    uint32_t tagEnd = m_xgkick.currentTagEnd;
    bool eop = m_xgkick.currentTagEop;
    uint32_t total = m_xgkick.totalBytes;
    qwords = 0;
    for (;;)
    {
        if (tagEnd == 0u)
        {
            // The next qword is a GIFtag.
            if (copied > XgkickPipeline::kBufferSize - 16u)
                return false; // reported by the step by step code
            copyRange(copied, 16u);
            uint64_t tagLo = 0;
            std::memcpy(&tagLo, m_xgkick.packet.data() + copied, sizeof(tagLo));
            const uint32_t nloop = static_cast<uint32_t>(tagLo & 0x7FFFu);
            const uint32_t format = static_cast<uint32_t>((tagLo >> 58) & 0x3u);
            uint32_t nreg = static_cast<uint32_t>((tagLo >> 60) & 0xFu);
            if (nreg == 0u)
                nreg = 16u;
            uint64_t tagBytes = 16u;
            if (format == 0u)
                tagBytes += static_cast<uint64_t>(nloop) * nreg * 16u;
            else if (format == 1u)
                tagBytes += ((static_cast<uint64_t>(nloop) * nreg + 1u) & ~1ull) * 8u;
            else
                tagBytes += static_cast<uint64_t>(nloop) * 16u; // IMAGE, and FLG=3 like it
            if (tagBytes > XgkickPipeline::kBufferSize - copied)
                return false; // reported by the step by step code
            tagEnd = copied + static_cast<uint32_t>(tagBytes);
            eop = ((tagLo >> 15) & 1u) != 0u;
            if (eop)
                total = tagEnd;
            copied += 16u;
            ++qwords;
        }
        if (copied < tagEnd)
        {
            // The tag's data (tag sizes are whole qwords).
            const uint32_t bytes = tagEnd - copied;
            copyRange(copied, bytes);
            copied = tagEnd;
            qwords += bytes / 16u;
        }
        if (eop)
            break;
        tagEnd = 0u; // the next qword is another GIFtag
    }

    if (qwords == 0u)
        return false; // (not reached: an active transfer has a qword left)
    m_xgkick.copiedBytes = copied;
    m_xgkick.currentTagEnd = tagEnd;
    m_xgkick.currentTagEop = eop;
    m_xgkick.totalBytes = total;
    return true;
}

bool Core::drainXgkickAtOnce()
{
    // Called by flushPipelines when PATH1 is the only thing still running:
    // no VU instruction runs any more, so nothing writes VU memory before
    // the transfer ends, and reading the rest of the packet now gives the
    // bytes the qword-by-qword steps would read. The step by step loop moves
    // one qword per xgkickEvent: the first at max(m_cycle + 1,
    // m_xgkickNextCycle), then one every two cycles, and stops on the cycle
    // of the last qword. That loop was about 5% of the VIF1 worker in a busy
    // fight (findings/66 s.1).
    if (!m_xgkick.active || !m_activeVuData || m_activeVuDataSize < 16u)
        return false;
    if (m_xgkick.eager)
    {
        // All copied already: on to the cycle of its last qword.
        m_cycle = std::max(m_cycle + 1u, m_xgkickNextCycle);
        m_state.cycles = m_cycle;
        xgkickEvent();
        return true;
    }

    uint64_t qwords = 0;
    if (!takeRestOfPacket(qwords))
        return false;
    const uint64_t first = std::max(m_cycle + 1u, m_xgkickNextCycle);
    m_cycle = first + 2u * (qwords - 1u);
    m_state.cycles = m_cycle;
    finishXgkick();
    m_xgkickNextCycle = UINT64_MAX;
    return true;
}

void Core::updateEagerPacket(uint32_t address, uint64_t cycle)
{
    // (VU memory is a power of two and the packet no longer than it:
    // startXgkick)
    const uint32_t offset = (address - m_xgkick.sourceAddress) & (m_activeVuDataSize - 1u) & ~15u;
    if (!m_xgkick.active || offset >= m_xgkick.totalBytes)
        return;
    // Qword k moves at issue + 1 + 2k, after the stores of the cycle before.
    if (m_xgkick.issueCycle + 1u + 2u * (offset / 16u) <= cycle)
        return;
    std::memcpy(m_xgkick.packet.data() + offset, m_activeVuData + (address & ~15u), 16u);
    // A GIFtag? Then what follows it may be another size: again from there.
    // (What has not moved yet is the same in VU memory and in the packet.)
    uint32_t tag = 0u;
    while (tag < offset)
        tag = tagEndAt(tag);
    if (tag != offset)
        return;
    m_xgkick.copiedBytes = offset;
    m_xgkick.currentTagEnd = 0u;
    m_xgkick.currentTagEop = false;
    uint64_t qwords = 0;
    if (takeRestOfPacket(qwords) && m_xgkick.totalBytes <= m_activeVuDataSize)
    {
        m_xgkickNextCycle = m_xgkick.issueCycle + 1u + 2u * (m_xgkick.totalBytes / 16u - 1u);
        m_nextEventCycle = std::min(m_nextEventCycle, m_xgkickNextCycle);
        return;
    }
    // The packet is bad now (or longer than VU memory): step by step from
    // the first qword that has not moved.
    const uint64_t started = m_xgkick.issueCycle + 1u;
    const uint32_t moved = cycle < started ? 0u : static_cast<uint32_t>((cycle - started) / 2u + 1u);
    m_xgkick.eager = false;
    m_xgkick.copiedBytes = moved * 16u;
    m_xgkick.currentTagEnd = 0u;
    m_xgkick.currentTagEop = false;
    m_xgkick.totalBytes = 0u;
    // (the tag that holds the last moved qword; none if that one ended it,
    // and never the last tag, which comes at `offset` or later)
    for (tag = 0u; tag < m_xgkick.copiedBytes; tag = tagEndAt(tag))
        if (tagEndAt(tag) > m_xgkick.copiedBytes)
            m_xgkick.currentTagEnd = tagEndAt(tag);
    m_xgkickNextCycle = started + 2u * moved;
    m_nextEventCycle = std::min(m_nextEventCycle, m_xgkickNextCycle);
}

uint32_t Core::tagEndAt(uint32_t tag) const
{
    uint64_t tagLo = 0;
    std::memcpy(&tagLo, m_xgkick.packet.data() + tag, sizeof(tagLo));
    const uint32_t nloop = static_cast<uint32_t>(tagLo & 0x7FFFu);
    const uint32_t format = static_cast<uint32_t>((tagLo >> 58) & 0x3u);
    const uint32_t nreg = ((static_cast<uint32_t>(tagLo >> 60) + 15u) & 0xFu) + 1u; // 0 means 16
    return tag + 16u +
           (format == 0u   ? nloop * nreg * 16u
            : format == 1u ? ((nloop * nreg + 1u) & ~1u) * 8u
                           : nloop * 16u);
}

void Core::advanceTo(uint64_t targetCycle)
{
    while (m_cycle < targetCycle)
    {
        // Straight to the cycle before the next event: nothing else happens
        // in between (advanceOneCycle).
        if (const uint64_t before = std::min(m_nextEventCycle, targetCycle + 1u) - 1u; before > m_cycle && m_nextEventCycle != 0u)
        {
            m_cycle = before;
            continue;
        }
        advanceOneCycle();
    }
}

bool Core::pipelinesPending() const
{
    if (m_fdiv.valid || m_xgkick.active)
        return true;
    // VF/ACC results written at issue by translated code count as pending
    // until they would have committed (writeVfNow).
    if (m_cycle < m_immediatePendingUntil)
        return true;
    return flagEntryPending() || queuesPending();
}

void Core::flushPipelines()
{
    while (pipelinesPending())
    {
        if (m_xgkick.active && earliestPendingReadyCycle() == UINT64_MAX)
        {
            // Only PATH1 is still running: each cycle only counts and moves
            // XGKICK on (commitReadyPipelines has nothing to do), so step
            // just those two, without the per-cycle pipeline scans.
            if (drainXgkickAtOnce())
                continue;
            while (m_xgkick.active)
            {
                ++m_cycle;
                m_state.cycles = m_cycle;
                if (m_cycle >= m_xgkickNextCycle)
                    xgkickEvent();
            }
            continue;
        }
        if (!m_xgkick.active && !m_fdiv.valid && !queuesPending() && !m_stopRequested)
        {
            // Only marks are left (results already written, flags that are
            // applied when they are read): on to the last one's cycle.
            m_cycle = std::max(m_cycle, m_immediatePendingUntil);
            if (flagEntryPending())
                m_cycle = m_flagPipeline[(m_flagHead + m_flagCount - 1u) & (kMaxFlagEntries - 1u)].readyCycle;
            continue;
        }
        advanceOneCycle();
    }
}

// calculatePairReadyCycle and markPairWrites are inline in vu/core/vu_core.h.

Core::InstructionUsage Core::decodeUpperUsage(uint32_t upper) const
{
    InstructionUsage usage;
    usage.pipeline = PipelineFmac;
    usage.latency = kFmacLatency;

    const uint8_t op = static_cast<uint8_t>(upper & 0x3Fu);
    const uint8_t dest = DEST(upper);
    const uint8_t fs = FS(upper);
    const uint8_t ft = FT(upper);
    const uint8_t fd = FD(upper);

    if (op <= 0x2Fu)
    {
        addVfRead(usage, fs, dest);
        addVfWrite(usage, fd, dest);
        if (op <= 0x1Bu)
            addVfRead(usage, ft, laneForComponent(op & 3u));
        else if (op >= 0x28u)
            addVfRead(usage, ft, op == 0x2Eu ? 0xEu : dest);
        if (op == 0x08u || op == 0x09u || op == 0x0Au || op == 0x0Bu ||
            op == 0x0Cu || op == 0x0Du || op == 0x0Eu || op == 0x0Fu ||
            op == 0x21u || op == 0x23u || op == 0x25u || op == 0x27u ||
            op == 0x29u || op == 0x2Du || op == 0x2Eu)
        {
            usage.accRead = dest;
        }
        return usage;
    }

    if (op >= 0x3Cu)
    {
        const uint8_t special = static_cast<uint8_t>((upper & 3u) | ((upper >> 4) & 0x7Cu));
        const bool writesAcc =
            special <= 0x0Fu ||
            (special >= 0x18u && special <= 0x1Cu) ||
            special == 0x1Eu ||
            (special >= 0x20u && special <= 0x2Au) ||
            (special >= 0x2Cu && special <= 0x2Eu);
        if (writesAcc)
        {
            addVfRead(usage, fs, dest);
            if (special <= 0x1Bu)
                addVfRead(usage, ft, laneForComponent(special & 3u));
            else if ((special >= 0x28u && special <= 0x2Eu))
                addVfRead(usage, ft, special == 0x2Eu ? 0xEu : dest);
            usage.accWrite = dest;
            if ((special >= 0x08u && special <= 0x0Fu) ||
                special == 0x21u || special == 0x23u || special == 0x25u ||
                special == 0x27u || special == 0x29u || special == 0x2Du)
            {
                usage.accRead = dest;
            }
        }
        else if (special >= 0x10u && special <= 0x17u)
        {
            addVfRead(usage, fs, dest);
            addVfWrite(usage, ft, dest);
        }
        else if (special == 0x1Du)
        {
            addVfRead(usage, fs, dest);
            addVfWrite(usage, ft, dest);
        }
        else if (special == 0x1Fu)
        {
            addVfRead(usage, fs, 0xEu);
            addVfRead(usage, ft, 0x1u);
            usage.writesClip = true;
        }
        else if (special != 0x2Fu && special != 0x30u)
        {
            usage.reserved = true;
        }
        return usage;
    }

    usage.reserved = true;
    return usage;
}

Core::InstructionUsage Core::decodeLowerUsage(uint32_t lower) const
{
    InstructionUsage usage;
    if (lower == 0u || lower == 0x8000033Cu)
        return usage;

    const uint8_t opHi = static_cast<uint8_t>((lower >> 25) & 0x7Fu);
    const uint8_t vfT = FT(lower);
    const uint8_t vfS = FS(lower);
    const uint8_t viT = VIT(lower);
    const uint8_t viS = VIS(lower);
    const uint8_t viD = VID(lower);
    const uint8_t dest = DEST(lower);
    auto readVi = [&](uint8_t reg)
    {
        if (reg != 0u)
            usage.viRead |= static_cast<uint16_t>(1u << reg);
    };
    auto writeVi = [&](uint8_t reg)
    {
        if (reg != 0u)
            usage.viWrite |= static_cast<uint16_t>(1u << reg);
    };

    switch (opHi)
    {
    case 0x00:
        usage.pipeline = PipelineLsu;
        usage.latency = 4u;
        readVi(viS);
        addVfWrite(usage, vfT, dest);
        return usage;
    case 0x01:
        usage.pipeline = PipelineLsu;
        usage.latency = 1u;
        readVi(viT);
        addVfRead(usage, vfS, dest);
        return usage;
    case 0x04:
        usage.pipeline = PipelineLsu;
        usage.latency = 4u;
        readVi(viS);
        writeVi(viT);
        return usage;
    case 0x05:
        usage.pipeline = PipelineLsu;
        usage.latency = 1u;
        readVi(viS);
        readVi(viT);
        return usage;
    case 0x08:
    case 0x09:
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        usage.delaysNextBranchRead = true;
        readVi(viS);
        writeVi(viT);
        return usage;
    case 0x10:
    case 0x12:
    case 0x13:
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        usage.readsClip = true;
        writeVi(1u);
        return usage;
    case 0x11:
        usage.pipeline = PipelineFmac;
        usage.latency = kFmacLatency;
        usage.writesClip = true;
        return usage;
    case 0x14:
    case 0x16:
    case 0x17:
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        writeVi(viT);
        return usage;
    case 0x15:
        usage.pipeline = PipelineFmac;
        usage.latency = kFmacLatency;
        return usage;
    case 0x18:
    case 0x1A:
    case 0x1B:
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        readVi(viS);
        writeVi(viT);
        return usage;
    case 0x1C:
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        usage.readsClip = true;
        writeVi(viT);
        return usage;
    case 0x20:
        usage.pipeline = PipelineBranch;
        return usage;
    case 0x21:
        usage.pipeline = PipelineBranch;
        usage.latency = 1u;
        writeVi(viT);
        return usage;
    case 0x24:
        usage.pipeline = PipelineBranch;
        readVi(viS);
        return usage;
    case 0x25:
        usage.pipeline = PipelineBranch;
        usage.latency = 1u;
        readVi(viS);
        writeVi(viT);
        return usage;
    case 0x28:
    case 0x29:
        usage.pipeline = PipelineBranch;
        readVi(viS);
        readVi(viT);
        return usage;
    case 0x2C:
    case 0x2D:
    case 0x2E:
    case 0x2F:
        usage.pipeline = PipelineBranch;
        readVi(viS);
        return usage;
    case 0x40:
        break;
    default:
        usage.reserved = true;
        return usage;
    }

    const uint8_t direct = static_cast<uint8_t>(lower & 0x3Fu);
    if (direct == 0x30u || direct == 0x31u || direct == 0x34u || direct == 0x35u)
    {
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        usage.delaysNextBranchRead = true;
        readVi(viS);
        readVi(viT);
        writeVi(viD);
        return usage;
    }
    if (direct == 0x32u)
    {
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        usage.delaysNextBranchRead = true;
        readVi(viS);
        writeVi(viT);
        return usage;
    }
    if (direct < 0x3Cu)
    {
        usage.reserved = true;
        return usage;
    }

    const uint8_t special = static_cast<uint8_t>((lower & 3u) | ((lower >> 4) & 0x7Cu));
    switch (special)
    {
    case 0x30:
    case 0x31:
        usage.pipeline = PipelineFmac;
        usage.latency = 4u;
        addVfRead(usage, vfS, special == 0x31u ? 0xFu : dest);
        addVfWrite(usage, vfT, dest);
        break;
    case 0x34:
    case 0x36:
        usage.pipeline = PipelineLsu;
        usage.latency = 4u;
        usage.viLatency = 1u;
        usage.delaysNextBranchRead = true;
        readVi(viS);
        writeVi(viS);
        addVfWrite(usage, vfT, dest);
        break;
    case 0x35:
    case 0x37:
        usage.pipeline = PipelineLsu;
        usage.latency = 1u;
        usage.delaysNextBranchRead = true;
        readVi(viT);
        writeVi(viT);
        addVfRead(usage, vfS, dest);
        break;
    case 0x38:
        usage.pipeline = PipelineFdiv;
        usage.latency = 7u;
        addVfRead(usage, vfS, laneForComponent((lower >> 21) & 3u));
        addVfRead(usage, vfT, laneForComponent((lower >> 23) & 3u));
        break;
    case 0x39:
        usage.pipeline = PipelineFdiv;
        usage.latency = 7u;
        addVfRead(usage, vfT, laneForComponent((lower >> 23) & 3u));
        break;
    case 0x3A:
        usage.pipeline = PipelineFdiv;
        usage.latency = 13u;
        addVfRead(usage, vfS, laneForComponent((lower >> 21) & 3u));
        addVfRead(usage, vfT, laneForComponent((lower >> 23) & 3u));
        break;
    case 0x3B:
        usage.pipeline = PipelineFdiv;
        usage.waitQ = true;
        break;
    case 0x3C:
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        usage.delaysNextBranchRead = true;
        addVfRead(usage, vfS, laneForComponent((lower >> 21) & 3u));
        writeVi(viT);
        break;
    case 0x3D:
        usage.pipeline = PipelineFmac;
        usage.latency = 4u;
        readVi(viS);
        addVfWrite(usage, vfT, dest);
        break;
    case 0x3E:
        usage.pipeline = PipelineLsu;
        usage.latency = 4u;
        readVi(viS);
        writeVi(viT);
        break;
    case 0x3F:
        usage.pipeline = PipelineLsu;
        usage.latency = 1u;
        readVi(viS);
        readVi(viT);
        break;
    case 0x40:
    case 0x41:
        usage.pipeline = PipelineFmac;
        usage.latency = 4u;
        addVfWrite(usage, vfT, dest);
        break;
    case 0x42:
    case 0x43:
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        addVfRead(usage, vfS, laneForComponent((lower >> 21) & 3u));
        break;
    case 0x64:
        if (m_unit == Unit::VU0)
        {
            usage.reserved = true;
            break;
        }
        usage.pipeline = PipelineFmac;
        usage.latency = 4u;
        addVfWrite(usage, vfT, dest);
        break;
    case 0x68:
    case 0x69:
        usage.pipeline = PipelineIalu;
        usage.latency = 1u;
        writeVi(viT);
        break;
    case 0x6C:
        if (m_unit == Unit::VU0)
        {
            usage.reserved = true;
            break;
        }
        usage.pipeline = PipelineXgkick;
        usage.latency = 2u;
        readVi(viS);
        break;
    case 0x70:
    case 0x71:
    case 0x72:
    case 0x73:
    case 0x74:
    case 0x75:
    case 0x76:
    case 0x77:
    case 0x78:
    case 0x79:
    case 0x7A:
    case 0x7C:
    case 0x7D:
        if (m_unit == Unit::VU0)
        {
            usage.reserved = true;
            break;
        }
        usage.pipeline = PipelineEfu;
        switch (special)
        {
        case 0x70:
            usage.latency = 11u;
            break;
        case 0x71:
        case 0x72:
        case 0x77:
            usage.latency = 18u;
            break;
        case 0x73:
            usage.latency = 24u;
            break;
        case 0x74:
        case 0x75:
        case 0x7C:
            usage.latency = 54u;
            break;
        case 0x76:
        case 0x78:
        case 0x7A:
            usage.latency = 12u;
            break;
        case 0x79:
            usage.latency = 29u;
            break;
        case 0x7D:
            usage.latency = 44u;
            break;
        default:
            break;
        }
        if (special >= 0x70u && special <= 0x73u)
            addVfRead(usage, vfS, 0xEu);
        else if (special == 0x74u)
            addVfRead(usage, vfS, 0xCu);
        else if (special == 0x75u)
            addVfRead(usage, vfS, 0xAu);
        else if (special == 0x76u)
            addVfRead(usage, vfS, 0xFu);
        else
            addVfRead(usage, vfS, laneForComponent((lower >> 21) & 3u));
        break;
    case 0x7B:
        if (m_unit == Unit::VU0)
        {
            usage.reserved = true;
            break;
        }
        usage.pipeline = PipelineEfu;
        usage.waitP = true;
        break;
    default:
        usage.reserved = true;
        break;
    }
    return usage;
}

Core::DecodedInstructionPair Core::decodeInstructionPair(const uint8_t *vuCode, uint32_t pc) const
{
    DecodedInstructionPair decoded;
    std::memcpy(&decoded.lower, vuCode + pc, sizeof(decoded.lower));
    std::memcpy(&decoded.upper, vuCode + pc + sizeof(decoded.lower), sizeof(decoded.upper));
    decoded.iBit = (decoded.upper & 0x80000000u) != 0u;
    decoded.eBit = (decoded.upper & 0x40000000u) != 0u;
    decoded.mBit = (decoded.upper & 0x20000000u) != 0u;
    decoded.dBit = (decoded.upper & 0x10000000u) != 0u;
    decoded.tBit = (decoded.upper & 0x08000000u) != 0u;
    decoded.upperUsage = decodeUpperUsage(decoded.upper);
    if (!decoded.iBit)
        decoded.lowerUsage = decodeLowerUsage(decoded.lower);

    const uint8_t upperWriteReg = decoded.upperUsage.vfWrite.reg;
    if (upperWriteReg != 0u && (vfReadLanes(decoded.lowerUsage, upperWriteReg) != 0u || decoded.lowerUsage.vfWrite.reg == upperWriteReg))
    {
        decoded.upperVfShadowReg = upperWriteReg;
        if (decoded.lowerUsage.vfWrite.reg == upperWriteReg)
            decoded.suppressedLowerVf = upperWriteReg;
    }
    return decoded;
}

void Core::rebuildDecodedCodeCache(const uint8_t *vuCode, uint32_t codeSize,
                                             const PS2Memory *memory, uint64_t generation)
{
    // Decoding is lazy (getDecodedInstructionPairForPc): only forget the
    // pairs decoded for the previous code.
    m_decodedPairValid.fill(0u);

    m_cachedVuCode = vuCode;
    m_cachedMemory = memory;
    m_cachedCodeSize = codeSize;
    m_cachedCodeGeneration = generation;
    m_decodedCodeCacheValid = true;
}

const Core::DecodedInstructionPair &Core::getDecodedInstructionPairForPc(
    const uint8_t *vuCode, uint32_t codeSize, PS2Memory *memory, uint32_t pc)
{
    if ((pc & 7u) != 0u)
    {
        m_uncachedDecoded = decodeInstructionPair(vuCode, pc);
        return m_uncachedDecoded;
    }

    const bool trackedVu1Code = memory != nullptr &&
                                ((m_unit == Unit::VU1 && vuCode == memory->getVU1Code()) ||
                                 (m_unit == Unit::VU0 && vuCode == memory->getVU0Code()));
    if (!trackedVu1Code)
    {
        m_uncachedDecoded = decodeInstructionPair(vuCode, pc);
        return m_uncachedDecoded;
    }

    const uint64_t generation = m_unit == Unit::VU1 ? memory->getVU1CodeGeneration() : memory->getVU0CodeGeneration();
    if (!m_decodedCodeCacheValid ||
        m_cachedVuCode != vuCode ||
        m_cachedMemory != memory ||
        m_cachedCodeSize != codeSize ||
        m_cachedCodeGeneration != generation)
    {
        rebuildDecodedCodeCache(vuCode, codeSize, memory, generation);
    }
    const uint32_t pairIndex = pc / 8u;
    if (pairIndex >= kMaxDecodedPairs)
    {
        m_uncachedDecoded = decodeInstructionPair(vuCode, pc);
        return m_uncachedDecoded;
    }
    if (!m_decodedPairValid[pairIndex])
    {
        m_decodedCodeCache[pairIndex] = decodeInstructionPair(vuCode, pairIndex * 8u);
        m_decodedPairValid[pairIndex] = 1u;
    }
    return m_decodedCodeCache[pairIndex];
}

namespace
{
    // The latest program starts of each unit (execute and resume), for the
    // report of a reserved instruction (findings/61 s.8): which program ran
    // into it. One writer per unit (VU0: the EE thread; VU1: the VIF1
    // worker), read by that same thread.
    struct ProgramStart
    {
        uint32_t pc;
        uint64_t cycle;
        bool resume;
    };
    constexpr unsigned kStartsKept = 8u;
    ProgramStart g_starts[2][kStartsKept];
    unsigned g_startCount[2];

    void noteStart(bool vu1, uint32_t pc, uint64_t cycle, bool resume)
    {
        const int u = vu1 ? 1 : 0;
        g_starts[u][g_startCount[u]++ % kStartsKept] = {pc, cycle, resume};
    }
}

void Core::reportReservedInstruction(bool upper, uint32_t instruction)
{
    const bool vu1 = m_unit == Unit::VU1;
    RUNTIME_ERROR(
        "[VU" << (vu1 ? "1" : "0")
              << " reserved " << (upper ? "upper" : "lower")
              << "] cycle=" << m_cycle
              << " pc=0x" << std::hex << m_state.pc
              << " instruction=0x" << instruction
              << std::dec << '\n');
    // Which programs ran last: an address the game's code never holds there
    // means the micro memory held something else (findings/61 s.8).
    const int u = vu1 ? 1 : 0;
    std::string starts;
    for (unsigned i = 0; i < 4u && i < g_startCount[u]; ++i)
    {
        const ProgramStart &st = g_starts[u][(g_startCount[u] - 1u - i) % kStartsKept];
        char text[96];
        std::snprintf(text, sizeof(text), "%s%s 0x%X (cycle %llu)", i ? ", " : "", st.resume ? "resume at" : "start at", st.pc,
                      static_cast<unsigned long long>(st.cycle));
        starts += text;
    }
    std::fprintf(stderr, "[VU%d reserved] latest programs, newest first: %s\n", vu1 ? 1 : 0, starts.c_str());
    // BEN10_VU_RESERVED_DUMP=<folder>: the unit's micro and data memory as
    // they were, for the first 4 reports (the game's own code and data:
    // keep them out of the repository).
    if (const char *dir = std::getenv("BEN10_VU_RESERVED_DUMP"); dir && *dir && m_cachedVuCode)
    {
        static std::atomic<int> dumps{0};
        const int n = dumps.fetch_add(1);
        if (n < 4)
        {
            const std::string base = std::string(dir) + "/vu" + std::to_string(u) + "_reserved_" + std::to_string(n);
            bool ok = false;
            if (std::FILE *f = std::fopen((base + "_code.bin").c_str(), "wb"))
            {
                ok = std::fwrite(m_cachedVuCode, 1, m_cachedCodeSize, f) == m_cachedCodeSize;
                std::fclose(f);
            }
            if (m_activeVuData)
                if (std::FILE *f = std::fopen((base + "_data.bin").c_str(), "wb"))
                {
                    std::fwrite(m_activeVuData, 1, m_activeVuDataSize, f);
                    std::fclose(f);
                }
            std::fprintf(stderr, "[VU%d reserved] %s %s_code.bin and _data.bin (BEN10_VU_RESERVED_DUMP)\n", u,
                         ok ? "memory written to" : "could not write", base.c_str());
        }
    }
    m_stopRequested = true;
    m_nextEventCycle = 0u; // seen by the next cycle's step (advanceOneCycle)
}

void Core::execute(uint8_t *vuCode, uint32_t codeSize,
                             uint8_t *vuData, uint32_t dataSize,
                             GS &gs, PS2Memory *memory,
                             uint32_t startPC, uint32_t top, uint32_t itop,
                             uint32_t maxCycles)
{
    noteStart(m_unit == Unit::VU1, startPC, m_cycle, false);
    // VU0 programs are a few dozen pairs and run thousands of times a frame:
    // clearing the queues each time cost more than the programs' own maths
    // (findings/70). (VU0 has no EFU and no XGKICK.)
    if (m_quiet && m_unit == Unit::VU0)
        restartScheduler();
    else
        resetScheduler();
    m_state.pc = startPC & microAddressMask();
    m_state.ebit = false;
    m_state.haltAfterDelaySlot = false;
    m_state.stoppedByD = false;
    m_state.stoppedByT = false;
    m_state.top = top;
    m_state.itop = itop;
    m_state.branchPending = false;
    m_state.branchTarget = 0;
    m_state.branchDelay = 0;
    m_state.vf[0][0] = 0.0f;
    m_state.vf[0][1] = 0.0f;
    m_state.vf[0][2] = 0.0f;
    m_state.vf[0][3] = 1.0f;
    run(vuCode, codeSize, vuData, dataSize, gs, memory, maxCycles);
}

void Core::resume(uint8_t *vuCode, uint32_t codeSize,
                            uint8_t *vuData, uint32_t dataSize,
                            GS &gs, PS2Memory *memory,
                            uint32_t top, uint32_t itop, uint32_t maxCycles)
{
    noteStart(m_unit == Unit::VU1, m_state.pc, m_cycle, true);
    m_state.top = top;
    m_state.itop = itop;
    m_state.stoppedByD = false;
    m_state.stoppedByT = false;
    run(vuCode, codeSize, vuData, dataSize, gs, memory, maxCycles);
}

namespace
{
    Core::NativeResolver g_nativeResolver = nullptr;
    Core::NativeResolver g_nativeResolverVu0 = nullptr;
}

void Core::setNativeResolver(NativeResolver resolver)
{
    g_nativeResolver = resolver;
}

void Core::setNativeResolverVu0(NativeResolver resolver)
{
    g_nativeResolverVu0 = resolver;
}

// Asks the unit's resolver for native pair functions when its code memory
// (VU1 or VU0) may have changed since the last run: another code buffer, a new upload
// generation, or no PS2Memory to tell (the offline replay).
void Core::resolveNativeCode(uint8_t *vuCode, uint32_t codeSize, PS2Memory *memory)
{
    const bool vu1 = m_unit == Unit::VU1;
    const NativeResolver resolver = vu1 ? g_nativeResolver : g_nativeResolverVu0;
    if (resolver == nullptr)
    {
        m_nativeActive = false;
        return;
    }
    const bool tracked = memory != nullptr && vuCode == (vu1 ? memory->getVU1Code() : memory->getVU0Code());
    const uint64_t generation = tracked ? (vu1 ? memory->getVU1CodeGeneration() : memory->getVU0CodeGeneration()) : 0u;
    if (tracked && m_nativeValid && m_nativeCode == vuCode && m_nativeGeneration == generation)
        return;

    m_nativeTable.fill(nullptr);
    const uint32_t entries = std::min<uint32_t>(codeSize / 8u, static_cast<uint32_t>(m_nativeTable.size()));
    resolver(vuCode, codeSize, m_nativeTable.data(), entries);
    m_nativeActive = false;
    for (uint32_t i = 0; i < entries && !m_nativeActive; ++i)
        m_nativeActive = m_nativeTable[i] != nullptr;
    m_nativeCode = vuCode;
    m_nativeGeneration = generation;
    m_nativeValid = tracked;
}

// One pair run by the interpreter: counted for nativeCoverage(). Only this
// unit's thread writes the counters, so a load and a store (not a locked
// add) is enough; readers on other threads see whole values.
void Core::noteInterpretedPair(bool noPair) noexcept
{
    auto add = [](auto &counter)
    { counter.store(counter.load(std::memory_order_relaxed) + 1u, std::memory_order_relaxed); };
    add(noPair ? m_coverage.interpretedNoPair : m_coverage.interpretedNoTable);
    add(m_coverage.interpretedAt[(m_state.pc >> 3) & (m_coverage.interpretedAt.size() - 1u)]);
}

namespace
{
    // The VU rounds toward zero; host float math rounds to nearest, so each
    // run switches the rounding mode and puts it back. std::fesetround and
    // std::fegetround are library calls that also set the x87 unit (in
    // ucrtbase about 6% of the game thread with many VU0 calls a frame,
    // findings/61); the port's float math is SSE only (x86-64), so on x86-64
    // the run sets the SSE control register (MXCSR rounding bits 13-14,
    // 11 = toward zero) directly, and only when it is not set already.
    struct VuRoundingScope
    {
#if defined(__x86_64__) || defined(_M_X64)
        // Round toward zero; with fast VU math also FTZ (0x8000) and DAZ
        // (0x0040), which put the lean bodies' results in the PS2's range
        // without instructions for it (findings/67).
        const unsigned kRoundingBits = NativeLean::fastMath() ? 0xE040u : 0x6000u;
        unsigned saved = _mm_getcsr();
        bool changed = (saved & kRoundingBits) != kRoundingBits;
        VuRoundingScope()
        {
            if (changed)
                _mm_setcsr(saved | kRoundingBits);
        }
        ~VuRoundingScope()
        {
            if (changed)
                _mm_setcsr(saved);
        }
#else
        int saved = std::fegetround();
        bool changed = std::fesetround(FE_TOWARDZERO) == 0;
        VuRoundingScope() = default;
        ~VuRoundingScope()
        {
            if (changed && saved != -1)
                std::fesetround(saved);
        }
#endif
        VuRoundingScope(const VuRoundingScope &) = delete;
        VuRoundingScope &operator=(const VuRoundingScope &) = delete;
    };
}

void Core::run(uint8_t *vuCode, uint32_t codeSize,
                         uint8_t *vuData, uint32_t dataSize,
                         GS &gs, PS2Memory *memory, uint32_t maxCycles)
{
    m_quiet = false;
    m_activeVuData = vuData;
    m_activeVuDataSize = dataSize;
    m_activeGs = &gs;
    m_activeMemory = memory;

    const VuRoundingScope rounding;
    RunFrame frame;
    frame.vuCode = vuCode;
    frame.codeSize = codeSize;
    frame.vuData = vuData;
    frame.dataSize = dataSize;
    frame.gs = &gs;
    frame.memory = memory;
    frame.budgetEnd = m_cycle + maxCycles;
    resolveNativeCode(vuCode, codeSize, memory);
    // The registers may have been changed since the last run (the EE's VU0
    // registers, a reset): the sticky bits translated blocks rely on are
    // taken from them again.
    recomputeFlagStickyIssued();

    while (loopHead(frame) == StepResult::Continue)
    {
        // Translated code for this pair, if the resolver found any: the same
        // step with the pair decoded at build time.
        if (m_nativeActive && (m_state.pc & 7u) == 0u && (m_state.pc >> 3) < m_nativeTable.size())
        {
            if (const NativePairFn native = m_nativeTable[m_state.pc >> 3]; native != nullptr)
            {
                ++m_runNativeCalls;
                if (native(*this, frame) == StepResult::Break)
                    break;
                continue;
            }
        }
        noteInterpretedPair(m_nativeActive);
        const DecodedInstructionPair &decoded = getDecodedInstructionPairForPc(vuCode, codeSize, memory, m_state.pc);
        if (execPair(decoded, frame) == StepResult::Break)
            break;
    }

    const bool programEnded = frame.programEnded;
    m_quiet = programEnded;
    if (programEnded)
    {
        flushPipelines();
        m_state.ebit = false;
        m_state.haltAfterDelaySlot = false;
        m_pendingHaltD = false;
        m_pendingHaltT = false;
    }
    // Leave m_state's flags as the per-cycle commit would have: every flag
    // entry due by now applied (callers and the next run read them).
    materializeFlags();
    m_state.cycles = m_cycle;
    if (m_runNativeCalls != 0u)
    {
        m_coverage.nativeCalls.store(m_coverage.nativeCalls.load(std::memory_order_relaxed) + m_runNativeCalls,
                                     std::memory_order_relaxed);
        m_runNativeCalls = 0u;
    }
    if ((m_runLeanBlocks | m_runLeanRejected | m_runLeanGuard) != 0u)
    {
        const auto add = [](std::atomic<uint64_t> &counter, uint64_t &run)
        {
            counter.store(counter.load(std::memory_order_relaxed) + run, std::memory_order_relaxed);
            run = 0u;
        };
        add(m_coverage.leanBlocks, m_runLeanBlocks);
        add(m_coverage.leanRejected, m_runLeanRejected);
        add(m_coverage.leanGuard, m_runLeanGuard);
    }
}

} // namespace ben10::vu

// ---- from src/lib/vu/ps2_vu1_upper.cpp
namespace ben10::vu
{

// The upper executor as a call, for rarely run code (the translator's probes).
void Core::execUpperOutOfLine(uint32_t instr)
{
    execUpper(instr);
}

} // namespace ben10::vu

// ---- from src/lib/vu/ps2_vu1_lower.cpp
namespace ben10::vu
{

void Core::execLower(uint32_t instr, uint8_t *vuData, uint32_t dataSize, GS &gs, PS2Memory *memory, uint32_t upperInstr)
{
    execLowerInline(instr, vuData, dataSize, gs, memory, upperInstr);
}

} // namespace ben10::vu
