# data/

Project data the build reads, versioned (decision D20).

| File | What | Made by |
|---|---|---|
| `functions.csv` | the game's function list: name, start and end address, size of every function and entry point the recompiler translates (about 21,000 rows) | headless Ghidra, `tools/ghidra_analyze.sh` / `.ps1` (findings/12), then copied here |

`functions.csv` holds no code and no bytes of the game: names (Ghidra's
`FUN_` and `entry_` names, or the library names the project found) and
addresses. It is versioned so that a build needs only the player's disc
and a compiler, not Java and Ghidra (decision D20). After a new analysis
(a change to `tools/ghidra_scripts/`), copy the new
`generated/ghidra/functions.csv` here in the same commit.
