#pragma once
// Summon sync: every player's summon shows in the other games as a stand-in that only moves as the summoner's game
// says. On by default (KH2COOP_SUMMON_SYNC=0 off).

#include <cstddef>
#include <cstdint>

#include "summon_gauge_rules.hpp"

namespace kh2coop {

void SummonSyncInit();                     // from OnInit, once the settings are loaded
void SummonSyncFrame(bool roomTransition);  // from ProxyFrame (game thread, co-op on): send ours, drive the others'
void SummonSyncSpawnStep();                // from the spawn task detour: builds the stand-ins that are due
void SummonSyncOnPacket(const char* buf, int n);  // "KH2U" from the link
// The extra figures of a Limit (limit_figure_rules.hpp): the game has just made an actor (draw_number.cpp); "KH2<" from the link.
void LimitFigureMade(std::uintptr_t actor, std::uint32_t object, std::uint32_t kind);
void LimitFiguresOnPacket(const char* buf, int n);
// Our own Limit's figure in place 0 / 1, and another player's as it stands here; 0: none now.
std::uintptr_t LimitFigureOwn(int place);
std::uintptr_t LimitFigureStandIn(unsigned player, int place);
// More than that many stand-ins are never there at once (four a player, the parked ones).
constexpr unsigned kStandInsAtMost = 32;
// True for a stand-in of another player's summon: its hits must never count here, and the game must not choose its
// motion (puppet.cpp MotionBlockReason).
bool SummonSyncIsStandIn(std::uintptr_t actor);
// puppet.cpp OnFriendAi: true for a stand-in, whose brain (the party member think) must not run.
bool SummonSyncSkipsBrain(std::uintptr_t actor);
// One summon at a time across the party (DECISIONS Q13): true while another player's summon is out, in any room;
// body_commands.cpp then greys our Summon the game's way.
bool SummonSyncOtherSummonOut();
// The party waits after the last summon (summon_rest_rules.hpp): nobody calls the next one yet.
bool SummonSyncResting();
// Whose summon time runs now (another player's; -1: nobody's) and its bar, for our own gauge (summon_gauge.cpp).
int SummonSyncFriendsTime(summon_gauge::Bar& bar);
// The object of that player's summon (Peter Pan, not Tinker Bell); 0 while its game has none.
std::uint32_t SummonSyncFriendsObject(unsigned player);
// form_look.cpp, before the game moves a file ("obj/P_EX350.mdlx"): true when a stand-in is made from it. That stand-in
// is then held through the move like the copies (form_look) and taken away and made again afterwards: the game's own
// pointer fix-ups don't reach it.
bool SummonSyncFileMoving(const char* fileName);
// form_look.cpp's drop hook, before the game's drop(from) runs: a stand-in made from files in the Drive / Limit area
// (from >= 5000) is taken away before they go and made again once they are loaded.
void SummonSyncAreaDropping(int from);
// form_look.cpp, right before a copy look's (or its second Keyblade's) files are asked for in group `askGroup` (5050 /
// 5060 +n): with KH2COOP_SUMMON_KEEP_IN_DRIVE a stand-in whose files sit above that group goes first.
void SummonSyncLookAsking(int askGroup);
// For own_fx.cpp, which shows the effects a summon's script starts in the other games. Our own summon's actor in slot 0 / 1 and
// its object (0 when it has none now); the object an actor is (0xFFFFFFFF when it can't be read); another player's stand-in in
// that slot; that player's Sora here; the effects of an object's loaded file ("obj/P_EX360.a.us").
std::uintptr_t SummonSyncOwnActor(int slot, std::uint32_t& object);
std::uint32_t SummonSyncObjectOf(std::uintptr_t actor);
std::uintptr_t SummonSyncStandInActor(unsigned player, int slot);
// The motion a stand-in plays, also while it is being set (the actor's own field says it a moment later); -1 for any other actor.
int SummonSyncStandInMotion(std::uintptr_t actor);
std::uintptr_t SummonSyncCopyOfPlayer(unsigned player);
std::uintptr_t SummonSyncEffectsFile(std::uint32_t object);
// The object's model name ("P_EX360"); false when the game has none.
bool SummonSyncModelOf(std::uint32_t object, char* out, std::size_t size);
// The stand-in actors that exist now (for form_look's hold), at most `cap`.
unsigned SummonSyncStandInActors(std::uintptr_t* out, unsigned cap);

}  // namespace kh2coop
