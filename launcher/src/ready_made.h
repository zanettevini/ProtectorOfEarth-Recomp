// ready_made.h: the game as a finished program, from a release (decision D24).
//
// A Windows release has two files next to the launcher's .zip, made by
// tools/release/make_game_package.bat on a PC that built the game:
//   game-windows.txt                                   the manifest below
//   ProtectorOfEarthRecomp-<version>-game-windows.tar.gz   the program
// The launcher reads the manifest of the newest release, downloads the
// program, compares its size and SHA-256 and unpacks it into program/ in the
// install folder. The player needs no build tools. The game's files (levels,
// models, sound) still come from the player's own disc.
//
// The manifest is "name = value" lines ('#' starts a comment):
//   version  = 0.1.3      the release (its tag is v0.1.3)
//   commit   = <40 hex>   the source it was built from
//   disc     = <40 hex>   SHA-1 of the SLUS_216.61 it was made for
//   launcher = 0.1.3      the oldest launcher that can install it
//   file     = <name>     the program's file in the same release
//   size     = <bytes>
//   sha256   = <64 hex>

#pragma once

#include "process.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>

namespace launcher
{

struct ReadyMade
{
    std::string version;
    std::string commit;
    std::string disc;
    std::string launcher;
    std::string file;
    uint64_t size = 0;
    std::string sha256;
};

// Whether this launcher installs ready-made games at all: on Windows, or
// when a test gives it an address (BEN10_LAUNCHER_PROGRAM_URL).
bool readyMadeSupported();

// The text of a manifest. False when something is missing or not what it
// should be (`why` says what). The file's name has no folder in it.
bool parseReadyMade(const std::string &text, ReadyMade &out, std::string &why);

enum class Fetch
{
    Ok,
    None,   // the newest release has no ready-made game: build it instead
    Failed, // no connection, or an answer that is no manifest
};
// The newest release's manifest, with curl (in Windows since 2018).
Fetch fetchReadyMade(ReadyMade &out, std::string &why, const std::atomic<bool> *cancel);

// The command that downloads the program into `folder` under its own name; it
// goes on where an interrupted download stopped.
Command downloadReadyMade(const ReadyMade &game, const std::string &folder);
// The percentage of a line of curl's progress bar, as 0..1.
bool curlProgress(const std::string &line, float &out);
// The command that unpacks `archive` (a path relative to `folder`) there.
Command unpackReadyMade(const std::string &archive, const std::string &folder);

// The processor has AVX2, and Windows lets programs use it: the game is built
// with it, and without it closes at once.
bool processorHasAvx2();

} // namespace launcher
