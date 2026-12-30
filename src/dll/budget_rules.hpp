// The actor factory's budget, as pure rules (no game memory here).
//
// The factory (exe+0x3DF930) admits an actor only when its weight (the object row's byte +0x54) fits in limit minus used
// (floats at exe+0x2A0F7DC and exe+0x2A0F830): `limit - used >= weight`. The weight is added when the actor is built and
// refunded once at its shutdown. The limit is set per room by the room's script (opcode case 4); the reset value is 10000,
// so a room whose script sets nothing is effectively unlimited. 04/02 and 04/10 set 60; a Shadow (object 0x12e) weighs 8,
// so only 7 fit there.
//
// Only a line where the weight really does not fit may say "budget full"; the factory has other early exits.
#pragma once

#include <cmath>
#include <cstdio>

namespace kh2coop::budget_rules {

enum class Verdict { Unknown, Full, Spare };

constexpr int kNoWeightLimit = 1000000;  // Room() for a weight-0 body: the budget never limits it

// Would the factory refuse `weight` now? Unknown when the weight or a float is not usable: never guess.
inline Verdict Explain(float used, float limit, int weight) {
    if (weight < 0 || !std::isfinite(used) || !std::isfinite(limit)) return Verdict::Unknown;
    if (weight == 0) return Verdict::Spare;
    return (limit - used) >= static_cast<float>(weight) ? Verdict::Spare : Verdict::Full;
}

// How many more actors of `weight` fit: kNoWeightLimit for weight 0, -1 when unknown.
inline int Room(float used, float limit, int weight) {
    if (weight < 0 || !std::isfinite(used) || !std::isfinite(limit)) return -1;
    if (weight == 0) return kNoWeightLimit;
    const float left = limit - used;
    if (left < static_cast<float>(weight)) return 0;
    const float n = std::floor(left / static_cast<float>(weight));
    return n > static_cast<float>(kNoWeightLimit) ? kNoWeightLimit : static_cast<int>(n);
}

// The middle of a spawn-test failure line: it keeps "the factory made nothing" and puts "budget full" only on the Full
// variant, always with used / limit / weight so the arithmetic can be checked.
inline int FormatFailure(char* out, std::size_t size, float used, float limit, int weight) {
    switch (Explain(used, limit, weight)) {
        case Verdict::Full:
            return std::snprintf(out, size, "FAILED (the factory made nothing: budget full, used %.0f of %.0f, weight %d)",
                                 static_cast<double>(used), static_cast<double>(limit), weight);
        case Verdict::Spare:
            return std::snprintf(out, size,
                                 "FAILED (the factory made nothing: the budget has room, so NOT explained: used %.0f of %.0f, weight %d)",
                                 static_cast<double>(used), static_cast<double>(limit), weight);
        case Verdict::Unknown:
        default:
            return std::snprintf(out, size,
                                 "FAILED (the factory made nothing: weight unknown or budget unreadable, used %.0f of %.0f, weight %d)",
                                 static_cast<double>(used), static_cast<double>(limit), weight);
    }
}

}  // namespace kh2coop::budget_rules
