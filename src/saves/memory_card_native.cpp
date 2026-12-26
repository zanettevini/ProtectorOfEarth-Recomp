// memory_card_native.cpp: the game's memory card library as the port's own code (findings/78).
//
// WHAT IT IS FOR
//   Sony's libmc is linked into the game (0x001C2088-0x001C2F6F). Its 12
//   functions were bound to PS2Recomp's generic handlers (ben10_poe.toml,
//   findings/18 s.2-3), which keep each card as a folder and write the files
//   in place: a program that stopped in the middle of a save left the save
//   damaged. Here they are the port's own, with the same folder, the same
//   files and the same answers to the game, and with saves that are whole
//   whenever the program stops (card_files.h).
//
// WHAT THE GAME CALLS (findings/78 s.2)
//   Every function starts one command and returns 0; sceMcSync then gives
//   the command's number and result once, and -1 when there is none. The
//   work is done inside the call, as in PS2Recomp's handlers, so sceMcSync
//   never has to say "still working" (0).
//   Not in the executable, so not here: seek, flush, set file info,
//   unformat, rename, entry space.
//
// HOW IT HOOKS IN
//   A game override replaces the 12 bound functions. BEN10_NATIVE_SAVES=0
//   leaves PS2Recomp's handlers; both use the same folder
//   (PS2Runtime::getIoPaths().mcRoot, set by save_location.cpp), so a card
//   can go from one to the other and back.
//
// OPTIONS (environment)
//   BEN10_NATIVE_SAVES=0   PS2Recomp's handlers, as before
//   BEN10_TRACE_MC=1       a "[MC] ..." line for each command

#include "memory_card_native.h"

#include "card_files.h"
#include "../diagnostics/hitch_log.h" // relative: the tests have no src/ include path

#include "game_overrides.h"
#include "ps2_runtime.h"
#include "ps2_runtime_macros.h"
#include "runtime/ps2_memory.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace ben10::saves
{
    namespace
    {
        // The command numbers sceMcSync gives back (XMCSERV's, findings/18 s.2).
        enum CardCommand : int32_t
        {
            kCommandGetInfo = 0x01,
            kCommandOpen = 0x02,
            kCommandClose = 0x03,
            kCommandRead = 0x05,
            kCommandWrite = 0x06,
            kCommandMkdir = 0x0B,
            kCommandChdir = 0x0C,
            kCommandGetDir = 0x0D,
            kCommandDelete = 0x0F,
            kCommandFormat = 0x10,
        };

        constexpr int32_t kPs2Card = 2;          // GetInfo's type
        constexpr int32_t kFormattedCard = 1;    // GetInfo's format word
        constexpr int32_t kFreeClusters = 0x2000; // always "empty": 8 MB of 1 KB clusters
        constexpr size_t kPathLimit = 1024;      // the library's name field
        constexpr size_t kOpenFileLimit = 32;

        // One entry of GetDir's table: 64 bytes, sceMcTblGetDir.
        struct GuestTime
        {
            uint8_t unused, second, minute, hour, day, month;
            uint16_t year;
        };
        struct GuestEntry
        {
            GuestTime created;    // +0x00
            GuestTime modified;   // +0x08
            uint32_t size;        // +0x10, the game reads this one (FUN_001372B8)
            uint16_t attributes;  // +0x14
            uint16_t unused1;
            uint32_t unused2;
            uint32_t pdaNumber;
            char name[32];        // +0x20, and this one
        };
        static_assert(sizeof(GuestEntry) == 64);
        // readable, writeable, "closed" and "exists", and file or folder
        constexpr uint16_t kFileAttributes = 0x8093u;
        constexpr uint16_t kFolderAttributes = 0x80A3u;

        struct OpenCardFile
        {
            int port = 0;
            std::unique_ptr<CardFile> file;
        };

        struct CardLibrary
        {
            std::mutex lock; // the game calls from one thread; cheap all the same
            std::array<std::unique_ptr<CardFiles>, 2> cards;
            std::array<std::string, 2> currentFolder{"/", "/"};
            std::map<int32_t, OpenCardFile> files;
            int32_t nextFile = 1;
            // The command sceMcSync has not reported yet.
            bool waiting = false;
            int32_t command = 0;
            int32_t result = 0;
        };

        // Never destroyed: main() ends with std::_Exit, other ends must not
        // run into a half-destroyed one.
        CardLibrary &library()
        {
            static CardLibrary *instance = new CardLibrary;
            return *instance;
        }

        // Read at the first command, when ben10_poe.ini has been read.
        bool traceCard()
        {
            static const bool on = [] {
                const char *trace = std::getenv("BEN10_TRACE_MC");
                return trace && *trace && std::strcmp(trace, "0") != 0;
            }();
            return on;
        }

        int32_t cardArgument(const R5900Context *ctx, int reg) { return static_cast<int32_t>(getRegU32(ctx, reg)); }

        // `size` bytes of guest memory, or null when they are not all there:
        // both ends go through the runtime's accessor, which folds the
        // address, so a range over the end of RAM comes back in two pieces.
        uint8_t *guestBytes(uint8_t *rdram, uint32_t address, size_t size)
        {
            if (address == 0u || size == 0u || size - 1u > 0xFFFFFFFFu - address)
                return nullptr;
            uint8_t *first = getMemPtr(rdram, address);
            uint8_t *last = getMemPtr(rdram, address + static_cast<uint32_t>(size - 1u));
            if (!first || !last || last < first || static_cast<size_t>(last - first) != size - 1u)
                return nullptr;
            return first;
        }

        void storeWord(uint8_t *rdram, uint32_t address, int32_t value)
        {
            if (uint8_t *out = guestBytes(rdram, address, sizeof(value)))
                std::memcpy(out, &value, sizeof(value));
        }

        std::string guestText(const uint8_t *rdram, uint32_t address)
        {
            std::string text;
            for (size_t i = 0; address != 0u && i < kPathLimit && address <= 0xFFFFFFFFu - i; ++i)
            {
                const uint8_t *c = getConstMemPtr(rdram, address + static_cast<uint32_t>(i));
                if (!c || *c == 0u)
                    break;
                text.push_back(static_cast<char>(*c));
            }
            return text;
        }

        CardFiles *cardAt(CardLibrary &lib, int32_t port, int32_t slot)
        {
            if (port < 0 || port >= static_cast<int32_t>(lib.cards.size()) || slot != 0)
                return nullptr;
            // The folder is asked for each time, as PS2Recomp's handlers do;
            // it changes only before the game starts (save_location.cpp).
            std::filesystem::path folder = cardFolder(PS2Runtime::getIoPaths().mcRoot, port);
            std::unique_ptr<CardFiles> &card = lib.cards[static_cast<size_t>(port)];
            if (!card || card->folder() != folder)
                card = std::make_unique<CardFiles>(std::move(folder));
            return card.get();
        }

        // The game's path as an absolute one on the card: from the current
        // folder unless it starts with "/", "\" as "/", "." and ".." worked
        // out here, so nothing can lead out of the card's folder.
        std::string cardPath(const CardLibrary &lib, int32_t port, std::string text)
        {
            std::replace(text.begin(), text.end(), '\\', '/');
            const bool prefix = text.size() >= 4u && (text[0] == 'm' || text[0] == 'M') &&
                                (text[1] == 'c' || text[1] == 'C') && (text[2] == '0' || text[2] == '1') &&
                                text[3] == ':';
            if (prefix)
                text.erase(0, 4);
            if (text.empty() || text.front() != '/')
                text = lib.currentFolder[static_cast<size_t>(port)] + "/" + text;
            std::vector<std::string> parts;
            for (size_t start = 0; start < text.size();)
            {
                const size_t end = std::min(text.find('/', start), text.size());
                std::string part = text.substr(start, end - start);
                start = end + 1u;
                if (part.empty() || part == ".")
                    continue;
                if (part != "..")
                    parts.push_back(std::move(part));
                else if (!parts.empty())
                    parts.pop_back();
            }
            std::string path;
            for (const std::string &part : parts)
                path += "/" + part;
            return path.empty() ? std::string("/") : path;
        }

        // "*" and "?" as in GetDir's names; capitals count.
        bool matchesPattern(const char *pattern, const char *name)
        {
            const char *star = nullptr;
            const char *retry = nullptr;
            while (*name != '\0')
            {
                if (*pattern == '*')
                {
                    star = pattern++;
                    retry = name;
                }
                else if (*pattern == '?' || *pattern == *name)
                {
                    ++pattern;
                    ++name;
                }
                else if (star)
                {
                    pattern = star + 1;
                    name = ++retry;
                }
                else
                    return false;
            }
            while (*pattern == '*')
                ++pattern;
            return *pattern == '\0';
        }

        GuestEntry guestEntry(const std::string &name, bool folder, uint32_t size, std::time_t modified)
        {
            GuestEntry entry;
            std::memset(&entry, 0, sizeof(entry));
            std::tm time{};
#ifdef _WIN32
            const bool known = localtime_s(&time, &modified) == 0;
#else
            const bool known = localtime_r(&modified, &time) != nullptr;
#endif
            if (known)
            {
                entry.modified.second = static_cast<uint8_t>(time.tm_sec);
                entry.modified.minute = static_cast<uint8_t>(time.tm_min);
                entry.modified.hour = static_cast<uint8_t>(time.tm_hour);
                entry.modified.day = static_cast<uint8_t>(time.tm_mday);
                entry.modified.month = static_cast<uint8_t>(time.tm_mon + 1);
                entry.modified.year = static_cast<uint16_t>(time.tm_year + 1900);
            }
            entry.created = entry.modified;
            entry.size = folder ? 0u : size;
            entry.attributes = folder ? kFolderAttributes : kFileAttributes;
            std::memcpy(entry.name, name.data(), std::min(name.size(), sizeof(entry.name) - 1u));
            return entry;
        }

        // The end of every command: what sceMcSync will say, and 0 to the
        // game (the command was started).
        void commandDone(CardLibrary &lib, R5900Context *ctx, int32_t command, int32_t result, const char *name,
                         const std::string &detail = {})
        {
            lib.waiting = true;
            lib.command = command;
            lib.result = result;
            setReturnS32(ctx, 0);
            if (traceCard())
                std::fprintf(stderr, "[MC] %s %s-> %d\n", name, detail.empty() ? "" : (detail + " ").c_str(), result);
        }

        // Every function below starts with this. The first line: back to
        // $ra, also when the scheduler resumed the call (findings/48 s.5).
        struct CardCall
        {
            explicit CardCall(R5900Context *ctx) : lib(library()), hold(lib.lock)
            {
                ctx->pc = getRegU32(ctx, 31);
            }
            CardLibrary &lib;
            std::lock_guard<std::mutex> hold;
        };

        using CardTimer = hitch_log::Scope;
        constexpr hitch_log::Cause kCardCause = hitch_log::Cause::MemoryCard;

        void closeAll(CardLibrary &lib)
        {
            for (auto &[number, open] : lib.files)
                if (CardFiles *card = lib.cards[static_cast<size_t>(open.port)].get())
                    card->close(*open.file);
            lib.files.clear();
        }

        // sceMcInit (0x001C2088)
        void cardInit(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            CardCall call(ctx);
            CardTimer timed(kCardCause);
            closeAll(call.lib);
            call.lib.currentFolder.fill("/");
            call.lib.nextFile = 1;
            call.lib.waiting = false;
            call.lib.command = 0;
            call.lib.result = 0;
            for (int32_t port = 0; port < static_cast<int32_t>(call.lib.cards.size()); ++port)
                cardAt(call.lib, port, 0)->makeRoot();
            setReturnS32(ctx, 0);
        }

        // sceMcGetInfo (0x001C2948): port, slot, *type, *free, *format. The
        // game asks once per frame in its menus: no file is looked at.
        void cardGetInfo(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            CardCall call(ctx);
            const bool present = cardAt(call.lib, cardArgument(ctx, 4), cardArgument(ctx, 5)) != nullptr;
            storeWord(rdram, getRegU32(ctx, 6), present ? kPs2Card : 0);
            storeWord(rdram, getRegU32(ctx, 7), present ? kFreeClusters : 0);
            storeWord(rdram, getRegU32(ctx, 8), present ? kFormattedCard : 0);
            commandDone(call.lib, ctx, kCommandGetInfo, present ? kCardOk : kCardNoEntry, "GetInfo");
        }

        // sceMcOpen (0x001C22C8): port, slot, name, flags. The result is the
        // file's number.
        void cardOpen(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            CardCall call(ctx);
            CardTimer timed(kCardCause);
            CardLibrary &lib = call.lib;
            const int32_t port = cardArgument(ctx, 4);
            const uint32_t flags = getRegU32(ctx, 7);
            const std::string name = guestText(rdram, getRegU32(ctx, 6));
            int32_t result = kCardNoEntry;
            if (CardFiles *card = cardAt(lib, port, cardArgument(ctx, 5)))
            {
                std::unique_ptr<CardFile> file;
                result = lib.files.size() >= kOpenFileLimit ? int32_t(kCardTooManyOpen)
                                                            : card->open(cardPath(lib, port, name), flags, file);
                if (result == kCardOk)
                {
                    while (lib.nextFile <= 0 || lib.files.count(lib.nextFile) != 0u)
                        lib.nextFile = lib.nextFile <= 0 || lib.nextFile == INT32_MAX ? 1 : lib.nextFile + 1;
                    result = lib.nextFile;
                    lib.nextFile = lib.nextFile == INT32_MAX ? 1 : lib.nextFile + 1;
                    lib.files[result] = OpenCardFile{port, std::move(file)};
                }
            }
            commandDone(lib, ctx, kCommandOpen, result, "Open", name);
        }

        // sceMcClose (0x001C2428): file. For the last file of a save this is
        // where the save goes on the card (card_files.h).
        void cardClose(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            CardCall call(ctx);
            CardTimer timed(kCardCause);
            int32_t result = kCardNoEntry;
            if (const auto it = call.lib.files.find(cardArgument(ctx, 4)); it != call.lib.files.end())
            {
                result = call.lib.cards[static_cast<size_t>(it->second.port)]->close(*it->second.file);
                call.lib.files.erase(it);
            }
            commandDone(call.lib, ctx, kCommandClose, result, "Close");
        }

        // sceMcRead (0x001C2598): file, buffer, size. The result is the
        // number of bytes, 0 at the end of the file.
        void cardRead(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            CardCall call(ctx);
            CardTimer timed(kCardCause);
            const int32_t size = cardArgument(ctx, 6);
            const auto it = call.lib.files.find(cardArgument(ctx, 4));
            int32_t result = 0;
            if (size > 0)
            {
                uint8_t *to = guestBytes(rdram, getRegU32(ctx, 5), static_cast<size_t>(size));
                result = it == call.lib.files.end() ? int32_t(kCardNoEntry)
                         : !to                      ? int32_t(kCardDenied)
                                                    : call.lib.cards[static_cast<size_t>(it->second.port)]->read(
                                                          *it->second.file, to, static_cast<size_t>(size));
            }
            commandDone(call.lib, ctx, kCommandRead, result, "Read");
        }

        // sceMcWrite (0x001C26B0): file, buffer, size.
        void cardWrite(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            CardCall call(ctx);
            CardTimer timed(kCardCause);
            const int32_t size = cardArgument(ctx, 6);
            const auto it = call.lib.files.find(cardArgument(ctx, 4));
            int32_t result = 0;
            if (size > 0)
            {
                const uint8_t *from = guestBytes(rdram, getRegU32(ctx, 5), static_cast<size_t>(size));
                result = it == call.lib.files.end() ? int32_t(kCardNoEntry)
                         : !from                    ? int32_t(kCardDenied)
                                                    : call.lib.cards[static_cast<size_t>(it->second.port)]->write(
                                                          *it->second.file, from, static_cast<size_t>(size));
            }
            commandDone(call.lib, ctx, kCommandWrite, result, "Write");
        }

        // sceMcMkdir (0x001C23F0): port, slot, name.
        void cardMkdir(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            CardCall call(ctx);
            CardTimer timed(kCardCause);
            const int32_t port = cardArgument(ctx, 4);
            const std::string name = guestText(rdram, getRegU32(ctx, 6));
            CardFiles *card = cardAt(call.lib, port, cardArgument(ctx, 5));
            commandDone(call.lib, ctx, kCommandMkdir,
                        card ? card->makeFolder(cardPath(call.lib, port, name)) : int32_t(kCardNoEntry), "Mkdir",
                        name);
        }

        // sceMcDelete (0x001C2EB8): port, slot, name.
        void cardDelete(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            CardCall call(ctx);
            CardTimer timed(kCardCause);
            const int32_t port = cardArgument(ctx, 4);
            const std::string name = guestText(rdram, getRegU32(ctx, 6));
            CardFiles *card = cardAt(call.lib, port, cardArgument(ctx, 5));
            commandDone(call.lib, ctx, kCommandDelete,
                        card ? card->remove(cardPath(call.lib, port, name)) : int32_t(kCardNoEntry), "Delete", name);
        }

        // sceMcChdir (0x001C2CA8): port, slot, new folder, *current folder
        // (the game passes 0 there). An empty name keeps the folder.
        void cardChdir(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            CardCall call(ctx);
            CardTimer timed(kCardCause);
            const int32_t port = cardArgument(ctx, 4);
            const std::string name = guestText(rdram, getRegU32(ctx, 6));
            std::string current = "/";
            int32_t result = kCardNoEntry;
            if (CardFiles *card = cardAt(call.lib, port, cardArgument(ctx, 5)))
            {
                std::string &folder = call.lib.currentFolder[static_cast<size_t>(port)];
                const std::string wanted = name.empty() ? folder : cardPath(call.lib, port, name);
                if (wanted == "/")
                    card->makeRoot();
                if (card->isFolder(wanted))
                {
                    folder = wanted;
                    result = kCardOk;
                }
                current = folder;
            }
            if (uint8_t *out = guestBytes(rdram, getRegU32(ctx, 7), current.size() + 1u))
                std::memcpy(out, current.c_str(), current.size() + 1u);
            commandDone(call.lib, ctx, kCommandChdir, result, "Chdir", name);
        }

        // sceMcGetDir (0x001C2AC8): port, slot, name, mode, entries, table.
        // The result is the number of entries, "." and ".." included. Mode 1
        // ("go on where the last call stopped") starts again, as PS2Recomp's
        // handler does: the only code that uses it, FUN_00137088, is never
        // started by the game (findings/78 s.2).
        void cardGetDir(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            CardCall call(ctx);
            CardTimer timed(kCardCause);
            const int32_t port = cardArgument(ctx, 4);
            const std::string name = guestText(rdram, getRegU32(ctx, 6));
            const int32_t limit = cardArgument(ctx, 8);
            const uint32_t table = getRegU32(ctx, 9);
            int32_t result = kCardNoEntry;
            if (CardFiles *card = cardAt(call.lib, port, cardArgument(ctx, 5)))
            {
                std::string folder = cardPath(call.lib, port, name);
                std::string pattern = "*";
                if (folder.find_first_of("*?") != std::string::npos || !card->isFolder(folder))
                {
                    const size_t slash = folder.rfind('/');
                    pattern = folder.substr(slash + 1u);
                    folder.resize(std::max<size_t>(slash, 1u));
                    if (pattern.empty()) // the root, and it is missing
                        pattern = "*";
                }
                if (folder == "/")
                    card->makeRoot();
                std::vector<CardEntry> found;
                if (card->list(folder, found))
                {
                    std::vector<GuestEntry> entries;
                    const std::time_t now = std::time(nullptr);
                    for (const char *special : {".", ".."})
                        if (matchesPattern(pattern.c_str(), special))
                            entries.push_back(guestEntry(special, true, 0u, now));
                    for (const CardEntry &entry : found)
                        if (matchesPattern(pattern.c_str(), entry.name.c_str()))
                            entries.push_back(guestEntry(entry.name, entry.folder, entry.size, entry.modified));
                    const size_t count = std::min(entries.size(), limit > 0 ? static_cast<size_t>(limit) : 0u);
                    result = static_cast<int32_t>(count);
                    if (count != 0u && table != 0u)
                    {
                        if (uint8_t *out = guestBytes(rdram, table, count * sizeof(GuestEntry)))
                            std::memcpy(out, entries.data(), count * sizeof(GuestEntry));
                        else
                            result = kCardDenied;
                    }
                }
            }
            commandDone(call.lib, ctx, kCommandGetDir, result, "GetDir", name);
        }

        // sceMcFormat (0x001C2DE8): port, slot. The saves are moved to a
        // folder beside the card (card_files.cpp).
        void cardFormat(uint8_t *, R5900Context *ctx, PS2Runtime *)
        {
            CardCall call(ctx);
            CardTimer timed(kCardCause);
            const int32_t port = cardArgument(ctx, 4);
            int32_t result = kCardNoEntry;
            if (CardFiles *card = cardAt(call.lib, port, cardArgument(ctx, 5)))
            {
                std::erase_if(call.lib.files, [&](const auto &open) { return open.second.port == port; });
                result = card->format();
                if (result == kCardOk)
                    call.lib.currentFolder[static_cast<size_t>(port)] = "/";
            }
            commandDone(call.lib, ctx, kCommandFormat, result, "Format");
        }

        // sceMcSync (0x001C2828): mode, *command, *result. 1 when a command
        // is reported, -1 when there was none. The mode (0 waits, 1 polls)
        // makes no difference: a command is always done.
        void cardSync(uint8_t *rdram, R5900Context *ctx, PS2Runtime *)
        {
            CardCall call(ctx);
            if (!call.lib.waiting)
            {
                setReturnS32(ctx, -1);
                return;
            }
            call.lib.waiting = false;
            storeWord(rdram, getRegU32(ctx, 5), call.lib.command);
            storeWord(rdram, getRegU32(ctx, 6), call.lib.result);
            setReturnS32(ctx, 1);
        }

        constexpr CardFunction kCardFunctions[] = {
            {0x001C2088u, "sceMcInit", &cardInit},       {0x001C22C8u, "sceMcOpen", &cardOpen},
            {0x001C23F0u, "sceMcMkdir", &cardMkdir},     {0x001C2428u, "sceMcClose", &cardClose},
            {0x001C2598u, "sceMcRead", &cardRead},       {0x001C26B0u, "sceMcWrite", &cardWrite},
            {0x001C2828u, "sceMcSync", &cardSync},       {0x001C2948u, "sceMcGetInfo", &cardGetInfo},
            {0x001C2AC8u, "sceMcGetDir", &cardGetDir},   {0x001C2CA8u, "sceMcChdir", &cardChdir},
            {0x001C2DE8u, "sceMcFormat", &cardFormat},   {0x001C2EB8u, "sceMcDelete", &cardDelete},
        };

        void applyNativeCard(PS2Runtime &runtime)
        {
            if (const char *off = std::getenv("BEN10_NATIVE_SAVES"); off && off[0] == '0')
            {
                std::fprintf(stderr, "[saves] BEN10_NATIVE_SAVES=0: PS2Recomp's memory card handlers\n");
                return;
            }
            // All or none: they share one list of open files and one command.
            for (const CardFunction &f : kCardFunctions)
                if (!runtime.lookupFunction(f.address))
                {
                    std::fprintf(stderr, "[saves] %s (0x%08X) not found: PS2Recomp's memory card handlers stay\n",
                                 f.name, f.address);
                    return;
                }
            for (const CardFunction &f : kCardFunctions)
                runtime.replaceFunction(f.address, f.function);
            std::fprintf(stderr, "[saves] the memory card library is the port's own (%zu functions)\n",
                         std::size(kCardFunctions));
        }
    }

    std::span<const CardFunction> cardFunctions() { return kCardFunctions; }

    void forgetCards()
    {
        CardLibrary &lib = library();
        std::lock_guard<std::mutex> hold(lib.lock);
        for (auto &card : lib.cards)
            card.reset();
        lib.files.clear();
        lib.currentFolder.fill("/");
        lib.nextFile = 1;
        lib.waiting = false;
    }
}

PS2_REGISTER_GAME_OVERRIDE("Native memory card (BEN10_NATIVE_SAVES)", "SLUS_216.61", 0x00100008u, 0u,
                           &ben10::saves::applyNativeCard);
