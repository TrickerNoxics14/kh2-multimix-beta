// Range checks for numbers read from a friend's packet before they reach a game call or a game struct (pure, no game; tested
// by tools/test_packet_checks.cpp).
//
// The class: a handler checked the packet's version, build and sender, then used its floats and ints as they came. A NaN or a
// 1e30 pose written into an actor's transform, a heal of 2 billion HP, a NEW GAME difficulty of 200 written into the screen's
// state, a heal source the game has no row for. A friend's game is trusted to be ours, but a bad build, a torn datagram or
// a hostile peer would put those numbers on the wire, and the game's own code does not defend against them.
#pragma once
#include <cmath>
#include <cstdint>

namespace kh2coop::packet_checks {

// The same bounds world_sync.cpp's IsPlausibleEntry uses: the ship fight of the last world runs past z 115,000.
constexpr float kMaxCoord = 1000000.0f;
constexpr float kMaxAngle = 100.0f;
constexpr float kMaxClipTime = 1000000.0f;
constexpr float kMaxShapeFloat = 10000.0f;  // a hit's direction, speed and push

constexpr int kStatHp = 0, kStatMp = 32;      // the stat ids of the game's apply-stat call that a companion gain may carry
constexpr int kMaxGainAmount = 9999;
// The apply-stat call's reaction/flag argument: only 0 and 1 are seen, but a caller passes a char flag
// (OnStatDeltaApplied) and the game's own range is not proven, so the bound is a loose sanity range (a signed char up to a
// 16-bit value): it drops garbage such as 0x7FFFFFFF without risking a real hit or gain.
constexpr int kMinReaction = -128;
constexpr int kMaxReaction = 0xFFFF;
constexpr int kMaxHitDamage = 99999;
constexpr int kMaxHealPercent = 100;
constexpr int kHealSourceMin = 1, kHealSourceMax = 4;  // Cure, item, save point, an item's MP part (puppet.cpp kHeal*)
constexpr std::uint32_t kMaxDifficulty = 3;            // Beginner, Standard, Proud, Critical
constexpr std::uint64_t kQueuedEntryMaxAgeMs = 5000;   // a queued peer hit or heal older than this belonged to another moment

// Finite and |v| <= limit (NaN and both infinities fail).
inline bool FiniteWithin(float v, float limit) { return std::isfinite(v) && std::fabs(v) <= limit; }

inline bool AllFiniteWithin(const float* v, int n, float limit) {
    for (int i = 0; i < n; ++i)
        if (!FiniteWithin(v[i], limit)) return false;
    return true;
}

inline bool IntWithin(long long v, long long lo, long long hi) { return v >= lo && v <= hi; }

inline bool PositionOk(const float (&xyz)[3]) { return AllFiniteWithin(xyz, 3, kMaxCoord); }
inline bool YawOk(float yaw) { return FiniteWithin(yaw, kMaxAngle); }
inline bool ClipTimeOk(float t) { return FiniteWithin(t, kMaxClipTime); }

// Our own pose before it goes out. Some scenes put a Sora on the map that never plays a motion: its clock is whatever its
// memory held. The friend drops a pose with such a number, so for the whole scene, and 3 s into it for everything that
// asks who is here, we would be gone for him. What only describes the motion becomes 0; false = the place itself is no
// place, so there is no Sora to show.
inline bool CleanOwnPose(float (&pos)[3], float& yaw, float& clipTime) {
    if (!YawOk(yaw)) yaw = 0.0f;
    if (!ClipTimeOk(clipTime)) clipTime = 0.0f;
    if (PositionOk(pos)) return true;
    pos[0] = pos[1] = pos[2] = 0.0f;
    return false;
}

// A companion's gain a friend forwards to the host (companion_sync.cpp GainPacket).
inline bool GainOk(int stat, int amount, int reaction) {
    return (stat == kStatHp || stat == kStatMp) && IntWithin(amount, 1, kMaxGainAmount) && IntWithin(reaction, kMinReaction, kMaxReaction);
}

// The NEW GAME difficulty the leader sends (party_save.cpp); the game's screen has four rows.
inline bool DifficultyOk(std::uint32_t d) { return d <= kMaxDifficulty; }
// What the leader sends for the difficulty its game holds: the value, or Standard (1) when the game holds none of the four
// (a byte-wide cast of 257 used to turn it into 1 by accident, 256 into 0).
constexpr std::uint32_t kStandardDifficulty = 1;
inline std::uint8_t DifficultyToSend(std::uint32_t gameValue) {
    return static_cast<std::uint8_t>(DifficultyOk(gameValue) ? gameValue : kStandardDifficulty);
}

// A peer's heal: the percent to apply (cut to 100), or 0 when the heal is not one our senders make.
inline int HealPercentChecked(int percent, int source) {
    if (percent <= 0 || !IntWithin(source, kHealSourceMin, kHealSourceMax)) return 0;
    return percent < kMaxHealPercent ? percent : kMaxHealPercent;
}

// A peer's hit: the damage to apply (cut to kMaxHitDamage), 0 for none.
inline int HitDamageChecked(int damage) { return damage <= 0 ? 0 : (damage < kMaxHitDamage ? damage : kMaxHitDamage); }
inline bool HitReactionOk(int react) { return IntWithin(react, kMinReaction, kMaxReaction); }
inline bool ShapeOk(const float (&dir)[4], float speed, const float (&push)[2]) {
    return AllFiniteWithin(dir, 4, kMaxShapeFloat) && FiniteWithin(speed, kMaxShapeFloat) && AllFiniteWithin(push, 2, kMaxShapeFloat);
}

// Whether a queued peer hit or heal that arrived at `arrivedMs` may still be applied at `nowMs` (a clock that went backwards
// counts as fresh).
inline bool QueuedEntryFresh(std::uint64_t arrivedMs, std::uint64_t nowMs) {
    return nowMs < arrivedMs || nowMs - arrivedMs <= kQueuedEntryMaxAgeMs;
}

}  // namespace kh2coop::packet_checks
