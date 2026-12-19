// log_seal.h: a seal on each finished log, so "Report a bug" sends only
// logs as the game (or the launcher) wrote them (decision D21).
//
// When a game session ends (the launcher sees the game's process end,
// also after a crash) and when the launcher writes logs/setup.log, it
// writes <log>.seal next to the log:
//     Protector of Earth Recomp log seal 1
//     size <bytes>
//     hmac <HMAC-SHA-256 of the whole file, hex>
// The HMAC key is 32 random bytes made once per install folder
// (seal.key in the install folder). A log whose seal is missing, or whose
// size or HMAC no longer match (it was edited after the session), is not
// sent.
//
// What this is and is not: it stops a log changed after the game closed,
// by hand or by another program, and any other file put in logs/, from
// being sent as a session's log. It cannot stop someone who studies the
// open-source launcher and rewrites the seal with the key on their own
// computer. What reaches Discord is guarded on the relay's side as well:
// it accepts only text that reads as a game or setup log
// (tools/report-relay), so no program can be sent this way.

#pragma once

#include <string>

namespace launcher
{

enum class SealState
{
    Valid,    // the log is as it was when it was sealed
    Missing,  // no seal (the launcher was closed when the session ended, or an older launcher)
    Changed,  // the log was changed after it was sealed
};

// Seals `logFile` (a file in <root>/logs). False if it could not.
bool sealLog(const std::string &root, const std::string &logFile);

SealState checkSeal(const std::string &root, const std::string &logFile);

} // namespace launcher
