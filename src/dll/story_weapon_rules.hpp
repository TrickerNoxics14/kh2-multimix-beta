#pragma once
// In Roxas's prologue the Keyblade is the story's, not the player's (pure rule).
// The story hands Roxas his weapon itself (Kingdom Key-like 41, the Struggle weapon 502, the Dream weapon 43 at 0x848).
// A friend's own-gear put-back (own_gear.cpp) would equip the friend's kept Keyblade over the host's save's one, so the
// friend wears another weapon than the host's story weapon, and the keep would write the story weapon into the friend's
// per-look file. While this is true the weapon slot is left alone by both: not put back, not kept.
// Twilight Town's story flags are the save's world-2 bitset from 0x800: 0x800 TT_START_1 is the first prologue flag, 0x893
// TT_701_END_L the end of Roxas's days (Sora wakes up: prologue_skip.cpp uses the same two).
#include <cstdint>

namespace kh2coop::story_weapon {

constexpr unsigned kFirstFlag = 0x800;  // the first of Twilight Town's flags (bit 0 of the 0x20-byte bitset)
constexpr unsigned kStartFlag = 0x800;  // TT_START_1: Roxas's days have begun
constexpr unsigned kEndFlag = 0x893;    // TT_701_END_L: Sora's story starts

constexpr bool Bit(const std::uint8_t* tt, unsigned flag) {
    return ((tt[(flag - kFirstFlag) / 8] >> ((flag - kFirstFlag) % 8)) & 1) != 0;
}

// `tt`: the 0x20-byte Twilight Town flag bitset of the save in memory.
constexpr bool WeaponIsStoryForced(const std::uint8_t* tt) {
    return Bit(tt, kStartFlag) && !Bit(tt, kEndFlag);
}

}  // namespace kh2coop::story_weapon
