#pragma once
// A Limit in either game sends allies away in both games, except the partner (docs/DECISIONS.md L1;
// see limit_sync.cpp).

#include <cstdint>

namespace kh2coop {

void LimitShareInit(bool host);                   // from HostWorldInit, once the role is known
void LimitShareSetRole(bool host);                // role changed while co-op is off (docs/ONLINE_INGAME.md)
void LimitShareFrame();                           // from HostWorldFrame (game thread)
void LimitShareDebugUse(int command);            // debug only: our Sora picks that command (a Limit) as from the menu
void LimitShareDebugPage(int arg);                // debug only: 0 logs our Limit page, 0x10000 | n sets our MP (0xFFFF = full)
void LimitShareDebugAnnounce(int seconds);        // debug only: announce a Limit (partner: party slot 0) for that long
void LimitShareDebugRestart();                    // debug only: our packets count from 1 again, as in a restarted game
void LimitShareOnPacket(const char* buf, int n);  // a "KH2I" packet from the other PC
// A Limit is running in our game or in the other player's game (puppet.cpp: the Sora copy is not a party member then).
bool LimitShareAnyLimit();
// The moves of our own Limit are playing (not only its object kept for a second after its end).
bool LimitShareOwnLimitPlaying();
// The other player's Limit is running in this room, so our Limit commands are refused in the meantime (DECISIONS L2).
bool LimitSharePeerLimit();
// The light another player's Limit darkens this room with, and its frames to full strength; false: none now.
bool LimitSharePeerShade(std::uint32_t* color, int* frames);
// The player in whose Limit our ally in party slot `slot` (0, 1) plays now; -1: in nobody's.
int LimitShareUserOfPartner(int slot);
// While the other player's Limit runs, it keeps our party member with this object id out of the way (all members except its partners).
bool LimitSharePeerHolds(std::uint32_t objId);
// companion_sync: the game's bring-back (our form's or summon's end) kept a member away for the other player's Limit,
// so that Limit's end has to bring our allies back even though it sent none of them away itself.
void LimitShareBringBackHeld();
// Our Summon is greyed while another player's Limit runs in our room, until our allies are back from it
// (body_commands.cpp greys the menu's row, puppet.cpp refuses a press that comes anyway, the debug pick refuses it
// too). A summon started then drops the Drive area under the Limit's file our companion plays it from (crash
// exe+0x2C164B), and limit_sync.cpp would send the summon itself away as a party member (crash exe+0x1B424F).
bool LimitShareGreysOurSummon();
// true = the game's Limit start for `command` must NOT run now because its Limit file is not in the game's file list
// (the start copies from a NULL entry). Judges only our own Sora (`user`); `who` names the caller for the log.
// Pass user = 0 for "our Sora is meant". Never throws: a fault inside it lets the start run.
bool LimitStartRefused(std::uint32_t command, std::uintptr_t user, const char* who);

}  // namespace kh2coop
