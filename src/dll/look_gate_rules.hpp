// The pure rules of the own-Limit gate that holds a peer's look ask (form_look.cpp OwnLimitBlocksAsk). No game access.
#pragma once
#include <cstdint>

#include "ai_follow.hpp"

namespace kh2coop::look_gate {

struct State {
    std::uint64_t waitSince = 0;  // tick the current wait episode began (0 = none)
    std::uint64_t lastAsk = 0;    // tick of the last ask that reached the gate
    std::uint32_t obj = 0;        // the object whose ask began the episode
    bool gaveUp = false;          // the 45 s cap passed: the ask goes out anyway
    unsigned episodes = 0;
};

enum class Act { Open, OpenedAfterWait, Wait, WaitStarted, GaveUp };
struct Result {
    Act act = Act::Open;
    std::uint64_t waited = 0;  // ms since the episode began (OpenedAfterWait / GaveUp)
    bool staleReset = false;   // a leftover episode of an earlier Limit was dropped first
};

// An episode nobody asked into for this long ended without anyone telling the gate (the look was dropped by a path that does
// not call AbandonLook: copy gone, room change). A live episode is asked into every frame, so a gap this long means it is over.
constexpr std::uint64_t kStaleGapMs = 10000;

// The 500 ms settle after the Limit's end is ONE clock for both looks (`ranAt`, the last tick our Limit was seen
// running). Each look keeps its own episode (waitSince / lastAsk / obj / gaveUp / episodes): a look that never asked
// during the Limit would otherwise have ranAt 0, skip the settle and ask the instant `running` went false, which crashes.
inline Result Ask(State& s, std::uint64_t& ranAt, std::uint64_t now, bool running, std::uint32_t obj, bool dropStale = true) {
    Result r;
    if (dropStale && s.waitSince && s.lastAsk && now - s.lastAsk > kStaleGapMs) {
        // A leftover of an earlier Limit. Kept, its age (> 45 s) would make the NEXT Limit's wait expire at once: the look
        // files would be asked under a running Limit (a crash at exe+0x41C75D).
        s.waitSince = 0;
        s.gaveUp = false;
        r.staleReset = true;
    }
    if (running) ranAt = now;
    const bool settling = !running && ranAt && !ai_follow::SettleOver(now - ranAt);
    if (!ai_follow::LookAskMustWait(running, settling)) {
        if (s.waitSince && !s.gaveUp) {
            r.act = Act::OpenedAfterWait;
            r.waited = now - s.waitSince;
        }
        s.waitSince = 0;
        s.gaveUp = false;
        s.lastAsk = now;
        return r;
    }
    if (s.gaveUp) {
        r.act = Act::Open;
        s.lastAsk = now;
        return r;
    }
    if (!s.waitSince) {
        s.waitSince = now;
        s.obj = obj;
        ++s.episodes;
        r.act = Act::WaitStarted;
        s.lastAsk = now;
        return r;
    }
    if (ai_follow::WaitExpired(now - s.waitSince)) {
        s.gaveUp = true;
        r.act = Act::GaveUp;
        r.waited = now - s.waitSince;
        s.lastAsk = now;
        return r;
    }
    r.act = Act::Wait;
    s.lastAsk = now;
    return r;
}


// What a look-keyed drop found.
struct Dropped {
    bool deferred = false;       // an episode was open and the files had not been asked anyway: the look was deferred and then lost
    std::uint32_t obj = 0;       // the object the EPISODE began for (not the caller's current one)
    std::uint64_t waited = 0;    // ms the episode lasted
};

// The look that owns `s` was dropped. Keyed by the LOOK (its own State), not by an object: the pick has already replaced the look's
// requested object by the base one when the peer's Drive ends (endur60a 07:01:48: episode 0x95d, requestedObject 0x54), so the old
// obj compare against it never matched and no outcome line was written. Closes the episode either way.
inline Dropped AbandonLook(State& s, std::uint64_t now) {
    Dropped d;
    if (!s.waitSince) return d;
    d.obj = s.obj;
    d.waited = now - s.waitSince;
    d.deferred = !s.gaveUp;
    s.waitSince = 0;
    s.gaveUp = false;
    return d;
}

// The pick-time rule: a look with an open episode for `epObj` now wants `newObj` (the peer left or changed its form): the deferred
// look is over.
inline bool ShouldAbandon(bool episodeOpen, std::uint32_t epObj, std::uint32_t newObj) { return episodeOpen && epObj != newObj; }
inline bool ShouldAbandon(const State& s, std::uint32_t newObj) { return ShouldAbandon(s.waitSince != 0, s.obj, newObj); }

}  // namespace kh2coop::look_gate
