// Where an ally's animation stands in the host's game (pure, no game; tools/test_ally_moves_rules.cpp).
#pragma once

#include <cstdint>
#include <limits>

#include "copy_clock.hpp"

namespace kh2coop::ally_moves {

constexpr int kKept = 32;  // half a second at 60 fps

// One frame of one ally: the animation, and the place in it as copy_clock::ClipTimeline gives it.
struct Clip {
    std::uint32_t at = 0;  // the host's clock, ms
    std::int32_t motion = -1;
    float time = 0.0f;
};

struct Track {
    std::uint32_t objectId = 0;
    int count = 0;
    Clip kept[kKept];  // newest last

    void Add(const Clip& c) {
        if (count && static_cast<std::int32_t>(c.at - kept[count - 1].at) <= 0) return;  // late or twice
        if (count == kKept) {
            for (int i = 1; i < kKept; ++i) kept[i - 1] = kept[i];
            --count;
        }
        kept[count++] = c;
    }

    // The place in `motion` at `at`. NaN: not known (another motion then, or nothing heard for a while).
    float TimeAt(std::int32_t motion, std::uint32_t at) const {
        constexpr float unknown = std::numeric_limits<float>::quiet_NaN();
        int i = count - 1;
        while (i >= 0 && static_cast<std::int32_t>(at - kept[i].at) < 0) --i;
        const Clip* from = i >= 0 ? &kept[i] : nullptr;
        const Clip* to = i + 1 < count ? &kept[i + 1] : nullptr;
        if (from && static_cast<std::int32_t>(at - from->at) > 500) return unknown;
        if (from && from->motion == motion) {
            const int since = static_cast<int>(at - from->at);
            if (!to) return copy_clock::AgedTime(from->time, since);
            return copy_clock::ExpectedMotionTime(from->motion, from->time, to->motion, to->time, since, static_cast<int>(to->at - from->at));
        }
        return to && to->motion == motion ? to->time : unknown;
    }
};

// An animation that the script of a shown ability started by itself, until the host's picture shows it too.
struct OwnClip {
    int motion = -1;  // -1: none
    std::uint64_t until = 0;

    void Started(int m, std::uint64_t now) {
        motion = m;
        until = now + 250;
    }

    // True: leave it alone this frame. False: follow the host again, from `last` (-1: start the host's anew).
    bool Stays(int playing, float time, int hostMotion, float hostTime, std::uint64_t now, int& last, copy_clock::ClockState& clock) {
        if (motion < 0) return false;
        if (playing == motion) {
            // (a longer time: the host's picture still shows the cast before this one)
            const bool same = hostMotion == motion && !(hostTime > time + 12.0f);
            if (!same && now < until) return true;
            if (same) clock = {};
            last = hostMotion == motion ? motion : -1;
        }
        motion = -1;
        return false;
    }
};

}  // namespace kh2coop::ally_moves
