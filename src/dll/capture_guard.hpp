// The rules for a motion-capture call's actors (pure, no game).
#pragma once
#include <cstdint>

namespace kh2coop::capture_guard {

constexpr std::uint32_t kFill = 0xEFACCAFEu;

enum class Verdict { Live, NullHandle, FreedFill, NoRoundTrip, LinkFill };

// A live actor: its +4 holds its own handle and that handle decodes back to the actor (true for every actor in the
// active list), and its child-list head (+0x230) is not the game's free fill. A freed block holds 0xEFACCAFE; a handle has
// no generation, so "the handle resolves" does not say the actor is alive.
constexpr Verdict ActorVerdict(std::uintptr_t actor, std::uint32_t selfHandle, std::uintptr_t resolvedOfSelf,
                               std::uint64_t childHead /* actor+0x230 */) {
    if (actor == 0 || selfHandle == 0) return Verdict::NullHandle;
    if (selfHandle == kFill) return Verdict::FreedFill;
    if (resolvedOfSelf != actor) return Verdict::NoRoundTrip;
    if (static_cast<std::uint32_t>(childHead) == kFill || static_cast<std::uint32_t>(childHead >> 32) == kFill)
        return Verdict::LinkFill;
    return Verdict::Live;
}

// The motion set's first qword (the owner handle at grabber+0x158) carries the fill: its owner is gone.
constexpr bool MotionSetFilled(std::uint64_t ownerQword) {
    return static_cast<std::uint32_t>(ownerQword) == kFill || static_cast<std::uint32_t>(ownerQword >> 32) == kFill;
}

// Whether the n-th (1-based) refusal gets a log line: the first 8, then one per 100.
constexpr bool ShouldLogRefusal(unsigned n) { return n >= 1 && (n <= 8 || n % 100 == 0); }

}  // namespace kh2coop::capture_guard
