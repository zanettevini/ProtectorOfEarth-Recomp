// vulkan_log_filter.h: keeps Granite's start-up chatter out of the log.
//
// Granite (the Vulkan layer under the native renderer, paraLLEl-GS and the
// window's presenter) logs every layer it finds, every instance and device
// extension it enables and each swapchain detail as "[INFO]: ..." lines:
// about 90 lines per start, and a dozen more at each window resize, which
// buried the port's own lines in the log. Granite lets each thread install
// a logging interface (Util::set_thread_logging_interface); the one below
// drops the info lines and writes warnings and errors as before.
// BEN10_VULKAN_LOG=1 keeps everything.
//
// Call filterThisThread() on a thread before it creates a Vulkan context
// or a swapchain (the renderers' set-up, the presenter's thread).
//
// Include it after ps2_runtime.h and the headers that reach it: on Windows
// Granite's logging.hpp includes <windows.h>, whose EXCEPTION_BREAKPOINT
// (and similar) macros break the enum in ps2_runtime.h ("expected
// identifier"; it broke the Windows build of 188248c).

#pragma once

#include "logging.hpp" // Granite/util (on the include path of every Vulkan target)

#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace ben10::vulkan_log
{
    class Filter final : public Util::LoggingInterface
    {
    public:
        bool log(const char *tag, const char *fmt, va_list va) override
        {
            static const bool everything = [] {
                const char *value = std::getenv("BEN10_VULKAN_LOG");
                return value && *value && std::strcmp(value, "0") != 0;
            }();
            if (!everything && tag && std::strncmp(tag, "[INFO]", 6) == 0)
                return true; // handled: dropped
            char text[1024];
            std::vsnprintf(text, sizeof(text), fmt, va);
            std::fprintf(stderr, "%s%s", tag ? tag : "", text);
            const size_t length = std::strlen(text);
            if (length == 0 || text[length - 1] != '\n')
                std::fputc('\n', stderr);
            return true;
        }
    };

    inline void filterThisThread()
    {
        static Filter filter; // one object for every thread; it keeps no state
        Util::set_thread_logging_interface(&filter);
    }
}
