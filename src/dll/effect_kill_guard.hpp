// The rules for an effect-ending script call (pure, no game).
// A script's trap_effect_kill (0/51) resolves its handle to a slot and hands the slot's +0x30 to the particle teardown
// (exe+0x4B01C0, which reads +0x78 of it). A stale handle whose slot was reused (floats in it) faults there
// (exe+0x4B01D5). The weak check (slot is set up) cannot see that; an ending call must name an instance that is a
// member of the game's live effect chain and still owns its particle system (+0x30 != 0). The "ended" flag
// (+0xC = 0x10001) is NOT a reason to refuse: a kill on an effect the game already ended is normal.
#pragma once
#include <cstdint>

namespace kh2coop::effect_kill_guard {

// Script calls that end an effect (table 0): loop_end 44, kill 51, fadeout 52, loop_end_kill 85. The queries (49, 50)
// and the per-frame setters keep the weak check.
constexpr bool IsEndingCall(unsigned table, unsigned index) {
    return table == 0 && (index == 44 || index == 51 || index == 52 || index == 85);
}

// Script calls that read or write an effect's place, turn, size or colour (table 0). All go straight through its +0x30, which is
// 0 once the effect is over: a beam still asked where a glow is that had ended (the ship fight's laser, exe+0x1A8E65). When the
// slot was used again it holds other numbers, so the effect must be in the live chain as well.
constexpr bool UsesParticles(unsigned table, unsigned index) {
    return table == 0 && ((index >= 38 && index <= 41) || index == 53 || index == 54 || index == 67);
}

// Walks the chain: next(inst) gives the following instance (0 ends it). Returns true when `target` is found within
// `budget` steps; a cycle or a budget run-out ends the walk (false).
template <typename Next>
bool InChain(std::uintptr_t head, std::uintptr_t target, int budget, Next&& next) {
    if (target == 0) return false;
    std::uintptr_t inst = head;
    for (int k = 0; inst != 0 && k < budget; ++k) {
        if (inst == target) return true;
        inst = next(inst);
    }
    return false;
}

// Whether the n-th (1-based) refusal gets a log line: the first 8, then one per 100 .
constexpr bool ShouldLogRefusal(unsigned n) { return n >= 1 && (n <= 8 || n % 100 == 0); }

// The game fills a freed slot with 0xEFACCAFE (flags) / 0xEFACCAFEEFACCAFE (qword). Such a slot is never live.
constexpr std::uint32_t kFreedFlags = 0xEFACCAFEu;
constexpr std::uint64_t kFreedQword = 0xEFACCAFEEFACCAFEull;
constexpr bool HasParticles(std::uint64_t particleSystem /* inst+0x30 */) { return particleSystem != 0 && particleSystem != kFreedQword; }
constexpr std::uint32_t kEndedBit = 0x10000u;  // +0xC bit 16: the game ended the effect (particles used up / fade done)

// The verdict for one ending call on handle slot data: index = the call's index (44, 51, 52, 85), inChain = the slot is a
// member of the live chain, particleSystem = inst+0x30, flags = inst+0xC.
//  - not in the chain, or the freed fill: refused (a stale handle on a reused slot crashes).
//  - +0x30 != 0: allowed (a live effect).
//  - +0x30 == 0: the game itself ended the effect (particles used up, +0xC bit 16, bit 0 clear). Only the
//    script's kill (51) puts bit 0 on it so the global finalizer (2BD730) and the sweep (2C4660) can drop its record; the
//    game's own 2BE8A0 / 2BE6A0 are null-safe on +0x30. So kill and fadeout are allowed on such an ENDED member (a not
//    ended one, bit 16 clear, stays refused: a slot being built or reused). loop_end (44) and loop_end_kill (85) stay
//    refused: 2C2830 stores through +0x30 and faults on null.
//  endedKills = false: ended members are refused too.
constexpr bool EndingCallAllowed(unsigned index, bool inChain, std::uint64_t particleSystem /* inst+0x30 */,
                                 std::uint32_t flags /* inst+0xC */, bool endedKills = true) {
    if (!inChain) return false;
    if (flags == kFreedFlags || particleSystem == kFreedQword) return false;
    if (particleSystem != 0) return true;
    return endedKills && (index == 51 || index == 52) && (flags & kEndedBit) != 0;
}

}  // namespace kh2coop::effect_kill_guard
