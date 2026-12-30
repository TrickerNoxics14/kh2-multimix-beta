// Gummi missions together: in a Gummi Ship mission each game shows the other players' ships flying beside its own.
//
// The hangar's ready check (gummi_lobby.cpp) launches every game into the same mission at the same time. From the
// hangar's READY screen on, each game sends the blueprints of the ships it picked ("KH2b": its main ship and up to two
// teeny ships; every second there, every two seconds in a mission). A mission load builds a ship record for each ship
// picked in the hangar; for each other player's blueprint that came for this mission we build it into a record of our
// own with the game's builder, and when the mission makes its ships we make one more gb::FRIEND (the teeny ship class)
// from each: their main ship and their teeny ships at their own size, besides our main ship and both our teeny ships.
// With two or more other players (a party of 3 to 5) only their main ships come: the parts of eight ships load
// more files than the game's file cache keeps room for besides the mission's own (four players: six ships). With five
// players the heap may not hold all four other main ships: RoomForOneMore leaves the ones that don't fit out.
// The Gummi heap (a kn::MemoryAllocator of 0xCE0000 bytes at *(exe+0x9A8780), made when Gummi mode starts) holds the
// mission's ships and later files; its blocks are a list by address and a new block goes after the last one made
// when it fits there, else in the first room that fits. Each ship's model maker (exe+0x529AC0) takes about 2 MB of
// work buffers, then the model after them, then lets the buffers go: each ship would leave a 2 MB hole and take 2.6 MB
// of the heap's free end. With four different ships the mission's later files (60gb_effect.bar, 1.88 MB, and the battle
// HUD's sprite file, 1.5 MB, each in one block) would find no room: the allocation gives 0, the game reads the sprite
// file to address 0x40 (its alignment of 0) and crashes (exe+0x470F54). So the model maker of the other players' ships
// gets our own work buffers (Substitute): each of their ships takes only its model from the heap.
// And an other player's ship is built only while its model and the mission's later files still fit (RoomForOneMore):
// else it is left out (its player's HP still shows, gummi_hud.cpp). (A larger heap is no way out: past 16 MB used the
// game's drawing crashes, exe+0x1AF739.)
// The game reads a ship's record by the ship's number (exe+0xAEF488 + 0x28 * n), so while it builds or draws one of our
// extra ships, its record stands in teeny ship 2's place for that call only.
// A mission's ships move in the frame of the mission's rail (local coordinates; the frame follows the rail): the
// player's ship (gb::PLAYER) sits at the plane offset the stick moves (x -180..180, y -140..140, z 0), the teeny ships
// at fixed places beside it ((+-100, 0, -14) from it). Each game sends its ships' local places and headings ("KH2f")
// every frame; the other games put that player's ships there, so they fly where they fly on their screen, banking as
// they bank.
// Every flight starts in the plane's middle, so as it starts each game moves its own ship to its place in the party's
// formation (as in a two-player shoot-'em-up: two side by side at x -110 / +110, three as a triangle), eased over half
// a second (never past the plane's bound). It sends where its ships are going, and draws the others less the rest of
// its own ship's way, so the formation moves as one. Every game counts the same players: those whose ships it made and
// those it hears flying the mission. In a start event their ships fly beside ours at their place in the formation
// (z -40; the flight eases them on from there), once their game is in the mission too; while their ship is destroyed,
// gone (nothing heard for 0.5 s), on another mission, or its mission or ours is over (lost or cleared: the end screens)
// they are moved far out of sight.
// They fire when their player fires: "KH2f" says whether their main ship fired its guns in each of the last 8 frames,
// and for such a frame we fire all their ships' guns the way the game fires a teeny ship's (exe+0x1FBBD0). Their guns
// belong to our extra ships (a gun only shoots while its owner, gun+0x38, lives), and our own presses don't fire them.
// Their shots hit our enemies; enemy shots don't hit them (they test our ship and our two teeny ships), and they can't
// end our mission (the broken check, exe+0x1FE240, asks only about those three).
// Their lock-on: when their player lets go of a lock-on, "KH2f" says how many targets of each kind it fired at. Our
// game then locks as many of our enemies with our own lock-on record (as the game's auto-lock does, exe+0x1F8E10, with
// their counts as the limits for that call) and fires their ships' lock-on weapons at them the way the player's release
// does. Their marks go past the record's entries in use (the HUD draws an icon for each of those, and those stay our
// own player's), and we step them each frame as the record's update steps its own; our own marks (the lock-on may be
// locking all the time: an option) are set aside for that call and come back as they were.
// The score is the party's: each game keeps
// apart the points its own game gave (every enemy's points go through exe+0x207A50), sends them in "KH2f", and shows
// its own plus every other player's in this mission, so every game shows the same score; once its own mission is over
// (lost or cleared) the score stays as its end screens show it. The score's last digit counts the hits our ship took
// (exe+0x207A90, up to 9) and stays our own: points come in tens. The points of hits and kills by the other players'
// shots in our game are left out: their own game counts that hit (it is where they shot), so the party's score would
// count it twice. A shot made while a gun of one of our extra ships steps is theirs. The points of the enemies are
// added up by gummi_share.cpp, where each counts once (with KH2COOP_GUMMI_SHARE=0 an enemy whose last hit was theirs gives
// none when it dies).
// One mission for all: when another player's mission is lost (their ship destroyed, their game on its lost screens),
// ours is lost too: our ship blows up as if broken (no revive) and the game shows its end menu (Continue / Gummi Menu /
// World Map). Only their mission's own loss does it (a ship destroyed while ours flies), not a lost screen they were on
// already.
// Their ship's HP: "KH2f" also says our ship's
// HP, max HP and the HP HUD's ship icon; gummi_hud.cpp shows each other player's in a small gauge next to ours. It also
// says what our HP HUD shows in its center (red while a hit flashes it) and its lock-on marks, so that gauge has them
// too.
//
// The game's side:
// - exe+0xAF0540: the player's ship (gb::PLAYER; null outside a mission). +8 local place, +0x28 / +0x38 local heading
//   vectors, +0x1F8 bit 1 local coordinates, +0x5D8 state (1 the start event, 2 flying, 3 a scripted move, 4
//   destroyed, 5 revived), +0x570 its stats (0x58 bytes; each ship's record adds to them; +0x578 its HP, a float, and
//   +0x57C its max HP: the HP HUD's gauge, exe+0x235CD0), +0x488 its own ship
//   (gb::GUMISHIP), +0x688 / +0x690 the teeny ships (gb::FRIEND, the same layout, local places too; their ship +0x440,
//   whose +0x90 is its number: 1, 2), +0xB90 its lock-on record, +0x140C flags (0x10 broken: exe+0x1FE240 blows it up
//   next step; 0x80000 its revive used).
// - exe+0x1FCF00 makes the ships: the player, then exe+0x22B500(object 0x5A0 from the pool exe+0x1E1FA0, place, turn,
//   n) for each teeny record with a blueprint; the gb::FRIEND's ship is number n + 1, built from that record
//   (exe+0x1FAB30: its parts, gb::DECOGUMI_*, part+0x548 its ship) and adds the record's stats to the player's.
// - A ship's record (0x28 bytes): +8 the blueprint, +0x10 its model. exe+0x1FA590 (a load step) builds the picked
//   ships' with exe+0x2061D0(record, blueprint, task); exe+0x1FAFE0(ship, entry) draws +0x10's model every frame;
//   exe+0x1FA500 clears all three (exe+0x205EE0 each) when the mission is left. A Continue keeps them and makes the
//   ships again; objects die through their vtable slot 0 (gb::FRIEND's exe+0x22B410).
// - Guns (gb::GUN): exe+0x1FBBD0(ship) asks every gun of the ship's gun parts to fire (exe+0x1F26A0: gun+0x9C bit 0);
//   the player's step calls it for its own ship and its two teeny ships while the fire button is held; each gun fires
//   from its own step (exe+0x1F0F00) while its owner (gun+0x38) lives. A teeny ship's gun part sets its guns' owner
//   from the player's teeny ship of the ship's number (exe+0x203330 when it is made, exe+0x202BD0's first step).
// - Lock-on (exe+0x1FE6C0, the player's step): holding fire locks (exe+0x1F8CE0); letting go fires: exe+0x1FB610(ship,
//   record) for the main ship and each teeny ship (+0x440), then exe+0x1FB6A0 the same while exe+0x1F80C0 finds a kind
//   2 target left; exe+0x1F8D90 lets go first (state 1 -> 2; each kind's timer +0x730 starts again). With
//   exe+0x9BA860 bit 0 (an option) the step locks while the button is up and fires when it is
//   pressed: the record stays in state 1 between. The record: +8 entries of 0x38 (+0x18 target, +0x30 kind 0-3,
//   +0x34 state: 0 free, 1 locked, 4 / 5 fired, 8), +0x708 state (1 locked), +0x70C four limits by kind, +0x71C entries
//   in use (room for 32; set by the ship's stats, and the HUD, exe+0x235CD0, has an icon for each); exe+0x1F7900
//   updates it every frame, each entry in use with exe+0x1F7BC0(entry) (4 -> 5 -> 7 -> 8 -> 9 -> 0 as its shot flies
//   and its HUD mark goes). A weapon keeps the entry it fires at (exe+0x2326C0: weapon +0xB8).
// - Shots: every shot starts in exe+0x23E060 (pool shots, stepped by exe+0x23DB00) or exe+0x23D4D0 (gb shots, stepped
//   by exe+0x23D160); a gun makes its shots inside its step. An enemy is hit inside the shot's step
//   (exe+0x214190(enemy, attack): 10 points through exe+0x233A10) and gives its points when it dies (exe+0x214350 /
//   exe+0x2144F0 -> exe+0x233920; exe+0x2339B0 for some).
// - exe+0x22B4B0: gb::FRIEND's matrix step (vtable exe+0x5B5FB0 slot 4): the world matrix +0x68 from +8, +0x28, +0x38
//   and the scale +0x58, through the rail frame when +0x1F8 bit 1.
// - exe+0xAEA1A0 + 0x80: the flight's plane offset (floats x, y, z): the stick moves it, the game keeps it in x +-180,
//   y +-140, and gb::PLAYER +8 follows it (a write there moves the ship; -y is up on the screen). exe+0xAD9474: the
//   Gummi mode's state (exe+0x1E1BA0): 4-8 the start event and the flight (0xC / 0xD a scripted part), 0xA / 0xB lost
//   and 0xF its end menu, 0xE cleared, 0x10 the results and 0x12 / 0x13 its end menu.
// - The hangar's picks: exe+0x9A8824 u8[3]; exe+0x2437F0 copies the main ship's blueprint to exe+0x9A8880 (0x800
//   bytes), teeny ship n's is at exe+0x9A9080 + 0x400 * (n - 1) (exe+0x151CC0). A blueprint: a 0xE4-byte head, then
//   lists by its counts (exe+0x52D8A0).
// - exe+0x72B130 u32: the mission's score (the HUD's SCORE). exe+0x207A50(n) adds n unless exe+0x72B134 (set by
//   exe+0x207AC0) is, and keeps it under 99999990 plus the last digit; exe+0x207A90 adds 1 unless the last digit is 9;
//   exe+0x207AE0 (from exe+0x1E1BA0) zeroes both.
// Missions run with co-op off (scene_guard.cpp): this runs whenever the link is up; the link hands "KH2f" and "KH2b" on
// then too, with the sender (NetLinkIgnore). Two to five players online.

#include "gummi_fly.hpp"

#include <windows.h>

#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <intrin.h>

#include "avatar_link.hpp"
#include "common.hpp"
#include "gummi_hud.hpp"
#include "gummi_lobby.hpp"
#include "gummi_share.hpp"
#include "party_link.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

constexpr std::uintptr_t kScene = 0x9006B4;  // u32 scene type: 2 the Gummi Ship mission
constexpr std::uint32_t kMissionScene = 2;
constexpr std::uintptr_t kGummiPlayer = 0xAF0540;  // gb::PLAYER*
constexpr std::uintptr_t kRoute = 0x9A8788, kEx = 0x9A878C, kLevel = 0x716C00;  // the mission (gummi_lobby.cpp)
constexpr std::size_t kPos = 0x08, kHeadA = 0x28, kHeadB = 0x38, kDead = 0x1FC, kState = 0x5D8, kStats = 0x570,
                      kStatsSize = 0x58, kMainShip = 0x488, kTeeny1 = 0x688, kTeeny2 = 0x690, kShip = 0x440,
                      kPartShip = 0x548, kGunOwner = 0x38, kFlags = 0x140C, kHp = 0x578, kHpMax = 0x57C;
constexpr std::int32_t kHpSane = 1000000;  // a max HP past this isn't a ship's: no gauge
constexpr std::uint32_t kBroken = 0x10, kRevived = 0x80000;  // gb::PLAYER +0x140C: blow up next step, no revive
// The lock-on record (gb::PLAYER +0xB90).
constexpr std::size_t kLock = 0xB90, kLockState = 0x708, kLockLimit = 0x70C, kLockUsed = 0x71C,
                      kLockTimers = 0x730, kLockTimersSize = 0x40, kLockEntry = 8, kLockEntrySize = 0x38,
                      kEntryKind = 0x30, kEntryState = 0x34;
constexpr int kLockRoom = 32, kLockKinds = 3;  // kind 3 locks our own ship: not copied
constexpr std::uintptr_t kFriendMatrix = 0x22B4B0;  // (table, gb::FRIEND*): mov rcx, rdx; jmp exe+0x1E53F0
constexpr std::uint8_t kFriendMatrixBytes[] = {0x48, 0x8B, 0xCA, 0xE9, 0x38, 0x9F, 0xFB, 0xFF};
constexpr std::uintptr_t kRecordsStep = 0x1FA590;  // (task): the mission load's step that builds the ship records
constexpr std::uint8_t kRecordsStepBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10,
                                              0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x20};
constexpr std::uintptr_t kMakeShips = 0x1FCF00;  // (): the player's ship and a gb::FRIEND for each teeny record
constexpr std::uint8_t kMakeShipsBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10,
                                            0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x40};
constexpr std::uintptr_t kDraw = 0x1FAFE0;  // (gb::GUMISHIP*, draw entry): draws the model of the ship's record
constexpr std::uint8_t kDrawBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18,
                                       0x55, 0x57, 0x41, 0x56, 0x48, 0x8D, 0x6C, 0x24, 0xB9};
constexpr std::uintptr_t kFriendGone = 0x22B410;  // (table, gb::FRIEND*): its destroy (vtable slot 0)
constexpr std::uint8_t kFriendGoneBytes[] = {0x48, 0x85, 0xD2, 0x74, 0x29, 0x53, 0x48, 0x83, 0xEC,
                                             0x20, 0x48, 0x8D, 0x8A, 0x40, 0x04, 0x00, 0x00};
constexpr std::uintptr_t kRecordsClear = 0x1FA500;  // (): clears the three ship records (leaving the mission)
constexpr std::uint8_t kRecordsClearBytes[] = {0x48, 0x83, 0xEC, 0x28, 0x48, 0x8D, 0x0D, 0x7D, 0x4F, 0x8F, 0x00};
constexpr std::uintptr_t kGunPart = 0x202BD0;  // (gb::DECOGUMI_GUN*): a gun part's step (its first sets the guns' owner)
constexpr std::uint8_t kGunPartBytes[] = {0x4C, 0x8B, 0xDC, 0x49, 0x89, 0x73, 0x10, 0x49, 0x89, 0x7B, 0x18, 0x55};
constexpr std::uintptr_t kFire = 0x1FBBD0;  // (gb::GUMISHIP*): asks every gun of the ship to fire
constexpr std::uint8_t kFireBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83,
                                       0xEC, 0x20, 0x48, 0x8B, 0xF9, 0x33, 0xDB};
// Lock-on (hooked: the ship's lock-on fire; called: the rest).
constexpr std::uintptr_t kLockFire = 0x1FB610;  // (gb::GUMISHIP*, record): its lock-on weapons fire at the record's marks
constexpr std::uint8_t kLockFireBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10,
                                           0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xFA, 0x48, 0x8B, 0xF1};
constexpr std::uintptr_t kLockFireMore = 0x1FB6A0;  // (gb::GUMISHIP*, record): its kind 2 weapons, one more each
constexpr std::uint8_t kLockFireMoreBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10,
                                               0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xF2, 0x48, 0x8B, 0xF9};
constexpr std::uintptr_t kLockOne = 0x1F8E10;  // (record): state 1, one more mark of each kind 0-2 (the auto-lock)
constexpr std::uint8_t kLockOneBytes[] = {0xB2, 0x01, 0xC7, 0x81, 0x08, 0x07, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0xE9};
constexpr std::uintptr_t kLockEntryStep = 0x1F7BC0;  // (entry): one entry's step (the record's update calls it)
constexpr std::uint8_t kLockEntryStepBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x56, 0x48, 0x83, 0xEC,
                                                0x40, 0x48, 0x63, 0x41, 0x34, 0x33, 0xF6, 0x48, 0x8B, 0xD9};
constexpr std::uintptr_t kLockLeft = 0x1F80C0;  // (record): a locked kind 2 entry, or null
constexpr std::uint8_t kLockLeftBytes[] = {0x44, 0x8B, 0x81, 0x1C, 0x07, 0x00, 0x00, 0x33, 0xD2, 0x4C, 0x8B, 0xC9};
// Whose points (hooked).
constexpr std::uintptr_t kGunStep = 0x1F0F00;  // (gb::GUN*): a gun's step; it makes its shots
constexpr std::uint8_t kGunStepBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x60, 0x48, 0x8B, 0xD9, 0x48, 0x8B, 0x49, 0x38};
constexpr std::uintptr_t kShotStart = 0x23E060, kShotStartB = 0x23D4D0;  // (shot, from, kind, place, way, attack)
constexpr std::uint8_t kShotStartBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89,
                                            0x74, 0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x89, 0x51, 0x38};
constexpr std::uintptr_t kShotStep = 0x23DB00, kShotStepB = 0x23D160;  // (shot): moves it, hits what it meets
constexpr std::uint8_t kShotStepBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x48,
                                           0x89, 0x7C, 0x24, 0x18, 0x55, 0x48, 0x8B, 0xEC, 0x48, 0x81, 0xEC};
constexpr std::uintptr_t kMedalStep = 0x20E260;  // (medal) -> still there
constexpr std::uint8_t kMedalStepBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x8B, 0x81, 0xA0, 0x00, 0x00, 0x00, 0x48, 0x8B, 0xD9};
// The hits outside those steps: a ship's ramming parts hit in their own step, a bomb's blast (fired by the lock-on) in its own.
constexpr std::uintptr_t kRamStep = 0x23F200;  // (table, gb::DECOGUMI_PHYSICAL*): a ramming part's step
constexpr std::uint8_t kRamStepBytes[] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x20, 0x55, 0x48, 0x81, 0xEC, 0x00, 0x01,
                                          0x00, 0x00, 0x48, 0x89, 0x70, 0x08, 0x48, 0x8B, 0xCA};
constexpr std::uintptr_t kBlastNew = 0x224BC0;  // (kind, place, turn, attack) -> gb::PLAYER_EXPLOSION*, made by the lock-on's fire (0x240BE0)
constexpr std::uint8_t kBlastNewBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89,
                                           0x74, 0x24, 0x18, 0x57, 0x41, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x50};
constexpr std::uintptr_t kBlastStep = 0x225050;  // (gb::PLAYER_EXPLOSION*) -> goes on: hits what is in it
constexpr std::uint8_t kBlastStepBytes[] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x08, 0x48, 0x89, 0x70, 0x10, 0x48,
                                            0x89, 0x78, 0x18, 0x55, 0x48, 0x8D, 0x68, 0xA1};
constexpr std::uintptr_t kEnemyHit = 0x214190;  // (enemy, attack): an enemy is hit
constexpr std::uint8_t kEnemyHitBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0xD9};
constexpr std::uintptr_t kEnemyDies = 0x214350;  // (enemy, with points): an enemy is destroyed
constexpr std::uint8_t kEnemyDiesBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x56, 0x48, 0x83, 0xEC, 0x40};
constexpr std::uintptr_t kEnemyDiesB = 0x2144F0;  // (enemy): another enemy kind's points when destroyed
constexpr std::uint8_t kEnemyDiesBBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x8B, 0x81, 0x70, 0x04, 0x00, 0x00};
constexpr std::uintptr_t kKillPoints = 0x233920, kHitPoints = 0x233A10, kPartPoints = 0x2339B0;  // -> exe+0x207A50
constexpr std::uint8_t kKillPointsBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9};
constexpr std::uint8_t kHitPointsBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0xBB, 0x0A, 0x00, 0x00, 0x00};
constexpr std::uint8_t kPartPointsBytes[] = {0x48, 0x83, 0xEC, 0x28, 0xE8};
// Called, not hooked: checked to be the ones we know.
constexpr std::uintptr_t kBuild = 0x2061D0;  // (record, blueprint, task): one ship's record; mov [rcx+8], rdx
constexpr std::uint8_t kBuildBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57,
                                        0x48, 0x83, 0xEC, 0x20, 0x49, 0x8B, 0xF0, 0x48, 0x89, 0x51, 0x08};
constexpr std::uintptr_t kRecordFree = 0x205EE0;  // (record): frees its model and clears it
constexpr std::uintptr_t kPoolFree = 0x1E2030;      // (part): a record's +0 pool part, as exe+0x205EE0 frees it
constexpr std::uintptr_t kModelRelease = 0x1A3A60;  // (model + its +8): the model's release, as exe+0x52BE90 calls it
const std::uint8_t kPoolFreeBytes[] = {0x48, 0x8B, 0xD1, 0x48, 0x8B, 0x0D};
const std::uint8_t kModelReleaseBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x0F, 0xBF, 0x01, 0x48, 0x8B, 0xD9};
constexpr std::uint8_t kRecordFreeBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24,
                                             0x10, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9};
constexpr std::uintptr_t kGummiAlloc = 0x1E1FA0;  // (size): the gb objects' pool
constexpr std::uint8_t kAllocBytes[] = {0x48, 0x8B, 0xD1, 0x45, 0x33, 0xC0, 0x48, 0x8B, 0x0D};
constexpr std::uintptr_t kFriendNew = 0x22B500;  // (object, place, turn, n): gb::FRIEND with teeny record n + 1
constexpr std::uint8_t kFriendNewBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10,
                                            0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x30};
// The ship model maker ((allocator, blueprint) -> model, called by kBuild): only the allocator's +8 (alloc) and +0x10
// (free); the model's allocation returns to kModelSite (call [r9+8]), all its other blocks are let go before it ends.
constexpr std::uintptr_t kModelMaker = 0x529AC0;
constexpr std::uint8_t kModelMakerBytes[] = {0x40, 0x55, 0x57, 0x41, 0x54, 0x48, 0x8D, 0xAC, 0x24, 0x10,
                                             0xFD, 0xFF, 0xFF, 0x48, 0x81, 0xEC, 0xF0, 0x03, 0x00, 0x00};
constexpr std::uintptr_t kModelSite = 0x52AF0B;
constexpr std::uint8_t kModelCallBytes[] = {0x41, 0xFF, 0x51, 0x08, 0x45, 0x33, 0xC9};  // at kModelSite - 4
constexpr std::size_t kWorkBytes = 0x400000;  // our work buffers for one model (0x22A000 seen)
// The other players' ship models themselves (about 0x96000 each): ours too, so the Gummi heap keeps their room for
// the flight (with five models in it the heap runs out in flight and the game crashes, exe+0x14228E). The heap takes one
// again when ours is full.
// One slot per ship: a ship keeps its slot while its record is built (a Continue keeps the records and builds again:
// a ship not built again, its player gone, still draws its model), and its old model is let go before the slot takes a
// new one.
constexpr std::size_t kModelSlotBytes = 0xB0000;  // one model (0x95F90 seen) with room to spare
constexpr unsigned kModelSlots = 7;              // five other main ships, or one other player's three ships
constexpr std::size_t kModelPoolBytes = kModelSlotBytes * kModelSlots;
constexpr std::uintptr_t kGummiHeap = 0x9A8780;  // *: the Gummi heap: +0x48 its end, +0x60 its first block
constexpr std::size_t kHeapEnd = 0x48, kHeapFirst = 0x60, kBlockSize = 0x10;  // a block: +0 the next, +0x10 its size
constexpr std::uint64_t kBlockHead = 0x30;       // a block's head and tail besides what was asked
constexpr std::uintptr_t kFileSize = 0x3F95F0;   // (name): a file's size in the game's archive
constexpr std::uint8_t kFileSizeBytes[] = {0x40, 0x53, 0x48, 0x81, 0xEC, 0x30, 0x01, 0x00, 0x00};
constexpr std::uintptr_t kSpriteName = 0x5B5060;  // "gumibattle/sprite/%s/sprite.bar" (exe+0x1F3340 loads it)
constexpr std::uintptr_t kRegion = 0x8EC5D0;      // *: the region's folder name ("us")
constexpr std::uintptr_t kEffectName = 0x7299A8;  // *: "60gb_effect.bar" (exe+0x1F00B0 loads it)
constexpr std::uint64_t kModelMost = 0xA0000;     // the most an other player's model took (0x95F90 seen)
constexpr std::uint64_t kMissionFile = 0x60000;   // the mission's own file, loaded with them (0x52840 seen)
// What the flight itself takes from the heap after the mission loads (shots, effects, enemies: about 900 small
// blocks). A game that starts flying with about 750 KB free runs out within seconds and crashes (exe+0x14228E, an
// allocation of 0); about 1.1 MB is needed. A ship is built only while this much stays free too (in all, not in one
// piece); one that doesn't fit is left out (its HP still shows).
constexpr std::uint64_t kFlightReserve = 0x1C0000;  // 1.75 MB
constexpr std::size_t kFriendSize = 0x5A0;
constexpr std::uintptr_t kTeenyRecord2 = 0xAEF4D8;  // teeny ship 2's record (the main ship's 0xAEF488, 1's 0xAEF4B0)
constexpr std::size_t kRecordSize = 0x28;
constexpr std::uintptr_t kPicked = 0x9A8824;     // u8[3]: the hangar picked a main ship, teeny ship 1, teeny ship 2
constexpr std::uintptr_t kBlueprint = 0x9A8880;  // the main ship's blueprint (the hangar's copy)
constexpr std::uintptr_t kTeenyBlueprint = 0x9A9080;  // teeny ship n's at + 0x400 * (n - 1)
constexpr std::size_t kBlueprintMax = 0x800, kTeenyBlueprintMax = 0x400;
constexpr unsigned kShips = 3;                    // a player's main ship and teeny ships 1, 2
constexpr std::uint32_t kMagic = 0x6632484B;      // "KH2f"
constexpr std::uint32_t kShipMagic = 0x6232484B;  // "KH2b"
constexpr std::size_t kPart = 1024;               // blueprint bytes per "KH2b" (the link takes up to 1500)
constexpr ULONGLONG kFreshMs = 500;
constexpr ULONGLONG kShipFreshMs = 10000;  // a blueprint heard this recently is built into our mission
constexpr ULONGLONG kShipEveryMs = 1000, kShipEveryMissionMs = 2000;
constexpr ULONGLONG kLossWaitMs = 3000;  // their loss waits this long for our ship to be in a state that can blow up
constexpr float kAway = 100000.0f;  // a ship out of sight: this far above the rail
constexpr unsigned kMaxPlayers = kPartyPlayerCount;  // a party of 3 to 6 (two players: one other)
constexpr std::uintptr_t kGummiState = 0xAD9474;    // u32: the Gummi mode's state (exe+0x1E1BA0)
constexpr std::uintptr_t kPlane = 0xAEA1A0 + 0x80;  // float x, y, z: the flight's plane offset
constexpr float kPlaneBound[2] = {178.0f, 138.0f};  // inside the game's own (x +-180, y +-140)
constexpr std::uint8_t kOver = 6;     // our "KH2f" state once the mission is cleared (its end screens)
constexpr std::uint8_t kLost = 7;     // ... once it is lost (its end screens)
constexpr unsigned kFormFrames = 30;  // our ship eases to its place in the formation over these frames
constexpr std::uintptr_t kScore = 0x72B130;      // u32: the mission's score (last digit: the hits our ship took)
constexpr std::uint32_t kScoreMax = 99999990;    // the game keeps it under this plus the last digit (exe+0x207A50)

#pragma pack(push, 1)
struct Fly {
    std::uint32_t magic;
    std::uint32_t seq;
    float pos[3], headA[3], headB[3];  // gb::PLAYER +8, +0x28, +0x38 (local)
    std::uint32_t route;
    std::uint8_t level, ex, state;
    std::uint8_t fire;  // our main ship fired its guns in this frame (bit 0) and in each of the 7 before (bits 1-7)
    std::uint32_t points;  // the points our own game gave in this mission (tens; the score less the others' and the hits)
    float teeny[2][9];     // teeny ships 1, 2: local place, heading A, heading B (gb::FRIEND +8, +0x28, +0x38)
    std::uint8_t teenyOn;  // bit n: teeny ship n + 1 flies
    std::uint8_t lockSeq;  // counts our lock-on's releases that fired
    std::uint8_t lock[kLockKinds];  // the last one's targets by kind (0-2)
    std::int32_t hp, hpMax;  // our ship's HP and max HP (gb::PLAYER +0x578, +0x57C): the others' small gauge of it
    std::uint8_t icon;       // our HP HUD's ship icon (its sequence 1-8; 0 none): shown in that gauge
    std::uint8_t body;       // our HP HUD's center (GummiHudLook): shown in that gauge
    std::uint8_t marks;      // our HP HUD's lock-on marks, and each one's look
    std::uint64_t markBits;
};
struct ShipPart {
    std::uint32_t magic;
    std::uint32_t hash;    // of the whole blueprint (FNV-1a)
    std::uint16_t size;    // the whole blueprint's
    std::uint16_t offset;  // this part's place in it
    std::uint32_t route;   // the sender's mission
    std::uint8_t level, ex;
    std::uint8_t ship;     // 0 the main ship, 1 / 2 a teeny ship
    std::uint8_t pad;
    std::uint16_t length;  // this part's bytes
    std::uint8_t data[kPart];
};
#pragma pack(pop)
static_assert(sizeof(Fly) == 152, "KH2f packet");
static_assert(offsetof(ShipPart, data) == 22, "KH2b head");

using PFN_Matrix = void(__fastcall*)(void* table, void* obj);
using PFN_Step = void(__fastcall*)(void* task);
using PFN_Build = void(__fastcall*)(void* record, void* blueprint, void* task);
using PFN_Void = void(__fastcall*)();
using PFN_Draw = void(__fastcall*)(void* ship, void* entry);
using PFN_One = void(__fastcall*)(void* p);
using PFN_Two = void(__fastcall*)(void* a, void* b);
using PFN_Alloc = void*(__fastcall*)(std::size_t size);
using PFN_FriendNew = void*(__fastcall*)(void* obj, const float* place, const float* turn, int n);
using PFN_Find = void*(__fastcall*)(void* record);
using PFN_ShotStart = void(__fastcall*)(void* shot, void* from, std::uint64_t kind, void* place, void* way, void* attack);
using PFN_Test = std::uint64_t(__fastcall*)(void* p);
using PFN_Hit = std::uint64_t(__fastcall*)(void* enemy, void* attack);
using PFN_BlastNew = void*(__fastcall*)(std::uint64_t kind, void* place, void* turn, void* attack);
using PFN_Dies = void(__fastcall*)(void* enemy, std::uint64_t points);

bool g_on = false, g_lockOn = false, g_creditOn = false;
PFN_Matrix g_realMatrix = nullptr, g_realGone = nullptr;
PFN_Step g_realStep = nullptr;
PFN_Void g_realMakeShips = nullptr, g_realRecordsClear = nullptr;
PFN_Draw g_realDraw = nullptr;
PFN_One g_realGunPart = nullptr, g_realFire = nullptr;
PFN_Build g_build = nullptr;
PFN_One g_recordFree = nullptr;
PFN_Alloc g_alloc = nullptr;
PFN_FriendNew g_friendNew = nullptr;
PFN_Two g_realLockFire = nullptr, g_lockFireMore = nullptr;
PFN_One g_lockOne = nullptr, g_lockEntryStep = nullptr;
PFN_Find g_lockLeft = nullptr;
PFN_One g_realGunStep = nullptr;
PFN_ShotStart g_realShotStart = nullptr, g_realShotStartB = nullptr;
PFN_Test g_realShotStep = nullptr, g_realShotStepB = nullptr, g_realBlastStep = nullptr, g_realMedalStep = nullptr;
PFN_Two g_realRamStep = nullptr;
PFN_BlastNew g_realBlastNew = nullptr;
PFN_Hit g_realEnemyHit = nullptr;
PFN_Dies g_realEnemyDies = nullptr;
PFN_One g_realEnemyDiesB = nullptr;
PFN_Two g_realKillPoints = nullptr, g_realHitPoints = nullptr, g_realPartPoints = nullptr;

// A blueprint: the one coming in (its parts so far) or the last whole one, with the mission picked.
struct Blueprint {
    std::uint8_t data[kBlueprintMax];
    std::uint32_t hash;
    std::uint16_t size;
    unsigned parts;
    std::uint32_t route;
    std::uint8_t level, ex;
    ULONGLONG at;
};

enum class Show { Away, Beside, There };

// One of another player's ships in our mission: its blueprint, our record of it (the game's layout) and the blueprint
// that record keeps (it stays put until the game clears its records), the gb::FRIEND that shows it (0: none), where it
// goes this frame.
struct Ship {
    Blueprint coming, bp;
    std::uint8_t record[kRecordSize];
    alignas(16) std::uint8_t flying[kBlueprintMax];
    bool built;
    std::uintptr_t obj;
    float pos[3], headA[3], headB[3];
    bool placed;
};

// Another player (by player id): what they send, and their ships in our mission.
struct Other {
    Fly fly;  // their last "KH2f"
    ULONGLONG flyAt;
    std::uint32_t flyCount;
    std::uint32_t firedSeq;  // the last "KH2f" whose fire bits were acted on
    Ship ships[kShips];
    Show show;
    unsigned fires;  // their guns fired for their frames in this mission (for the log)
    // Their lock-on that fired (copied in our next frame), its targets by kind; their lock-ons copied (for the log).
    bool lockWaits;
    std::uint8_t lock[kLockKinds];
    unsigned locks, lockTargets;
    ULONGLONG lostAt;  // their mission was lost then (0: not), while ours is still flying
};
Other g_others[kMaxPlayers];
std::uint8_t g_mine[kShips][kBlueprintMax];  // ours, read for sending
ULONGLONG g_shipSentAt = 0;
std::uint32_t g_shipSentHash[kShips] = {};
bool g_inMission = false;
Fly g_mineLast{};  // our last "KH2f" in this mission (which mission it is, for the HP HUD)
std::uint32_t g_seq = 0;
std::uint8_t g_fireBits = 0;
volatile bool g_fired = false;  // our main ship fired its guns since the last frame
unsigned g_fireFrames = 0;      // frames our main ship fired on in this mission (for the log)
std::uint8_t g_lockSeq = 0, g_lockSent[kLockKinds] = {};  // our lock-on's releases that fired, the last one's targets
unsigned g_lockFires = 0;  // our lock-on's releases that fired in this mission (for the log)
// Their lock-on's marks in our record: entries g_lockBase (the game's in use) up to g_lockTop.
std::uintptr_t g_lockRecord = 0;
int g_lockBase = 0, g_lockTop = 0;
bool g_formPending = false;     // the ships were made: ours takes its place in the formation once the flight starts
float g_formLeft[2] = {};       // the rest of our ship's way there (x, y)
unsigned g_formFrames = 0;
// The score: ours (what our own game gave: the score as the game left it, less what we added) and what we wrote last.
bool g_scoreOn = false;
ULONGLONG g_scoreSince = 0;  // others' points count once heard since then (this stay in the mission)
std::uint32_t g_ownScore = 0, g_scoreWritten = 0;
// Notes from the hooks, logged by the next frame (some hooks run on a task's small stack): bit = player id * 4 + ship.
volatile unsigned g_builtNote = 0, g_madeNote = 0, g_failNote = 0, g_makeFailNote = 0, g_shortNote = 0, g_roomNote = 0;
volatile unsigned g_workSpill = 0;  // work buffers that didn't fit ours (taken from the heap)
std::uint64_t g_spriteNeed = 0, g_effectNeed = 0;  // the heap blocks of the mission's later files (0: not known yet)
bool g_sizesOn = false;       // the game's file size function is the one we know
bool g_makingOthers = false;  // HookStep builds an other player's record: its model maker gets Substitute

// The model maker's allocator for the other players' ships: work buffers from g_work (one model at a time; the maker
// lets them all go before it ends), the model itself from the real allocator.
using PFN_Maker = void*(__fastcall*)(void* allocator, void* blueprint);
PFN_Maker g_realMaker = nullptr;
struct Substitute {
    void** table;
    std::uintptr_t real;
};
void* g_standInTable[6] = {};
Substitute g_standIn = {g_standInTable, 0};
std::uint8_t* g_work = nullptr;
std::uint8_t* g_modelPool = nullptr;
const void* g_slotShip[kModelSlots] = {};  // the Ship whose model a slot holds (none: free)
int g_curSlot = -1;                         // the slot the model being made goes to (HookStep, around the build)
volatile unsigned g_modelsOurs = 0, g_modelsHeap = 0;  // models made this mission in our pool / the Gummi heap
bool InModelPool(std::uintptr_t p) {
    const std::uintptr_t pool = reinterpret_cast<std::uintptr_t>(g_modelPool);
    return g_modelPool && p >= pool && p < pool + kModelPoolBytes;
}
std::size_t g_workUsed = 0;

// Pointers marked with another player (their shots; the enemies their shots hit last): open addressing, keys stay once in
// (a key's mark is cleared instead), swept when it is full. Whose: 0 nobody else's, else the player's number + 1.
using Whose = std::uint8_t;
template <unsigned N>
struct Marks {
    std::uintptr_t key[N];
    Whose whose[N];
    unsigned used;
    static unsigned Slot(std::uintptr_t p) {
        return static_cast<unsigned>(((p >> 3) * 0x9E3779B97F4A7C15ull) >> 40) & (N - 1);
    }
    void Clear() {
        std::memset(key, 0, sizeof(key));
        used = 0;
    }
    void Sweep() {  // full: only the marked ones stay (none when they alone fill half of it)
        static std::uintptr_t keep[N];
        static Whose keepWhose[N];
        unsigned n = 0;
        for (unsigned i = 0; i < N; ++i)
            if (key[i] && whose[i]) {
                keep[n] = key[i];
                keepWhose[n++] = whose[i];
            }
        Clear();
        if (n * 2 < N)
            while (n) --n, Set(keep[n], keepWhose[n]);
    }
    void Set(std::uintptr_t p, Whose mark) {
        if (!p) return;
        unsigned i = Slot(p);
        for (unsigned n = 0; n < N; ++n, i = (i + 1) & (N - 1)) {
            if (key[i] == p) {
                whose[i] = mark;
                return;
            }
            if (!key[i]) break;
        }
        if (!mark) return;  // not in: not marked
        if (used * 4 >= N * 3) Sweep();
        for (i = Slot(p); key[i]; i = (i + 1) & (N - 1)) {
        }
        key[i] = p;
        whose[i] = mark;
        ++used;
    }
    Whose Get(std::uintptr_t p) const {
        unsigned i = Slot(p);
        for (unsigned n = 0; n < N && key[i]; ++n, i = (i + 1) & (N - 1))
            if (key[i] == p) return whose[i];
        return 0;
    }
};
Marks<4096> g_shotMarks;   // shots made by our extra ships' guns
Marks<512> g_bladeMarks;   // the swords and other weapons made with an extra ship: they stay as long as it does
Marks<256> g_blastMarks;   // blasts of such shots
Whose g_theirBuild = 0;     // an extra ship is being made
Marks<512> g_enemyMarks;   // enemies whose last hit was by such a shot
// The game thread's state inside the hooks: a gun of our extra ships steps; such a shot steps; an enemy dies (which one)
// whose points are another game's.
Whose g_theirGun = 0, g_theirShot = 0;
bool g_theirKill = false;
void* g_dying = nullptr;
unsigned g_theirShots = 0, g_pointsLeftOut = 0;  // in this mission (for the log)

template <typename T>
T Read(std::uintptr_t address) {
    return *reinterpret_cast<const volatile T*>(address);
}

std::uint32_t Hash(const std::uint8_t* p, std::size_t n) {
    std::uint32_t h = 2166136261u;
    for (std::size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 16777619u;
    return h;
}

bool IsOver(std::uint8_t state) {
    return state == kOver || state == kLost;
}

// A blueprint's size (as exe+0x52D8A0 copies it), 0 if it doesn't look like one: the head, the two block counts (+8,
// +0xA) rounded up to 4, four bytes per block and per part (+0xC, 0-12).
std::size_t BlueprintSize(const std::uint8_t* b) {
    const int a = *reinterpret_cast<const std::int16_t*>(b + 8), c = *reinterpret_cast<const std::int16_t*>(b + 10);
    const int parts = static_cast<std::int8_t>(b[0xC]);
    if (a < 0 || c < 0 || a + c <= 0 || parts < 0 || parts > 12) return 0;
    const std::size_t n = static_cast<std::size_t>((a + c + 3) & ~3) + static_cast<std::size_t>(parts + a + c) * 4 + 0xE4;
    return n <= kBlueprintMax ? n : 0;
}

bool HasShip(const Other& o) {
    for (const Ship& s : o.ships)
        if (s.obj) return true;
    return false;
}

// Our extra ship that is this gb::FRIEND (and whose it is), or null.
Ship* ByObj(std::uintptr_t obj, Other** owner = nullptr) {
    if (!obj) return nullptr;
    for (Other& o : g_others)
        for (Ship& s : o.ships)
            if (s.obj == obj) {
                if (owner) *owner = &o;
                return &s;
            }
    return nullptr;
}

Ship* ByShip(std::uintptr_t ship) {
    return ship ? ByObj(ship - kShip) : nullptr;
}

Whose WhoseIs(const Other* o) { return o ? static_cast<Whose>(o - g_others + 1) : 0; }
Whose WhoseObj(std::uintptr_t obj) {
    Other* o = nullptr;
    return ByObj(obj, &o) ? WhoseIs(o) : 0;
}

// For one call of the game's code, our record stands in teeny ship 2's place (the ship number our gb::FRIEND has).
void RecordIn(Ship& s, std::uint8_t* saved) {
    auto* slot = reinterpret_cast<std::uint8_t*>(GameBase() + kTeenyRecord2);
    std::memcpy(saved, slot, kRecordSize);
    std::memcpy(slot, s.record, kRecordSize);
}

void RecordOut(Ship& s, const std::uint8_t* saved) {
    auto* slot = reinterpret_cast<std::uint8_t*>(GameBase() + kTeenyRecord2);
    std::memcpy(s.record, slot, kRecordSize);
    std::memcpy(slot, saved, kRecordSize);
}

void __fastcall HookMatrix(void* table, void* obj) {
    Other* o = nullptr;
    Ship* s = ByObj(reinterpret_cast<std::uintptr_t>(obj), &o);
    if (s) {
        const std::uintptr_t ob = reinterpret_cast<std::uintptr_t>(obj);
        __try {
            std::memcpy(reinterpret_cast<void*>(ob + kPos), s->pos, sizeof(s->pos));
            if (o->show != Show::Away) {  // out of sight it keeps its own heading
                std::memcpy(reinterpret_cast<void*>(ob + kHeadA), s->headA, sizeof(s->headA));
                std::memcpy(reinterpret_cast<void*>(ob + kHeadB), s->headB, sizeof(s->headB));
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    g_realMatrix(table, obj);
}

using PFN_Method = std::uintptr_t(__fastcall*)(std::uintptr_t self, std::uintptr_t a, std::uintptr_t b,
                                               std::uintptr_t c);
PFN_Method RealMethod(const Substitute* self, unsigned k) {
    return reinterpret_cast<PFN_Method>(Read<std::uintptr_t>(Read<std::uintptr_t>(self->real) + 8 * k));
}
template <unsigned K>
std::uintptr_t __fastcall SubstituteForward(Substitute* self, std::uintptr_t a, std::uintptr_t b, std::uintptr_t c) {
    return RealMethod(self, K)(self->real, a, b, c);
}
std::uintptr_t __fastcall SubstituteAlloc(Substitute* self, std::uint64_t size, std::uint64_t flags) {
    const bool model = reinterpret_cast<std::uintptr_t>(_ReturnAddress()) == GameBase() + kModelSite;
    const std::uint64_t need = (size + 0xF) & ~0xFull;
    if (!model && size && g_workUsed + need <= kWorkBytes) {
        const std::uintptr_t at = reinterpret_cast<std::uintptr_t>(g_work) + g_workUsed;
        g_workUsed += static_cast<std::size_t>(need);
        return at;
    }
    if (!model) ++g_workSpill;
    if (model && g_modelPool && size) {
        if (g_curSlot >= 0 && need <= kModelSlotBytes) {  // a slot starts 0x40 aligned, as the heap's blocks
            const std::uintptr_t at = reinterpret_cast<std::uintptr_t>(g_modelPool) + g_curSlot * kModelSlotBytes;
            g_curSlot = -1;  // one model a slot: another one of this build goes to the heap
            ++g_modelsOurs;
            return at;
        }
        ++g_modelsHeap;
    }
    return RealMethod(self, 1)(self->real, size, flags, 0);
}
std::uintptr_t __fastcall SubstituteFree(Substitute* self, std::uintptr_t block, std::uintptr_t, std::uintptr_t) {
    const std::uintptr_t work = reinterpret_cast<std::uintptr_t>(g_work);
    if (block >= work && block < work + kWorkBytes) return 0;
    if (InModelPool(block)) return 0;  // never the Gummi heap's free for one of our models
    return RealMethod(self, 2)(self->real, block, 0, 0);
}
void* __fastcall HookMaker(void* allocator, void* blueprint) {
    if (!g_makingOthers || !g_work || !allocator) return g_realMaker(allocator, blueprint);
    g_standIn.real = reinterpret_cast<std::uintptr_t>(allocator);
    g_workUsed = 0;
    return g_realMaker(&g_standIn, blueprint);
}

// Whether one more model and then the mission's later files still fit the Gummi heap (a task: no logging here). Each
// goes where the allocator puts it: after the last block made when it fits there (the heap's free end, as the models
// go one after another), else in the first room that fits.
// A slot for `ship`'s model: the one it holds, else one no built ship holds; -1 when none (the model goes to the heap).
int SlotFor(const Ship& ship) {
    if (!g_modelPool) return -1;
    for (unsigned k = 0; k < kModelSlots; ++k)
        if (g_slotShip[k] == &ship) return static_cast<int>(k);
    for (unsigned k = 0; k < kModelSlots; ++k)
        if (!g_slotShip[k] || !static_cast<const Ship*>(g_slotShip[k])->built) return static_cast<int>(k);
    return -1;
}

bool RoomForOneMore(const Ship& ship) {
    const bool modelOurs = SlotFor(ship) >= 0;
    std::uint64_t room[96];
    unsigned n = 0, last = 0;
    __try {
        const std::uintptr_t heap = Read<std::uintptr_t>(GameBase() + kGummiHeap);
        if (!heap) return true;
        const std::uintptr_t end = Read<std::uintptr_t>(heap + kHeapEnd);
        std::uintptr_t block = heap + kHeapFirst;
        for (int k = 0; block != end && k < 1000000; ++k) {
            const std::uintptr_t next = Read<std::uintptr_t>(block);
            if (next <= block || next > end) break;
            const std::uint64_t free = next - block - Read<std::uint32_t>(block + kBlockSize);
            if (free >= 0x10000 && n < 96) {
                if (next == end) last = n;
                room[n++] = free;
            }
            block = next;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true;
    }
    auto place = [&](std::uint64_t need) {
        if (n && room[last] >= need) {
            room[last] -= need;
            return true;
        }
        for (unsigned i = 0; i < n; ++i)
            if (room[i] >= need) {
                room[i] -= need;
                return true;
            }
        return false;
    };
    if ((!modelOurs && !place(kModelMost + kBlockHead)) || !place(kMissionFile + kBlockHead) || !place(g_effectNeed) ||
        !place(g_spriteNeed))
        return false;
    std::uint64_t left = 0;  // the flight's blocks are small: any room counts (gaps of 64 KB and more)
    for (unsigned i = 0; i < n; ++i) left += room[i];
    return left >= kFlightReserve;
}

// A file's block in the Gummi heap (exe+0x1F00B0, exe+0x1F3340: its size rounded up to 0x800, 0x40 for its alignment,
// the block's head), asked from the game's archive on the game thread (not on a task's stack); 0 if not known.
std::uint64_t FileBlock(const char* name) {
    const long long size = reinterpret_cast<long long(__fastcall*)(const char*)>(GameBase() + kFileSize)(name);
    return size > 0 ? ((static_cast<std::uint64_t>(size) + 0x7FF) & ~0x7FFull) + 0x40 + kBlockHead : 0;
}

void LearnLaterFiles() {
    static ULONGLONG nextTry = 0;
    const ULONGLONG now = GetTickCount64();
    if ((g_spriteNeed && g_effectNeed) || now < nextTry) return;
    nextTry = now + 5000;
    __try {
        const char* region = Read<const char*>(GameBase() + kRegion);
        const char* effect = Read<const char*>(GameBase() + kEffectName);
        if (!region || !*region || !effect) return;
        char sprite[96];
        if (std::snprintf(sprite, sizeof(sprite), reinterpret_cast<const char*>(GameBase() + kSpriteName), region) <= 0)
            return;
        g_spriteNeed = FileBlock(sprite);
        g_effectNeed = FileBlock(effect);
        if (g_spriteNeed && g_effectNeed)
            LogLine("gummi fly: a mission's later files take %llu (%s) and %llu (%s) bytes of the Gummi heap",
                static_cast<unsigned long long>(g_effectNeed), effect, static_cast<unsigned long long>(g_spriteNeed),
                sprite);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void FreeRecordWithOurModel(std::uintptr_t record);

// The mission load's ship records (a task coroutine on its own small stack: no logging here). Each other player's
// blueprint that came for this mission is built into our record for it: their main ship, and their teeny ships when
// one other player flies it (each ship's parts load their files into the game's file cache; with eight ships in the
// mission, three players' each, the mission's own files no longer fit and the game crashes loading them).
void __fastcall HookStep(void* task) {
    g_realStep(task);
    if (!g_on) return;
    const std::uintptr_t base = GameBase();
    std::uint32_t route = 0, level = 0;
    std::uint8_t ex = 0;
    __try {
        route = Read<std::uint32_t>(base + kRoute);
        level = Read<std::uint32_t>(base + kLevel);
        ex = Read<std::uint8_t>(base + kEx) != 0 ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    const ULONGLONG now = GetTickCount64();
    auto fresh = [&](const Blueprint& b) {
        return b.size && now - b.at < kShipFreshMs && b.route == route && b.level == level && b.ex == ex;
    };
    unsigned players = 0;
    for (const Other& o : g_others)
        if (fresh(o.ships[0].bp)) ++players;
    for (unsigned id = 0; id < kMaxPlayers; ++id) {
        for (unsigned n = 0; n < kShips; ++n) {
            Ship& s = g_others[id].ships[n];
            if (!fresh(s.bp)) continue;
            const Blueprint& b = s.bp;
            // Still built (a Continue keeps the records): its model in our pool is let go before its slot is used again;
            // one in the heap is left to the heap's end, as before (never freed twice).
            if (s.built) {
                __try {
                    if (InModelPool(Read<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(s.record) + 0x10)))
                        FreeRecordWithOurModel(reinterpret_cast<std::uintptr_t>(s.record));
                } __except (EXCEPTION_EXECUTE_HANDLER) {
                }
            }
            s.built = false;
            std::memset(s.record, 0, sizeof(s.record));
            if (n && players > 1) {
                g_shortNote |= 1u << (id * 4 + n);
                continue;
            }
            if (g_spriteNeed && g_effectNeed && !RoomForOneMore(s)) {
                g_roomNote |= 1u << (id * 4 + n);
                continue;
            }
            std::memcpy(s.flying, b.data, b.size);
            const int slot = SlotFor(s);
            __try {
                g_makingOthers = true;
                g_curSlot = slot;
                g_build(s.record, s.flying, task);
                g_curSlot = -1;
                g_makingOthers = false;
                s.built = *reinterpret_cast<const std::uintptr_t*>(s.record + 8) ==
                          reinterpret_cast<std::uintptr_t>(s.flying);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                g_curSlot = -1;
                g_makingOthers = false;
                s.built = false;
            }
            if (slot >= 0)
                g_slotShip[slot] =
                    s.built && InModelPool(Read<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(s.record) + 0x10)) ? &s : nullptr;
            if (s.built) g_builtNote |= 1u << (id * 4 + n);
            else g_failNote |= 1u << (id * 4 + n);
        }
    }
}

// One more gb::FRIEND, from our record: as the game makes a teeny ship 2, with our record in its place. Its guns' owner
// is read from the player's teeny ship 2 while its parts are made, its stats would add to the player's: both put back.
std::uintptr_t MakeShip(const Other& o, Ship& s, std::uintptr_t player) {
    void* obj = g_alloc(kFriendSize);
    if (!obj) return 0;
    alignas(16) const float place[4] = {0.0f, 0.0f, 0.0f, 1.0f};  // as exe+0x1FCF00 makes its ships
    alignas(16) const float turn[4] = {};
    std::uint8_t saved[kRecordSize], stats[kStatsSize];
    auto* teeny = reinterpret_cast<std::uintptr_t*>(player + kTeeny2);
    const std::uintptr_t ours = *teeny;
    std::memcpy(stats, reinterpret_cast<const void*>(player + kStats), kStatsSize);
    RecordIn(s, saved);
    *teeny = reinterpret_cast<std::uintptr_t>(obj);
    bool made = true;
    g_theirBuild = WhoseIs(&o);
    __try {
        g_friendNew(obj, place, turn, 1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        made = false;
    }
    g_theirBuild = 0;
    *teeny = ours;
    RecordOut(s, saved);
    std::memcpy(reinterpret_cast<void*>(player + kStats), stats, kStatsSize);
    return made ? reinterpret_cast<std::uintptr_t>(obj) : 0;
}

void __fastcall HookMakeShips() {
    GummiShareFlightStart();
    g_realMakeShips();
    if (!g_on) return;
    std::uintptr_t player = 0;
    __try {
        player = Read<std::uintptr_t>(GameBase() + kGummiPlayer);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        player = 0;
    }
    for (unsigned id = 0; id < kMaxPlayers; ++id) {
        Other& o = g_others[id];
        for (unsigned n = 0; n < kShips; ++n) {
            Ship& s = o.ships[n];
            __try {
                if (s.obj && !(Read<std::uint8_t>(s.obj + kDead) & 1)) continue;  // still in the mission: keep it
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
            s.obj = 0;
            if (!s.built || player < 0x10000) continue;
            __try {
                s.obj = MakeShip(o, s, player);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                s.obj = 0;
            }
            s.pos[0] = s.pos[2] = 0.0f;  // out of sight until the next frame places it
            s.pos[1] = kAway;
            s.placed = false;
            if (s.obj) g_madeNote |= 1u << (id * 4 + n);
            else g_makeFailNote |= 1u << (id * 4 + n);
        }
        o.show = Show::Away;
    }
    g_formPending = true;
}

void __fastcall HookDraw(void* ship, void* entry) {
    Ship* s = g_on ? ByShip(reinterpret_cast<std::uintptr_t>(ship)) : nullptr;
    if (!s) {
        g_realDraw(ship, entry);
        return;
    }
    std::uint8_t saved[kRecordSize];
    RecordIn(*s, saved);
    __try {
        g_realDraw(ship, entry);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    RecordOut(*s, saved);
}

void __fastcall HookGone(void* table, void* obj) {
    if (Ship* s = ByObj(reinterpret_cast<std::uintptr_t>(obj))) s->obj = 0;
    g_realGone(table, obj);
}

// As exe+0x205EE0 (the record's pool part freed, then its model let go), for a model in our pool: its release
// (exe+0x1A3A60 on the model + its +8, when +4 is set, as exe+0x52BE90 does) without the Gummi heap's free.
void FreeRecordWithOurModel(std::uintptr_t record) {
    const std::uintptr_t part = Read<std::uintptr_t>(record);
    if (part) {
        reinterpret_cast<void(__fastcall*)(std::uintptr_t)>(GameBase() + kPoolFree)(part);
        *reinterpret_cast<std::uintptr_t*>(record) = 0;
    }
    const std::uintptr_t model = Read<std::uintptr_t>(record + 0x10);
    if (model && Read<std::uint32_t>(model + 4))
        reinterpret_cast<void(__fastcall*)(std::uintptr_t)>(GameBase() + kModelRelease)(model + Read<std::uint32_t>(model + 8));
    *reinterpret_cast<std::uintptr_t*>(record + 0x10) = 0;
    *reinterpret_cast<std::uintptr_t*>(record + 8) = 0;
}

// Leaving the mission: our records go with the game's (its model memory is cleared right after).
void __fastcall HookRecordsClear() {
    for (Other& o : g_others) {
        for (Ship& s : o.ships) {
            if (!s.built) continue;
            s.built = false;
            __try {
                if (InModelPool(Read<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(s.record) + 0x10)))
                    FreeRecordWithOurModel(reinterpret_cast<std::uintptr_t>(s.record));
                else
                    g_recordFree(s.record);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
            std::memset(s.record, 0, sizeof(s.record));
        }
    }
    for (const void*& owner : g_slotShip) owner = nullptr;
    g_realRecordsClear();
}

// A gun part of one of our extra ships: its guns' owner is our gb::FRIEND (read as the player's teeny ship 2).
void __fastcall HookGunPart(void* part) {
    Ship* s = nullptr;
    std::uintptr_t player = 0;
    if (g_on && part) {
        __try {
            s = ByShip(Read<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(part) + kPartShip));
            if (s) player = Read<std::uintptr_t>(GameBase() + kGummiPlayer);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            s = nullptr;
        }
    }
    if (!s || player < 0x10000) {
        g_realGunPart(part);
        return;
    }
    auto* teeny = reinterpret_cast<std::uintptr_t*>(player + kTeeny2);
    const std::uintptr_t ours = *teeny;
    *teeny = s->obj;
    __try {
        g_realGunPart(part);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    *teeny = ours;
}

// Our main ship fires its guns (the player's step, while the fire button is held): sent with the next "KH2f".
void __fastcall HookFire(void* ship) {
    if (g_on) {
        __try {
            const std::uintptr_t player = Read<std::uintptr_t>(GameBase() + kGummiPlayer);
            if (player >= 0x10000 && reinterpret_cast<std::uintptr_t>(ship) == player + kMainShip) g_fired = true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    g_realFire(ship);
}

// A ship's lock-on fires. Our main ship with our record (the player's release): how many targets of each kind it fires
// at goes with the next "KH2f".
void __fastcall HookLockFire(void* ship, void* record) {
    if (g_lockOn) {
        __try {
            const std::uintptr_t player = Read<std::uintptr_t>(GameBase() + kGummiPlayer);
            if (player >= 0x10000 && reinterpret_cast<std::uintptr_t>(ship) == player + kMainShip &&
                reinterpret_cast<std::uintptr_t>(record) == player + kLock) {
                const std::uintptr_t lock = player + kLock;
                std::uint8_t kinds[kLockKinds] = {};
                const int used = Read<std::int32_t>(lock + kLockUsed);
                for (int i = 0; i < used && i < kLockRoom; ++i) {
                    const std::uintptr_t e = lock + kLockEntry + static_cast<std::size_t>(i) * kLockEntrySize;
                    const std::int32_t kind = Read<std::int32_t>(e + kEntryKind);
                    if (Read<std::int32_t>(e + kEntryState) == 1 && kind >= 0 && kind < kLockKinds && kinds[kind] < 255)
                        ++kinds[kind];
                }
                if (kinds[0] | kinds[1] | kinds[2]) {
                    std::memcpy(g_lockSent, kinds, sizeof(kinds));
                    ++g_lockSeq;
                    ++g_lockFires;
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    g_realLockFire(ship, record);
}

// One frame's step of a gun, shot or medal, in short ones on a slow PC (GummiSteps), until it is gone (al 0).
template <class Step>
std::uint64_t StepShort(Step step, void* thing) {
    const GummiSteps steps;
    std::uint64_t r = step(thing);
    for (unsigned i = 1; i < steps.count && (r & 0xFF); ++i) r = step(thing);
    return r;
}

// Whose points. A gun of one of our extra ships steps (it makes its shots in its step).
void __fastcall HookGunStep(void* gun) {
    Whose theirs = 0;
    if (g_creditOn && gun) {
        __try {
            theirs = WhoseObj(Read<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(gun) + kGunOwner));
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    const Whose was = g_theirGun;
    g_theirGun = theirs;
    StepShort([](void* g) { g_realGunStep(g); return std::uint64_t{1}; }, gun);
    g_theirGun = was;
}

// A shot starts: theirs when one of their guns makes it (a used shot is started again for each new one), or when it is made
// with their ship (a sword).
void MarkShot(void* shot) {
    if (!g_creditOn) return;
    g_shotMarks.Set(reinterpret_cast<std::uintptr_t>(shot), g_theirGun);
    g_bladeMarks.Set(reinterpret_cast<std::uintptr_t>(shot), g_theirBuild);
    if (g_theirGun || g_theirBuild) ++g_theirShots;
}

Whose TheirShot(void* shot) {
    if (!g_creditOn) return 0;
    const Whose whose = g_shotMarks.Get(reinterpret_cast<std::uintptr_t>(shot));
    return whose ? whose : g_bladeMarks.Get(reinterpret_cast<std::uintptr_t>(shot));
}

void __fastcall HookShotStart(void* shot, void* from, std::uint64_t kind, void* place, void* way, void* attack) {
    g_realShotStart(shot, from, kind, place, way, attack);
    MarkShot(shot);
}

void __fastcall HookShotStartB(void* shot, void* from, std::uint64_t kind, void* place, void* way, void* attack) {
    g_realShotStartB(shot, from, kind, place, way, attack);
    MarkShot(shot);
}

// A shot steps (it hits what it meets in its step).
std::uint64_t __fastcall HookShotStep(void* shot) {
    const Whose was = g_theirShot;
    g_theirShot = TheirShot(shot);
    const std::uint64_t r = StepShort(g_realShotStep, shot);
    g_theirShot = was;
    return r;
}

std::uint64_t __fastcall HookShotStepB(void* shot) {
    const Whose was = g_theirShot;
    g_theirShot = TheirShot(shot);
    const std::uint64_t r = StepShort(g_realShotStepB, shot);
    g_theirShot = was;
    return r;
}

// A medal steps: near the ship it flies to it.
std::uint64_t __fastcall HookMedalStep(void* medal) { return StepShort(g_realMedalStep, medal); }

// A ramming part of a ship steps (it hits what it touches).
void __fastcall HookRamStep(void* table, void* part) {
    const Whose was = g_theirShot;
    __try {
        const std::uintptr_t ship = g_creditOn && part ? Read<std::uintptr_t>(reinterpret_cast<std::uintptr_t>(part) + kPartShip) : 0;
        g_theirShot = ship ? WhoseObj(ship - kShip) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_theirShot = 0;
    }
    g_realRamStep(table, part);
    g_theirShot = was;
}

// A bomb's blast: theirs when their lock-on fires it. It hits in its own step, for a while.
void* __fastcall HookBlastNew(std::uint64_t kind, void* place, void* turn, void* attack) {
    void* blast = g_realBlastNew(kind, place, turn, attack);
    if (g_creditOn) g_blastMarks.Set(reinterpret_cast<std::uintptr_t>(blast), g_theirShot ? g_theirShot : g_theirGun);
    return blast;
}

std::uint64_t __fastcall HookBlastStep(void* blast) {
    const Whose was = g_theirShot;
    g_theirShot = g_creditOn ? g_blastMarks.Get(reinterpret_cast<std::uintptr_t>(blast)) : 0;
    const std::uint64_t r = g_realBlastStep(blast);
    g_theirShot = was;
    if (!(r & 0xFF)) g_blastMarks.Set(reinterpret_cast<std::uintptr_t>(blast), 0);  // it is deleted now
    return r;
}

// An enemy is hit, by their shot or not.
std::uint64_t __fastcall HookEnemyHit(void* enemy, void* attack) {
    if (GummiShareOn()) return GummiShareHit(enemy, attack, g_theirShot, g_realEnemyHit);
    if (g_creditOn) g_enemyMarks.Set(reinterpret_cast<std::uintptr_t>(enemy), g_theirShot);
    return g_realEnemyHit(enemy, attack);
}

// Whether an enemy's points are given in another game.
bool TheirKill(void* enemy) {
    if (!g_creditOn || GummiShareOn()) return false;
    return g_enemyMarks.Get(reinterpret_cast<std::uintptr_t>(enemy)) != 0;
}

void __fastcall HookEnemyDies(void* enemy, std::uint64_t points) {
    const bool was = g_theirKill;
    void* const wasDying = g_dying;
    g_theirKill = TheirKill(enemy);
    g_dying = enemy;
    g_realEnemyDies(enemy, points);
    g_theirKill = was;
    g_dying = wasDying;
}

void __fastcall HookEnemyDiesB(void* enemy) {
    const bool was = g_theirKill;
    void* const wasDying = g_dying;
    g_theirKill = TheirKill(enemy);
    g_dying = enemy;
    g_realEnemyDiesB(enemy);
    g_theirKill = was;
    g_dying = wasDying;
}

// Points for a hit or a kill: left out when their own game gives them.
bool TheirPoints() {
    if (!g_creditOn || !(g_theirShot || g_theirKill)) return false;
    ++g_pointsLeftOut;
    return true;
}

void __fastcall HookKillPoints(void* a, void* b) {
    if (!GummiShareOn()) {
        if (!TheirPoints()) g_realKillPoints(a, b);
        return;
    }
    const std::uint32_t before = Read<std::uint32_t>(GameBase() + kScore);
    g_realKillPoints(a, b);
    GummiSharePaid(reinterpret_cast<std::uintptr_t>(g_dying), Read<std::uint32_t>(GameBase() + kScore) - before);
}

void __fastcall HookHitPoints(void* a, void* b) {
    if (!TheirPoints()) g_realHitPoints(a, b);
}

void __fastcall HookPartPoints(void* a, void* b) {
    if (!TheirPoints()) g_realPartPoints(a, b);
}

void SendShip(ULONGLONG now) {
    g_shipSentAt = now;
    for (unsigned n = 0; n < kShips; ++n) {
        ShipPart p {};
        std::uint8_t* mine = g_mine[n];
        __try {
            const std::uintptr_t base = GameBase();
            if (!Read<std::uint8_t>(base + kPicked + n)) continue;
            if (n == 0) std::memcpy(mine, reinterpret_cast<const void*>(base + kBlueprint), kBlueprintMax);
            else std::memcpy(mine, reinterpret_cast<const void*>(base + kTeenyBlueprint + kTeenyBlueprintMax * (n - 1)),
                             kTeenyBlueprintMax);
            p.route = Read<std::uint32_t>(base + kRoute);
            p.level = static_cast<std::uint8_t>(Read<std::uint32_t>(base + kLevel));
            p.ex = Read<std::uint8_t>(base + kEx) != 0 ? 1 : 0;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            continue;
        }
        const std::size_t size = BlueprintSize(mine);
        if (!size || (n && size > kTeenyBlueprintMax)) continue;
        p.magic = kShipMagic;
        p.hash = Hash(mine, size);
        p.size = static_cast<std::uint16_t>(size);
        p.ship = static_cast<std::uint8_t>(n);
        for (std::size_t at = 0; at < size; at += kPart) {
            p.offset = static_cast<std::uint16_t>(at);
            p.length = static_cast<std::uint16_t>(size - at < kPart ? size - at : kPart);
            std::memcpy(p.data, mine + at, p.length);
            NetLinkSendRaw(&p, static_cast<int>(offsetof(ShipPart, data) + p.length));
        }
        if (p.hash != g_shipSentHash[n]) {
            g_shipSentHash[n] = p.hash;
            LogLine("gummi fly: sending our %s to the other games (%u bytes; route %u, mission %u%s)",
                n == 0 ? "ship" : n == 1 ? "teeny ship 1" : "teeny ship 2", static_cast<unsigned>(size), p.route,
                p.level, p.ex ? " EX" : "");
        }
    }
}

void OnShipPart(unsigned id, const char* buf, int n) {
    if (n <= static_cast<int>(offsetof(ShipPart, data)) || n > static_cast<int>(sizeof(ShipPart))) return;
    ShipPart p;
    std::memcpy(&p, buf, n);
    if (p.ship >= kShips || p.size == 0 || p.size > (p.ship ? kTeenyBlueprintMax : kBlueprintMax) || p.length == 0 ||
        p.length > kPart || p.offset % kPart != 0 || p.offset + p.length > p.size ||
        n != static_cast<int>(offsetof(ShipPart, data) + p.length))
        return;
    Ship& ship = g_others[id].ships[p.ship];
    Blueprint& c = ship.coming;
    if (c.hash != p.hash || c.size != p.size) {
        c.hash = p.hash;
        c.size = p.size;
        c.parts = 0;
    }
    std::memcpy(c.data + p.offset, p.data, p.length);
    c.parts |= 1u << (p.offset / kPart);
    if (c.parts != (1u << ((p.size + kPart - 1) / kPart)) - 1) return;
    c.parts = 0;
    if (Hash(c.data, p.size) != p.hash || BlueprintSize(c.data) != p.size) return;
    Blueprint& s = ship.bp;
    const bool fresh = s.hash != p.hash || s.size != p.size;
    if (fresh) std::memcpy(s.data, c.data, p.size);
    s.hash = p.hash;
    s.size = p.size;
    s.route = p.route;
    s.level = p.level;
    s.ex = p.ex;
    s.at = GetTickCount64();
    if (fresh)
        LogLine("gummi fly: player %u's %s came (%u bytes, %08X; route %u, mission %u%s)", id,
            p.ship == 0 ? "ship" : p.ship == 1 ? "teeny ship 1" : "teeny ship 2", static_cast<unsigned>(p.size), p.hash,
            p.route, p.level, p.ex ? " EX" : "");
}

const char* ShipName(unsigned n) {
    return n == 0 ? "ship" : n == 1 ? "teeny ship 1" : "teeny ship 2";
}

void Notes() {
    static unsigned spillLogged = 0;
    static unsigned oursLogged = 0, heapLogged = 0;
    if (g_modelsOurs != oursLogged || g_modelsHeap != heapLogged) {
        oursLogged = g_modelsOurs;
        heapLogged = g_modelsHeap;
        LogLine("gummi fly: the other players' ship models: %u in our memory, %u in the Gummi heap (ours was full)",
            oursLogged, heapLogged);
    }
    if (g_workSpill != spillLogged) {
        spillLogged = g_workSpill;
        LogLine("gummi fly: %u work buffers of the other players' ship models didn't fit ours (taken from the Gummi heap)",
            spillLogged);
    }
    const unsigned built = g_builtNote, made = g_madeNote, fail = g_failNote, makeFail = g_makeFailNote,
                   shortOf = g_shortNote, room = g_roomNote;
    if (!(built | made | fail | makeFail | shortOf | room)) return;
    g_builtNote = g_madeNote = g_failNote = g_makeFailNote = g_shortNote = g_roomNote = 0;
    for (unsigned id = 0; id < kMaxPlayers; ++id) {
        for (unsigned n = 0; n < kShips; ++n) {
            const unsigned bit = 1u << (id * 4 + n);
            if (built & bit) LogLine("gummi fly: player %u's %s is built into this mission", id, ShipName(n));
            if (shortOf & bit)
                LogLine("gummi fly: player %u's %s is left out (with two or more other players only their main ships "
                    "come: the Gummi heap's room)", id, ShipName(n));
            if (room & bit)
                LogLine("gummi fly: player %u's %s is left out: with it the mission's later files wouldn't fit the Gummi "
                    "heap", id, ShipName(n));
            if (fail & bit) LogLine("gummi fly: player %u's %s could NOT be built into this mission", id, ShipName(n));
            if (made & bit)
                LogLine("gummi fly: player %u's %s is made (%p), besides our own ships", id, ShipName(n),
                    reinterpret_cast<void*>(g_others[id].ships[n].obj));
            if (makeFail & bit) LogLine("gummi fly: player %u's %s could NOT be made (the object pool?)", id, ShipName(n));
        }
    }
}

// Their "KH2f" came in the last 0.5 s and is for our mission.
bool SameMission(const Other& o, const Fly& mine, ULONGLONG now) {
    return o.flyAt && now - o.flyAt < kFreshMs && o.fly.route == mine.route && o.fly.level == mine.level &&
           o.fly.ex == mine.ex;
}

// A player's place in the party's formation (x, y in the rail's plane), by their rank among the players in this
// mission: ours, each other player's we made and each other player heard flying it (so a ship one game couldn't make
// doesn't change the formation in that game alone): two side by side, three as a triangle, four as a square, five as two
// in front and three behind, six as two rows of three (-y is up).
void Formation(unsigned id, const Fly& mine, ULONGLONG now, float* out) {
    static const float two[2][2] = {{-110.0f, 0.0f}, {110.0f, 0.0f}};
    static const float three[3][2] = {{0.0f, -70.0f}, {-130.0f, 40.0f}, {130.0f, 40.0f}};
    static const float four[4][2] = {{-120.0f, -60.0f}, {120.0f, -60.0f}, {-120.0f, 60.0f}, {120.0f, 60.0f}};
    static const float five[5][2] = {{-120.0f, -60.0f}, {120.0f, -60.0f}, {-150.0f, 60.0f}, {0.0f, 60.0f},
                                     {150.0f, 60.0f}};
    static const float six[6][2] = {{-150.0f, -60.0f}, {0.0f, -60.0f}, {150.0f, -60.0f}, {-150.0f, 60.0f},
                                    {0.0f, 60.0f}, {150.0f, 60.0f}};
    const unsigned me = NetLinkPlayerId();
    unsigned n = 0, rank = 0;
    for (unsigned i = 0; i < kMaxPlayers; ++i) {
        if (i != me && !HasShip(g_others[i]) && !SameMission(g_others[i], mine, now)) continue;
        if (i < id) ++rank;
        ++n;
    }
    out[0] = out[1] = 0.0f;
    if (n == 2) std::memcpy(out, two[rank < 2 ? rank : 1], sizeof(two[0]));
    if (n == 3) std::memcpy(out, three[rank < 3 ? rank : 2], sizeof(three[0]));
    if (n == 4) std::memcpy(out, four[rank < 4 ? rank : 3], sizeof(four[0]));
    if (n == 5) std::memcpy(out, five[rank < 5 ? rank : 4], sizeof(five[0]));
    if (n >= 6) std::memcpy(out, six[rank < 6 ? rank : 5], sizeof(six[0]));
}

void PutAway(Ship& s) {
    s.pos[0] = s.pos[2] = 0.0f;
    s.pos[1] = kAway;
    s.placed = false;
}

std::uintptr_t LockEntry(std::uintptr_t lock, int i) {
    return lock + kLockEntry + static_cast<std::size_t>(i) * kLockEntrySize;
}

volatile std::int32_t* LockEntryState(std::uintptr_t lock, int i) {
    return reinterpret_cast<volatile std::int32_t*>(LockEntry(lock, i) + kEntryState);
}

// Their lock-on, copied: our record locks as many of our enemies (their counts as the limits) and their ships' lock-on
// weapons fire at them, as the player's release does (exe+0x1FE6C0). For that call the record's entries in use reach
// past the game's, and the game's are set aside (a state no call here takes); the record's state and timers come back
// as they were.
void CopyLock(Other& o, std::uintptr_t player, unsigned* targets) {
    *targets = 0;
    const std::uintptr_t lock = player + kLock;
    volatile std::int32_t* state = reinterpret_cast<volatile std::int32_t*>(lock + kLockState);
    volatile std::int32_t* limit = reinterpret_cast<volatile std::int32_t*>(lock + kLockLimit);
    volatile std::int32_t* used = reinterpret_cast<volatile std::int32_t*>(lock + kLockUsed);
    constexpr std::int32_t kAsideFree = 0x4B30, kAsideLocked = 0x4B31;
    int want = 0, rounds = 0;
    for (int k = 0; k < kLockKinds; ++k) {
        want += o.lock[k];
        if (o.lock[k] > rounds) rounds = o.lock[k];
    }
    if (!want || *used < 0 || *used >= kLockRoom) return;
    if (g_lockRecord != lock || *used != g_lockBase) {  // another record (or the game set it up again)
        g_lockRecord = lock;
        g_lockBase = g_lockTop = *used;
    }
    const int base = g_lockBase;
    int free = 0;
    for (int i = base; i < g_lockTop; ++i)
        if (*LockEntryState(lock, i) == 0) ++free;
    if (free < want) {
        const int top = g_lockTop + (want - free) < kLockRoom ? g_lockTop + (want - free) : kLockRoom;
        for (int i = g_lockTop; i < top; ++i) std::memset(reinterpret_cast<void*>(LockEntry(lock, i)), 0, kLockEntrySize);
        g_lockTop = top;
    }
    for (int i = 0; i < base; ++i) {
        volatile std::int32_t* st = LockEntryState(lock, i);
        if (*st == 0) *st = kAsideFree;
        else if (*st == 1) *st = kAsideLocked;
    }
    std::int32_t savedLimit[4];
    std::uint8_t savedTimers[kLockTimersSize];
    const std::int32_t savedState = *state;
    for (int k = 0; k < 4; ++k) savedLimit[k] = limit[k];
    std::memcpy(savedTimers, reinterpret_cast<const void*>(lock + kLockTimers), kLockTimersSize);
    *used = g_lockTop;
    for (int k = 0; k < 4; ++k) limit[k] = k < kLockKinds ? o.lock[k] : 0;
    g_theirGun = WhoseIs(&o);
    __try {
        for (int r = 0; r < rounds; ++r) g_lockOne(reinterpret_cast<void*>(lock));
        for (int i = base; i < g_lockTop; ++i)
            if (*LockEntryState(lock, i) == 1) ++*targets;
        if (*targets) {
            for (const Ship& s : o.ships)
                if (s.obj && !(Read<std::uint8_t>(s.obj + kDead) & 1))
                    g_realLockFire(reinterpret_cast<void*>(s.obj + kShip), reinterpret_cast<void*>(lock));
            for (int n = 0; n < 8 && g_lockLeft(reinterpret_cast<void*>(lock)); ++n)
                for (const Ship& s : o.ships)
                    if (s.obj && !(Read<std::uint8_t>(s.obj + kDead) & 1))
                        g_lockFireMore(reinterpret_cast<void*>(s.obj + kShip), reinterpret_cast<void*>(lock));
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    g_theirGun = 0;
    for (int k = 0; k < 4; ++k) limit[k] = savedLimit[k];
    *used = base;
    for (int i = 0; i < base; ++i) {
        volatile std::int32_t* st = LockEntryState(lock, i);
        if (*st == kAsideFree) *st = 0;
        else if (*st == kAsideLocked) *st = 1;
    }
    *state = savedState;
    std::memcpy(reinterpret_cast<void*>(lock + kLockTimers), savedTimers, kLockTimersSize);
}

// Their marks past the record's entries in use step as the game's do (the record's update steps only those).
void LockEntriesStep(std::uintptr_t player) {
    if (!g_lockRecord) return;
    const std::uintptr_t lock = player + kLock;
    __try {
        if (lock != g_lockRecord || Read<std::int32_t>(lock + kLockUsed) != g_lockBase) {  // set up again: theirs gone
            g_lockRecord = 0;
            return;
        }
        for (int i = g_lockBase; i < g_lockTop; ++i)
            if (*LockEntryState(lock, i) != 0) g_lockEntryStep(reinterpret_cast<void*>(LockEntry(lock, i)));
        while (g_lockTop > g_lockBase && *LockEntryState(lock, g_lockTop - 1) == 0) --g_lockTop;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_lockRecord = 0;
    }
}

// Where another player's ships go this frame, their guns and their lock-on.
void OtherFrame(unsigned id, int side, const Fly& mine, std::uintptr_t player, ULONGLONG now) {
    Other& o = g_others[id];
    if (!HasShip(o)) return;
    const Fly& f = o.fly;
    const bool heard = o.flyAt && now - o.flyAt < kFreshMs;
    const bool same = SameMission(o, mine, now);
    const bool flying = same && (f.state == 2 || f.state == 3) && (mine.state == 2 || mine.state == 3);
    const bool starting = same && (mine.state == 1 || f.state == 1) && f.state < 4 && mine.state < 4;
    const Show show = flying ? Show::There : starting ? Show::Beside : Show::Away;
    if (show != o.show) {
        const char* why = !heard ? "nothing heard from it" : !same ? "their game flies another mission"
                        : IsOver(f.state) ? "their mission is over"
                        : IsOver(mine.state) ? "our mission is over"
                        : f.state == 4 || f.state == 5 ? "it was destroyed"
                        : mine.state == 4 || mine.state == 5 ? "ours was destroyed"
                                                           : "a ship is not flying";
        LogLine("gummi fly: player %u's ships %s", id, show == Show::There    ? "fly where they fly"
                                                   : show == Show::Beside ? "fly beside ours (a start event)"
                                                                          : "are out of sight");
        if (show == Show::Away) LogLine("gummi fly:   (%s)", why);
    }
    for (unsigned n = 0; n < kShips; ++n) {
        Ship& s = o.ships[n];
        if (!s.obj) continue;
        const bool on = n == 0 || (f.teenyOn >> (n - 1) & 1);
        const float* at = n == 0 ? f.pos : f.teeny[n - 1];
        const float* headA = n == 0 ? f.headA : f.teeny[n - 1] + 3;
        const float* headB = n == 0 ? f.headB : f.teeny[n - 1] + 6;
        if (show == Show::There && on) {
            // Eased halfway each frame: a late or lost packet doesn't jolt it. Less the rest of our own ship's way to
            // its place in the formation: the formation moves as one.
            for (int i = 0; i < 3; ++i) {
                const float to = at[i] - (i < 2 ? g_formLeft[i] : 0.0f);
                s.pos[i] = s.placed ? s.pos[i] + (to - s.pos[i]) * 0.5f : to;
            }
            std::memcpy(s.headA, headA, sizeof(s.headA));
            std::memcpy(s.headB, headB, sizeof(s.headB));
            s.placed = true;
        } else if (show == Show::Beside && on) {
            // Beside ours at its place in the formation (to one side when the formation has none); a teeny ship where
            // it is from their main ship.
            float us[2], them[2];
            Formation(NetLinkPlayerId(), mine, now, us);
            Formation(id, mine, now, them);
            float dx = them[0] - us[0], dy = them[1] - us[1];
            if (dx == 0.0f && dy == 0.0f) dx = 200.0f * static_cast<float>(side);
            __try {
                const float* ours = reinterpret_cast<const float*>(player + kPos);
                s.pos[0] = ours[0] + dx + (at[0] - f.pos[0]);
                s.pos[1] = ours[1] + dy + (at[1] - f.pos[1]);
                s.pos[2] = ours[2] - 40.0f + (at[2] - f.pos[2]);
                if (n == 0) {
                    std::memcpy(s.headA, reinterpret_cast<const void*>(player + kHeadA), sizeof(s.headA));
                    std::memcpy(s.headB, reinterpret_cast<const void*>(player + kHeadB), sizeof(s.headB));
                } else {
                    std::memcpy(s.headA, headA, sizeof(s.headA));
                    std::memcpy(s.headB, headB, sizeof(s.headB));
                }
                s.placed = true;  // the flight eases it on from here (x, y are its place already; z moves 40)
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                s.placed = false;
            }
        } else {
            PutAway(s);
        }
    }
    o.show = show;
    // Their lock-on that fired.
    if (o.lockWaits) {
        o.lockWaits = false;
        unsigned targets = 0;
        if (show == Show::There && g_lockOn) {
            __try {
                CopyLock(o, player, &targets);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                targets = 0;
            }
        }
        ++o.locks;
        o.lockTargets += targets;
        if (o.locks <= 3)
            LogLine("gummi fly: player %u's ships fire their lock-on (%u + %u + %u targets there; %u of our enemies locked)",
                id, o.lock[0], o.lock[1], o.lock[2], targets);
    }
    // Their fire: each new "KH2f" says which of the frames since the last one fired (up to 8 back).
    if (f.seq == o.firedSeq) return;
    const std::uint32_t gap = f.seq - o.firedSeq;
    const bool fired = o.firedSeq && (f.fire & (gap >= 8 ? 0xFFu : (1u << gap) - 1)) != 0;
    o.firedSeq = f.seq;
    if (!fired || show != Show::There) return;
    bool any = false;
    for (const Ship& s : o.ships) {
        if (!s.obj) continue;
        __try {
            if (Read<std::uint8_t>(s.obj + kDead) & 1) continue;
            g_realFire(reinterpret_cast<void*>(s.obj + kShip));
            any = true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    if (any && ++o.fires == 1) LogLine("gummi fly: player %u's ships fire (their main ship fired)", id);
}

// One mission for all: another player's mission was lost, so ours is: our ship breaks (the game blows it up in its
// next step, exe+0x1FE240) with its revive used, and the game goes on to its lost screens.
void SharedLoss(unsigned id, const Fly& mine, std::uintptr_t player, ULONGLONG now) {
    Other& o = g_others[id];
    if (!o.lostAt) return;
    if (now - o.lostAt > kLossWaitMs || IsOver(mine.state) || mine.state == 4) {
        o.lostAt = 0;  // ours is over already (or never got to a state that can blow up)
        return;
    }
    if (!(mine.state == 1 || mine.state == 2 || mine.state == 3 || mine.state == 5)) return;
    if (o.fly.route != mine.route || o.fly.level != mine.level || o.fly.ex != mine.ex) {
        o.lostAt = 0;
        return;
    }
    o.lostAt = 0;
    __try {
        volatile std::uint32_t* flags = reinterpret_cast<volatile std::uint32_t*>(player + kFlags);
        if (*flags & kBroken) return;
        *flags = *flags | kBroken | kRevived;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    LogLine("gummi fly: player %u's mission was lost: ours is lost too (our ship breaks)", id);
}

// The party's score: what the game added since our last write is ours; the score shows ours plus the points every other
// player's game gave in this mission (their last "KH2f" since we came in). Sets mine.points.
void TeamScore(std::uintptr_t base, Fly& mine, ULONGLONG now) {
    __try {
        volatile std::uint32_t* score = reinterpret_cast<volatile std::uint32_t*>(base + kScore);
        const std::uint32_t s = *score;
        if (!g_scoreOn) {
            g_scoreOn = true;
            g_scoreSince = now;
            g_ownScore = s;
        } else if (s < g_scoreWritten) {
            g_ownScore = s;  // the game zeroed it (a new flight: exe+0x207AE0)
        } else {
            g_ownScore += s - g_scoreWritten;
        }
        mine.points = g_ownScore - g_ownScore % 10;
        if (IsOver(mine.state)) {  // our mission is over: its end screens keep the score they show
            g_scoreWritten = s;
            return;
        }
        std::uint32_t team = GummiShareOn() ? GummiShareScore(g_ownScore) : g_ownScore;
        const unsigned me = NetLinkPlayerId();
        for (unsigned id = 0; id < kMaxPlayers; ++id) {
            const Other& o = g_others[id];
            if (GummiShareOn() || id == me || !o.flyAt || o.flyAt < g_scoreSince || o.fly.route != mine.route ||
                o.fly.level != mine.level || o.fly.ex != mine.ex)
                continue;
            team += o.fly.points;
        }
        if (team > kScoreMax) team = kScoreMax + team % 10;  // as the game keeps it
        if (team != s) *score = team;
        g_scoreWritten = team;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_scoreOn = false;
    }
}

struct HookSpec {
    std::uintptr_t rva;
    const std::uint8_t* bytes;
    std::size_t size;
    void* detour;
    void** original;
    const char* name;
};

template <std::size_t N>
bool HookAll(const HookSpec (&hooks)[N]) {
    bool hooked = true;
    for (const HookSpec& h : hooks)
        if (hooked) hooked = InstallHookAlways(h.rva, h.bytes, h.size, h.detour, h.original, h.name);
    return hooked;
}

bool Same(std::uintptr_t rva, const std::uint8_t* bytes, std::size_t size) {
    return kh2coop::ExeCodeIs(rva, bytes, size);
}

}  // namespace

void GummiFlyInit() {
    const std::uintptr_t base = GameBase();
    // The game functions we call: the ones we know, or nothing is hooked.
    const bool calls = Same(kBuild, kBuildBytes, sizeof(kBuildBytes)) &&
                       Same(kRecordFree, kRecordFreeBytes, sizeof(kRecordFreeBytes)) &&
                       Same(kGummiAlloc, kAllocBytes, sizeof(kAllocBytes)) &&
                       Same(kFriendNew, kFriendNewBytes, sizeof(kFriendNewBytes));
    const HookSpec hooks[] = {
        {kFriendMatrix, kFriendMatrixBytes, sizeof(kFriendMatrixBytes), reinterpret_cast<void*>(HookMatrix),
         reinterpret_cast<void**>(&g_realMatrix), "Gummi teeny ship matrix"},
        {kFriendGone, kFriendGoneBytes, sizeof(kFriendGoneBytes), reinterpret_cast<void*>(HookGone),
         reinterpret_cast<void**>(&g_realGone), "Gummi teeny ship destroy"},
        {kDraw, kDrawBytes, sizeof(kDrawBytes), reinterpret_cast<void*>(HookDraw), reinterpret_cast<void**>(&g_realDraw),
         "Gummi ship draw"},
        {kGunPart, kGunPartBytes, sizeof(kGunPartBytes), reinterpret_cast<void*>(HookGunPart),
         reinterpret_cast<void**>(&g_realGunPart), "Gummi gun part step"},
        {kFire, kFireBytes, sizeof(kFireBytes), reinterpret_cast<void*>(HookFire), reinterpret_cast<void**>(&g_realFire),
         "Gummi ship fire"},
        {kRecordsClear, kRecordsClearBytes, sizeof(kRecordsClearBytes), reinterpret_cast<void*>(HookRecordsClear),
         reinterpret_cast<void**>(&g_realRecordsClear), "Gummi ship records clear"},
        {kMakeShips, kMakeShipsBytes, sizeof(kMakeShipsBytes), reinterpret_cast<void*>(HookMakeShips),
         reinterpret_cast<void**>(&g_realMakeShips), "Gummi mission ships"},
        {kRecordsStep, kRecordsStepBytes, sizeof(kRecordsStepBytes), reinterpret_cast<void*>(HookStep),
         reinterpret_cast<void**>(&g_realStep), "Gummi mission ship records"},
    };
    const bool hooked = calls && HookAll(hooks);
    if (hooked) {
        g_build = reinterpret_cast<PFN_Build>(base + kBuild);
        g_recordFree = reinterpret_cast<PFN_One>(base + kRecordFree);
        g_alloc = reinterpret_cast<PFN_Alloc>(base + kGummiAlloc);
        g_friendNew = reinterpret_cast<PFN_FriendNew>(base + kFriendNew);
    }
    g_on = hooked;  // the hooks pass everything through until then
    LogLine("gummi fly: %s", g_on ? "on: in a Gummi mission the other players' ships fly besides ours and fire when they fire"
                              : "OFF: the Gummi mission code differs (other game build?)");
    if (!g_on) return;
    // The Gummi heap's room (each on its own: without them the other players' ships still come).
    g_sizesOn = Same(kFileSize, kFileSizeBytes, sizeof(kFileSizeBytes));
    g_standInTable[0] = reinterpret_cast<void*>(&SubstituteForward<0>);
    g_standInTable[1] = reinterpret_cast<void*>(&SubstituteAlloc);
    g_standInTable[2] = reinterpret_cast<void*>(&SubstituteFree);
    g_standInTable[3] = reinterpret_cast<void*>(&SubstituteForward<3>);
    g_standInTable[4] = reinterpret_cast<void*>(&SubstituteForward<4>);
    g_standInTable[5] = reinterpret_cast<void*>(&SubstituteForward<5>);
    g_work = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, kWorkBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    // Our own model pool only with both release calls as we know them (else the models stay in the heap, as before).
    if (Same(kPoolFree, kPoolFreeBytes, sizeof(kPoolFreeBytes)) && Same(kModelRelease, kModelReleaseBytes, sizeof(kModelReleaseBytes)))
        g_modelPool = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, kModelPoolBytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
    LogLine("gummi fly: the other players' ship models %s", g_modelPool ? "go in our memory (5 MB), not the Gummi heap" :
        "stay in the Gummi heap (their release code differs on this build)");
    const HookSpec makerHooks[] = {
        {kModelMaker, kModelMakerBytes, sizeof(kModelMakerBytes), reinterpret_cast<void*>(HookMaker),
         reinterpret_cast<void**>(&g_realMaker), "Gummi ship model maker (the other players' work buffers)"},
    };
    if (!g_work || !Same(kModelSite - 4, kModelCallBytes, sizeof(kModelCallBytes)) || !HookAll(makerHooks))
        LogLine("gummi fly: the other players' ship models take their work buffers from the Gummi heap (%s)",
            g_work ? "the model maker differs" : "no memory for ours");
    // Their lock-on (on its own: without it their ships still fly and fire their guns).
    const HookSpec lockHooks[] = {
        {kLockFire, kLockFireBytes, sizeof(kLockFireBytes), reinterpret_cast<void*>(HookLockFire),
         reinterpret_cast<void**>(&g_realLockFire), "Gummi ship lock-on fire"},
    };
    if (Same(kLockFireMore, kLockFireMoreBytes, sizeof(kLockFireMoreBytes)) &&
        Same(kLockOne, kLockOneBytes, sizeof(kLockOneBytes)) && Same(kLockLeft, kLockLeftBytes, sizeof(kLockLeftBytes)) &&
        Same(kLockEntryStep, kLockEntryStepBytes, sizeof(kLockEntryStepBytes)) && HookAll(lockHooks)) {
        g_lockFireMore = reinterpret_cast<PFN_Two>(base + kLockFireMore);
        g_lockOne = reinterpret_cast<PFN_One>(base + kLockOne);
        g_lockLeft = reinterpret_cast<PFN_Find>(base + kLockLeft);
        g_lockEntryStep = reinterpret_cast<PFN_One>(base + kLockEntryStep);
        g_lockOn = true;
    }
    // Whose points (on its own too).
    const HookSpec creditHooks[] = {
        {kGunStep, kGunStepBytes, sizeof(kGunStepBytes), reinterpret_cast<void*>(HookGunStep),
         reinterpret_cast<void**>(&g_realGunStep), "Gummi gun step"},
        {kShotStart, kShotStartBytes, sizeof(kShotStartBytes), reinterpret_cast<void*>(HookShotStart),
         reinterpret_cast<void**>(&g_realShotStart), "Gummi shot start"},
        {kShotStartB, kShotStartBytes, sizeof(kShotStartBytes), reinterpret_cast<void*>(HookShotStartB),
         reinterpret_cast<void**>(&g_realShotStartB), "Gummi gb shot start"},
        {kShotStep, kShotStepBytes, sizeof(kShotStepBytes), reinterpret_cast<void*>(HookShotStep),
         reinterpret_cast<void**>(&g_realShotStep), "Gummi shot step"},
        {kShotStepB, kShotStepBytes, sizeof(kShotStepBytes), reinterpret_cast<void*>(HookShotStepB),
         reinterpret_cast<void**>(&g_realShotStepB), "Gummi gb shot step"},
        {kMedalStep, kMedalStepBytes, sizeof(kMedalStepBytes), reinterpret_cast<void*>(HookMedalStep),
         reinterpret_cast<void**>(&g_realMedalStep), "Gummi medal step"},
        {kRamStep, kRamStepBytes, sizeof(kRamStepBytes), reinterpret_cast<void*>(HookRamStep),
         reinterpret_cast<void**>(&g_realRamStep), "Gummi ramming part step"},
        {kBlastNew, kBlastNewBytes, sizeof(kBlastNewBytes), reinterpret_cast<void*>(HookBlastNew),
         reinterpret_cast<void**>(&g_realBlastNew), "Gummi blast"},
        {kBlastStep, kBlastStepBytes, sizeof(kBlastStepBytes), reinterpret_cast<void*>(HookBlastStep),
         reinterpret_cast<void**>(&g_realBlastStep), "Gummi blast step"},
        {kEnemyHit, kEnemyHitBytes, sizeof(kEnemyHitBytes), reinterpret_cast<void*>(HookEnemyHit),
         reinterpret_cast<void**>(&g_realEnemyHit), "Gummi enemy hit"},
        {kEnemyDies, kEnemyDiesBytes, sizeof(kEnemyDiesBytes), reinterpret_cast<void*>(HookEnemyDies),
         reinterpret_cast<void**>(&g_realEnemyDies), "Gummi enemy destroyed"},
        {kEnemyDiesB, kEnemyDiesBBytes, sizeof(kEnemyDiesBBytes), reinterpret_cast<void*>(HookEnemyDiesB),
         reinterpret_cast<void**>(&g_realEnemyDiesB), "Gummi enemy destroyed (B)"},
        {kKillPoints, kKillPointsBytes, sizeof(kKillPointsBytes), reinterpret_cast<void*>(HookKillPoints),
         reinterpret_cast<void**>(&g_realKillPoints), "Gummi kill points"},
        {kHitPoints, kHitPointsBytes, sizeof(kHitPointsBytes), reinterpret_cast<void*>(HookHitPoints),
         reinterpret_cast<void**>(&g_realHitPoints), "Gummi hit points"},
        {kPartPoints, kPartPointsBytes, sizeof(kPartPointsBytes), reinterpret_cast<void*>(HookPartPoints),
         reinterpret_cast<void**>(&g_realPartPoints), "Gummi part points"},
    };
    g_creditOn = HookAll(creditHooks);  // a hook that went in before one failed passes everything through
    LogLine("gummi fly: their lock-on %s; points of their shots in our game %s", g_lockOn ? "copied" : "NOT copied",
        g_creditOn ? "left to their game" : "NOT told apart");
    if (g_creditOn) GummiShareInit();
    GummiHudInit();  // their ship's HP next to ours (on its own too)
}

void GummiFlyFrame() {
    if (!g_on || !GameBase()) return;
    const std::uintptr_t base = GameBase();
    const ULONGLONG now = GetTickCount64();
    if (g_sizesOn) LearnLaterFiles();
    std::uintptr_t player = 0;
    bool scene = false;
    Fly mine {};
    __try {
        scene = Read<std::uint32_t>(base + kScene) == kMissionScene;
        if (scene) player = Read<std::uintptr_t>(base + kGummiPlayer);
        if (player >= 0x10000) {
            mine.magic = kMagic;
            std::memcpy(mine.pos, reinterpret_cast<const void*>(player + kPos), sizeof(mine.pos));
            std::memcpy(mine.headA, reinterpret_cast<const void*>(player + kHeadA), sizeof(mine.headA));
            std::memcpy(mine.headB, reinterpret_cast<const void*>(player + kHeadB), sizeof(mine.headB));
            mine.state = static_cast<std::uint8_t>(Read<std::uint32_t>(player + kState));
            mine.route = Read<std::uint32_t>(base + kRoute);
            mine.level = static_cast<std::uint8_t>(Read<std::uint32_t>(base + kLevel));
            mine.ex = Read<std::uint8_t>(base + kEx) != 0 ? 1 : 0;
            const std::uint32_t gs = Read<std::uint32_t>(base + kGummiState);
            if (gs == 0xA || gs == 0xB || gs == 0xF) mine.state = kLost;  // lost: its end screens
            else if (gs >= 0xE) mine.state = kOver;                     // cleared: its end screens
            const float hp = Read<float>(player + kHp);  // as the HP HUD reads it: the whole part
            mine.hp = hp > 0.0f && hp < static_cast<float>(kHpSane) ? static_cast<std::int32_t>(hp) : 0;
            mine.hpMax = Read<std::int32_t>(player + kHpMax);
            mine.icon = static_cast<std::uint8_t>(GummiHudIcon());
            const GummiHudLook look = GummiHudOwnLook();
            mine.body = look.body;
            mine.marks = look.marks;
            mine.markBits = look.markBits;
            for (unsigned n = 0; n < 2; ++n) {
                const std::uintptr_t teeny = Read<std::uintptr_t>(player + (n == 0 ? kTeeny1 : kTeeny2));
                if (teeny < 0x10000) continue;
                std::memcpy(mine.teeny[n], reinterpret_cast<const void*>(teeny + kPos), 12);
                std::memcpy(mine.teeny[n] + 3, reinterpret_cast<const void*>(teeny + kHeadA), 12);
                std::memcpy(mine.teeny[n] + 6, reinterpret_cast<const void*>(teeny + kHeadB), 12);
                mine.teenyOn |= static_cast<std::uint8_t>(1u << n);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        player = 0;
    }
    Notes();
    if (!scene && g_scoreOn) {  // out of the mission: the next one starts its own count
        g_scoreOn = false;
        LogLine("gummi fly: the party's score was %u (our own game's points %u)", g_scoreWritten,
            g_ownScore - g_ownScore % 10);
    }
    g_fireBits = static_cast<std::uint8_t>((g_fireBits << 1) | (g_fired ? 1 : 0));
    g_fired = false;
    if (player < 0x10000) {
        g_lockRecord = 0;
        g_formPending = false;
        g_formFrames = 0;
        g_formLeft[0] = g_formLeft[1] = 0.0f;
        if (g_inMission) {
            g_inMission = false;
            LogLine("gummi fly: out of the Gummi mission (our ship fired on %u frames and its lock-on %u times; their guns "
                "made %u shots here; %u of their hits and kills scored only in their game)", g_fireFrames, g_lockFires,
                g_theirShots, g_pointsLeftOut);
            for (unsigned id = 0; id < kMaxPlayers; ++id) {
                Other& o = g_others[id];
                if (o.fires || o.locks)
                    LogLine("gummi fly:   player %u's ships fired %u times and their lock-on %u times (%u targets) here", id,
                        o.fires, o.locks, o.lockTargets);
                o.show = Show::Away;
                o.lockWaits = false;
                o.lostAt = 0;
            }
        }
        if (now - g_shipSentAt >= kShipEveryMs && GummiLobbyOnReady()) SendShip(now);
        return;
    }
    if (!g_inMission) {
        g_inMission = true;
        g_fireFrames = g_lockFires = 0;
        g_theirShots = g_pointsLeftOut = 0;
        g_shotMarks.Clear();
        g_enemyMarks.Clear();
        unsigned ships = 0;
        for (unsigned id = 0; id < kMaxPlayers; ++id) {
            Other& o = g_others[id];
            o.flyCount = 0;
            o.fires = o.locks = o.lockTargets = 0;
            o.lockWaits = false;
            o.lostAt = 0;
            for (const Ship& s : o.ships)
                if (s.obj) ++ships;
        }
        LogLine("gummi fly: in a Gummi mission (route %u, mission %u%s); %u ship%s of the other players here", mine.route,
            mine.level, mine.ex ? " EX" : "", ships, ships == 1 ? "" : "s");
    }
    // Our ship's place in the formation, once its flight starts: the others see it there at once, ours eases there.
    if (g_formPending && mine.state == 2) {
        g_formPending = false;
        Formation(NetLinkPlayerId(), mine, now, g_formLeft);
        g_formFrames = g_formLeft[0] != 0.0f || g_formLeft[1] != 0.0f ? kFormFrames : 0;
        if (g_formFrames)
            LogLine("gummi fly: our ship takes its place in the formation (%+.0f, %+.0f)", g_formLeft[0], g_formLeft[1]);
    }
    if (g_formFrames && mine.state != 2 && mine.state != 3) {  // destroyed on the way
        g_formFrames = 0;
        g_formLeft[0] = g_formLeft[1] = 0.0f;
    }
    if (g_formFrames) {
        --g_formFrames;
        __try {
            float* plane = reinterpret_cast<float*>(base + kPlane);
            for (int i = 0; i < 2; ++i) {
                // The rest of the way ends at the plane's bound (the stick may take our ship toward it on the way), so
                // we send a place our ship can reach, and it shrinks a little each frame instead of all at once; it
                // never turns back.
                const float to = plane[i] + g_formLeft[i];
                if (to > kPlaneBound[i] || to < -kPlaneBound[i]) {
                    const float rest = (to > 0.0f ? kPlaneBound[i] : -kPlaneBound[i]) - plane[i];
                    g_formLeft[i] = rest * g_formLeft[i] > 0.0f ? rest : 0.0f;
                }
                mine.pos[i] += g_formLeft[i];  // where our ships are going: the others see them there at once
                for (unsigned n = 0; n < 2; ++n) mine.teeny[n][i] += g_formLeft[i];
                const float step = g_formFrames ? g_formLeft[i] * 0.2f : g_formLeft[i];
                plane[i] += step;
                g_formLeft[i] -= step;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            g_formFrames = 0;
        }
    }
    if (!g_formFrames) g_formLeft[0] = g_formLeft[1] = 0.0f;
    mine.fire = g_fireBits;
    if (g_fireBits & 1) ++g_fireFrames;
    mine.lockSeq = g_lockSeq;
    std::memcpy(mine.lock, g_lockSent, sizeof(mine.lock));
    TeamScore(base, mine, now);
    mine.seq = ++g_seq;
    g_mineLast = mine;
    NetLinkSendRaw(&mine, sizeof(mine));
    if (now - g_shipSentAt >= kShipEveryMissionMs) SendShip(now);
    if (g_lockOn) LockEntriesStep(player);
    int side = -1;
    for (unsigned id = 0; id < kMaxPlayers; ++id) {
        SharedLoss(id, mine, player, now);
        if (!HasShip(g_others[id])) continue;
        OtherFrame(id, side, mine, player, now);
        side = -side;
    }
}

void GummiFlyOnPacket(const char* buf, int n) {
    if (!g_on || n < 4) return;
    const unsigned id = NetLinkReceivePlayerId();  // the sender (online: the other player)
    if (id >= kMaxPlayers || id == NetLinkPlayerId()) return;
    std::uint32_t magic;
    std::memcpy(&magic, buf, sizeof(magic));
    if (magic == kShipMagic) {
        OnShipPart(id, buf, n);
        return;
    }
    if (magic != kMagic || n != static_cast<int>(sizeof(Fly))) return;
    Other& o = g_others[id];
    Fly f;
    std::memcpy(&f, buf, sizeof(f));
    const ULONGLONG now = GetTickCount64();
    const bool stream = o.flyAt && now - o.flyAt < kFreshMs;  // this one goes on from the last we heard
    if (stream && static_cast<std::int32_t>(f.seq - o.fly.seq) <= 0) return;  // an older one, late
    if (f.points > kScoreMax) return;
    if (f.hpMax <= 0 || f.hpMax > kHpSane) f.hpMax = 0;  // no gauge of theirs
    if (f.hp < 0) f.hp = 0;
    if (f.hp > f.hpMax) f.hp = f.hpMax;
    if (f.marks > 32) f.marks = 0;  // not a HUD's (room for 32)
    // A non-finite or far-off value would stay in the eased place: not a ship's.
    for (int i = 0; i < 3; ++i)
        if (!(std::fabs(f.pos[i]) < 1.0e5f) || !(std::fabs(f.headA[i]) < 1.0e5f) || !(std::fabs(f.headB[i]) < 1.0e5f))
            return;
    for (int t = 0; t < 2; ++t)
        for (int i = 0; i < 9; ++i)
            if (!(std::fabs(f.teeny[t][i]) < 1.0e5f)) return;
    if (!stream) o.firedSeq = 0;  // a new stream: no fire from before it
    if (stream && f.lockSeq != o.fly.lockSeq && g_lockOn) {  // their lock-on fired (not one from before the stream)
        o.lockWaits = true;
        std::memcpy(o.lock, f.lock, sizeof(o.lock));
    }
    // Their mission's own loss: their ship was flying (or blowing up) and their game is on its lost screens now.
    if (stream && f.state == kLost && o.fly.state >= 1 && o.fly.state <= 5) o.lostAt = now;
    o.fly = f;
    o.flyAt = now;
    if (++o.flyCount == 1)
        LogLine("gummi fly: player %u's ship flies (route %u, mission %u%s, state %u)", id, f.route, f.level,
            f.ex ? " EX" : "", f.state);
}

bool GummiFlyOther(unsigned id, GummiOtherShip* out) {
    if (!g_on || !g_inMission || id >= kMaxPlayers || id == NetLinkPlayerId()) return false;
    const Other& o = g_others[id];
    const Fly& f = o.fly;
    // Heard flying our mission (from its start event to its ship blowing up and coming back), not on its end screens.
    if (!SameMission(o, g_mineLast, GetTickCount64()) || f.state < 1 || f.state > 5 || f.hpMax <= 0) return false;
    out->hp = f.state == 4 ? 0 : f.hp;  // destroyed: empty
    out->hpMax = f.hpMax;
    out->icon = f.icon;
    out->look.body = f.body;
    out->look.marks = f.marks;
    out->look.markBits = f.markBits;
    return true;
}

}  // namespace kh2coop
