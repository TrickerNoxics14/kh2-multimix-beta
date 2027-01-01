#pragma once
// Our Sora goes down instead of dying while the other player is in the room (implemented in downed.cpp). It stays down until a
// Cure or an item, the end of the fight, another room, or for as long as somebody stands here who could heal it.

#include <cstdint>

namespace kh2coop {

// A downed player's input block: every button but Start.
constexpr std::uint16_t kDownedPadBlock = static_cast<std::uint16_t>(~0x0008);

void KnockDownInit();                         // called from NetLinkInit
void DownedSetRole(bool host);             // role changed (title menu): drops any down state, nothing else
void KnockDownFrame();                       // called from OnFrame on the game thread
bool KnockDownIsDown();                       // true while our Sora is down or standing back up
bool KnockDownIsLying();                      // true while our Sora is down and has not started getting up (also sent to the peer)
bool KnockDownTinkerBellComes();              // true while our Sora is dead and Peter Pan's Tinker Bell brings it back (sent as getting up)
// Intercepts HP loss on any actor; returns true when handled here (for our Sora: the hit drops it while down, or a lethal hit leaves it at 1 HP).
bool KnockDownInterceptDamage(std::uintptr_t actor, int delta, int react, int* hpOut);
bool KnockDownIgnoresHits();  // our Sora is down, getting up or just up: a hit takes nothing, and so gives nothing
bool KnockDownFallNow();  // our Sora goes down without a hit (riku_hold.cpp); false: nobody is left standing
// Intercepts HP gain on our Sora while down. A Cure or an item (`revives`) raises it at once with the heal (at
// least max/4). Other sources (HP orbs, etc.) are discarded. Returns true when handled here, leaving HP unchanged.
bool KnockDownInterceptHeal(std::uintptr_t actor, int amount, bool revives, const char* what);
bool KnockDownBlocksMotion(std::uintptr_t actor);  // motion hook: while our Sora is down, only our own motion calls get through
void KnockDownAfterUpdate(std::uintptr_t actor);   // called from the entity update hook, after the game's update
// Mickey sync (mickey_sync.cpp). Our Sora comes back from a Game Over that another player's Mickey ended: it stays down
// and no heal reaches it (KnockDownMickeyHold). When their Mickey brings their own Sora back (Healing Light, or his last HP),
// ours stays down as after any other hit, so their Sora can Cure us (KnockDownMickeyRelease). Their Mickey
// going down ends our Game Over (KnockDownMickeyEnd).
void KnockDownMickeyHold();
void KnockDownMickeyRelease();
void KnockDownMickeyEnd();
void KnockDownGetUp(const char* why);  // the fight can't go on without our Sora on its feet (riku_hold.cpp)
// While our Sora lies and another player's Mickey fights on, the camera watches him: mickey_sync.cpp leaves it on our
// stand-in of him and names his player here each frame; -1 = he is gone. False = SPECTATE is off, the camera belongs on
// our own Sora.
bool KnockDownWatchMickey(int player);
// Our player can't use the command menu: down until the controls are back, or watching another player's Mickey.
bool KnockDownHidesCommandMenu();
// Spectate (SPECTATE in kh2coop_player.ini, on by default): while our Sora lies on the ground, the camera follows a
// teammate's Sora copy that is still standing in our room (L1 / R1 or left / right switch). From the player-actor removal
// hooks (puppet.cpp): if the camera follows `actor`, it goes back to our Sora before the game frees it.
void KnockDownActorRemoving(std::uintptr_t actor);
// From party_players.cpp when a teammate's copy is made at `actor`: the game reuses addresses (a same-room reload, a copy
// made again), so an earlier "being removed" note for that address is stale and must not keep the camera off the new copy.
void KnockDownCopyBorn(std::uintptr_t actor);
}  // namespace kh2coop
