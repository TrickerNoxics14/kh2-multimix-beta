#pragma once
// Status block rules (wire v10). Header-only, no windows.h.
// The status block ("KH2j", kRxStatus) carries what a player owns about THEIR OWN Sora that the pose does not: level,
// Drive gauge, Drive Form, Anti Form, summon and Limit state, equipped gear ids, Lucky Lucky, the full body object id, the
// three sheet numbers (strength, magic, defense) and what the damage routine reads of the Sora that is hit (GuardStats).
// Sent every 250 ms and at once on a change (unreliable: the next one replaces it).
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "reliable_rules.hpp"

namespace kh2coop::status {

constexpr std::uint32_t kStatusTag = 0x6A32484B;  // "KH2j"; avatar_link.cpp's kRxStatus must equal it
constexpr std::uint64_t kPeriodMs = 250;
constexpr float kMaxCopySpeed = 4000.0f;  // game units per second: faster than this between two of our positions is a warp, not a run
constexpr std::uint32_t kMaxVelDtMs = 200;  // a velocity from two positions further apart in time than this is no velocity

#pragma pack(push, 1)
// What the game's damage routine (exe+0x3C12F0) reads of the character that is hit, at the offsets of its stat sheet. A
// player's copy shares the host's own sheet, so the host fills these in for a hit on a friend (enemy_scale.cpp).
struct GuardStats {
    std::int32_t hp, hpMax;            // +0x00, +0x04
    std::int32_t powerCap, powerFloor; // +0x1A0, +0x1A4: bounds of (attack - defense)
    std::uint8_t resist[7];            // +0x1A8: percent taken per element (6), then of everything
    std::uint8_t lowHpDefense;         // +0x204: extra defense at a quarter of the HP or less
    float lowHpRatio;                  // +0x248: at this part of the HP or less the routine takes its reduced percentage
};

struct StatusBlock {
    std::uint32_t magic;  // == kRxStatus
    std::uint16_t version;
    std::uint32_t build;
    std::uint16_t statusSeq;  // per-sender counter (wraps); a receiver keeps the newest by reliable::SeqNewer
    std::uint8_t level, form, antiForm, summon, limit, lucky;
    std::uint32_t body;  // the full 32-bit body object id (0x54 Sora, 0x602 the die ...)
    std::int32_t driveCur, driveMax;
    std::uint16_t weapon, armor, accessory;
    std::int16_t strength, magicStat, defense;  // the sheet numbers exe+0x3C12F0 reads for OUR Sora (magicStat: `magic` is the tag above)
    GuardStats guard;
};
#pragma pack(pop)
static_assert(sizeof(StatusBlock) == 70, "the status block's wire size (both games must agree)");

// The last status of a player as the receiver holds it.
struct PeerStatus {
    std::uint8_t level, form, antiForm, summon, limit, lucky;
    std::uint32_t body;
    std::int32_t driveCur, driveMax;
    std::uint16_t weapon, armor, accessory;
    std::int16_t strength, magic, defense;
    GuardStats guard;
    std::uint16_t statusSeq;
    std::uint64_t recvMs;
};

constexpr std::size_t kGuardSheetBytes = 0x270;  // the damage routine reads nothing of the sheet past its owner's handle (+0x268)
constexpr std::size_t kSheetDefenseOff = 0x18C;

inline GuardStats ReadGuard(const unsigned char* sheet) {
    GuardStats g{};
    std::memcpy(&g.hp, sheet, 8);
    std::memcpy(&g.powerCap, sheet + 0x1A0, 8);
    std::memcpy(g.resist, sheet + 0x1A8, sizeof(g.resist));
    g.lowHpDefense = sheet[0x204];
    std::memcpy(&g.lowHpRatio, sheet + 0x248, 4);
    return g;
}

// False for numbers no game sends: such a status leaves the hit as the game made it.
inline bool GuardUsable(const GuardStats& g) {
    return g.hpMax > 0 && g.hpMax <= 100000 && g.hp >= 0 && g.hp <= g.hpMax && g.powerCap >= g.powerFloor && g.powerCap > 0 &&
           g.lowHpRatio >= 0.0f && g.lowHpRatio <= 1.0f;
}

inline void WriteGuard(unsigned char* sheet, const GuardStats& g, std::int16_t defense) {
    std::memcpy(sheet, &g.hp, 8);
    std::memcpy(sheet + kSheetDefenseOff, &defense, 2);
    std::memcpy(sheet + 0x1A0, &g.powerCap, 8);
    std::memcpy(sheet + 0x1A8, g.resist, sizeof(g.resist));
    sheet[0x204] = g.lowHpDefense;
    std::memcpy(sheet + 0x248, &g.lowHpRatio, 4);
}

constexpr std::size_t kSheetStrengthOff = 0x188, kSheetMagicOff = 0x18A;

// The two numbers of the one who hits, over a copy of a sheet; false for numbers no game sends (nothing is written).
inline bool WriteBlow(unsigned char* sheet, std::int16_t strength, std::int16_t magic) {
    if (strength < 0 || strength > 999 || magic < 0 || magic > 999) return false;
    std::memcpy(sheet + kSheetStrengthOff, &strength, 2);
    std::memcpy(sheet + kSheetMagicOff, &magic, 2);
    return true;
}

// Any field except the header (magic, version, build) and the counter.
inline bool Differs(const StatusBlock& a, const StatusBlock& b) {
    constexpr std::size_t kFrom = offsetof(StatusBlock, level);
    return std::memcmp(reinterpret_cast<const unsigned char*>(&a) + kFrom, reinterpret_cast<const unsigned char*>(&b) + kFrom,
                       sizeof(StatusBlock) - kFrom) != 0;
}

inline bool SendDue(std::uint64_t nowMs, std::uint64_t lastSentMs, bool changed) {
    return changed || nowMs - lastSentMs >= kPeriodMs;
}

// True when `seq` is newer than the newest one seen (or none was seen yet).
inline bool Newer(std::uint16_t seq, std::uint16_t newest, bool haveNewest) {
    return !haveNewest || reliable::SeqNewer(seq, newest);
}

// out = (cur - prev) * 1000 / dtMs, game units per second, from our own last two positions (copy independent: no actor field
// is read). False and out zeroed when the two positions are no usable pair (dt 0 or over kMaxVelDtMs) or when the implied speed
// is over kMaxCopySpeed (an in-room warp: a boss warp, a Limit warp; it sends no velocity).
inline bool VelFromPositions(const float prev[3], const float cur[3], std::uint32_t dtMs, float out[3]) {
    if (dtMs == 0 || dtMs > kMaxVelDtMs) {
        out[0] = out[1] = out[2] = 0.0f;
        return false;
    }
    for (int i = 0; i < 3; ++i) out[i] = (cur[i] - prev[i]) * 1000.0f / static_cast<float>(dtMs);
    if (out[0] * out[0] + out[1] * out[1] + out[2] * out[2] > kMaxCopySpeed * kMaxCopySpeed) {
        out[0] = out[1] = out[2] = 0.0f;
        return false;
    }
    return true;
}

}  // namespace kh2coop::status
