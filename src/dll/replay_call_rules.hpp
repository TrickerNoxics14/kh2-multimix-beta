// The host's script calls that a friend's game runs again on its own copy of the enemy, and which numbers they may
// carry (pure rules, no game). The numbers come off the wire: the game's own functions use many of them as a bit, a row
// or a loop count without looking, so one past its list writes or jumps anywhere. Ranges read from the game's functions
// and scripts.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <limits>

#include "packet_checks.hpp"

namespace kh2coop::replay_rules {

enum class CallClass : std::uint8_t {
    None,
    Actor,       // plain call on an enemy
    Room,        // call that has no enemy of its own: run on the script's actor
    Drop,
    DropAt,
    SheetRate,
    FxStart,
    FxStartPos,
    Light,
    FxEnd,
    FxCall,
    State,       // only its result travels, as a state entry
    Mission,
    Strike,
    Vacuum,
    Shake,       // the camera shake: seven floats and no enemy among them
    Fog,         // the room's fog, always the same object
    FxStartOther,  // the enemy's effect on a player's body
    Belt,        // the room's conveyor belts: where they carry whoever stands on them
    HitFlash,    // no script call: the flash where the enemy's attack landed (hit_fx_mirror.cpp)
};

// One number of a call: 64 bits, a value in the low half and the script's type tag in the high one, or two packed values.
enum class Kind : std::uint8_t { Unused, Int, Float, TwoInts, TwoFloats, FloatInt, TwoSteps };
struct Number {
    Kind kind = Kind::Unused;
    std::int32_t lo = 0, hi = 0;
    float limit = 0.0f;
};
constexpr std::int32_t kIntMin = std::numeric_limits<std::int32_t>::min(), kIntMax = std::numeric_limits<std::int32_t>::max();
constexpr Number kNo{};
constexpr Number kAny{Kind::Int, kIntMin, kIntMax};  // only compared, searched in a list or stored by the game
constexpr Number kFlt{Kind::Float, 0, 0, packet_checks::kMaxCoord};
constexpr Number k2Int{Kind::TwoInts};
constexpr Number k2Flt{Kind::TwoFloats, 0, 0, packet_checks::kMaxCoord};
constexpr Number kFltInt{Kind::FloatInt, 0, 0, packet_checks::kMaxCoord};
constexpr Number k2Step{Kind::TwoSteps, 0, 0, 100000.0f};  // the shake (exe+0x2C7BD0) takes them off its clock in a loop: see CleanStep
constexpr Number To(std::int32_t last) { return {Kind::Int, 0, last}; }

constexpr Number kBit32 = To(31), kBit64 = To(63), kPlayer = To(5);
constexpr Number kPrizes = To(999);                               // one loop turn per prize
constexpr Number kPrizeSum{Kind::Float, 0, 0, 10000.0f};          // split into prizes, one turn each
constexpr Number kTimer = To(0), kCount = To(2), kGauge = To(2), kWatch = To(0);  // the mission object holds 1, 3, 3 and 1

struct Call {
    std::uint8_t table;
    std::uint16_t index;
    CallClass cls;
    Number arg[4];  // what the wire carries: without the actor, the effect or the light, which are found here
};
constexpr int kFlashTable = 2, kFlashIndex = 1000;  // the flash's number, one no script has

constexpr std::uint32_t KeyOf(int table, int index) {
    return static_cast<std::uint32_t>(table) << 16 | static_cast<std::uint16_t>(index);
}

// Sorted by table and index.
inline constexpr Call kCalls[] = {
    {0, 38, CallClass::State},
    {0, 39, CallClass::State},
    {0, 40, CallClass::State},
    {0, 41, CallClass::State},
    {0, 44, CallClass::FxEnd},
    {0, 51, CallClass::FxEnd},
    {0, 52, CallClass::FxEnd, {kFlt, kAny}},
    {0, 66, CallClass::FxCall, {kAny}},
    {0, 67, CallClass::State},
    {0, 79, CallClass::FxCall},     // keeps an effect as one of the last four remains (ice blocks, embers), the oldest fades
    {0, 85, CallClass::FxEnd},

    {1, 1, CallClass::Actor, {kFlt}},
    {1, 19, CallClass::Actor, {kFlt}},
    {1, 20, CallClass::Actor, {kFlt}},
    {1, 21, CallClass::FxStart, {kAny, kAny, kAny}},
    {1, 22, CallClass::FxStartPos, {k2Int, k2Flt, kFltInt}},
    {1, 36, CallClass::Room, {kBit64}},
    {1, 37, CallClass::Room, {kBit64}},
    {1, 52, CallClass::Actor, {kBit32}},
    {1, 53, CallClass::Actor, {kBit32}},
    {1, 54, CallClass::Actor, {kBit32}},
    {1, 70, CallClass::Actor, {kBit64}},
    {1, 71, CallClass::Actor, {kBit64}},
    {1, 85, CallClass::Actor, {kAny}},
    {1, 86, CallClass::Actor, {kAny}},
    {1, 87, CallClass::FxStart, {kAny, kAny, kAny}},
    {1, 92, CallClass::Drop, {kAny}},
    {1, 104, CallClass::Actor},
    {1, 105, CallClass::Actor},
    {1, 107, CallClass::Actor, {kFlt}},
    {1, 108, CallClass::Actor, {To(255)}},
    {1, 109, CallClass::Actor, {To(255)}},
    {1, 123, CallClass::Actor, {kFlt}},
    {1, 125, CallClass::Actor, {kFlt, kFlt, kFlt}},
    {1, 133, CallClass::Actor},
    {1, 134, CallClass::Actor},
    {1, 149, CallClass::FxStartOther, {kAny, kPlayer, kAny, kAny}},
    {1, 158, CallClass::Belt, {k2Flt, kFlt}},  // x, y; z
    {1, 159, CallClass::Room, {kFlt}},         // how fast the belts look
    {1, 181, CallClass::Light, {To(3)}},
    {1, 182, CallClass::Light, {kBit32}},
    {1, 183, CallClass::Light, {kAny, kAny, kAny, kFlt}},
    {1, 184, CallClass::Light, {kFlt}},
    {1, 185, CallClass::Actor, {kAny, kAny, kFlt}},  // parts, colour, frames
    {1, 186, CallClass::Actor, {kAny, kFlt}},
    {1, 194, CallClass::Actor, {{Kind::Int, -1, 255}}},
    {1, 195, CallClass::Actor, {{Kind::Int, -1, 255}}},
    {1, 211, CallClass::Actor, {kBit32}},
    {1, 212, CallClass::Actor, {kBit32}},
    {1, 226, CallClass::Drop, {kPrizeSum}},
    {1, 250, CallClass::Room, {kFlt}},
    {1, 251, CallClass::Light, {kFlt}},
    {1, 255, CallClass::Actor},  // seen through what stands before it, or not; with 335 and 336 one part of it
    {1, 256, CallClass::Actor},
    {1, 257, CallClass::Fog, {kFlt}},
    {1, 258, CallClass::Fog, {kFlt}},
    {1, 259, CallClass::Fog, {kFlt}},
    {1, 260, CallClass::Fog, {kFlt}},
    {1, 262, CallClass::Actor, {To(255), To(15)}},   // a spoken line and its priority
    {1, 278, CallClass::Drop, {kPrizes}},
    {1, 279, CallClass::DropAt, {k2Flt, k2Flt, kPrizes}},
    {1, 311, CallClass::SheetRate, {To(6), To(1000)}},  // seven elements
    {1, 318, CallClass::Actor, {To(999999)}},           // a sound: bank * 1000 + number
    {1, 324, CallClass::Actor, {kBit32}},
    {1, 335, CallClass::Actor, {kAny}},
    {1, 336, CallClass::Actor, {kAny}},
    {1, 342, CallClass::DropAt, {k2Flt, k2Flt, To(8), kPrizes}},  // a table of nine kinds
    {1, 349, CallClass::Actor},
    {1, 363, CallClass::DropAt, {k2Flt, k2Flt, kPrizes}},

    {2, 9, CallClass::Actor, {kAny}},
    {2, 17, CallClass::Strike, {kAny, kAny, kAny, kAny}},
    {2, 77, CallClass::Vacuum, {kFlt, kFlt, kFlt, kFlt}},
    {2, 78, CallClass::Vacuum},
    {2, 79, CallClass::Vacuum, {kAny}},
    {2, 80, CallClass::Vacuum, {kFlt, kFlt, kFlt}},
    {2, 81, CallClass::Vacuum, {kFlt, kFlt, kFlt}},
    {2, 82, CallClass::Vacuum, {kFlt}},
    {2, 83, CallClass::Vacuum, {kFlt}},
    {2, 84, CallClass::Vacuum, {kFlt}},
    {2, 95, CallClass::Actor, {kAny}},
    {kFlashTable, kFlashIndex, CallClass::HitFlash, {k2Int, k2Flt, k2Flt, kFlt}},  // which flash; x, y; z and the two turns

    {4, 4, CallClass::Mission, {kAny}},
    {4, 7, CallClass::Mission, {kAny, kTimer}},
    {4, 13, CallClass::Mission},
    {4, 14, CallClass::Mission},
    {4, 15, CallClass::Mission},
    {4, 17, CallClass::Mission, {kAny, kAny, kAny, kTimer}},
    {4, 18, CallClass::Mission, {kAny, kAny, kAny, kCount}},
    {4, 19, CallClass::Mission, {kAny, kAny, kAny, kGauge}},
    {4, 24, CallClass::Mission},
    {4, 39, CallClass::Mission, {kAny, kWatch}},
    {4, 44, CallClass::Mission, {kCount}},
    {4, 45, CallClass::Mission, {kWatch}},
    {4, 46, CallClass::Mission, {kAny, kCount}},
    {4, 47, CallClass::Mission, {kTimer}},
    {4, 49, CallClass::Mission, {kTimer}},
    {4, 50, CallClass::Mission, {kCount}},
    {4, 57, CallClass::Mission, {kAny, kGauge}},
    {4, 58, CallClass::Mission, {kCount}},

    {5, 28, CallClass::Room},
    {5, 29, CallClass::Room},
    {5, 32, CallClass::Room, {kNo, To(255), kAny}},

    {6, 0, CallClass::Shake, {k2Step, k2Step, k2Step, k2Step}},
    {6, 1, CallClass::DropAt, {k2Flt, k2Flt, kAny}},
    {6, 45, CallClass::Actor},
    {6, 64, CallClass::Actor},
    {6, 65, CallClass::Actor, {kAny}},

    {8, 2, CallClass::State},
};
constexpr int kCallTotal = static_cast<int>(std::size(kCalls));

constexpr bool Sorted() {
    for (int i = 1; i < kCallTotal; ++i)
        if (KeyOf(kCalls[i - 1].table, kCalls[i - 1].index) >= KeyOf(kCalls[i].table, kCalls[i].index)) return false;
    return true;
}
static_assert(Sorted(), "Find searches the list by halves");

// The call's row, -1 for a call that isn't sent.
inline int Find(int table, int index) {
    const std::uint32_t key = KeyOf(table, index);
    const Call* row = std::lower_bound(std::begin(kCalls), std::end(kCalls), key,
                                       [](const Call& c, std::uint32_t k) { return KeyOf(c.table, c.index) < k; });
    return row != std::end(kCalls) && KeyOf(row->table, row->index) == key ? static_cast<int>(row - kCalls) : -1;
}

inline CallClass Classify(int table, int index) {
    const int row = Find(table, index);
    return row < 0 ? CallClass::None : kCalls[row].cls;
}

constexpr std::uint32_t kAddressTag = 0x52444140;  // the high half of a script number that is an address

// A NaN becomes 0, as the game's own calls take it. False: endless, or too large for anything in a room.
inline bool CleanFloat(std::uint32_t& bits, float limit) {
    float v;
    std::memcpy(&v, &bits, sizeof(v));
    if (std::isnan(v)) {
        bits = 0;
        return true;
    }
    return packet_checks::FiniteWithin(v, limit);
}

// A step so small that the clock never gets past it would hold the game in that loop for ever.
inline bool CleanStep(std::uint32_t& bits, float limit) {
    float v;
    if (!CleanFloat(bits, limit)) return false;
    std::memcpy(&v, &bits, sizeof(v));
    return v <= 0.0f || v >= 0.001f;
}

// The four floats of a state entry.
// place: a position, turn or size, whose fourth number the game never uses. A script leaves in it whatever its memory held before
// (1.09e+06 in the ship fight): refusing the whole vector for that left a friend's effects where they started.
inline bool CleanVector(void* floats, bool place = false) {
    std::uint32_t bits[4];
    std::memcpy(bits, floats, sizeof(bits));
    if (place && !CleanFloat(bits[3], packet_checks::kMaxCoord)) bits[3] = 0x3F800000;
    for (std::uint32_t& b : bits)
        if (!CleanFloat(b, packet_checks::kMaxCoord)) return false;
    std::memcpy(floats, bits, sizeof(bits));
    return true;
}

// May this number go to the game? One the call doesn't use becomes 0.
inline bool CleanNumber(const Number& rule, std::uint64_t& v) {
    std::uint32_t low = static_cast<std::uint32_t>(v), high = static_cast<std::uint32_t>(v >> 32);
    bool ok = true;
    switch (rule.kind) {
        case Kind::Unused: low = high = 0; break;
        case Kind::Int:
            ok = high != kAddressTag && packet_checks::IntWithin(static_cast<std::int32_t>(low), rule.lo, rule.hi);
            break;
        case Kind::Float: ok = high != kAddressTag && CleanFloat(low, rule.limit); break;
        case Kind::TwoInts: break;
        case Kind::TwoFloats: ok = CleanFloat(low, rule.limit) && CleanFloat(high, rule.limit); break;
        case Kind::FloatInt: ok = CleanFloat(low, rule.limit); break;
        case Kind::TwoSteps: ok = CleanStep(low, rule.limit) && CleanStep(high, rule.limit); break;
    }
    v = static_cast<std::uint64_t>(high) << 32 | low;
    return ok;
}

// Checks a received event against its row (Find) and clears what the call doesn't use. False: it must not run.
template <class E>
bool CleanCall(int row, E& e) {
    if (row < 0 || kCalls[row].cls == CallClass::State) return false;
    for (int i = 0; i < 4; ++i) {
        std::uint64_t v = e.arg[i];
        if (!CleanNumber(kCalls[row].arg[i], v)) return false;
        e.arg[i] = v;
    }
    return true;
}

// The game's lights: a fixed list of 32. The host names one of its own by the distance from its game's start; ours for it
// is another place of the list. -1: not a place in the list.
constexpr std::uint32_t kLightList = 0x2AE76C0, kLightSize = 0x28;
constexpr int kLights = 32;
inline int LightPlace(std::uint32_t offset) {
    const std::uint32_t at = offset - kLightList;
    return at < kLights * kLightSize && at % kLightSize == 0 ? static_cast<int>(at / kLightSize) : -1;
}

}  // namespace kh2coop::replay_rules
