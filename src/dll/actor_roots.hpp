#pragma once
// The one walk over every actor that can still hold a file. The game's per-frame reaper (exe+0x3BF300) takes an ended
// actor (+0x120 bit 19) off the ACTIVE list (head exe+0x2A171C8, link +0xA90) onto a DEAD QUEUE (head exe+0x2A171D8, raw
// pointer, same +0xA90 link) and destroys it in the NEXT pass, so for about one frame the actor holds its files (+0x158,
// +0x920..+0x930, ...) while no walk of the active list can see it. A file moved then is not followed, and the destructor
// releases the OLD places.
// Every mod walk that looks for holders goes through this template. The queue is read with a budget, a readable check per
// entry, and a stop on a repeated entry (it is only valid between reaper passes; the reaper's destroy half leaves the head
// on an already destroyed entry). No game access.
#include <cstddef>
#include <cstdint>

namespace kh2coop::actor_roots {

constexpr int kDeadBudget = 64;      // the queue holds the few actors that ended in one frame
constexpr int kActiveSeenMax = 512;  // the largest active budget any caller uses

struct Stats {
    int active = 0;                // actors visited on the active list
    int dead = 0;                  // actors visited on the dead queue
    bool activeTruncated = false;  // the active list had more after the budget
    bool deadTruncated = false;    // the queue had more after kDeadBudget
    bool deadBroken = false;       // the queue walk ended on an unreadable entry or a repeated entry
    bool stopped = false;          // a visit asked to stop
};

// next(actor) = the actor after it (decoded +0xA90 handle, 0 at the end). readable(actor) = the entry can be read (0xD80 bytes).
// visit(actor, onDeadQueue) returns false to stop the whole walk. includeDead = false walks the active list only.
template <class Next, class Readable, class Visit>
Stats WalkActorRoots(std::uint64_t activeHead, std::uint64_t deadHead, bool includeDead, int activeBudget, Next&& next,
                     Readable&& readable, Visit&& visit) {
    Stats st;
    std::uint64_t seen[kActiveSeenMax];  // the active entries, so a queued actor that is also listed (a race) is visited once
    const int seenRoom = deadHead != 0 && includeDead ? (activeBudget < kActiveSeenMax ? activeBudget : kActiveSeenMax) : 0;
    std::uint64_t a = activeHead;
    for (; a != 0 && st.active < activeBudget; a = next(a)) {
        if (st.active < seenRoom) seen[st.active] = a;
        ++st.active;
        if (!visit(a, false)) {
            st.stopped = true;
            return st;
        }
    }
    st.activeTruncated = a != 0;
    if (!includeDead || deadHead == 0) return st;
    std::uint64_t queued[kDeadBudget];
    std::uint64_t d = deadHead;
    int n = 0;
    for (; d != 0 && n < kDeadBudget; d = next(d)) {
        if (!readable(d)) {  // memory gone: end the walk, the caller's log shows the break
            st.deadBroken = true;
            return st;
        }
        bool repeated = false;
        for (int k = 0; k < n && !repeated; ++k) repeated = queued[k] == d;
        if (repeated) {  // a cycle: the queue is not valid (a reaper pass is running)
            st.deadBroken = true;
            return st;
        }
        queued[n++] = d;
        bool listed = false;
        for (int k = 0; k < seenRoom && k < st.active && !listed; ++k) listed = seen[k] == d;
        if (listed) continue;
        ++st.dead;
        if (!visit(d, true)) {
            st.stopped = true;
            return st;
        }
    }
    st.deadTruncated = d != 0;
    return st;
}

}  // namespace kh2coop::actor_roots
