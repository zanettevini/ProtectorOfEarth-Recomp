// process.cpp: see process.h.

#include "process.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <map>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#else
#include <csignal>
#include <fcntl.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;
#endif

namespace fs = std::filesystem;

namespace launcher
{

namespace
{
// Splits a stream of output bytes into lines ("\n", "\r\n" or a lone "\r").
class LineSplitter
{
public:
    explicit LineSplitter(const std::function<void(const std::string &)> &onLine) : m_onLine(onLine) {}
    void feed(const char *p, size_t n)
    {
        for (size_t i = 0; i < n; ++i)
        {
            const char c = p[i];
            if (c == '\n' || c == '\r')
            {
                if (!m_line.empty())
                    m_onLine(m_line);
                m_line.clear();
            }
            else
                m_line += c;
        }
    }
    void flush()
    {
        if (!m_line.empty())
            m_onLine(m_line);
        m_line.clear();
    }

private:
    const std::function<void(const std::string &)> &m_onLine;
    std::string m_line;
};
} // namespace

#ifdef _WIN32

namespace
{
std::wstring widen(const std::string &s)
{
    if (s.empty())
        return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
    std::wstring w(size_t(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), w.data(), n);
    return w;
}

std::string narrow(const std::wstring &w)
{
    if (w.empty())
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), int(w.size()), s.data(), n, nullptr, nullptr);
    return s;
}

// One argument quoted the way CommandLineToArgvW reads it back.
std::wstring quoteArg(const std::wstring &a)
{
    if (!a.empty() && a.find_first_of(L" \t\"") == std::wstring::npos)
        return a;
    std::wstring out = L"\"";
    size_t backslashes = 0;
    for (wchar_t c : a)
    {
        if (c == L'\\')
            ++backslashes;
        else if (c == L'"')
        {
            out.append(backslashes * 2 + 1, L'\\');
            out += c;
            backslashes = 0;
        }
        else
        {
            out.append(backslashes, L'\\');
            out += c;
            backslashes = 0;
        }
    }
    out.append(backslashes * 2, L'\\');
    out += L'"';
    return out;
}

std::wstring commandLine(const Command &cmd)
{
    std::wstring line;
    for (const std::string &a : cmd.args)
    {
        if (!line.empty())
            line += L' ';
        line += quoteArg(widen(a));
    }
    return line;
}

// The launcher's environment with cmd.env applied, as CreateProcessW wants
// it (sorted, case-insensitive names, double-NUL-terminated).
std::wstring environmentBlock(const Command &cmd)
{
    struct Less
    {
        bool operator()(const std::wstring &a, const std::wstring &b) const { return _wcsicmp(a.c_str(), b.c_str()) < 0; }
    };
    std::map<std::wstring, std::wstring, Less> vars;
    if (wchar_t *block = GetEnvironmentStringsW())
    {
        for (const wchar_t *p = block; *p != L'\0'; p += wcslen(p) + 1)
        {
            const std::wstring entry = p;
            const size_t eq = entry.find(L'=', 1); // "=C:=C:\..." entries start with '='
            if (eq != std::wstring::npos)
                vars[entry.substr(0, eq)] = entry.substr(eq + 1);
        }
        FreeEnvironmentStringsW(block);
    }
    for (const auto &[k, v] : cmd.env)
        vars[widen(k)] = widen(v);
    std::wstring out;
    for (const auto &[k, v] : vars)
    {
        out += k;
        out += L'=';
        out += v;
        out += L'\0';
    }
    out += L'\0';
    return out;
}

// The program as CreateProcessW needs it: a full path (it does not search
// the PATH given in the child's environment, only the launcher's).
std::wstring programPath(const Command &cmd)
{
    const std::string &p = cmd.args[0];
    if (p.find_first_of("\\/") != std::string::npos)
        return widen(p);
    for (const auto &[k, v] : cmd.env)
        if (_stricmp(k.c_str(), "PATH") == 0)
        {
            size_t start = 0;
            while (start <= v.size())
            {
                const size_t end = v.find(';', start);
                const std::string dir = v.substr(start, end == std::string::npos ? std::string::npos : end - start);
                for (const char *ext : {"", ".exe", ".cmd", ".bat"})
                {
                    std::error_code ec;
                    const fs::path candidate = pathFromUtf8(dir) / pathFromUtf8(p + ext);
                    if (!dir.empty() && fs::is_regular_file(candidate, ec))
                        return candidate.wstring();
                }
                if (end == std::string::npos)
                    break;
                start = end + 1;
            }
        }
    return widen(findInPath(p).empty() ? p : findInPath(p));
}
} // namespace

int runCommand(const Command &cmd, const std::function<void(const std::string &)> &onLine, const std::atomic<bool> *cancel)
{
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE readEnd = nullptr, writeEnd = nullptr;
    if (!CreatePipe(&readEnd, &writeEnd, &sa, 0))
    {
        onLine("Could not create a pipe.");
        return -1;
    }
    SetHandleInformation(readEnd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = writeEnd;
    si.hStdError = writeEnd;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    const std::wstring program = programPath(cmd);
    std::wstring line = commandLine(cmd);
    // .bat/.cmd files run through cmd.exe.
    const bool batch = program.size() > 4 && (_wcsicmp(program.c_str() + program.size() - 4, L".bat") == 0 ||
                                              _wcsicmp(program.c_str() + program.size() - 4, L".cmd") == 0);
    std::wstring app = program;
    if (batch)
    {
        // cmd.exe /d /s /c ""script" args": /s strips the outer quotes only.
        wchar_t comspec[MAX_PATH] = L"C:\\Windows\\System32\\cmd.exe";
        GetEnvironmentVariableW(L"ComSpec", comspec, MAX_PATH);
        app = comspec;
        std::wstring rest;
        for (size_t i = 1; i < cmd.args.size(); ++i)
            rest += L" " + quoteArg(widen(cmd.args[i]));
        line = quoteArg(app) + L" /d /s /c \"" + quoteArg(program) + rest + L"\"";
    }
    std::wstring env = environmentBlock(cmd);
    const std::wstring cwd = widen(cmd.cwd);
    // A job holds the program and everything it starts (cmake -> ninja ->
    // the compilers): Cancel ends them all, and so does the launcher closing.
    HANDLE job = CreateJobObjectW(nullptr, nullptr);
    if (job)
    {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
    }
    const BOOL ok = CreateProcessW(app.c_str(), line.data(), nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT | CREATE_SUSPENDED, env.data(),
                                   cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
    CloseHandle(writeEnd);
    if (!ok)
    {
        const DWORD error = GetLastError();
        CloseHandle(readEnd);
        if (job)
            CloseHandle(job);
        onLine("Could not start " + cmd.args[0] + " (error " + std::to_string(error) + ").");
        return -1;
    }
    if (job && !AssignProcessToJobObject(job, pi.hProcess))
    {
        CloseHandle(job); // (inside another job that forbids nesting: no tree kill)
        job = nullptr;
    }
    ResumeThread(pi.hThread);
    LineSplitter split(onLine);
    char buf[4096];
    for (;;)
    {
        DWORD avail = 0;
        if (!PeekNamedPipe(readEnd, nullptr, 0, nullptr, &avail, nullptr))
            break; // the pipe closed: the program ended
        if (avail == 0)
        {
            if (cancel && cancel->load())
            {
                if (job)
                    TerminateJobObject(job, 1);
                else
                    TerminateProcess(pi.hProcess, 1);
            }
            if (WaitForSingleObject(pi.hProcess, 50) == WAIT_OBJECT_0)
            {
                // Read what is left.
                DWORD n = 0;
                while (PeekNamedPipe(readEnd, nullptr, 0, nullptr, &avail, nullptr) && avail > 0 &&
                       ReadFile(readEnd, buf, std::min<DWORD>(avail, sizeof(buf)), &n, nullptr) && n > 0)
                    split.feed(buf, n);
                break;
            }
            continue;
        }
        DWORD n = 0;
        if (!ReadFile(readEnd, buf, std::min<DWORD>(avail, sizeof(buf)), &n, nullptr) || n == 0)
            break;
        split.feed(buf, n);
    }
    split.flush();
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    CloseHandle(readEnd);
    if (job)
        CloseHandle(job); // ends whatever the program left running
    return int(code);
}

std::vector<std::pair<std::string, std::string>> environmentAfter(const std::string &batchFile,
                                                                  const std::vector<std::string> &batchArgs)
{
    std::vector<std::pair<std::string, std::string>> vars;
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE readEnd = nullptr, writeEnd = nullptr;
    if (!CreatePipe(&readEnd, &writeEnd, &sa, 0))
        return vars;
    SetHandleInformation(readEnd, HANDLE_FLAG_INHERIT, 0);
    wchar_t comspec[MAX_PATH] = L"C:\\Windows\\System32\\cmd.exe";
    GetEnvironmentVariableW(L"ComSpec", comspec, MAX_PATH);
    // cmd /u: internal commands (set) write UTF-16 to the pipe. The batch
    // file's own output goes to nul. "&", not "&&": some vcvars versions end
    // with a non-zero errorlevel after a successful set-up; the caller
    // checks the variables it needs instead.
    std::wstring args;
    for (const std::string &a : batchArgs)
        args += L" " + quoteArg(widen(a));
    std::wstring line = quoteArg(comspec) + L" /d /u /s /c \"call " + quoteArg(widen(batchFile)) + args +
                        L" >nul 2>&1 & set\"";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = writeEnd;
    si.hStdError = writeEnd;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(comspec, line.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    CloseHandle(writeEnd);
    if (!ok)
    {
        CloseHandle(readEnd);
        return vars;
    }
    std::string bytes;
    char buf[4096];
    DWORD n = 0;
    while (ReadFile(readEnd, buf, sizeof(buf), &n, nullptr) && n > 0)
        bytes.append(buf, n);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    CloseHandle(readEnd);
    (void)code; // the variables tell (see the header)
    std::wstring text(bytes.size() / 2, L'\0');
    std::memcpy(text.data(), bytes.data(), text.size() * 2);
    size_t start = 0;
    while (start < text.size())
    {
        size_t end = text.find_first_of(L"\r\n", start);
        if (end == std::wstring::npos)
            end = text.size();
        const std::wstring entry = text.substr(start, end - start);
        const size_t eq = entry.find(L'=', 1);
        if (eq != std::wstring::npos)
            vars.emplace_back(narrow(entry.substr(0, eq)), narrow(entry.substr(eq + 1)));
        start = end + 1;
    }
    return vars;
}

Running::~Running()
{
    if (m_process)
        CloseHandle(m_process);
}

bool Running::start(const Command &cmd, const std::string &logFile)
{
    SECURITY_ATTRIBUTES sa{sizeof(sa), nullptr, TRUE};
    HANDLE log = CreateFileW(widen(logFile).c_str(), FILE_APPEND_DATA, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                             OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (log == INVALID_HANDLE_VALUE)
    {
        m_error = "Could not open the log file " + logFile;
        return false;
    }
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = log;
    si.hStdError = log;
    PROCESS_INFORMATION pi{};
    std::wstring line = commandLine(cmd);
    std::wstring env = environmentBlock(cmd);
    const std::wstring program = programPath(cmd);
    const std::wstring cwd = widen(cmd.cwd);
    const BOOL ok = CreateProcessW(program.c_str(), line.data(), nullptr, nullptr, TRUE,
                                   CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT, env.data(),
                                   cwd.empty() ? nullptr : cwd.c_str(), &si, &pi);
    CloseHandle(log);
    if (!ok)
    {
        m_error = "Could not start the game (error " + std::to_string(GetLastError()) + ").";
        return false;
    }
    CloseHandle(pi.hThread);
    m_process = pi.hProcess;
    return true;
}

bool Running::alive()
{
    if (!m_process)
        return false;
    if (WaitForSingleObject(m_process, 0) == WAIT_TIMEOUT)
        return true;
    DWORD code = 0;
    GetExitCodeProcess(m_process, &code);
    m_exit = int(code);
    CloseHandle(m_process);
    m_process = nullptr;
    return false;
}

std::string executableFolder()
{
    std::wstring buf(32768, L'\0');
    const DWORD n = GetModuleFileNameW(nullptr, buf.data(), DWORD(buf.size()));
    buf.resize(n);
    return narrow(fs::path(buf).parent_path().wstring());
}

std::string findInPath(const std::string &name)
{
    wchar_t found[MAX_PATH];
    // (longer than the buffer: the length is returned and nothing written)
    const DWORD n = SearchPathW(nullptr, widen(name).c_str(), L".exe", MAX_PATH, found, nullptr);
    if (n > 0 && n < MAX_PATH)
        return narrow(found);
    return {};
}

void openWithSystem(const std::string &pathOrUrl)
{
    ShellExecuteW(nullptr, L"open", widen(pathOrUrl).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

#else // POSIX

namespace
{
// The child's environment: the launcher's with cmd.env applied.
std::vector<std::string> childEnvironment(const Command &cmd)
{
    std::map<std::string, std::string> vars;
    for (char **e = environ; *e; ++e)
    {
        const std::string entry = *e;
        const size_t eq = entry.find('=');
        if (eq != std::string::npos)
            vars[entry.substr(0, eq)] = entry.substr(eq + 1);
    }
    for (const auto &[k, v] : cmd.env)
        vars[k] = v;
    std::vector<std::string> out;
    for (const auto &[k, v] : vars)
        out.push_back(k + "=" + v);
    return out;
}

// fork + exec with stdout/stderr on fd. Returns the pid, or -1.
pid_t spawn(const Command &cmd, int fd)
{
    std::vector<std::string> env = childEnvironment(cmd);
    std::string path;
    for (const auto &[k, v] : cmd.env)
        if (k == "PATH")
            path = v;
    const pid_t pid = fork();
    if (pid != 0)
        return pid;
    // Child, in a process group of its own (Cancel ends the whole group).
    setpgid(0, 0);
    dup2(fd, 1);
    dup2(fd, 2);
    if (!cmd.cwd.empty() && chdir(cmd.cwd.c_str()) != 0)
        _exit(127);
    if (!path.empty())
        setenv("PATH", path.c_str(), 1); // for execvp's search
    std::vector<char *> argv, envp;
    for (const std::string &a : cmd.args)
        argv.push_back(const_cast<char *>(a.c_str()));
    argv.push_back(nullptr);
    for (std::string &e : env)
        envp.push_back(e.data());
    envp.push_back(nullptr);
    execvpe(argv[0], argv.data(), envp.data());
    std::fprintf(stderr, "Could not start %s\n", argv[0]);
    _exit(127);
}
} // namespace

int runCommand(const Command &cmd, const std::function<void(const std::string &)> &onLine, const std::atomic<bool> *cancel)
{
    int fds[2];
    if (pipe(fds) != 0)
    {
        onLine("Could not create a pipe.");
        return -1;
    }
    const pid_t pid = spawn(cmd, fds[1]);
    close(fds[1]);
    if (pid < 0)
    {
        close(fds[0]);
        onLine("Could not start " + cmd.args[0]);
        return -1;
    }
    fcntl(fds[0], F_SETFL, fcntl(fds[0], F_GETFL) | O_NONBLOCK);
    LineSplitter split(onLine);
    char buf[4096];
    for (;;)
    {
        const ssize_t n = read(fds[0], buf, sizeof(buf));
        if (n > 0)
        {
            split.feed(buf, size_t(n));
            continue;
        }
        if (n == 0)
            break; // closed
        if (cancel && cancel->load())
            kill(-pid, SIGTERM);
        usleep(20000);
    }
    split.flush();
    close(fds[0]);
    int status = 0;
    waitpid(pid, &status, 0);
    return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

Running::~Running() = default;

bool Running::start(const Command &cmd, const std::string &logFile)
{
    const int fd = open(logFile.c_str(), O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0)
    {
        m_error = "Could not open the log file " + logFile;
        return false;
    }
    m_pid = spawn(cmd, fd);
    close(fd);
    if (m_pid < 0)
    {
        m_error = "Could not start the game.";
        return false;
    }
    return true;
}

bool Running::alive()
{
    if (m_pid < 0)
        return false;
    int status = 0;
    if (waitpid(m_pid, &status, WNOHANG) == 0)
        return true;
    m_exit = WIFEXITED(status) ? WEXITSTATUS(status) : 1;
    m_pid = -1;
    return false;
}

std::string executableFolder()
{
    std::error_code ec;
    const fs::path p = fs::read_symlink("/proc/self/exe", ec);
    return ec ? std::string(".") : p.parent_path().string();
}

std::string findInPath(const std::string &name)
{
    const char *path = std::getenv("PATH");
    if (!path)
        return {};
    std::string all = path;
    size_t start = 0;
    while (start <= all.size())
    {
        const size_t end = all.find(':', start);
        const std::string dir = all.substr(start, end == std::string::npos ? std::string::npos : end - start);
        const std::string candidate = (dir.empty() ? "." : dir) + "/" + name;
        if (access(candidate.c_str(), X_OK) == 0)
            return candidate;
        if (end == std::string::npos)
            break;
        start = end + 1;
    }
    return {};
}

void openWithSystem(const std::string &pathOrUrl)
{
    if (fork() == 0)
    {
        execlp("xdg-open", "xdg-open", pathOrUrl.c_str(), static_cast<char *>(nullptr));
        _exit(127);
    }
}

#endif

std::vector<fs::path> folderEntries(const fs::path &folder)
{
    std::error_code ec;
    std::vector<fs::path> entries;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
        entries.push_back(it->path());
    return entries;
}

} // namespace launcher
