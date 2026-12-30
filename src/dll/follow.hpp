#pragma once
// Room following: on the friend's side, load the room the host is standing in (implementation in follow.cpp).

#include <cstdint>

namespace kh2coop {

void RoomFollowInit(bool host);     // once the role is known (called from NetLinkInit)
void FollowSetRole(bool host);  // title screen only: picks the role and clears all following state
// Newest location packet from the host; programs holds its map, btl and evt values.
void RoomFollowOnHostLocation(std::uint8_t world, std::uint8_t room, std::uint8_t door, const std::uint16_t programs[3],
                          bool hasActor, bool cannotStep);
// Our game cannot make its next story step right now (load_follow::CannotStep): sent in the pose.
bool FollowGameCannotStep();
void RoomFollowFrame();  // every frame on the game thread (co-op active)
// Room changes this game has handed to the engine so far (its own, a follow, a reload, a debug warp): changes with
// every new visit of a room, for state that belongs to one visit (result_sync.cpp). A game sitting on a result menu
// makes none until its player picks.
std::uint32_t RoomFollowRoomChanges();
// Frame hook for when co-op is inactive (single player, Gummi mission): only counts frames and keeps the
// one-room-change-at-a-time bookkeeping that the save point room reload (save_look.cpp) relies on.
void FollowSoloFrame();
// The host skipped a cutscene: for a while, our own skip chain may pass the door lock.
void RoomFollowHostSkipped();
// Reload our current room (same door and programs) if the game allows it right now: in the field, no menu, no
// cutscene. A fight restarts from its beginning. Returns false and sets *why otherwise.
bool RoomFollowReloadRoom(const char** why);
// Our game is calm by the follow checks (room loaded, no menu, no frozen entities, Sora up); `why` names what isn't.
bool GameCalm(const char** why);
// Our game shows a menu (the pause menu 10, the combat pause 8, an Obtained window 7: exe+0x7435D0 != 0xFF): our player is
// busy, and what a menu shows (stock, gear, party) must not change under it.
bool MenuIsOpen();
// The same, and the world stands still behind it (live_menu.hpp: behind some menus it runs, and this is false). Nothing
// may make, remove or rebuild our actors then (companions leaving for another player's Drive Form or coming back, a
// Limit's allies): the game never does that behind a menu, and a companion brought back there is never set up (closing
// the menu then crashes in its think, exe+0x1B424F).
bool WorldBehindMenu();
// True while a room change has been asked for but its load has not begun. A second request or a soft reset in that
// window crashes the game.
bool RoomFollowRoomChangeStarting();
// Friend side: we stand in the host's room, or a follow into it is running. False for a friend elsewhere (and the host).
bool RoomFollowWithHost();
// Our game stands at the Dream weapons (load_follow_rules.hpp AtWeaponChoice): what happens there is each player's own.
bool RoomFollowAtWeaponChoice();
// KH2COOP_DEBUG test (tools/debug_cmd.py followhold): our own follow of the host does not start (the friend stays apart
// from the host, so a request or a door change can be tested for a friend that is elsewhere).
void RoomFollowDebugHoldFollow(bool hold);
// Set while leaving for the title screen (link_watch.cpp). When true, no room change may start, ours or the game's.
void RoomFollowHoldRoomChanges(bool hold);
// KH2COOP_DEBUG test (tools/debug_cmd.py double): two requests for our own room within one frame.
void RoomFollowDebugDoubleRequest();
// KH2COOP_DEBUG test (tools/debug_cmd.py ffroom): the game asks for a room change to this place, the way a cutscene's
// end does when its destination was never written (world/room/door 0xFF). skipPass first opens the door lock's skip
// window as the host's skip notice does (a friend). Goes through the hooked request, not around it.
void RoomFollowDebugBadRequest(std::uint8_t world, std::uint8_t room, std::uint8_t door, bool skipPass);
// KH2COOP_DEBUG test (tools/debug_cmd.py warp): load this room with these programs (0xFFFF = the save's own) as
// soon as the game is in a safe state. Intended for the host; the friend then follows.
void RoomFollowDebugWarp(std::uint8_t world, std::uint8_t room, std::uint8_t door, std::uint16_t map, std::uint16_t btl,
                     std::uint16_t evt);
// Friend side: start loading the host's new room right away. Returns 0 (not done, reason in *why), 1 (loading or
// already there), 2 (we already followed this very load: nothing to do), 3 (blocked by frozen entities), 4 (blocked by the
// chest popup). hostLoadIsNew: this load's number is not one we followed (a new load reloads even a room we stand in).
int RoomFollowLoadNow(std::uint8_t world, std::uint8_t room, std::uint8_t door, const std::uint16_t programs[3],
                  bool hostLoadIsNew, const char** why);
// The load number record behind hostLoadIsNew: is this barrier load (number, world, room) one we have not followed? A
// repeat of the last followed number, or a barrier message for the room a pose follow just loaded, is not new.
bool RoomFollowLoadIsNew(std::uint16_t loadNumber, std::uint8_t world, std::uint8_t room);
// The barrier followed (or already stood in) this load number.
void RoomFollowNoteLoad(std::uint16_t loadNumber);
// How long our entity freeze has lasted, and whether it is the host's own scene (for the barrier's wait on a freeze).
void RoomFollowFreezeState(bool* frozen, bool* byHostScene, std::uint32_t* frozenMs);
// Host side, a latency measurement: ms since the game's own request for this room, false when there was none (or an older
// one than maxAgeMs). The request is the one the hooked RequestTransition (or our debug warp / room reload) made.
bool RoomFollowRequestAgeMs(std::uint8_t world, std::uint8_t room, std::uint64_t maxAgeMs, std::uint64_t* ms);

}  // namespace kh2coop
