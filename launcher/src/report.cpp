// report.cpp: see report.h.

#include "report.h"
#include "process.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <sstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/utsname.h>
#endif

namespace fs = std::filesystem;

namespace launcher
{
namespace
{
// A report is at most 25 MB (the relay's limit): a longer log keeps its
// first 4 MB and its last 16 MB, where a crash or freeze shows.
constexpr uintmax_t kMaxLog = 22u * 1024u * 1024u;
constexpr size_t kKeepHead = 4u * 1024u * 1024u;
constexpr size_t kKeepTail = 16u * 1024u * 1024u;

bool startsWith(const std::string &s, const char *prefix)
{
    return s.rfind(prefix, 0) == 0;
}

bool endsWith(const std::string &s, const std::string &suffix)
{
    return s.size() >= suffix.size() && s.compare(s.size() - suffix.size(), suffix.size(), suffix) == 0;
}

// "game-20261219-003720.log" -> the local time it names (0: not that form).
std::time_t stampTime(const std::string &name, std::string &shown)
{
    int y, mo, d, h, mi, se;
    if (std::sscanf(name.c_str(), "game-%4d%2d%2d-%2d%2d%2d.log", &y, &mo, &d, &h, &mi, &se) != 6)
        return 0;
    char text[32];
    std::snprintf(text, sizeof(text), "%04d-%02d-%02d %02d:%02d", y, mo, d, h, mi);
    shown = text;
    std::tm tm{};
    tm.tm_year = y - 1900;
    tm.tm_mon = mo - 1;
    tm.tm_mday = d;
    tm.tm_hour = h;
    tm.tm_min = mi;
    tm.tm_sec = se;
    tm.tm_isdst = -1;
    return std::mktime(&tm);
}

// A level section's first line: "[HOOVER DAM] level 14 starts" or
// "[MAP] starts" (the game's log, findings/61). Returns the name or "".
std::string levelStart(const std::string &line)
{
    if (line.size() < 10 || line[0] != '[' || !endsWith(line, " starts"))
        return {};
    const size_t close = line.find(']');
    if (close == std::string::npos || close < 2)
        return {};
    const std::string rest = line.substr(close + 1);
    if (rest != " starts" && !(startsWith(rest, " level ") && rest.size() <= 18))
        return {};
    return line.substr(1, close - 1);
}

void addProblem(Session &s, const std::string &what)
{
    if (std::find(s.problems.begin(), s.problems.end(), what) == s.problems.end())
        s.problems.push_back(what);
}

void readLog(Session &s)
{
    std::ifstream f(pathFromUtf8(s.path), std::ios::binary);
    std::string line;
    int lineNo = 0;
    while (std::getline(f, line))
    {
        if (!line.empty() && line.back() == '\r')
            line.pop_back();
        ++lineNo;
        if (lineNo <= 50 && startsWith(line, "[version] "))
            s.version = line.substr(10);
        if (line.empty() || line[0] != '[')
        {
            if (startsWith(line, "Error during program execution"))
                addProblem(s, "fatal error");
            continue;
        }
        const std::string level = levelStart(line);
        if (!level.empty())
        {
            if (s.levels.empty() || s.levels.back() != level)
                s.levels.push_back(level);
            continue;
        }
        if (startsWith(line, "[hang] the game has stopped"))
            addProblem(s, "freeze");
        else if (startsWith(line, "[main] fatal exception"))
            addProblem(s, "fatal error");
        else if (startsWith(line, "[heap] sbrk refused"))
            addProblem(s, "game memory full");
        else if (line.find("VK_ERROR_DEVICE_LOST") != std::string::npos)
            addProblem(s, "GPU device lost");
    }
}

std::string readFile(const fs::path &p)
{
    std::ifstream f(p, std::ios::binary);
    std::ostringstream text;
    text << f.rdbuf();
    return text.str();
}

bool writeFile(const fs::path &p, const std::string &text)
{
    std::ofstream f(p, std::ios::binary);
    f << text;
    return bool(f);
}

#ifdef _WIN32
std::string fromWide(const wchar_t *w)
{
    if (!w || !*w)
        return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, nullptr, 0, nullptr, nullptr);
    std::string s(size_t(n > 0 ? n - 1 : 0), '\0');
    if (n > 1)
        WideCharToMultiByte(CP_UTF8, 0, w, -1, s.data(), n, nullptr, nullptr);
    return s;
}
#endif

std::string userFolder()
{
#ifdef _WIN32
    return fromWide(_wgetenv(L"USERPROFILE"));
#else
    const char *home = std::getenv("HOME");
    return home ? home : "";
#endif
}

// Replaces every `from` in `text`, ASCII letters in any case.
void replaceNoCase(std::string &text, const std::string &from, const std::string &to)
{
    if (from.empty())
        return;
    const auto lower = [](unsigned char c) { return char(std::tolower(c)); };
    std::string low(text.size(), '\0');
    std::transform(text.begin(), text.end(), low.begin(), lower);
    std::string key(from.size(), '\0');
    std::transform(from.begin(), from.end(), key.begin(), lower);
    std::string out;
    out.reserve(text.size());
    size_t at = 0;
    for (size_t hit = low.find(key); hit != std::string::npos; hit = low.find(key, at))
    {
        out.append(text, at, hit - at);
        out += to;
        at = hit + key.size();
    }
    out.append(text, at, std::string::npos);
    text.swap(out);
}

std::string nowStamp()
{
    char stamp[32];
    const std::time_t now = std::time(nullptr);
    std::strftime(stamp, sizeof(stamp), "%Y%m%d-%H%M%S", std::localtime(&now));
    return stamp;
}

std::string curlPath()
{
#ifdef _WIN32
    // Windows 10 (1803) and 11 have curl.exe in System32.
    wchar_t dir[MAX_PATH];
    const UINT n = GetSystemDirectoryW(dir, MAX_PATH);
    if (n > 0 && n < MAX_PATH)
    {
        const fs::path p = fs::path(dir) / L"curl.exe";
        if (pathExists(p))
            return utf8(p);
    }
#endif
    return findInPath("curl");
}

// The value of "key":"..." in a small JSON answer ("" if absent).
std::string jsonString(const std::string &json, const std::string &key)
{
    const std::string marker = "\"" + key + "\":\"";
    const size_t at = json.find(marker);
    if (at == std::string::npos)
        return {};
    std::string value;
    for (size_t i = at + marker.size(); i < json.size() && json[i] != '"'; ++i)
        value.push_back(json[i] == '\\' && i + 1 < json.size() ? json[++i] : json[i]);
    return value;
}
} // namespace

std::vector<Session> listSessions(const std::string &logsFolder)
{
    std::vector<Session> sessions;
    std::error_code ec;
    const std::string root = utf8(pathFromUtf8(logsFolder).parent_path()); // the install folder (seal.key)
    std::error_code listing;
    for (fs::directory_iterator it(pathFromUtf8(logsFolder), listing), end; !listing && it != end; it.increment(listing))
    {
        const fs::directory_entry &e = *it;
        const std::string name = utf8(e.path().filename());
        if (!startsWith(name, "game-") || !endsWith(name, ".log") || !e.is_regular_file(ec))
            continue;
        Session s;
        s.path = utf8(e.path());
        s.fileName = name;
        s.bytes = e.file_size(ec);
        const std::time_t start = stampTime(name, s.started);
        if (s.started.empty())
            s.started = name;
        const auto changed = e.last_write_time(ec);
        if (!ec && start != 0)
        {
            // The file clock to the system clock, without C++20's clock_cast.
            const auto sys = std::chrono::system_clock::now() +
                             std::chrono::duration_cast<std::chrono::system_clock::duration>(changed - fs::file_time_type::clock::now());
            s.seconds = long(std::chrono::system_clock::to_time_t(sys) - start);
            if (s.seconds < 0)
                s.seconds = -1;
        }
        s.sortKey = name.substr(5, 15);
        s.seal = checkSeal(root, s.path);
        readLog(s);
        sessions.push_back(std::move(s));
    }
    // The launcher's last install or build: for a setup that failed.
    const fs::path setupLog = pathFromUtf8(logsFolder) / "setup.log";
    if (fs::is_regular_file(setupLog, ec))
    {
        Session s;
        s.path = utf8(setupLog);
        s.fileName = "setup.log";
        s.setupLog = true;
        s.seal = checkSeal(root, s.path);
        s.bytes = fs::file_size(setupLog, ec);
        const auto changed = fs::last_write_time(setupLog, ec);
        const auto sys = std::chrono::system_clock::now() +
                         std::chrono::duration_cast<std::chrono::system_clock::duration>(changed - fs::file_time_type::clock::now());
        const std::time_t when = std::chrono::system_clock::to_time_t(sys);
        char text[32];
        std::strftime(text, sizeof(text), "%Y-%m-%d %H:%M", std::localtime(&when));
        s.started = text;
        std::strftime(text, sizeof(text), "%Y%m%d-%H%M%S", std::localtime(&when));
        s.sortKey = text;
        std::ifstream f(setupLog, std::ios::binary);
        std::string line;
        while (std::getline(f, line))
            if (startsWith(line, "FAILED") || line.find(": error") != std::string::npos || line.find(" failed.") != std::string::npos)
                addProblem(s, "the setup failed");
        sessions.push_back(std::move(s));
    }
    std::sort(sessions.begin(), sessions.end(), [](const Session &a, const Session &b) { return a.sortKey > b.sortKey; });
    return sessions;
}

std::string sealProblem(const Session &s)
{
    switch (s.seal)
    {
    case SealState::Valid:
        return {};
    case SealState::Changed:
        return "this log was changed after the session ended, so it cannot be sent";
    case SealState::Missing:
        break;
    }
    return "this log was not sealed when the session ended (an older launcher, or the launcher was stopped "
           "before the game), so it cannot be sent";
}

std::string levelsText(const Session &s, size_t max)
{
    if (s.setupLog)
        return "the launcher's last install or build";
    if (s.levels.empty())
        return "no level reached";
    std::string text;
    for (size_t i = 0; i < s.levels.size() && i < max; ++i)
        text += (i ? " > " : "") + s.levels[i];
    if (s.levels.size() > max)
        text += " > ...";
    return text;
}

std::string durationText(long seconds)
{
    if (seconds < 0)
        return "?";
    char text[32];
    if (seconds < 60)
        std::snprintf(text, sizeof(text), "%ld s", seconds);
    else if (seconds < 3600)
        std::snprintf(text, sizeof(text), "%ld min", seconds / 60);
    else
        std::snprintf(text, sizeof(text), "%ld h %02ld min", seconds / 3600, (seconds / 60) % 60);
    return text;
}

std::string anonymize(const std::string &text)
{
    std::string out = text;
    std::string profile = userFolder();
    while (!profile.empty() && (profile.back() == '\\' || profile.back() == '/'))
        profile.pop_back();
    if (profile.size() < 4) // "/", "C:" ...: nothing that names anyone
        return out;
    std::string forward = profile, back = profile;
    std::replace(forward.begin(), forward.end(), '\\', '/');
    std::replace(back.begin(), back.end(), '/', '\\');
    replaceNoCase(out, back, "%USERPROFILE%");
    replaceNoCase(out, forward, "%USERPROFILE%");
    return out;
}

std::string systemVersion()
{
#ifdef _WIN32
    // RtlGetVersion tells the real version (GetVersionEx lies without a
    // manifest).
    using RtlGetVersionFn = LONG(WINAPI *)(OSVERSIONINFOW *);
    OSVERSIONINFOW info{};
    info.dwOSVersionInfoSize = sizeof(info);
    if (HMODULE ntdll = GetModuleHandleW(L"ntdll.dll"))
        if (auto get = reinterpret_cast<RtlGetVersionFn>(reinterpret_cast<void *>(GetProcAddress(ntdll, "RtlGetVersion"))))
            if (get(&info) == 0)
                return "Windows " + std::to_string(info.dwMajorVersion) + "." + std::to_string(info.dwMinorVersion) + "." +
                       std::to_string(info.dwBuildNumber) + (info.dwBuildNumber >= 22000 ? " (Windows 11)" : "");
    return "Windows";
#else
    utsname u{};
    if (uname(&u) == 0)
        return std::string(u.sysname) + " " + u.release + " " + u.machine;
    return "Unknown system";
#endif
}

ReportSender::~ReportSender()
{
    if (m_thread.joinable())
        m_thread.join();
}

void ReportSender::start(const ReportInput &input)
{
    if (m_state == State::Sending)
        return;
    if (m_thread.joinable())
        m_thread.join();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_id.clear();
        m_error.clear();
        m_folder.clear();
    }
    m_state = State::Sending;
    m_thread = std::thread(&ReportSender::run, this, input);
}

std::string ReportSender::id()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_id;
}

std::string ReportSender::error()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_error;
}

std::string ReportSender::folder()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_folder;
}

void ReportSender::reset()
{
    if (m_state != State::Sending)
        m_state = State::Idle;
}

void ReportSender::run(ReportInput in)
{
    const auto finish = [&](State state, const std::string &error, const std::string &id = {})
    {
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_error = error;
            m_id = id;
        }
        m_state = state;
    };

    // 0. The log must be as the game (or the launcher) left it: checked
    // again here, it may have changed since the window listed it.
    {
        Session now = in.session;
        now.seal = checkSeal(utf8(pathFromUtf8(in.session.path).parent_path().parent_path()), in.session.path);
        if (now.seal != SealState::Valid)
        {
            const std::string why = sealProblem(now);
            finish(State::Refused, std::string(1, char(std::toupper(static_cast<unsigned char>(why[0])))) + why.substr(1) + ".");
            return;
        }
    }

    // 1. The report's files, in reports/report-<time>/.
    std::error_code ec;
    fs::path dir = pathFromUtf8(in.reportsFolder) / ("report-" + nowStamp());
    for (int n = 2; fs::exists(dir, ec); ++n) // two reports in one second
        dir = pathFromUtf8(in.reportsFolder) / ("report-" + nowStamp() + "-" + std::to_string(n));
    fs::create_directories(dir, ec);
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_folder = utf8(dir);
    }
    std::string log = anonymize(readFile(pathFromUtf8(in.session.path)));
    if (log.size() > kMaxLog)
        log = log.substr(0, kKeepHead) + "\n\n[... the middle of the log was left out: it is longer than 22 MB ...]\n\n" +
              log.substr(log.size() - kKeepTail);
    const bool settings = in.includeSettings && fs::exists(pathFromUtf8(in.settingsFile), ec);
    const std::string levels = levelsText(in.session, 30);
    std::string problems;
    for (const std::string &p : in.session.problems)
        problems += (problems.empty() ? "" : ", ") + p;
    const std::string description = anonymize(in.description);
    const std::string contact = anonymize(in.contact);
    // Every value goes in a file: curl reads it from there ("name=<file"),
    // so no text the player typed (accents, quotes) is on the command line.
    const std::vector<std::pair<std::string, std::string>> fields = {
        {"description", description},
        {"contact", contact},
        {"session", in.session.fileName},
        {"game_version", in.session.version.empty() ? "unknown" : in.session.version},
        {"launcher_version", in.launcherVersion},
        {"os", systemVersion()},
        {"levels", levels},
        {"problems", problems.empty() ? "none found" : problems},
        {"sealed", "yes"}, // the seal was checked above (the relay requires it)
    };
    bool written = writeFile(dir / "log.txt", log);
    if (settings)
        written = writeFile(dir / "settings.ini", anonymize(readFile(pathFromUtf8(in.settingsFile)))) && written;
    std::string summary = "Protector of Earth Recomp bug report\n\n";
    for (const auto &[name, value] : fields)
    {
        written = writeFile(dir / ("field-" + name + ".txt"), value) && written;
        if (name != "description")
            summary += name + ": " + value + "\n";
    }
    summary += "\nWhat happened:\n" + description + "\n";
    written = writeFile(dir / "report.txt", summary) && written;
    if (!written)
    {
        finish(State::Failed, "Could not write the report's files in " + utf8(dir) + ".");
        return;
    }
    if (in.endpoint.empty())
    {
        for (const auto &field : fields)
            fs::remove(dir / ("field-" + field.first + ".txt"), ec);
        finish(State::Saved, "");
        return;
    }

    // 2. Sending, with curl.
    const std::string curl = curlPath();
    if (curl.empty())
    {
        finish(State::Failed, "curl was not found, so the report could not be sent.");
        return;
    }
    Command cmd;
    cmd.cwd = utf8(dir);
    cmd.args = {curl, "--silent", "--show-error", "--connect-timeout", "20", "--max-time", "300",
                "--header", "X-POE-Report: 1", "--write-out", "\nHTTP %{http_code}\n"};
    for (const auto &[name, value] : fields)
        cmd.args.insert(cmd.args.end(), {"--form", name + "=<field-" + name + ".txt"});
    cmd.args.insert(cmd.args.end(), {"--form", "log=@log.txt;type=text/plain"});
    if (settings)
        cmd.args.insert(cmd.args.end(), {"--form", "settings=@settings.ini;type=text/plain"});
    cmd.args.push_back(in.endpoint);
    std::string output;
    const int code = runCommand(cmd, [&](const std::string &line) { output += line + "\n"; });
    // The field files were only for curl: report.txt holds the same.
    for (const auto &field : fields)
        fs::remove(dir / ("field-" + field.first + ".txt"), ec);
    int http = 0;
    if (const size_t at = output.rfind("HTTP "); at != std::string::npos)
        http = std::atoi(output.c_str() + at + 5);
    if (code == 0 && http == 200 && output.find("\"ok\":true") != std::string::npos)
    {
        finish(State::Sent, "", jsonString(output, "id"));
        return;
    }
    std::string why = jsonString(output, "error");
    if (why.empty())
    {
        std::string first = output.substr(0, output.find('\n'));
        why = code != 0 ? "no connection to the report server (" + (first.empty() ? "curl error " + std::to_string(code) : first) + ")"
                        : "the report server answered " + std::to_string(http);
    }
    finish(State::Failed, "The report was not sent: " + why + ".");
}

} // namespace launcher
