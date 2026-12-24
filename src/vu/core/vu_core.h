// Imported from PS2Recomp (include/runtime/ps2_vu1.h, as patched by
// patches/ps2recomp/0001-0074) by tools/vu_core_import (findings/21 s.35):
// the port's own VU model, GPL-3.0. Changed here from now on.
#ifndef BEN10_VU_CORE_H
#define BEN10_VU_CORE_H

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdint>
#include <cstring>

#include "runtime/ps2_vu1.h" // VU1State, GS, PS2Memory
namespace ben10::vu
{
struct Native;

// Forces the per-pair step (Core::execPair) inline, so that a caller
// passing a constant decoded pair (translated VU1 code) gets a copy of the
// step with every decision on the pair's fields folded away.
#if defined(_MSC_VER)
#define BEN10_VU_FORCEINLINE __forceinline
#else
#define BEN10_VU_FORCEINLINE inline __attribute__((always_inline))
#endif
// The same for the lambdas that translated code hands to execPairWith (the
// pair's upper and lower instruction): GCC kept them as separate functions
// once the instruction itself was inlined into them (findings/21 s.30).
// MSVC has no way to force a lambda inline.
#if defined(_MSC_VER) && !defined(__clang__)
#define BEN10_VU_LAMBDA_INLINE
#else
#define BEN10_VU_LAMBDA_INLINE __attribute__((always_inline))
#endif

// The 4-lane loops of the executors and the FMAC model, fully unrolled on
// GCC and Clang (-O2 keeps them as loops): with a translated word's
// constant dest mask the per-lane tests then fold away (findings/21 s.16).
// MSVC has no unroll pragma; it unrolls such loops on its own at /O2.
#if defined(__clang__)
#define BEN10_VU_UNROLL_LANES _Pragma("unroll 4")
#elif defined(__GNUC__)
#define BEN10_VU_UNROLL_LANES _Pragma("GCC unroll 4")
#else
#define BEN10_VU_UNROLL_LANES
#endif

// The FMAC result and flag model (vu/core/vu_core_fmac_inl.h), forced inline.
// Translated code compiles one opcode case per upper word (execUpperT), so
// each copy of the model is for one instruction. (Before that, MSVC inlined
// the model into all ~70 cases of every translated word before dropping the
// unused ones, and one file needed more than 30 GB: findings/21 s.6.)
#define BEN10_VU_FMAC_INLINE BEN10_VU_FORCEINLINE

// Kept out of line: the rare paths of the FMAC model (the exact model),
// compiled once instead of into every translated upper word, so the common
// path of those words stays short and needs few saved registers
// (findings/21 s.23).
#if defined(_MSC_VER)
#define BEN10_VU_NOINLINE __declspec(noinline) inline
#else
#define BEN10_VU_NOINLINE inline __attribute__((noinline))
#endif


class Core
{
public:
    enum class Unit : uint8_t
    {
        VU0,
        VU1
    };

    explicit Core(Unit unit = Unit::VU1);

    void reset();

    void execute(uint8_t *vuCode, uint32_t codeSize,
                 uint8_t *vuData, uint32_t dataSize,
                 GS &gs, PS2Memory *memory = nullptr,
                 uint32_t startPC = 0, uint32_t top = 0, uint32_t itop = 0,
                 uint32_t maxCycles = 65536);

    void resume(uint8_t *vuCode, uint32_t codeSize,
                uint8_t *vuData, uint32_t dataSize,
                GS &gs, PS2Memory *memory = nullptr,
                uint32_t top = 0, uint32_t itop = 0, uint32_t maxCycles = 65536);

    VU1State &state() { return m_state; }
    const VU1State &state() const { return m_state; }

    // Decoded-instruction types: public so that translated VU1 code
    // (Native) can hold decoded pairs as constants.
    enum Pipeline : uint8_t
    {
        PipelineNone = 0,
        PipelineFmac,
        PipelineLsu,
        PipelineFdiv,
        PipelineEfu,
        PipelineIalu,
        PipelineBranch,
        PipelineXgkick
    };

    struct VfAccess
    {
        uint8_t reg = 0;
        uint8_t lanes = 0;
    };

    struct InstructionUsage
    {
        std::array<VfAccess, 2> vfRead{};
        VfAccess vfWrite{};
        uint8_t vfReadCount = 0;
        uint16_t viRead = 0;
        uint16_t viWrite = 0;
        uint8_t accRead = 0;
        uint8_t accWrite = 0;
        uint8_t latency = 0;
        uint8_t vfLatency = 0;
        uint8_t viLatency = 0;
        Pipeline pipeline = PipelineNone;
        bool waitQ = false;
        bool waitP = false;
        bool readsClip = false;
        bool writesClip = false;
        bool delaysNextBranchRead = false;
        bool reserved = false;
    };

    struct DecodedInstructionPair
    {
        uint32_t lower = 0;
        uint32_t upper = 0;
        InstructionUsage lowerUsage{};
        InstructionUsage upperUsage{};
        bool iBit = false;
        bool eBit = false;
        bool mBit = false;
        bool dBit = false;
        bool tBit = false;
        uint8_t upperVfShadowReg = 0;
        uint8_t suppressedLowerVf = 0;
    };

    // One run() call: the arguments and the state shared by its pairs.
    struct RunFrame
    {
        uint8_t *vuCode = nullptr;
        uint32_t codeSize = 0;
        uint8_t *vuData = nullptr;
        uint32_t dataSize = 0;
        GS *gs = nullptr;
        PS2Memory *memory = nullptr;
        uint64_t budgetEnd = 0;
        bool programEnded = false;
    };
    enum class StepResult : uint8_t
    {
        Continue, // go on with the pair at m_state.pc
        Break,    // leave the run loop (budget, stop, end of program, bad PC)
        // A block body pair run with localMarks that ran, after which a stop
        // was requested (findings/21 s.36): the block leaves before the
        // next pair.
        StopAfter
    };

    // Native (translated) VU1 code. A resolver, set by the game, fills one
    // entry per instruction pair of the current VU1 code memory: a function
    // that runs exactly that pair (execPair with the pair decoded as a
    // constant) or nullptr, where the interpreter runs it. The resolver is
    // asked again whenever the code memory may have changed (a new code
    // upload generation, or a run without PS2Memory). The VU0 instance uses
    // the resolver set with setNativeResolverVu0 (VU0 code memory, its own
    // upload generation), none by default; it must only hand out functions
    // whose pair decodes the same for VU0 (some lower instructions do not
    // exist there).
    using NativePairFn = StepResult (*)(Core &vu, RunFrame &frame);
    using NativeResolver = void (*)(const uint8_t *vuCode, uint32_t codeSize,
                                    NativePairFn *table, uint32_t entries);
    static void setNativeResolver(NativeResolver resolver);
    static void setNativeResolverVu0(NativeResolver resolver);

    // How much of this unit's code ran translated (findings/21 s.27): the
    // pairs the run loop handed to the interpreter, per pair slot (PC / 8)
    // and in total, and the calls into translated code (a pair or a whole
    // block each). Counted by the thread that runs the unit and readable
    // from any other thread at any time (relaxed atomics, one writer); a
    // reader takes differences between two reads.
    struct NativeCoverage
    {
        // why a pair was interpreted: no translated code for this code
        // memory at all, or none for this pair (another program, data run
        // as code, a PC that is not a multiple of 8)
        std::atomic<uint64_t> interpretedNoTable{0};
        std::atomic<uint64_t> interpretedNoPair{0};
        std::atomic<uint64_t> nativeCalls{0};
        // Lean block bodies (findings/56): run, not entered (the state at
        // entry is one they do not model), and run but given up (a lane
        // outside the FMAC fast path, a load from a stored qword) so that
        // the exact body ran instead.
        std::atomic<uint64_t> leanBlocks{0};
        std::atomic<uint64_t> leanRejected{0};
        std::atomic<uint64_t> leanGuard{0};
        std::array<std::atomic<uint32_t>, 0x4000u / 8u> interpretedAt{};
    };
    const NativeCoverage &nativeCoverage() const { return m_coverage; }

private:
    friend struct Native;
    friend struct NativeLower;
    friend struct NativeLean;

    // One queued flag result. Compact (findings/20 s.28): the issue cycle is
    // readyCycle - kFmacLatency (every entry has that latency), the status
    // word is stored ready to apply, and what the entry writes is one byte.
    // An entry in the ring is live; there is no separate valid flag.
    static constexpr uint8_t kFlagWritesMac = 1u;
    static constexpr uint8_t kFlagWritesStatus = 2u; // current Z/S/U/O and the sticky bits they set
    static constexpr uint8_t kFlagWritesSticky = 4u; // FSSET: sticky bits 11:6 replaced
    static constexpr uint8_t kFlagWritesClip = 8u;
    static constexpr uint8_t kFlagWritesFmac = kFlagWritesMac | kFlagWritesStatus;
    struct FlagPipelineEntry
    {
        uint64_t readyCycle = 0;
        uint32_t mac = 0;
        // kFlagWritesStatus: current bits 3:0 and the sticky bits 9:6 (and
        // above) they add, applied as status = (status & 0xFF0) | this.
        // kFlagWritesSticky: the new sticky bits 11:6.
        uint32_t status = 0;
        uint32_t clip = 0;
        uint8_t writes = 0; // kFlagWrites* bits
    };

    struct ScalarPipelineEntry
    {
        uint64_t readyCycle = 0;
        float value = 0.0f;
        uint32_t statusDi = 0;
        bool valid = false;
    };

    struct PendingStore
    {
        uint64_t readyCycle = 0;
        uint32_t address = 0;
        std::array<uint32_t, 4> words{};
        uint8_t laneMask = 0;
        bool valid = false;
    };

    struct PendingVfWrite
    {
        uint64_t readyCycle = 0;
        uint64_t sequence = 0;
        std::array<float, 4> value{};
        uint8_t reg = 0;
        uint8_t laneMask = 0;
        bool valid = false;
    };

    struct PendingViWrite
    {
        uint64_t readyCycle = 0;
        uint64_t sequence = 0;
        int32_t value = 0;
        uint8_t reg = 0;
        bool valid = false;
    };

    struct PendingAccWrite
    {
        uint64_t readyCycle = 0;
        uint64_t sequence = 0;
        std::array<float, 4> value{};
        uint8_t laneMask = 0;
        bool valid = false;
    };

    struct XgkickPipeline
    {
        static constexpr uint32_t kBufferSize = 0x10000u;
        std::array<uint8_t, kBufferSize> packet{};
        uint32_t sourceAddress = 0;
        uint32_t totalBytes = 0;
        uint32_t copiedBytes = 0;
        uint32_t currentTagEnd = 0;
        uint32_t cycleCredit = 0;
        uint64_t issueCycle = 0;
        bool active = false;
        bool currentTagEop = false;
        // The whole packet was copied when the XGKICK issued, and
        // m_xgkickNextCycle is the cycle its last qword moves
        // (startXgkick, findings/68 s.4).
        bool eager = false;

        // Everything but the packet buffer back to its initial value. The
        // buffer is only read below copiedBytes, and those bytes are always
        // copied in first, so it needs no clearing: zeroing its 64 KB at
        // every program start and every XGKICK cost about a tenth of the
        // game thread on Windows (findings/21 s.8).
        void resetControl()
        {
            sourceAddress = 0;
            totalBytes = 0;
            copiedBytes = 0;
            currentTagEnd = 0;
            cycleCredit = 0;
            issueCycle = 0;
            active = false;
            currentTagEop = false;
            eager = false;
        }
    };

    static constexpr uint32_t kFmacLatency = 4u;
    static constexpr uint32_t kAccForwardLatency = 1u;
    // Flag results (MAC, status, sticky, clip) in issue order. Every entry
    // is due kFmacLatency cycles after issue, so the queue is also in
    // due-cycle order; entries stay after they are due until something reads
    // the flags (materializeFlags), and at most 8 can be not yet due.
    static constexpr uint32_t kMaxFlagEntries = 16u;
    // Upper bounds on how long one pair can wait before it issues, for the
    // translated blocks that leave out flag results (findings/20 s.28): a
    // pair waits at most for the longest result latency (every latency
    // decodeInstructionPair gives is at most kMaxPipelineLatency; the
    // longest, the EFU's EEXP, is 54 cycles) or, for an XGKICK, for the
    // previous XGKICK's transfer (one qword every two cycles, at most
    // XgkickPipeline::kBufferSize bytes).
    static constexpr uint32_t kMaxPipelineLatency = 64u;
    static constexpr uint32_t kMaxXgkickWait = 2u * (0x10000u / 16u) + 2u;
    static constexpr uint32_t kMaxPendingStores = 8u;
    static constexpr uint32_t kMaxPendingVfWrites = 16u;
    static constexpr uint32_t kMaxPendingViWrites = 8u;
    static constexpr uint32_t kMaxPendingAccWrites = 8u;
    static constexpr uint32_t kMaxDecodedPairs = 0x4000u / 8u;

    Unit m_unit;
    VU1State m_state;
    std::array<DecodedInstructionPair, kMaxDecodedPairs> m_decodedCodeCache{};
    const uint8_t *m_cachedVuCode = nullptr;
    const PS2Memory *m_cachedMemory = nullptr;
    uint32_t m_cachedCodeSize = 0;
    uint64_t m_cachedCodeGeneration = 0;
    bool m_decodedCodeCacheValid = false;
    // Which entries of m_decodedCodeCache hold a decoded pair. A code upload
    // (new generation) clears them all and pairs are decoded when first
    // used: the game uploads VU1 code several times a frame and each program
    // run touches only a part of the 2048 pairs.
    std::array<uint8_t, kMaxDecodedPairs> m_decodedPairValid{};

    std::array<FlagPipelineEntry, kMaxFlagEntries> m_flagPipeline{};
    ScalarPipelineEntry m_fdiv{};
    std::array<ScalarPipelineEntry, 2> m_efu{};
    std::array<PendingStore, kMaxPendingStores> m_storePipeline{};
    std::array<PendingVfWrite, kMaxPendingVfWrites> m_vfWritePipeline{};
    std::array<PendingViWrite, kMaxPendingViWrites> m_viWritePipeline{};
    std::array<PendingAccWrite, kMaxPendingAccWrites> m_accWritePipeline{};
    XgkickPipeline m_xgkick{};
    std::array<std::array<uint64_t, 4>, 32> m_vfReady{};
    std::array<uint64_t, 16> m_viReady{};
    std::array<uint64_t, 4> m_accReady{};
    std::array<std::array<uint64_t, 4>, 32> m_vfLatestWrite{};
    std::array<uint64_t, 16> m_viLatestWrite{};
    std::array<uint64_t, 4> m_accLatestWrite{};

    uint64_t m_cycle = 0;
    // Earliest readyCycle of any queued pipeline entry (a lower bound: it
    // may be stale-low, never too high). commitReadyPipelines returns at
    // once while m_cycle is below it, instead of scanning ~50 entries on
    // every cycle.
    uint64_t m_nextCommitCycle = 0;
    // The cycle at which PATH1 (XGKICK) next moves a qword: UINT64_MAX when
    // no transfer runs (findings/21 s.33). The cycles in between only add
    // their credit, so they make no call.
    uint64_t m_xgkickNextCycle = UINT64_MAX;
    // At most the earlier of the two (advanceOneCycle checks only this one):
    // lowered with either, recomputed after the events of a cycle.
    uint64_t m_nextEventCycle = 0;
    // One bit per slot of each pipeline array, set while the slot is valid,
    // so the commit pass visits only queued entries (in slot order, as the
    // full scan did).
    uint32_t m_flagHead = 0;  // oldest entry of m_flagPipeline (a ring)
    uint32_t m_flagCount = 0; // entries in the ring, due or not
    uint32_t m_efuValid = 0;
    uint32_t m_storeValid = 0;
    uint32_t m_vfValid = 0;
    uint32_t m_viValid = 0;
    uint32_t m_accValid = 0;
    uint64_t m_nextWriteSequence = 0;
    // The last run ended its program and flushed: nothing is queued.
    bool m_quiet = false;
    uint64_t m_efuResourceReady = 0;
    uint32_t m_workingClip = 0;
    uint32_t m_currentUpperInstruction = 0;
    int32_t m_viBranchBackupValue = 0;
    uint8_t m_viBranchBackupReg = 0;
    bool m_viBranchBackupValid = false;
    uint8_t *m_activeVuData = nullptr;
    uint32_t m_activeVuDataSize = 0;
    GS *m_activeGs = nullptr;
    PS2Memory *m_activeMemory = nullptr;
    bool m_stopRequested = false;
    // Set by a translated block around an upper instruction whose MAC and
    // status results no flag instruction reads before a later FMAC result
    // replaces them (Native::blockPair* with kElide, findings/20
    // s.28): fmacFlagsFast then queues no flag entry when the only sticky
    // bits the result could add (Z and S) are already in m_flagStickyIssued.
    bool m_flagElide = false;
    // The sticky Z/S/U/O bits (as bits 3:0) set once every flag entry queued
    // so far is applied: the status register's, plus each queued status
    // write's, from the last FSSET on. Kept by appendFmacFlagEntry and
    // queueFsset, and recomputed when a run starts (the state may have been
    // changed in between).
    uint32_t m_flagStickyIssued = 0;
    bool m_pendingHaltD = false;
    bool m_pendingHaltT = false;

    void run(uint8_t *vuCode, uint32_t codeSize,
             uint8_t *vuData, uint32_t dataSize,
             GS &gs, PS2Memory *memory, uint32_t maxCycles);
    // The head of each run-loop iteration (budget and stop checks, pipeline
    // commit, PC bounds), then one pair. Defined below the class.
    StepResult loopHead(RunFrame &frame);
    StepResult execPair(const DecodedInstructionPair &decoded, RunFrame &frame);
    // execPair with the upper instruction run by `upper(*this)`: translated
    // code passes a function specialised for the pair's upper word, shared by
    // every pair with that word (fewer copies of the upper executor to build).
    // immediateWrites: the pair's VF and ACC results are written at once
    // instead of through the delayed-write queues (translated code; see
    // writeVfNow).
    // timing: how the pair's hazard check and write marking are done.
    // DynamicTiming (the interpreter) walks the decoded usage at run time;
    // ConstTiming<D> (translated code) has the pair as a constant and
    // unrolls both at compile time to one max per register lane read and one
    // store per lane written (findings/21 s.15). Same results.
    // inBudget: the caller knows the pair issues before the run's cycle
    // budget ends (a translated block body entered through
    // Native::blockCanEnterWithin), so the budget checks are left
    // out.
    // localMarks: a translated block body pair whose ready cycles the block
    // keeps itself (findings/21 s.31): the in-place VF/ACC/VI writes record
    // neither their ready cycle nor the pending mark here; the block writes
    // both for its last writes when it leaves (Native::blockPairLocal*).
    // resetBranchBackup = false: see the reset of m_viBranchBackupValid.
    // recordBranchBackup = false: a block body pair whose next pair is
    // another body pair (no branch reads the backup before the next
    // reset; findings/21 s.34).
    template <class UpperExec, class LowerExec, class Timing>
    StepResult execPairWith(const DecodedInstructionPair &decoded, RunFrame &frame, UpperExec upper, LowerExec lower,
                            Timing timing, bool immediateWrites = false, bool blockBody = false, bool inBudget = false,
                            bool mayWriteZeroRegs = true, bool localMarks = false, bool resetBranchBackup = true,
                            bool recordBranchBackup = true);
    struct DynamicTiming
    {
        const DecodedInstructionPair &decoded;
        BEN10_VU_FORCEINLINE uint64_t ready(const Core &vu) const { return vu.calculatePairReadyCycle(decoded); }
        BEN10_VU_FORCEINLINE void mark(Core &vu) const { vu.markPairWrites(decoded); }
    };
    template <const DecodedInstructionPair &D>
    struct ConstTiming
    {
        BEN10_VU_FORCEINLINE uint64_t ready(const Core &vu) const { return vu.template calculatePairReadyCycleConst<D>(); }
        BEN10_VU_FORCEINLINE void mark(Core &vu) const { vu.template markPairWritesConst<D>(); }
    };
    // ConstTiming for a pair inside a translated block (findings/21 s.24):
    // only the read lanes given here are checked. The translator leaves out
    // a lane whose latest write is by an earlier pair of the same block at
    // least that write's latency in pairs back: pairs issue at least one
    // cycle apart, so that write is due by the time this pair issues and the
    // check could not stall. (kU0/kU1: upper VF reads 0/1, kL0/kL1: lower VF
    // reads 0/1, kVi: VI registers, kAcc: ACC lanes; each a subset of what
    // the pair reads.)
    template <const DecodedInstructionPair &D, uint8_t kU0, uint8_t kU1, uint8_t kL0, uint8_t kL1, uint16_t kVi, uint8_t kAcc>
    struct MaskedTiming
    {
        BEN10_VU_FORCEINLINE uint64_t ready(const Core &vu) const
        {
            return vu.template calculatePairReadyCycleMasked<D, kU0, kU1, kL0, kL1, kVi, kAcc>();
        }
        BEN10_VU_FORCEINLINE void mark(Core &vu) const { vu.template markPairWritesConst<D>(); }
    };
    // VF / ACC results written at issue (translated code). Exact because
    // every instruction that reads a VF or ACC lane waits (the hazard check)
    // until the lane's latest write is due, so no read can tell when the
    // value landed; the write still becomes the lane's latest (an older
    // queued write to it is dropped at commit, as for a newer queued one),
    // and m_immediatePendingUntil keeps "pipelines pending" true until the
    // write would have committed, so the end-of-program flush takes the
    // same number of cycles.
    void writeVfNow(uint8_t reg, uint8_t laneMask, const float value[4], uint32_t latency);
    void writeAccNow(uint8_t laneMask, const float value[4], uint32_t latency);
    void noteVfWriteNow(uint8_t reg, uint8_t laneMask, uint32_t latency);
    void noteAccWriteNow(uint8_t laneMask, uint32_t latency);
    uint64_t m_immediatePendingUntil = 0;
    void resolveNativeCode(uint8_t *vuCode, uint32_t codeSize, PS2Memory *memory);
    std::array<NativePairFn, 0x4000u / 8u> m_nativeTable{};
    const uint8_t *m_nativeCode = nullptr;
    uint64_t m_nativeGeneration = 0;
    bool m_nativeValid = false;
    bool m_nativeActive = false;
    NativeCoverage m_coverage;
    // Calls into translated code in the current run, added to
    // m_coverage.nativeCalls when the run ends (one atomic store per run).
    uint64_t m_runNativeCalls = 0;
    // The same for the lean block counters (NativeCoverage::lean*).
    uint64_t m_runLeanBlocks = 0;
    uint64_t m_runLeanRejected = 0;
    uint64_t m_runLeanGuard = 0;
    void noteInterpretedPair(bool noPair) noexcept;

    InstructionUsage decodeUpperUsage(uint32_t upper) const;
    InstructionUsage decodeLowerUsage(uint32_t lower) const;
    static void addVfRead(InstructionUsage &usage, uint8_t reg, uint8_t lanes);
    static void addVfWrite(InstructionUsage &usage, uint8_t reg, uint8_t lanes);
    static uint8_t vfReadLanes(const InstructionUsage &usage, uint8_t reg);
    DecodedInstructionPair decodeInstructionPair(const uint8_t *vuCode, uint32_t pc) const;
    // Returns a reference into the decoded-code cache, or to m_uncachedDecoded
    // for a pair the cache does not hold; valid until the next call.
    const DecodedInstructionPair &getDecodedInstructionPairForPc(const uint8_t *vuCode, uint32_t codeSize, PS2Memory *memory, uint32_t pc);
    DecodedInstructionPair m_uncachedDecoded{};
    void rebuildDecodedCodeCache(const uint8_t *vuCode, uint32_t codeSize, const PS2Memory *memory, uint64_t generation);

    void execUpper(uint32_t instr); // inline, vu/core/vu_core_upper_inl.h
    // execUpper as a call (ps2_vu1_upper.cpp), for code that runs it rarely:
    // the translator's probes. Forced inline there, MSVC compiled the whole
    // upper executor into the translator twice and needed over 6 GB.
    void execUpperOutOfLine(uint32_t instr);
    // The upper executor for any word (kConst false) or for the word kInstr
    // known at build time (vu/core/vu_core_upper_inl.h).
    // kKnownNormal (translated code, findings/21 s.32): operands the
    // translator found already normalised (an FMAC result of the same
    // block in every lane the instruction writes), read without
    // normalising them again: bit 0 FS, bit 1 FT (the broadcast lane for
    // the broadcast forms), bit 2 ACC. Bits 3 and 4 (findings/21 s.34):
    // whether the instruction's flag entry may be left out (m_flagElide,
    // known at build time: bit 3 yes, bit 4 no; neither: read the member).
    template <bool kConst, uint32_t kInstr, uint8_t kKnownNormal = 0u>
    void execUpperT(uint32_t instr);
    void execLower(uint32_t instr, uint8_t *vuData, uint32_t dataSize, GS &gs, PS2Memory *memory, uint32_t upperInstr);
    // The same, inline (vu/core/vu_core_lower_inl.h, not included here).
    void execLowerInline(uint32_t instr, uint8_t *vuData, uint32_t dataSize, GS &gs, PS2Memory *memory, uint32_t upperInstr);
    // The lower executor for any word (kConst false) or for the word kInstr
    // known at build time (vu/core/vu_core_lower_inl.h).
    template <bool kConst, uint32_t kInstr>
    void execLowerT(uint32_t instr, uint8_t *vuData, uint32_t dataSize, GS &gs, PS2Memory *memory, uint32_t upperInstr);

    void applyDest(float *dst, const float *result, uint8_t dest);
    void applyDestAcc(const float *result, uint8_t dest);
    // elideMode (findings/21 s.34): -1 reads m_flagElide, 0 and 1 give it
    // (translated code that knows it at build time).
    // zeroSum (findings/52 s.4): the word is a plain sum or difference
    // (ADD/SUB and their forms, no product), so a zero result is exact.
    bool fmacFlagsFast(const float *result, uint8_t dest, bool productSum, bool operands,
                       const float *productLeft, const float *productRight, int elideMode = -1,
                       bool zeroSum = false);
    // opLeft/opRight: the product operands (normalised) of a product or
    // product-sum instruction, as its executor already has them (nullptr:
    // read from the registers, fmacProductOperands4; findings/21 s.32).
    // word: the upper instruction (the executor's own, a constant in
    // translated code; findings/21 s.38), not read back from
    // m_currentUpperInstruction.
    void applyFmacDest(float *dst, float *result, uint8_t dest, const float *opLeft, const float *opRight, int elideMode,
                       uint32_t word);
    void applyFmacDestAcc(float *result, uint8_t dest, const float *opLeft, const float *opRight, int elideMode,
                          uint32_t word);
    // productLeft/productRight: the product operands of a product-sum
    // instruction, read once by applyFmacDest (nullptr: read here).
    void normalizeFmacResult(float *result, uint8_t dest, uint8_t laneFlags[4],
                             const float *productLeft = nullptr, const float *productRight = nullptr);
    bool calculateFmacExactResult(uint32_t component, long double &result) const;
    uint8_t normalizeFmacExactResult(float &value, long double exactResult) const;
    uint32_t calculateFmacProductSticky(uint8_t dest, const float *productLeft = nullptr,
                                        const float *productRight = nullptr) const;
    void fmacProductOperands(uint32_t component, float &left, float &right) const;
    // The same for all four lanes at once (every lane filled; only the
    // written lanes are used).
    void fmacProductOperands4(float *left, float *right) const;
    // normalizeFmacResult + calculateFmacProductSticky + updateFmacFlags,
    // out of line, for when fmacFlagsFast does not apply.
    void applyFmacSlow(float *result, uint8_t dest, bool productSum, const float *left, const float *right);
    void updateFmacFlags(const uint8_t laneFlags[4], uint8_t dest, uint32_t extraSticky);
    void queueFsset(uint16_t immediate);
    void queueClip(uint32_t clip);
    // A new flag entry at the end of the queue, reset, issued now and due in
    // kFmacLatency cycles; nullptr (after reporting errorCode) if the ring
    // is still full after applying what is due.
    FlagPipelineEntry *appendFlagEntry(uint32_t errorCode, bool upper);
    // appendFlagEntry for an FMAC result (MAC, status and sticky written),
    // with each field written once (findings/21 s.25). status: the Z/S/U/O
    // bits (3:0); extraSticky: sticky bits set beyond them (the products').
    void appendFmacFlagEntry(uint32_t mac, uint32_t status, uint32_t extraSticky);
    // Applies to m_state.mac/status/clip, in issue order, every flag entry
    // due by now (what the per-cycle commit used to do), and drops them.
    void materializeFlags();
    // m_flagStickyIssued from the status register and the queued entries.
    void recomputeFlagStickyIssued() noexcept;
    // Whether a flag entry is still not due, and the first such due cycle.
    bool flagEntryPending() const noexcept;
    // An entry in the EFU, store or register queues (the m_*Valid masks
    // follow the entries' valid flags).
    bool queuesPending() const noexcept
    {
        return (m_efuValid | m_storeValid | m_vfValid | m_viValid | m_accValid) != 0u;
    }
    uint64_t firstPendingFlagCycle() const noexcept;
    void queueFcset(uint32_t clip);
    void queueQ(float value, uint32_t latency, uint32_t statusDi);
    void queueP(float value, uint32_t latency);
    void queueStore(uint32_t address, const uint32_t words[4], uint8_t laneMask);
    // A store from translated code (kConst) is written at once: every store
    // is due one cycle after issue, and that cycle's commit runs at the end
    // of the same pair's step, before PATH1 reads VU memory, with nothing in
    // between that reads memory. The interpreter keeps queueing it.
    template <bool kConst>
    void storeOrQueue(uint32_t address, const uint32_t words[4], uint8_t laneMask);
    void queueVfWrite(uint8_t reg, uint8_t laneMask, const float value[4], uint32_t latency);
    void queueViWrite(uint8_t reg, int32_t value, uint32_t latency);
    void queueAccWrite(uint8_t laneMask, const float value[4], uint32_t latency);
    void startXgkick(uint32_t qwordAddress);

    void resetScheduler();
    // The same for a unit whose last program was flushed (m_quiet), without
    // clearing the queues (execute).
    void restartScheduler();
    void commitReadyPipelines();
    void notePipelineReady(uint64_t readyCycle) noexcept
    {
        if (readyCycle < m_nextCommitCycle)
        {
            m_nextCommitCycle = readyCycle;
            if (readyCycle < m_nextEventCycle)
                m_nextEventCycle = readyCycle;
        }
    }
    uint64_t earliestPendingReadyCycle() const noexcept;
    // Returns whether a stop is requested (seen in the event branch only:
    // reportReservedInstruction makes the next cycle an event, and the event
    // cycle stays 0 while the stop is pending; findings/21 s.36).
    bool advanceOneCycle();
    void advanceTo(uint64_t targetCycle);
    void flushPipelines();
    void progressXgkick();
    // PATH1's step at m_xgkickNextCycle (advanceOneCycle). Every cycle adds
    // one credit and two credits move a qword: the first qword moves one
    // cycle after the XGKICK issues (it starts with one credit), the next
    // ones two cycles apart (none left after a qword). The cycles in between
    // only added their credit, which this step adds for them before its own
    // (findings/21 s.33; progressXgkick was called on every cycle before).
    void xgkickEvent();
    void finishXgkick();
    // The rest of an XGKICK in one go, when nothing else is pending (the
    // program has ended, flushPipelines): the same packet, the same final
    // cycle as one xgkickEvent per qword. False (nothing changed) when it
    // would hit a case the step by step code reports (findings/66 s.2).
    bool drainXgkickAtOnce();
    // Copies the rest of the packet from VU memory as it is now, whole tags
    // at a time: m_xgkick as the steps would leave it after the last qword.
    // qwords: how many were left. False when the step by step code would
    // report a bad packet (some of it may have been copied; the counters
    // are not changed).
    bool takeRestOfPacket(uint64_t &qwords);
    // A store to the qword at `address`, already in VU memory, made at
    // `cycle`: PATH1 reads it if that qword has not moved yet, so a packet
    // copied at its XGKICK gets it too.
    BEN10_VU_FORCEINLINE void storeForPath1(uint32_t address, uint64_t cycle)
    {
        if (m_xgkick.eager) [[unlikely]]
            updateEagerPacket(address, cycle);
    }
    void updateEagerPacket(uint32_t address, uint64_t cycle);
    // Where the packet data of the GIFtag at `tag` ends.
    uint32_t tagEndAt(uint32_t tag) const;
    uint64_t calculatePairReadyCycle(const DecodedInstructionPair &decoded) const;
    void markPairWrites(const DecodedInstructionPair &decoded);
    // The same two for a pair known at compile time, unrolled.
    template <const DecodedInstructionPair &D>
    uint64_t calculatePairReadyCycleConst() const;
    template <const DecodedInstructionPair &D, uint8_t kU0, uint8_t kU1, uint8_t kL0, uint8_t kL1, uint16_t kVi, uint8_t kAcc>
    uint64_t calculatePairReadyCycleMasked() const;
    template <const DecodedInstructionPair &D>
    void markPairWritesConst();
    // Lane bit b (x = bit 3 ... w = bit 0) is component 3 - b.
    template <uint8_t Reg, uint8_t Lanes>
    BEN10_VU_FORCEINLINE void maxVfReady(uint64_t &ready) const
    {
        if constexpr ((Lanes & 0x8u) != 0u) ready = std::max(ready, m_vfReady[Reg][0]);
        if constexpr ((Lanes & 0x4u) != 0u) ready = std::max(ready, m_vfReady[Reg][1]);
        if constexpr ((Lanes & 0x2u) != 0u) ready = std::max(ready, m_vfReady[Reg][2]);
        if constexpr ((Lanes & 0x1u) != 0u) ready = std::max(ready, m_vfReady[Reg][3]);
    }
    template <uint8_t Lanes>
    BEN10_VU_FORCEINLINE void maxAccReady(uint64_t &ready) const
    {
        if constexpr ((Lanes & 0x8u) != 0u) ready = std::max(ready, m_accReady[0]);
        if constexpr ((Lanes & 0x4u) != 0u) ready = std::max(ready, m_accReady[1]);
        if constexpr ((Lanes & 0x2u) != 0u) ready = std::max(ready, m_accReady[2]);
        if constexpr ((Lanes & 0x1u) != 0u) ready = std::max(ready, m_accReady[3]);
    }
    template <uint16_t Mask>
    BEN10_VU_FORCEINLINE void maxViReady(uint64_t &ready) const
    {
        if constexpr (Mask != 0u)
        {
            ready = std::max(ready, m_viReady[std::countr_zero(Mask)]);
            maxViReady<static_cast<uint16_t>(Mask & (Mask - 1u))>(ready);
        }
    }
    template <uint8_t Reg, uint8_t Lanes, uint32_t Latency>
    BEN10_VU_FORCEINLINE void markVfReady()
    {
        if constexpr ((Lanes & 0x8u) != 0u) m_vfReady[Reg][0] = m_cycle + Latency;
        if constexpr ((Lanes & 0x4u) != 0u) m_vfReady[Reg][1] = m_cycle + Latency;
        if constexpr ((Lanes & 0x2u) != 0u) m_vfReady[Reg][2] = m_cycle + Latency;
        if constexpr ((Lanes & 0x1u) != 0u) m_vfReady[Reg][3] = m_cycle + Latency;
    }
    template <uint16_t Mask, uint32_t Latency>
    BEN10_VU_FORCEINLINE void markViReady()
    {
        if constexpr (Mask != 0u)
        {
            m_viReady[std::countr_zero(Mask)] = m_cycle + Latency;
            markViReady<static_cast<uint16_t>(Mask & (Mask - 1u)), Latency>();
        }
    }
    bool pipelinesPending() const;

    // Inline: called for every operand of every FMAC instruction.
    float normalizeOperand(float value) const
    {
        uint32_t bits = 0;
        std::memcpy(&bits, &value, sizeof(bits));
        // Common case first: an exponent of 1..254 leaves the value as it
        // is. (bits >> 23) is the sign bit above the 8 exponent bits; adding
        // 1 makes its low 8 bits 0 or 1 only for exponent 255 or 0, so the
        // test is nonzero exactly for 1..254 (findings/21 s.17).
        if ((((bits >> 23) + 1u) & 0xFEu) != 0u) [[likely]]
            return value;
        const uint32_t exponent = (bits >> 23) & 0xFFu;
        if (exponent == 0u)
        {
            bits &= 0x80000000u;
        }
        else if (exponent == 0xFFu)
        {
            bits = (bits & 0x80000000u) | 0x7F7FFFFFu;
        }
        std::memcpy(&value, &bits, sizeof(value));
        return value;
    }
    float normalizeResult(float value, uint32_t &laneFlags) const;
    uint32_t microAddressMask() const
    {
        return m_unit == Unit::VU1 ? 0x3FFFu : 0x0FFFu;
    }
    int32_t readBranchVi(uint8_t reg) const;
    void recordViWriteForBranch(uint8_t reg, int32_t oldValue);
    void reportReservedInstruction(bool upper, uint32_t instruction);
    float broadcast(const float *vf, uint8_t bc);
};

// ---------------------------------------------------------------------------
// The run loop's body, shared by the interpreter (decoded pairs from the
// cache) and by translated VU1 code (decoded pairs as constants). Moved here
// unchanged from Core::run.
// ---------------------------------------------------------------------------
// Hazard check and write bookkeeping of one pair: inline, so that with a
// constant decoded pair the loops over its registers fold to a few loads.
// Moved unchanged from src/lib/vu/ps2_vu1_core.cpp.
BEN10_VU_FORCEINLINE uint64_t Core::calculatePairReadyCycle(const DecodedInstructionPair &decoded) const
{
    uint64_t ready = m_cycle;
    const InstructionUsage *usages[2] = {
        &decoded.upperUsage,
        &decoded.lowerUsage};
    for (const InstructionUsage *usage : usages)
    {
        if (!usage)
            continue;
        // Lane bit b (x = bit 3 ... w = bit 0) is component 3 - b; only the
        // lanes read are visited (max does not depend on the order).
        for (uint32_t index = 0; index < usage->vfReadCount; ++index)
        {
            const VfAccess &access = usage->vfRead[index];
            for (uint32_t lanes = access.lanes & 0xFu; lanes != 0u; lanes &= lanes - 1u)
                ready = std::max(ready, m_vfReady[access.reg][3u - static_cast<uint32_t>(std::countr_zero(lanes))]);
        }
        // Only the set bits (VI1-VI15): VI0 is never a hazard.
        for (uint32_t mask = usage->viRead & 0xFFFEu; mask != 0u; mask &= mask - 1u)
            ready = std::max(ready, m_viReady[static_cast<uint32_t>(std::countr_zero(mask))]);
        for (uint32_t lanes = usage->accRead & 0xFu; lanes != 0u; lanes &= lanes - 1u)
            ready = std::max(ready, m_accReady[3u - static_cast<uint32_t>(std::countr_zero(lanes))]);
    }

    if (decoded.lowerUsage.pipeline == PipelineFdiv && m_fdiv.valid)
        ready = std::max(ready, m_fdiv.readyCycle);
    if (decoded.lowerUsage.pipeline == PipelineEfu)
        ready = std::max(ready, m_efuResourceReady);
    if (decoded.lowerUsage.waitQ && m_fdiv.valid)
        ready = std::max(ready, m_fdiv.readyCycle);
    if (decoded.lowerUsage.waitP)
    {
        for (const ScalarPipelineEntry &entry : m_efu)
            if (entry.valid)
                ready = std::max(ready, entry.readyCycle);
    }
    if (decoded.lowerUsage.pipeline == PipelineXgkick && m_xgkick.active)
        ready = std::max(ready, m_cycle + 1u);
    return ready;
}

BEN10_VU_FORCEINLINE void Core::markPairWrites(const DecodedInstructionPair &decoded)
{
    const VfAccess lowerWrite = decoded.lowerUsage.vfWrite;
    if (lowerWrite.reg != 0u &&
        decoded.suppressedLowerVf != lowerWrite.reg)
    {
        const uint32_t latency = decoded.lowerUsage.vfLatency != 0u
                                     ? decoded.lowerUsage.vfLatency
                                     : decoded.lowerUsage.latency;
        for (uint32_t component = 0; component < 4u; ++component)
        {
            if ((lowerWrite.lanes & static_cast<uint8_t>(1u << (3u - component))) != 0u)
                m_vfReady[lowerWrite.reg][component] = m_cycle + latency;
        }
    }

    const VfAccess upperWrite = decoded.upperUsage.vfWrite;
    if (upperWrite.reg != 0u)
    {
        const uint32_t latency = decoded.upperUsage.vfLatency != 0u
                                     ? decoded.upperUsage.vfLatency
                                     : decoded.upperUsage.latency;
        for (uint32_t component = 0; component < 4u; ++component)
        {
            if ((upperWrite.lanes & static_cast<uint8_t>(1u << (3u - component))) != 0u)
                m_vfReady[upperWrite.reg][component] = m_cycle + latency;
        }
    }

    for (uint32_t mask = decoded.lowerUsage.viWrite & 0xFFFEu; mask != 0u; mask &= mask - 1u)
        m_viReady[static_cast<uint32_t>(std::countr_zero(mask))] =
            m_cycle + (decoded.lowerUsage.viLatency != 0u ? decoded.lowerUsage.viLatency : decoded.lowerUsage.latency);
    for (uint32_t component = 0; component < 4u; ++component)
    {
        if ((decoded.upperUsage.accWrite & static_cast<uint8_t>(1u << (3u - component))) != 0u)
            m_accReady[component] = m_cycle + kAccForwardLatency;
    }
}

BEN10_VU_FORCEINLINE Core::StepResult Core::loopHead(RunFrame &f)
{
    if (!(m_cycle < f.budgetEnd && !m_stopRequested))
        return StepResult::Break;
    if (m_cycle >= m_nextCommitCycle) // its own early exit, checked here
        commitReadyPipelines();
    if (m_state.pc + 8u > f.codeSize)
        return StepResult::Break;
    return StepResult::Continue;
}

// calculatePairReadyCycle and markPairWrites for a pair known at compile
// time: the same checks and stores, unrolled (no walk over the usage).
template <const Core::DecodedInstructionPair &D>
BEN10_VU_FORCEINLINE uint64_t Core::calculatePairReadyCycleConst() const
{
    uint64_t ready = m_cycle;
    if constexpr (D.upperUsage.vfReadCount > 0u)
        maxVfReady<D.upperUsage.vfRead[0].reg, static_cast<uint8_t>(D.upperUsage.vfRead[0].lanes & 0xFu)>(ready);
    if constexpr (D.upperUsage.vfReadCount > 1u)
        maxVfReady<D.upperUsage.vfRead[1].reg, static_cast<uint8_t>(D.upperUsage.vfRead[1].lanes & 0xFu)>(ready);
    maxViReady<static_cast<uint16_t>(D.upperUsage.viRead & 0xFFFEu)>(ready);
    maxAccReady<static_cast<uint8_t>(D.upperUsage.accRead & 0xFu)>(ready);
    if constexpr (D.lowerUsage.vfReadCount > 0u)
        maxVfReady<D.lowerUsage.vfRead[0].reg, static_cast<uint8_t>(D.lowerUsage.vfRead[0].lanes & 0xFu)>(ready);
    if constexpr (D.lowerUsage.vfReadCount > 1u)
        maxVfReady<D.lowerUsage.vfRead[1].reg, static_cast<uint8_t>(D.lowerUsage.vfRead[1].lanes & 0xFu)>(ready);
    maxViReady<static_cast<uint16_t>(D.lowerUsage.viRead & 0xFFFEu)>(ready);
    maxAccReady<static_cast<uint8_t>(D.lowerUsage.accRead & 0xFu)>(ready);

    if constexpr (D.lowerUsage.pipeline == PipelineFdiv)
        if (m_fdiv.valid)
            ready = std::max(ready, m_fdiv.readyCycle);
    if constexpr (D.lowerUsage.pipeline == PipelineEfu)
        ready = std::max(ready, m_efuResourceReady);
    if constexpr (D.lowerUsage.waitQ)
        if (m_fdiv.valid)
            ready = std::max(ready, m_fdiv.readyCycle);
    if constexpr (D.lowerUsage.waitP)
    {
        for (const ScalarPipelineEntry &entry : m_efu)
            if (entry.valid)
                ready = std::max(ready, entry.readyCycle);
    }
    if constexpr (D.lowerUsage.pipeline == PipelineXgkick)
        if (m_xgkick.active)
            ready = std::max(ready, m_cycle + 1u);
    return ready;
}

// calculatePairReadyCycleConst with only the given read lanes (MaskedTiming).
template <const Core::DecodedInstructionPair &D, uint8_t kU0, uint8_t kU1, uint8_t kL0, uint8_t kL1, uint16_t kVi, uint8_t kAcc>
BEN10_VU_FORCEINLINE uint64_t Core::calculatePairReadyCycleMasked() const
{
    static_assert((kU0 & ~D.upperUsage.vfRead[0].lanes & 0xFu) == 0u && (kU1 & ~D.upperUsage.vfRead[1].lanes & 0xFu) == 0u &&
                      (kL0 & ~D.lowerUsage.vfRead[0].lanes & 0xFu) == 0u && (kL1 & ~D.lowerUsage.vfRead[1].lanes & 0xFu) == 0u &&
                      (kVi & ~(D.upperUsage.viRead | D.lowerUsage.viRead)) == 0u &&
                      (kAcc & ~(D.upperUsage.accRead | D.lowerUsage.accRead) & 0xFu) == 0u,
                  "MaskedTiming may only drop read lanes");
    uint64_t ready = m_cycle;
    if constexpr (D.upperUsage.vfReadCount > 0u)
        maxVfReady<D.upperUsage.vfRead[0].reg, kU0>(ready);
    if constexpr (D.upperUsage.vfReadCount > 1u)
        maxVfReady<D.upperUsage.vfRead[1].reg, kU1>(ready);
    if constexpr (D.lowerUsage.vfReadCount > 0u)
        maxVfReady<D.lowerUsage.vfRead[0].reg, kL0>(ready);
    if constexpr (D.lowerUsage.vfReadCount > 1u)
        maxVfReady<D.lowerUsage.vfRead[1].reg, kL1>(ready);
    maxViReady<static_cast<uint16_t>(kVi & 0xFFFEu)>(ready);
    maxAccReady<kAcc>(ready);

    if constexpr (D.lowerUsage.pipeline == PipelineFdiv)
        if (m_fdiv.valid)
            ready = std::max(ready, m_fdiv.readyCycle);
    if constexpr (D.lowerUsage.pipeline == PipelineEfu)
        ready = std::max(ready, m_efuResourceReady);
    if constexpr (D.lowerUsage.waitQ)
        if (m_fdiv.valid)
            ready = std::max(ready, m_fdiv.readyCycle);
    if constexpr (D.lowerUsage.waitP)
    {
        for (const ScalarPipelineEntry &entry : m_efu)
            if (entry.valid)
                ready = std::max(ready, entry.readyCycle);
    }
    if constexpr (D.lowerUsage.pipeline == PipelineXgkick)
        if (m_xgkick.active)
            ready = std::max(ready, m_cycle + 1u);
    return ready;
}

template <const Core::DecodedInstructionPair &D>
BEN10_VU_FORCEINLINE void Core::markPairWritesConst()
{
    constexpr VfAccess lowerWrite = D.lowerUsage.vfWrite;
    if constexpr (lowerWrite.reg != 0u && D.suppressedLowerVf != lowerWrite.reg)
        markVfReady<lowerWrite.reg, static_cast<uint8_t>(lowerWrite.lanes & 0xFu),
                    D.lowerUsage.vfLatency != 0u ? D.lowerUsage.vfLatency : D.lowerUsage.latency>();
    constexpr VfAccess upperWrite = D.upperUsage.vfWrite;
    if constexpr (upperWrite.reg != 0u)
        markVfReady<upperWrite.reg, static_cast<uint8_t>(upperWrite.lanes & 0xFu),
                    D.upperUsage.vfLatency != 0u ? D.upperUsage.vfLatency : D.upperUsage.latency>();
    markViReady<static_cast<uint16_t>(D.lowerUsage.viWrite & 0xFFFEu),
                D.lowerUsage.viLatency != 0u ? D.lowerUsage.viLatency : D.lowerUsage.latency>();
    constexpr uint8_t accWrite = D.upperUsage.accWrite;
    if constexpr ((accWrite & 0x8u) != 0u) m_accReady[0] = m_cycle + kAccForwardLatency;
    if constexpr ((accWrite & 0x4u) != 0u) m_accReady[1] = m_cycle + kAccForwardLatency;
    if constexpr ((accWrite & 0x2u) != 0u) m_accReady[2] = m_cycle + kAccForwardLatency;
    if constexpr ((accWrite & 0x1u) != 0u) m_accReady[3] = m_cycle + kAccForwardLatency;
}

BEN10_VU_FORCEINLINE Core::StepResult Core::execPair(const DecodedInstructionPair &decoded, RunFrame &f)
{
    const uint32_t upperWord = decoded.upper;
    const uint32_t lowerWord = decoded.lower;
    return execPairWith(
        decoded, f, [upperWord](Core &vu)
        { vu.execUpper(upperWord); },
        [lowerWord, upperWord](Core &vu, RunFrame &frame)
        { vu.execLower(lowerWord, frame.vuData, frame.dataSize, *frame.gs, frame.memory, upperWord); },
        DynamicTiming{decoded});
}

BEN10_VU_FORCEINLINE void Core::writeVfNow(uint8_t reg, uint8_t laneMask, const float value[4], uint32_t latency)
{
    if (reg == 0u || laneMask == 0u)
        return;
    // The write's sequence only matters if an older VF write may still be
    // queued (an interpreted pair earlier in this run): with none queued,
    // every later queued write is newer anyway (findings/21 s.18).
    const bool olderQueued = m_vfValid != 0u;
    const uint64_t sequence = olderQueued ? ++m_nextWriteSequence : 0u;
    BEN10_VU_UNROLL_LANES
    for (uint32_t component = 0; component < 4u; ++component)
    {
        if ((laneMask & static_cast<uint8_t>(1u << (3u - component))) != 0u)
        {
            m_state.vf[reg][component] = value[component];
            if (olderQueued)
                m_vfLatestWrite[reg][component] = sequence;
        }
    }
    if (m_cycle + latency > m_immediatePendingUntil)
        m_immediatePendingUntil = m_cycle + latency;
}

BEN10_VU_FORCEINLINE void Core::writeAccNow(uint8_t laneMask, const float value[4], uint32_t latency)
{
    if (laneMask == 0u)
        return;
    const bool olderQueued = m_accValid != 0u; // as in writeVfNow
    const uint64_t sequence = olderQueued ? ++m_nextWriteSequence : 0u;
    BEN10_VU_UNROLL_LANES
    for (uint32_t component = 0; component < 4u; ++component)
    {
        if ((laneMask & static_cast<uint8_t>(1u << (3u - component))) != 0u)
        {
            m_state.acc[component] = value[component];
            if (olderQueued)
                m_accLatestWrite[component] = sequence;
        }
    }
    if (m_cycle + latency > m_immediatePendingUntil)
        m_immediatePendingUntil = m_cycle + latency;
}

// writeVfNow / writeAccNow for a value already written in place: only the
// write sequence (when an older write may be queued) and the pending mark.
BEN10_VU_FORCEINLINE void Core::noteVfWriteNow(uint8_t reg, uint8_t laneMask, uint32_t latency)
{
    if (reg == 0u || laneMask == 0u)
        return;
    if (m_vfValid != 0u)
    {
        const uint64_t sequence = ++m_nextWriteSequence;
        BEN10_VU_UNROLL_LANES
        for (uint32_t component = 0; component < 4u; ++component)
            if ((laneMask & static_cast<uint8_t>(1u << (3u - component))) != 0u)
                m_vfLatestWrite[reg][component] = sequence;
    }
    if (m_cycle + latency > m_immediatePendingUntil)
        m_immediatePendingUntil = m_cycle + latency;
}

BEN10_VU_FORCEINLINE void Core::noteAccWriteNow(uint8_t laneMask, uint32_t latency)
{
    if (laneMask == 0u)
        return;
    if (m_accValid != 0u)
    {
        const uint64_t sequence = ++m_nextWriteSequence;
        BEN10_VU_UNROLL_LANES
        for (uint32_t component = 0; component < 4u; ++component)
            if ((laneMask & static_cast<uint8_t>(1u << (3u - component))) != 0u)
                m_accLatestWrite[component] = sequence;
    }
    if (m_cycle + latency > m_immediatePendingUntil)
        m_immediatePendingUntil = m_cycle + latency;
}

// Inline (was out of line): what a branch reads from a VI register (the old
// value if the previous pair wrote it).
inline int32_t Core::readBranchVi(uint8_t reg) const
{
    if (reg == 0u)
        return 0;
    if (m_viBranchBackupValid && m_viBranchBackupReg == reg)
        return m_viBranchBackupValue;
    return m_state.vi[reg];
}

// Inline (was out of line): the VI write a following branch reads before it.
inline void Core::recordViWriteForBranch(uint8_t reg, int32_t oldValue)
{
    if (reg == 0u)
        return;
    m_viBranchBackupValue = oldValue;
    m_viBranchBackupReg = reg;
    m_viBranchBackupValid = true;
}

template <class UpperExec, class LowerExec, class Timing>
BEN10_VU_FORCEINLINE Core::StepResult Core::execPairWith(const DecodedInstructionPair &decoded, RunFrame &f, UpperExec upper, LowerExec lower,
                                                                           Timing timing, bool immediateWrites, bool blockBody, bool inBudget,
                                                                           bool mayWriteZeroRegs, bool localMarks, bool resetBranchBackup,
                                                                           bool recordBranchBackup)
{
    if (decoded.upperUsage.reserved || decoded.lowerUsage.reserved)
    {
        reportReservedInstruction(decoded.upperUsage.reserved, decoded.upperUsage.reserved ? decoded.upper : decoded.lower);
        return StepResult::Break;
    }

    uint64_t readyCycle = timing.ready(*this);
    if (inBudget)
    {
        // Every wait ends before the budget does (blockCanEnterWithin).
        while (readyCycle > m_cycle)
        {
            advanceTo(readyCycle);
            readyCycle = timing.ready(*this);
        }
    }
    else
    {
        while (readyCycle > m_cycle)
        {
            if (readyCycle >= f.budgetEnd)
            {
                advanceTo(f.budgetEnd);
                break;
            }
            advanceTo(readyCycle);
            readyCycle = timing.ready(*this);
        }
        if (m_cycle >= f.budgetEnd)
            return StepResult::Break;
    }

    // The lowest VI register (1-15) the lower instruction writes, if any.
    uint8_t writtenVi = 0u;
    int32_t oldVi = 0;
    if (const uint32_t viWrites = decoded.lowerUsage.viWrite & 0xFFFEu; viWrites != 0u)
    {
        writtenVi = static_cast<uint8_t>(std::countr_zero(viWrites));
        oldVi = m_state.vi[writtenVi];
    }

    const VfAccess upperWrite = decoded.upperUsage.vfWrite;
    const VfAccess lowerWrite = decoded.lowerUsage.vfWrite;
    const bool hasUpperWrite = upperWrite.reg != 0u;
    const bool hasLowerWrite = lowerWrite.reg != 0u && decoded.suppressedLowerVf != lowerWrite.reg;
    const bool hasDistinctLowerWrite = hasLowerWrite && (!hasUpperWrite || lowerWrite.reg != upperWrite.reg);
    // With immediate writes (translated code), a write the executors already
    // made in place needs no save and restore: the executors write only the
    // instruction's dest lanes, so restoring the old value and writing the
    // new lanes again changes nothing. Not when the lower instruction also
    // writes the upper's register (that write is dropped by the restore).
    // Then only the bookkeeping of writeVfNow/writeAccNow is left
    // (findings/21 s.23).
    const bool upperInPlace = immediateWrites && hasUpperWrite && lowerWrite.reg != upperWrite.reg;
    const bool lowerInPlace = immediateWrites && hasDistinctLowerWrite;
    const bool accInPlace = immediateWrites;
    float oldUpperVf[4]{};
    float newUpperVf[4]{};
    float oldLowerVf[4]{};
    float newLowerVf[4]{};
    float oldAcc[4]{};
    float newAcc[4]{};
    if (hasUpperWrite && !upperInPlace)
        std::memcpy(oldUpperVf, m_state.vf[upperWrite.reg], sizeof(oldUpperVf));
    if (hasDistinctLowerWrite && !lowerInPlace)
        std::memcpy(oldLowerVf, m_state.vf[lowerWrite.reg], sizeof(oldLowerVf));
    if (decoded.upperUsage.accWrite != 0u && !accInPlace)
        std::memcpy(oldAcc, m_state.acc, sizeof(oldAcc));

    if (decoded.iBit)
    {
        upper(*this);
        float immediate = 0.0f;
        std::memcpy(&immediate, &decoded.lower, sizeof(immediate));
        m_state.i = normalizeOperand(immediate);
    }
    else if (decoded.upperVfShadowReg != 0u)
    {
        float oldVf[4]{};
        float upperVf[4]{};
        std::memcpy(oldVf,
                    m_state.vf[decoded.upperVfShadowReg],
                    sizeof(oldVf));
        upper(*this);
        std::memcpy(upperVf,
                    m_state.vf[decoded.upperVfShadowReg],
                    sizeof(upperVf));
        std::memcpy(m_state.vf[decoded.upperVfShadowReg],
                    oldVf,
                    sizeof(oldVf));
        lower(*this, f);
        std::memcpy(m_state.vf[decoded.upperVfShadowReg],
                    upperVf,
                    sizeof(upperVf));
    }
    else
    {
        upper(*this);
        lower(*this, f);
    }

    // resetBranchBackup = false: a block body pair after one that recorded
    // no VI write for a branch, so the backup is not valid already (only
    // branches read it; findings/21 s.31).
    if (resetBranchBackup)
        m_viBranchBackupValid = false;

    if (hasUpperWrite && upperInPlace)
    {
        if (!localMarks)
            noteVfWriteNow(upperWrite.reg, upperWrite.lanes,
                       decoded.upperUsage.vfLatency != 0u ? decoded.upperUsage.vfLatency : decoded.upperUsage.latency);
    }
    else if (hasUpperWrite)
    {
        std::memcpy(newUpperVf, m_state.vf[upperWrite.reg], sizeof(newUpperVf));
        std::memcpy(m_state.vf[upperWrite.reg], oldUpperVf, sizeof(oldUpperVf));
        const uint32_t latency =
            decoded.upperUsage.vfLatency != 0u
                ? decoded.upperUsage.vfLatency
                : decoded.upperUsage.latency;
        if (immediateWrites)
            writeVfNow(upperWrite.reg, upperWrite.lanes, newUpperVf, latency);
        else
            queueVfWrite(upperWrite.reg, upperWrite.lanes, newUpperVf, latency);
    }
    if (lowerInPlace)
    {
        if (!localMarks)
            noteVfWriteNow(lowerWrite.reg, lowerWrite.lanes,
                       decoded.lowerUsage.vfLatency != 0u ? decoded.lowerUsage.vfLatency : decoded.lowerUsage.latency);
    }
    else if (hasDistinctLowerWrite)
    {
        std::memcpy(newLowerVf, m_state.vf[lowerWrite.reg], sizeof(newLowerVf));
        std::memcpy(m_state.vf[lowerWrite.reg], oldLowerVf, sizeof(oldLowerVf));
        const uint32_t latency = decoded.lowerUsage.vfLatency != 0u
                                     ? decoded.lowerUsage.vfLatency
                                     : decoded.lowerUsage.latency;
        if (immediateWrites)
            writeVfNow(lowerWrite.reg, lowerWrite.lanes, newLowerVf, latency);
        else
            queueVfWrite(lowerWrite.reg, lowerWrite.lanes, newLowerVf, latency);
    }
    if (decoded.upperUsage.accWrite != 0u && accInPlace)
    {
        if (!localMarks)
            noteAccWriteNow(decoded.upperUsage.accWrite, kAccForwardLatency);
    }
    else if (decoded.upperUsage.accWrite != 0u)
    {
        std::memcpy(newAcc, m_state.acc, sizeof(newAcc));
        std::memcpy(m_state.acc, oldAcc, sizeof(oldAcc));
        // ACC is forwarded to the next upper instruction. Its arithmetic
        // flags still use the normal four-cycle FMAC timeline.
        if (immediateWrites)
            writeAccNow(decoded.upperUsage.accWrite, newAcc, kAccForwardLatency);
        else
            queueAccWrite(decoded.upperUsage.accWrite, newAcc,
                          kAccForwardLatency);
    }
    if (writtenVi != 0u)
    {
        const int32_t newVi = m_state.vi[writtenVi];
        const uint32_t latency =
            decoded.lowerUsage.viLatency != 0u
                ? decoded.lowerUsage.viLatency
                : decoded.lowerUsage.latency;
        if (immediateWrites)
        {
            // Written now, as the commit would (16-bit), and made the
            // register's latest write so an older queued one (ILW, 4 cycles)
            // is dropped. Latency 1: due next cycle, i.e. committed at the end
            // of this step anyway. Longer (ILW/ILWR, 4): exact for the same
            // reason as the immediate VF writes (writeVfNow): every
            // instruction that reads a VI register waits in the hazard check
            // until the latest write is due, and a newer write still replaces
            // it; m_immediatePendingUntil keeps the pipelines pending until
            // the write would have committed (findings/21 s.25).
            m_state.vi[writtenVi] = static_cast<int16_t>(newVi);
            // An older VI write (ILW) may be queued (not in a block body
            // with localMarks: entered with none queued, and its pairs
            // queue none).
            if (!localMarks && m_viValid != 0u)
                m_viLatestWrite[writtenVi] = ++m_nextWriteSequence;
            if (!localMarks && latency > 1u && m_cycle + latency > m_immediatePendingUntil)
                m_immediatePendingUntil = m_cycle + latency;
        }
        else
        {
            m_state.vi[writtenVi] = oldVi;
            queueViWrite(writtenVi, newVi, latency);
        }
    }

    timing.mark(*this);
    if (recordBranchBackup && writtenVi != 0u && decoded.lowerUsage.delaysNextBranchRead)
        recordViWriteForBranch(writtenVi, oldVi);

    // VF0 and VI0 are constant: whatever an instruction wrote there is
    // undone. mayWriteZeroRegs = false: the translator found that this
    // pair's instructions never write them (upperLowerMayWriteZeroRegs).
    if (mayWriteZeroRegs)
    {
        m_state.vf[0][0] = 0.0f;
        m_state.vf[0][1] = 0.0f;
        m_state.vf[0][2] = 0.0f;
        m_state.vf[0][3] = 1.0f;
        m_state.vi[0] = 0;
    }

    // A pair in the body of a translated block (Native::blockPair):
    // no branch, delay slot, E, D or T bit can be pending or start here (the
    // translator ends blocks before such pairs and the block checks the
    // state on entry), so what follows reduces to the cycle advance; the
    // block sets the PC itself (findings/21 s.24).
    if (blockBody)
    {
        if (advanceOneCycle() && localMarks) [[unlikely]]
            return StepResult::StopAfter;
        return StepResult::Continue;
    }

    uint32_t nextPc = m_state.pc + 8u;
    if (nextPc >= f.codeSize)
        nextPc = 0u;
    m_state.pc = nextPc;

    if (m_state.branchPending)
    {
        if (m_state.branchDelay == 0u)
        {
            m_state.pc = m_state.branchTarget & microAddressMask();
            m_state.branchPending = false;
        }
        else
        {
            --m_state.branchDelay;
        }
    }

    const bool dHalt = decoded.dBit && m_state.dBitEnabled;
    const bool tHalt = decoded.tBit && m_state.tBitEnabled;
    const bool haltBit = dHalt || tHalt;
    const bool haltBranch = haltBit && decoded.lowerUsage.pipeline == PipelineBranch;

    if (m_state.haltAfterDelaySlot)
    {
        m_state.stoppedByD = m_pendingHaltD;
        m_state.stoppedByT = m_pendingHaltT;
        f.programEnded = true;
    }
    else if (m_state.ebit)
        f.programEnded = true;
    else if (haltBit && !haltBranch)
    {
        m_state.stoppedByD = dHalt;
        m_state.stoppedByT = tHalt;
        f.programEnded = true;
    }
    else if (decoded.eBit)
        m_state.ebit = true;
    else if (haltBranch)
    {
        m_state.haltAfterDelaySlot = true;
        m_pendingHaltD = dHalt;
        m_pendingHaltT = tHalt;
    }

    advanceOneCycle();
    return f.programEnded ? StepResult::Break : StepResult::Continue;
}

BEN10_VU_FORCEINLINE Core::FlagPipelineEntry *Core::appendFlagEntry(uint32_t errorCode, bool upper)
{
    if (m_flagCount == kMaxFlagEntries) [[unlikely]]
        materializeFlags();
    if (m_flagCount == kMaxFlagEntries)
    {
        reportReservedInstruction(upper, errorCode);
        return nullptr;
    }
    FlagPipelineEntry &entry = m_flagPipeline[(m_flagHead + m_flagCount) & (kMaxFlagEntries - 1u)];
    ++m_flagCount;
    entry = {};
    entry.readyCycle = m_cycle + kFmacLatency;
    return &entry;
}

BEN10_VU_FORCEINLINE void Core::appendFmacFlagEntry(uint32_t mac, uint32_t status, uint32_t extraSticky)
{
    static_assert((kMaxFlagEntries & (kMaxFlagEntries - 1u)) == 0u, "the flag ring size is a power of two");
    // The status word as materializeFlags applies it: the current Z/S/U/O
    // bits, and the same bits plus the products' ones as sticky bits.
    const uint32_t current = status & 0xFu;
    const uint32_t applied = current | ((current | extraSticky) << 6);
    m_flagStickyIssued |= (current | extraSticky) & 0xFu;
    if (m_flagCount == kMaxFlagEntries) [[unlikely]]
    {
        // As appendFlagEntry: apply what is due, and report a full ring.
        FlagPipelineEntry *entry = appendFlagEntry(0xFFFFFFFFu, true);
        if (!entry)
            return;
        entry->mac = mac;
        entry->status = applied;
        entry->writes = kFlagWritesFmac;
        return;
    }
    FlagPipelineEntry &entry = m_flagPipeline[(m_flagHead + m_flagCount) & (kMaxFlagEntries - 1u)];
    ++m_flagCount;
    entry.readyCycle = m_cycle + kFmacLatency;
    entry.mac = mac;
    entry.status = applied;
    entry.writes = kFlagWritesFmac;
}

template <bool kConst>
BEN10_VU_FORCEINLINE void Core::storeOrQueue(uint32_t address, const uint32_t words[4], uint8_t laneMask)
{
    if constexpr (!kConst)
    {
        queueStore(address, words, laneMask);
    }
    else if (m_activeVuData && address + 16u <= m_activeVuDataSize)
    {
        // As commitReadyPipelines writes a store.
        uint32_t current[4]{};
        std::memcpy(current, m_activeVuData + address, sizeof(current));
        for (uint32_t component = 0; component < 4u; ++component)
        {
            if ((laneMask & static_cast<uint8_t>(1u << (3u - component))) != 0u)
                current[component] = words[component];
        }
        std::memcpy(m_activeVuData + address, current, sizeof(current));
        storeForPath1(address, m_cycle);
    }
}

// One VU cycle: inline, with the two common "nothing to do" cases checked
// here (the calls cost more than the checks: findings/21 s.15).
BEN10_VU_FORCEINLINE bool Core::advanceOneCycle()
{
    ++m_cycle;
    // m_state.cycles is set from m_cycle when run() returns and in
    // flushPipelines; nothing reads it during a run (findings/20 s.29).
    // LSU commits become visible at the cycle boundary before PATH1 consumes
    // its next qword from VU memory.
    if (m_cycle >= m_nextEventCycle) [[unlikely]]
    {
        if (m_cycle >= m_nextCommitCycle)
            commitReadyPipelines();
        if (m_cycle >= m_xgkickNextCycle)
            xgkickEvent();
        m_nextEventCycle = m_stopRequested ? 0u : std::min(m_nextCommitCycle, m_xgkickNextCycle);
        return m_stopRequested;
    }
    return false;
}

// The flag instructions call this on every read, mostly with nothing due
// yet or one or two entries due (a clip test per vertex), so the first check
// is the quick "nothing due" exit, and the registers are loaded and stored
// once per call, not once per entry (findings/20 s.28).
inline void Core::materializeFlags()
{
    uint32_t count = m_flagCount;
    uint32_t head = m_flagHead;
    if (count == 0u || m_flagPipeline[head].readyCycle > m_cycle)
        return;
    uint32_t mac = m_state.mac;
    uint32_t status = m_state.status;
    uint32_t clip = m_state.clip;
    do
    {
        const FlagPipelineEntry &entry = m_flagPipeline[head];
        if (entry.readyCycle > m_cycle)
            break;
        const uint8_t writes = entry.writes;
        if (writes == kFlagWritesFmac) [[likely]]
        {
            mac = entry.mac;
            status = (status & 0xFF0u) | entry.status;
        }
        else
        {
            // In the order the fields were applied one by one before.
            if ((writes & kFlagWritesMac) != 0u)
                mac = entry.mac;
            if ((writes & kFlagWritesStatus) != 0u)
                status = (status & 0xFF0u) | entry.status;
            if ((writes & kFlagWritesSticky) != 0u)
                status = (status & 0x03Fu) | (entry.status & 0xFC0u);
            if ((writes & kFlagWritesClip) != 0u)
                clip = entry.clip;
        }
        head = (head + 1u) & (kMaxFlagEntries - 1u);
        --count;
    } while (count != 0u);
    m_state.mac = mac;
    m_state.status = status;
    m_state.clip = clip;
    m_flagHead = head;
    m_flagCount = count;
}

inline void Core::recomputeFlagStickyIssued() noexcept
{
    uint32_t sticky = (m_state.status >> 6) & 0xFu;
    for (uint32_t i = 0; i < m_flagCount; ++i)
    {
        const FlagPipelineEntry &entry = m_flagPipeline[(m_flagHead + i) & (kMaxFlagEntries - 1u)];
        if ((entry.writes & kFlagWritesStatus) != 0u)
            sticky |= (entry.status >> 6) & 0xFu;
        if ((entry.writes & kFlagWritesSticky) != 0u)
            sticky = (entry.status >> 6) & 0xFu;
    }
    m_flagStickyIssued = sticky;
}

inline bool Core::flagEntryPending() const noexcept
{
    return m_flagCount != 0u &&
           m_flagPipeline[(m_flagHead + m_flagCount - 1u) & (kMaxFlagEntries - 1u)].readyCycle > m_cycle;
}

inline uint64_t Core::firstPendingFlagCycle() const noexcept
{
    for (uint32_t i = 0; i < m_flagCount; ++i)
    {
        const FlagPipelineEntry &entry = m_flagPipeline[(m_flagHead + i) & (kMaxFlagEntries - 1u)];
        if (entry.readyCycle > m_cycle)
            return entry.readyCycle;
    }
    return UINT64_MAX;
}


} // namespace ben10::vu

#include "vu/core/vu_core_fmac_inl.h"
#include "vu/core/vu_core_upper_inl.h"

namespace ben10::vu
{

// What translated VU1 code may use of the interpreter (a friend shim): the
// per-pair step and, for the translator, the decoder.
struct Native
{
    using Frame = Core::RunFrame;
    using Result = Core::StepResult;
    using Pair = Core::DecodedInstructionPair;

    static BEN10_VU_FORCEINLINE Result execPair(Core &vu, const Pair &pair, Frame &frame)
    {
        return vu.execPair(pair, frame);
    }
    // The pair's step with its upper instruction run by Upper (a function
    // that runs one upper word, built once per distinct word).
    template <void (*Upper)(Core &), const Pair &P>
    static BEN10_VU_FORCEINLINE Result execPairUpper(Core &vu, const Pair &pair, Frame &frame)
    {
        const uint32_t lowerWord = pair.lower;
        const uint32_t upperWord = pair.upper;
        return vu.execPairWith(
            pair, frame, [](Core &v) BEN10_VU_LAMBDA_INLINE
            { Upper(v); },
            [lowerWord, upperWord](Core &v, Frame &fr) BEN10_VU_LAMBDA_INLINE
            { v.execLower(lowerWord, fr.vuData, fr.dataSize, *fr.gs, fr.memory, upperWord); },
            Core::ConstTiming<P>{}, true);
    }
    // The same with the lower instruction run by Lower (a function that runs
    // one lower word, built once per distinct word).
    using LowerFn = void (*)(Core &, uint8_t *, uint32_t, GS &, PS2Memory *, uint32_t);
    template <void (*Upper)(Core &), LowerFn Lower, const Pair &P>
    static BEN10_VU_FORCEINLINE Result execPairUpperLower(Core &vu, const Pair &pair, Frame &frame)
    {
        const uint32_t upperWord = pair.upper;
        return vu.execPairWith(
            pair, frame, [](Core &v) BEN10_VU_LAMBDA_INLINE
            { Upper(v); },
            [upperWord](Core &v, Frame &fr) BEN10_VU_LAMBDA_INLINE
            { Lower(v, fr.vuData, fr.dataSize, *fr.gs, fr.memory, upperWord); },
            Core::ConstTiming<P>{}, true);
    }
    template <void (*Upper)(Core &), bool kElide>
    static BEN10_VU_FORCEINLINE void runUpper(Core &vu)
    {
        if constexpr (kElide)
        {
            vu.m_flagElide = true;
            Upper(vu);
            vu.m_flagElide = false;
        }
        else
            Upper(vu);
    }
    // ---- Translated blocks (findings/21 s.24) ---------------------------
    // A block function runs a straight-line run of pairs: the body pairs
    // here, one after another without going back to the run loop, then the
    // last pair (a branch and its delay slot, an E/D/T pair, or simply the
    // last pair) through its ordinary per-pair function.
    // A block may start only where the run loop would run its first pair
    // with no branch, delay slot or end pending.
    // The run loop's checks before a pair (budget, stop, a due commit, the
    // end of code memory).
    static BEN10_VU_FORCEINLINE Result loopHead(Core &vu, Frame &frame)
    {
        return vu.loopHead(frame);
    }
    static BEN10_VU_FORCEINLINE bool blockCanEnter(const Core &vu)
    {
        return !vu.m_state.branchPending && !vu.m_state.ebit && !vu.m_state.haltAfterDelaySlot;
    }
    // Every translated block starts through this: also only if its body
    // cannot run out of the run's cycle budget, so the body pairs need no
    // budget check (findings/20 s.29) and a block that leaves out flag
    // results (kElide pairs, s.28) never stops halfway, between an
    // instruction whose flag result was left out and the later one whose
    // result replaces it. kMaxCycles is the translator's bound on the cycles
    // the body takes: a pair issues one cycle after the previous one or when
    // a result it waits for is due, so the body ends within its pair count,
    // plus the longest wait for something issued before the block
    // (kMaxPipelineLatency, or kMaxXgkickWait with an XGKICK), plus the sum
    // of the body's own latencies (an XGKICK counting kMaxXgkickWait).
    template <uint64_t kMaxCycles>
    static BEN10_VU_FORCEINLINE bool blockCanEnterWithin(const Core &vu, const Frame &frame)
    {
        return blockCanEnter(vu) && vu.m_cycle + kMaxCycles < frame.budgetEnd;
    }
    static constexpr uint32_t kMaxPipelineLatency = Core::kMaxPipelineLatency;
    static constexpr uint32_t kMaxXgkickWait = Core::kMaxXgkickWait;
    // For the translator: whether running the pair's upper word and lower
    // word (none with the I bit) can change VF0 or VI0, found by running
    // them twice from a reset state with VF0 and VI0 set to other values
    // (findings/20 s.33). The executors write a register given by the
    // word's fields whatever the operands (an address is wrapped into VU
    // memory), so one word either always writes VF0/VI0 or never does.
    static bool upperLowerMayWriteZeroRegs(Core &vu, GS &gs, uint8_t *data, uint32_t dataSize,
                                           uint32_t lower, uint32_t upper)
    {
        static constexpr float kMarks[2] = {-1234.5f, 0.375f};
        static constexpr int32_t kViMarks[2] = {0x1357, -0x2468};
        for (int pass = 0; pass < 2; ++pass)
        {
            vu.reset();
            for (uint32_t lane = 0; lane < 4u; ++lane)
                vu.m_state.vf[0][lane] = kMarks[pass] + static_cast<float>(lane);
            vu.m_state.vi[0] = kViMarks[pass];
            vu.execUpperOutOfLine(upper);
            if ((upper & 0x80000000u) == 0u)
                vu.execLower(lower, data, dataSize, gs, nullptr, upper);
            for (uint32_t lane = 0; lane < 4u; ++lane)
                if (vu.m_state.vf[0][lane] != kMarks[pass] + static_cast<float>(lane))
                    return true;
            if (vu.m_state.vi[0] != kViMarks[pass])
                return true;
        }
        return false;
    }
    // For the translator: whether the upper word queues an FMAC flag entry
    // (MAC and status) when it runs. It does so for every operand value
    // (the fast and the per-lane flag code both queue one, unless DEST is
    // empty), so one run with all registers zero tells.
    static bool upperQueuesFmacFlags(Core &vu, uint32_t word)
    {
        vu.reset();
        vu.execUpperOutOfLine(word);
        for (uint32_t i = 0; i < vu.m_flagCount; ++i)
            if ((vu.m_flagPipeline[(vu.m_flagHead + i) & (Core::kMaxFlagEntries - 1u)].writes &
                 Core::kFlagWritesMac) != 0u)
                return true;
        return false;
    }
    // Sets the PC the run loop would hold before the pair at `pc` (wrapping
    // at the end of code memory as the per-pair step does).
    static BEN10_VU_FORCEINLINE void blockSetPc(Core &vu, const Frame &frame, uint32_t pc)
    {
        vu.m_state.pc = pc >= frame.codeSize ? 0u : pc;
    }
    // Whether the next pair the run loop would take is at pc (a block that
    // loops back to its own start runs again without leaving; findings/21
    // s.37).
    static BEN10_VU_FORCEINLINE bool atPc(const Core &vu, uint32_t pc) { return vu.m_state.pc == pc; }
    // One body pair at kPc, as the run loop followed by the per-pair step
    // would run it, without what cannot happen inside a block:
    // - the run loop's commit check: the previous pair's cycle advance has
    //   just committed everything due by this cycle;
    // - the budget checks, the run loop's and the step's: the block was
    //   entered through blockCanEnterWithin;
    // - its end-of-code-memory check: kPc is inside code memory;
    // - the PC update: only branches (never in a body) read the PC, so it is
    //   set only when the block leaves early.
    // The stop request is still checked (a full flag ring can set it). The
    // first pair skips that too (the run loop has just checked it). The
    // hazard check reads only the lanes the translator could not settle at
    // build time (MaskedTiming). Returns false when the run loop would stop
    // (Break), with the PC at kPc.
    // kElide: the upper instruction's MAC and status results are never read
    // (the translator checked, findings/20 s.28): m_flagElide is set while it
    // runs.
    template <void (*Upper)(Core &), const Pair &P, uint32_t kPc, bool kFirst,
              uint8_t kU0, uint8_t kU1, uint8_t kL0, uint8_t kL1, uint16_t kVi, uint8_t kAcc, bool kElide = false,
              bool kZeroWrite = true>
    static BEN10_VU_FORCEINLINE bool blockPairUpper(Core &vu, Frame &frame)
    {
        if constexpr (!kFirst)
        {
            if (vu.m_stopRequested) [[unlikely]]
            {
                vu.m_state.pc = kPc;
                return false;
            }
        }
        const uint32_t lowerWord = P.lower;
        const uint32_t upperWord = P.upper;
        if (vu.execPairWith(
                P, frame, [](Core &v) BEN10_VU_LAMBDA_INLINE
                { runUpper<Upper, kElide>(v); },
                [lowerWord, upperWord](Core &v, Frame &fr) BEN10_VU_LAMBDA_INLINE
                { v.execLower(lowerWord, fr.vuData, fr.dataSize, *fr.gs, fr.memory, upperWord); },
                Core::MaskedTiming<P, kU0, kU1, kL0, kL1, kVi, kAcc>{}, true, true, true, kZeroWrite) == Result::Continue) [[likely]]
            return true;
        vu.m_state.pc = kPc;
        return false;
    }
    template <void (*Upper)(Core &), LowerFn Lower, const Pair &P, uint32_t kPc, bool kFirst,
              uint8_t kU0, uint8_t kU1, uint8_t kL0, uint8_t kL1, uint16_t kVi, uint8_t kAcc, bool kElide = false,
              bool kZeroWrite = true>
    static BEN10_VU_FORCEINLINE bool blockPairUpperLower(Core &vu, Frame &frame)
    {
        if constexpr (!kFirst)
        {
            if (vu.m_stopRequested) [[unlikely]]
            {
                vu.m_state.pc = kPc;
                return false;
            }
        }
        const uint32_t upperWord = P.upper;
        if (vu.execPairWith(
                P, frame, [](Core &v) BEN10_VU_LAMBDA_INLINE
                { runUpper<Upper, kElide>(v); },
                [upperWord](Core &v, Frame &fr) BEN10_VU_LAMBDA_INLINE
                { Lower(v, fr.vuData, fr.dataSize, *fr.gs, fr.memory, upperWord); },
                Core::MaskedTiming<P, kU0, kU1, kL0, kL1, kVi, kAcc>{}, true, true, true, kZeroWrite) == Result::Continue) [[likely]]
            return true;
        vu.m_state.pc = kPc;
        return false;
    }

    // What blockPairLocal* return (findings/21 s.36): the pair ran; the pair
    // did not run (PC at it); the pair ran and a stop is requested (PC at the
    // next pair).
    static constexpr uint8_t kPairGo = 0u;
    static constexpr uint8_t kPairBreak = 1u;
    static constexpr uint8_t kPairStopAfter = 2u;
    // ---- Block bodies with their ready cycles in locals (findings/21 s.31)
    // A block entered with no delayed VF/VI/ACC write queued (by interpreted
    // pairs) runs its body pairs with localMarks: instead of recording each
    // write's ready cycle in m_vfReady/m_viReady/m_accReady and the pending
    // mark (m_immediatePendingUntil) pair by pair, the generated code keeps
    // each body pair's issue cycle in a local array, waits on an earlier
    // body pair's write through it (`extra`: the latest such ready cycle),
    // and writes the last ready cycle of each register lane, and the
    // pending mark, when the body ends (or leaves early: applyMarkRows).
    // Reads of lanes no earlier body pair wrote still look at m_*Ready
    // (the masks). Nothing else reads those fields during a body.
    static BEN10_VU_FORCEINLINE bool noQueuedWrites(const Core &vu)
    {
        return (vu.m_vfValid | vu.m_viValid | vu.m_accValid) == 0u;
    }
    template <const Pair &D, uint8_t kU0, uint8_t kU1, uint8_t kL0, uint8_t kL1, uint16_t kVi, uint8_t kAcc>
    struct LocalTiming
    {
        uint64_t extra;
        BEN10_VU_FORCEINLINE uint64_t ready(const Core &vu) const
        {
            return std::max(extra, vu.template calculatePairReadyCycleMasked<D, kU0, kU1, kL0, kL1, kVi, kAcc>());
        }
        BEN10_VU_FORCEINLINE void mark(Core &) const {}
    };
    template <void (*Upper)(Core &), LowerFn Lower, const Pair &P, uint32_t kPc, bool kFirst,
              uint8_t kU0, uint8_t kU1, uint8_t kL0, uint8_t kL1, uint16_t kVi, uint8_t kAcc, bool kElide = false,
              bool kZeroWrite = true, bool kResetBranch = true, bool kRecordBranch = true>
    static BEN10_VU_FORCEINLINE uint8_t blockPairLocalUpperLower(Core &vu, Frame &frame, uint64_t extra)
    {
        const uint32_t upperWord = P.upper;
        if (const Result r = vu.execPairWith(
                P, frame, [](Core &v) BEN10_VU_LAMBDA_INLINE
                { runUpper<Upper, kElide>(v); },
                [upperWord](Core &v, Frame &fr) BEN10_VU_LAMBDA_INLINE
                { Lower(v, fr.vuData, fr.dataSize, *fr.gs, fr.memory, upperWord); },
                LocalTiming<P, kU0, kU1, kL0, kL1, kVi, kAcc>{extra}, true, true, true, kZeroWrite, true, kResetBranch,
                kRecordBranch);
            r == Result::Continue) [[likely]]
            return kPairGo;
        else if (r == Result::StopAfter)
        {
            vu.m_state.pc = kPc + 8u;
            return kPairStopAfter;
        }
        vu.m_state.pc = kPc;
        return kPairBreak;
    }
    template <void (*Upper)(Core &), const Pair &P, uint32_t kPc, bool kFirst,
              uint8_t kU0, uint8_t kU1, uint8_t kL0, uint8_t kL1, uint16_t kVi, uint8_t kAcc, bool kElide = false,
              bool kZeroWrite = true, bool kResetBranch = true, bool kRecordBranch = true>
    static BEN10_VU_FORCEINLINE uint8_t blockPairLocalUpper(Core &vu, Frame &frame, uint64_t extra)
    {
        const uint32_t lowerWord = P.lower;
        const uint32_t upperWord = P.upper;
        if (const Result r = vu.execPairWith(
                P, frame, [](Core &v) BEN10_VU_LAMBDA_INLINE
                { runUpper<Upper, kElide>(v); },
                [lowerWord, upperWord](Core &v, Frame &fr) BEN10_VU_LAMBDA_INLINE
                { v.execLower(lowerWord, fr.vuData, fr.dataSize, *fr.gs, fr.memory, upperWord); },
                LocalTiming<P, kU0, kU1, kL0, kL1, kVi, kAcc>{extra}, true, true, true, kZeroWrite, true, kResetBranch,
                kRecordBranch);
            r == Result::Continue) [[likely]]
            return kPairGo;
        else if (r == Result::StopAfter)
        {
            vu.m_state.pc = kPc + 8u;
            return kPairStopAfter;
        }
        vu.m_state.pc = kPc;
        return kPairBreak;
    }
    // The issue cycle of the pair that just ran (the step advanced one cycle).
    static BEN10_VU_FORCEINLINE uint64_t lastIssueCycle(const Core &vu) { return vu.m_cycle - 1u; }
    // What the body's writes leave in m_*Ready and m_immediatePendingUntil.
    template <uint8_t Reg, uint8_t Lanes>
    static BEN10_VU_FORCEINLINE void setVfReady(Core &vu, uint64_t ready)
    {
        if constexpr ((Lanes & 0x8u) != 0u) vu.m_vfReady[Reg][0] = ready;
        if constexpr ((Lanes & 0x4u) != 0u) vu.m_vfReady[Reg][1] = ready;
        if constexpr ((Lanes & 0x2u) != 0u) vu.m_vfReady[Reg][2] = ready;
        if constexpr ((Lanes & 0x1u) != 0u) vu.m_vfReady[Reg][3] = ready;
    }
    template <uint8_t Reg>
    static BEN10_VU_FORCEINLINE void setViReady(Core &vu, uint64_t ready) { vu.m_viReady[Reg] = ready; }
    template <uint8_t Lanes>
    static BEN10_VU_FORCEINLINE void setAccReady(Core &vu, uint64_t ready)
    {
        if constexpr ((Lanes & 0x8u) != 0u) vu.m_accReady[0] = ready;
        if constexpr ((Lanes & 0x4u) != 0u) vu.m_accReady[1] = ready;
        if constexpr ((Lanes & 0x2u) != 0u) vu.m_accReady[2] = ready;
        if constexpr ((Lanes & 0x1u) != 0u) vu.m_accReady[3] = ready;
    }
    static BEN10_VU_FORCEINLINE void notePending(Core &vu, uint64_t until)
    {
        if (until > vu.m_immediatePendingUntil)
            vu.m_immediatePendingUntil = until;
    }
    // One write of a body pair, in the order markPairWritesConst and the
    // pending marks of execPairWith take them (for a body left early).
    struct MarkRow
    {
        uint8_t pair;    // body pair index
        uint8_t kind;    // 0 VF, 1 VI, 2 ACC
        uint8_t reg;     // VF or VI register
        uint8_t lanes;   // VF/ACC lanes (x = 0x8); unused for VI
        uint8_t latency; // ready cycle = issue + latency
        uint8_t pending; // 1: also raises the pending mark to issue + latency
    };
    // The rows of the pairs before `pairs` (those that ran), in order.
    static void applyMarkRows(Core &vu, const MarkRow *rows, size_t count, const uint64_t *issue, size_t pairs)
    {
        for (size_t r = 0; r < count; ++r)
        {
            const MarkRow &row = rows[r];
            if (row.pair >= pairs)
                break;
            const uint64_t ready = issue[row.pair] + row.latency;
            if (row.kind == 0u)
            {
                for (uint32_t c = 0; c < 4u; ++c)
                    if ((row.lanes & (0x8u >> c)) != 0u)
                        vu.m_vfReady[row.reg][c] = ready;
            }
            else if (row.kind == 1u)
                vu.m_viReady[row.reg] = ready;
            else
            {
                for (uint32_t c = 0; c < 4u; ++c)
                    if ((row.lanes & (0x8u >> c)) != 0u)
                        vu.m_accReady[c] = ready;
            }
            if (row.pending)
                notePending(vu, ready);
        }
    }

    // One upper instruction, inline: called with a constant word, the
    // compiler keeps only that instruction's code.
    static BEN10_VU_FORCEINLINE void execUpper(Core &vu, uint32_t instr)
    {
        vu.execUpper(instr);
    }
    // One upper word known at build time: only its own opcode case is
    // compiled (no switch left for the compiler to fold).
    template <uint32_t kWord>
    static BEN10_VU_FORCEINLINE void execUpperWord(Core &vu)
    {
        vu.execUpperT<true, kWord>(kWord);
    }
    // The same with operands known to be normalised (execUpperT).
    template <uint32_t kWord, uint8_t kKnownNormal>
    static BEN10_VU_FORCEINLINE void execUpperWordKnown(Core &vu)
    {
        vu.execUpperT<true, kWord, kKnownNormal>(kWord);
    }
    static Pair decode(const Core &vu, const uint8_t *vuCode, uint32_t pc)
    {
        return vu.decodeInstructionPair(vuCode, pc);
    }
};


} // namespace ben10::vu
#endif
