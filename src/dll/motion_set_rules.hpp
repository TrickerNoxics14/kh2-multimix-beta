// Which of a boss's movements the friend's copy plays (world_sync.cpp). Pure rules, tested by tools/test_motion_set_rules.cpp.
//
// A motion number alone does not say which movement is meant: a script can put a second motion set before the main one
// (trap_obj_motion_hook, 1/75) and take it away again (1/76), and the same number means another movement in each. The host
// sends both as offsets from the main set: where the second set lies, and which clip plays now.
#pragma once
#include <cstdint>

namespace kh2coop::motion_sets {

constexpr std::int32_t kNone = 0;
constexpr std::int32_t kElsewhere = INT32_MIN;  // not in the main set's file: nothing the other game could find

// What we did to our copy's second set. The host's word counts for as long as ours is its copy, also when our own script
// had put one there before that (the Groundshaker's entrance); let go of, ours gets its own back.
struct SecondSet {
    bool changed = false;
    std::int32_t was = kNone;    // ours, before the first change
    std::int32_t wrote = kNone;  // what we put there last
};

// True when `write` must be put on our copy. hostKnown = ours is bound and the host's record is there.
inline bool FollowSecondSet(SecondSet& s, std::int32_t ours, bool hostKnown, std::int32_t host, std::int32_t& write) {
    if (hostKnown && host != kElsewhere) {
        if (ours == host || ours == kElsewhere) return false;
        if (!s.changed) s.was = ours;
        s.changed = true;
        s.wrote = write = host;
        return true;
    }
    if (!s.changed) return false;
    s.changed = false;
    if (ours != s.wrote || ours == s.was) return false;  // somebody else changed it since
    write = s.was;
    return true;
}

// The same number, another clip: ours is started again, once for each such pair. A short difference is only the moment
// between the host's switch and its next motion, or a motion that waits for the running one.
constexpr std::uint64_t kClipWaitMs = 100;
struct Clip {
    int motion = -1;
    std::int32_t host = kNone;
    std::uint64_t since = 0;
    bool tried = false;
};

inline bool RestartClip(Clip& c, int motion, std::int32_t host, std::int32_t ours, std::uint64_t now) {
    if (host == kNone || host == kElsewhere || ours == kNone || ours == kElsewhere || ours == host) {
        c = {};
        return false;
    }
    if (c.motion != motion || c.host != host) c = {motion, host, now, false};
    if (c.tried || now - c.since < kClipWaitMs) return false;
    c.tried = true;
    return true;
}

}  // namespace kh2coop::motion_sets
