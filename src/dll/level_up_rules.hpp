#pragma once
// What a level-up brings, and the colors of its window. No game calls (tools/test_level_up_rules.cpp).

#include <cstdint>

namespace kh2coop::level_up {

constexpr int kFirst = 2, kLast = 99;
enum Gain : std::uint8_t { kStrength = 1, kMagic = 2, kDefense = 4, kAp = 8, kAllGains = 15 };

struct News {
    std::uint8_t level = 0, gains = 0;
    std::uint16_t ability = 0;
};

// A row of the game's level table is 16 bytes: EXP, then strength, magic, defense, AP, then the ability of each Dream weapon.
// The row before it is the level before. Compared the way the game does it for its own window (exe+0x3ED7D0).
inline News NewsOf(const std::uint8_t* row, int level, unsigned weapon, bool halfMoreAp) {
    const std::uint8_t* before = row - 16;
    const auto ap = [&](const std::uint8_t* r) { return halfMoreAp ? r[7] * 3 / 2 : r[7]; };
    News n;
    n.level = static_cast<std::uint8_t>(level);
    if (row[4] > before[4]) n.gains |= kStrength;
    if (row[5] > before[5]) n.gains |= kMagic;
    if (row[6] > before[6]) n.gains |= kDefense;
    if (ap(row) > ap(before)) n.gains |= kAp;
    if (weapon < 3) n.ability = static_cast<std::uint16_t>(row[8 + weapon * 2] | row[9 + weapon * 2] << 8);
    return n;
}

inline bool Sensible(const News& n) {
    return n.level >= kFirst && n.level <= kLast && n.gains <= kAllGains && (n.gains || n.ability);
}

// The game has a red window (Sora), a blue one (Donald), a green one (Goofy) and a golden one. Players 1 to 3 get theirs from
// it; for 4 to 6 the red one is painted: its picture is grey, the color is in the numbers of its animation.
constexpr std::uint32_t WindowOf(unsigned player) {
    constexpr std::uint32_t of[] = {0, 1, 3};
    return player < 3 ? of[player] : 0;
}

// Low 24 bits: blue, green, red. Fading in, flashing, resting: first the frame, then the words LEVEL UP!
constexpr int kShades = 6;
constexpr std::uint32_t kRed[kShades] = {0x100C50, 0x4030FF, 0x2018A0, 0x28377B, 0xA2DCFF, 0x516EF6};
constexpr std::uint32_t kPainted[][kShades] = {
    {0x500C3C, 0xFF40C0, 0xA01878, 0x7B3868, 0xFFB8F0, 0xF670D0},  // player 4: purple
    {0x082450, 0x3088FF, 0x1048A0, 0x20507B, 0xA2D0FF, 0x40A0F6},  // player 5: orange
    {0x381850, 0xC060FF, 0x7030A0, 0x64407B, 0xE8C8FF, 0xC880F6},  // player 6: pink
};
constexpr bool Painted(unsigned player) { return player >= 3 && player < 6; }

// A color of the red window in the player's. Any other color (the yellow LV.) and the opacity stay.
constexpr std::uint32_t PaintedColor(unsigned player, std::uint32_t color) {
    if (Painted(player))
        for (int i = 0; i < kShades; ++i)
            if ((color & 0xFFFFFF) == kRed[i]) return (color & 0xFF000000) | kPainted[player - 3][i];
    return color;
}

}  // namespace kh2coop::level_up
