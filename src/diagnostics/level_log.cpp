// level_log.cpp: divides the log into one section per level, each ending
// with a short summary of how the level ran.
//
// How it knows the level
//   The game prints "Opening %s (%s) ..." through its debug print
//   (FUN_00205600, format string at 0x00248408) each time it opens one of
//   its level files: the file's code ("32_01") and its name on disc
//   ("32_01.pss", with a ".psm" before it). game_debug_print.cpp passes the
//   ".pss" opens here. The code is NN_MM: NN is the level (32 = Mount
//   Rushmore), MM one of its areas. A level opens all its areas at once
//   when it starts (and its shared files, MM 97-99), so only the level
//   number is used. 99 holds the front end and common files: 99_91 the
//   title screen, 99_04 the map between levels, 99_02 the attract demo;
//   the other 99 files load with everything and are ignored. 05 is the
//   extras menu. The names below are the real places the levels are set
//   in (findings/61); a level without one is "LEVEL NN".
//
// What it writes (stderr, the launcher's log)
//   When the level changes:
//     [MOUNT RUSHMORE] summary: ...   (the level that ends)
//     ------------------------------------------------------------
//     [MOUNT RUSHMORE] level 32 starts
//   The summary: time in the level (loading included), frames drawn per
//   second on average and in the slowest second, the game's speed
//   (VBlanks per second / 59.94: under 100% is slow motion), the seconds
//   under full speed, and, with the 60 fps option, the seconds and times it
//   fell back to 30 fps. When there were frames that took much longer than
//   they should, it ends with "3 hitches (longest 123 ms)"; what held them
//   up is in the [hitch] lines before it (hitch_log.cpp, findings/77).
//   The same summary is written for the last level when the game is closed
//   (a shutdown hook, patch 0117). The counters come from the hang watch's
//   hooks (frame_counters.h); with BEN10_HANG_WATCH=0 only the time and
//   the hitches are given.
//
// How it measures
//   A thread samples the counters every 250 ms; the frame rate and speed of
//   "a second" are those of the last four samples.

#include "diagnostics/level_log.h"
#include "diagnostics/frame_counters.h"
#include "diagnostics/hitch_log.h"
#include "runtime/ps2_shutdown.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>

namespace ben10::level_log
{
    namespace
    {
        using Clock = std::chrono::steady_clock;

        constexpr double kVBlankRate = 59.94;        // NTSC VBlanks per second
        constexpr double kFullSpeed = 0.95;          // a second under 95% speed counts as slow
        constexpr double kSampleSeconds = 0.25;
        constexpr double kShortestSummarySeconds = 3.0; // a menu passed through gets no summary

        // The level's section name from its number (findings/61).
        std::string levelName(int level, int area)
        {
            switch (level)
            {
            case 5: return "EXTRAS";
            case 11: return "CANYON";
            case 12: return "MESA VERDE";
            case 13: return "AREA 51";
            case 14: return "HOOVER DAM";
            case 21: return "SAN FRANCISCO";
            case 22: return "REDWOOD FOREST";
            case 23: return "CRATER LAKE";
            case 24: return "SPACE NEEDLE";
            case 31: return "EFFIGY MOUNDS";
            case 32: return "MOUNT RUSHMORE";
            case 33: return "CHICAGO";
            case 34: return "CHICAGO PIER";
            case 41: return "HISTORIC BATTLEFIELD";
            case 43: return "NEW ORLEANS";
            case 44: return "OIL DERRICK";
            case 45: return "RIVERBOAT";
            case 51: return "WASHINGTON DC";
            case 52: return "CAPE CANAVERAL";
            case 54: return "VILGAX SHIP";
            case 15: case 16: case 25: case 26: case 35: case 36: case 46: case 55: case 56:
                return "CHALLENGE " + std::to_string(level);
            case 99:
                if (area == 91) return "TITLE SCREEN";
                if (area == 4) return "MAP";
                if (area == 2) return "DEMO";
                return {};
            default:
                return "LEVEL " + std::to_string(level);
            }
        }

        struct Sample
        {
            Clock::time_point when{};
            uint64_t vblanks = 0;
            uint64_t frames = 0;
        };

        struct Section
        {
            std::string name;                    // empty before the first level
            int level = -1;
            Clock::time_point start{};
            Sample first{};
            Sample recent[5]{};                  // the last samples, newest at [count - 1]
            int count = 0;
            double slowestFps = -1.0;            // slowest second's frames per second
            double slowSeconds = 0.0;            // seconds under full speed
            double heldSeconds = 0.0;            // seconds held at 30 fps
            unsigned holds = 0;
            bool holding = false;
        };

        std::mutex &mutex()
        {
            static std::mutex *m = new std::mutex; // never destroyed: used at exit
            return *m;
        }
        Section &section()
        {
            static Section *s = new Section;
            return *s;
        }

        Sample sampleNow()
        {
            Sample s;
            s.when = Clock::now();
            s.vblanks = frame_counters::vblanks.load(std::memory_order_relaxed);
            s.frames = frame_counters::frames.load(std::memory_order_relaxed);
            return s;
        }

        // One sample (the sampler thread, under the mutex).
        void addSample(Section &sec)
        {
            if (sec.name.empty())
                return;
            const Sample now = sampleNow();
            const bool holding = frame_counters::holdingThirty.load(std::memory_order_relaxed);
            if (holding)
                sec.heldSeconds += kSampleSeconds;
            if (holding && !sec.holding)
                ++sec.holds;
            sec.holding = holding;
            if (sec.count == 5)
            {
                std::copy(sec.recent + 1, sec.recent + 5, sec.recent);
                sec.count = 4;
            }
            sec.recent[sec.count++] = now;
            if (sec.count < 5 || now.vblanks == 0u)
                return;
            const Sample &old = sec.recent[0];
            const double seconds = std::chrono::duration<double>(now.when - old.when).count();
            if (seconds <= 0.0)
                return;
            const double fps = static_cast<double>(now.frames - old.frames) / seconds;
            const double speed = static_cast<double>(now.vblanks - old.vblanks) / seconds / kVBlankRate;
            if (sec.slowestFps < 0.0 || fps < sec.slowestFps)
                sec.slowestFps = fps;
            if (speed < kFullSpeed)
                sec.slowSeconds += kSampleSeconds;
        }

        // The summary of the section that ends (under the mutex).
        void writeSummary(const Section &sec)
        {
            if (sec.name.empty())
                return;
            const Sample now = sampleNow();
            const double seconds = std::chrono::duration<double>(now.when - sec.start).count();
            if (seconds < kShortestSummarySeconds)
                return;
            const long whole = static_cast<long>(seconds);
            std::string line = "[" + sec.name + "] summary: " + std::to_string(whole / 60) + " min " +
                               std::to_string(whole % 60) + " s";
            char buffer[160];
            if (now.vblanks != sec.first.vblanks)
            {
                const double fps = static_cast<double>(now.frames - sec.first.frames) / seconds;
                const double speed = static_cast<double>(now.vblanks - sec.first.vblanks) / seconds / kVBlankRate;
                std::snprintf(buffer, sizeof(buffer), ", %.1f frames/s on average", fps);
                line += buffer;
                if (sec.slowestFps >= 0.0)
                {
                    std::snprintf(buffer, sizeof(buffer), ", slowest second %.0f frames/s", sec.slowestFps);
                    line += buffer;
                }
                std::snprintf(buffer, sizeof(buffer), ", game speed %.0f%%, under full speed %.0f s",
                              std::min(speed, 1.0) * 100.0, sec.slowSeconds);
                line += buffer;
                if (sec.holds != 0u)
                {
                    std::snprintf(buffer, sizeof(buffer), ", 60 fps fell back to 30 for %.0f s (%u time%s)",
                                  sec.heldSeconds, sec.holds, sec.holds == 1u ? "" : "s");
                    line += buffer;
                }
            }
            uint32_t hitches = 0;
            double longestMs = 0.0;
            hitch_log::sectionHitches(hitches, longestMs);
            if (hitches != 0u)
            {
                std::snprintf(buffer, sizeof(buffer), ", %u hitch%s (longest %.0f ms)", hitches,
                              hitches == 1u ? "" : "es", longestMs);
                line += buffer;
            }
            line += "\n";
            std::fputs(line.c_str(), stderr);
            std::fflush(stderr);
        }

        void onShutdown()
        {
            std::lock_guard lock(mutex());
            writeSummary(section());
            section().name.clear();
        }

        void startSampler()
        {
            ps2_shutdown::add(&onShutdown); // main() ends with std::_Exit (patch 0117)
            std::thread([] {
                for (;;)
                {
                    std::this_thread::sleep_for(std::chrono::milliseconds(250));
                    std::lock_guard lock(mutex());
                    addSample(section());
                }
            }).detach();
        }
    }

    void onOpen(const std::string &name, const std::string &file)
    {
        // "NN_MM" and "NN_MM.pss" only.
        if (name.size() != 5 || name[2] != '_' || file.size() < 4 || file.compare(file.size() - 4, 4, ".pss") != 0)
            return;
        for (int i : {0, 1, 3, 4})
            if (name[i] < '0' || name[i] > '9')
                return;
        const int level = (name[0] - '0') * 10 + (name[1] - '0');
        const int area = (name[3] - '0') * 10 + (name[4] - '0');
        if (level != 99 && area >= 97)
            return; // a level's shared files
        const std::string title = levelName(level, area);
        if (title.empty())
            return;

        static std::once_flag started;
        std::call_once(started, &startSampler);

        std::lock_guard lock(mutex());
        Section &sec = section();
        if (sec.name == title)
            return;
        writeSummary(sec);
        sec = Section{};
        sec.name = title;
        sec.level = level;
        sec.start = Clock::now();
        sec.first = sampleNow();
        hitch_log::sectionStarts(title.c_str(), level != 99 && level != 5);
        std::string header = "------------------------------------------------------------\n[" + title + "] ";
        header += level == 99 || level == 5 ? "starts\n" : "level " + std::to_string(level) + " starts\n";
        std::fputs(header.c_str(), stderr);
        std::fflush(stderr);
    }
}
