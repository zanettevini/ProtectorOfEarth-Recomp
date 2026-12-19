// report.h: "Report a bug" (the launcher's window, main.cpp).
//
// What it does
//   - Lists the game's sessions: one log per session in the install
//     folder's logs/ (game-YYYYMMDD-HHMMSS.log, written by Setup::play),
//     and the launcher's last install or build (logs/setup.log).
//     For each: when it started and how long it ran (the file's last
//     change), the game's version (the log's "[version]" line), the levels
//     it went through (the log's level sections, "[HOOVER DAM] level 14
//     starts", findings/61) and problems the log shows (a freeze, a fatal
//     error).
//   - Sends a report: the chosen session's log, the player's text, an
//     optional contact, ben10_poe.ini (optional), the launcher's and the
//     system's versions. It goes to the project's relay (a Cloudflare
//     Worker, tools/report-relay), which posts it to a private Discord
//     channel. The address is launcher/REPORT_URL.txt, built in.
//   - Only a log whose seal is valid is sent: one the game (or the
//     launcher) wrote and nobody changed afterwards (log_seal.h). The
//     relay also accepts only text that reads as a game or setup log.
//   - Before sending, the player's user folder in the texts becomes
//     %USERPROFILE% (their name is often in it).
//   - Every report is first written to the install folder's reports/
//     (report.txt, log.txt, settings.ini); when sending fails, or no relay
//     is built in, that folder is what the player can send by hand.
//
// Sending uses curl (in Windows 10 and 11 since 2018; on Linux, the
// system's), run with the report's folder as its working folder so that
// only plain file names cross the command line. It runs on its own thread.

#pragma once

#include "log_seal.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace launcher
{

struct Session
{
    std::string path;      // the log file (UTF-8)
    std::string fileName;  // game-20261219-003720.log
    std::string started;   // "2026-12-19 00:37"
    long seconds = -1;     // how long it ran (< 0: unknown)
    uintmax_t bytes = 0;
    std::string version;   // "Protector of Earth Recomp 0.1.0 (abc1234)"
    std::vector<std::string> levels; // in order, repeats folded ("MAP", "HOOVER DAM")
    std::vector<std::string> problems; // "freeze", "fatal error" ...
    bool setupLog = false; // logs/setup.log: the launcher's last install or build
    SealState seal = SealState::Missing; // only a Valid log is sent (log_seal.h)
    std::string sortKey;   // "20261219-003720": newest first
};

// The sessions in a logs folder, newest first.
std::vector<Session> listSessions(const std::string &logsFolder);

// Why a session cannot be sent ("" when it can).
std::string sealProblem(const Session &s);

// "MAP > HOOVER DAM > MAP" (at most `max` names, then "...").
std::string levelsText(const Session &s, size_t max = 8);
// "14 min", "1 h 05 min", "?".
std::string durationText(long seconds);

// The player's user folder (USERPROFILE, HOME) in `text` replaced by
// %USERPROFILE%, with either kind of slash and any letter case.
std::string anonymize(const std::string &text);

// The system's name and version ("Windows 10.0.26100", "Linux 6.8.0").
std::string systemVersion();

struct ReportInput
{
    std::string endpoint;        // the relay's address; empty: save only
    std::string reportsFolder;   // <install>/reports
    std::string settingsFile;    // <install>/ben10_poe.ini
    bool includeSettings = true;
    Session session;
    std::string description;
    std::string contact;
    std::string launcherVersion; // "0.1.0, release channel"
};

class ReportSender
{
public:
    enum class State
    {
        Idle,
        Sending,
        Sent,     // id() holds the relay's report id
        Saved,    // no relay built in: the report is in folder()
        Failed,   // error() says why; the report is in folder()
        Refused,  // the log's seal is not valid: nothing written or sent
    };

    ~ReportSender();
    // Writes the report's files and sends them, on a thread. Ignored while
    // a report is being sent.
    void start(const ReportInput &input);
    State state() const { return m_state.load(); }
    std::string id();
    std::string error();
    std::string folder();
    void reset();

private:
    void run(ReportInput input);
    std::atomic<State> m_state{State::Idle};
    std::mutex m_mutex;
    std::string m_id, m_error, m_folder;
    std::thread m_thread;
};

} // namespace launcher
