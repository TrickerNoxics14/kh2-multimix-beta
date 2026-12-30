// What a Limit with a story partner puts in the room besides the two: Riku's second figure of the Dark Cannon, Sparrow's
// treasure chest. The Limit's script makes them in the caster's game only; the other games show a stand-in that stands, turns
// and plays as his does (summon_sync.cpp). The packet and the rules without the game, tested by tools/test_limit_figure_rules.cpp.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>

#include "packet_checks.hpp"

namespace kh2coop::limit_figure {

constexpr std::uint32_t kTag = 0x3C32484B;  // "KH2<"
constexpr std::uint16_t kVersion = 1;
constexpr int kFigures = 2;  // at once, of one player
constexpr std::uint32_t kMadeByScript = 2;  // the constructor's kind of an actor a Limit's script makes
constexpr std::uint32_t kFreshMs = 700;
constexpr int kGoneRepeats = 5;

// Only these are ever built for another player. (Tron's eight are left out: they show nothing, their cubes are effects.)
constexpr bool Shown(std::uint32_t object) { return object == 0x861 /* P_EH010 */ || object == 0x61A /* F_EX040_SPARROW */; }

#pragma pack(push, 1)
struct Pose {
    std::uint32_t object;  // 0: none in this place
    float pos[3];
    float yaw;
    std::uint16_t motion;
    float motionTime;
    std::uint8_t serial;  // another number: another figure, though it is the same object
    std::uint8_t fade;    // 0 gone .. 255 fully there
};
struct Packet {
    std::uint32_t tag;
    std::uint16_t ver;
    std::uint32_t build;
    std::uint32_t counter;
    std::uint16_t room;
    Pose figure[kFigures];
};
#pragma pack(pop)
static_assert(sizeof(Pose) == 28 && sizeof(Packet) == 72, "wire layout");

inline bool Read(const char* buf, int n, std::uint32_t build, Packet& out) {
    if (n < static_cast<int>(sizeof(Packet))) return false;
    std::memcpy(&out, buf, sizeof(out));
    if (out.tag != kTag || out.ver != kVersion || out.build != build) return false;
    for (const Pose& p : out.figure) {
        if (p.object == 0) continue;
        const float pos[3] = {p.pos[0], p.pos[1], p.pos[2]};
        if (!Shown(p.object) || !packet_checks::PositionOk(pos) || !packet_checks::YawOk(p.yaw) || !packet_checks::ClipTimeOk(p.motionTime)) return false;
    }
    return true;
}

// The way an actor faces, from its matrix (third row): one that hangs on another has no turn of its own to read.
inline float YawOf(float m20, float m22) { return std::atan2(-m20, -m22); }

inline std::uint8_t FadeOut(float shown) {
    if (!(shown > 0)) return 0;
    return shown >= 1 ? 255 : static_cast<std::uint8_t>(shown * 255 + 0.5f);
}

}  // namespace kh2coop::limit_figure
