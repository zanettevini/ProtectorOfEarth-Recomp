// log_seal.cpp: see log_seal.h.

#include "log_seal.h"
#include "process.h"
#include "sha256.h"

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <bcrypt.h>
#endif

namespace fs = std::filesystem;

namespace launcher
{
namespace
{
constexpr const char *kHeader = "Protector of Earth Recomp log seal 1";

bool randomBytes(unsigned char *out, size_t n)
{
#ifdef _WIN32
    return BCryptGenRandom(nullptr, out, ULONG(n), BCRYPT_USE_SYSTEM_PREFERRED_RNG) == 0;
#else
    std::ifstream f("/dev/urandom", std::ios::binary);
    f.read(reinterpret_cast<char *>(out), std::streamsize(n));
    return bool(f);
#endif
}

// The install's key: seal.key in the install folder, made the first time.
std::string sealKey(const std::string &root, bool create)
{
    const fs::path file = pathFromUtf8(root) / "seal.key";
    {
        std::ifstream f(file, std::ios::binary);
        std::string key((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        if (key.size() == 32)
            return key;
    }
    if (!create)
        return {};
    unsigned char bytes[32];
    if (!randomBytes(bytes, sizeof(bytes)))
        return {};
    const std::string key(reinterpret_cast<const char *>(bytes), sizeof(bytes));
    std::ofstream f(file, std::ios::binary | std::ios::trunc);
    f << key;
    return f ? key : std::string();
}

// The file's size and HMAC, read in pieces (logs can be large).
bool measure(const std::string &key, const fs::path &log, uintmax_t &size, std::string &hmac)
{
    std::ifstream f(log, std::ios::binary);
    if (!f)
        return false;
    HmacSha256 h(key);
    char buffer[1 << 16];
    size = 0;
    while (f)
    {
        f.read(buffer, sizeof(buffer));
        const std::streamsize got = f.gcount();
        if (got <= 0)
            break;
        h.update(buffer, size_t(got));
        size += uintmax_t(got);
    }
    hmac = Sha256::hex(h.finish());
    return true;
}

fs::path sealPath(const std::string &logFile)
{
    fs::path p = pathFromUtf8(logFile);
    p += ".seal";
    return p;
}
} // namespace

bool sealLog(const std::string &root, const std::string &logFile)
{
    const std::string key = sealKey(root, true);
    uintmax_t size = 0;
    std::string hmac;
    if (key.empty() || !measure(key, pathFromUtf8(logFile), size, hmac))
        return false;
    std::ofstream f(sealPath(logFile), std::ios::binary | std::ios::trunc);
    f << kHeader << "\nsize " << size << "\nhmac " << hmac << "\n";
    return bool(f);
}

SealState checkSeal(const std::string &root, const std::string &logFile)
{
    std::ifstream f(sealPath(logFile), std::ios::binary);
    std::string header, sizeLine, hmacLine;
    if (!f || !std::getline(f, header) || header != kHeader || !std::getline(f, sizeLine) || !std::getline(f, hmacLine))
        return SealState::Missing;
    const std::string key = sealKey(root, false);
    if (key.empty())
        return SealState::Missing;
    uintmax_t size = 0;
    std::string hmac;
    if (!measure(key, pathFromUtf8(logFile), size, hmac))
        return SealState::Changed;
    return sizeLine == "size " + std::to_string(size) && hmacLine == "hmac " + hmac ? SealState::Valid : SealState::Changed;
}

} // namespace launcher
