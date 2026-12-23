# 69. The launcher and the game could close without a word

GitHub issue 1 (launcher 0.1.0): "Program launches, then closes itself
immediately after". The report does not say yet whether it is the launcher
or the game, and has no log. This is what the code could do in both cases.

## 1. The launcher

As soon as its window opens the launcher looks for Git, Python, Visual
Studio, CMake and Ninja, the disc's files and the source, on its worker
thread. That code called `std::filesystem` functions that throw, and
nothing caught them: a throw ends the process, and a windowed program on
Windows then only disappears.

What could throw there:

- `exists(p)` when the system cannot answer (no permission, a broken link,
  a drive that is gone);
- `path::string()` with MSVC, for a name the ANSI code page cannot hold: it
  was used on every folder in Program Files, looking for Python;
- `is_directory()` and going on to the next entry of a folder.

Also `SearchPathW` with a result longer than its buffer returned a length
that was taken for success, and the unwritten buffer was used.

Reproduced on Linux with a `game` folder that is a link to itself: the
launcher ended (abort) during the detection. That shows the defect, not
that it is what issue 1 met.

## 2. The game

`Running::exitCode()` was never read. A game that ended right after PLAY
left the launcher as it was before.

## 3. What changed

- `pathExists` and `folderEntries` (process.h) do not throw; names are
  compared as UTF-8.
- An exception in a job of the worker is shown as the error, and saved in
  logs/setup.log.
- Anything else that ends the launcher writes `launcher-crash.txt` next to
  it and shows a message with the reason.
- A game that ends with a code other than 0 is reported with the time it
  ran and the code. 0xC000001D is explained: the port is built for AVX2
  (patch 0066), which was not in the requirements.
- "Update now" stays on the window while an error is shown.

## 4. Checks

Linux: the case of s.1; stand-in games that end with 0, 5 and a signal; an
exception forced in the detection. The MinGW build in Wine: the window
opens; a forced crash and a forced exception in a thread show the message
and write the file. Not checked: Windows itself.

A launcher fix only reaches players in a new release's zip.
