// The pure rules of the PC-load note in the look logs (no game access).
// When another process takes a lot of the PC's free commit, every wait that ends on the loader (the copies' hold, our
// Drive wait, the summon's ask, the look reads) stretches. The DLL cannot tell a slow disk from a hang by looking at
// its own loader state (that would be circular), so the note uses a signal the loader does not feed: how far the PC's
// free commit fell below its own 10-minute high mark. It only writes log lines; no wait changes.
#pragma once

namespace kh2coop::load_pressure {

constexpr unsigned long long kWindowMs = 600000ULL;   // the high mark is the best free commit of the last 10 minutes
constexpr unsigned long long kNoteGapMs = 10000ULL;   // one stored sample per 10 s: 64 slots hold more than the window
constexpr unsigned long long kLogGapMs = 30000ULL;    // at most one note line per 30 s
constexpr unsigned long long kSlowReadMs = 2000ULL;   // a look read / hold this long is worth a note
constexpr long long kPressureMb = 3000;               // a fall this big below the high mark is 'the PC is under pressure'
constexpr unsigned kRing = 64;

struct Tracker {
    unsigned long long at[kRing]{};
    unsigned mb[kRing]{};
    unsigned count = 0;   // stored samples (up to kRing)
    unsigned next = 0;    // slot written next
    unsigned long long lastNote = 0;
    bool any = false;

    // freeMb == 0 means 'unreadable': nothing is stored.
    void Note(unsigned long long nowMs, unsigned freeMb) {
        if (freeMb == 0) return;
        if (any && nowMs - lastNote < kNoteGapMs) return;
        at[next] = nowMs;
        mb[next] = freeMb;
        next = (next + 1) % kRing;
        if (count < kRing) ++count;
        lastNote = nowMs;
        any = true;
    }
    // How many MB the free commit now (freeMb) lies below the highest stored value of the last kWindowMs; 0 when it does not,
    // or when the value is unreadable.
    long long DropMb(unsigned long long nowMs, unsigned freeMb) const {
        if (freeMb == 0) return 0;
        unsigned high = 0;
        for (unsigned i = 0; i < count; ++i) {
            if (nowMs >= at[i] && nowMs - at[i] <= kWindowMs && mb[i] > high) high = mb[i];
        }
        return high > freeMb ? static_cast<long long>(high) - static_cast<long long>(freeMb) : 0;
    }
};

inline bool Pressured(long long dropMb) { return dropMb >= kPressureMb; }
inline bool SlowRead(unsigned long long ms) { return ms >= kSlowReadMs; }
// One note line per kLogGapMs.
inline bool LogDue(bool loggedBefore, unsigned long long lastLogMs, unsigned long long nowMs) {
    return !loggedBefore || nowMs - lastLogMs >= kLogGapMs;
}
// The look's file state at the give-up differs from the state when it was asked: files were read, or let go again (chaos25o
// 0x435d: 0x6 at the ask, 0x1 at the give-up, after our own Drive layout). 0 = no ask state recorded: no claim.
// The 0x100 bit is RequireLookFiles' own "second Keyblade files not all in yet" flag: never part of the body state.
inline unsigned BodyState(unsigned state) { return state & ~0x100u; }
inline bool StateMoved(unsigned stateAtAsk, unsigned stateNow) { return BodyState(stateAtAsk) != 0 && BodyState(stateAtAsk) != BodyState(stateNow); }

}  // namespace kh2coop::load_pressure
