// test_memory_card.cpp: the port's memory card library
// (src/saves/memory_card_native.cpp, card_files.cpp, findings/78).
//
// Where the expected values come from:
//   - the answers to the game: PS2Recomp's own handlers (MemoryCard.cpp),
//     which the game was played with. The same calls go to both, each with a
//     card folder and a guest memory of its own;
//   - the game's order of calls: findings/78 s.2;
//   - "a save is the old one or the new one": card_files.h.
// The cards are made up here: random bytes under the names of the game's
// files. No save of a player and nothing of the game is used.

#include "../../src/saves/card_files.cpp"
#include "../../src/saves/memory_card_native.cpp"

#include "ps2_stubs.h"

#include <gtest/gtest.h>

#include <cmath>
#include <fstream>
#include <functional>
#include <random>
#include <stdexcept>
#include <thread>
#ifdef _WIN32
#include <share.h>
#endif
#ifndef _WIN32
#include <csignal>
#include <sys/wait.h>
#endif

namespace
{
    namespace fs = std::filesystem;
    using Bytes = std::vector<uint8_t>;
    using Handler = void (*)(uint8_t *, R5900Context *, PS2Runtime *);

    constexpr uint32_t kText = 0x00200000u;   // names
    constexpr uint32_t kWords = 0x00201000u;  // what sceMcSync and GetInfo write
    constexpr uint32_t kTable = 0x00202000u;  // GetDir's table
    constexpr uint32_t kBuffer = 0x00210000u; // file data
    constexpr size_t kBufferSize = 0x20000u;
    constexpr const char *kSave = "/BASLUS-21661";

    enum Function
    {
        Init, Open, Mkdir, Close, Read, Write, Sync, GetInfo, GetDir, Chdir, Format, Delete, FunctionCount
    };
    constexpr Handler kOldHandlers[FunctionCount] = {
        &ps2_stubs::sceMcInit,  &ps2_stubs::sceMcOpen, &ps2_stubs::sceMcMkdir,   &ps2_stubs::sceMcClose,
        &ps2_stubs::sceMcRead,  &ps2_stubs::sceMcWrite, &ps2_stubs::sceMcSync,   &ps2_stubs::sceMcGetInfo,
        &ps2_stubs::sceMcGetDir, &ps2_stubs::sceMcChdir, &ps2_stubs::sceMcFormat, &ps2_stubs::sceMcDelete};

    // One set of handlers with a card folder and a guest memory.
    struct Side
    {
        bool native = false;
        fs::path card;
        std::vector<uint8_t> ram = std::vector<uint8_t>(PS2_RAM_SIZE, 0u);

        void use() const
        {
            PS2Runtime::IoPaths paths = PS2Runtime::getIoPaths();
            paths.mcRoot = card;
            PS2Runtime::setIoPaths(paths);
        }
        int32_t call(Function function, std::initializer_list<uint32_t> arguments)
        {
            use();
            R5900Context ctx{};
            int reg = 4;
            for (const uint32_t argument : arguments)
            {
                SET_GPR_U32(&ctx, reg, argument); // a macro: `reg` more than once
                ++reg;
            }
            SET_GPR_U32(&ctx, 31, 0x00123450u);
            (native ? Handler(ben10::saves::cardFunctions()[function].function) : kOldHandlers[function])(ram.data(),
                                                                                                          &ctx, nullptr);
            if (native)
            {
                EXPECT_EQ(ctx.pc, 0x00123450u);
            }
            return static_cast<int32_t>(getRegU32(&ctx, 2));
        }
        uint32_t text(const std::string &value)
        {
            std::memset(&ram[kText], 0, 0x600u);
            std::memcpy(&ram[kText], value.c_str(), value.size() + 1u);
            return kText;
        }
        int32_t word(uint32_t address) const
        {
            int32_t value;
            std::memcpy(&value, &ram[address], sizeof(value));
            return value;
        }
        struct Reported
        {
            int32_t sync = 0, command = 0, result = 0;
            bool operator==(const Reported &) const = default;
        };
        Reported sync()
        {
            std::memset(&ram[kWords], 0x5A, 8u);
            Reported r;
            r.sync = call(Sync, {0u, kWords, kWords + 4u});
            r.command = word(kWords);
            r.result = word(kWords + 4u);
            return r;
        }
        // The command and its result, as the game gets them.
        int32_t run(Function function, std::initializer_list<uint32_t> arguments)
        {
            EXPECT_EQ(call(function, arguments), 0);
            const Reported r = sync();
            EXPECT_EQ(r.sync, 1);
            return r.result;
        }
    };

    Bytes readHost(const fs::path &path)
    {
        std::ifstream file(path, std::ios::binary);
        return Bytes(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    }
    void writeHost(const fs::path &path, const Bytes &bytes)
    {
        fs::create_directories(path.parent_path());
        std::ofstream(path, std::ios::binary).write(reinterpret_cast<const char *>(bytes.data()),
                                                    static_cast<std::streamsize>(bytes.size()));
    }
    // Every file and folder below `root`: relative name -> content.
    std::map<std::string, Bytes> tree(const fs::path &root)
    {
        std::map<std::string, Bytes> result;
        if (!fs::exists(root))
            return result;
        for (const auto &entry : fs::recursive_directory_iterator(root))
        {
            const std::string name = entry.path().lexically_relative(root).generic_string();
            result[entry.is_directory() ? name + "/" : name] = entry.is_directory() ? Bytes() : readHost(entry.path());
        }
        return result;
    }

    // A save as the game writes it: the data, three icons, icon.sys.
    struct Save
    {
        std::vector<std::pair<std::string, Bytes>> files;
    };
    Bytes randomBytes(std::mt19937 &random, size_t size)
    {
        Bytes bytes(size);
        for (uint8_t &byte : bytes)
            byte = static_cast<uint8_t>(random());
        return bytes;
    }
    Save makeSave(uint32_t seed, bool sameIcons = true)
    {
        std::mt19937 random(seed);
        std::mt19937 icons(sameIcons ? 7u : seed + 1000u);
        Save save;
        save.files.emplace_back("BASLUS-21661", randomBytes(random, 0x5FD8u));
        save.files.emplace_back("list.ico", randomBytes(icons, 30000u));
        save.files.emplace_back("copy.ico", randomBytes(icons, 20001u));
        save.files.emplace_back("del.ico", randomBytes(icons, 9u));
        save.files.emplace_back("icon.sys", randomBytes(icons, 0x3C4u));
        return save;
    }

    // --- The game's state machines (findings/78 s.2), result by result -----

    using Log = std::vector<int32_t>;

    // FUN_001372B8: the size of a file, from the folder's list.
    int32_t gameFind(Side &side, const std::string &name, Log &log)
    {
        const int32_t count = side.run(GetDir, {0u, 0u, side.text(std::string(kSave) + "/*"), 0u, 20u, kTable});
        log.push_back(count);
        for (int32_t i = 0; i < count; ++i)
        {
            const uint8_t *entry = &side.ram[kTable + size_t(i) * 64u];
            if (name == reinterpret_cast<const char *>(entry + 0x20))
            {
                int32_t size;
                std::memcpy(&size, entry + 0x10, sizeof(size));
                log.push_back(size);
                return size;
            }
        }
        return count < 0 ? count : -1;
    }
    // FUN_00137538. False: the game shows that the save failed.
    bool gameWrite(Side &side, const std::string &name, const Bytes &bytes, Log &log)
    {
        const auto step = [&](int32_t result) {
            log.push_back(result);
            return result >= 0;
        };
        if (!step(side.run(GetDir, {0u, 0u, side.text(kSave), 0u, 1u, kTable})) ||
            !step(side.run(GetDir, {0u, 0u, side.text(std::string(kSave) + "/*"), 0u, 20u, kTable})) ||
            !step(side.run(Chdir, {0u, 0u, side.text(kSave), 0u})))
            return false;
        const int32_t file = side.run(Open, {0u, 0u, side.text(name), 0x202u});
        if (!step(file))
            return false;
        std::memcpy(&side.ram[kBuffer], bytes.data(), bytes.size());
        if (!step(side.run(Write, {uint32_t(file), kBuffer, uint32_t(bytes.size())})))
            return false; // the game does not close the file then
        return step(side.run(Close, {uint32_t(file)}));
    }
    // FUN_001378D8.
    int32_t gameDelete(Side &side, const std::string &name, Log &log)
    {
        log.push_back(side.run(Chdir, {0u, 0u, side.text(kSave), 0u}));
        log.push_back(side.run(Delete, {0u, 0u, side.text(name)}));
        return log.back();
    }
    // FUN_00137A30: reads into guest memory.
    Bytes gameRead(Side &side, const std::string &name, uint32_t size, Log &log)
    {
        log.push_back(side.run(Chdir, {0u, 0u, side.text(kSave), 0u}));
        const int32_t file = side.run(Open, {0u, 0u, side.text(name), 1u});
        log.push_back(file);
        if (file < 0)
            return {};
        std::memset(&side.ram[kBuffer], 0, kBufferSize);
        const int32_t count = side.run(Read, {uint32_t(file), kBuffer, size});
        log.push_back(count);
        log.push_back(side.run(Close, {uint32_t(file)}));
        return Bytes(&side.ram[kBuffer], &side.ram[kBuffer] + std::max(count, 0));
    }
    void gameInit(Side &side, Log &log)
    {
        log.push_back(side.call(Init, {}));
        log.push_back(side.sync().sync);
    }
    // FUN_001359A0 after FUN_00135490 (a new save) or FUN_00135698 (icon.sys
    // deleted, the old data read, then all five files written).
    bool gameSave(Side &side, const Save &save, Log &log)
    {
        const int32_t there = side.run(GetDir, {0u, 0u, side.text(kSave), 0u, 1u, kTable});
        log.push_back(there);
        if (there <= 0)
            log.push_back(side.run(Mkdir, {0u, 0u, side.text(kSave)}));
        else
        {
            gameDelete(side, "icon.sys", log);
            if (gameFind(side, "BASLUS-21661", log) == 0x5FD8)
                gameRead(side, "BASLUS-21661", 0x5FD8u, log);
        }
        for (const auto &[name, bytes] : save.files)
            if (!gameWrite(side, name, bytes, log))
                return false;
        return true;
    }
    // FUN_00135C08: icon.sys of 0x3C4 bytes, data of 0x5FD8.
    Bytes gameLoad(Side &side, Log &log)
    {
        if (gameFind(side, "icon.sys", log) != 0x3C4 || gameFind(side, "BASLUS-21661", log) != 0x5FD8)
            return {};
        return gameRead(side, "BASLUS-21661", 0x5FD8u, log);
    }

    // --- Stopping and failing at a chosen step ------------------------------

    struct Stopped : std::runtime_error
    {
        Stopped() : std::runtime_error("stopped") {}
    };
    int g_step = 0;
    int g_stopAt = -1;
    std::function<std::error_code(const char *, const fs::path &)> g_failing;

    std::error_code countStep(const char *what, const fs::path &path)
    {
        if (g_step++ == g_stopAt)
            throw Stopped();
        return g_failing ? g_failing(what, path) : std::error_code();
    }

    struct MemoryCard : testing::Test
    {
        fs::path root = fs::path(testing::TempDir()) /
                        (std::string("card-") + testing::UnitTest::GetInstance()->current_test_info()->name());
        Side old, port;

        // What the end of the process does: nothing in memory, no locks.
        static void endProcess()
        {
            ben10::saves::forgetCards();
            for (const auto &[file, fd] : ben10::saves::heldLocks())
                ::close(fd);
            ben10::saves::heldLocks().clear();
        }
        void clear()
        {
            endProcess();
            fs::remove_all(root);
        }

        void SetUp() override
        {
            clear();
            old.card = root / "old" / "mc0";
            port.card = root / "new" / "mc0";
            port.native = true;
            g_step = 0;
            g_stopAt = -1;
            g_failing = nullptr;
            ben10::saves::setCardStepHook(nullptr);
        }
        void TearDown() override
        {
            ben10::saves::setCardStepHook(nullptr);
            old.call(Init, {}); // lets go of its files
            clear();
        }

        // The tables' times may differ by the moment between the two runs.
        void compareTables(int32_t count)
        {
            for (int32_t i = 0; i < count; ++i)
            {
                const uint8_t *a = &old.ram[kTable + size_t(i) * 64u];
                const uint8_t *b = &port.ram[kTable + size_t(i) * 64u];
                EXPECT_EQ(std::memcmp(a + 0x10, b + 0x10, 0x30u), 0)
                    << (a + 0x20) << " / " << (b + 0x20) << " entry " << i;
                EXPECT_EQ(std::memcmp(b, b + 8, 8u), 0);
                const auto seconds = [](const uint8_t *t) {
                    std::tm tm{};
                    tm.tm_sec = t[1], tm.tm_min = t[2], tm.tm_hour = t[3], tm.tm_mday = t[4], tm.tm_mon = t[5] - 1;
                    tm.tm_year = (t[6] | (t[7] << 8)) - 1900;
                    tm.tm_isdst = -1;
                    return std::mktime(&tm);
                };
                EXPECT_LE(std::abs(double(seconds(a) - seconds(b))), 3.0) << (a + 0x20);
            }
        }

        // The save on the card, read by PS2Recomp's handlers.
        Bytes loadWithOldHandlers(const fs::path &card)
        {
            Side reader;
            reader.card = card;
            Log log;
            gameInit(reader, log);
            Bytes bytes = gameLoad(reader, log);
            reader.call(Init, {});
            return bytes;
        }
        static bool holds(const fs::path &card, const Save &save)
        {
            for (const auto &[name, bytes] : save.files)
                if (readHost(card / "BASLUS-21661" / name) != bytes)
                    return false;
            return tree(card).size() == save.files.size() + 1u;
        }
        // Every file whole, from one of the two saves: 1 or 2 by the data,
        // which decides what the game loads; 0 when anything is torn or missing.
        static int whichSave(const fs::path &card, const Save &one, const Save &two)
        {
            for (size_t i = 0; i < one.files.size(); ++i)
            {
                const Bytes bytes = readHost(card / "BASLUS-21661" / one.files[i].first);
                if (bytes != one.files[i].second && bytes != two.files[i].second)
                    return 0;
            }
            if (tree(card).size() != one.files.size() + 1u)
                return 0;
            return readHost(card / "BASLUS-21661" / "BASLUS-21661") == two.files[0].second ? 2 : 1;
        }
        // The folders beside the card whose names start with "mc0-<kind>-".
        std::vector<fs::path> aside(const std::string &kind) const
        {
            std::vector<fs::path> found;
            for (const auto &entry : fs::directory_iterator(port.card.parent_path()))
                if (entry.path().filename().string().rfind("mc0-" + kind + "-", 0) == 0)
                    found.push_back(entry.path());
            std::sort(found.begin(), found.end());
            return found;
        }
    };

    TEST_F(MemoryCard, TheGamesOwnSequenceGivesTheSameAnswers)
    {
        Log a, b;
        const auto both = [&](auto &&action) {
            action(old, a);
            action(port, b);
            ASSERT_EQ(a, b);
        };
        both([](Side &s, Log &log) { gameInit(s, log); });
        both([](Side &s, Log &log) {
            for (const uint32_t place : {0u, 1u, 2u})
            {
                log.push_back(s.run(GetInfo, {place, 0u, kWords + 8u, kWords + 12u, kWords + 16u}));
                for (const uint32_t offset : {8u, 12u, 16u})
                    log.push_back(s.word(kWords + offset));
            }
            EXPECT_TRUE(gameLoad(s, log).empty()); // no save yet
        });
        EXPECT_EQ(a[a.size() - 1u], -4);
        for (uint32_t seed = 1; seed <= 3u; ++seed)
        {
            const Save save = makeSave(seed);
            both([&](Side &s, Log &log) {
                EXPECT_TRUE(gameSave(s, save, log));
                EXPECT_EQ(gameLoad(s, log), save.files[0].second);
            });
            EXPECT_EQ(tree(old.card), tree(port.card)) << seed;
            EXPECT_TRUE(holds(port.card, save)) << seed;
        }
        // Each reads what the other wrote.
        std::swap(old.card, port.card);
        ben10::saves::forgetCards();
        both([](Side &s, Log &log) {
            gameInit(s, log);
            EXPECT_EQ(gameLoad(s, log), makeSave(3).files[0].second);
        });
        // One version back is kept, and nothing is left of the writing.
        std::swap(old.card, port.card);
        EXPECT_EQ(readHost(root / "new/mc0-previous/BASLUS-21661/BASLUS-21661"), makeSave(2).files[0].second);
        EXPECT_FALSE(fs::exists(root / "new/mc0-new"));
        EXPECT_TRUE(aside("interrupted").empty());
    }

    // Random calls to both, compared one by one. Left out: what depends on
    // the PC's file system for the old handlers too (a file open twice while
    // it is written, a file deleted while it is open).
    TEST_F(MemoryCard, RandomCallsGiveTheSameAnswers)
    {
        const std::vector<std::string> names = {
            "/A",          "/A/data",      "/A/icon.sys", "/A/sub",    "/A/sub/x",  "/B",
            "/B/icon.sys", "/B/long.name", "/loose",      "data",      "icon.sys",  "../B/data",
            "..",          ".",            "",            "\\A\\data", "mc0:/A",    "/missing/file",
            "/../../../x", "sub",          "MC1:data",    "/B/./data", "/A//data/", "/"};
        const std::vector<std::string> patterns = {"*",      "/*",         "/A/*",     "/A/d*",    "/B/*.*", "/A/????",
                                                   "/A/sub", "/missing/*", "/A/*a*t?", "icon.sys", "/*/x",   "../*"};
        const std::vector<uint32_t> flags = {1u,     2u,     3u,     0u,     0x202u, 0x202u, 0x203u, 0x602u,
                                             0x603u, 0x102u, 0x103u, 0x302u, 0x303u, 0x201u, 0x402u, 0x200u};
        for (uint32_t seed = 1; seed <= 60u && !HasFailure(); ++seed)
        {
            clear();
            std::mt19937 random(seed);
            const auto roll = [&](uint32_t sides) { return uint32_t(random() % sides); };
            const auto pick = [&](const auto &list) { return list[random() % list.size()]; };
            // Some cards are not empty at the start.
            if (seed % 2u == 0u)
                for (const char *name : {"A/data", "A/icon.sys", "A/other", "loose", "B/data"})
                {
                    const Bytes bytes = randomBytes(random, roll(3000u));
                    writeHost(old.card / name, bytes);
                    writeHost(port.card / name, bytes);
                }
            Log a, b;
            gameInit(old, a);
            gameInit(port, b);
            ASSERT_EQ(a, b);

            std::map<int32_t, std::pair<std::string, bool>> open; // number -> card file, writing
            std::array<std::string, 2> current{"/", "/"};
            const auto where = [&](uint32_t place, std::string name) {
                std::replace(name.begin(), name.end(), '\\', '/');
                if (name.size() > 3u && name[3] == ':')
                    name.erase(0, 4);
                const fs::path full = name.empty() || name[0] != '/' ? fs::path(current[place]) / name : fs::path(name);
                std::string text = full.lexically_normal().generic_string();
                while (text.size() > 1u && text.back() == '/')
                    text.pop_back();
                return std::to_string(place) + text;
            };
            for (int step = 0; step < 250 && !HasFailure(); ++step)
            {
                const uint32_t place = roll(5u) == 0u ? 1u : 0u;
                const std::string name = pick(names);
                const std::string file = where(place, name);
                Function function = Function(roll(FunctionCount));
                // Without it sceMcSync comes later, or another command first.
                const bool needsResult = function == Open || function == Close || function == GetDir ||
                                         function == Chdir || function == Format;
                const bool syncToo = needsResult || roll(4u) != 0u;
                std::vector<uint32_t> arguments;
                std::string text = name;
                const int32_t number = open.empty() || roll(20u) == 0u
                                           ? int32_t(roll(9u))
                                           : std::next(open.begin(), roll(uint32_t(open.size())))->first;
                const uint32_t slot = roll(40u) == 0u ? 1u : 0u;
                const uint32_t wrongPlace = roll(40u) == 0u ? 2u : place;
                uint32_t size = roll(10u) == 0u ? 0u : roll(5000u);
                uint32_t mode = 0;
                const auto isOpen = [&](bool onlyWriters) {
                    return std::any_of(open.begin(), open.end(), [&](const auto &entry) {
                        return entry.second.first.compare(0, file.size(), file) == 0 &&
                               (entry.second.second || !onlyWriters);
                    });
                };
                switch (function)
                {
                case Init:
                    if (roll(30u) != 0u)
                        continue;
                    arguments = {};
                    break;
                case Format:
                    if (roll(40u) != 0u)
                        continue;
                    arguments = {wrongPlace, slot};
                    break;
                case Open:
                    mode = pick(flags);
                    if (isOpen((mode & 2u) == 0u) || open.size() > 20u)
                        continue;
                    arguments = {wrongPlace, slot, kText, mode};
                    break;
                case Close:
                    arguments = {uint32_t(number)};
                    break;
                case Read:
                case Write:
#ifdef _WIN32
                    // The old handlers pass the wrong kind of call for a
                    // file, and a read followed by a write without a seek
                    // (which the game's library does not have), to Windows'
                    // C runtime, whose state after that is anybody's guess.
                    if (open.count(number) && open[number].second != (function == Write))
                        continue;
#endif
                    arguments = {uint32_t(number), kBuffer, size};
                    break;
                case Mkdir:
                    if (name.find("icon.sys") != std::string::npos)
                        continue; // icon.sys as a folder: the save would never end
                    arguments = {wrongPlace, slot, kText};
                    break;
                case Delete:
                    if (isOpen(false))
                        continue;
                    arguments = {wrongPlace, slot, kText};
                    break;
                case Chdir:
                    arguments = {wrongPlace, slot, kText, roll(2u) ? kWords + 32u : 0u};
                    break;
                case GetInfo:
                    arguments = {wrongPlace, slot, kWords + 8u, kWords + 12u, kWords + 16u};
                    break;
                case GetDir:
                    text = roll(3u) ? pick(patterns) : name;
                    arguments = {wrongPlace, slot, kText, roll(2u), roll(8u) ? 20u : roll(4u), kTable};
                    break;
                case Sync:
                default:
                    arguments = {roll(2u), kWords, kWords + 4u};
                    break;
                }
                const Bytes content = function == Write ? randomBytes(random, size) : Bytes();
                std::vector<Side::Reported> reported;
                for (Side *side : {&old, &port})
                {
                    std::memset(&side->ram[kWords], 0x11, 0x400u);
                    std::memset(&side->ram[kTable], 0x22, 20u * 64u);
                    std::memset(&side->ram[kBuffer], 0x33, 0x2000u);
                    side->text(text);
                    if (!content.empty())
                        std::memcpy(&side->ram[kBuffer], content.data(), content.size());
                    side->use();
                    R5900Context ctx{};
                    for (size_t i = 0; i < arguments.size(); ++i)
                        SET_GPR_U32(&ctx, int(4u + i), arguments[i]);
                    (side->native ? Handler(ben10::saves::cardFunctions()[function].function)
                                  : kOldHandlers[function])(side->ram.data(), &ctx, nullptr);
                    Side::Reported r;
                    r.sync = int32_t(getRegU32(&ctx, 2));
                    r.command = side->word(kWords);
                    r.result = side->word(kWords + 4u);
                    reported.push_back(r);
                    if (function == Sync || !syncToo)
                        continue;
                    reported.push_back(side->sync());
                }
                const std::string what = "seed " + std::to_string(seed) + " step " + std::to_string(step) + " function " +
                                         ben10::saves::cardFunctions()[function].name + " '" + text + "' flags " +
                                         std::to_string(mode) + " file " + std::to_string(number);
                const size_t half = reported.size() / 2u;
                for (size_t i = 0; i < half; ++i)
                {
                    EXPECT_EQ(reported[i].sync, reported[half + i].sync) << what;
                    EXPECT_EQ(reported[i].command, reported[half + i].command) << what;
                    EXPECT_EQ(reported[i].result, reported[half + i].result) << what;
                }
                EXPECT_EQ(std::memcmp(&old.ram[kWords], &port.ram[kWords], 0x400u), 0) << what;
                EXPECT_EQ(std::memcmp(&old.ram[kBuffer], &port.ram[kBuffer], 0x2000u), 0) << what;
                const int32_t result = reported[half - 1u].result;
                if (function == GetDir)
                    compareTables(std::clamp(result, 0, 20));
                else if (function == Open && result > 0)
                    open[result] = {where(place, name), (mode & 2u) != 0u};
                else if (function == Close)
                    open.erase(number);
                else if (function == Chdir && result == 0)
                    current[place] = where(place, name.empty() ? "." : name).substr(1);
                else if (function == Init)
                    open.clear(), current.fill("/");
                else if (function == Format && result == 0)
                {
                    current[place] = "/";
                    std::erase_if(open, [&](const auto &e) { return e.second.first[0] == char('0' + place); });
                }
            }
            // The saves that are still being written get their icon.sys:
            // then both cards hold the same.
            for (const auto &[number, file] : open)
                EXPECT_EQ(old.run(Close, {uint32_t(number)}), port.run(Close, {uint32_t(number)}));
            std::array<std::vector<std::string>, 2> folders;
            for (const uint32_t place : {0u, 1u})
                for (const auto &[name, bytes] : tree(place ? root / "old/mc1" : old.card))
                    if (name.find('/') == name.size() - 1u)
                        folders[place].push_back("/" + name + "icon.sys");
            for (Side *side : {&old, &port})
            {
                for (const uint32_t place : {0u, 1u})
                    for (const std::string &file : folders[place])
                        if (const int32_t f = side->run(Open, {place, 0u, side->text(file), 0x602u}); f > 0)
                        {
                            side->run(Write, {uint32_t(f), kText, 11u});
                            side->run(Close, {uint32_t(f)});
                        }
            }
            EXPECT_EQ(tree(old.card), tree(port.card)) << "seed " << seed;
            EXPECT_EQ(tree(root / "old/mc1"), tree(root / "new/mc1")) << "seed " << seed;
        }
    }

    // Stops the program at every step of a save, then starts it again: the
    // card has the whole old save or the whole new one, before the start
    // as after it.
    struct Interruption
    {
        bool firstSave = false; // no save on the card before
        bool sameIcons = true;  // as in the game; false: all files change
    };
    struct MemoryCardInterrupted : MemoryCard, testing::WithParamInterface<Interruption>
    {
        void SetUp() override
        {
            MemoryCard::SetUp();
            root = fs::path(testing::TempDir()) / ("card-stop-" + std::to_string(GetParam().firstSave) +
                                                   std::to_string(GetParam().sameIcons));
            port.card = root / "mc0";
            old.card = root / "old" / "mc0"; // not used, but closed at the end
        }
        void prepare(const Save &before)
        {
            clear();
            fs::create_directories(port.card);
            if (!GetParam().firstSave)
                for (const auto &[name, bytes] : before.files)
                    writeHost(port.card / "BASLUS-21661" / name, bytes);
        }
        // 1: the old save (or none, when there was none), 2: the new one.
        int now(const Save &before, const Save &after) const
        {
            if (GetParam().firstSave)
                return tree(port.card).empty() ? 1 : holds(port.card, after) ? 2 : 0;
            return whichSave(port.card, before, after);
        }
    };

    TEST_P(MemoryCardInterrupted, TheSaveIsTheOldOrTheNewOne)
    {
        ben10::saves::setCardStepHook(&countStep);
        const Save before = makeSave(11, GetParam().sameIcons);
        const Save after = makeSave(12, GetParam().sameIcons);
        bool finished = false;
        int seen[3] = {};
        for (int stop = 0; !finished && !HasFailure(); ++stop)
        {
            ASSERT_LT(stop, 500);
            // And stopped again at each step of the next start.
            bool started = false;
            for (int stopStart = 0; !started && !HasFailure(); ++stopStart)
            {
                prepare(before);
                Log log;
                g_step = 0;
                g_stopAt = stop;
                bool told = false;
                try
                {
                    gameInit(port, log);
                    told = gameSave(port, after, log);
                    finished = true;
                }
                catch (const Stopped &)
                {
                }
                endProcess();
                const std::string at = "stopped at " + std::to_string(stop) + ", start at " + std::to_string(stopStart);
                g_stopAt = -1;
                const int which = now(before, after);
                EXPECT_NE(which, 0) << at;
                EXPECT_TRUE(!told || which == 2) << at; // the game said "saved"
                const auto card = tree(port.card);

                g_step = 0;
                g_stopAt = stopStart;
                try
                {
                    ben10::saves::recoverCard(port.card);
                    started = true;
                }
                catch (const Stopped &)
                {
                }
                endProcess();
                g_stopAt = -1;
                ben10::saves::recoverCard(port.card);
                EXPECT_EQ(tree(port.card), card) << at; // a start changes nothing there
                EXPECT_FALSE(fs::exists(root / "mc0-new")) << at;
                const Bytes loaded = loadWithOldHandlers(port.card);
                EXPECT_EQ(loaded, which == 2 ? after.files[0].second
                                             : GetParam().firstSave ? Bytes() : before.files[0].second)
                    << at;
                ++seen[which];
            }
        }
        EXPECT_GT(seen[1], 0);
        EXPECT_GT(seen[2], 0);
    }
    INSTANTIATE_TEST_SUITE_P(Saves, MemoryCardInterrupted,
                             testing::Values(Interruption{false, true}, Interruption{false, false},
                                             Interruption{true, true}));

    // Every step fails once, as a full disk or a held file would make it.
    TEST_F(MemoryCard, AFailureIsToldToTheGameAndTheOldSaveStays)
    {
        ben10::saves::setCardStepHook(&countStep);
        for (const bool sameIcons : {true, false})
            for (const std::errc error :
                 {std::errc::no_space_on_device, std::errc::permission_denied, std::errc::no_such_file_or_directory})
                for (int fail = 0;; ++fail)
                {
                    const Save first = makeSave(21, sameIcons), second = makeSave(22, sameIcons),
                               third = makeSave(23, sameIcons);
                    ASSERT_LT(fail, 500);
                    clear();
                    Log log;
                    gameInit(port, log);
                    ASSERT_TRUE(gameSave(port, first, log));
                    g_step = 0;
                    g_failing = [&](const char *, const fs::path &) {
                        return g_step - 1 == fail ? std::make_error_code(error) : std::error_code();
                    };
                    const bool told = gameSave(port, second, log);
                    const bool reached = g_step > fail;
                    g_failing = nullptr;
                    EXPECT_EQ(whichSave(port.card, first, second), told ? 2 : 1) << fail;
                    // The game sees what is there, and can try again at once.
                    EXPECT_EQ(gameLoad(port, log), (told ? second : first).files[0].second) << fail;
                    EXPECT_TRUE(gameSave(port, third, log)) << fail;
                    EXPECT_TRUE(holds(port.card, third)) << fail;
                    if (HasFailure() || !reached)
                        break;
                }
    }

    // Two and more failures in a row, at the card's file and at the copies,
    // then the end of the program: the card and the version before are whole.
    TEST_F(MemoryCard, FailuresInARowDamageNothing)
    {
        ben10::saves::setCardStepHook(&countStep);
        const Save older = makeSave(30), first = makeSave(31), second = makeSave(32);
        const fs::path previous = root / "new/mc0-previous";
        for (const char *failing : {"read", "write", "write the second half", "flush", "rename", "make folder", "remove", "all"})
        {
            clear();
            Log log;
            gameInit(port, log);
            ASSERT_TRUE(gameSave(port, older, log));
            ASSERT_TRUE(gameSave(port, first, log));
            g_failing = [&](const char *what, const fs::path &) {
                return failing == std::string(what) || failing == std::string("all")
                           ? std::make_error_code(std::errc::permission_denied)
                           : std::error_code();
            };
            for (int i = 0; i < 3; ++i)
            {
                const bool told = gameSave(port, second, log);
                EXPECT_EQ(told, failing == std::string("remove")) << failing; // only the tidying up fails then
                EXPECT_TRUE(holds(port.card, told ? second : first)) << failing;
                const Bytes kept = readHost(previous / "BASLUS-21661/BASLUS-21661");
                EXPECT_EQ(kept, (told ? first : older).files[0].second) << failing; // a failure costs nothing
            }
            g_failing = nullptr;
            EXPECT_TRUE(gameLoad(port, log) == (failing == std::string("remove") ? second : first).files[0].second);
            const auto card = tree(port.card);
            endProcess();
            ben10::saves::recoverCard(port.card);
            EXPECT_EQ(tree(port.card), card) << failing;
            gameInit(port, log);
            EXPECT_TRUE(gameSave(port, second, log)) << failing;
            EXPECT_TRUE(holds(port.card, second)) << failing;
        }
    }

    // Whatever lies in mc0-new/ at the start, a list of an earlier version
    // of this code among it: never on the card, also not after more
    // interrupted saves, or when it cannot even be put aside.
    TEST_F(MemoryCard, LeftoversNeverReachTheCard)
    {
        ben10::saves::setCardStepHook(&countStep);
        const Save first = makeSave(33), newer = makeSave(34);
        Log log;
        gameInit(port, log);
        ASSERT_TRUE(gameSave(port, first, log));
        endProcess();
        // An older save and a torn one, waiting; the card got a newer one
        // since, from PS2Recomp's handlers.
        writeHost(root / "new/mc0-new/aaaaaa/BASLUS-21661", first.files[0].second);
        writeHost(root / "new/mc0-new/bbbbbb/BASLUS-21661", Bytes(12000u, 7u));
        writeHost(root / "new/mc0-new/commit.txt", Bytes(40u, 'F'));
        old.card = port.card;
        gameInit(old, log);
        ASSERT_TRUE(gameSave(old, newer, log));
        for (const bool heldFast : {true, false})
        {
            g_failing = [&](const char *what, const fs::path &) {
                return heldFast && std::string(what) == "rename" ? std::make_error_code(std::errc::permission_denied)
                                                                 : std::error_code();
            };
            ben10::saves::recoverCard(port.card);
            g_failing = nullptr;
            EXPECT_TRUE(holds(port.card, newer));
            EXPECT_EQ(fs::exists(root / "new/mc0-new"), heldFast);
            // The next save is stopped half way through the data.
            g_failing = [](const char *what, const fs::path &path) -> std::error_code {
                if (std::string(what) == "write the second half" && path.filename() == "BASLUS-21661")
                    throw Stopped();
                return {};
            };
            gameInit(port, log);
            EXPECT_THROW(gameSave(port, makeSave(39), log), Stopped);
            g_failing = nullptr;
            endProcess();
            ben10::saves::recoverCard(port.card);
            EXPECT_TRUE(holds(port.card, newer));
            EXPECT_FALSE(fs::exists(root / "new/mc0-new"));
            endProcess();
        }
        EXPECT_FALSE(aside("interrupted").empty());
        old.card = root / "old" / "mc0";
    }

    // Somebody deletes mc0-new/ (or everything beside the card) in the
    // middle of a save.
    TEST_F(MemoryCard, TheWorkingFolderVanishes)
    {
        ben10::saves::setCardStepHook(&countStep);
        const Save first = makeSave(42), second = makeSave(43), third = makeSave(44);
        for (const char *when : {"write", "write the second half", "flush", "rename"})
            for (const bool always : {false, true})
            {
                clear();
                Log log;
                gameInit(port, log);
                ASSERT_TRUE(gameSave(port, first, log));
                int times = 0;
                g_failing = [&](const char *what, const fs::path &path) {
                    // Windows does not delete a file that is open.
                    std::error_code ec;
                    if (what == std::string(when) && path.filename() == "BASLUS-21661" && (always || times++ == 0))
                        fs::remove_all(root / "new/mc0-new", ec);
                    return std::error_code();
                };
                const bool told = gameSave(port, second, log);
                EXPECT_TRUE(told || always) << when;
                EXPECT_TRUE(holds(port.card, told ? second : first)) << when;
                g_failing = nullptr;
                EXPECT_TRUE(gameSave(port, third, log)) << when;
                EXPECT_TRUE(holds(port.card, third)) << when;
            }
    }

    // The file on its way to the card is not what was written (a bad disk,
    // another program): it is read back before it may replace anything.
    TEST_F(MemoryCard, OnlyTheGamesBytesReachTheCard)
    {
        ben10::saves::setCardStepHook(&countStep);
        const Save first = makeSave(54), second = makeSave(55);
        Log log;
        gameInit(port, log);
        ASSERT_TRUE(gameSave(port, first, log));
        g_failing = [](const char *what, const fs::path &path) {
            if (std::string(what) == "flush")
                std::ofstream(path, std::ios::binary | std::ios::app) << std::string(40000u, 'x');
            return std::error_code();
        };
        EXPECT_FALSE(gameSave(port, second, log));
        EXPECT_EQ(log.back(), -5);
        EXPECT_TRUE(holds(port.card, first));
        g_failing = nullptr;
        EXPECT_TRUE(gameSave(port, second, log));
        EXPECT_TRUE(holds(port.card, second));
    }

    // A second copy of the game on the same card: it must not touch what
    // the first is writing, and both can save.
    TEST_F(MemoryCard, TwoCopiesOfTheGame)
    {
        const Save first = makeSave(45), second = makeSave(46);
        Log log;
        ben10::saves::recoverCard(port.card);
        gameInit(port, log);
        ASSERT_TRUE(gameSave(port, first, log));
        // From here this process is the second one: the lock stays with the
        // handle of the first.
        const auto locks = ben10::saves::heldLocks();
        ASSERT_FALSE(locks.empty());
        // The saves folder can be copied while the game runs, the lock too.
        std::error_code copyError;
        fs::copy(root / "new", root / "backup", fs::copy_options::recursive, copyError);
        EXPECT_FALSE(copyError) << copyError.message();
        EXPECT_TRUE(holds(root / "backup/mc0", first));
        ben10::saves::forgetCards();
        ben10::saves::heldLocks().clear();
        writeHost(root / "new/mc0-new/cccccc/BASLUS-21661", Bytes(12000u, 7u)); // the first is writing
        ben10::saves::recoverCard(port.card);
        EXPECT_TRUE(ben10::saves::heldLocks().empty());
        gameInit(port, log);
        EXPECT_TRUE(gameSave(port, second, log));
        EXPECT_TRUE(holds(port.card, second));
        EXPECT_EQ(readHost(root / "new/mc0-new/cccccc/BASLUS-21661").size(), 12000u);
        EXPECT_TRUE(aside("interrupted").empty());
        // The first one ends: the lock is free.
        for (const auto &[file, fd] : locks)
            ::close(fd);
        ben10::saves::recoverCard(port.card);
        EXPECT_FALSE(ben10::saves::heldLocks().empty());
        EXPECT_FALSE(fs::exists(root / "new/mc0-new"));
        EXPECT_EQ(aside("interrupted").size(), 1u);
        EXPECT_TRUE(holds(port.card, second));
    }

    // A save without icon.sys, as PS2Recomp's handlers leave one when they
    // are stopped: writing it anew keeps its data, and does not count as
    // the version before.
    TEST_F(MemoryCard, AnUnfinishedSaveIsKeptWhenItIsWrittenAnew)
    {
        const Save finished = makeSave(47), broken = makeSave(48), fresh = makeSave(49);
        Log log;
        gameInit(port, log);
        ASSERT_TRUE(gameSave(port, finished, log));
        ASSERT_TRUE(gameSave(port, broken, log)); // `finished` is the version before
        endProcess();
        fs::remove(port.card / "BASLUS-21661/icon.sys");
        gameInit(port, log);
        EXPECT_EQ(gameDelete(port, "icon.sys", log), -4); // the old handlers' answer
        EXPECT_TRUE(gameSave(port, fresh, log));
        EXPECT_TRUE(holds(port.card, fresh));
        ASSERT_EQ(aside("interrupted").size(), 1u);
        EXPECT_EQ(readHost(aside("interrupted")[0] / "BASLUS-21661/BASLUS-21661"), broken.files[0].second);
        EXPECT_EQ(readHost(root / "new/mc0-previous/BASLUS-21661/BASLUS-21661"), finished.files[0].second);
    }

    // Another program has the save open, as a virus scanner or a backup tool
    // would: Windows does not replace it then, and the game is told so.
    TEST_F(MemoryCard, ASaveHeldByAnotherProgram)
    {
        const Save first = makeSave(35), second = makeSave(36), third = makeSave(37);
        Log log;
        gameInit(port, log);
        ASSERT_TRUE(gameSave(port, first, log));
        std::FILE *held = std::fopen((port.card / "BASLUS-21661" / "BASLUS-21661").string().c_str(), "rb");
        ASSERT_NE(held, nullptr);
        const bool told = gameSave(port, second, log);
#ifdef _WIN32
        EXPECT_FALSE(told);
        EXPECT_EQ(log.back(), -5);
#else
        EXPECT_TRUE(told);
#endif
        EXPECT_TRUE(holds(port.card, told ? second : first));
        // Let go after a moment: the save waits for it.
        std::thread other([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            std::fclose(held);
        });
        EXPECT_TRUE(gameSave(port, third, log));
        other.join();
        EXPECT_TRUE(holds(port.card, third));
        EXPECT_EQ(gameLoad(port, log), third.files[0].second);
#ifdef _WIN32
        // Not even shared for reading: opening it waits as well.
        held = _wfsopen((port.card / "BASLUS-21661" / "copy.ico").c_str(), L"rb", _SH_DENYRW);
        ASSERT_NE(held, nullptr);
        std::thread another([&] {
            std::this_thread::sleep_for(std::chrono::milliseconds(200));
            std::fclose(held);
        });
        EXPECT_TRUE(gameSave(port, first, log));
        another.join();
        EXPECT_TRUE(holds(port.card, first));
#endif
    }

    // A file of the save cannot be opened in the middle: the save is over,
    // and the game sees the old one, whole, not one without icon.sys.
    TEST_F(MemoryCard, ARefusedOpenEndsTheSave)
    {
        ben10::saves::setCardStepHook(&countStep);
        const Save first = makeSave(56), second = makeSave(57);
        for (const char *refused : {"BASLUS-21661", "copy.ico", "del.ico"})
        {
            clear();
            Log log;
            gameInit(port, log);
            ASSERT_TRUE(gameSave(port, first, log));
            g_failing = [&](const char *what, const fs::path &path) {
                return std::string(what) == "read" && path == port.card / "BASLUS-21661" / refused
                           ? std::make_error_code(std::errc::permission_denied)
                           : std::error_code();
            };
            EXPECT_FALSE(gameSave(port, second, log)) << refused;
            EXPECT_EQ(log.back(), -5) << refused;
            g_failing = nullptr;
            EXPECT_EQ(gameLoad(port, log), first.files[0].second) << refused;
            EXPECT_TRUE(holds(port.card, first)) << refused;
            EXPECT_TRUE(gameSave(port, second, log)) << refused;
            EXPECT_TRUE(holds(port.card, second)) << refused;
        }
    }

    // "Saved" means everything written so far, also to a file that is still
    // open; and a file of a save that failed does not close with "saved".
    TEST_F(MemoryCard, AFileStillOpenAtTheEndOfASave)
    {
        const Save first = makeSave(58), second = makeSave(59);
        const fs::path data = port.card / "BASLUS-21661" / "BASLUS-21661";
        const auto openData = [&] {
            return port.run(Open, {0u, 0u, port.text("/BASLUS-21661/BASLUS-21661"), 0x202u});
        };
        const auto writeOut = [&](int32_t file, const Bytes &bytes) {
            std::memcpy(&port.ram[kBuffer], bytes.data(), bytes.size());
            return port.run(Write, {uint32_t(file), kBuffer, uint32_t(bytes.size())});
        };
        Log log;
        gameInit(port, log);
        ASSERT_TRUE(gameSave(port, first, log));
        // Never closed.
        gameDelete(port, "icon.sys", log);
        const int32_t left = openData();
        EXPECT_EQ(writeOut(left, second.files[0].second), 0x5FD8);
        for (size_t i = 1; i < second.files.size(); ++i)
            EXPECT_TRUE(gameWrite(port, second.files[i].first, second.files[i].second, log));
        EXPECT_TRUE(holds(port.card, second));
        // More, and closed: on the card as well.
        EXPECT_EQ(writeOut(left, Bytes(10u, 1u)), 10);
        EXPECT_EQ(port.run(Close, {uint32_t(left)}), 0);
        EXPECT_EQ(readHost(data).size(), 0x5FD8u + 10u);
        // Open twice, the first one never closed.
        ASSERT_GT(openData(), 0);
        EXPECT_TRUE(gameSave(port, first, log));
        const Bytes now = readHost(data);
        EXPECT_TRUE(std::equal(first.files[0].second.begin(), first.files[0].second.end(), now.begin()));

        // The save fails while the file is open.
        ben10::saves::setCardStepHook(&countStep);
        gameDelete(port, "icon.sys", log);
        const int32_t open = openData();
        EXPECT_EQ(writeOut(open, second.files[0].second), 0x5FD8);
        g_failing = [](const char *what, const fs::path &) {
            return std::string(what) == "flush" ? std::make_error_code(std::errc::no_space_on_device)
                                                : std::error_code();
        };
        EXPECT_FALSE(gameWrite(port, "icon.sys", randomBytes(*std::make_unique<std::mt19937>(1u), 0x3C4u), log));
        g_failing = nullptr;
        EXPECT_EQ(writeOut(open, Bytes(10u, 1u)), -5);
        EXPECT_EQ(port.run(Close, {uint32_t(open)}), -5);
        EXPECT_EQ(readHost(data), now);
    }

    // The data is on the card already when a later file fails: the old data
    // is kept, although the save failed.
    TEST_F(MemoryCard, AFailureHalfWayKeepsWhatWasReplaced)
    {
        ben10::saves::setCardStepHook(&countStep);
        const Save old7 = makeSave(64), fresh = makeSave(65);
        Log log;
        gameInit(port, log);
        ASSERT_TRUE(gameSave(port, old7, log));
        endProcess();
        fs::remove(port.card / "BASLUS-21661/icon.sys"); // so that it is moved last
        gameInit(port, log);
        g_failing = [&](const char *what, const fs::path &path) {
            return std::string(what) == "rename" && path == port.card / "BASLUS-21661/icon.sys"
                       ? std::make_error_code(std::errc::permission_denied)
                       : std::error_code();
        };
        EXPECT_FALSE(gameSave(port, fresh, log));
        g_failing = nullptr;
        EXPECT_EQ(readHost(port.card / "BASLUS-21661/BASLUS-21661"), fresh.files[0].second);
        ASSERT_EQ(aside("interrupted").size(), 1u);
        EXPECT_EQ(readHost(aside("interrupted")[0] / "BASLUS-21661/BASLUS-21661"), old7.files[0].second);
        EXPECT_FALSE(fs::exists(root / "new/mc0-new"));
        EXPECT_TRUE(gameSave(port, fresh, log));
        EXPECT_TRUE(holds(port.card, fresh));
    }

    // Copies of what is there anyway do not count among the ten.
    TEST_F(MemoryCard, OnlyUsefulLeftoversAreKept)
    {
        const Save older = makeSave(66), save = makeSave(67);
        Log log;
        gameInit(port, log);
        ASSERT_TRUE(gameSave(port, older, log));
        ASSERT_TRUE(gameSave(port, save, log));
        const auto card = tree(port.card);
        const fs::path left = root / "new/mc0-new";
        writeHost(left / "aaaaaa/BASLUS-21661", Bytes(12000u, 7u)); // the useful one
        writeHost(left / "bbbbbb/list.ico", save.files[1].second);
        ben10::saves::recoverCard(port.card);
        for (int i = 0; i < 15; ++i)
        {
            writeHost(left / "cccccc/BASLUS-21661", save.files[0].second);  // the card has it
            writeHost(left / "dddddd/BASLUS-21661", older.files[0].second); // mc0-previous/ has it
            writeHost(left / "eeeeee/BASLUS-21661", Bytes());
            ben10::saves::recoverCard(port.card);
            EXPECT_FALSE(fs::exists(left));
        }
        ASSERT_EQ(aside("interrupted").size(), 1u);
        EXPECT_EQ(tree(aside("interrupted")[0]).size(), 3u) << "one file, and its folder; bbbbbb is empty";
        for (uint8_t i = 0; i < 12u; ++i) // torn ones do, up to ten
        {
            writeHost(left / "ffffff/BASLUS-21661", Bytes(100u + i, i));
            ben10::saves::recoverCard(port.card);
        }
        EXPECT_EQ(aside("interrupted").size(), 10u);
        EXPECT_EQ(tree(port.card), card);
    }

    TEST_F(MemoryCard, ReadOnlyFiles)
    {
        const Save first = makeSave(38, false), second = makeSave(39, false);
        const fs::path save = port.card / "BASLUS-21661";
        Log log;
        gameInit(port, log);
        ASSERT_TRUE(gameSave(port, first, log));
        // The game deletes icon.sys first, so it may replace it.
        fs::permissions(save / "icon.sys", fs::perms::owner_read, fs::perm_options::replace);
        EXPECT_TRUE(gameSave(port, second, log));
        EXPECT_TRUE(holds(port.card, second));
#ifdef _WIN32 // on Linux the tests may run as root, who can write everything
        // The data it only opens: a player who protects it is obeyed.
        fs::permissions(save / "BASLUS-21661", fs::perms::owner_read, fs::perm_options::replace);
        EXPECT_FALSE(gameSave(port, first, log));
        EXPECT_EQ(log.back(), -5);
        fs::permissions(save / "BASLUS-21661", fs::perms::owner_write, fs::perm_options::add);
        endProcess();
        EXPECT_TRUE(holds(port.card, second));
#endif
    }

    // Windows' limit of 260 letters: a file on its way to the card never has
    // a longer path than on the card.
    TEST_F(MemoryCard, NoPathIsLongerThanOnTheCard)
    {
        static size_t longest;
        longest = 0;
        ben10::saves::setCardStepHook([](const char *what, const fs::path &path) {
            if (std::string(what) == "flush")
                longest = std::max(longest, path.native().size());
            return std::error_code();
        });
        Log log;
        gameInit(port, log);
        const size_t onCard = (port.card / "BASLUS-21661" / "BASLUS-21661").native().size();
        for (uint32_t seed = 62; seed < 64u; ++seed) // a new save, then one over it
        {
            longest = 0;
            EXPECT_TRUE(gameSave(port, makeSave(seed), log));
            EXPECT_GT(longest, 0u);
            EXPECT_LE(longest, onCard);
        }
    }

    TEST_F(MemoryCard, EveryFormatKeepsTheSaves)
    {
        Log log;
        gameInit(port, log);
        for (uint32_t seed = 41; seed < 53u; ++seed)
        {
            ASSERT_TRUE(gameSave(port, makeSave(seed), log));
            EXPECT_EQ(port.run(Format, {0u, 0u}), 0);
            EXPECT_TRUE(tree(port.card).empty());
            EXPECT_EQ(port.run(Format, {0u, 0u}), 0); // an empty card is not kept
            const std::vector<fs::path> kept = aside("formatted");
            EXPECT_EQ(kept.size(), seed - 40u); // every one: they are the player's saves
            for (uint32_t wanted = 41u; wanted <= seed; ++wanted)
                EXPECT_TRUE(std::any_of(kept.begin(), kept.end(),
                                        [&](const fs::path &card) { return holds(card, makeSave(wanted)); }))
                    << seed << " " << wanted;
        }
    }

#ifndef _WIN32
    // Really killed, at any moment, with real flushes.
    TEST_F(MemoryCard, KilledAtRandomMoments)
    {
        std::vector<Save> saves;
        for (uint32_t i = 0; i < 40u; ++i)
            saves.push_back(makeSave(100u + i, i % 8u != 0u));
        Log log;
        gameInit(port, log);
        ASSERT_TRUE(gameSave(port, saves[0], log));
        endProcess();
        std::mt19937 random(3);
        size_t last = 0;
        uint32_t window = 20000u; // microseconds
        for (int round = 0; round < 150 && !HasFailure(); ++round)
        {
            int channel[2];
            ASSERT_EQ(pipe(channel), 0);
            const pid_t child = fork();
            if (child == 0)
            {
                Log childLog;
                ben10::saves::recoverCard(port.card);
                gameInit(port, childLog);
                for (size_t i = last + 1u;; ++i)
                    if (gameSave(port, saves[i % saves.size()], childLog) && ::write(channel[1], &i, sizeof(i)) < 0)
                        _exit(1);
            }
            ::close(channel[1]);
            usleep(random() % window);
            kill(child, SIGKILL);
            waitpid(child, nullptr, 0);
            size_t told = last;
            for (size_t i; ::read(channel[0], &i, sizeof(i)) == ssize_t(sizeof(i));)
                told = i;
            ::close(channel[0]);
            // The last one it was told of, or the one it was writing.
            const int which = whichSave(port.card, saves[told % saves.size()], saves[(told + 1u) % saves.size()]);
            EXPECT_NE(which, 0) << round;
            const size_t reached = which == 2 ? told + 1u : told;
            if (reached == last && window < 500000u)
                window += window / 4u; // a busy PC: give it time for a save
            last = reached;
            const auto card = tree(port.card);
            ben10::saves::recoverCard(port.card);
            endProcess();
            EXPECT_EQ(tree(port.card), card) << round;
        }
        EXPECT_GT(last, 0u);
    }
#endif

    TEST_F(MemoryCard, NothingLeavesTheCardsFolder)
    {
        Log log;
        gameInit(port, log);
        writeHost(root / "new/outside", Bytes(5u, 1u));
        const auto outside = tree(root / "new");
        for (const char *name : {"../outside", "/../outside", "..\\..\\outside", "/A/../../outside", "mc0:../outside"})
        {
            EXPECT_EQ(port.run(Open, {0u, 0u, port.text(name), 1u}), -4) << name;
            EXPECT_EQ(port.run(Delete, {0u, 0u, port.text(name)}), -4) << name;
        }
        EXPECT_EQ(port.run(GetDir, {0u, 0u, port.text("/../*"), 0u, 20u, kTable}), 2);
#ifdef _WIN32
        for (const char *name : {"C:outside", "/C:/outside", "NUL", "/x:y", "con.txt", "dot."})
            EXPECT_EQ(port.run(Open, {0u, 0u, port.text(name), 0x202u}), -4) << name;
#endif
        EXPECT_EQ(tree(root / "new"), outside);
    }

    TEST_F(MemoryCard, GuestPointersAreChecked)
    {
        Log log;
        gameInit(port, log);
        ASSERT_TRUE(gameSave(port, makeSave(51), log));
        const int32_t file = port.run(Open, {0u, 0u, port.text("/BASLUS-21661/BASLUS-21661"), 1u});
        ASSERT_GT(file, 0);
        const uint32_t nearEnd = PS2_RAM_SIZE - 64u;
        EXPECT_EQ(port.run(Read, {uint32_t(file), nearEnd, 0x5FD8u}), -5); // past the end of RAM
        EXPECT_EQ(port.run(Read, {uint32_t(file), nearEnd, 64u}), 64);
        EXPECT_EQ(port.run(Read, {uint32_t(file), 0xFFFFFFF0u, 0x7FFFFFFFu}), -5);
        EXPECT_EQ(port.run(GetDir, {0u, 0u, port.text("/BASLUS-21661/*"), 0u, 20u, nearEnd}), -5);
        EXPECT_EQ(port.run(GetDir, {0u, 0u, port.text("/BASLUS-21661/*"), 0u, 1u, nearEnd}), 1);
        port.run(Close, {uint32_t(file)});
    }

    TEST_F(MemoryCard, AFolderNameOutsideTheCodePageWorks)
    {
        port.card = root / fs::path(u8"jogos \u00e7\u00e3o \u4fdd\u5b58") / "mc0";
        const Save save = makeSave(61);
        Log log;
        gameInit(port, log);
        EXPECT_TRUE(gameSave(port, makeSave(60), log));
        EXPECT_TRUE(gameSave(port, save, log));
        EXPECT_EQ(gameLoad(port, log), save.files[0].second);
        EXPECT_TRUE(holds(port.card, save));
    }
}
