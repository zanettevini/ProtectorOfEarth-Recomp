// card_files.cpp: a memory card's folder, written so that a save is always
// whole: the old one or the new one. The folders, the order of the steps and
// what the next start does are described in card_files.h (findings/78).
//
// No <windows.h> here (this file is in a unity batch, CMakeLists.txt): the
// few Win32 functions are declared by hand, as in hitch_log.cpp. Every
// std::filesystem call has an error_code, and no path is turned into a
// narrow string except by shownPath, so an odd folder name or a full disk is
// an error for the game to show, not a crash.

#include "card_files.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <iterator>
#include <random>
#include <thread>
#include <utility>

#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#include <share.h>
#include <sys/stat.h>

// As <windows.h> declares them (DWORD = unsigned long, BOOL = int).
extern "C"
{
    __declspec(dllimport) int __stdcall MoveFileExW(const wchar_t *from, const wchar_t *to, unsigned long flags);
    __declspec(dllimport) int __stdcall FlushFileBuffers(void *file);
    __declspec(dllimport) unsigned long __stdcall GetLastError(void);
}
#else
#include <fcntl.h>
#include <sys/file.h>
#include <unistd.h>
#endif

namespace ben10::saves
{
    namespace fs = std::filesystem;

    namespace
    {
        using CardBytes = std::vector<uint8_t>;

        // sceMcOpen's flags (ps2_memory.h's PS2_FIO_O_*, repeated so that
        // this file needs nothing of the runtime).
        constexpr uint32_t kOpenRead = 0x0001u;
        constexpr uint32_t kOpenWrite = 0x0002u;
        constexpr uint32_t kOpenAppend = 0x0100u;
        constexpr uint32_t kOpenCreate = 0x0200u;
        constexpr uint32_t kOpenTruncate = 0x0400u;

        // The file the game writes last (findings/78 s.2).
        constexpr const char *kLastFile = "icon.sys";
        // No file is larger than the card. Also keeps a player's large file
        // in a save folder out of the copies of the version before.
        constexpr size_t kLargestFile = 8u * 1024u * 1024u;
        // mc0-interrupted-<time>: how many are kept.
        constexpr size_t kKeptInterrupted = 10u;

        // A file held by another program (a virus scanner, a backup tool):
        // half a second of tries. Two seconds for the folder of a new save,
        // which Windows does not rename while one of its five new files,
        // the ones a scanner looks at, is open.
        constexpr int kHeldTries = 20;
        constexpr int kHeldTriesFolder = 80;
        constexpr auto kHeldPause = std::chrono::milliseconds(25);

        CardStepHook g_cardStepHook = nullptr;

        // True: go on. The tests' hook can answer an error instead.
        bool cardStep(const char *what, const fs::path &path, std::error_code &ec)
        {
            ec.clear();
            if (g_cardStepHook)
                ec = g_cardStepHook(what, path);
            return !ec;
        }

        // One line for each problem; the same one again is not repeated.
        void complain(const char *what, const fs::path &path, const std::error_code &ec)
        {
            static std::string last;
            std::string line = std::string("[saves] ") + what + " " + shownPath(path) + ": " + ec.message();
            if (line == last)
                return;
            std::fprintf(stderr, "%s\n", line.c_str());
            last = std::move(line);
        }

        std::error_code lastError()
        {
            return std::error_code(errno != 0 ? errno : EIO, std::generic_category());
        }

        std::string lowerName(std::string text)
        {
            for (char &c : text)
                c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return text;
        }

        // Two spellings of one file, as the PC's file system sees them.
        std::string changeKey(const std::string &path)
        {
#ifdef _WIN32
            return lowerName(path);
#else
            return path;
#endif
        }

        std::string parentOf(const std::string &path)
        {
            const size_t slash = path.rfind('/');
            return slash == std::string::npos || slash == 0u ? std::string("/") : path.substr(0, slash);
        }

        std::string nameOf(const std::string &path)
        {
            return path.substr(path.rfind('/') + 1u);
        }

        // "/FOLDER" of "/FOLDER/NAME"; "/" for a file in the card's root.
        std::string saveFolderOf(const std::string &path)
        {
            const size_t slash = path.find('/', 1u);
            return slash == std::string::npos ? std::string("/") : path.substr(0, slash);
        }

        bool isLastFile(const std::string &path)
        {
            return lowerName(nameOf(path)) == kLastFile && path.find('/', 1u) != std::string::npos;
        }

        // Can the PC have a file of this name inside the card's folder? The
        // caller has already taken out "/", "\", "." and "..". On Windows ":"
        // would leave the folder ("C:name") or open a stream, a device name
        // opens the device, and an ending dot or space is dropped, which
        // would name another file.
        bool possibleName(const std::string &name)
        {
            if (name.empty() || name == "." || name == "..")
                return false;
            for (const char c : name)
            {
                const auto byte = static_cast<unsigned char>(c);
                if (byte < 0x20u || c == '/' || c == '\\')
                    return false;
#ifdef _WIN32
                if (byte >= 0x7Fu || std::strchr("<>:\"|?*", c) != nullptr)
                    return false;
#endif
            }
#ifdef _WIN32
            if (name.back() == '.' || name.back() == ' ')
                return false;
            const std::string stem = lowerName(name.substr(0, name.find('.')));
            for (const char *device : {"con", "prn", "aux", "nul", "conin$", "conout$"})
                if (stem == device)
                    return false;
            if (stem.size() == 4u && (stem.compare(0, 3, "com") == 0 || stem.compare(0, 3, "lpt") == 0) &&
                std::isdigit(static_cast<unsigned char>(stem[3])))
                return false;
#endif
            return true;
        }

        bool possiblePath(const std::string &path)
        {
            if (path.empty() || path.front() != '/')
                return false;
            if (path.size() == 1u)
                return true;
            for (size_t start = 1u; start <= path.size();)
            {
                const size_t end = std::min(path.find('/', start), path.size());
                if (!possibleName(path.substr(start, end - start)))
                    return false;
                start = end + 1u;
            }
            return true;
        }

        // `path` has passed possiblePath, so it stays inside `base`.
        fs::path under(const fs::path &base, const std::string &path)
        {
            return path.size() > 1u ? base / fs::path(path.substr(1)) : base;
        }

        // "mc0-previous" and the others, beside the card's real folder: a
        // rename works only on one drive, and mc0 may be a link to another.
        fs::path besideCard(const fs::path &card, const std::string &suffix)
        {
            std::error_code ec;
            fs::path real = fs::canonical(card, ec);
            if (ec || real.filename().empty())
                real = card; // it does not exist yet
            fs::path name = real.filename();
            name += suffix;
            return real.parent_path() / name;
        }

        struct CloseFile
        {
            void operator()(std::FILE *file) const { std::fclose(file); }
        };
        using HostFile = std::unique_ptr<std::FILE, CloseFile>;

        std::FILE *openHost(const fs::path &path, const char *mode)
        {
            errno = 0;
#ifdef _WIN32
            const std::wstring wideMode(mode, mode + std::strlen(mode));
            return _wfopen(path.c_str(), wideMode.c_str());
#else
            return std::fopen(path.c_str(), mode);
#endif
        }

        bool writable(const fs::path &path)
        {
#ifdef _WIN32
            return _waccess(path.c_str(), 2) == 0;
#else
            return ::access(path.c_str(), W_OK) == 0;
#endif
        }

        // Is it worth trying the same again in a moment?
        bool heldByOther(const std::error_code &ec)
        {
#ifdef _WIN32
            // Access denied, sharing violation, lock violation.
            const int code = ec.value();
            return ec == std::errc::permission_denied ||
                   (ec.category() == std::system_category() && (code == 5 || code == 32 || code == 33));
#else
            return ec == std::errc::device_or_resource_busy || ec == std::errc::text_file_busy;
#endif
        }

        // `action` gives an error_code; again while another program has the file.
        template <typename Action>
        std::error_code whileHeld(int tries, const Action &action)
        {
            for (int attempt = 1;; ++attempt)
            {
                const std::error_code ec = action();
                // The tests do not wait.
                if (!ec || attempt >= (g_cardStepHook ? 2 : tries) || !heldByOther(ec))
                    return ec;
                if (!g_cardStepHook)
                    std::this_thread::sleep_for(kHeldPause);
            }
        }

        std::error_code readWhole(const fs::path &path, CardBytes &bytes)
        {
            return whileHeld(kHeldTries, [&]() -> std::error_code {
                bytes.clear();
                std::error_code ec;
                if (!cardStep("read", path, ec))
                    return ec;
                const HostFile file(openHost(path, "rb"));
                if (!file)
                    return lastError();
                uint8_t block[16384];
                while (const size_t count = std::fread(block, 1u, sizeof(block), file.get()))
                    bytes.insert(bytes.end(), block, block + count);
                return std::ferror(file.get()) ? lastError() : std::error_code();
            });
        }

        bool hasContent(const fs::path &path, const CardBytes &bytes)
        {
            std::error_code ec;
            CardBytes there;
            return fs::is_regular_file(path, ec) && fs::file_size(path, ec) == bytes.size() && !ec &&
                   !readWhole(path, there) && there == bytes;
        }

        // The file's bytes reach the disk itself, not only the system's
        // cache. A file system that has no such thing (some network drives)
        // is not an error; anything else is.
        std::error_code flushToDisk(std::FILE *file)
        {
            if (std::fflush(file) != 0)
                return lastError();
            if (g_cardStepHook) // these tests stop the program, not the PC
                return {};
#ifdef _WIN32
            // Not _commit: it says EBADF whatever the reason is.
            if (FlushFileBuffers(reinterpret_cast<void *>(_get_osfhandle(_fileno(file)))))
                return {};
            const unsigned long error = GetLastError();
            if (error == 1u || error == 50u) // ERROR_INVALID_FUNCTION, ERROR_NOT_SUPPORTED
                return {};
            return std::error_code(static_cast<int>(error), std::system_category());
#else
            if (::fsync(fileno(file)) == 0 || errno == EINVAL || errno == ENOTSUP)
                return {};
            return lastError();
#endif
        }

        // A new file with exactly these bytes: written, flushed, read back.
        std::error_code writeProved(const fs::path &path, const CardBytes &bytes, bool toDisk)
        {
            std::error_code ec;
            if (!cardStep("write", path, ec))
                return ec;
            HostFile file(openHost(path, "wb"));
            if (!file)
                return lastError();
            const size_t half = bytes.size() / 2u;
            if (half != 0u && std::fwrite(bytes.data(), 1u, half, file.get()) != half)
                return lastError();
            if (!cardStep("write the second half", path, ec))
                return ec;
            if (!bytes.empty() &&
                std::fwrite(bytes.data() + half, 1u, bytes.size() - half, file.get()) != bytes.size() - half)
                return lastError();
            if (toDisk)
            {
                if (!cardStep("flush", path, ec) || (ec = flushToDisk(file.get())))
                    return ec;
            }
            errno = 0;
            if (std::fclose(file.release()) != 0)
                return lastError();
            CardBytes there;
            if ((ec = readWhole(path, there))) // waits for a scanner that has it
                return ec;
            return there == bytes ? std::error_code() : std::make_error_code(std::errc::io_error);
        }

        // Something on the way was deleted by somebody else.
        bool vanished(const std::error_code &ec)
        {
#ifdef _WIN32
            if (ec.category() == std::system_category() && (ec.value() == 2 || ec.value() == 3))
                return true; // ERROR_FILE_NOT_FOUND, ERROR_PATH_NOT_FOUND
#endif
            return ec == std::errc::no_such_file_or_directory;
        }

        // Moves a file or folder in one step, replacing a file. All moves in
        // this file are this one.
        std::error_code renameHost(const fs::path &from, const fs::path &to, int tries = kHeldTries)
        {
            return whileHeld(tries, [&] {
                std::error_code ec;
                if (!cardStep("rename", to, ec))
                    return ec;
#ifdef _WIN32
                // Not std::filesystem::rename: that may add
                // MOVEFILE_COPY_ALLOWED, which between two drives is a plain
                // copy and can stop half way. 1 is MOVEFILE_REPLACE_EXISTING;
                // 8 MOVEFILE_WRITE_THROUGH: back only when the move is on
                // the disk.
                if (!MoveFileExW(from.c_str(), to.c_str(), 1u | 8u))
                    ec = std::error_code(static_cast<int>(GetLastError()), std::system_category());
#else
                fs::rename(from, to, ec);
#endif
                return ec;
            });
        }

        // The names in a folder reach the disk (after a rename). Windows:
        // MOVEFILE_WRITE_THROUGH above.
        void flushFolder([[maybe_unused]] const fs::path &folder)
        {
#ifndef _WIN32
            if (g_cardStepHook)
                return;
            const int fd = ::open(folder.c_str(), O_RDONLY | O_CLOEXEC);
            if (fd >= 0)
            {
                ::fsync(fd);
                ::close(fd);
            }
#endif
        }

        // Same conversion as PS2Recomp's handlers (the time GetDir shows).
        std::time_t systemTime(fs::file_time_type value)
        {
            const auto fileNow = fs::file_time_type::clock::now();
            const auto systemNow = std::chrono::system_clock::now();
            return std::chrono::system_clock::to_time_t(
                std::chrono::time_point_cast<std::chrono::system_clock::duration>(value - fileNow + systemNow));
        }

        // The regular files under `folder`, as relative paths.
        std::vector<fs::path> filesUnder(const fs::path &folder)
        {
            std::vector<fs::path> files;
            std::error_code ec;
            fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec);
            for (const fs::recursive_directory_iterator end; !ec && it != end; it.increment(ec))
            {
                std::error_code entryEc;
                if (it->is_regular_file(entryEc))
                    files.push_back(it->path().lexically_relative(folder));
            }
            return files;
        }

        // A new, empty folder in mc0-new/ that nothing else uses, not even
        // another game on the same card.
        std::error_code makeWorkFolder(const fs::path &card, fs::path &folder)
        {
            static std::mt19937_64 random = [] {
                auto seed = static_cast<uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
                try
                {
                    seed ^= uint64_t(std::random_device{}()) << 32;
                }
                catch (const std::exception &) // the clock has to do
                {
                }
                return std::mt19937_64(seed);
            }();
            const fs::path parent = besideCard(card, "-new");
            std::error_code ec;
            if (!cardStep("make folder", parent, ec))
                return ec;
            for (int attempt = 0; attempt < 100; ++attempt)
            {
                std::string name;
                for (int i = 0; i < 6; ++i)
                    name.push_back("abcdefghijklmnopqrstuvwxyz234567"[random() % 32u]);
                fs::create_directories(parent, ec);
                if (ec)
                    return ec;
                if (fs::create_directory(parent / name, ec))
                {
                    folder = parent / name;
                    return {};
                }
                if (ec)
                    return ec;
            }
            return std::make_error_code(std::errc::file_exists);
        }

        void removeWorkFolder(const fs::path &folder)
        {
            std::error_code ec;
            if (!cardStep("remove", folder, ec))
                return;
            fs::remove_all(folder, ec);
            fs::remove(folder.parent_path(), ec); // mc0-new, when it is empty
        }

        std::string timeName(std::time_t value)
        {
            std::tm time{};
#ifdef _WIN32
            localtime_s(&time, &value);
#else
            localtime_r(&value, &time);
#endif
            char text[32];
            std::strftime(text, sizeof(text), "%Y%m%d-%H%M%S", &time);
            return text;
        }

        // A name for a folder that is put aside: mc0-<kind>-<time>, "-2" and
        // so on when there is one of that second already. Of the interrupted
        // ones the oldest over the limit go, and the log says so; what a
        // format or the game took away is never deleted.
        fs::path asideFolder(const fs::path &card, const char *kind)
        {
            const fs::path base = besideCard(card, std::string("-") + kind + "-");
            const std::string prefix = shownPath(base.filename());
            std::vector<fs::path> old;
            std::error_code ec;
            fs::directory_iterator it(base.parent_path(), ec);
            for (const fs::directory_iterator end; !ec && it != end; it.increment(ec))
            {
                // Only names made here: 8 digits, "-", 6 digits, and more
                // only after another "-".
                const std::string name = shownPath(it->path().filename());
                const std::string time = name.size() > prefix.size() && name.compare(0, prefix.size(), prefix) == 0
                                             ? name.substr(prefix.size())
                                             : std::string();
                if (time.size() < 15u || time.find_first_not_of("0123456789-") != std::string::npos ||
                    time[8] != '-' || (time.size() > 15u && time[15] != '-'))
                    continue;
                old.push_back(it->path());
            }
            // The name with the time, and the number after it: "...-9" is
            // older than "...-10".
            const auto age = [&](const fs::path &path) {
                const std::string name = shownPath(path.filename());
                const size_t end = prefix.size() + 15u;
                return std::make_pair(name.substr(0, end), name.size() > end ? std::atoi(name.c_str() + end + 1u) : 1);
            };
            std::sort(old.begin(), old.end(), [&](const fs::path &a, const fs::path &b) { return age(a) < age(b); });
            const bool limited = std::strcmp(kind, "interrupted") == 0;
            for (size_t i = 0; limited && i + kKeptInterrupted <= old.size(); ++i)
                if (cardStep("remove", old[i], ec))
                {
                    std::fprintf(stderr, "[saves] more than %zu kept: removing the oldest, %s\n", kKeptInterrupted,
                                 shownPath(old[i]).c_str());
                    fs::remove_all(old[i], ec);
                }
            // After the newest one of this second, also when "-2" is there
            // and the first has just been removed.
            const std::string now = timeName(std::time(nullptr));
            int number = 1;
            if (!old.empty() && age(old.back()).first == prefix + now)
                number = age(old.back()).second + 1;
            for (;; ++number)
            {
                fs::path folder = base;
                folder += now + (number > 1 ? "-" + std::to_string(number) : std::string());
                if (!fs::exists(folder, ec))
                    return folder;
            }
        }

        // A save as it was on the card before a change. The copy is made
        // before the change, in mc0-new/, and gets its place only after it:
        // a save that fails does not cost the version before, and when the
        // program stops in between the next start keeps the copy.
        struct VersionBefore
        {
            fs::path work;               // empty: nothing to keep
            std::vector<fs::path> files; // relative
            bool finished = false;       // it has an icon.sys
        };

        // A copy that fails does not stop the save.
        VersionBefore copyVersion(const fs::path &card, const std::string &folder)
        {
            VersionBefore version;
            if (folder == "/")
                return version;
            const fs::path from = under(card, folder);
            const fs::path previous = under(besideCard(card, "-previous"), folder);
            std::error_code ec;
            version.finished = fs::exists(from / kLastFile, ec);
            for (const fs::path &file : filesUnder(from))
            {
                CardBytes bytes;
                if (fs::file_size(from / file, ec) > kLargestFile || ec)
                    continue;
                // Most of the time only the data is not there already.
                if (!(ec = readWhole(from / file, bytes)) && version.finished && hasContent(previous / file, bytes))
                    continue;
                if (!ec && version.work.empty())
                    ec = makeWorkFolder(card, version.work);
                if (!ec)
                    fs::create_directories((version.work / file).parent_path(), ec);
                if (!ec)
                    ec = writeProved(version.work / file, bytes, false);
                if (ec)
                {
                    complain("could not keep the version before of", from / file, ec);
                    continue;
                }
                version.files.push_back(file);
            }
            return version;
        }

        // After the change: to mc0-previous/, or, when the save was not a
        // finished one, to mc0-interrupted-<time>/, so that it does not
        // replace a whole one.
        void keepVersion(const fs::path &card, const std::string &folder, const VersionBefore &version)
        {
            if (version.work.empty())
                return;
            const fs::path to =
                under(version.finished ? besideCard(card, "-previous") : asideFolder(card, "interrupted"), folder);
            for (const fs::path &file : version.files)
            {
                std::error_code ec;
                fs::create_directories((to / file).parent_path(), ec);
                if (ec || (ec = renameHost(version.work / file, to / file)))
                    complain("could not keep the version before of", to / file, ec);
            }
            removeWorkFolder(version.work);
        }

        // --- mc0.lock -------------------------------------------------------

        enum class CardLock
        {
            Ours,        // this process holds it, until it ends
            OthersHave,
            Unavailable, // the file cannot be made (a read-only folder)
        };

        std::map<fs::path, int> &heldLocks()
        {
            static auto *locks = new std::map<fs::path, int>; // never destroyed
            return *locks;
        }

        CardLock lockCard(const fs::path &card)
        {
            const fs::path file = besideCard(card, ".lock");
            if (heldLocks().count(file) != 0u)
                return CardLock::Ours;
#ifdef _WIN32
            // Open for writing, and shared only for reading: the second one,
            // which wants to write too, gets a sharing violation, and a copy
            // of the whole saves folder can still read it.
            const int fd = _wsopen(file.c_str(), _O_RDWR | _O_CREAT | _O_BINARY | _O_NOINHERIT, _SH_DENYWR,
                                   _S_IREAD | _S_IWRITE);
            if (fd < 0)
                return _doserrno == 32u ? CardLock::OthersHave : CardLock::Unavailable;
#else
            const int fd = ::open(file.c_str(), O_RDWR | O_CREAT | O_CLOEXEC, 0644);
            if (fd < 0)
                return CardLock::Unavailable;
            if (::flock(fd, LOCK_EX | LOCK_NB) != 0)
            {
                const bool others = errno == EWOULDBLOCK;
                ::close(fd);
                return others ? CardLock::OthersHave : CardLock::Unavailable;
            }
#endif
            heldLocks()[file] = fd;
            return CardLock::Ours;
        }
    }

    std::string shownPath(const fs::path &path)
    {
        const std::u8string text = path.u8string();
        return std::string(text.begin(), text.end());
    }

    fs::path cardFolder(const fs::path &card0, int port)
    {
        if (port <= 0)
            return card0;
        if (lowerName(shownPath(card0.filename())) == "mc0")
            return card0.parent_path() / "mc1";
        fs::path name = card0.filename();
        name += "_slot" + std::to_string(port);
        return card0.parent_path() / name;
    }

    void setCardStepHook(CardStepHook hook) { g_cardStepHook = hook; }

    namespace
    {
        // Takes out of mc0-new/ what is of no use to anybody: empty files,
        // and those that the card or mc0-previous/ has too (a run that was
        // stopped just before or after the move leaves such copies).
        void dropCopies(const fs::path &card, const fs::path &left)
        {
            std::vector<fs::path> saves;
            std::error_code ec;
            for (const fs::path &place : {card, besideCard(card, "-previous")})
            {
                saves.push_back(place);
                fs::directory_iterator it(place, ec);
                for (const fs::directory_iterator end; !ec && it != end; it.increment(ec))
                    if (std::error_code entryEc; it->is_directory(entryEc))
                        saves.push_back(it->path());
            }
            for (const fs::path &file : filesUnder(left))
            {
                // <six letters>/<path in the save>
                const fs::path inSave = file.lexically_relative(*file.begin());
                CardBytes bytes;
                if (readWhole(left / file, bytes))
                    continue;
                const bool copy = std::any_of(saves.begin(), saves.end(),
                                              [&](const fs::path &save) { return hasContent(save / inSave, bytes); });
                if ((copy || bytes.empty()) && cardStep("remove", left / file, ec))
                    fs::remove(left / file, ec);
            }
        }
    }

    void recoverCard(const fs::path &card)
    {
        if (card.filename().empty())
            return;
        const CardLock lock = lockCard(card);
        if (lock == CardLock::OthersHave)
        {
            std::fprintf(stderr,
                         "[saves] another copy of the game is using %s: both can save, and the card keeps the save of "
                         "the last one\n",
                         shownPath(card).c_str());
            return;
        }
        const fs::path left = besideCard(card, "-new");
        std::error_code ec;
        if (lock != CardLock::Ours || !fs::is_directory(left, ec))
            return;
        dropCopies(card, left);
        if (filesUnder(left).empty())
        {
            if (cardStep("remove", left, ec))
                fs::remove_all(left, ec);
            return;
        }
        // The card has the save from before, whole. Whether these files are
        // whole is not known: kept, but never put on the card.
        const fs::path aside = asideFolder(card, "interrupted");
        if ((ec = renameHost(left, aside)))
            complain("could not put aside", left, ec);
        else
            std::fprintf(stderr,
                         "[saves] the last run stopped while it saved: the card has its last finished save, what was "
                         "being written is in %s\n",
                         shownPath(aside).c_str());
    }

    CardFiles::CardFiles(fs::path card) : m_card(std::move(card)) {}

    void CardFiles::makeRoot()
    {
        std::error_code ec;
        if (fs::is_directory(m_card, ec))
            return;
        if (cardStep("make folder", m_card, ec))
            fs::create_directories(m_card, ec);
        if (ec)
            complain("could not create", m_card, ec);
    }

    fs::path CardFiles::onCard(const std::string &path) const { return under(m_card, path); }

    const CardFiles::Change *CardFiles::change(const std::string &path) const
    {
        const auto it = m_changes.find(changeKey(path));
        return it == m_changes.end() ? nullptr : &it->second;
    }

    // Replaces what was known about `path`.
    CardFiles::Change &CardFiles::addChange(Change::Kind kind, const std::string &path)
    {
        Change &c = m_changes[changeKey(path)];
        c = Change{};
        c.kind = kind;
        c.path = path;
        c.modified = std::time(nullptr);
        c.order = ++m_order;
        return c;
    }

    // Is `path` a save folder that is being written, or something in one?
    bool CardFiles::inGroup(const std::string &path) const
    {
        const std::string folder = saveFolderOf(path);
        return m_groups.count(changeKey(folder == "/" ? path : folder)) != 0u;
    }

    // What the game sees at `path`.
    CardFiles::What CardFiles::look(const std::string &path) const
    {
        if (!possiblePath(path))
            return What::Nothing;
        if (const Change *c = change(path))
            return c->kind == Change::Kind::File     ? What::File
                   : c->kind == Change::Kind::Folder ? What::Folder
                                                     : What::Nothing;
        std::error_code ec;
        const fs::file_status status = fs::status(onCard(path), ec);
        if (!fs::exists(status))
            return What::Nothing;
        return fs::is_directory(status) ? What::Folder : What::File;
    }

    bool CardFiles::isFolder(const std::string &path) const { return look(path) == What::Folder; }

    bool CardFiles::list(const std::string &folder, std::vector<CardEntry> &entries) const
    {
        if (look(folder) != What::Folder)
            return false;
        const std::time_t now = std::time(nullptr);
        const std::string prefix = folder == "/" ? std::string("/") : folder + "/";

        // What is on the card and not changed ...
        std::error_code ec;
        fs::directory_iterator it(onCard(folder), fs::directory_options::skip_permission_denied, ec);
        for (const fs::directory_iterator end; !ec && it != end; it.increment(ec))
        {
            CardEntry entry;
            entry.name = shownPath(it->path().filename());
            if (change(prefix + entry.name))
                continue;
            std::error_code entryEc;
            entry.folder = it->is_directory(entryEc);
            if (!entry.folder)
                entry.size = static_cast<uint32_t>(it->file_size(entryEc));
            const fs::file_time_type time = it->last_write_time(entryEc);
            entry.modified = entryEc ? now : systemTime(time);
            entries.push_back(std::move(entry));
        }
        // ... and what the game changed.
        for (const auto &[key, c] : m_changes)
            if (c.kind != Change::Kind::Removed && changeKey(parentOf(c.path)) == changeKey(folder))
                entries.push_back({nameOf(c.path), c.kind == Change::Kind::Folder,
                                   static_cast<uint32_t>(c.bytes.size()), c.modified});
        std::sort(entries.begin(), entries.end(), [](const CardEntry &a, const CardEntry &b) {
            const std::string lowA = lowerName(a.name), lowB = lowerName(b.name);
            return lowA != lowB ? lowA < lowB : a.name < b.name;
        });
        return true;
    }

    int32_t CardFiles::open(const std::string &path, uint32_t flags, std::unique_ptr<CardFile> &file)
    {
        if (path == "/")
            return kCardDenied;
        const What what = look(path);
        if (what == What::Folder)
            return kCardDenied;
        const bool exists = what == What::File;
        const bool writer = (flags & kOpenWrite) != 0u;
        // Only for writing is a file created, as in PS2Recomp's handlers.
        if ((!exists && (!writer || (flags & kOpenCreate) == 0u)) || !possiblePath(path) || !isFolder(parentOf(path)))
            return kCardNoEntry;

        const Change *known = change(path);
        CardBytes bytes;
        const bool append = (flags & kOpenAppend) != 0u;
        const bool fresh = !exists || (writer && !append && (flags & kOpenTruncate) != 0u);
        const fs::path host = onCard(path);
        if (exists && known)
            bytes = known->bytes;
        else if (exists)
        {
            std::error_code ec;
            if (writer && !writable(host))
                ec = std::make_error_code(std::errc::permission_denied);
            else if (!fresh)
                ec = readWhole(host, bytes);
            if (ec)
            {
                complain(writer ? "could not open for writing" : "could not read", host, ec);
                // The game gives up here. In the middle of a save it is as
                // at a failed end: the card has the old one, whole.
                if (inGroup(path))
                    forgetGroup(saveFolderOf(path));
                return kCardDenied;
            }
        }

        auto opened = std::make_unique<CardFile>();
        opened->path = path;
        opened->writer = writer;
        opened->append = append;
        if (writer)
        {
            // The game's own flags are 0x202 (write, create, no truncation):
            // a longer old file keeps its tail. Such a file can be read too,
            // as with the C library's "r+b" in PS2Recomp's handlers.
            opened->reads = (flags & kOpenRead) != 0u || !(fresh || append);
            if (!exists || !known)
            {
                Change &c = addChange(Change::Kind::File, path);
                std::error_code ec;
                const fs::file_time_type time = fs::last_write_time(host, ec);
                if (exists && !ec)
                    c.modified = systemTime(time); // until something is written
                c.bytes = std::move(bytes);
            }
            Change &c = m_changes[changeKey(path)];
            opened->wrote = fresh;
            if (fresh)
            {
                c.bytes.clear();
                c.changed = true;
                c.modified = std::time(nullptr);
            }
            ++c.writers;
        }
        else
            opened->bytes = std::move(bytes);
        file = std::move(opened);
        return kCardOk;
    }

    int32_t CardFiles::read(CardFile &file, uint8_t *data, size_t size)
    {
        const Change *c = file.writer ? change(file.path) : nullptr;
        if (!file.reads || (file.writer && !c))
            return kCardDenied;
        const CardBytes &bytes = file.writer ? c->bytes : file.bytes;
        const size_t start = std::min(file.position, bytes.size());
        const size_t count = std::min(size, bytes.size() - start);
        if (count != 0u)
            std::memcpy(data, bytes.data() + start, count);
        file.position = start + count;
        return static_cast<int32_t>(count);
    }

    int32_t CardFiles::write(CardFile &file, const uint8_t *data, size_t size)
    {
        const auto it = file.writer ? m_changes.find(changeKey(file.path)) : m_changes.end();
        if (it == m_changes.end())
            return kCardDenied;
        Change &c = it->second;
        const size_t start = file.append ? c.bytes.size() : file.position;
        if (size > kLargestFile || start > kLargestFile - size)
            return kCardDenied; // more than a card holds
        if (c.bytes.size() < start + size)
            c.bytes.resize(start + size);
        std::memcpy(c.bytes.data() + start, data, size);
        file.position = start + size;
        file.wrote = true;
        c.changed = true;
        c.modified = std::time(nullptr);
        return static_cast<int32_t>(size);
    }

    int32_t CardFiles::close(CardFile &file)
    {
        if (!file.writer)
            return kCardOk;
        const auto it = m_changes.find(changeKey(file.path));
        if (it == m_changes.end()) // forgotten with a save that failed
            return file.wrote ? kCardDenied : kCardOk;
        Change &c = it->second;
        --c.writers;
        if (!c.changed)
        {
            if (c.writers == 0)
                m_changes.erase(it); // nothing (more) to save
            return kCardOk;
        }
        c.order = ++m_order;
        if (!inGroup(file.path))
            return commit(saveFolderOf(file.path), file.path);
        return isLastFile(file.path) ? commit(saveFolderOf(file.path), {}) : int32_t(kCardOk);
    }

    bool CardFiles::inFolder(const std::string &key, const std::string &folderKey)
    {
        return key == folderKey || key.compare(0, folderKey.size() + 1u, folderKey + "/") == 0;
    }

    // The game sees again what the card has. Files of it that are still open
    // answer with an error from now on.
    void CardFiles::forgetGroup(const std::string &folder)
    {
        const std::string folderKey = changeKey(folder);
        std::erase_if(m_changes, [&](const auto &c) { return inFolder(c.first, folderKey); });
        m_groups.erase(folderKey);
    }

    // Puts the changes of the save `folder` (or only the file `onlyPath`) on
    // the card. When that fails they are forgotten: the game then sees what
    // the card really has, and writes everything again if it tries again.
    int32_t CardFiles::commit(const std::string &folder, const std::string &onlyPath)
    {
        const std::string folderKey = changeKey(folder);
        std::vector<std::string> keys;
        std::vector<const Change *> changes;
        for (const auto &[key, c] : m_changes)
        {
            if (!(onlyPath.empty() ? inFolder(key, folderKey) : key == changeKey(onlyPath)))
                continue;
            // A file that is still open goes too, with what it has by now:
            // "saved" must not leave anything out. (The game has one file
            // open at a time.) One that is only open has nothing to put there.
            if (c.kind == Change::Kind::File && !c.changed)
                continue;
            keys.push_back(key);
            changes.push_back(&c);
        }
        lockCard(m_card); // when a second game started first and has ended
        std::error_code ec = putOnCard(folder, changes);
        // mc0-new/ was deleted while it was in use: everything is still in
        // memory, so once more from the start.
        if (vanished(ec))
            ec = putOnCard(folder, changes);
        if (ec)
        {
            complain("could not save", onCard(onlyPath.empty() ? folder : onlyPath), ec);
            if (onlyPath.empty())
                forgetGroup(folder);
            else
                m_changes.erase(changeKey(onlyPath));
            return kCardDenied;
        }
        for (const std::string &key : keys)
        {
            Change &c = m_changes[key];
            if (c.writers == 0)
                m_changes.erase(key);
            else
                c.changed = false; // still open: more may come
        }
        if (onlyPath.empty())
            m_groups.erase(folderKey);
        return kCardOk;
    }

    // The steps are in card_files.h.
    std::error_code CardFiles::putOnCard(const std::string &folder, const std::vector<const Change *> &changes)
    {
        std::error_code ec;
        const Change *top = change(folder);
        const bool newSave = top && top->kind == Change::Kind::Folder && !fs::exists(onCard(folder), ec);
        // `path` below the save's folder: "" for the folder itself.
        const auto below = [&](const std::string &path) {
            return folder == "/" ? path : path.size() > folder.size() ? path.substr(folder.size()) : std::string("/");
        };

        std::vector<const Change *> files, folders, removals;
        for (const Change *c : changes)
        {
            if (c->kind == Change::Kind::Folder)
                folders.push_back(c);
            else if (c->kind == Change::Kind::Removed)
                removals.push_back(c);
            else if (!hasContent(onCard(c->path), c->bytes))
                files.push_back(c);
            else // the same as on the card: only the new time
                fs::last_write_time(onCard(c->path), fs::file_time_type::clock::now(), ec);
        }
        if (files.empty() && folders.empty() && removals.empty())
            return {};
        // Parents first, and what is in a folder before the folder goes.
        const auto shorter = [](const Change *a, const Change *b) { return a->path.size() < b->path.size(); };
        std::stable_sort(folders.begin(), folders.end(), shorter);
        std::stable_sort(removals.rbegin(), removals.rend(), shorter);
        // The data, which the game writes first, is moved last: until then
        // the save loads as the old one. Only a save that has no icon.sys
        // yet gets that after everything else.
        const bool finished = fs::exists(onCard(folder) / kLastFile, ec);
        std::sort(files.begin(), files.end(), [&](const Change *a, const Change *b) {
            const bool lastA = !finished && isLastFile(a->path), lastB = !finished && isLastFile(b->path);
            return lastA != lastB ? lastB : a->order > b->order;
        });

        const VersionBefore before = copyVersion(m_card, folder);
        fs::path work;
        bool touched = false; // something on the card has changed
        const auto failed = [&](const std::error_code &why) {
            if (!work.empty())
                removeWorkFolder(work);
            if (touched) // the copy may be the only one of a file by now
                keepVersion(m_card, folder, before);
            else if (!before.work.empty())
                removeWorkFolder(before.work);
            return why;
        };
        if ((ec = makeWorkFolder(m_card, work)))
            return failed(ec);
        if (newSave)
            for (const Change *c : folders)
                if (c != top && (fs::create_directories(under(work, below(c->path)), ec), ec))
                    return failed(ec);
        for (const Change *c : files)
        {
            const fs::path to = under(work, below(c->path));
            fs::create_directories(to.parent_path(), ec);
            if (ec || (ec = writeProved(to, c->bytes, true)))
                return failed(ec);
        }

        // Everything is written: now the card.
        if (newSave)
        {
            makeRoot();
            if ((ec = renameHost(work, onCard(folder), kHeldTriesFolder)))
                return failed(ec);
            flushFolder(m_card);
            fs::remove(work.parent_path(), ec); // mc0-new, when it is empty
            return {};
        }
        for (const Change *c : removals)
        {
            if (cardStep("remove", onCard(c->path), ec))
                fs::remove(onCard(c->path), ec);
            if (ec)
                return failed(ec);
            touched = true;
        }
        for (const Change *c : folders)
        {
            const fs::path to = onCard(c->path);
            if (fs::is_regular_file(to, ec) && cardStep("remove", to, ec)) // the game deleted it first
                touched = fs::remove(to, ec) || touched;
            ec.clear();
            if (cardStep("make folder", to, ec))
                fs::create_directory(to, ec);
            if (ec)
                return failed(ec);
            touched = true;
        }
        for (const Change *c : files)
        {
            const fs::path to = onCard(c->path);
            if (fs::is_directory(to, ec)) // deleted by the game, and empty since the removals
                fs::remove(to, ec);
#ifdef _WIN32
            // Windows does not replace a read-only file. The game may delete
            // one all the same (icon.sys), and has; one that it only opens
            // for writing was refused there (open).
            if (fs::exists(to, ec) && !writable(to))
                fs::permissions(to, fs::perms::owner_write, fs::perm_options::add, ec);
#endif
            if ((ec = renameHost(under(work, below(c->path)), to)))
                return failed(ec);
            touched = true;
        }
        flushFolder(onCard(folder));
        removeWorkFolder(work);
        keepVersion(m_card, folder, before);
        return {};
    }

    int32_t CardFiles::makeFolder(const std::string &path)
    {
        makeRoot();
        const What what = look(path);
        if (what != What::Nothing)
            return what == What::Folder ? kCardOk : kCardDenied;
        if (!possiblePath(path))
            return kCardNoEntry;
        const What parent = look(parentOf(path));
        if (parent != What::Folder)
            return parent == What::Nothing ? kCardNoEntry : kCardDenied;
        if (parentOf(path) == "/")
            m_groups.insert(changeKey(path)); // a new save, until its icon.sys
        if (inGroup(path))
        {
            addChange(Change::Kind::Folder, path);
            return kCardOk;
        }
        std::error_code ec;
        if (cardStep("make folder", onCard(path), ec))
            fs::create_directory(onCard(path), ec);
        if (ec)
        {
            complain("could not create", onCard(path), ec);
            return kCardDenied;
        }
        return kCardOk;
    }

    int32_t CardFiles::remove(const std::string &path)
    {
        if (path == "/")
            return kCardNoEntry;
        // The start of a save, also of one whose icon.sys is missing (it was
        // interrupted once): nothing on the card changes until its end.
        if (isLastFile(path) && isFolder(parentOf(path)))
            m_groups.insert(changeKey(saveFolderOf(path)));
        const What what = look(path);
        if (what == What::Nothing)
            return kCardNoEntry;
        const std::string key = changeKey(path);
        const fs::path host = onCard(path);
        std::error_code ec;

        if (what == What::Folder)
        {
            std::vector<CardEntry> entries;
            list(path, entries);
            if (!entries.empty())
                return kCardNotEmpty;
            if (parentOf(path) == "/")
            {
                // A whole save. What the game deleted in it before is still
                // on the card: the folder is moved away with it.
                if (fs::is_directory(host, ec))
                {
                    if (filesUnder(host).empty())
                    {
                        if (cardStep("remove", host, ec))
                            fs::remove_all(host, ec);
                    }
                    else
                    {
                        const fs::path aside = asideFolder(m_card, "removed");
                        fs::create_directory(aside, ec);
                        if (!ec)
                            ec = renameHost(host, aside / host.filename());
                    }
                    if (ec)
                    {
                        complain("could not remove", host, ec);
                        return kCardDenied;
                    }
                }
                forgetGroup(path);
                return kCardOk;
            }
        }
        else if (const Change *c = change(path); c && c->writers > 0)
            return kCardDenied; // still open: Windows says no as well

        if (inGroup(path))
        {
            m_changes.erase(key);
            if (fs::exists(host, ec))
                addChange(Change::Kind::Removed, path);
            return kCardOk;
        }
        const VersionBefore before = copyVersion(m_card, saveFolderOf(path));
        if (cardStep("remove", host, ec))
            fs::remove(host, ec);
        if (ec)
        {
            complain("could not remove", host, ec);
            if (!before.work.empty())
                removeWorkFolder(before.work);
            return kCardDenied;
        }
        keepVersion(m_card, saveFolderOf(path), before);
        return kCardOk;
    }

    // The game offers this only for a card that is not formatted, which this
    // card never is. All the same the saves are moved, not deleted.
    int32_t CardFiles::format()
    {
        m_changes.clear();
        m_groups.clear();
        std::error_code ec;
        if (fs::is_directory(m_card, ec) && !fs::is_empty(m_card, ec))
        {
            const fs::path aside = asideFolder(m_card, "formatted");
            if ((ec = renameHost(m_card, aside)))
            {
                complain("could not put aside", m_card, ec);
                return kCardNoEntry;
            }
            std::fprintf(stderr, "[saves] card formatted; what was on it is in %s\n", shownPath(aside).c_str());
        }
        ec.clear();
        fs::create_directories(m_card, ec);
        return ec ? kCardNoEntry : kCardOk;
    }
}
