#pragma once
// A second game on this PC (two players on one PC). The game that is in the online party (the gateway: a friend, or the
// host) starts a second copy of the game. No menu opens one: only KH2COOP_TEST_SPAWN_GUEST=1 does, and without it no guest
// socket opens (avatar_link.cpp OpenGuestSocket). That copy is the guest: it never uses Steam networking (both games are
// one Steam account); it talks to the gateway over a loopback socket and the gateway passes its packets on to the host
// (avatar_link.cpp: the guest socket, KH2COOP_VIA). Each game has its own controller, its own window, its own settings
// file and co-op save folder; the guest's sound is off (one game's sound is enough).
//
// The guest is started with (second_game.cpp builds the environment; nothing else is passed):
//   KH2COOP_GUEST=1              this game is the second game on its PC
//   KH2COOP_GUEST_PARENT=<pid>   the gateway game's process (the guest closes itself at its title when that one is gone)
//   KH2COOP_VIA=127.0.0.1:<port> the gateway's guest socket: the guest joins the party through it by itself
//   KH2COOP_GUEST_NAME=<name>    the guest's player name (the gateway player's name + " 2")
//   KH2COOP_PAD / XINPUT_ONLY    its controller (or PAD=-2: the keyboard)
//   KH2COOP_PROFILE_DIR=<dir>    its own kh2coop_player.ini and gear files; KH2COOP_COOP_SAVE_DIR its own co-op saves
//   KH2COOP_SAVE_GUARD=1, DISPLAY_MODE=2, WINDOW_SIZE=WxH, WINDOW_RECT=x,y,w,h   windowed, placed, real saves untouched
//   KH2COOP_SOUND=0              muted (the gateway's sound plays)
// Test override: every KH2COOP_CHILD_<KEY>=V in the gateway's own environment becomes KH2COOP_<KEY>=V in the guest's.
// Controllers: at the start, the pad with a button down is game 1's (re-seated with InputAssignSeat, common.hpp), the guest
// gets another pad, else the keyboard; both are given back to game 1 when the guest is gone. Windows: two screens = the
// guest on the other one; one screen and a windowed game 1 = halves; the guest places itself from WINDOW_RECT.
// The row's states: kIdle/kFailed/kClosed = "start" (kFailed/kClosed carry a note), kStarting/kJoined = "close".

#include <cstddef>

namespace kh2coop {

enum class SecondGameState { kIdle, kStarting, kJoined, kFailed, kClosed };

struct SecondGameView {
    SecondGameState state = SecondGameState::kIdle;
    int playerId = -1;   // kJoined: the guest's player id (0-based; P3 = 2)
    char note[112] = {}; // kFailed / kClosed: why, menu-safe (letters, digits, . - / and spaces), else empty
};

// ---- The gateway game (game 1) ----
bool SecondGameCanStart(char* why, std::size_t size);  // false: `why` says why not (menu-safe, <= 111 chars)
bool SecondGameStart();      // starts the guest (non-blocking); false: refused or CreateProcess failed (see the view)
void SecondGameClose();      // closes the guest (WM_CLOSE, then TerminateProcess after 3 s)
void SecondGameGetView(SecondGameView& out);
void SecondGameFrame();      // from OnFrame, every frame, co-op on or off (both in the gateway and in the guest)

// ---- The guest game ----
bool SecondGameIsGuest();    // KH2COOP_GUEST=1 (read once)
// A setting that belongs to one game's link, controller or window (ROLE, PEER, PAD...): never handed from the first
// game to the second, and in the second game never read from the shared kh2coop.ini / launch file (kh2coop.cpp SettingText).
bool SecondGameIdentityKey(const char* key);

}  // namespace kh2coop
