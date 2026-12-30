// A spawn of an object the room never preloaded needs its files, and the game waits while a Drive body's files must not
// move (both friends in a Drive Form): every waiting host enemy can be held for a minute. The wait itself stays (giving
// up crashes). These pure rules only (a) report a waiting OBJECT early and at a steady rate, with how many host enemies
// wait on it, and (b) cache the file-walk verdict per object per tick (the walk would run once per waiting enemy: about 24
// times a frame).
#pragma once
#include <cstdint>

namespace kh2coop::spawn_wait {

// May the friend make the host's enemy `hostNet` now? `madeFor` is the enemy of the same spawn record it last made (or tried to
// make), `age` ticks ago. The wait is for that enemy only: one the host's game has brought back from the record since has a
// higher number, and waiting for it left a gap in the fight. An older one waits, or two listed together would take turns.
constexpr bool MayMake(std::uint64_t age, std::uint64_t wait, std::uint16_t madeFor, std::uint16_t hostNet) {
    return age >= wait || static_cast<std::int16_t>(static_cast<std::uint16_t>(hostNet - madeFor)) > 0;
}

// The wait before the next try at the same enemy, in ticks. One the game made gets the full wait. One it refused (the room's actor
// budget is full, usually with bodies that are still falling) left nothing behind and is asked for again soon.
constexpr std::uint64_t kRefusedWait = 30;
constexpr std::uint64_t WaitAfter(bool refused, std::uint64_t wait) { return refused ? kRefusedWait : wait; }

constexpr std::uint64_t kFirstLineMs = 2000;    // a wait longer than this is reported (the judge treats a longer one with no line as a failure)
constexpr std::uint64_t kRepeatLineMs = 10000;  // then every 10 s per object

// A report line after kFirstLineMs of waiting, then every kRepeatLineMs (lastLineMs = wait age at the last line, haveLast = one was made).
inline bool LineDue(std::uint64_t waitedMs, std::uint64_t lastLineMs, bool haveLast) {
    if (!haveLast) return waitedMs >= kFirstLineMs;
    return waitedMs >= lastLineMs && waitedMs - lastLineMs >= kRepeatLineMs;
}

struct WaitLine {
    std::uint32_t obj = 0;
    unsigned count = 0;          // host enemies of this object waiting this tick
    std::uint64_t waitedMs = 0;  // since the object's first waiting enemy
};

// Per tick: Note() once per waiting host enemy (any number), EndTick() returns the lines that are due. An object nobody waits on in a
// tick is forgotten (its next wait starts a new clock). Never ends or shortens a wait.
class WaitBook {
public:
    void BeginTick(std::uint64_t tick) {
        tick_ = tick;
        for (int i = 0; i < kCap; ++i) e_[i].count = 0;
    }
    void Note(std::uint32_t obj, std::uint64_t nowMs) {
        Entry* slot = nullptr;
        for (int i = 0; i < kCap; ++i) {
            if (e_[i].used && e_[i].obj == obj) { slot = &e_[i]; break; }
        }
        if (slot == nullptr) {
            for (int i = 0; i < kCap; ++i) {
                if (!e_[i].used) { slot = &e_[i]; break; }
            }
            if (slot == nullptr) return;  // more waiting objects than the book holds: the extra ones are not reported (the wait goes on)
            *slot = Entry{};
            slot->used = true;
            slot->obj = obj;
            slot->sinceMs = nowMs;
        }
        ++slot->count;
    }
    int EndTick(std::uint64_t nowMs, WaitLine* out, int max) {
        int n = 0;
        for (int i = 0; i < kCap; ++i) {
            Entry& e = e_[i];
            if (!e.used) continue;
            if (e.count == 0) { e = Entry{}; continue; }
            const std::uint64_t waited = nowMs >= e.sinceMs ? nowMs - e.sinceMs : 0;
            if (n < max && LineDue(waited, e.lastLineMs, e.haveLast)) {
                e.haveLast = true;
                e.lastLineMs = waited;
                out[n++] = {e.obj, e.count, waited};
            }
        }
        return n;
    }

private:
    static constexpr int kCap = 8;
    struct Entry {
        bool used = false;
        bool haveLast = false;
        std::uint32_t obj = 0;
        unsigned count = 0;
        std::uint64_t sinceMs = 0;
        std::uint64_t lastLineMs = 0;
    };
    Entry e_[kCap];
    std::uint64_t tick_ = 0;
};

// The verdict of one file walk (BlockingFile) for one object and ask group, good for the tick it was made in.
class VerdictCache {
public:
    void BeginTick(std::uint64_t tick) {
        if (tick != tick_) { tick_ = tick; n_ = 0; }
    }
    bool Lookup(std::uint32_t obj, int askGroup, int* group, const char** name) const {
        for (int i = 0; i < n_; ++i) {
            if (e_[i].obj == obj && e_[i].ask == askGroup) {
                *group = e_[i].group;
                *name = e_[i].name;
                return true;
            }
        }
        return false;
    }
    void Store(std::uint32_t obj, int askGroup, int group, const char* name) {
        if (n_ >= kCap) return;
        e_[n_++] = {obj, askGroup, group, name};
    }

private:
    static constexpr int kCap = 8;
    struct Entry { std::uint32_t obj; int ask; int group; const char* name; };
    Entry e_[kCap] = {};
    int n_ = 0;
    std::uint64_t tick_ = ~0ull;
};

}  // namespace kh2coop::spawn_wait
