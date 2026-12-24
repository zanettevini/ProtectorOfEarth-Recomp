// hitch_log.h: timers for the log's [hitch] lines (hitch_log.cpp,
// findings/77). A frame that takes much longer than it should gets one line
// that says where its time went.
//
// TO NAME A CAUSE, one line at the top of the block that can take long, on
// any thread:
//     hitch_log::Scope timed(hitch_log::Cause::ShaderCompile);
// or, with a time measured already:
//     hitch_log::add(hitch_log::Cause::DiscRead, nanoseconds);
// Code of PS2Recomp's runtime cannot include this header; it has its own
// timer (patch 0124), which ends up in the same place:
//     ps2_stall::Timer timed(ps2_stall::Cause::DiscRead);
// The thread is told apart by itself: on the game thread the time is part of
// the frame, on another it is shown beside it (hitch_rule.h). A new cause is
// a line in hitch_rule.h.
//
// Scopes may be nested: the inner one's time is taken out
// of the outer one's, so no time is counted twice.
//
// COST: two clock reads and one relaxed atomic add for each Scope; no lock,
// no allocation. Put one around a wait or a file read, not around something
// done thousands of times a frame.
//
// Header only: ben10_settings, ben10_native and ben10_pgs use it and are
// libraries of their own (CMakeLists.txt).

#pragma once

#include "hitch_rule.h" // same folder: the tests have no src/ include path

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>

namespace ben10::hitch_log
{
    using hitch_rule::Cause;

    namespace detail
    {
        // Nanoseconds since the start of the process, only ever added to:
        // the frame hook takes the difference between two frames.
        inline std::atomic<uint64_t> g_gameThreadNs[hitch_rule::kCauseCount]{};
        inline std::atomic<uint64_t> g_otherThreadsNs[hitch_rule::kCauseCount]{};
        // steady_clock nanoseconds: a frame that began by then is not
        // looked at (excuse()).
        inline std::atomic<int64_t> g_excusedUntilNs{0};

        inline constinit thread_local bool t_isGameThread = false; // set by the frame hook
        inline constinit thread_local uint64_t *t_innerNs = nullptr; // this thread's open Scope's inner time

        inline int64_t nowNs()
        {
            return std::chrono::duration_cast<std::chrono::nanoseconds>(
                       std::chrono::steady_clock::now().time_since_epoch())
                .count();
        }
    }

    // `ns` nanoseconds of this thread went to `cause`.
    inline void add(Cause cause, uint64_t ns)
    {
        auto &counters = detail::t_isGameThread ? detail::g_gameThreadNs : detail::g_otherThreadsNs;
        counters[static_cast<size_t>(cause)].fetch_add(ns, std::memory_order_relaxed);
        if (detail::t_innerNs)
            *detail::t_innerNs += ns; // inside a Scope: not counted again there
    }

    class Scope
    {
    public:
        explicit Scope(Cause cause) : m_cause(cause), m_outer(detail::t_innerNs), m_start(detail::nowNs())
        {
            detail::t_innerNs = &m_inner;
        }
        ~Scope()
        {
            const int64_t passed = detail::nowNs() - m_start;
            const uint64_t ns = passed > 0 ? static_cast<uint64_t>(passed) : 0u;
            // Not through add(): the outer scope loses all of this one's
            // time, the inner scopes' part included.
            detail::t_innerNs = m_outer;
            if (m_outer)
                *m_outer += ns;
            const uint64_t own = ns > m_inner ? ns - m_inner : 0u;
            auto &counters = detail::t_isGameThread ? detail::g_gameThreadNs : detail::g_otherThreadsNs;
            counters[static_cast<size_t>(m_cause)].fetch_add(own, std::memory_order_relaxed);
        }
        Scope(const Scope &) = delete;
        Scope &operator=(const Scope &) = delete;

    private:
        Cause m_cause;
        uint64_t *m_outer;
        uint64_t m_inner = 0;
        int64_t m_start;
    };

    // The frames until `seconds` from now are long for a known reason that
    // is not a hitch (a setting changed in the menu). 0: only the frame
    // being made.
    inline void excuse(double seconds = 0.0)
    {
        const int64_t until = detail::nowNs() + static_cast<int64_t>(seconds * 1.0e9);
        int64_t before = detail::g_excusedUntilNs.load(std::memory_order_relaxed);
        while (before < until &&
               !detail::g_excusedUntilNs.compare_exchange_weak(before, until, std::memory_order_relaxed))
        {
        }
    }

    // The log's sections (level_log.cpp). `inLevel`: false for the title
    // screen, the map and the extras, which get no hitch lines. Game thread.
    void sectionStarts(const char *name, bool inLevel);
    // The hitches of the section so far. Any thread.
    void sectionHitches(uint32_t &count, double &longestMs);
}
