// process.h: runs the tools the setup needs (git, winget, cmake) and the game.
//
// The launcher drives other programs: winget to install the build tools,
// git to download the source, CMake and the compiler to build, and finally
// the game itself (decision D20). run() waits for a tool and passes every
// line it prints to a callback (the launcher's log and progress bar);
// start() starts the game without waiting, its output going to a log file.
// Windows (CreateProcessW, no console window) and POSIX (fork/exec).

#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace launcher
{

// Paths are kept as UTF-8 strings (folders with accents work on Windows).
inline std::filesystem::path pathFromUtf8(const std::string &s) { return std::filesystem::path(std::u8string(s.begin(), s.end())); }
inline std::string utf8(const std::filesystem::path &p)
{
    const std::u8string u = p.u8string();
    return std::string(u.begin(), u.end());
}

// Whether something is at `p`. False too when Windows cannot say (no
// permission, a broken link, a drive that is gone): std::filesystem's own
// exists(p) throws then, which once closed the launcher without a word
// (findings/69).
inline bool pathExists(const std::filesystem::path &p)
{
    std::error_code ec;
    return std::filesystem::exists(p, ec) && !ec;
}
// What is in a folder; nothing if it cannot be read.
std::vector<std::filesystem::path> folderEntries(const std::filesystem::path &folder);

struct Command
{
    std::vector<std::string> args;                           // args[0]: program (a path, or a name searched in PATH)
    std::string cwd;                                         // empty: the launcher's
    std::vector<std::pair<std::string, std::string>> env;    // added to (or replacing in) the launcher's environment
};

// Runs a command to its end. onLine gets each output line (stdout and
// stderr together; "\r" also ends a line, for progress bars). cancel set
// to true stops the command and every program it started (on Windows a job
// object; elsewhere its process group). Returns its exit code, or -1 if it could not
// be started (the reason as a line).
int runCommand(const Command &cmd, const std::function<void(const std::string &)> &onLine,
               const std::atomic<bool> *cancel = nullptr);

#ifdef _WIN32
// The environment a batch file leaves behind (vcvars64.bat: the compiler's
// PATH, INCLUDE, LIB...), read through "cmd /u" so that every value, accents
// included, arrives intact. Empty if cmd.exe could not run; the caller
// checks for the variables the batch file should have set.
std::vector<std::pair<std::string, std::string>> environmentAfter(const std::string &batchFile,
                                                                  const std::vector<std::string> &batchArgs = {});
#endif

// A program started without waiting (the game).
class Running
{
public:
    Running() = default;
    ~Running();
    Running(const Running &) = delete;
    Running &operator=(const Running &) = delete;

    // Starts cmd with its output appended to logFile. False if it could not
    // be started (error() says why).
    bool start(const Command &cmd, const std::string &logFile);
    // True while it runs; once it has ended, exitCode() is its exit code.
    bool alive();
    int exitCode() const { return m_exit; }
    const std::string &error() const { return m_error; }

private:
#ifdef _WIN32
    void *m_process = nullptr;
#else
    int m_pid = -1;
#endif
    int m_exit = 0;
    std::string m_error;
};

// The folder of the running launcher executable.
std::string executableFolder();
// Looks a program up in PATH (and adds ".exe" on Windows). Empty if absent.
std::string findInPath(const std::string &name);
// Opens a folder or a URL with the system's default program.
void openWithSystem(const std::string &pathOrUrl);

} // namespace launcher
