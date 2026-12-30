#pragma once
// Proxy: while the peer's player is in our room, our game runs a real Sora copy
// that mirrors the peer's position, facing and motion (it has no AI of its own).
// When the peer leaves the room or stops sending, the copy freezes where it stands.
//
// Enabled by default; set KH2COOP_PUPPET=0 before the game starts to turn it off.

#include <cstddef>
#include <cstdint>

#include "avatar_link.hpp"  // HitShape
#include "copy_clock.hpp"

namespace kh2coop {

// own_fx.cpp: the player on whose copy `user` (our Sora or a companion) uses the item that lands now; -1: one of our own party.
int ItemUsedOnPlayer(std::uintptr_t user);

struct PeerPose {
    std::uint8_t world, room;
    bool hasActor;
    bool airborne;
    float pos[3];
    float angle;
    std::uint32_t motion;
    bool downed;       // the peer's Sora is knocked down (downed.cpp)
    std::int32_t hp;   // the peer's Sora current HP
    bool otherBank;    // the motion comes from another file's set (Limit, reaction command), not Sora's own id
    bool gettingUp;    // the peer's Sora is getting up after a knockdown ("downed" is already false)
    std::int32_t maxHp;  // the peer's Sora maximum HP
    std::uint32_t body;  // object id of the peer's player body (0x54 for Sora, 0x602 for the die; stand_in.cpp)
    std::uint8_t form;   // the peer's Drive Form byte (stays 0 in the die form)
    bool captured;       // a boss's capture (die or card) holds the peer's player (stand_in.cpp)
    std::int32_t mp, maxMp;  // the peer's Sora MP and max MP (stat slot +0x180 / +0x184): the party gauge's blue ring
    std::uint16_t keyblade;  // the peer's equipped Keyblade (item id; 0 = not sent): its copy wears it (copy_keyblade.cpp)
    // The owner's motion frame (actor+0x19C) at this pose's moment (copy_clock.hpp). Positional initialisers
    // (avatar_link.cpp, puppet.cpp) stop at it and leave the fields after it 0.
    float motionTime = 0.0f;
    // Pose v2 (wire v10): carried only; the copy driver does not use them.
    float vel[3] = {0.0f, 0.0f, 0.0f};  // the owner's velocity, game units per second
    bool grounded = false;              // the owner stands on the ground
    bool inScene = false;               // the host is in a story scene
    bool rides = false;                 // the owner rides a skateboard (board_ride.cpp)
    bool eventRuns = false;             // a scene or a camera shot runs in the owner's game (grab_sync.cpp)
    bool onBody = false;                // the owner stands on a body that can move: a boss's back, a platform (world_census.cpp)
    bool hiddenHeld = false;            // the script that holds the owner has hidden them (scene_away_rules.hpp)
};

void ProxyInit();                       // called from OnInit, after the input hooks are installed
void ProxyOnPeerPose(const PeerPose&);  // called for each new packet from the peer
void ProxyOnPeerPose(int peerId, const PeerPose&);  // multiplexed pose, including an optional second remote player
void ProxyFrame();                      // called from OnFrame: checks staleness and logs
// The peer reports that our player was hit in their game. `info` holds the hit details from the game's hit apply (0 = none)
// and feeds our protection and survive rules; `shape` drives the reaction played on our Sora.
void ProxyOnPeerHit(int damage, int react, int info, const HitShape& shape);
// Our own Sora is flung away along `dir`, as by a hard hit that costs no health.
void ProxyFlingOurSora(const float (&dir)[4]);
void ProxyOnPeerHeal(int percent, int source);  // the peer healed our player (Cure in range, or an item used on our copy)
void ProxySetMotion(std::uintptr_t actor, int motion);
// Plays `motion` on a mirrored ally as its owner's game does: from the same place (`ownerTime`, NaN = not known: from the start),
// again when its owner does it again, with the same cross-fade. `last` = the motion played last (-1 = none).
void ProxyFollowMotion(std::uintptr_t actor, int motion, float ownerTime, int& last, copy_clock::ClockState& clock);
// The same through a fault guard (an actor of another class, summon_sync.cpp): false = the game's call faulted.
bool ProxySetMotionGuarded(std::uintptr_t actor, int motion);
void ProxyMotionAgain();  // the copy's motion is re-applied from the peer's pose next frame (after a look change)
bool ProxyHasMotion(std::uintptr_t actor, int motion);  // true if the actor's motion set contains it (we never set a motion it lacks: T-pose)
// The clip `motion` would play on this actor now (what actor+0x170 would name), 0 = none.
std::uintptr_t ProxyClipOf(std::uintptr_t actor, int motion);
bool ProxyOurLimitRunning();  // true if our Sora is the one using the game's current Limit (the OBJECT is alive: safety waits)
bool ProxyOurLimitActive();   // our Limit is ACTING (end flag + grace); use for activity, not for object-alive waits
bool ProxyLimitCommand();     // true while our Sora carries out a Limit command (also at start, before the pointer is set)
int ProxyApplyHp(std::uintptr_t actor, int delta, int react);  // applies an HP change without going through our hook  // our own motion changes are not blocked by the motion hook
int ProxyApplyStat(std::uintptr_t actor, int delta, int stat, int react);  // changes any stat (32 = MP), without going through our hook
int ProxyApplyHit(std::uintptr_t actor, int damage, int react);  // applies a hit under the god-mode rules (test settings)
std::uintptr_t ProxyCloneActor();
int PlayerIdOfCopy(std::uintptr_t actor);  // whose copy it is (0-based player id); -1 = no player's copy
// Resource lifetime operations need the retained actor while full menus pause its updates.
std::uintptr_t ProxyResourceCloneActor();
std::uintptr_t ProxyDrivenActor();  // the peer's Sora copy we drive now, if it has Sora's motions; otherwise 0
// Playing solo without the other player (link_watch.cpp): on = no Sora copy spawns from the next room load; off =
// back to co-op, and the copy returns at the next room load.
void ProxySetSolo(bool on);
bool ProxySolo();       // true while playing solo without the other player
bool ProxyEnabled();    // KH2COOP_PUPPET (on by default): the copy spawns beside the party (solo_copy.cpp)
bool ProxyCommandExecuteHooked();  // the command menu's execute step is ours (HookCmdExecute)
bool ProxyRemoveCopy();  // removes the Sora copy from this room now, via the game's fade-out removal; false if there is none
bool ProxyIsFieldPlayer(std::uintptr_t actor);  // a player-class actor that does not belong to a story cutscene
bool ProxyCopyHidden(std::uintptr_t actor);     // a party copy hidden because its player isn't here (PartyCopyShown)
void ProxyPartyCopyBorn(int peerId);           // party_players.cpp: that player's copy was made (again): forget its last motion
int ProxyDriveForm();                         // our Sora's Drive Form (save+0x3524); 0 = none
bool ProxyRevertForm(std::uintptr_t actor);    // ends the form the same way the menu's Revert does
void ProxyDebugTeleport(float x, float y, float z);  // test command: moves our Sora to that spot (y grows downward)
void ProxyDebugMotion(int motion);  // test command motion: the copies play that motion id (-1 = off)
void ProxyDebugItem(int what);  // test command itemuse: our Sora uses item `what & 0xFF`, on player (what >> 8) - 1's copy (0: himself)
void ProxyDebugLowHp(int hp);  // test command lowhp: under god mode, hits leave our Sora at this HP (0 = off)
bool ItemTableHasRow(std::uint16_t id);  // the live item table (exe+0x2A25370) has a row for this id (no game call)
void ProxyDebugDamage(int who, int amount);  // test command: 0 Sora, 1/2 companion slot, 3 Sora copy; applied on its next update         // the Sora copy's actor while alive in this room, else 0

}  // namespace kh2coop
