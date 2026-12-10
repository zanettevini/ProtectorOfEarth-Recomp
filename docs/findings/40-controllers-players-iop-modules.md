# 40. Controllers as the port's own code, a base for four players, fewer IRXs

## 1. What was seen

- The game's 15 EE-side libpad functions (findings/15 s.11) were bound to
  PS2Recomp's generic pad stubs. They worked, but the controllers were not
  the port's code, and they knew one player per port (ports 0 and 1,
  slot 0 only).
- The IOP interpreter still loaded and ran seven of the game's IRXs:
  SIO2MAN, MTAPMAN, PADMAN, MCMAN, MCSERV, LIBSD and CDARB. For five of
  them the EE never talks to the module any more:
  - PADMAN: every libpad call is answered on the EE side (above);
  - MCMAN, MCSERV: the memory-card library is bound to PS2Recomp's
    memory-card handlers (findings/18 s.3);
  - LIBSD: the port's native libsd answers every libsd import
    (findings/23);
  - CDARB: the EE's reads and door checks are the port's (findings/17); its
    init RPC was the only remaining call.
- The maintainer wants a base for four players in the future. The game
  itself has local co-op for two (ports 0 and 1; its co-op pause menu,
  findings/20 s.9).

This work started from an experiment in another copy of the repository
(an AI-written branch, never built): its replacements for libpad, the
memory-card modules, CDARB's init and LIBSD were reviewed here, then
rewritten (libpad, the memory-card modules) or taken as they were (CDARB,
LIBSD), and tested.

## 2. Players (src/input/players.cpp)

| player | where the game sees it | controller (default) |
|---|---|---|
| 1 | port 0, slot 0 | keyboard and gamepad 0 |
| 2 | port 1, slot 0 | gamepad 1 (with `players = 2` or `player2 = 1`) |
| 3 | port 0, slot 1 (multitap) | gamepad 2 (with `players = 3`) |
| 4 | port 1, slot 1 (multitap) | gamepad 3 (with `players = 4`) |

`playerN_gamepad` (BEN10_PLAYERn_GAMEPAD) picks another host gamepad for a
player (SDL's order of connection, 0-3). The keyboard and button mapping is
PS2Recomp's, unchanged. Players 3 and 4 use the two-multitap wiring as a
provisional choice: the game never opens slot 1, so nothing reads them
until its own player logic is changed for four (s.5).

## 3. libpad as the port's code (src/iop/pad_native.cpp)

13 of the 15 functions are replaced with the port's own; the two actuator
functions are vibration's (findings/39). Behaviour as PS2Recomp's stubs,
which the game was played with: a controller opens in digital mode; a mode
change, button-info change, pressure mode or request change makes
`scePadGetState` say "executing" once, then "stable"; the frame's pressure
bytes are full while a button is held, once the game turned pressure on.
One change: `scePadInfoAct` answers by property (findings/39 s.2).

State is kept per port and slot (2 x 4). With all 13 in place, PADMAN.IRX
is registered as a native module (PS2Recomp patch 0092): the game's load
call gets a module ID, the IRX is neither loaded nor run.
`BEN10_NATIVE_PADMAN=0` keeps the stubs and PADMAN.IRX.

## 4. Other IRXs no longer loaded

- MCMAN.IRX and MCSERV.IRX: `src/iop/memory_card_modules.cpp`
  (`BEN10_NATIVE_MCSERV=0` loads them). Nothing imports their exports
  (`tools/analyzer/irx_imports.py`: MCSERV imports MCMAN; MCMAN, PADMAN and
  MTAPMAN import SIO2MAN).
- CDARB.IRX: `src/iop/cdarb_native.cpp` answers the init RPC (function 0)
  with a native RPC server for SID `0x01212122` (16-byte reply, result 0,
  as the original's success), and registers the IRX as native while ALASD
  is native too (the interpreted ALASD imports `CDArb:4`/`CDArb:6`).
  `BEN10_NATIVE_CDARB=0` leaves CDARB entirely to the IRX.
- LIBSD.IRX: `src/iop/libsd_native.cpp` registers it as native whenever
  the native libsd import handler is on (it answers the interpreted
  fallbacks' libsd imports too).

SIO2MAN and MTAPMAN: s.7.

## 5. What four players would need (not done)

- The game's player logic: how it creates the second player (the co-op
  join, the "Drop Player One" menu), its player array and its limits, the
  camera that frames both players, the HUD, the save data. None of this is
  known yet.
- Whether the game's libpad code can open slot 1 (multitap): it links
  MTAPMAN, but no call with slot 1 has been seen.
- On the port's side the base is ready: four players, their controllers,
  their vibration, their port and slot.

## 6. Verified (Linux, Xvfb, lavapipe, the native renderer)

- The log: `[pad-native] libpad is the port's own (13 functions); PADMAN.IRX
  is not loaded`; `[IOP:native]` lines for PADMAN, MCMAN, MCSERV, LIBSD,
  CDARB and ALASD; `[CDARB:native] serving init RPC`. Only SIO2MAN and
  MTAPMAN are loaded as IRXs (plus the level modules the game loads later).
- The keyboard drives the menus (title, New Game), the memory card is
  found and read (`[MC] GetInfo`, `GetDir`, `Chdir`), the first level loads
  and is shown (screenshot checked). The sound could not be heard (no host
  sound device in the sandbox: the SPU2 runs without output, as before).
- Gamepads, two players and Windows: untested at the time of writing.

## 7. SIO2MAN and MTAPMAN

- MTAPMAN (the multitap manager): the EE never binds its RPC server
  (`tools/analyzer/rpc_calls.py` on the ELF lists the SIDs the game binds:
  CDARB, ALASD, PADMAN's two, MCSERV, the Bink module's loader and
  others, no multitap SID), and no module imports it
  (`tools/analyzer/irx_imports.py` on every IRX on the disc).
- SIO2MAN (the controller and memory-card bus): imported only by PADMAN,
  MCMAN and MTAPMAN.
- So `pad_native.cpp` registers MTAPMAN.IRX as native with PADMAN.IRX,
  and SIO2MAN.IRX too unless `BEN10_NATIVE_MCSERV=0` keeps MCMAN (which
  needs it).
- Linux: all eight disc modules show `[IOP:native] ... its IRX is not
  loaded`; the menus, the memory card and the first level work as in s.6.
  The only IRX still run by the IOP interpreter is the Bink movie player's
  sound module, which the game sends from its own executable for each
  movie (findings/25 s.3), here twice while loading the first level.
