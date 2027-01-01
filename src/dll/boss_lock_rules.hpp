// The boss lock table (what each "boss" currently chases), pure rules, no game.
//
// aggro.cpp keeps one lock per boss: which player it goes for, when that was picked and a strike hold (the player a boss
// just hit is kept for a while). A Twin Lords fight has 17 live "B_" actors (the magic objects B_AL100_FIRE / B_AL100_ICE
// count as bosses), so a small table that recycles by age would evict the most stable lock (the real boss, with its strike
// hold), re-pick every object every frame, and keep a dead boss's lock until its address is reused (the new actor inherits
// its player id and hold). So there are 32 slots: a match refreshes lastUsed, a miss takes an empty slot, then a slot
// whose actor is gone, then the least recently used slot that holds no strike, and only then (every slot held and alive)
// the least recently used held one.
#pragma once
#include <cstdint>

namespace kh2coop::boss_lock {

constexpr unsigned kSlots = 32;

struct Lock {
    std::uintptr_t who = 0;
    std::uint64_t lockedAt = 0;   // when the player was picked or changed (the 4 s stick rule)
    std::uint64_t stickUntil = 0; // strike hold: the player the boss just hit stays its player until then
    std::uint64_t lastUsed = 0;   // last time the boss asked for its lock (LRU)
    std::uint64_t awaySince = 0;  // since when another player is the better pick
    int playerId = 0;
};

// Shots that hang on a boss are flung round when he turns to another player. He waits for them, but not for ever:
// Roxas throws several waves in a row.
constexpr std::uint64_t kShotsWaitMs = 10000;
inline bool WaitsForShots(Lock& l, std::uint64_t now, bool shotsOut) {
    if (l.awaySince == 0) l.awaySince = now;
    return shotsOut && now - l.awaySince < kShotsWaitMs;
}

struct Table {
    Lock locks[kSlots];
    std::uint64_t lastPurge = 0;
};

// How Take found its slot (for the log line and the counters).
enum class Why { Empty, Dead, LeastRecent, HeldEvicted };

// The lock of `who`, or nullptr. A hit refreshes lastUsed.
inline Lock* Find(Table& t, std::uintptr_t who, std::uint64_t now) {
    if (who == 0) return nullptr;
    for (Lock& l : t.locks)
        if (l.who == who) {
            l.lastUsed = now;
            return &l;
        }
    return nullptr;
}

inline void Reset(Lock& l, std::uintptr_t who, std::uint64_t now) {
    l = Lock{};
    l.who = who;
    l.lockedAt = now;
    l.lastUsed = now;
}

// A fresh, clean lock for `who` (the caller sets player and side). `isLive(addr)` is asked only when the table is full. `victim`
// (optional) receives a copy of the lock that was overwritten (all zero for an empty slot).
template <class IsLive>
Lock* Take(Table& t, std::uintptr_t who, std::uint64_t now, IsLive isLive, Why* why, Lock* victim = nullptr) {
    Lock* pick = nullptr;
    Why reason = Why::Empty;
    for (Lock& l : t.locks)
        if (l.who == 0) {
            pick = &l;
            break;
        }
    if (!pick) {
        for (Lock& l : t.locks)
            if (!isLive(l.who) && (!pick || l.lastUsed < pick->lastUsed)) pick = &l;
        reason = Why::Dead;
    }
    if (!pick) {
        for (Lock& l : t.locks)
            if (l.stickUntil <= now && (!pick || l.lastUsed < pick->lastUsed)) pick = &l;
        reason = Why::LeastRecent;
    }
    if (!pick) {
        pick = &t.locks[0];
        for (Lock& l : t.locks)
            if (l.lastUsed < pick->lastUsed) pick = &l;
        reason = Why::HeldEvicted;
    }
    if (victim) *victim = *pick;
    Reset(*pick, who, now);
    if (why) *why = reason;
    return pick;
}

// Frees the locks whose actor is gone, at most once per `intervalMs`. Returns how many it freed.
template <class IsLive>
unsigned PurgeDead(Table& t, std::uint64_t now, std::uint64_t intervalMs, IsLive isLive) {
    if (now - t.lastPurge < intervalMs) return 0;
    t.lastPurge = now;
    unsigned freed = 0;
    for (Lock& l : t.locks)
        if (l.who != 0 && !isLive(l.who)) {
            l = Lock{};
            ++freed;
        }
    return freed;
}

// The first 8 evictions of a live lock get a log line, then one per 100.
constexpr bool ShouldLogEviction(unsigned n) { return n >= 1 && (n <= 8 || n % 100 == 0); }

}  // namespace kh2coop::boss_lock
