// Where an actor faces: four floats at actor+0x680, which the game reads in one of two ways. Normally they are sin, 0, cos
// and the angle itself. With bit 3 of +0x9B8 the first three are turns around x, y and z instead: the slider's Sora,
// carpets. Whoever writes a heading says so, as the game's own exe+0x3B6560 does. Left standing, the bit makes the sin and
// cos of a friend's heading a tilt of up to 57 degrees: in the Hunny Slider the friends would lie beside their sleds.
#pragma once

#include <cmath>
#include <cstdint>

#include "offsets.hpp"

namespace kh2coop {

inline void WriteHeading(std::uintptr_t actor, float angle) {
    float* const facing = reinterpret_cast<float*>(actor + actor_field::kEntityTransform + 0x40);
    facing[0] = std::sin(angle);
    facing[2] = std::cos(angle);
    facing[3] = angle;
    std::uint32_t& state = *reinterpret_cast<std::uint32_t*>(actor + actor_field::kStateFlags);
    if (state & 8) {
        facing[1] = 0.0f;
        state &= ~8u;
    }
}

}  // namespace kh2coop
