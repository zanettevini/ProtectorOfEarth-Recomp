// ready_made.cpp: see ready_made.h.

#include "ready_made.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <sstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif
#if defined(_MSC_VER)
#include <immintrin.h>
#include <intrin.h>
#endif

namespace launcher
{

namespace
{
const char *const kLatest = "https://github.com/zanettevini/ProtectorOfEarth-Recomp/releases/latest/download/";
const char *const kDownloads = "https://github.com/zanettevini/ProtectorOfEarth-Recomp/releases/download/v";
const char *const kManifest = "game-windows.txt";

// BEN10_LAUNCHER_PROGRAM_URL: a folder with both files (tests), with its
// last '/'.
std::string testAddress()
{
    const char *v = std::getenv("BEN10_LAUNCHER_PROGRAM_URL");
    return v ? v : "";
}

// A program of Windows' own folder (never another one of that name in PATH),
// or found in PATH elsewhere.
std::string systemProgram(const std::string &name)
{
#ifdef _WIN32
    wchar_t dir[MAX_PATH];
    const UINT n = GetSystemDirectoryW(dir, MAX_PATH);
    if (n > 0 && n < MAX_PATH)
    {
        const std::filesystem::path p = std::filesystem::path(dir) / (name + ".exe");
        if (pathExists(p))
            return utf8(p);
    }
#endif
    return findInPath(name);
}

bool isHex(const std::string &s, size_t length)
{
    return s.size() == length && std::all_of(s.begin(), s.end(), [](unsigned char c) { return std::isxdigit(c) != 0; });
}

std::string lower(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return char(std::tolower(c)); });
    return s;
}

bool isVersion(const std::string &s)
{
    int dots = 0;
    for (size_t i = 0; i < s.size(); ++i)
    {
        if (s[i] == '.')
        {
            if (i == 0 || i + 1 == s.size() || s[i - 1] == '.')
                return false;
            ++dots;
        }
        else if (!std::isdigit(static_cast<unsigned char>(s[i])))
            return false;
    }
    return dots == 2 && s.size() <= 20;
}
} // namespace

bool readyMadeSupported()
{
#ifdef _WIN32
    return true;
#else
    return !testAddress().empty();
#endif
}

bool parseReadyMade(const std::string &text, ReadyMade &out, std::string &why)
{
    ReadyMade m;
    std::istringstream lines(text);
    std::string line;
    while (std::getline(lines, line))
    {
        const auto trimmed = [](const std::string &s)
        {
            const size_t a = s.find_first_not_of(" \t\r\xEF\xBB\xBF"), b = s.find_last_not_of(" \t\r");
            return a == std::string::npos || b < a ? std::string() : s.substr(a, b - a + 1);
        };
        const size_t eq = line.find('=');
        if (eq == std::string::npos || trimmed(line).rfind("#", 0) == 0)
            continue;
        const std::string name = trimmed(line.substr(0, eq)), value = trimmed(line.substr(eq + 1));
        if (name == "version")
            m.version = value;
        else if (name == "commit")
            m.commit = lower(value);
        else if (name == "disc")
            m.disc = lower(value);
        else if (name == "launcher")
            m.launcher = value;
        else if (name == "file")
            m.file = value;
        else if (name == "size")
            m.size = std::strtoull(value.c_str(), nullptr, 10);
        else if (name == "sha256")
            m.sha256 = lower(value);
    }
    // It becomes a file's name and part of a command: letters, digits, . - _
    const bool fileOk = !m.file.empty() && m.file.size() <= 120 && m.file[0] != '.' && m.file[0] != '-' &&
                        std::all_of(m.file.begin(), m.file.end(),
                                    [](unsigned char c) { return std::isalnum(c) || c == '.' || c == '-' || c == '_'; });
    if (!isVersion(m.version))
        why = "no version";
    else if (!isVersion(m.launcher))
        why = "no launcher version";
    else if (!isHex(m.commit, 40))
        why = "no commit";
    else if (!isHex(m.disc, 40))
        why = "no disc";
    else if (!fileOk)
        why = "no file name";
    else if (m.size == 0 || m.size > (uint64_t(2) << 30))
        why = "no size";
    else if (!isHex(m.sha256, 64))
        why = "no SHA-256";
    else
    {
        out = m;
        return true;
    }
    return false;
}

Fetch fetchReadyMade(ReadyMade &out, std::string &why, const std::atomic<bool> *cancel)
{
    const std::string curl = systemProgram("curl");
    if (curl.empty())
    {
        why = "curl was not found";
        return Fetch::Failed;
    }
    const std::string base = testAddress().empty() ? std::string(kLatest) : testAddress();
    std::string text, status;
    const std::string mark = "curl-status:";
    const int code = runCommand({{curl, "--silent", "--show-error", "--location", "--connect-timeout", "15", "--max-time", "60",
                                  "--retry", "2", "--write-out", "\\n" + mark + "%{http_code}", base + kManifest},
                                 {},
                                 {}},
                                [&](const std::string &l)
                                {
                                    if (l.rfind(mark, 0) == 0)
                                        status = l.substr(mark.size());
                                    else
                                        text += l + "\n";
                                },
                                cancel);
    if (code != 0)
    {
        why = text.empty() ? "curl error " + std::to_string(code) : text.substr(0, text.find('\n'));
        return Fetch::Failed;
    }
    if (status == "404")
        return Fetch::None;
    if (status != "200")
    {
        why = "the server answered " + status;
        return Fetch::Failed;
    }
    std::string wrong;
    if (!parseReadyMade(text, out, wrong))
    {
        why = "the release's " + std::string(kManifest) + " cannot be read (" + wrong + ")";
        return Fetch::Failed;
    }
    return Fetch::Ok;
}

Command downloadReadyMade(const ReadyMade &game, const std::string &folder)
{
    const std::string base = testAddress().empty() ? kDownloads + game.version + "/" : testAddress();
    return {{systemProgram("curl"), "--fail", "--location", "--progress-bar", "--connect-timeout", "20", "--retry", "3",
             "--retry-delay", "2", "--speed-limit", "1000", "--speed-time", "60", "--continue-at", "-", "--output", game.file,
             base + game.file},
            folder,
            {}};
}

bool curlProgress(const std::string &line, float &out)
{
    const size_t percent = line.find_last_of('%');
    if (percent == std::string::npos || percent == 0)
        return false;
    size_t start = percent;
    while (start > 0 && (std::isdigit(static_cast<unsigned char>(line[start - 1])) || line[start - 1] == '.' || line[start - 1] == ','))
        --start;
    if (start == percent || line.find_first_not_of("#=O- \t", 0) < start)
        return false;
    const double v = std::atof(line.substr(start, percent - start).c_str());
    out = float(std::clamp(v / 100.0, 0.0, 1.0));
    return true;
}

Command unpackReadyMade(const std::string &archive, const std::string &folder)
{
    // Windows' own tar (since 2018, with curl).
    return {{systemProgram("tar"), "-xzf", archive}, folder, {}};
}

bool processorHasAvx2()
{
#if defined(_MSC_VER) && (defined(_M_X64) || defined(_M_IX86))
    int r[4];
    __cpuid(r, 0);
    if (r[0] < 7)
        return false;
    __cpuid(r, 1);
    const bool osSaves = (r[2] & (1 << 27)) != 0 && (r[2] & (1 << 28)) != 0; // OSXSAVE, AVX
    if (!osSaves || (_xgetbv(0) & 6) != 6)
        return false;
    __cpuidex(r, 7, 0);
    return (r[1] & (1 << 5)) != 0;
#elif defined(__x86_64__) || defined(__i386__)
    return __builtin_cpu_supports("avx2") != 0;
#else
    return true; // not an x86: another kind of build
#endif
}

} // namespace launcher
