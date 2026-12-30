// The friend's acceptance rules for the host's "KH2W" world packet (src/dll/world_sync.cpp).
// Pure functions: sizes and numbers in, a yes/no out.
//
// Everything in a packet is the sender's word. The counts are u8 and the expected size was once computed in int/size_t
// mixed arithmetic: with allyCount > entryTotal the "enemy entries" count went negative, wrapped, and a short packet
// passed the length check (the entry loop then read past its end). The size is now computed in size_t after the
// counts were checked.
#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace kh2coop::world_packet_rules {

// Largest value accepted for a spawn position or a motion clock (the same bound as a WireEntry position).
constexpr float kMaxCoord = 1000000.0f;

// True when a packet of n bytes is exactly a header, entryTotal entries and one spawn block per entry after the
// companions. entryTotal above entryCap, or more companions than entries, is never valid.
inline bool PacketSizeOk(std::size_t n, std::size_t headerSize, std::uint32_t entryTotal, std::uint32_t allyCount, std::size_t entrySize,
    std::size_t spawnSize, std::uint32_t entryCap) {
    if (entryTotal > entryCap || allyCount > entryTotal) return false;
    const std::size_t foes = static_cast<std::size_t>(entryTotal) - allyCount;
    return n == headerSize + static_cast<std::size_t>(entryTotal) * entrySize + foes * spawnSize;
}

// What the friend takes from an enemy entry's spawn block: each number only when it is finite and within +-kMaxCoord (a +Inf
// clock was once written to the actor's motion clock).
// A bad number costs only itself, never the entry. The entry's place, motion and health are checked on their own
// (IsPlausibleEntry). A motionless prop (F_EX000 in arena 04/06, mot -1) has no motion clock and the host sends whatever float
// sits in that field: when the whole entry was dropped for it, the friend would never receive the prop and
// would hide its own copy.
struct SpawnBlockUse {
    bool spawnPoint;  // the point where it first appeared (binding by spawn spot)
    bool clock;       // its motion clock (FollowHostClock)
};
inline SpawnBlockUse JudgeSpawnBlock(const float xyz[3], float animTime) {
    bool point = true;
    for (int i = 0; i < 3; ++i) {
        if (!std::isfinite(xyz[i]) || std::fabs(xyz[i]) > kMaxCoord) point = false;
    }
    return {point, std::isfinite(animTime) && std::fabs(animTime) <= kMaxCoord};
}

}  // namespace kh2coop::world_packet_rules
