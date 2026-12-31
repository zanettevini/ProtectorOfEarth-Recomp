// setup.cpp: see setup.h.

#include "setup.h"
#include "log_seal.h"

#include "iso9660.h"
#include "sha1.h"
#include "sha256.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <fstream>
#include <map>
#include <regex>
#include <sstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

#ifndef LAUNCHER_VERSION
#define LAUNCHER_VERSION "0.0.0"
#endif

namespace fs = std::filesystem;

namespace launcher
{

namespace
{
std::condition_variable g_wake;

std::string trim(std::string s)
{
    while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\r' || s.back() == '\n'))
        s.pop_back();
    size_t i = 0;
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t'))
        ++i;
    return s.substr(i);
}

// "1.2.3" -> comparable triple; false if it is not a version.
bool parseVersion(const std::string &s, int out[3])
{
    std::smatch m;
    static const std::regex re(R"(v?(\d+)\.(\d+)\.(\d+))");
    if (!std::regex_match(s, m, re))
        return false;
    for (int i = 0; i < 3; ++i)
        out[i] = std::stoi(m[i + 1].str());
    return true;
}

bool newer(const int a[3], const int b[3])
{
    for (int i = 0; i < 3; ++i)
        if (a[i] != b[i])
            return a[i] > b[i];
    return false;
}

// Physical memory in GB, to choose how many compilers run at once (one
// translated VU1 file once needed several GB, findings/19).
double memoryGb()
{
#ifdef _WIN32
    MEMORYSTATUSEX m{};
    m.dwLength = sizeof(m);
    if (GlobalMemoryStatusEx(&m))
        return double(m.ullTotalPhys) / (1024.0 * 1024.0 * 1024.0);
    return 8.0;
#else
    const long pages = sysconf(_SC_PHYS_PAGES), size = sysconf(_SC_PAGE_SIZE);
    return pages > 0 && size > 0 ? double(pages) * double(size) / (1024.0 * 1024.0 * 1024.0) : 8.0;
#endif
}

std::string envOr(const char *name, const std::string &fallback)
{
    const char *v = std::getenv(name);
    return v && *v ? std::string(v) : fallback;
}

// Deletes a folder and everything in it, without following links or
// junctions, and says why when something could not be deleted.
// std::filesystem::remove_all was used before, but on Windows it stops at
// the first read-only file, and git marks its object files read-only: a
// "Build again" removed the start of each .git folder under _deps (HEAD,
// config, index) and stopped at objects/, so the next configure failed
// with "fatal: not a git repository" in a fetched dependency. Here
// read-only flags are cleared first, and a junction (the source's game/
// links to the player's game folder and saves) is removed as a link,
// never entered.
bool removeTree(const fs::path &p, std::string &why)
{
#ifdef _WIN32
    const DWORD attrs = GetFileAttributesW(p.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES)
        return true; // already gone
    if (attrs & FILE_ATTRIBUTE_READONLY)
        SetFileAttributesW(p.c_str(), attrs & ~DWORD(FILE_ATTRIBUTE_READONLY));
    const bool dir = (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    const bool link = (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    if (dir && !link)
    {
        std::error_code ec;
        std::vector<fs::path> children;
        for (fs::directory_iterator it(p, ec), end; !ec && it != end; it.increment(ec))
            children.push_back(it->path());
        for (const fs::path &c : children)
            if (!removeTree(c, why))
                return false;
    }
    if (dir ? RemoveDirectoryW(p.c_str()) : DeleteFileW(p.c_str()))
        return true;
    why = "could not delete " + utf8(p) + " (Windows error " + std::to_string(GetLastError()) + ")";
    return false;
#else
    std::error_code ec;
    const fs::file_status st = fs::symlink_status(p, ec);
    if (ec || st.type() == fs::file_type::not_found)
        return true;
    if (st.type() == fs::file_type::directory)
    {
        fs::permissions(p, fs::perms::owner_all, fs::perm_options::add, ec);
        std::vector<fs::path> children;
        for (fs::directory_iterator it(p, ec), end; !ec && it != end; it.increment(ec))
            children.push_back(it->path());
        for (const fs::path &c : children)
            if (!removeTree(c, why))
                return false;
    }
    if (fs::remove(p, ec) || !fs::exists(fs::symlink_status(p, ec)))
        return true;
    why = "could not delete " + utf8(p) + " (" + ec.message() + ")";
    return false;
#endif
}

// The SHA-1 of a file on disk ("" if it cannot be read).
std::string fileSha1(const fs::path &p)
{
    std::ifstream f(p, std::ios::binary);
    if (!f)
        return {};
    Sha1 h;
    std::vector<char> buf(1 << 20);
    while (f)
    {
        f.read(buf.data(), std::streamsize(buf.size()));
        h.update(buf.data(), size_t(f.gcount()));
    }
    return h.hex();
}

std::string fileSha256(const fs::path &p)
{
    std::ifstream f(p, std::ios::binary);
    if (!f)
        return {};
    Sha256 h;
    std::vector<char> buf(1 << 20);
    while (f)
    {
        f.read(buf.data(), std::streamsize(buf.size()));
        h.update(buf.data(), size_t(f.gcount()));
    }
    return Sha256::hex(h.finish());
}

// A Ninja progress line ("[12/345] Building CXX ...") as a fraction.
bool ninjaProgress(const std::string &line, float &out)
{
    if (line.size() < 5 || line[0] != '[')
        return false;
    const size_t slash = line.find('/');
    const size_t close = line.find(']');
    if (slash == std::string::npos || close == std::string::npos || slash > close)
        return false;
    try
    {
        const double a = std::stod(line.substr(1, slash - 1));
        const double b = std::stod(line.substr(slash + 1, close - slash - 1));
        if (b <= 0)
            return false;
        out = float(a / b);
        return true;
    }
    catch (...)
    {
        return false;
    }
}
} // namespace

// ---- Worker ------------------------------------------------------------------

// The install folder the player chose, if any: one line in
// install-folder.txt next to the launcher.
static fs::path locationFile() { return pathFromUtf8(executableFolder()) / "install-folder.txt"; }

static std::string chosenRoot()
{
    std::ifstream f(locationFile());
    std::string line;
    std::getline(f, line);
    line = trim(line);
    return line.empty() ? executableFolder() : line;
}

static double freeGbAt(const std::string &folder)
{
    std::error_code ec;
    fs::path p = pathFromUtf8(folder);
    while (!p.empty() && !fs::exists(p, ec) && p.has_parent_path() && p.parent_path() != p)
        p = p.parent_path();
    const fs::space_info info = fs::space(p, ec);
    return ec ? -1.0 : double(info.available) / (1024.0 * 1024.0 * 1024.0);
}

Setup::Setup() : m_root(chosenRoot())
{
    // BEN10_LAUNCHER_ROOT: another install folder (tests).
    m_root = envOr("BEN10_LAUNCHER_ROOT", m_root);
    // BEN10_LAUNCHER_REPO: another repository (tests).
    m_repository = envOr("BEN10_LAUNCHER_REPO", kRepositoryUrl);
#ifdef _WIN32
    // Git for Windows: allow paths over 260 characters in every clone, the
    // build's own (FetchContent) included; the programs we start inherit it.
    if (envOr("GIT_CONFIG_COUNT", "").empty())
    {
        SetEnvironmentVariableA("GIT_CONFIG_COUNT", "1");
        SetEnvironmentVariableA("GIT_CONFIG_KEY_0", "core.longpaths");
        SetEnvironmentVariableA("GIT_CONFIG_VALUE_0", "true");
    }
#endif
    std::error_code ec;
    fs::create_directories(pathFromUtf8(m_root) / "logs", ec);
    loadState();
    m_snap.root = m_root;
    m_snap.freeGb = freeGbAt(m_root);
    m_worker = std::thread([this]
                           {
                               for (;;)
                               {
                                   std::function<void()> job;
                                   {
                                       std::unique_lock<std::mutex> lock(m_mutex);
                                       g_wake.wait(lock, [this] { return m_quit || !m_jobs.empty(); });
                                       if (m_quit)
                                           return;
                                       job = std::move(m_jobs.front());
                                       m_jobs.pop_front();
                                       m_snap.busy = true;
                                       m_snap.error.clear();
                                   }
                                   m_cancel = false;
                                   // An error nobody expected is shown in the
                                   // window; it used to end the launcher
                                   // (findings/69).
                                   try
                                   {
                                       job();
                                   }
                                   catch (const std::exception &e)
                                   {
                                       fail(std::string("Unexpected error: ") + e.what());
                                       saveSetupLog();
                                   }
                                   std::lock_guard<std::mutex> lock(m_mutex);
                                   m_snap.busy = !m_jobs.empty();
                                   m_snap.task.clear();
                                   m_snap.progress = -1.0f;
                               } });
    refresh();
}

Setup::~Setup()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_quit = true;
    }
    m_cancel = true;
    g_wake.notify_all();
    m_worker.join();
}

void Setup::post(std::function<void()> job)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_jobs.push_back(std::move(job));
        m_snap.busy = true;
    }
    g_wake.notify_all();
}

void Setup::log(const std::string &line)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_log.push_back(line);
    if (m_log.size() > 20000)
        m_log.erase(m_log.begin(), m_log.begin() + 5000);
}

void Setup::setTask(const std::string &task, float progress)
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snap.task = task;
        m_snap.progress = progress;
    }
    if (!task.empty())
        log("== " + task);
}

void Setup::fail(const std::string &why)
{
    log("FAILED: " + why);
    std::lock_guard<std::mutex> lock(m_mutex);
    m_snap.error = why;
}

int Setup::run(const Command &cmd, const std::function<void(const std::string &)> &onLine)
{
    std::string shown;
    for (const std::string &a : cmd.args)
        shown += (shown.empty() ? "" : " ") + a;
    log("> " + shown);
    return runCommand(cmd, [&](const std::string &line)
                      {
                          log(line);
                          if (onLine)
                              onLine(line);
                      },
                      &m_cancel);
}

// Why the game ended, from its exit code, for the window. Windows' codes for
// a crash are 0xC0000000 and up.
static std::string describeExit(int code, long long seconds)
{
    const uint32_t bits = static_cast<uint32_t>(code);
    char number[16];
    std::snprintf(number, sizeof(number), bits >= 0x80000000u ? "0x%08X" : "%u", bits);
    std::string text = "The game closed by itself after " + std::to_string(seconds) + " s (code " + number + "). ";
    if (bits == 0xC000001Du) // an instruction this processor does not have
        text += "This PC's processor lacks instructions the game is built with (AVX2).";
    else if (bits == 0xC0000135u || bits == 0xC0000139u || bits == 0xC000007Bu)
        text += "A Windows component it needs (a DLL) is missing or damaged.";
    else
        text += "\"Report a bug\" sends its log.";
    return text;
}

Setup::Snapshot Setup::snapshot()
{
    const bool running = m_game.alive();
    if (!running)
    {
        // The session ended (also after a crash): its log is sealed, so a
        // bug report can tell it was not changed afterwards (log_seal.h).
        std::string log;
        {
            std::lock_guard<std::mutex> lock(m_sealMutex);
            log.swap(m_gameLog);
        }
        if (!log.empty())
            this->log(sealLog(m_root, log) ? "== The game ended; its log is sealed for bug reports"
                                           : "note: could not seal the game's log " + log);
        // It says so when the game did not end normally: a game that failed
        // to start only disappeared (findings/69).
        if (!log.empty() && m_game.exitCode() != 0)
            fail(describeExit(m_game.exitCode(), static_cast<long long>(std::time(nullptr) - m_gameStarted)));
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_snap.running = running;
    return m_snap;
}

Setup::Snapshot Setup::current()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_snap;
}

std::vector<std::string> Setup::logFrom(size_t &from)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (from > m_log.size())
        from = 0;
    std::vector<std::string> out(m_log.begin() + std::ptrdiff_t(from), m_log.end());
    from = m_log.size();
    return out;
}

// ---- State file ----------------------------------------------------------------

void Setup::loadState()
{
    std::ifstream f(pathFromUtf8(m_root) / "launcher.ini");
    std::string line;
    m_snap.channel = "release";
    m_releaseTag.clear();
    m_programVersion.clear();
    while (std::getline(f, line))
    {
        const size_t eq = line.find('=');
        if (eq == std::string::npos)
            continue;
        const std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
        if (k == "disc")
            m_snap.discPath = v;
        else if (k == "channel" && (v == "release" || v == "development"))
        {
            m_snap.channel = v;
            m_channelChosen = true;
        }
        else if (k == "built")
            m_builtCommit = v;
        else if (k == "release")
            m_releaseTag = v;
        else if (k == "program")
            m_programVersion = v;
    }
    m_snap.wantedRef = m_snap.channel == "release" ? m_releaseTag : "main";
}

void Setup::saveState()
{
    std::string disc, channel;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        disc = m_snap.discPath;
        channel = m_snap.channel;
    }
    std::ofstream f(pathFromUtf8(m_root) / "launcher.ini");
    f << "# Protector of Earth Recomp launcher: what it remembers.\n"
      << "disc = " << disc << "\n"
      << (m_channelChosen ? "channel = " + channel + "\n" : std::string())
      << (m_releaseTag.empty() ? std::string() : "release = " + m_releaseTag + "\n")
      << (m_programVersion.empty() ? std::string() : "program = " + m_programVersion + "\n")
      << "built = " << m_builtCommit << "\n";
}

std::string Setup::rootFolder()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_snap.root;
}

void Setup::setRootFolder(const std::string &folder)
{
    post([this, folder]
         {
             const fs::path wanted = fs::absolute(pathFromUtf8(folder));
             std::error_code ec;
             fs::create_directories(wanted / "logs", ec);
             if (ec || !fs::is_directory(wanted / "logs", ec))
             {
                 fail("cannot use " + utf8(wanted) + " as the install folder: " + ec.message());
                 return;
             }
             m_root = utf8(wanted);
             m_builtCommit.clear();
             m_channelChosen = false;
             {
                 std::lock_guard<std::mutex> lock(m_mutex);
                 m_snap.discPath.clear();
                 m_snap.error.clear();
                 m_snap.discReady = m_snap.sourceReady = m_snap.built = false;
                 m_snap.updateNote.clear();
                 m_snap.updateIsLauncher = false;
                 loadState();
                 m_snap.root = m_root;
                 m_snap.freeGb = freeGbAt(m_root);
             }
             // Remember it (no file when it is the launcher's own folder).
             if (wanted == fs::absolute(pathFromUtf8(executableFolder())))
                 fs::remove(locationFile(), ec);
             else
             {
                 std::ofstream f(locationFile());
                 f << m_root << "\n";
                 if (!f)
                     log("note: could not write " + utf8(locationFile()) +
                         "; the launcher will forget this folder when it closes");
             }
             log("== Install folder: " + m_root);
             detect();
         });
}

std::string Setup::savesFolder() const { return utf8(pathFromUtf8(m_root) / "game" / "saves"); }
std::string Setup::logsFolder() const { return utf8(pathFromUtf8(m_root) / "logs"); }
std::string Setup::reportsFolder() const { return utf8(pathFromUtf8(m_root) / "reports"); }
std::string Setup::settingsFile() const { return utf8(pathFromUtf8(m_root) / "ben10_poe.ini"); }
std::string Setup::buildFolder() const { return utf8(pathFromUtf8(m_root) / "source" / "out" / "build" / "launcher"); }
std::string Setup::programFolder() const { return utf8(pathFromUtf8(m_root) / "program"); }

std::string Setup::executablePath() const
{
    if (m_useProgram)
#ifdef _WIN32
        return utf8(pathFromUtf8(programFolder()) / "ben10_poe.exe");
#else
        return utf8(pathFromUtf8(programFolder()) / "ben10_poe");
#endif
#ifdef _WIN32
    return utf8(pathFromUtf8(buildFolder()) / "ben10_poe.exe");
#else
    return utf8(pathFromUtf8(buildFolder()) / "ben10_poe");
#endif
}

// ---- Detection -------------------------------------------------------------------

std::string Setup::gitPath() const
{
    std::lock_guard<std::mutex> lock(const_cast<std::mutex &>(m_mutex));
    for (const Tool &t : m_snap.tools)
        if (t.name == "Git")
            return t.path;
    return {};
}

std::string Setup::headCommit()
{
    std::string out;
    const std::string git = gitPath();
    if (git.empty() || !pathExists(pathFromUtf8(m_root) / "source" / ".git"))
        return {};
    runCommand({{git, "-C", utf8(pathFromUtf8(m_root) / "source"), "rev-parse", "HEAD"}, {}, {}},
               [&](const std::string &l)
               {
                   if (out.empty())
                       out = trim(l);
               });
    return out.size() == 40 ? out : std::string();
}

void Setup::refresh()
{
    post([this]
         {
             m_manifestAsked = false;
             detect();
         });
}

void Setup::detect()
{
    setTask("Checking what is installed");
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snap.freeGb = freeGbAt(m_root);
        m_snap.readyMade = false;
        m_snap.downloadBytes = 0;
    }
    m_useProgram = false;
    // The disc's files: the executable with the supported hash.
    const fs::path elf = pathFromUtf8(m_root) / "game" / "SLUS_216.61";
    const bool discReady = pathExists(elf) && pathExists(pathFromUtf8(m_root) / "game" / "GAME.WAD") && fileSha1(elf) == kElfSha1;
    if (readyMadeWanted())
    {
        detectReadyMade(discReady);
        return;
    }
    std::vector<Tool> tools;
    bool canInstall = false;
    // The output's first line of a command, if it ran well.
    const auto firstLine = [](const Command &c) -> std::string
    {
        std::string first;
        const int code = runCommand(c, [&](const std::string &l)
                                    {
                                        if (first.empty())
                                            first = trim(l);
                                    });
        return code == 0 ? first : std::string();
    };
#ifdef _WIN32
    const std::string programFiles = envOr("ProgramFiles", "C:\\Program Files");
    const std::string programFilesX86 = envOr("ProgramFiles(x86)", "C:\\Program Files (x86)");
    const std::string localAppData = envOr("LOCALAPPDATA", "");
    // Git: in PATH, or where its installer puts it (PATH is not refreshed
    // for a running program after winget installs it).
    {
        Tool t{"Git", "", ""};
        for (const std::string &c : {findInPath("git"), programFiles + "\\Git\\cmd\\git.exe"})
            if (!c.empty() && pathExists(pathFromUtf8(c)))
            {
                const std::string v = firstLine({{c, "--version"}, {}, {}});
                if (!v.empty())
                {
                    t.path = c;
                    t.detail = v;
                    break;
                }
            }
        if (t.path.empty())
            t.detail = "not found";
        tools.push_back(t);
    }
    // Python 3 (CMake needs it for the shader compiler, glslang): the py
    // launcher, or the usual install folders. The Microsoft Store's
    // "python.exe" stub is not Python, so each candidate is asked for its
    // own path.
    {
        Tool t{"Python 3", "", ""};
        std::vector<std::string> candidates;
        const std::string py = findInPath("py");
        if (!py.empty())
        {
            const std::string exe = firstLine({{py, "-3", "-c", "import sys; print(sys.executable)"}, {}, {}});
            if (!exe.empty())
                candidates.push_back(exe);
        }
        for (const std::string &base : {localAppData + "\\Programs\\Python", programFiles})
        {
            if (!base.empty())
                for (const fs::path &e : folderEntries(pathFromUtf8(base)))
                    if (utf8(e.filename()).rfind("Python3", 0) == 0)
                        candidates.push_back(utf8(e / "python.exe"));
        }
        candidates.push_back(findInPath("python"));
        for (const std::string &c : candidates)
            if (!c.empty() && pathExists(pathFromUtf8(c)))
            {
                const std::string v = firstLine({{c, "--version"}, {}, {}});
                if (v.rfind("Python 3", 0) == 0)
                {
                    t.path = c;
                    t.detail = v;
                    break;
                }
            }
        if (t.path.empty())
            t.detail = "not found";
        m_pythonPath = t.path;
        tools.push_back(t);
    }
    // Visual Studio 2022 (or its Build Tools) with the C++ tools, clang-cl
    // and CMake/Ninja (decision D16), found by vswhere.
    {
        Tool t{"Visual Studio Build Tools (C++, clang-cl)", "", ""};
        const std::string vswhere = programFilesX86 + "\\Microsoft Visual Studio\\Installer\\vswhere.exe";
        if (pathExists(pathFromUtf8(vswhere)))
        {
            const std::string path = firstLine({{vswhere, "-latest", "-products", "*", "-requires",
                                                 "Microsoft.VisualStudio.Component.VC.Tools.x86.x64",
                                                 "Microsoft.VisualStudio.Component.VC.Llvm.Clang", "-property",
                                                 "installationPath"},
                                                {},
                                                {}});
            if (!path.empty())
            {
                t.path = path;
                t.detail = path;
            }
            else
            {
                const std::string any = firstLine({{vswhere, "-latest", "-products", "*", "-property", "installationPath"}, {}, {}});
                t.detail = any.empty() ? "not found"
                                       : "found at " + any +
                                             ", but without the C++ tools or \"C++ Clang Compiler for Windows\"";
            }
        }
        else
            t.detail = "not found";
        m_vsPath = t.path;
        tools.push_back(t);
    }
    // CMake and Ninja: Visual Studio's own ("C++ CMake tools for Windows"),
    // else the ones in PATH or where their installers put them (winget
    // Kitware.CMake and Ninja-build.Ninja).
    {
        Tool t{"CMake and Ninja", "", ""};
        std::vector<std::string> cmakes, ninjas;
        if (!m_vsPath.empty())
        {
            const std::string ext = m_vsPath + "\\Common7\\IDE\\CommonExtensions\\Microsoft\\CMake";
            cmakes.push_back(ext + "\\CMake\\bin\\cmake.exe");
            ninjas.push_back(ext + "\\Ninja\\ninja.exe");
        }
        cmakes.push_back(findInPath("cmake"));
        cmakes.push_back(programFiles + "\\CMake\\bin\\cmake.exe");
        ninjas.push_back(findInPath("ninja"));
        if (!localAppData.empty())
            ninjas.push_back(localAppData + "\\Microsoft\\WinGet\\Links\\ninja.exe");
        m_cmakePath.clear();
        m_ninjaPath.clear();
        for (const std::string &c : cmakes)
            if (!c.empty() && pathExists(pathFromUtf8(c)))
            {
                m_cmakePath = c;
                break;
            }
        for (const std::string &c : ninjas)
            if (!c.empty() && pathExists(pathFromUtf8(c)))
            {
                m_ninjaPath = c;
                break;
            }
        // WinGet's own package folder for Ninja (a versioned folder name).
        if (m_ninjaPath.empty() && !localAppData.empty())
        {
            const fs::path packages = pathFromUtf8(localAppData) / "Microsoft" / "WinGet" / "Packages";
            for (const fs::path &e : folderEntries(packages))
                if (utf8(e.filename()).rfind("Ninja-build.Ninja", 0) == 0 && pathExists(e / "ninja.exe"))
                    m_ninjaPath = utf8(e / "ninja.exe");
        }
        if (!m_cmakePath.empty() && !m_ninjaPath.empty())
        {
            t.path = m_cmakePath;
            t.detail = m_cmakePath + "; " + m_ninjaPath;
        }
        else
            t.detail = std::string("not found:") + (m_cmakePath.empty() ? " CMake" : "") + (m_ninjaPath.empty() ? " Ninja" : "");
        tools.push_back(t);
    }
    canInstall = !findInPath("winget").empty();
#else
    for (const auto &[name, program] : std::vector<std::pair<std::string, std::string>>{
             {"Git", "git"}, {"Python 3", "python3"}, {"CMake", "cmake"}, {"Ninja", "ninja"}, {"C++ compiler", "c++"}})
    {
        Tool t{name, findInPath(program), ""};
        if (!t.path.empty())
            t.detail = firstLine({{t.path, "--version"}, {}, {}});
        else
            t.detail = "not found (install " + program + " with your package manager)";
        if (program == "python3")
            m_pythonPath = t.path;
        tools.push_back(t);
    }
#endif
    bool toolsReady = true;
    for (const Tool &t : tools)
        toolsReady = toolsReady && !t.path.empty();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snap.tools = tools;
        m_snap.toolsReady = toolsReady;
        m_snap.canInstallTools = canInstall;
    }
    for (const Tool &t : tools)
        log("   " + t.name + ": " + (t.path.empty() ? t.detail : t.detail));

    // The source at the wanted version, and a build of it.
    const std::string head = toolsReady ? headCommit() : std::string();
    std::string wantedCommit;
    std::string ref;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ref = m_snap.wantedRef;
    }
    if (!head.empty() && !ref.empty())
    {
        runCommand({{gitPath(), "-C", utf8(pathFromUtf8(m_root) / "source"), "rev-parse", ref + "^{commit}"}, {}, {}},
                   [&](const std::string &l)
                   {
                       if (wantedCommit.empty())
                           wantedCommit = trim(l);
                   });
        if (ref == "main") // development: whatever main was when last updated
            wantedCommit = head;
    }
    const bool sourceReady = !head.empty() && head == wantedCommit;
    std::error_code exeError;
    const bool haveExe = fs::is_regular_file(pathFromUtf8(executablePath()), exeError);
    const bool built = sourceReady && m_builtCommit == head && haveExe;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snap.discReady = discReady;
        m_snap.sourceReady = sourceReady;
        m_snap.built = built;
        m_snap.previousBuild = !built && discReady && !m_builtCommit.empty() && haveExe;
        m_snap.wasBuilt = !m_builtCommit.empty();
    }
    log(std::string("   disc files: ") + (discReady ? "ready" : "missing") + "; source " +
        (ref.empty() ? std::string("(newest release)") : ref) + ": " +
        (sourceReady ? "ready" : "missing") + "; game: " + (built ? "built" : "not built"));
    if (toolsReady)
        checkUpdates();
}

std::string Setup::pickRelease(std::string &tooNew)
{
    const std::string git = gitPath();
    const std::string src = utf8(pathFromUtf8(m_root) / "source");
    struct Tag
    {
        int v[3];
        std::string name;
    };
    std::vector<Tag> tags;
    runCommand({{git, "-C", src, "tag", "--list", "v*"}, {}, {}},
               [&](const std::string &l)
               {
                   Tag t;
                   t.name = trim(l);
                   if (parseVersion(t.name, t.v))
                       tags.push_back(t);
               });
    std::sort(tags.begin(), tags.end(), [](const Tag &a, const Tag &b) { return newer(a.v, b.v); });
    int own[3] = {0, 0, 0};
    parseVersion(LAUNCHER_VERSION, own);
    tooNew.clear();
    for (const Tag &t : tags)
    {
        // The oldest launcher that can build this release (none: any).
        std::string required;
        runCommand({{git, "-C", src, "show", t.name + ":launcher/REQUIRED_LAUNCHER.txt"}, {}, {}},
                   [&](const std::string &l)
                   {
                       if (required.empty())
                           required = trim(l);
                   });
        int need[3] = {0, 0, 0};
        parseVersion(required, need);
        if (!newer(need, own))
            return t.name;
        if (tooNew.empty())
            tooNew = t.name;
    }
    return {};
}

void Setup::setReleaseTag(const std::string &tag)
{
    m_releaseTag = tag;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_snap.channel == "release")
            m_snap.wantedRef = tag;
    }
    saveState();
}

// A newer release, or one that needs a newer launcher; on the development
// channel, newer commits on main.
void Setup::checkUpdates()
{
    const std::string git = gitPath();
    std::string channel;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        channel = m_snap.channel;
    }
    std::string note;
    bool isLauncher = false;
    int have[3], out[3];
    if (channel == "release" && m_manifestResult == Fetch::Ok && !m_releaseTag.empty())
    {
        // Built here, and the newest release has the finished game: the
        // update is that.
        if (parseVersion(m_manifest.version, out) && parseVersion(m_releaseTag, have) && newer(out, have))
            note = "Version " + m_manifest.version + " is out.";
    }
    else if (channel == "release")
    {
        // Any release at all? Before the first one (test launchers), the
        // development channel, unless the player chose a channel.
        bool anyTag = false;
        const bool listed = runCommand({{git, "ls-remote", "--tags", "--refs", m_repository}, {}, {}},
                                       [&](const std::string &l)
                                       {
                                           const size_t at = l.find("refs/tags/");
                                           int v[3];
                                           if (at != std::string::npos && parseVersion(l.substr(at + 10), v))
                                               anyTag = true;
                                       }) == 0;
        if (listed && !anyTag && !m_channelChosen)
        {
            {
                std::lock_guard<std::mutex> lock(m_mutex);
                m_snap.channel = "development";
                m_snap.wantedRef = "main";
            }
            log("   no release yet: using the development channel");
            post([this] { detect(); });
            return;
        }
        // Installed: fetch the tags and see what this launcher can build.
        if (!m_releaseTag.empty() && pathExists(pathFromUtf8(m_root) / "source" / ".git"))
        {
            const std::string src = utf8(pathFromUtf8(m_root) / "source");
            runCommand({{git, "-C", src, "fetch", "--quiet", "--tags", "--force", "origin"}, {}, {{"GIT_TERMINAL_PROMPT", "0"}}},
                       [](const std::string &) {});
            std::string tooNew;
            const std::string best = pickRelease(tooNew);
            int a[3], b[3];
            if (!best.empty() && parseVersion(best, a) && parseVersion(m_releaseTag, b) && newer(a, b))
                note = "Version " + best + " is out.";
            else if (!tooNew.empty())
            {
                note = "Version " + tooNew + " is out and needs a newer launcher: download it from the releases page.";
                isLauncher = true;
            }
        }
    }
    else if (pathExists(pathFromUtf8(m_root) / "source" / ".git"))
    {
        const std::string src = utf8(pathFromUtf8(m_root) / "source");
        runCommand({{git, "-C", src, "fetch", "--quiet", "origin", "main"}, {}, {}}, [](const std::string &) {});
        std::string count;
        // Only commits that change what the game is built from: documents,
        // the launcher, its fonts, icon and icon tool (the launcher updates
        // on its own), the bug report relay, the tests and GitHub's workflows
        // are left out, so a README change is not offered as an update.
        runCommand({{git, "-C", src, "rev-list", "--count", "HEAD..origin/main", "--", ".", ":(exclude)docs",
                     ":(exclude)*.md", ":(exclude)launcher", ":(exclude)assets/fonts",
                     ":(exclude)assets/icons/launcher*", ":(exclude)tests",
                     ":(exclude)tools/report-relay", ":(exclude)tools/launcher_icon", ":(exclude).github", ":(exclude)LICENSE"},
                    {},
                    {}},
                   [&](const std::string &l)
                   {
                       if (count.empty())
                           count = trim(l);
                   });
        if (!count.empty() && count != "0")
            note = count + " new change" + (count == "1" ? "" : "s") + " to the game on the development channel.";
    }
    std::lock_guard<std::mutex> lock(m_mutex);
    m_snap.updateNote = note;
    m_snap.updateIsLauncher = isLauncher;
}

// ---- Steps -------------------------------------------------------------------------

void Setup::useDisc(const std::string &iso)
{
    post([this, iso]
         {
             if (stepDisc(iso))
                 detect();
         });
}

bool Setup::stepDisc(const std::string &iso)
{
    setTask("Checking the disc image", 0.0f);
    IsoImage image;
    if (!image.open(iso))
    {
        fail(image.error());
        return false;
    }
    const std::vector<IsoEntry> entries = image.list();
    const auto elf = std::find_if(entries.begin(), entries.end(), [](const IsoEntry &e) { return e.path == "SLUS_216.61"; });
    if (elf == entries.end())
    {
        fail("This disc image has no SLUS_216.61: it is not Ben 10: Protector of Earth (USA). Other regions are not supported.");
        return false;
    }
    Sha1 h;
    image.read(*elf, [&](const uint8_t *p, size_t n)
               {
                   h.update(p, n);
                   return true;
               });
    const std::string hash = h.hex();
    log("   SLUS_216.61 SHA-1 " + hash);
    if (hash != kElfSha1)
    {
        fail("SLUS_216.61 on this disc is not the supported version (USA 1.01). Its SHA-1 is " + hash + ".");
        return false;
    }
    // Copy every file (GAME.WAD, the largest, is about 2.3 GB). A file
    // already there at its full size is kept (an interrupted copy resumes).
    uint64_t total = 0, done = 0;
    for (const IsoEntry &e : entries)
        if (!e.directory)
            total += e.size;
    const fs::path game = pathFromUtf8(m_root) / "game";
    std::error_code ec;
    fs::create_directories(game, ec);
    setTask("Copying the game's files from the disc", 0.0f);
    for (const IsoEntry &e : entries)
    {
        const fs::path out = game / pathFromUtf8(e.path);
        if (e.directory)
        {
            fs::create_directories(out, ec);
            continue;
        }
        if (fs::exists(out, ec) && fs::file_size(out, ec) == e.size)
        {
            done += e.size;
            continue;
        }
        {
            // The task line shows the file; the log only says it once.
            std::lock_guard<std::mutex> lock(m_mutex);
            m_snap.task = "Copying the game's files from the disc: " + e.path;
        }
        fs::path part = out;
        part += ".part";
        std::ofstream f(part, std::ios::binary | std::ios::trunc);
        if (!f)
        {
            fail("Could not write " + utf8(part));
            return false;
        }
        const bool ok = image.read(e, [&](const uint8_t *p, size_t n)
                                   {
                                       f.write(reinterpret_cast<const char *>(p), std::streamsize(n));
                                       done += n;
                                       std::lock_guard<std::mutex> lock(m_mutex);
                                       m_snap.progress = total ? float(double(done) / double(total)) : 0.0f;
                                       return bool(f) && !m_cancel;
                                   });
        f.close();
        if (!ok || !f)
        {
            fs::remove(part, ec);
            fail(m_cancel ? "Cancelled." : "Could not copy " + e.path + " (is the disk full?).");
            return false;
        }
        fs::rename(part, out, ec);
        if (ec)
        {
            fail("Could not rename " + utf8(part) + ": " + ec.message());
            return false;
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snap.discPath = iso;
    }
    saveState();
    log("   the game's files are in " + utf8(game));
    return true;
}

void Setup::installTools()
{
    post([this]
         {
             if (stepTools())
                 detect();
         });
}

bool Setup::stepTools()
{
#ifdef _WIN32
    std::vector<Tool> tools;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        tools = m_snap.tools;
    }
    const std::string winget = findInPath("winget");
    if (winget.empty())
    {
        fail("winget (App Installer) was not found. Install \"App Installer\" from the Microsoft Store, or install Git, "
             "Python 3 and Visual Studio 2022 Build Tools by hand (docs/01-building.md).");
        return false;
    }
    const std::vector<std::string> common = {"--exact", "--silent", "--accept-package-agreements", "--accept-source-agreements",
                                             "--disable-interactivity", "--source", "winget"};
    for (const Tool &t : tools)
    {
        if (!t.path.empty())
            continue;
        std::vector<std::string> args = {winget, "install", "--id"};
        std::string what;
        if (t.name == "Git")
        {
            args.push_back("Git.Git");
            what = "Installing Git";
        }
        else if (t.name == "Python 3")
        {
            args.push_back("Python.Python.3.12");
            what = "Installing Python 3";
        }
        else if (t.name == "CMake and Ninja")
        {
            // Visual Studio's installation (next in the list) may bring both;
            // otherwise the standalone packages.
            if (std::any_of(tools.begin(), tools.end(), [](const Tool &o) { return o.name.rfind("Visual Studio", 0) == 0 && o.path.empty(); }))
                continue;
            if (!m_cmakePath.empty() && m_ninjaPath.empty())
                args.push_back("Ninja-build.Ninja");
            else
            {
                if (m_ninjaPath.empty())
                {
                    std::vector<std::string> ninja = {winget, "install", "--id", "Ninja-build.Ninja"};
                    ninja.insert(ninja.end(), common.begin(), common.end());
                    setTask("Installing Ninja");
                    const int code = run({ninja, {}, {}});
                    if (code != 0 && code != -1978335189)
                        log("   Installing Ninja: winget exit code " + std::to_string(code) + "; checking whether it got installed");
                }
                args.push_back("Kitware.CMake");
            }
            what = "Installing CMake";
        }
        else
        {
            if (t.detail.rfind("found at ", 0) == 0)
            {
                fail("Visual Studio is installed but lacks parts the build needs. Open \"Visual Studio Installer\", Modify, "
                     "and add \"Desktop development with C++\" with \"C++ Clang Compiler for Windows\" and \"C++ CMake tools for "
                     "Windows\"; then press Check again.");
                return false;
            }
            args.push_back("Microsoft.VisualStudio.2022.BuildTools");
            args.push_back("--override");
            args.push_back("--wait --quiet --norestart --nocache"
                           " --add Microsoft.VisualStudio.Workload.VCTools"
                           " --add Microsoft.VisualStudio.Component.VC.Tools.x86.x64"
                           " --add Microsoft.VisualStudio.Component.Windows11SDK.22621"
                           " --add Microsoft.VisualStudio.Component.VC.CMake.Project"
                           " --add Microsoft.VisualStudio.Component.VC.Llvm.Clang"
                           " --add Microsoft.VisualStudio.Component.VC.Llvm.ClangToolset");
            what = "Installing Visual Studio 2022 Build Tools (several GB; Windows will ask for permission)";
        }
        args.insert(args.end(), common.begin(), common.end());
        setTask(what);
        const int code = run({args, {}, {}});
        // winget: 0 = done; -1978335189 (0x8A15002B) = already installed.
        // Any other code is not taken as a failure here: installers also
        // report "done, restart needed" (3010 and others) with their own
        // codes. The tools are detected again after this step, and that
        // decides.
        if (code != 0 && code != -1978335189)
            log("   " + what + ": winget exit code " + std::to_string(code) + "; checking whether it got installed");
    }
    return true;
#else
    fail("Install the missing tools with your package manager (for example: sudo apt install git python3 cmake ninja-build "
         "g++), then press Check again.");
    return false;
#endif
}

// ---- The finished game (ready_made.h) ------------------------------------------

// The release channel takes the finished game of the newest release. The
// source is built instead when that release has none, on the development
// channel, and while a game built here is what is installed (an update then
// brings the finished one).
bool Setup::readyMadeWanted()
{
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_snap.channel != "release" || !readyMadeSupported())
        {
            m_manifestResult = Fetch::None;
            return false;
        }
    }
    if (!m_manifestAsked)
    {
        setTask("Looking for the newest version");
        m_manifestWhy.clear();
        m_manifestResult = fetchReadyMade(m_manifest, m_manifestWhy, &m_cancel);
        m_manifestAsked = true;
        log(m_manifestResult == Fetch::Ok     ? "   newest version: " + m_manifest.version + ", ready-made (" +
                                                std::to_string(m_manifest.size / 1000000u) + " MB)"
            : m_manifestResult == Fetch::None ? std::string("   the newest version has no ready-made game: it is built here")
                                              : "   could not look for the newest version: " + m_manifestWhy);
    }
    std::error_code ec;
    if (!m_programVersion.empty())
        return true;
    if (!m_builtCommit.empty() && fs::is_regular_file(pathFromUtf8(buildFolder()) /
#ifdef _WIN32
                                                          "ben10_poe.exe",
#else
                                                          "ben10_poe",
#endif
                                                      ec))
        return false;
    // Without a connection too: nothing can be built then either, and the
    // build tools must not be installed because of a lost connection.
    return m_manifestResult != Fetch::None;
}

void Setup::detectReadyMade(bool discReady)
{
    m_useProgram = true;
    std::error_code ec;
    const bool installed = !m_programVersion.empty() && fs::is_regular_file(pathFromUtf8(executablePath()), ec);
    std::string note;
    bool isLauncher = false;
    if (installed && m_manifestResult == Fetch::Ok)
    {
        int out[3], have[3], need[3], own[3];
        if (parseVersion(m_manifest.version, out) && parseVersion(m_programVersion, have) && newer(out, have))
        {
            isLauncher = parseVersion(m_manifest.launcher, need) && parseVersion(LAUNCHER_VERSION, own) && newer(need, own);
            note = "Version " + m_manifest.version +
                   (isLauncher ? " is out and needs a newer launcher: download it from the releases page." : " is out.");
        }
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snap.readyMade = true;
        m_snap.downloadBytes = m_manifestResult == Fetch::Ok ? m_manifest.size : 0;
        m_snap.tools.clear();
        m_snap.toolsReady = m_snap.sourceReady = true;
        m_snap.discReady = discReady;
        m_snap.built = installed;
        m_snap.previousBuild = m_snap.wasBuilt = false;
        m_snap.wantedRef = installed                         ? "v" + m_programVersion
                           : m_manifestResult == Fetch::Ok ? "v" + m_manifest.version
                                                           : std::string();
        m_snap.updateNote = note;
        m_snap.updateIsLauncher = isLauncher;
    }
    log(std::string("   disc files: ") + (discReady ? "ready" : "missing") + "; ready-made game: " +
        (installed ? m_programVersion : std::string("not installed")));
}

bool Setup::stepProgram()
{
    if (m_manifestResult != Fetch::Ok)
    {
        m_manifestAsked = false; // the connection may be back
        readyMadeWanted();
    }
    if (m_manifestResult != Fetch::Ok)
    {
        fail("Could not download the game: " + (m_manifestWhy.empty() ? std::string("the newest version has no ready-made game") : m_manifestWhy) +
             ". Check the internet connection and try again.");
        return false;
    }
    const ReadyMade game = m_manifest;
    int need[3], own[3];
    if (parseVersion(game.launcher, need) && parseVersion(LAUNCHER_VERSION, own) && newer(need, own))
    {
        fail("Version " + game.version + " needs a newer launcher: download it from the releases page.");
        return false;
    }
    if (game.disc != kElfSha1)
    {
        fail("Version " + game.version + " is for another disc than this launcher knows: download the newest launcher.");
        return false;
    }
    const fs::path root = pathFromUtf8(m_root);
    const fs::path downloads = root / "program.download", fresh = root / "program.new", old = root / "program.old";
    const fs::path archive = downloads / game.file, program = root / "program";
    // The program is about four times its download; some room to spare.
    const double needGb = double(game.size) * 6.0 / (1024.0 * 1024.0 * 1024.0) + 0.1;
    const double free = freeGbAt(m_root);
    if (free >= 0.0 && free < needGb)
    {
        char text[120];
        std::snprintf(text, sizeof text, "Not enough space in the install folder: %.1f GB needed, %.1f GB free.", needGb, free);
        fail(text);
        return false;
    }
    std::error_code ec;
    fs::create_directories(downloads, ec);
    const auto whole = [&]
    {
        std::error_code e;
        return fs::file_size(archive, e) == game.size && !e && fileSha256(archive) == game.sha256;
    };
    // Twice: what is left of an interrupted download can be damaged; then it
    // starts over.
    bool ok = whole();
    for (int attempt = 0; attempt < 2 && !ok; ++attempt)
    {
        const auto left = fs::file_size(archive, ec);
        if (attempt > 0 || (!ec && left >= game.size))
            fs::remove(archive, ec);
        setTask("Downloading the game (" + game.version + ")", 0.0f);
        const Command get = downloadReadyMade(game, utf8(downloads));
        log("> curl " + get.args.back());
        std::string last;
        const int code = runCommand(get, [&](const std::string &l)
                                    {
                                        float f;
                                        if (curlProgress(l, f))
                                        {
                                            std::lock_guard<std::mutex> lock(m_mutex);
                                            m_snap.progress = f;
                                        }
                                        else if (l.find_first_not_of("#=O- \t") != std::string::npos)
                                        {
                                            last = trim(l);
                                            log("   " + last);
                                        }
                                    },
                                    &m_cancel);
        if (m_cancel)
        {
            fail("Cancelled. The download goes on from here the next time.");
            return false;
        }
        if (code == 33 || code == 36) // it cannot go on where the last one stopped
        {
            log("   starting the download over");
            continue;
        }
        if (code != 0)
        {
            fail("Downloading the game failed (" + (last.empty() ? "curl error " + std::to_string(code) : last) +
                 "). Check the internet connection and try again: it goes on where it stopped.");
            return false;
        }
        setTask("Checking the download");
        ok = whole();
        if (!ok)
            log("   the download is damaged (its size or SHA-256 is not the release's)");
    }
    if (!ok)
    {
        fs::remove(archive, ec);
        fail("The game's download is damaged twice in a row. Try again later; if it stays, an antivirus or a proxy changes it.");
        return false;
    }
    setTask("Installing the game");
    std::string why;
    if (!removeTree(fresh, why) || !removeTree(old, why))
    {
        fail("Could not clear an old folder: " + why + ". Close the game and any window using that folder, then try again.");
        return false;
    }
    fs::create_directories(fresh, ec);
    const std::string exe =
#ifdef _WIN32
        "ben10_poe.exe";
#else
        "ben10_poe";
#endif
    if (run(unpackReadyMade("../program.download/" + game.file, utf8(fresh))) != 0 || !fs::is_regular_file(fresh / exe, ec))
    {
        removeTree(fresh, why);
        fail("Unpacking the game failed: the disk may be full, or an antivirus took " + exe + " away. See the log.");
        return false;
    }
    // The new folder takes the old one's place; if it cannot, the old one
    // comes back.
    const bool had = pathExists(program);
    if (had)
    {
        fs::rename(program, old, ec);
        if (ec)
        {
            removeTree(fresh, why);
            fail("Could not replace the old version (" + ec.message() + "). Close the game and try again.");
            return false;
        }
    }
    fs::rename(fresh, program, ec);
    if (ec)
    {
        const std::string reason = ec.message();
        if (had)
            fs::rename(old, program, ec);
        fail("Could not put the new version in place (" + reason + "). Close any window using the folder and try again.");
        return false;
    }
    m_programVersion = game.version;
    saveState();
    if (!removeTree(old, why) || !removeTree(downloads, why))
        log("note: " + why);
    log("   the game " + game.version + " is installed (source " + game.commit.substr(0, 7) + ")");
    return true;
}

bool Setup::stepSource()
{
    const std::string git = gitPath();
    const fs::path root = pathFromUtf8(m_root);
    const fs::path src = root / "source";
    const std::string s = utf8(src);
    std::string ref;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        ref = m_snap.wantedRef;
    }
    // Git never asks for a password (the repository is public).
    const std::vector<std::pair<std::string, std::string>> env = {{"GIT_TERMINAL_PROMPT", "0"}};
    const bool release = ref != "main";
    const std::string shown = release ? (ref.empty() ? std::string("the newest release") : ref) : ref;
    const std::string sub = utf8(src / "thirdparty" / "PS2Recomp");
    // The recompiler's pinned commit (the submodule entry of the checked-out
    // source): an update that keeps it leaves the submodule as it is, with
    // the project's patches applied, and CMake re-applies them only if the
    // patch set changed (findings/58). Resetting it each time gave every
    // runtime file a new modification time and rebuilt the whole game.
    const auto pinned = [&]
    {
        std::string commit;
        runCommand({{git, "-C", s, "rev-parse", "HEAD:thirdparty/PS2Recomp"}, {}, env},
                   [&](const std::string &l)
                   {
                       if (commit.empty())
                           commit = trim(l);
                   });
        return commit;
    };
    const bool fresh = !pathExists(src / ".git");
    const std::string pinnedBefore = fresh ? std::string() : pinned();
    if (fresh)
    {
        setTask("Downloading the source (" + shown + ")");
        std::error_code ec;
        if (pathExists(src) && !fs::is_empty(src, ec))
        {
            // A clone needs an empty folder: keep what is there aside.
            fs::path aside = root / "source.old";
            std::string why;
            if (!removeTree(aside, why))
            {
                fail("Could not clear the old source folder: " + why + ". Close the programs using it and try again.");
                return false;
            }
            fs::rename(src, aside, ec);
        }
        // The submodules come below, once the reference is chosen.
        if (run({{git, "-c", "core.longpaths=true", "clone", m_repository, s}, utf8(root), env}) != 0)
        {
            fail("Downloading the source failed. Check the internet connection; see the log.");
            return false;
        }
        run({{git, "-C", s, "config", "core.longpaths", "true"}, {}, env});
    }
    else
    {
        setTask("Updating the source (" + shown + ")");
        if (run({{git, "-C", s, "fetch", "--tags", "--force", "origin"}, {}, env}) != 0)
        {
            fail("Downloading the update failed. Check the internet connection; see the log.");
            return false;
        }
    }
    // The release channel: the newest release this launcher can build.
    if (release)
    {
        std::string tooNew;
        const std::string tag = pickRelease(tooNew);
        if (tag.empty())
        {
            fail(tooNew.empty() ? "No release of the port was found; choose the development channel in Options."
                                : "Release " + tooNew + " needs a newer launcher: download it from the releases page.");
            return false;
        }
        if (!tooNew.empty())
            log("   " + tooNew + " needs a newer launcher; using " + tag);
        ref = tag;
    }
    const bool ok = !release ? run({{git, "-C", s, "checkout", "--force", "-B", "main", "origin/main"}, {}, env}) == 0
                             : run({{git, "-C", s, "checkout", "--force", ref}, {}, env}) == 0;
    bool subOk = true;
    if (ok)
    {
        const bool keepSubmodule = !fresh && !pinnedBefore.empty() && pinned() == pinnedBefore &&
                                   pathExists(pathFromUtf8(sub) / ".git");
        if (keepSubmodule)
            log("   the recompiler's commit did not change: its patched files are kept");
        else
        {
            // A new pinned commit: the patched files go back to git's
            // version (CMake applies the patches again on top).
            if (!fresh)
            {
                run({{git, "-C", sub, "checkout", "--", "."}, {}, env});
                run({{git, "-C", sub, "clean", "-fdq"}, {}, env});
            }
            subOk = run({{git, "-C", s, "submodule", "update", "--init", "--recursive", "--force"}, {}, env}) == 0;
        }
    }
    if (!ok || !subOk)
    {
        fail("Switching the source to " + ref + " failed; see the log.");
        return false;
    }
    if (release)
        setReleaseTag(ref);
    return linkGame();
}

// source/game -> ../game: the recompiler reads game/SLUS_216.61 from the
// source folder, the saves stay in the install folder's game/. Made after a
// download and checked again before each build.
bool Setup::linkGame()
{
    const fs::path root = pathFromUtf8(m_root);
    const fs::path src = root / "source";
    const fs::path link = src / "game";
    std::error_code ec;
    if (!fs::exists(link, ec))
    {
#ifdef _WIN32
        // A directory junction: no administrator rights needed (a symbolic
        // link would need them).
        const std::string comspec = envOr("ComSpec", "C:\\Windows\\System32\\cmd.exe");
        run({{comspec, "/d", "/c", "mklink", "/J", utf8(link), utf8(root / "game")}, {}, {}});
        // Without junctions (some file systems): a symbolic link, which
        // works with Windows' developer mode or as administrator.
        if (!fs::exists(link / "SLUS_216.61", ec))
            fs::create_directory_symlink(root / "game", link, ec);
#else
        fs::create_directory_symlink(root / "game", link, ec);
#endif
        if (!fs::exists(link / "SLUS_216.61", ec))
        {
            fail("Could not link " + utf8(link) + " to the game's files. The install folder needs a drive that "
                 "supports folder junctions (NTFS); choose a folder on an NTFS drive.");
            return false;
        }
    }
    return true;
}

bool Setup::stepBuild(bool clean)
{
    if (!linkGame())
        return false;
    const fs::path src = pathFromUtf8(m_root) / "source";
    const std::string b = buildFolder();
    std::error_code ec;
    if (clean)
    {
        setTask("Removing the old build");
        std::string why;
        if (!removeTree(pathFromUtf8(b), why))
        {
            fail("Removing the old build failed: " + why + ". Close the game and any window or program using that "
                 "folder, then try again.");
            return false;
        }
    }
    // A library CMake downloaded (out/build/.../_deps/<name>-src) whose .git
    // folder lost its HEAD can never update: CMake stops with "fatal: not a
    // git repository". Launchers before 634897e left such folders after
    // "Build again" (removeTree). They are downloaded again.
    {
        const fs::path deps = pathFromUtf8(b) / "_deps";
        std::vector<fs::path> broken;
        for (fs::directory_iterator it(deps, ec), end; !ec && it != end; it.increment(ec))
        {
            const std::string name = utf8(it->path().filename());
            std::error_code e;
            if (name.size() > 4 && name.compare(name.size() - 4, 4, "-src") == 0 && fs::is_directory(it->path() / ".git", e) &&
                !fs::exists(it->path() / ".git" / "HEAD", e))
                broken.push_back(it->path());
        }
        ec.clear();
        for (const fs::path &d : broken)
        {
            const std::string name = utf8(d.filename());
            const std::string base = name.substr(0, name.size() - 4);
            log("   " + base + ": its download is damaged, downloading it again");
            std::string why;
            if (!removeTree(d, why) || !removeTree(deps / (base + "-subbuild"), why) || !removeTree(deps / (base + "-build"), why))
            {
                fail("Removing a damaged download failed: " + why + ". Close any window or program using that folder, "
                     "then try again.");
                return false;
            }
        }
    }
    // How many compilers at once: the cores, but about 3 GB of memory each.
    const unsigned cores = std::max(1u, std::thread::hardware_concurrency());
    const unsigned jobs = std::max(1u, std::min(cores, unsigned(memoryGb() / 3.0)));
    const std::string jobsArg = std::to_string(jobs);
    log("   " + std::to_string(cores) + " cores, " + std::to_string(int(memoryGb() + 0.5)) + " GB: " + jobsArg + " compilers at once");
    const std::string git = gitPath();

    // Weights of the phases in the progress bar.
    struct Phase
    {
        const char *name;
        std::vector<std::string> args;
        float from, to;
    };
#ifdef _WIN32
    // The compiler's environment, from vcvars64.bat, given to every phase.
    const std::string vcvars = utf8(pathFromUtf8(m_vsPath) / "VC" / "Auxiliary" / "Build" / "vcvars64.bat");
    setTask("Preparing the compiler", 0.0f);
    const std::vector<std::pair<std::string, std::string>> compilerEnv = environmentAfter(vcvars);
    bool compilerReady = false; // vcvars64.bat sets VCToolsInstallDir and INCLUDE
    {
        bool tools = false, include = false;
        for (const auto &[k, v] : compilerEnv)
        {
            tools = tools || (_stricmp(k.c_str(), "VCToolsInstallDir") == 0 && !v.empty());
            include = include || (_stricmp(k.c_str(), "INCLUDE") == 0 && !v.empty());
        }
        compilerReady = tools && include;
    }
    if (!compilerReady)
    {
        fail("Could not prepare the compiler (" + vcvars + " failed). Repair Visual Studio Build Tools in "
             "\"Visual Studio Installer\", then press Build again.");
        return false;
    }
#endif
#ifdef _WIN32
    const std::string cmake = m_cmakePath;
#else
    const std::string cmake = "cmake";
#endif
    std::vector<std::string> configure = {cmake, "-S", utf8(src), "-B", b, "-G", "Ninja", "-DBEN10_BUILD_GAME=ON",
                                          "-DBEN10_BUILD_TESTS=OFF", "-DGIT_EXECUTABLE=" + git};
    if (!m_pythonPath.empty())
        configure.push_back("-DPython3_EXECUTABLE=" + m_pythonPath);
#ifdef _WIN32
    const std::string clang = utf8(pathFromUtf8(m_vsPath) / "VC" / "Tools" / "Llvm" / "x64" / "bin" / "clang-cl.exe");
    configure.push_back("-DCMAKE_BUILD_TYPE=Release");
    configure.push_back("-DCMAKE_C_COMPILER=" + clang);
    configure.push_back("-DCMAKE_CXX_COMPILER=" + clang);
    configure.push_back("-DCMAKE_MAKE_PROGRAM=" + m_ninjaPath);
    // MSVC's own linker (link.exe from the compiler's PATH), the one the
    // clang-cl builds so far were linked with (its /MAP format is the one
    // tools/perf/win_profile.py reads); CMake would otherwise pick lld-link
    // next to clang-cl.
    for (const auto &[k, v] : compilerEnv)
        if (_stricmp(k.c_str(), "PATH") == 0)
        {
            std::istringstream dirs(v);
            std::string dir;
            while (std::getline(dirs, dir, ';'))
            {
                std::error_code e;
                const fs::path link = pathFromUtf8(dir) / "link.exe";
                std::string lower = dir;
                std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char ch) { return char(std::tolower(ch)); });
                if (lower.find("\\msvc\\") != std::string::npos && fs::is_regular_file(link, e))
                {
                    configure.push_back("-DCMAKE_LINKER=" + utf8(link));
                    break;
                }
            }
        }
#else
    configure.push_back("-DCMAKE_BUILD_TYPE=" + envOr("BEN10_LAUNCHER_BUILD_TYPE", "Release"));
#endif
    // BEN10_LAUNCHER_CMAKE_ARGS: more configure arguments, space-separated
    // (tests: a quicker unoptimised build).
    {
        std::istringstream extra(envOr("BEN10_LAUNCHER_CMAKE_ARGS", ""));
        std::string a;
        while (extra >> a)
            configure.push_back(a);
    }
    const std::vector<Phase> phases = {
        {"Preparing the build", configure, 0.00f, 0.03f},
        {"Recompiling the game's code", {cmake, "--build", b, "--target", "ben10_codegen", "--", "-j", jobsArg}, 0.03f, 0.10f},
        {"Preparing the build", {cmake, "-S", utf8(src), "-B", b}, 0.10f, 0.12f},
        {"Compiling the game (this takes a while)", {cmake, "--build", b, "--target", "ben10_poe", "--", "-j", jobsArg}, 0.12f, 1.0f},
    };
    for (const Phase &p : phases)
    {
        setTask(p.name, p.from);
        Command cmd;
        cmd.args = p.args;
#ifdef _WIN32
        cmd.env = compilerEnv;
#endif
        const float from = p.from, to = p.to;
        const int code = run(cmd, [&](const std::string &line)
                             {
                                 float f;
                                 if (ninjaProgress(line, f))
                                 {
                                     std::lock_guard<std::mutex> lock(m_mutex);
                                     m_snap.progress = from + (to - from) * f;
                                 }
                             });
        if (code != 0)
        {
            fail(m_cancel ? "Cancelled." : std::string(p.name) + " failed. The log says why; it is also in logs/setup.log.");
            return false;
        }
    }
    m_builtCommit = headCommit();
    saveState();
    return true;
}

// logs/setup.log: this run's log, sealed for bug reports (log_seal.h).
// Written after Install, Update now and Build again.
void Setup::saveSetupLog()
{
    std::vector<std::string> lines;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        lines = m_log;
    }
    const fs::path file = pathFromUtf8(m_root) / "logs" / "setup.log";
    {
        std::ofstream f(file);
        // The first line tells the bug report relay what this file is
        // (tools/report-relay).
        f << "[launcher] Protector of Earth Recomp launcher " << LAUNCHER_VERSION << " setup log\n";
        for (const std::string &l : lines)
            f << l << "\n";
    }
    sealLog(m_root, utf8(file));
}

void Setup::installAll()
{
    post([this]
         {
             Snapshot s = current();
             const auto saveLog = [this] { saveSetupLog(); };
             if (!processorHasAvx2())
             {
                 fail("This PC's processor has no AVX2 instructions, which the game needs (processors from about 2015 on have them).");
                 saveLog();
                 return;
             }
             if (!s.discReady)
             {
                 if (s.discPath.empty() || !stepDisc(s.discPath))
                 {
                     if (s.discPath.empty())
                         fail("Choose your disc image (.iso) first.");
                     saveLog();
                     return;
                 }
             }
             if (s.readyMade && readyMadeWanted())
             {
                 stepProgram();
                 detect();
                 saveLog();
                 return;
             }
             if (s.readyMade) // it turned out to have none
             {
                 detect();
                 s = current();
             }
             if (!s.toolsReady)
             {
                 if (!stepTools())
                 {
                     saveLog();
                     return;
                 }
                 detect();
                 // A second pass: what the first one's installs did not
                 // bring (CMake and Ninja when Visual Studio came without them).
                 if (!current().toolsReady && stepTools())
                     detect();
                 if (!current().toolsReady)
                 {
                     fail("Some tools are still missing after the installation (the log says which). If Windows asked for "
                          "permission and it was refused, press Install again and allow it; otherwise restart the computer "
                          "and open the launcher again.");
                     saveLog();
                     return;
                 }
             }
             if (!current().sourceReady && !stepSource())
             {
                 saveLog();
                 return;
             }
             detect();
             if (!current().built && !stepBuild(false))
             {
                 saveLog();
                 return;
             }
             detect();
             saveLog();
         });
}

void Setup::update()
{
    post([this]
         {
             const bool finished = current().readyMade || (current().channel == "release" && m_manifestResult == Fetch::Ok);
             if (finished ? stepProgram() : stepSource() && stepBuild(false))
                 log("   updated");
             detect();
             saveSetupLog();
         });
}

void Setup::rebuild()
{
    post([this]
         {
             if (current().readyMade)
                 stepProgram();
             else if (stepSource())
                 stepBuild(true);
             detect();
             saveSetupLog();
         });
}

void Setup::setChannel(const std::string &channel)
{
    m_channelChosen = true;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snap.channel = channel;
        m_snap.wantedRef = channel == "release" ? m_releaseTag : "main";
    }
    saveState();
    refresh();
}

// The settings of a first start: the game's 16:9 widescreen mode at 60 fps,
// 3x resolution (1920x1344) with light anti-aliasing (SMAA), sharp textures, no
// anti-flicker blur, full colour, borderless fullscreen. The game itself
// (settings_file.cpp) starts with every option off, as on a PS2; the
// launcher writes this file once, when there is none, and never again:
// the in-game PC Settings screen and the player edit it from then on.
const char *const kFirstSettings =
    "# Protector of Earth Recomp: settings.\n"
    "# Written by the launcher at the first start. One option per line,\n"
    "# name = value; '#' starts a comment. In the game, \"PC Settings\" in the\n"
    "# pause and options menus changes most of these and saves them here.\n"
    "# Delete this file to get these settings back; comment a line out (#) for\n"
    "# the PS2's own behaviour. Other options: docs/01-building.md.\n"
    "\n"
    "# The game's own 16:9 widescreen mode.\n"
    "widescreen = 1\n"
    "\n"
    "# Skip the five logo movies at boot (1); the story movies still play.\n"
    "# skip_intro = 1\n"
    "\n"
    "# 60 frames per second in the levels (30 when the PC cannot keep up).\n"
    "fps60 = 1\n"
    "\n"
    "# Resolution as a multiple of the PS2's 640x448 (3 is 1920x1344), or screen.\n"
    "scale = 3\n"
    "\n"
    "# Anti-aliasing: smaa smooths the edges of the picture (light), 1 is off;\n"
    "# 2 and 4 draw 4 and 16 times the pixels and average them (much GPU work).\n"
    "antialiasing = smaa\n"
    "\n"
    "# Sharper textures at a higher resolution.\n"
    "mip_bias = auto\n"
    "\n"
    "# No anti-flicker blur, full colour.\n"
    "no_flicker_blur = 1\n"
    "full_colour = 1\n"
    "\n"
    "# Fast VU math is on (faster effect-heavy scenes; results may differ\n"
    "# slightly from the PS2's): 0 here is the exact PS2 math.\n"
    "# fast_vu_math = 0\n"
    "\n"
    "# Borderless fullscreen (F11 switches to a window).\n"
    "fullscreen = 1\n"
    "# window = 1920x1080\n"
    "\n"
    "# A second gamepad as player 2's controller (co-op).\n"
    "# player2 = 1\n"
    "\n"
    "# Controller vibration (on by default; 0 turns it off).\n"
    "# vibration = 0\n"
    "\n"
    "# Wait for the display's refresh (on by default; 0: lower latency, may tear).\n"
    "# vsync = 0\n";

bool Setup::sessionToSeal()
{
    std::lock_guard<std::mutex> lock(m_sealMutex);
    return !m_gameLog.empty();
}

bool Setup::ensureSettingsFile()
{
    const fs::path settings = pathFromUtf8(m_root) / "ben10_poe.ini";
    std::error_code ec;
    if (fs::exists(settings, ec))
        return true;
    fs::create_directories(settings.parent_path(), ec);
    std::ofstream f(settings, std::ios::binary);
    f << kFirstSettings;
    log(f ? "== First start: wrote " + utf8(settings) + " (widescreen, 60 fps, 3x resolution, fullscreen)"
          : "note: could not write " + utf8(settings) + "; the game starts with its own defaults");
    return bool(f);
}

bool Setup::play()
{
    if (m_game.alive())
        return true;
    const fs::path root = pathFromUtf8(m_root);
    const fs::path settings = root / "ben10_poe.ini";
    ensureSettingsFile();
    // One log per session, the newest 10 kept.
    std::error_code ec;
    std::vector<fs::path> old;
    for (const fs::path &e : folderEntries(root / "logs"))
        if (utf8(e.filename()).rfind("game-", 0) == 0 && e.extension() == ".log")
            old.push_back(e);
    std::sort(old.begin(), old.end());
    while (old.size() >= 10)
    {
        fs::path seal = old.front();
        seal += ".seal";
        fs::remove(old.front(), ec);
        fs::remove(seal, ec);
        old.erase(old.begin());
    }
    char stamp[32];
    const std::time_t now = std::time(nullptr);
    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", std::localtime(&now));
    const std::string logFile = utf8(root / "logs" / (std::string("game-") + stamp + ".log"));
    Command cmd{{executablePath(), utf8(root / "game" / "SLUS_216.61")},
                m_root,
                {{"BEN10_SETTINGS", utf8(settings)}}};
    if (!m_game.start(cmd, logFile))
    {
        fail(m_game.error());
        return false;
    }
    m_gameStarted = std::time(nullptr);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_snap.error.clear();
    }
    {
        std::lock_guard<std::mutex> lock(m_sealMutex);
        m_gameLog = logFile;
    }
    log("== The game started; its log: " + logFile);
    return true;
}

} // namespace launcher
