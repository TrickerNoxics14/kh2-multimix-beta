#pragma once

#include <cstdint>

// When the corner map gives way to the enemy's HP bar, which stands in the same place (corner_map.cpp).
namespace kh2coop::corner_map {

constexpr std::uint64_t kBackAfterMs = 1000;  // the bar goes and comes with every new target: the map waits it out

class Room {
public:
    // Every frame the game wants to draw the map: true = leave it out.
    bool Taken(bool barUp, std::uint64_t nowMs) {
        if (barUp) {
            seen_ = true;
            lastBar_ = nowMs;
        } else if (seen_ && nowMs - lastBar_ >= kBackAfterMs) {
            seen_ = false;
        }
        return seen_;
    }

private:
    bool seen_ = false;
    std::uint64_t lastBar_ = 0;
};

}  // namespace kh2coop::corner_map
