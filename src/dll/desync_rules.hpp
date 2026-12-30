#pragma once
// Desync rules for the desync log: domains, tolerances, episode tracker,
// line limiter and the exact line format. Header-only, no windows.h.
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace kh2coop::desync {

enum class Domain : std::uint8_t {
    Room, Story, Chest, KeyItems, Stock, EnemySet, EnemyHp, EnemyPos,
    EnemyMotion, CopyPose, CopyForm, Reaction, Scene, Mission, Ally, Link, Count
};

inline const char* Name(Domain d) {
    switch (d) {
        case Domain::Room: return "room";
        case Domain::Story: return "story";
        case Domain::Chest: return "chest";
        case Domain::KeyItems: return "key";
        case Domain::Stock: return "stock";
        case Domain::EnemySet: return "enemy_set";
        case Domain::EnemyHp: return "enemy_hp";
        case Domain::EnemyPos: return "enemy_pos";
        case Domain::EnemyMotion: return "enemy_motion";
        case Domain::CopyPose: return "copy_pose";
        case Domain::CopyForm: return "copy_form";
        case Domain::Reaction: return "rc";
        case Domain::Scene: return "scene";
        case Domain::Mission: return "mission";
        case Domain::Ally: return "ally";
        case Domain::Link: return "link";
        default: return "unknown";
    }
}

struct Tolerance {
    double abs;
    std::uint32_t graceMs;
};

// Initial values; calibrated in Task 11.
inline Tolerance TolOf(Domain d) {
    switch (d) {
        case Domain::Room: return {0, 5000};
        case Domain::Story:
        case Domain::Chest:
        case Domain::KeyItems:
        case Domain::Stock: return {0, 3000};
        case Domain::EnemySet: return {0, 1500};
        case Domain::EnemyHp: return {0, 500};
        // Read before this frame's write: a boss's leap (Axel's 208) carries our body ahead of the host's place for that one
        // step, and is put back before it is drawn. Such a leap lasts up to 0.7 s; a body that never follows lasts longer.
        case Domain::EnemyPos: return {120, 1000};
        case Domain::EnemyMotion: return {0, 300};
        case Domain::CopyPose: return {150, 300};
        case Domain::CopyForm: return {0, 600};
        case Domain::Reaction: return {0, 2000};
        case Domain::Scene: return {0, 1000};
        case Domain::Mission: return {0, 1000};
        case Domain::Ally: return {150, 500};
        case Domain::Link: return {0, 0};
        default: return {0, 1000};
    }
}

inline bool Beyond(Domain d, double ours, double theirs) {
    return std::fabs(ours - theirs) > TolOf(d).abs;
}

// A player's copy is drawn a frame or two behind its pose: in a flying minigame (17,000 units a second, more than a pose's
// own speed can say) one frame alone is 280 units. `step`: how far the pose went from the one before it.
inline bool CopyPlaceDiffers(double apart, double step) { return apart > TolOf(Domain::CopyPose).abs + 2.0 * step; }

// A friend plays its own hit's reaction (predicted, -1 = none) ahead of the host's and waits up to waitMs for it: that is
// meant, not a difference. A motion still wrong after the wait, or any other motion, is one.
inline bool EnemyMotionDiffers(int ours, int theirs, int predicted, std::uint64_t waitedMs, std::uint64_t waitMs) {
    if (predicted >= 0 && ours == predicted && waitedMs <= waitMs) return false;
    return Beyond(Domain::EnemyMotion, ours, theirs);
}

// FNV-1a over the domain byte, then the key text.
inline std::uint32_t KeyOf(Domain d, const char* key) {
    std::uint32_t h = 2166136261u;
    h = (h ^ static_cast<std::uint8_t>(d)) * 16777619u;
    if (key)
        for (const char* p = key; *p; ++p) h = (h ^ static_cast<std::uint8_t>(*p)) * 16777619u;
    return h;
}

// Open differences, up to 256. Reports each episode once after its grace time.
constexpr std::uint64_t kUnseenMs = 1000;

class Tracker {
public:
    bool Observe(std::uint32_t key, Domain d, bool differs, std::uint64_t nowMs,
                 std::uint32_t roomInstance, std::uint32_t& ageMsOut) {
        ageMsOut = 0;
        int found = -1;
        for (int i = 0; i < kCap; ++i)
            if (e_[i].used && e_[i].key == key) { found = i; break; }
        if (!differs) {
            if (found >= 0) e_[found].used = false;
            return false;
        }
        // Not looked at for a while (pause, menu, load, caller gone): that time was never compared, so start over.
        const std::uint64_t unseen = TolOf(d).graceMs > kUnseenMs ? TolOf(d).graceMs : kUnseenMs;
        if (found >= 0 && nowMs > e_[found].seenMs + unseen) {
            e_[found].used = false;
            found = -1;
        }
        if (found >= 0 && e_[found].instance != roomInstance) {
            e_[found].used = false;  // room changed: close without reporting
            return false;
        }
        if (found < 0) {
            int slot = -1;
            for (int i = 0; i < kCap; ++i)
                if (!e_[i].used) { slot = i; break; }
            if (slot < 0) {  // full: recycle the oldest already-reported entry, else the oldest one
                slot = 0;
                for (int i = 1; i < kCap; ++i) {
                    const bool better = (e_[i].reported != e_[slot].reported) ? e_[i].reported
                                                                              : e_[i].openedMs < e_[slot].openedMs;
                    if (better) slot = i;
                }
            }
            e_[slot] = {key, nowMs, nowMs, roomInstance, true, false};
            found = slot;
        }
        Entry& e = e_[found];
        e.seenMs = nowMs;
        if (e.reported) return false;
        std::uint64_t age = nowMs >= e.openedMs ? nowMs - e.openedMs : 0;
        if (age < TolOf(d).graceMs) return false;
        e.reported = true;
        ageMsOut = static_cast<std::uint32_t>(age);
        return true;
    }

private:
    static constexpr int kCap = 256;
    struct Entry {
        std::uint32_t key = 0;
        std::uint64_t openedMs = 0;
        std::uint64_t seenMs = 0;
        std::uint32_t instance = 0;
        bool used = false;
        bool reported = false;
    };
    Entry e_[kCap];
};

// One line per key per second, at most 40 lines per second overall.
class Limiter {
public:
    bool Allow(std::uint32_t key, std::uint64_t nowMs, std::uint32_t& heldBackOut) {
        heldBackOut = 0;
        int found = -1;
        for (int i = 0; i < kKeys; ++i)
            if (k_[i].used && k_[i].key == key) { found = i; break; }
        if (found >= 0 && nowMs < k_[found].lastMs + 1000) {
            ++k_[found].held;
            return false;
        }
        int n = 0;
        for (int i = 0; i < kCap; ++i)
            if (stamp_[i].used && nowMs < stamp_[i].ms + 1000) ++n;
        if (n >= kCap) {
            ++dropped_;
            return false;
        }
        if (found < 0) {
            for (int i = 0; i < kKeys; ++i)
                if (!k_[i].used) { found = i; break; }
            if (found < 0) {
                found = 0;
                for (int i = 1; i < kKeys; ++i)
                    if (k_[i].lastMs < k_[found].lastMs) found = i;
            }
            k_[found] = {key, 0, 0, true};
        }
        heldBackOut = k_[found].held;
        k_[found].held = 0;
        k_[found].lastMs = nowMs;
        int slot = 0;  // reuse an expired stamp, else the oldest
        for (int i = 0; i < kCap; ++i) {
            if (!stamp_[i].used || nowMs >= stamp_[i].ms + 1000) { slot = i; break; }
            if (stamp_[i].ms < stamp_[slot].ms) slot = i;
        }
        stamp_[slot] = {nowMs, true};
        return true;
    }

    // True once per second when the global cap dropped lines.
    bool SummaryDue(std::uint64_t nowMs, std::uint32_t& droppedOut) {
        droppedOut = 0;
        if (dropped_ == 0) return false;
        if (hasSummary_ && nowMs < lastSummaryMs_ + 1000) return false;
        droppedOut = dropped_;
        dropped_ = 0;
        hasSummary_ = true;
        lastSummaryMs_ = nowMs;
        return true;
    }

private:
    static constexpr int kKeys = 32;
    static constexpr int kCap = 40;
    struct KeyEntry {
        std::uint32_t key = 0;
        std::uint64_t lastMs = 0;
        std::uint32_t held = 0;
        bool used = false;
    };
    struct Stamp {
        std::uint64_t ms = 0;
        bool used = false;
    };
    KeyEntry k_[kKeys];
    Stamp stamp_[kCap];
    std::uint32_t dropped_ = 0;
    std::uint64_t lastSummaryMs_ = 0;
    bool hasSummary_ = false;
};

struct Line {
    std::uint64_t frame;
    std::uint8_t world, room, door;
    Domain what;
    const char* key;
    const char* ours;
    const char* theirs;
    int owner;  // player id, 0 = host
    std::uint32_t ageMs;
    std::uint32_t heldBack;
};

// Copies a token into out (always NUL-terminated, cut to fit), replacing space, tab, CR, LF and '=' with '_'
// so a desync line stays one parseable line.
inline void SanitizeToken(char* out, std::size_t cap, const char* in) {
    if (!out || cap == 0) return;
    std::size_t n = 0;
    if (in)
        for (; in[n] && n + 1 < cap; ++n) {
            const char c = in[n];
            out[n] = (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '=') ? '_' : c;
        }
    out[n] = 0;
}

// Always NUL-terminated; returns the length written (excluding the NUL).
inline int Format(char* out, std::size_t cap, const Line& l) {
    if (!out || cap == 0) return 0;
    char own[16];
    if (l.owner == 0) std::snprintf(own, sizeof own, "P1(host)");
    else std::snprintf(own, sizeof own, "P%d", l.owner + 1);
    char more[24] = "";
    if (l.heldBack) std::snprintf(more, sizeof more, " (+%u more)", static_cast<unsigned>(l.heldBack));
    int n = std::snprintf(out, cap,
                          "desync: f=%llu room=%02X,%02X,%02X what=%s key=%s ours=%s theirs=%s owner=%s age=%u%s",
                          static_cast<unsigned long long>(l.frame), static_cast<unsigned>(l.world),
                          static_cast<unsigned>(l.room), static_cast<unsigned>(l.door), Name(l.what),
                          l.key ? l.key : "", l.ours ? l.ours : "", l.theirs ? l.theirs : "", own,
                          static_cast<unsigned>(l.ageMs), more);
    if (n < 0) { out[0] = 0; return 0; }
    return n >= static_cast<int>(cap) ? static_cast<int>(cap) - 1 : n;
}

}  // namespace kh2coop::desync
