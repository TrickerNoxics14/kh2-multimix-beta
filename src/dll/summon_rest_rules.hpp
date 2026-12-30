#pragma once
// The wait after a summon before anyone in the party may call the next one (with a Summon gauge each, one would always
// be out). Every game counts by itself: all of them see a summon leave. No game calls here.
#include <cstdint>

namespace kh2coop::summon_rest {

inline constexpr int kSeconds = 60;

struct Rest {
    std::uint32_t since = 0;
    bool was = false, on = false;
};

// One frame. `out`: somebody's summon is out. `shared`: another player is in the party. True while everyone waits.
constexpr bool Step(Rest& r, bool out, bool shared, std::uint32_t now, int seconds) {
    if (r.was && !out) {
        r.since = now;
        r.on = true;
    }
    r.was = out;
    if (out || !shared || seconds <= 0 || now - r.since >= static_cast<std::uint32_t>(seconds) * 1000u) r.on = false;
    return r.on;
}

}  // namespace kh2coop::summon_rest
