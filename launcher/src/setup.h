// setup.h: the launcher's work: the disc, the build tools, the source, the
// build, starting the game (decision D20).
//
// Everything lives in the install folder: the launcher's own folder unless
// the player chose another one (remembered in install-folder.txt next to
// the launcher):
//   game/            the files copied from the player's disc, and the saves
//                    (game/saves, findings/18), kept across updates
//   program/         the finished game from a release (ready_made.h, decision
//                    D24): the release channel on Windows has this instead of
//                    source/ and needs no build tools
//   source/          the project's source (git) at the newest release this
//                    launcher can build (release channel) or main, its
//                    build in source/out/build/launcher/; source/game is a
//                    link to ../game (the recompiler reads game/SLUS_216.61)
//   logs/            one log per game session
//   reports/         the bug reports the player made, as sent (report.h)
//   seal.key         the key of the logs' seals (log_seal.h)
//   ben10_poe.ini    the game's settings (BEN10_SETTINGS)
//   launcher.ini     what the launcher remembers (disc image, channel, build)
//
// The long steps run on a worker thread; the window (main.cpp) shows their
// log and progress and never waits for them.

#pragma once

#include "process.h"
#include "ready_made.h"

#include <atomic>
#include <ctime>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace launcher
{

// The project's repository and the supported disc.
constexpr const char *kRepositoryUrl = "https://github.com/zanettevini/ProtectorOfEarth-Recomp.git";
constexpr const char *kReleasesUrl = "https://github.com/zanettevini/ProtectorOfEarth-Recomp/releases";
// SLUS_216.61, Ben 10: Protector of Earth, USA, version 1.01: the only
// executable the recompiled code matches (AGENTS.md s.1).
constexpr const char *kElfSha1 = "ac2ef382635c908680d7d5d6fc7144256d6e7a8d";

struct Tool
{
    std::string name;   // "Git"
    std::string path;   // found program (empty: missing)
    std::string detail; // version or what is missing
};

class Setup
{
public:
    Setup();
    ~Setup();

    // ---- What is there (filled by refresh(), read by the window) ----------
    struct Snapshot
    {
        bool busy = false;
        std::string task;        // the running step
        float progress = -1.0f;  // 0..1, or < 0 when unknown
        std::string error;       // the last step's failure, if any
        bool discReady = false;  // game/ holds the supported disc's files
        std::string discPath;    // the image last used
        std::string root;        // the install folder
        double freeGb = -1.0;    // free space there (< 0: unknown)
        std::vector<Tool> tools; // the build tools
        bool toolsReady = false;
        bool canInstallTools = false; // winget found (Windows)
        bool sourceReady = false;     // source/ at the wanted version
        bool built = false;           // the game is built from that source
        // Not built from that source, but the game's executable from an
        // earlier build is there (an update downloaded, then not built or
        // its build failed): PLAY starts that earlier build.
        bool previousBuild = false;
        bool wasBuilt = false;        // built here before (the button says BUILD, not INSTALL)
        bool running = false;         // the game runs
        std::string channel;          // "release" or "development"
        std::string wantedRef;        // tag or branch the source should be at
                                      // (empty: the newest release, not chosen yet)
        std::string updateNote;       // a newer version, if one was found
        bool updateIsLauncher = false; // the newer version needs a new launcher
        // The game comes finished from the release (ready_made.h): no tools
        // and no source; toolsReady and sourceReady are true, `built` is
        // whether it is installed.
        bool readyMade = false;
        uint64_t downloadBytes = 0;    // its download (0: not known)
    };
    Snapshot snapshot();
    // Log lines from index `from` on (the window keeps its index).
    std::vector<std::string> logFrom(size_t &from);

    // ---- Actions (each returns at once; the work runs on the worker) ------
    void refresh();                        // detect everything again
    void useDisc(const std::string &iso);  // check the image, copy its files
    void installTools();                   // winget (Windows)
    void installAll();                     // every missing step in order
    void update();                         // newest source of the channel, rebuild
    void rebuild();                        // build again from scratch of the build folder (ready-made: download it again)
    void setChannel(const std::string &channel);
    // Another install folder: nothing is moved; the launcher uses what is
    // there (an install, or nothing yet) and remembers the choice.
    void setRootFolder(const std::string &folder);
    void cancel() { m_cancel = true; }
    // Starts the game. False with the reason as the error.
    bool play();
    // ben10_poe.ini with the first start's settings when it does not exist
    // yet (play() and the Controls page, before it adds its lines).
    bool ensureSettingsFile();

    // The install folder as the window shows it (thread safe).
    std::string rootFolder();
    // Windows' 260-character path limit: deeper install folders can break
    // the build (dependencies hold paths of about 200 characters).
    static constexpr size_t kLongRootWarning = 50;
    // The game's log of the session that runs, sealed when the game ends
    // (log_seal.h). Empty when no session runs.
    bool sessionToSeal();
    std::string savesFolder() const;
    std::string logsFolder() const;
    std::string reportsFolder() const; // bug reports as sent (report.h)
    std::string settingsFile() const;  // ben10_poe.ini

private:
    void post(std::function<void()> job);
    Snapshot current(); // the snapshot without asking about the game (worker thread)
    void log(const std::string &line);
    void saveSetupLog(); // logs/setup.log, sealed
    void setTask(const std::string &task, float progress = -1.0f);
    void fail(const std::string &why);
    int run(const Command &cmd, const std::function<void(const std::string &)> &onLine = {});

    // Steps (worker thread). Each returns false on failure (fail() called).
    void detect();
    bool stepDisc(const std::string &iso);
    bool stepTools();
    bool stepSource();
    bool stepBuild(bool clean);
    // The finished game of the newest release into program/.
    bool stepProgram();
    // Asks for the newest release's manifest unless it was already asked
    // since refresh(); false when the source has to be built instead.
    bool readyMadeWanted();
    // detect() for the finished game.
    void detectReadyMade(bool discReady);
    std::string programFolder() const;
    bool linkGame();
    void checkUpdates();
    // The newest release tag in source/ whose launcher/REQUIRED_LAUNCHER.txt
    // this launcher meets; `tooNew` gets a newer tag that needs a newer
    // launcher, if any. Empty when there is none.
    std::string pickRelease(std::string &tooNew);
    void setReleaseTag(const std::string &tag);

    std::string gitPath() const;
    std::string headCommit();
    std::string buildFolder() const;
    std::string executablePath() const;
    void loadState();
    std::mutex m_sealMutex;
    std::string m_gameLog; // the running session's log, to seal when it ends
    void saveState();

    // Written only by the worker (setRootFolder), while busy; the window's
    // actions that read it are disabled while busy.
    std::string m_root;
    std::thread m_worker;
    std::mutex m_mutex;
    std::deque<std::function<void()>> m_jobs;
    bool m_quit = false;
    std::atomic<bool> m_cancel{false};

    Snapshot m_snap;              // guarded by m_mutex
    std::vector<std::string> m_log; // guarded by m_mutex
    std::string m_builtCommit;    // from launcher.ini
    std::string m_cmakePath;      // Windows: the CMake and Ninja the build uses
    std::string m_ninjaPath;
    // Ready-made (worker thread, but m_useProgram).
    std::string m_programVersion; // the installed program/'s version (launcher.ini)
    ReadyMade m_manifest;         // the newest release's
    bool m_manifestAsked = false;
    Fetch m_manifestResult = Fetch::None;
    std::string m_manifestWhy;    // why it failed
    std::atomic<bool> m_useProgram{false}; // PLAY starts program/'s, not a build
    std::string m_releaseTag;     // the release the source is at (launcher.ini)
    std::string m_repository;     // kRepositoryUrl, or BEN10_LAUNCHER_REPO (tests)
    bool m_channelChosen = false; // the channel was set in launcher.ini or by the player
    std::string m_vsPath;         // Visual Studio (Build Tools) folder
    std::string m_pythonPath;
    Running m_game;
    std::time_t m_gameStarted = 0; // when the window started it (window thread)
};

} // namespace launcher
