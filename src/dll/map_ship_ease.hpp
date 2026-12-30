// How the other players' ships follow their formation places on the World Map (map_ships.cpp): each eases toward its
// place and the host ship's heading, every place with its own lag. Pure code: tools/test_map_ship_ease.cpp.
#pragma once

#include <cmath>

namespace kh2coop {

constexpr float kShipSnap = 3000.0f;  // further from its place than this (the map entered, a jump): put there at once
constexpr float kShipLag[] = {0.15f, 0.20f, 0.28f, 0.34f, 0.40f};  // seconds, per formation place

struct ShipPose {
    float x, y, z, angle;  // angle in radians
};

inline void ShipEase(ShipPose& at, const ShipPose& target, float seconds, unsigned place) {
    constexpr float kTurn = 6.2831853f;
    const float dx = target.x - at.x, dy = target.y - at.y, dz = target.z - at.z;
    if (!(dx * dx + dy * dy + dz * dz <= kShipSnap * kShipSnap) || !std::isfinite(at.angle)) {
        at = target;
        return;
    }
    const float lag = kShipLag[place % (sizeof(kShipLag) / sizeof(kShipLag[0]))];
    const float k = seconds > 0.0f ? 1.0f - std::exp(-seconds / lag) : 0.0f;
    at.x += dx * k;
    at.y += dy * k;
    at.z += dz * k;
    at.angle = std::remainder(at.angle + std::remainder(target.angle - at.angle, kTurn) * k, kTurn);  // the short way round
}

}  // namespace kh2coop
