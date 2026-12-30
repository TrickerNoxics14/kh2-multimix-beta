// Diagnostics for a hit storm on a friend's copy with no Limit: the pure rules, no game access.
//
// A friend's copy of Sora can be hit many times a second for many seconds with no Limit and no protected owner, while
// the host logs no such hits; the replica boss's hit window looks stuck on. That is not proven, so this file only
// DECIDES WHAT TO LOG (nothing here changes a hit):
//  - Tally / TallyNote / TallyPoll: one summary per one-second window of hits on a tracked copy with 30+ hits in it,
//    carrying the attacker's motion, the clock's first / last value (a clock that does not move for a whole second
//    while hits keep coming is a frozen hit window), the nearest / farthest attacker-victim distance and the attack
//    record bytes.
//  - Judge: a one-word verdict for the line.
//  - ProtectionNames / OwnerLogDue: the owner's own can't-be-hit states, logged when they change (and every 5 s while
//    one is on).
#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace kh2coop::storm_origin {

constexpr unsigned kStormHits = 30;            // hits in one window that make it a storm second (same as copy_clock::kStormHitsPerWindow)
constexpr std::uint64_t kWindowMs = 1000;
constexpr float kContactRadius = 150.0f;       // chaos25b: the copies stood 70-90 units from the boss while hit
constexpr float kFrozenClockSpan = 2.0f;       // a motion clock that moved under 2 frames in a second of 60 fps hits is not running
constexpr std::uint64_t kOwnerRepeatMs = 5000;

// Horizontal distance (x, z) between two positions (three floats each); -1 when one is missing.
inline float Distance2D(const float* a, const float* b) {
    if (!a || !b) return -1.0f;
    const float dx = a[0] - b[0], dz = a[2] - b[2];
    return std::sqrt(dx * dx + dz * dz);
}

struct HitSample {
    int attackerMotion = -1;     // attacker +0x180
    float attackerClock = -1.0f; // attacker +0x19C
    std::uint8_t attackRec13 = 0, attackRec14 = 0;  // the attack record's bytes +0x13 / +0x14
    float distance = -1.0f;      // attacker to victim
    int victimMotion = -1;       // victim +0x180 (the old trace called this 'motion')
    int kind = -1;               // hit kind (+0x27)
};

struct Summary {
    unsigned hits = 0;
    int attackerMotion = -1;     // of the last hit
    unsigned motionChanges = 0;  // how often the attacker's motion differed from the hit before
    float clockFirst = -1.0f, clockLast = -1.0f, clockMin = 0.0f, clockMax = 0.0f;
    float distMin = -1.0f, distMax = -1.0f;
    std::uint8_t attackRec13 = 0, attackRec14 = 0;
    int victimMotion = -1;
    int kind = -1;
    bool contact = false;        // the nearest distance is within kContactRadius
    bool clockFrozen = false;    // one motion all second and its clock moved less than kFrozenClockSpan
};

struct Tally {
    std::uint64_t windowStart = 0;
    Summary cur;
};

enum class Verdict : unsigned { Far = 0, NearClockRuns, FrozenWindowNear, FrozenWindowFar };

inline Verdict Judge(const Summary& s) {
    if (s.clockFrozen) return s.contact ? Verdict::FrozenWindowNear : Verdict::FrozenWindowFar;
    return s.contact ? Verdict::NearClockRuns : Verdict::Far;
}
inline const char* VerdictText(Verdict v) {
    switch (v) {
        case Verdict::NearClockRuns: return "near the attacker, its clock runs (a real multi-hit attack, or a contact hit window)";
        case Verdict::FrozenWindowNear: return "near the attacker, its motion clock is frozen (the hit window never ends)";
        case Verdict::FrozenWindowFar: return "far from the attacker, its motion clock is frozen";
        default: return "far from the attacker";
    }
}

inline void Finish(Summary& s) {
    s.contact = s.distMin >= 0.0f && s.distMin <= kContactRadius;
    s.clockFrozen = s.hits >= 2 && s.motionChanges == 0 && s.clockFirst >= 0.0f && (s.clockMax - s.clockMin) < kFrozenClockSpan;
}

inline void Add(Summary& s, const HitSample& h) {
    if (s.hits == 0) {
        s.clockFirst = s.clockMin = s.clockMax = h.attackerClock;
        s.distMin = s.distMax = h.distance;
    } else {
        if (h.attackerMotion != s.attackerMotion) ++s.motionChanges;
        if (h.attackerClock < s.clockMin) s.clockMin = h.attackerClock;
        if (h.attackerClock > s.clockMax) s.clockMax = h.attackerClock;
        if (h.distance >= 0.0f && (s.distMin < 0.0f || h.distance < s.distMin)) s.distMin = h.distance;
        if (h.distance > s.distMax) s.distMax = h.distance;
    }
    ++s.hits;
    s.attackerMotion = h.attackerMotion;
    s.clockLast = h.attackerClock;
    s.attackRec13 = h.attackRec13;
    s.attackRec14 = h.attackRec14;
    s.victimMotion = h.victimMotion;
    s.kind = h.kind;
}

// Closes the open window when it has ended; true (and `out` filled) when it was a storm second.
inline bool Close(Tally& t, std::uint64_t nowMs, Summary& out) {
    if (t.windowStart == 0 || nowMs < t.windowStart + kWindowMs) return false;
    const bool storm = t.cur.hits >= kStormHits;
    if (storm) {
        out = t.cur;
        Finish(out);
    }
    t.cur = Summary {};
    t.windowStart = 0;
    return storm;
}

// A hit on the tracked copy at `nowMs`. True when this hit closed a storm second (written to `out`).
inline bool TallyNote(Tally& t, std::uint64_t nowMs, const HitSample& h, Summary& out) {
    const bool storm = Close(t, nowMs, out);
    if (t.windowStart == 0) t.windowStart = nowMs;
    Add(t.cur, h);
    return storm;
}

// Time passing without a hit: closes the last window of an ended storm.
inline bool TallyPoll(Tally& t, std::uint64_t nowMs, Summary& out) { return Close(t, nowMs, out); }

// ---- the owner's can't-be-hit states (mirrors puppet.cpp kProtect* bits) ----
constexpr unsigned kBit9B8 = 1, kBitFlags = 2, kBitLimit126 = 4, kBitTimer = 8, kBitGame = 16;

inline void ProtectionNames(unsigned bits, char* buf, std::size_t n) {
    if (!buf || n == 0) return;
    buf[0] = 0;
    if (bits == 0) {
        std::snprintf(buf, n, "none");
        return;
    }
    std::size_t len = 0;
    auto add = [&](const char* name) {
        const int w = std::snprintf(buf + len, n - len, "%s%s", len ? ", " : "", name);
        if (w > 0) len = (len + static_cast<std::size_t>(w) < n) ? len + static_cast<std::size_t>(w) : n - 1;
    };
    if (bits & kBit9B8) add("+0x9B8 bit 2");
    if (bits & kBitFlags) add("can't-be-hit state");
    if (bits & kBitLimit126) add("+0x126 bit 0 (Limit)");
    if (bits & kBitTimer) add("invincibility timer");
    if (bits & kBitGame) add("the game's player protection check");
}

struct OwnerGate {
    unsigned bits = 0;
    std::uint64_t lastMs = 0;
};

// True when the owner's protection bits changed since the last sample (a line is due), or an unchanged non-zero set was
// last logged 5 s ago (a reminder, so a stuck state shows as a steady line, not one).
inline bool OwnerLogDue(OwnerGate& g, unsigned bits, std::uint64_t nowMs) {
    const bool changed = bits != g.bits;
    const bool remind = bits != 0 && !changed && nowMs >= g.lastMs + kOwnerRepeatMs;
    if (changed || remind) {
        g.bits = bits;
        g.lastMs = nowMs;
        return true;
    }
    return false;
}

}  // namespace kh2coop::storm_origin
