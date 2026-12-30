#pragma once
// The gate of the friend-side ally mirror (world_sync.cpp RefreshAllyMirrors) as a pure function, so each term can be
// logged and tested. Header-only, no windows.h.
#include <cstdint>

#include "freed_actor_rules.hpp"

namespace kh2coop::ally_mirror {

struct GateInputs {
    std::uint32_t packetAgeMs;  // now - the last world packet from the host (0xFFFFFFFF before the first)
    bool sameRoom;              // the host's view room is our room
    bool ownLimit;              // our own Limit runs: our game drives its allies itself
    bool actorInsideExe;        // the party slot holds a real actor
    bool twinFound;             // the host sent a kKindAlly entry with this actor's object id
};

inline constexpr std::uint32_t kPacketFreshMs = 1000;

inline bool Wanted(const GateInputs& g) {
    return g.packetAgeMs < kPacketFreshMs && g.sameRoom && !g.ownLimit && g.actorInsideExe && g.twinFound;
}

// The first failing term, in the order packet, room, limit, actor, twin; "ok" when the mirror is wanted.
inline const char* WhyNot(const GateInputs& g) {
    if (!(g.packetAgeMs < kPacketFreshMs)) return "packet";
    if (!g.sameRoom) return "room";
    if (g.ownLimit) return "limit";
    if (!g.actorInsideExe) return "actor";
    if (!g.twinFound) return "twin";
    return "ok";
}

// A pointer read from the game's ally table (exe+0x2A239B0) that can be an actor. The game's objects are not confined
// to the exe's first 48 MB: with the 64 MB file heap (heap_grow.cpp) the actors sit up to 2 GB above the exe (the
// handle table's reach: 64 slots of 32 MB), for example exe+0x7EB4B30. A test such as `a < exe + 0x3000000` refuses
// every one of them, so the host would send no companions and the friend would mirror none. Null, below the exe, 2 GB
// or more above it and unaligned pointers are refused.
inline constexpr std::uintptr_t kActorReachBytes = 0x80000000;
inline bool ActorPointerPlausible(std::uintptr_t p, std::uintptr_t exe) {
    return p > exe && p - exe < kActorReachBytes && (p & 7) == 0;
}

// The game has run its removal on this body: its files may be gone already, though the party slot and the body's own
// numbers stay as they were for some frames. Game Over does it with the room still loaded, so the room test passes too,
// and an ability started on such a Donald reads his freed action table (crash at exe+0x3CA743). Bit 28 alone is not
// enough: the teardown a moment later (exe+0x3B45C0) takes it away again and sets bit 19.
inline constexpr bool BodyRemoved(std::uint32_t flags120) { return freed_actor::IsDying(flags120); }

// The part of an actor that the mirror reads and writes (offsets up to 0xBA4: kActorVelVec 0xB98 + 12 bytes).
inline constexpr std::uintptr_t kActorSpanBytes = 0x1000;

// A plausible pointer (ActorPointerPlausible) is not yet a readable one: a garbage cell inside the 2 GB reach would fault
// on the first plain read of actor + kActorObjDef, every frame. IsGameActor (world_sync.cpp) asks VirtualQuery about the
// actor's whole span and keeps a per-pointer cache of the pointers that passed (a pointer is queried again only when it is
// not cached, that is when the cell value changed). These are the values the memory-info answer must have (winnt.h
// MEM_COMMIT 0x1000, PAGE_NOACCESS 0x01, PAGE_GUARD 0x100, PAGE_READONLY 0x02, PAGE_READWRITE 0x04, PAGE_WRITECOPY 0x08,
// PAGE_EXECUTE_READ 0x20, PAGE_EXECUTE_READWRITE 0x40, PAGE_EXECUTE_WRITECOPY 0x80).
inline bool RegionReadable(std::uint32_t state, std::uint32_t protect) {
    constexpr std::uint32_t kCommit = 0x1000, kNoAccess = 0x01, kGuard = 0x100, kReadable = 0x02 | 0x04 | 0x08 | 0x20 | 0x40 | 0x80;
    return state == kCommit && (protect & (kNoAccess | kGuard)) == 0 && (protect & kReadable) != 0;
}

// The queried region starts at regionBase, is regionSize bytes long; the actor span [p, p + kActorSpanBytes) must lie in it.
inline bool SpanInRegion(std::uintptr_t p, std::uintptr_t regionBase, std::uintptr_t regionSize) {
    return p >= regionBase && p - regionBase <= regionSize && regionSize - (p - regionBase) >= kActorSpanBytes;
}

}  // namespace kh2coop::ally_mirror
