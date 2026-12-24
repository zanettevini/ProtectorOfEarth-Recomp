// hitch_rule.h: which frames are hitches and how a hitch's time is divided
// between its causes (hitch_log.cpp, findings/77).
//
// Kept apart from the game hooks and from every clock, so it can be
// unit-tested (tests/runtime/test_hitch_rule.cpp).
//
// WHAT A HITCH IS
//   A frame (the time between two finished frames) that is
//     - longer than 45 ms: just under three VBlanks (50.05 ms), so that a
//       frame of three VBlanks counts whichever way its edges round;
//     - longer than 1.75 times the frame time the game aims at (one VBlank
//       at 60 fps, two at 30): at 30 fps that is 58 ms, so three VBlanks
//       are not a hitch there, four are;
//     - longer than 1.75 times the recent frames: a PC that needs 100 ms
//       for every frame is slow, which the level's summary says; a line
//       for each frame would not help.
//   A frame of more than a minute is not one: the PC slept.
//
// HOW ITS TIME IS DIVIDED
//   Each part takes at most what the parts before it left of the frame, so
//   the parts never add up to more than the frame, also when two timers
//   overlap or a clock is off:
//     1. the time the game thread waited for the next VBlank or an event
//        (not a cause, shown last so that the numbers add up);
//     2. the causes timed on the game thread, in the order of Cause;
//     3. what is left: "other work" up to the CPU time the game thread
//        used, the rest "blocked in the system" (it neither ran nor waited
//        in a place that is timed). Without a CPU time: "other".
//   Work of other threads (a shader compile) is never added to these. When
//   the game waited for the renderer, the renderer thread's work is shown
//   in brackets behind that wait, at most as long as the wait; any other
//   work of 5 ms or more is listed behind "meanwhile on other threads".
//   Milliseconds are whole: every part is rounded down and what that loses
//   goes to the rest, so the numbers in the line add up exactly.

#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace ben10::hitch_rule
{
    // What a timer measures. A new cause: one line here and one in kCauses.
    enum class Cause : unsigned
    {
        Vif1Worker,     // the game thread waits for the VIF1 worker (patch 0124)
        GsFrontEnd,     // ... for the GS front end's thread (pgs_mirror.cpp)
        Renderer,       // ... for the renderer to take a frame
        DiscRead,       // reading the disc's files
        MemoryCard,     // reading or writing the memory card's files
        ShaderCompile,  // a shader or pipeline being made
        GpuWait,        // the renderer waits for the GPU to finish an earlier frame
        Count
    };
    constexpr size_t kCauseCount = static_cast<size_t>(Cause::Count);

    struct CauseInfo
    {
        const char *text;    // "98 ms <text>"
        bool waiting;        // a wait: on another thread than the game's it says nothing
        bool renderersWork;  // explains the game's wait for the renderer
    };
    constexpr CauseInfo kCauses[kCauseCount] = {
        {"waiting for the VIF1 worker", true, false},
        {"waiting for the GS front end", true, false},
        {"waiting for the renderer", true, false},
        {"disc read", false, false},
        {"memory card file", false, false},
        {"shader compile", false, true},
        {"waiting for the GPU", false, true},
    };

    constexpr double kVBlankMs = 1001.0 / 60.0;     // NTSC: 16.68 ms
    constexpr double kShortestHitchMs = 45.0;
    constexpr double kLongestHitchMs = 60000.0;
    constexpr double kOverUsual = 1.75;             // times the aimed-at or recent frame time
    constexpr double kNewFrameWeight = 1.0 / 16.0;  // of a frame in the recent frame time
    constexpr int kShownElsewhereMs = 5;            // shorter work of other threads is left out
    constexpr uint32_t kLinesPerLevel = 20;         // hitches written per level; the others are counted

    // Decides for each frame of a level, in order.
    class Rule
    {
    public:
        // `targetMs`: the frame time the game aims at.
        bool isHitch(double ms, double targetMs)
        {
            const double usual = std::max(m_recentMs, targetMs);
            const bool hitch = ms > kShortestHitchMs && ms > kOverUsual * usual && ms <= kLongestHitchMs;
            // One long frame moves the recent time by at most a sixteenth of
            // it; a scene that stays slow gets there in about ten frames.
            m_recentMs = usual + (std::min(ms, 2.0 * usual) - usual) * kNewFrameWeight;
            return hitch;
        }

    private:
        double m_recentMs = 0.0;
    };

    // The hitches of one level.
    struct Tally
    {
        uint32_t count = 0;
        double longestMs = 0.0;

        // How to log this one: its own line, a last line that says that the
        // others are only counted, or nothing.
        enum class Log
        {
            Line,
            LastLine,
            Nothing
        };
        Log add(double ms)
        {
            ++count;
            longestMs = std::max(longestMs, ms);
            return count < kLinesPerLevel ? Log::Line : count == kLinesPerLevel ? Log::LastLine : Log::Nothing;
        }
    };

    struct Frame
    {
        double ms = 0.0;
        double idleMs = 0.0;                             // waited for the next VBlank or an event (patch 0116)
        double cpuMs = -1.0;                             // CPU time of the game thread; below 0: not known
        std::array<double, kCauseCount> gameThread{};    // ms timed on the game thread
        std::array<double, kCauseCount> otherThreads{};  // ms timed on all others
    };

    // Whole milliseconds; idle + causes + work + blocked == total.
    struct Parts
    {
        int total = 0;
        int idle = 0;
        std::array<int, kCauseCount> causes{};
        int work = 0;                                    // "other" when the CPU time is not known
        int blocked = 0;
        std::array<int, kCauseCount> behindRenderer{};   // inside causes[Renderer]
        std::array<int, kCauseCount> elsewhere{};        // beside the frame, not part of the sum
    };

    inline Parts divide(const Frame &frame)
    {
        // At most `room`; NaN and negative times give 0.
        const auto take = [](double ms, int &room) {
            const int part = ms > 0.0 ? static_cast<int>(std::min(ms, static_cast<double>(room))) : 0;
            room -= part;
            return part;
        };
        Parts p;
        p.total = static_cast<int>(std::clamp(frame.ms, 0.0, 1.0e9) + 0.5);
        int left = p.total;
        p.idle = take(frame.idleMs, left);
        for (size_t i = 0; i < kCauseCount; ++i)
            p.causes[i] = take(frame.gameThread[i], left);
        if (frame.cpuMs < 0.0)
            p.work = left;
        else
        {
            p.work = take(frame.cpuMs + 0.5, left);
            p.blocked = left;
            if (p.blocked <= 1) // rounding, not a finding
            {
                p.work += p.blocked;
                p.blocked = 0;
            }
        }
        int wait = p.causes[static_cast<size_t>(Cause::Renderer)];
        const bool waited = wait > 0;
        for (size_t i = 0; i < kCauseCount; ++i)
        {
            if (kCauses[i].waiting)
                continue;
            if (kCauses[i].renderersWork && waited)
                p.behindRenderer[i] = take(frame.otherThreads[i], wait);
            else
            {
                int room = p.total; // it may have begun before the frame
                p.elsewhere[i] = take(frame.otherThreads[i], room);
            }
        }
        return p;
    }

    // Text into a fixed buffer, cut off at its end.
    class Text
    {
    public:
        Text(char *out, size_t size) : m_out(out), m_size(size)
        {
            if (m_size != 0)
                m_out[0] = '\0';
        }
        template <typename... Args>
        void add(const char *format, Args... args)
        {
            if (m_used + 1u >= m_size)
                return;
            const int n = std::snprintf(m_out + m_used, m_size - m_used, format, args...);
            if (n > 0)
                m_used = std::min(m_used + static_cast<size_t>(n), m_size - 1u);
        }

    private:
        char *m_out;
        size_t m_size;
        size_t m_used = 0;
    };

    // "a frame took 123 ms: 98 ms waiting for the renderer (shader compile
    // 88 ms), 12 ms disc read, 13 ms other work": the causes, the longest
    // first, then the rest, then the wait for the VBlank. No allocation.
    inline void describe(const Frame &frame, char *out, size_t size)
    {
        const Parts p = divide(frame);
        Text text(out, size);
        text.add("a frame took %d ms", p.total);
        const char *separator = ": ";
        const auto part = [&](int ms, const char *what) {
            text.add("%s%d ms %s", separator, ms, what);
            separator = ", ";
        };

        std::array<size_t, kCauseCount> order{};
        for (size_t i = 0; i < kCauseCount; ++i)
            order[i] = i;
        std::sort(order.begin(), order.end(), [&](size_t a, size_t b) {
            return p.causes[a] != p.causes[b] ? p.causes[a] > p.causes[b] : a < b;
        });
        for (const size_t i : order)
        {
            if (p.causes[i] == 0)
                break;
            part(p.causes[i], kCauses[i].text);
            if (i != static_cast<size_t>(Cause::Renderer))
                continue;
            const char *inside = " (";
            for (size_t k = 0; k < kCauseCount; ++k)
            {
                if (p.behindRenderer[k] == 0)
                    continue;
                text.add("%s%s %d ms", inside, kCauses[k].text, p.behindRenderer[k]);
                inside = ", ";
            }
            if (inside[0] == ',')
                text.add("%s", ")");
        }
        const char *work = frame.cpuMs < 0.0 ? "other" : "other work";
        if (p.blocked > p.work)
            part(p.blocked, "blocked in the system");
        if (p.work != 0)
            part(p.work, work);
        if (p.blocked != 0 && p.blocked <= p.work)
            part(p.blocked, "blocked in the system");
        if (p.idle != 0)
            part(p.idle, "waiting for the next VBlank");

        const char *beside = "; meanwhile on other threads: ";
        for (size_t i = 0; i < kCauseCount; ++i)
        {
            if (p.elsewhere[i] < kShownElsewhereMs)
                continue;
            text.add("%s%s %d ms", beside, kCauses[i].text, p.elsewhere[i]);
            beside = ", ";
        }
    }
}
