// players.h: the players' controllers, up to four (findings/40).
//
// The game itself has local co-op for two players (ports 0 and 1). This is
// the port's side of the controllers, made for four so that a future
// change to the game's own player logic can use players 3 and 4: where the
// game sees each player (a PS2 port and multitap slot), which host device
// is each player's controller, reading it as a DualShock 2 frame, and its
// rumble.
//
// PLAYERS AND WHERE THE GAME SEES THEM
//   player 1: port 0, slot 0   the keyboard and the first gamepad
//   player 2: port 1, slot 0   a gamepad (default: the second)
//   player 3: port 0, slot 1   (multitap; the game never opens slot 1)
//   player 4: port 1, slot 1   (multitap)
//   Players 3 and 4 follow the usual two-multitap wiring; the mapping is
//   provisional until the game's four-player code exists (findings/40 s.3).
//
// OPTIONS (environment or settings file, read once)
//   BEN10_PLAYERS=1..4        players with a controller (settings: players);
//                             BEN10_PLAYER2=1 (player2 = 1) means 2
//   BEN10_PLAYER<n>_GAMEPAD=g  host gamepad g (0-3) for player n
//                             (settings: player1_gamepad ...); default n - 1

#pragma once

#include <cstddef>
#include <cstdint>

namespace ben10::input
{
    constexpr int kMaxPlayers = 4;
    constexpr int kPorts = 2;
    constexpr int kSlots = 4; // a multitap's four slots

    struct Seat
    {
        int port;
        int slot;
    };

    // Where the game sees player `player` (0-based).
    Seat seatOf(int player);
    // The player at a port and slot, or -1.
    int playerAt(int port, int slot);
    // Players with a controller (1-4).
    int playerCount();
    // The count while the game runs (the PC Settings menu's Second Player):
    // the game sees controllers in the new players' ports from its next
    // read. 1..kMaxPlayers.
    void setPlayerCount(int players);
    // The count the options gave at start (BEN10_PLAYER2, BEN10_PLAYERS).
    int startPlayerCount();
    // The host gamepad (0-3) of a player, or -1 when it has none.
    int gamepadOf(int player);
    // True when the player has a controller now (player 1 always: the
    // keyboard; the others while their gamepad is connected).
    bool connected(int player);

    // The player's controller as a DualShock 2 frame (the bytes PADMAN
    // writes: [2..3] buttons active-low, [4..7] right X/Y, left X/Y,
    // 0x80 centred). Analog sticks are always read; the caller decides the
    // mode byte. False when the player has no controller.
    bool read(int player, uint8_t (&frame)[32]);

    // Rumble on the player's gamepad: 0..1 per motor (low = the large
    // one), for `milliseconds` (0 stops it).
    bool rumble(int player, float low, float high, uint32_t milliseconds);
}
