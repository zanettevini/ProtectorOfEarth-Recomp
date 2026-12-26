// card_files.h: one memory card as a folder on the PC, written safely (findings/78).
//
// WHAT IT IS FOR
//   The host side of src/saves/memory_card_native.cpp. It knows files,
//   folders and libmc's result codes; it knows nothing of the guest's memory,
//   so tests/runtime/test_memory_card.cpp can run it on its own.
//
// HOW A SAVE IS WRITTEN
//   The game (findings/78 s.2) deletes the save's icon.sys, writes the data
//   and the icons, and writes icon.sys last: a save without icon.sys is one
//   that was not finished, and the game calls it damaged. So a "group" is
//   open from the deletion of icon.sys (or the creation of a save folder)
//   until icon.sys is written and closed. Until then every change is only in
//   memory (m_changes), and the card still holds the whole old save. The
//   game sees its changes at once: every look at the card goes through
//   m_changes first. A file written outside a group is a group of its own.
//
//   At the end of a group (commit):
//     1. the save as it is on the card is copied to a new folder in mc0-new/;
//     2. each file that differs is written to another one there,
//        flushed to the disk, and read back: only a file with exactly the
//        game's bytes goes on;
//     3. each one is renamed onto the card, which replaces the old file in
//        one step. Of the game's five files only the data changes, so this
//        is one rename. A new save is one rename of its whole folder;
//     4. the copy of 1 is moved to mc0-previous/.
//   Whatever happens, the group ends there, and also when a file of it
//   cannot be opened: the game is told that it failed (-5), and sees what is
//   on the card. A file still open then is put there as it is by then.
//
// WHY THERE IS NO REPAIR AT THE START
//   A file on the card is only ever replaced whole, by the run that has just
//   written it. Nothing is written over in place, and nothing that an
//   earlier run left behind is ever put on the card: it could be a part of
//   a file, or older than what is there by now. recoverCard only moves it
//   out of the way. If several files change (not in this game), stopping
//   between two renames leaves whole files, some old and some new; the data
//   is moved last, so until then the save loads as the old one.
//
// THE FOLDERS (mc0 = the card's folder, e.g. game/saves/mc0)
//   mc0/                      the card, exactly as PS2Recomp's handlers keep it
//   mc0-new/<six letters>/    files on their way to the card; empty or gone
//                             when no save is being written
//   mc0-previous/             each save as it was before the last change
//   mc0-interrupted-<time>/   what a stopped run left in mc0-new/, or a save
//                             without icon.sys that was then written anew
//   mc0-formatted-<time>/     the card's content before a format
//   mc0-removed-<time>/       a save folder the game deleted
//   mc0.lock                  held by the running game (below)
//   They are beside the card, not in it, so GetDir cannot list them, and on
//   the same drive, so a rename moves a file in one step. The names in
//   mc0-new/ are not longer than on the card itself (Windows' 260 letters).
//   Of the interrupted ones the last ten are kept, and none that the card or
//   mc0-previous/ has too. The formatted and removed ones are never deleted.
//
// TWO GAMES ON ONE CARD
//   The first one holds mc0.lock (the system lets go of it when the process
//   ends, however it ends). The second one says so in the log and leaves
//   mc0-new/ alone, where the first may be in the middle of a save. Both
//   can save: each writes in a folder of its own and replaces whole files,
//   so the card has the save of whichever was last, as with PS2Recomp's
//   handlers, but never a mix of two.

#pragma once

#include <cstddef>
#include <cstdint>
#include <ctime>
#include <filesystem>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <system_error>
#include <vector>

namespace ben10::saves
{
    // libmc's results, as PS2Recomp's handlers give them.
    enum CardResult : int32_t
    {
        kCardOk = 0,
        kCardNoEntry = -4,
        kCardDenied = -5,
        kCardNotEmpty = -6,
        kCardTooManyOpen = -7,
    };

    // A path as text for the log. path::string() throws on Windows when a
    // name does not fit the system's code page; this does not.
    std::string shownPath(const std::filesystem::path &path);

    // Card 1's folder from card 0's: "mc1" beside "mc0" (PS2Recomp's rule).
    std::filesystem::path cardFolder(const std::filesystem::path &card0, int port);

    // At the start of the program, whichever handlers answer the game: takes
    // the card's lock and puts aside what an earlier run left in mc0-new/.
    // Never changes the card itself.
    void recoverCard(const std::filesystem::path &card);

    // Called before each change on the disk, with what it is. Only for the
    // tests: an error given back is taken as the system's answer, and an
    // exception stops the work there, as a killed program would.
    using CardStepHook = std::error_code (*)(const char *what, const std::filesystem::path &path);
    void setCardStepHook(CardStepHook hook);

    struct CardEntry
    {
        std::string name;
        bool folder = false;
        uint32_t size = 0;
        std::time_t modified = 0;
    };

    // One open file. A file open for reading only has its own copy of the
    // bytes; one open for writing works on the change's (CardFiles).
    struct CardFile
    {
        std::string path; // on the card: "/FOLDER/NAME"
        bool writer = false;
        bool reads = true;   // may be read
        bool append = false; // each write goes to the end
        bool wrote = false;  // it changed the file (or made it)
        std::vector<uint8_t> bytes; // readers
        size_t position = 0;
    };

    // Paths are the card's, absolute and without "." and ".." ("/" or
    // "/FOLDER/NAME"). One thread at a time (the caller holds a lock).
    class CardFiles
    {
    public:
        explicit CardFiles(std::filesystem::path card);
        CardFiles(const CardFiles &) = delete;
        CardFiles &operator=(const CardFiles &) = delete;

        const std::filesystem::path &folder() const { return m_card; }
        void makeRoot(); // creates the card's folder when it is missing

        bool isFolder(const std::string &path) const;
        // The entries of a folder, sorted as PS2Recomp's handlers do; false
        // when there is no such folder.
        bool list(const std::string &folder, std::vector<CardEntry> &entries) const;
        int32_t open(const std::string &path, uint32_t flags, std::unique_ptr<CardFile> &file);
        int32_t read(CardFile &file, uint8_t *data, size_t size);
        int32_t write(CardFile &file, const uint8_t *data, size_t size);
        int32_t close(CardFile &file);
        int32_t makeFolder(const std::string &path);
        int32_t remove(const std::string &path);
        // Forgets every change and open file; the content of the card goes
        // to mc0-formatted-<time>/.
        int32_t format();

        // A save is not finished: the card on the disk is still the old one.
        bool groupOpen() const { return !m_groups.empty(); }

    private:
        // A change that is not on the card yet.
        struct Change
        {
            enum class Kind
            {
                File,    // `bytes` is the whole file
                Folder,  // a new folder
                Removed, // on the card, but gone for the game
            };
            Kind kind = Kind::File;
            std::string path;
            std::vector<uint8_t> bytes;
            std::time_t modified = 0;
            uint64_t order = 0;   // when it was made or closed
            int writers = 0;      // open for writing that many times
            bool changed = false; // false: opened, but nothing written yet
        };
        enum class What
        {
            Nothing,
            File,
            Folder
        };

        What look(const std::string &path) const;
        std::filesystem::path onCard(const std::string &path) const;
        const Change *change(const std::string &path) const;
        Change &addChange(Change::Kind kind, const std::string &path);
        bool inGroup(const std::string &path) const;
        static bool inFolder(const std::string &key, const std::string &folderKey);
        void forgetGroup(const std::string &folder);
        int32_t commit(const std::string &folder, const std::string &onlyPath);
        std::error_code putOnCard(const std::string &folder, const std::vector<const Change *> &changes);

        std::filesystem::path m_card;
        std::map<std::string, Change> m_changes; // by path (lower case on Windows)
        std::set<std::string> m_groups;          // the save folders being written
        uint64_t m_order = 0;
    };
}
