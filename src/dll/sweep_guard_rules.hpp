// Rules for the actor-removal sweep guard (pure, no game).
//
// The game's per-frame "remove flagged actors" sweep exe+0x3BEEC0 works on the list whose head is exe+0x2A17230 (the
// next link of a node is the handle at actor+0xA94, resolved by exe+0x4AD270). Pass 2 (exe+0x3BF090..0x3BF244) walks
// the list:
//   - a node attached to a parent (+0x6A0 resolves to an object, exe+0x3DA520) whose flags (+0x9B8) lack 0x4000 is
//     SKIPPED and stays in the list (the parent is expected to go first, in this walk or a later one);
//   - every other node is unlinked and gets 0x4000.
// After the walk: "test head; jne 0x3BF090" = start over while the head is non-zero. A node whose parent is alive, is
// not in the list and never gets 0x4000 (or a cycle of nodes attached to each other) is skipped for ever: the game
// thread spins inside the sweep and raises nothing (a hang at exe+0x3BF093 / 0x3BF09C, seen right after the game sends
// its own Donald away for another player's Drive Form).
// The guard orphans such a node (+0x6A0 = 0): then exe+0x3DA520 is false and pass 2 unlinks it like any other.
//
// The per-frame update exe+0x3BF5E0 around it has the same trap on the list of ALL actors (head exe+0x2A171C8, next
// link +0xA90): it counts the attached actors, then goes round (exe+0x3BF660..0x3BF6FD) updating each one whose parent
// carries 0x800 ("updated this frame") until none is left. An actor attached to one that is no longer in the list
// waits for ever (in Mail Delivery, a skateboard hangs on a copy its scene has just removed). Same rule, same cure.
#pragma once
#include <cstddef>
#include <cstdint>
#include "offsets.hpp"

namespace kh2coop::sweep_guard {

constexpr std::uint64_t kSweepFnStart = 0x3BEEC0;   // the sweep function (frame 0x840)
constexpr std::uint64_t kSweepFnEnd = 0x3BF290;
constexpr std::uint64_t kListHeadRaw = 0x2A17230;      // qword: the first node (a raw pointer)
constexpr std::uint64_t kHandleBases = 0x2B0D720;   // u64[64]: handle >> 25 -> base (exe+0x4AD3F0)
constexpr std::uint64_t kOffNext = 0xA94;           // handle of the next node
constexpr std::uint64_t kOffAttach = 0x6A0;         // handle of the parent
constexpr std::uint64_t kOffFlags = 0x9B8;
constexpr std::uint32_t kFlagDead = 0x4000;         // set when the sweep removes a node
constexpr std::uint64_t kUpdateFnStart = 0x3BF5E0;  // the per-frame update of all actors
constexpr std::uint64_t kUpdateFnEnd = 0x3BF7A0;
constexpr std::uint64_t kOffNextActor = 0xA90;      // handle of the next actor in the list of all
constexpr std::uint32_t kFlagUpdated = 0x800;       // set once an actor had its update this frame
constexpr std::size_t kMaxNodes = 1024;             // a longer list is not judged (unknown state)

constexpr std::uint32_t kStallMs = 1500;            // no frame for this long
constexpr int kSamplesNeeded = 2;                   // game-thread samples that must sit in the sweep's code
constexpr int kSamplesTaken = 3;

struct Node {
    std::uint64_t self = 0;          // the actor
    std::uint64_t parent = 0;        // the object +0x6A0 resolves to, 0 = no parent
    std::uint32_t parentFlags = 0;   // that parent's +0x9B8
};

// An address (exe-relative) inside the sweep, the update around it, or the small helpers both spin through (handle decode,
// attach test, flag test).
constexpr bool InSweepFamily(std::uint64_t rva) {
    return (rva >= kSweepFnStart && rva < kSweepFnEnd) || (rva >= kUpdateFnStart && rva < kUpdateFnEnd) || (rva >= 0x4AD270 && rva < 0x4AD430) ||
           (rva >= 0x3DA520 && rva < 0x3DA53A) || (rva >= 0x3BA7C0 && rva < 0x3BA7CC);
}

// Must the guard act? The game thread has not finished a frame for kStallMs, enough samples sat in the sweep, and the
// list holds at least one stuck node.
constexpr bool ShouldBreak(std::uint32_t stalledMs, int samplesInSweep, std::size_t orphans) {
    return stalledMs >= kStallMs && samplesInSweep >= kSamplesNeeded && orphans > 0;
}

// For a list of n nodes: orphan[i] = true for every node the loop can never pass: its parent lacks `passed` (0x4000 in the
// sweep, 0x800 in the update) and is not itself a node of the list, or the parents lead back to the node (a cycle, a self-link). Returns the count.
// A list longer than kMaxNodes is not judged. orphan must hold n flags.
inline std::size_t PlanOrphans(const Node* nodes, std::size_t n, bool* orphan, std::uint32_t passed = kFlagDead) {
    for (std::size_t i = 0; i < n; ++i) orphan[i] = false;
    if (n == 0 || n > kMaxNodes) return 0;
    auto indexOf = [&](std::uint64_t p) -> std::size_t {
        for (std::size_t k = 0; k < n; ++k)
            if (nodes[k].self == p) return k;
        return n;
    };
    std::size_t count = 0;
    for (std::size_t i = 0; i < n; ++i) {
        const Node& nd = nodes[i];
        if (nd.parent == 0 || (nd.parentFlags & passed)) continue;  // no parent / the parent is gone: the sweep takes it
        const std::size_t pi = indexOf(nd.parent);
        bool stuck = pi == n;  // the parent is alive and never comes: stuck for ever
        if (!stuck) {
            // the parent is a node too: stuck only if following the parents leads back here (a cycle) or to a stuck root
            std::size_t cur = pi;
            for (std::size_t hop = 0; hop <= n; ++hop) {
                if (cur == i) { stuck = true; break; }
                const Node& c = nodes[cur];
                if (c.parent == 0 || (c.parentFlags & passed)) break;  // reaches a node the sweep removes
                const std::size_t next = indexOf(c.parent);
                if (next == n) break;  // that one is a root judged on its own turn
                cur = next;  // a loop that does not contain i: its members are judged on their own turns
            }
        }
        if (stuck) {
            orphan[i] = true;
            ++count;
        }
    }
    return count;
}

}  // namespace kh2coop::sweep_guard
