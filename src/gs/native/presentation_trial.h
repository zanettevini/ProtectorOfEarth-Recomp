// presentation_trial.h: may pictures go straight from the GPU to the window
// (findings/37), after runs that stopped while trying it?
//
// Why
//   A crash inside a graphics driver cannot be caught by the program, so a
//   marker file is there from the moment the shared path starts until it has
//   proved itself. A run that finds the marker knows how many runs before it
//   stopped meanwhile. One such run says little (the process ended from
//   outside, a power cut, a crash elsewhere): the path is tried again. After
//   kStoppedRuns in a row pictures are copied back to the CPU, which costs
//   the renderer thread a wait for the GPU and a full picture copied per
//   frame (findings/74).
//
// The marker's text has a line "stopped runs: N". Markers written before
// findings/74 have none and count as one run: until then a window closed
// within the first 300 pictures left the marker for good.
//
// Plain file functions, tested in tests/runtime/test_presentation_trial.cpp.

#pragma once

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>

namespace ben10::native
{
    class PresentationTrial
    {
    public:
        static constexpr unsigned kStoppedRuns = 2; // in a row: copy back

        explicit PresentationTrial(std::string file) : m_file(std::move(file)) {}

        // Runs in a row that stopped while trying; 0 without a marker.
        unsigned stoppedRuns() const
        {
            std::FILE *f = std::fopen(m_file.c_str(), "rb");
            if (!f)
                return 0;
            char text[1024];
            const size_t size = std::fread(text, 1, sizeof(text) - 1, f);
            std::fclose(f);
            text[size] = '\0';
            const char *line = std::strstr(text, kCount);
            const long count = line ? std::strtol(line + std::strlen(kCount), nullptr, 10) : 1;
            return count > 0 ? static_cast<unsigned>(count) : 1u;
        }

        bool allowed() const { return stoppedRuns() < kStoppedRuns; }

        // The path starts: a run that stops before passed() is counted.
        void start()
        {
            const unsigned runs = stoppedRuns() + 1u;
            if (std::FILE *f = std::fopen(m_file.c_str(), "wb"))
            {
                std::fprintf(f,
                             "The game was showing its first pictures straight from the GPU (findings/37) when it "
                             "stopped.\n"
                             "%s%u\n"
                             "After %u in a row the picture is copied back to the CPU instead, which is slower.\n"
                             "Delete this file, or set BEN10_NATIVE_PRESENT=gpu, to try again.\n",
                             kCount, runs, kStoppedRuns);
                std::fclose(f);
            }
            m_running = true;
        }

        // Enough pictures shown, the window closed normally, or the path
        // given up without a crash. False when no trial was running.
        bool passed()
        {
            if (!m_running)
                return false;
            m_running = false;
            std::error_code error;
            std::filesystem::remove(m_file, error);
            return true;
        }

    private:
        static constexpr const char *kCount = "stopped runs: ";
        std::string m_file;
        bool m_running = false;
    };
}
