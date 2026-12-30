#pragma once

#include <cstdint>
// Enemy spawning shared between linked games (implemented in spawn_sync.cpp). Active together with WORLD_SYNC
// unless SPAWN_SYNC=0.

namespace kh2coop {

void SpawnShareInit(bool host);     // called by HostWorldInit when world sync is enabled
void SpawnShareSetRole(bool host);  // the role changed while co-op was off
void SpawnShareFrame();             // called from OnFrame on the game thread; writes the periodic status line
bool SpawnShareFactoryOk();         // the actor factory's code bytes were as expected at start (used by stand_in.cpp)
// Entity identity v2 (world_sync.cpp): the group number (low byte) of the group that holds this spawn record, found by
// scanning the room's group table; entity_id::kGroupEntryUnknown (0xFF) when none does.
std::uint8_t SpawnShareGroupOfRecord(std::uintptr_t record);
// Friend: our room files have a spawn record of this serial and object (in that group; 0xFF = any) to make the host's enemy from.
bool SpawnShareHasRecord(std::uint16_t serial, std::uint32_t objId, std::uint8_t groupEntry);
// Loads an object's files the way spawn sharing does (waits while they would move files in use). 0: loaded,
// 1: on their way (ask again next frame), 2: late, or no trusted loader (spawn sync off or its bytes didn't match),
// 3: not asked for yet (held, our form's end settling, or another file load under way): ask again next frame.
// fresh: a new ask, its wait starts now (an earlier request for the object is forgotten).
// askGroup: -1 = the game's own ask (the object type's group); an explicit group above the Drive files in use for a
// friend's summon stand-in kept through our Drive Form (the floor BlockingFile tests against is then that group).
int SpawnShareNeedFiles(std::uint32_t objId, std::uint64_t graceFrames, bool fresh, int askGroup = -1);
// Our Drive Form or summon changed under 1.5 s ago: the game is about to lay the Drive area out again, so no load goes
// out (the hold NeedFiles uses). form_look.cpp's asks wait on it too.
bool SpawnOwnAreaSettling();
// Friend, one brain: true when the actor factory call returning to exe+callSite comes from one of the game's own crowd
// spawners while the host's world is here: the factory hook then makes nothing (the host's crowd comes over as copies).
bool SpawnShareHoldsCrowdMake(std::uintptr_t callSite);
// Debug command 'body': create this object next to the puppet copy. Flag bits on the id: 0x10000 puts back the player
// pointers the new body overwrites, 0x20000 makes it a cutscene actor, 0x40000 places it by our Sora instead. Logs which
// globals the body changed.
void SpawnShareDebugBody(int objId);
// Debug command 'spawn': load the object's files, then create `count` of it in front of our Sora.
void SpawnShareDebugSpawn(int objId, int count);
// Debug command 'battle': keep the game's forced battle state on (Limits without enemies), or
// give it back.
bool SpawnShareBattleTest();  // the forced battle state is on
void SpawnShareDebugBattle(bool on);
// Debug command 'faulttest <0|1|2>': provoke a fault under our __try on the game thread (0: a read of ours,
// 1: inside a game leaf function, 2: inside a game function that has a stack frame).
void SpawnShareDebugFault(int mode);

}  // namespace kh2coop
