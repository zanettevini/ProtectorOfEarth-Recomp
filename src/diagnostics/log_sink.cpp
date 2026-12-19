// log_sink.cpp: one log line per message.
//
// What it is for
//   The launcher writes the game's stdout and stderr to logs/game-*.log.
//   Most of the port writes whole lines to stderr, but PS2Recomp's
//   RUNTIME_LOG writes to std::cout, buffered and mostly without a line
//   end: its messages ran together and landed in the middle of stderr's
//   lines ("...result=0[MC] Sync cmd=1 result=0[MC] GetInfo ..."), and the
//   memory card handlers alone wrote hundreds of them per save screen.
//
// How it hooks in
//   Before main() (a static object), std::cout's buffer is replaced by
//   LineSink below and stdout is made unbuffered:
//     - LineSink keeps the text of the line being written; a line end
//       ends it, and so does the start of a new message: an insertion
//       that starts with "[" or a capitalised word after text without a
//       line end (startsMessage below);
//     - a finished line goes to stderr in one write, under a lock (cout is
//       used from several threads), so it is never cut by another line;
//     - the memory card's "[MC] " lines are dropped unless
//       BEN10_TRACE_MC=1.
//   printf to stdout is unbuffered, so it keeps its place among the
//   stderr lines.
//
// Nothing here reads or writes guest memory.

#include "runtime/ps2_shutdown.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iostream>
#include <mutex>
#include <streambuf>
#include <string>

namespace ben10::log_sink
{
    namespace
    {
        class LineSink final : public std::streambuf
        {
        public:
            LineSink()
            {
                const char *trace = std::getenv("BEN10_TRACE_MC");
                m_memoryCard = trace && *trace && std::strcmp(trace, "0") != 0;
            }

        protected:
            int_type overflow(int_type c) override
            {
                if (traits_type::eq_int_type(c, traits_type::eof()))
                    return traits_type::not_eof(c);
                const char ch = traits_type::to_char_type(c);
                std::lock_guard<std::mutex> lock(m_lock);
                append(&ch, 1);
                return c;
            }

            std::streamsize xsputn(const char *text, std::streamsize count) override
            {
                if (count <= 0)
                    return 0;
                std::lock_guard<std::mutex> lock(m_lock);
                // A new "[tag]" message after an unfinished line: end that
                // line first (RUNTIME_LOG's messages have no line end).
                if (!m_line.empty() && startsMessage(text, static_cast<size_t>(count)))
                    finishLine();
                append(text, static_cast<size_t>(count));
                return count;
            }

            int sync() override
            {
                // Kept: a flush in the middle of a line (std::flush between
                // insertions) must not cut it. The line is written at its
                // end, at the next "[tag]" message, or at exit.
                return 0;
            }

        private:
            // Does this insertion start a new message? "[tag] ..." does. So
            // does a capitalised word ("Game thread returned", "ELF file
            // loaded") right after text that does not lead into a value
            // (not after a space, '=', ':', '(', a quote, '/' or '-'):
            // RUNTIME_LOG's untagged messages, which have no line end
            // either. A value inserted in the middle of a message follows
            // "name=" or ": ", so it does not end the line.
            bool startsMessage(const char *text, size_t count) const
            {
                if (text[0] == '[')
                    return true;
                if (count < 2 || text[0] < 'A' || text[0] > 'Z' || !std::isalpha(static_cast<unsigned char>(text[1])))
                    return false;
                const char last = m_line.back();
                return std::strchr(" =:(\"'/-", last) == nullptr;
            }

            void append(const char *text, size_t count)
            {
                for (size_t i = 0; i < count; ++i)
                {
                    if (text[i] == '\n')
                        finishLine();
                    else if (text[i] != '\r')
                        m_line.push_back(text[i]);
                }
            }

            void finishLine()
            {
                if (m_line.empty())
                    return;
                if (!m_memoryCard && m_line.compare(0, 5, "[MC] ") == 0)
                {
                    m_line.clear();
                    return;
                }
                m_line.push_back('\n');
                std::fwrite(m_line.data(), 1, m_line.size(), stderr);
                std::fflush(stderr);
                m_line.clear();
            }

            std::mutex m_lock;
            std::string m_line;
            bool m_memoryCard = false;

        public:
            void finishAtExit()
            {
                std::lock_guard<std::mutex> lock(m_lock);
                finishLine();
            }
        };

        LineSink *g_sink = nullptr;

        struct Install
        {
            Install()
            {
                if (const char *raw = std::getenv("BEN10_RAW_STDOUT"); raw && std::strcmp(raw, "1") == 0)
                    return; // tools: the runtime's stdout as it was
                std::setvbuf(stdout, nullptr, _IONBF, 0);
                g_sink = new LineSink(); // never freed: cout may be used until the very end
                std::cout.rdbuf(g_sink);
                // main() ends with std::_Exit (no atexit handlers): the
                // last unfinished line is written by a shutdown hook
                // (patch 0117).
                ps2_shutdown::add([] {
                    if (g_sink)
                        g_sink->finishAtExit();
                });
            }
        };

        Install g_install;
    }
}
