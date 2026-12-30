// Rules for the game's summon dismissal (exe+0x3DE010) racing the summon's start task (exe+0x3DE610). Plain arithmetic.
//
// The summon start (exe+0x3DE460) sets the state to 2 at once, but its start task builds the actor only about 1 s later,
// and only while both friend-table cells are empty. The start task is a coroutine nobody can cancel. A dismissal inside
// that window (state 2, start task alive, slot 0 empty) starts the end task (exe+0x3DE080), which skips its wait (slot 0
// holds no actor) and refills both cells; the start task then waits for empty cells and, when they empty, builds a summon
// whose end has already run: a zombie (state 3 -> 2, nobody dismisses it, alive into the next Drive Form, which can crash
// at exe+0x3CC1E9). The caller can be the game's own tick (return address exe+0x404B49): it asks "may command 0x13C run"
// every frame while the gauge timer (+0x1B4) is still 0, and the timer is set only after the build.
//
// The rule: the tick's ask inside that window (or at state 3, "already leaving": a second ask starts a second end task) is
// not passed on; it asks again by itself every frame, and after the build the gauge timer is above 0. The DLL acts on the
// tick only: what this says for other callers is logged and their call goes through.
#pragma once
#include <cstdint>

namespace kh2coop::summon_end {

// The caller of exe+0x3DE010, by the RETURN address (call address + 5) the hook sees.
enum class DismissCaller { Tick, Death, Command, Wrapper, PeterPan, Ours, Unknown };

// returnRva = return address minus the exe base; insideOurModule = the return address lies inside kh2coop.dll (our own
// EndOurSummon / KeepOneSummon). sitesVerified = every known call site was checked to be 'call 3DE010' at start; if not (a
// different exe build), a return inside the tick functions still counts as the tick, so a drift cannot turn the tick into an
// Unknown (not skipped, so the game's call would run inside the start window).
constexpr DismissCaller ClassifyCaller(std::uint32_t returnRva, bool insideOurModule, bool sitesVerified = true) {
    if (insideOurModule) return DismissCaller::Ours;
    switch (returnRva) {
        case 0x404B49: case 0x405426: return DismissCaller::Tick;
        case 0x404E2B: case 0x4052A8: return DismissCaller::Death;
        case 0x4055F5: return DismissCaller::Command;
        case 0x405AEE: return DismissCaller::Wrapper;
        case 0x3FCFEC: return DismissCaller::PeterPan;
        default: break;
    }
    if (!sitesVerified && ((returnRva >= 0x404A40 && returnRva < 0x404D60) || (returnRva >= 0x405320 && returnRva < 0x405440)))
        return DismissCaller::Tick;
    return DismissCaller::Unknown;
}

// Does the 5 bytes at the call site read 'E8 rel32' with the target = targetRva? (siteRva = address of the call opcode.)
constexpr bool CallSiteTargets(std::uint32_t siteRva, const unsigned char* bytes, std::uint32_t targetRva) {
    if (bytes[0] != 0xE8) return false;
    const std::uint32_t rel = static_cast<std::uint32_t>(bytes[1]) | (static_cast<std::uint32_t>(bytes[2]) << 8) |
                              (static_cast<std::uint32_t>(bytes[3]) << 16) | (static_cast<std::uint32_t>(bytes[4]) << 24);
    return static_cast<std::uint32_t>(siteRva + 5u + rel) == targetRva;
}

enum class DismissDecision { Pass, Defer, Skip };

// state = summon state (exe+0x2A24EDC); startTaskAlive = exe+0x2A24EF8 non-null; slot0Built = exe+0x2A24EE8 holds an actor.
constexpr DismissDecision DecideDismiss(std::uint32_t state, bool startTaskAlive, bool slot0Built, DismissCaller caller) {
    if (state == 3) return DismissDecision::Skip;       // already leaving: a second call = a second end task
    if (state != 2) return DismissDecision::Pass;       // 0 nothing to end, 1 appear scene
    if (!startTaskAlive) return DismissDecision::Pass;  // start-less (the Peter Pan rescue), or the start task is done
    if (!slot0Built) {                                  // START WINDOW (no time limit): only the tick's call is held back
        return (caller == DismissCaller::Tick || caller == DismissCaller::Ours) ? DismissDecision::Skip : DismissDecision::Defer;
    }
    return DismissDecision::Pass;                       // the actor stands: the game's normal ordered end
}

}  // namespace kh2coop::summon_end
