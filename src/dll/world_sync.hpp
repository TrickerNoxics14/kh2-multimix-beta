#pragma once
// World sync (N3): the host sends its companions and enemies; the friend mirrors
// its companions and checks that its own enemies match the host's (see world_sync.cpp).

#include <cstdint>

#include "entity_id_rules.hpp"
#include "friend_limbo_rules.hpp"

namespace kh2coop {

void HostWorldInit(bool host);                      // called from NetLinkInit once the role is known
void HostWorldSetRole(bool host);                   // title screen only: sets the role, resets the world state, forwards to the sub-modules
void HostWorldOnPacket(const char* buf, int n);     // a "KH2W" packet from the peer
void HostWorldOnClaim(const char* buf, int n);      // a "KH2E" hit claim from the friend (handled on the host)
void HostWorldOnParts(const char* buf, int n);      // a "KH2h" packet: the host's part bosses' part HPs (friend side)
void HostWorldOnEntityMade(const char* buf, int n);  // a "KH20" packet: the host made this entity by a factory or a script (friend side)
void HostWorldFrame();
void HostWorldOnPeerRestart(unsigned playerId);  // that player's game is a new one: drop its old state
void HostWorldAfterUpdate(std::uintptr_t actor);    // called by the entity update hook after the game's own update
bool HostWorldSkipAi(std::uintptr_t actor);         // friend AI hook: true = this companion is driven locally
// friend: our companion mirroring the host's; host: our companion acting as a friend's Limit partner (forPeer >= 0:
// that player's borrow only); or 0
std::uintptr_t HostWorldMirroredCompanion(std::uint32_t objId, int forPeer = -1);
void HostWorldForgetPartyBody(std::uintptr_t actor);  // the game removes a party body (exe+0x3D6770): drop our entries of it
void HostWorldOurLimitPartner(std::uintptr_t actor);  // friend: our Limit played the partner's role on this companion
bool HostWorldSkipsBrain(std::uintptr_t actor);     // one-brain flag (world_mirror.cpp): true for the friend's bound enemy
// Guest: whom the host's enemy our `actor` copies goes for: global player ID + 1 (0 = neither/not bound/not known).
int HostWorldHostTargetOf(std::uintptr_t actor);
// One-brain replay (world_mirror.cpp). Host: the number we give this tracked enemy (0 = not tracked) and our room
// instance. Friend: our live enemy bound to that host enemy, from that host room instance (0 = none).
std::uint16_t HostWorldNetIdOf(std::uintptr_t actor, std::uint16_t* instance);
std::uintptr_t HostWorldBoundActor(std::uint16_t hostNetId, std::uint16_t hostInstance);
// Friend: the host's number (and room instance) that our live enemy is bound to (0 = none). Host: our live enemy
// with that number in our current room instance (0 = none). Used by reaction sync (reaction_sync.cpp).
std::uint16_t HostWorldBoundTo(std::uintptr_t actor, std::uint16_t* hostInstance);
std::uintptr_t HostWorldHostActor(std::uint16_t netId, std::uint16_t instance);
// Does the host's game run this body for everybody (enemies, field objects, story_helper_rules.hpp)? Reads the actor.
bool HostWorldRuns(std::uintptr_t actor);
std::uint16_t HostWorldSpawnSerial(std::uintptr_t actor);  // the serial of the spawn record it came from (0 = none)
bool HostWorldBlocksMotion(std::uintptr_t actor, int motion);   // motion hook: true = only our own motion changes are applied
// Friend: a hit on our own Sora that our game sees now only shows; the host's game sends the one that counts.
bool HostWorldSendsOurHits(std::uintptr_t actor);
bool HostWorldBlocksDamage(std::uintptr_t actor, int damage, int react);  // stat hook: true = ignore the local HP loss (the host owns HP)
// Friend: a hit on `enemy` that takes no HP but counts (land_rules::TouchCounts): the host makes it land too.
struct HitDetails;
void HostWorldClaimTouch(std::uintptr_t enemy, const HitDetails& details, bool ownSwing);
// Stat hook, a boss part's HP (stat 1-5, its sheet entry): true = drop the local loss (the host's part; claimed).
bool HostWorldBlocksPartDamage(std::uintptr_t actor, int part, int damage, int react);
void HostWorldAttackerRecorded(std::uintptr_t enemy, std::uintptr_t attacker);  // RecordAttacker hook: records the attacker of this hit
void HostWorldDebugBossHp(int hp);  // KH2COOP_DEBUG test (tools/debug_cmd.py bosshp): sets every boss's HP to hp

// Used by spawn_sync.cpp on the friend side.
struct HostEnemy {
    std::uint16_t serial;
    std::uint32_t objId;
    float pos[3];  // current position in the host's game
    float angle;            // facing in the host's game (see HostWorldHostUnmatched)
    entity_id::EntityNetId id;  // its identity (see HostWorldHostUnmatched): serial = the host's net key for origin 1
    std::uint16_t netKey;       // the host's number for it: a new one each time its game brings it back (the id stays)
    std::int32_t arg[2];        // script-made ones: the numbers its maker gave it (HostWorldMadeFor)
};
bool HostWorldOn();                            // world sync is on (KH2COOP_WORLD_SYNC): its frame update runs the companion retry
bool HostWorldHostPresent();                   // friend: true when the host's world data is recent and for our room
std::uint32_t WorldRoomInstance();                // our room instance counter (changes after every finished load)
std::uint32_t HostWorldEpoch();                // new value whenever our room or the host's room instance changes
// The host's enemies and field objects (no HP) that came from a spawn record and are not dead.
int HostWorldHostEnemies(HostEnemy* out, int max);
// The host's objects with no spawn record (a script or game code created them) that none of ours matches after a short wait:
// nothing in our game can bind to them (one brain: only the host's boss script creates Luxord's cards).
int HostWorldHostUnmatched(HostEnemy* out, int max);
bool HostWorldListsMade(std::uint16_t serial);  // the host still lists its own-made enemy of this number (HostEnemy.id), alive
// Friend: called right after we create this actor for the host's object netId (spawn_sync.cpp): bind it to that object only.
void HostWorldMadeFor(std::uintptr_t actor, const entity_id::EntityNetId& id, const std::int32_t (&arg)[2]);
// Friend: a script of maker's just created this actor (world_census.cpp's factory hook). If our copy of a host enemy made it,
// its brain stays off from the start (the host's twin does the thinking).
void HostWorldScriptMade(std::uintptr_t actor, std::uintptr_t maker);

// Data for the diagnostic panel (diag_hud.cpp). Host: enemies it sends and the parts in its last frame; friend: the host's
// enemies it knows, our enemies, how many of ours copy a host enemy, and the age of the newest host world packet.
struct WorldDiag {
    bool on, host;
    int hostEnemies, ourEnemies, bound;
    int partsLastFrame;
    std::uint32_t hostPacketAgeMs;  // friend only (0xFFFFFFFF = no packet yet)
};
void HostWorldDiag(WorldDiag& out);

// The inputs of the game's ready-to-free test of a friend-table actor (companion_sync.cpp's FRIEND LIMBO probe). Reads
// only; false when a read faulted. parent = the actor it is attached to (0 = none); records = its effect records, newest first.
bool HostWorldReadFreeTest(std::uintptr_t actor, friend_limbo::View& out, std::uintptr_t& parent, char (&records)[200]);
// What the actor is attached to (+0x6A0), 0 none or unreadable.
std::uintptr_t ActorAttachedParent(std::uintptr_t actor);

}  // namespace kh2coop

