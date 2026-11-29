// crash_report.cpp: when the game crashes on Windows (an access violation or
// any other exception nobody handles), writes what happened to the game's
// log (stderr) before Windows ends the process: the exception, the thread,
// and the call stack as offsets into ben10_poe.exe (RVAs), which
// tools/perf/win_profile.py (or a look at ben10_poe.map) turns into
// function names. Without it a crash only left "exit code -1073741819".
//
// Installed by a static object of the executable, so it is in place before
// the game starts. Only the Windows build has it. Compiled outside the
// unity batches (CMakeLists.txt): <windows.h> clashes with raylib.

#if defined(_WIN32)

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <cstdio>
#include <cstring>
#include <cwchar>

namespace
{
    // The module an address belongs to: its base and file name (nothing if
    // none).
    bool moduleOf(DWORD64 address, DWORD64 &base, char *name, size_t nameSize)
    {
        HMODULE module = nullptr;
        if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                reinterpret_cast<LPCSTR>(address), &module) ||
            module == nullptr)
            return false;
        base = reinterpret_cast<DWORD64>(module);
        char path[MAX_PATH] = {};
        GetModuleFileNameA(module, path, MAX_PATH);
        const char *slash = std::strrchr(path, '\\');
        std::snprintf(name, nameSize, "%s", slash != nullptr ? slash + 1 : path);
        return true;
    }

    void printAddress(const char *what, DWORD64 address)
    {
        DWORD64 base = 0;
        char name[MAX_PATH] = {};
        if (moduleOf(address, base, name, sizeof(name)))
            std::fprintf(stderr, "[crash] %s 0x%016llx = %s+0x%llx\n", what, static_cast<unsigned long long>(address), name,
                         static_cast<unsigned long long>(address - base));
        else
            std::fprintf(stderr, "[crash] %s 0x%016llx (no module)\n", what, static_cast<unsigned long long>(address));
    }

    LONG WINAPI report(EXCEPTION_POINTERS *info)
    {
        const EXCEPTION_RECORD *record = info->ExceptionRecord;
        std::fprintf(stderr, "\n[crash] exception 0x%08lx at 0x%016llx, thread %lu", record->ExceptionCode,
                     static_cast<unsigned long long>(reinterpret_cast<DWORD64>(record->ExceptionAddress)),
                     GetCurrentThreadId());
        // The thread's name (VIF1Worker, GameThread, the GS bands...).
        using GetDescription = HRESULT(WINAPI *)(HANDLE, PWSTR *);
        if (const auto getDescription = reinterpret_cast<GetDescription>(
                reinterpret_cast<void *>(GetProcAddress(GetModuleHandleA("kernel32.dll"), "GetThreadDescription")));
            getDescription != nullptr)
        {
            PWSTR description = nullptr;
            if (SUCCEEDED(getDescription(GetCurrentThread(), &description)) && description != nullptr)
            {
                std::fprintf(stderr, " (%ls)", description);
                LocalFree(description);
            }
        }
        std::fprintf(stderr, "\n");
        if (record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record->NumberParameters >= 2)
            std::fprintf(stderr, "[crash] %s address 0x%016llx\n",
                         record->ExceptionInformation[0] == 0 ? "read of" : (record->ExceptionInformation[0] == 1 ? "write to" : "execute at"),
                         static_cast<unsigned long long>(record->ExceptionInformation[1]));

#if defined(_M_X64) || defined(_M_AMD64)
        const CONTEXT &c = *info->ContextRecord;
        std::fprintf(stderr, "[crash] rax %016llx rbx %016llx rcx %016llx rdx %016llx\n", c.Rax, c.Rbx, c.Rcx, c.Rdx);
        std::fprintf(stderr, "[crash] rsi %016llx rdi %016llx rbp %016llx rsp %016llx\n", c.Rsi, c.Rdi, c.Rbp, c.Rsp);
        std::fprintf(stderr, "[crash] r8  %016llx r9  %016llx r10 %016llx r11 %016llx\n", c.R8, c.R9, c.R10, c.R11);
        std::fprintf(stderr, "[crash] r12 %016llx r13 %016llx r14 %016llx r15 %016llx\n", c.R12, c.R13, c.R14, c.R15);
        // The call stack, from the unwind data every x64 function has.
        CONTEXT walk = c;
        for (int frame = 0; frame < 48 && walk.Rip != 0; ++frame)
        {
            char label[32];
            std::snprintf(label, sizeof(label), "frame %2d", frame);
            printAddress(label, walk.Rip);
            DWORD64 imageBase = 0;
            PRUNTIME_FUNCTION function = RtlLookupFunctionEntry(walk.Rip, &imageBase, nullptr);
            if (function == nullptr)
            {
                // A leaf function: the return address is at the stack top.
                walk.Rip = *reinterpret_cast<DWORD64 *>(walk.Rsp);
                walk.Rsp += 8;
            }
            else
            {
                PVOID handlerData = nullptr;
                DWORD64 establisher = 0;
                RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, walk.Rip, function, &walk, &handlerData, &establisher, nullptr);
            }
        }
#else
        printAddress("at", reinterpret_cast<DWORD64>(record->ExceptionAddress));
#endif
        std::fprintf(stderr, "[crash] end of report\n");
        std::fflush(stderr);
        return EXCEPTION_CONTINUE_SEARCH; // Windows ends the process as before
    }

    struct Install
    {
        Install() { SetUnhandledExceptionFilter(&report); }
    } g_install;
}

#endif
