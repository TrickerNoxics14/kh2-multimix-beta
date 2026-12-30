#pragma once

// The player's airborne word, entity (actor+0x640) + 0x104: 1 while airborne, jump or fall. Only
// bit 0 means airborne: a friend's own Sora can keep junk above it (0xEFACCAF8 standing,
// 0xEFACCAF9 jumping), and a value of 4 also shows up on the ground (meaning unknown).
#include <cstdint>

namespace kh2coop::pose_flags {

inline bool Airborne(std::uint32_t word) { return (word & 1u) != 0; }

}  // namespace kh2coop::pose_flags
