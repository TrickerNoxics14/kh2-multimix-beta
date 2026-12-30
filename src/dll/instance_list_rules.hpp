// Rules for the game's list of render instances (exe+0xAC7858, next at +0) and for the old instances we free.
// Header-only, no game access.
//
// A next pointer in that list can be a non-canonical address for a while (the damage starts after a room arrival and ends
// at the next one), and a walk that reads [node+8] through it faults. If such a fault drops an old instance for good, the
// dropped instances (about 90 KB each) fill the 7 MB model heap until the game's own make gets 0 (exe+0x14228E). So a
// fault must be a retry, not a drop. The walker below never dereferences a pointer it has not checked, and says WHERE the
// list went bad.
#pragma once
#include <cstdint>
#include <cstring>

namespace kh2coop::instance_list {

enum class End { Ended, Stopped, Damaged, TooLong };

struct WalkResult {
    End end = End::Ended;
    unsigned steps = 0;        // nodes visited
    std::uint64_t prev = 0;    // the last good node before the bad one (0: the bad value is the list head)
    std::uint64_t bad = 0;     // the pointer that failed the check (or was unreadable)
};

constexpr std::uint64_t kCanonicalLimit = 0x0000800000000000ull;

// A node pointer a walk may follow: non-null, 8-aligned, a canonical user address, and inside [lo, hi) when a range is given.
constexpr bool NodeOk(std::uint64_t p, std::uint64_t lo, std::uint64_t hi) {
    if (!p || (p & 7) || p >= kCanonicalLimit) return false;
    return lo >= hi || (p >= lo && p < hi);
}

// Walks the list whose head pointer is stored at headAddr. read(addr, out) returns false for an unreadable address.
// visit(node) returns true to stop (End::Stopped). A node that fails NodeOk, or whose next word cannot be read, ends the
// walk as Damaged; nothing past it is touched.
template <class ReadFn, class VisitFn>
WalkResult WalkList(ReadFn read, std::uint64_t headAddr, std::uint64_t lo, std::uint64_t hi, unsigned maxSteps, VisitFn visit) {
    WalkResult r;
    std::uint64_t p = 0;
    if (!read(headAddr, p)) {
        r.end = End::Damaged;
        r.bad = headAddr;
        return r;
    }
    while (p) {
        if (r.steps >= maxSteps) {
            r.end = End::TooLong;
            return r;
        }
        if (!NodeOk(p, lo, hi)) {
            r.end = End::Damaged;
            r.bad = p;
            return r;
        }
        ++r.steps;
        if (visit(p)) {
            r.end = End::Stopped;
            return r;
        }
        std::uint64_t next = 0;
        if (!read(p, next)) {
            r.end = End::Damaged;
            r.bad = p;
            r.prev = p;
            return r;
        }
        r.prev = p;
        p = next;
    }
    r.end = End::Ended;
    return r;
}

// How long an old instance whose checks could not finish waits before the next try: 2, 4, 8, 16, then 30 s, with NO cap on
// the number of tries (endur60b's damage lasted 200-300 s; a few 1 s tries still left each instance in the heap).
constexpr std::uint32_t RetryDelayMs(unsigned tries) {
    constexpr std::uint32_t kMax = 30000;
    if (tries >= 4) return kMax;
    return 2000u << tries;
}

enum class ListingAction { FreeThroughModel, FreeGone, FreeGoneDamaged, Retry };

// After the search for a live model that lists the instance. `damaged`: the whole-list part could not be finished. Freeing
// does not need the unreadable part: the game's own unlink walks only head -> instance, which the earlier on-the-list check
// proved valid. `damagedFreeOn` false retries instead (the DLL passes true).
constexpr ListingAction AfterListing(bool damaged, bool modelFound, bool damagedFreeOn) {
    if (modelFound) return ListingAction::FreeThroughModel;
    if (!damaged) return ListingAction::FreeGone;
    return damagedFreeOn ? ListingAction::FreeGoneDamaged : ListingAction::Retry;
}

// The ending actor's render instance goes to the game's release only when it is on the game's list and ours: a second
// release of a gone instance would unlink through garbage (the game's unlink writes the tail's next word).
constexpr bool MendMayRelease(bool onGameList, bool ourAllocator) { return onGameList && ourAllocator; }

// Reasons an old instance is not freed now (the strings the DLL logs).
inline constexpr const char* kWhyBlockChanged = "its block changed since it was noted";
inline constexpr const char* kWhyFaulted = "its checks faulted";
inline constexpr const char* kWhyDamaged = "the game's instance list is damaged";

enum class WhyKind { GameFreed, Retry, Leaked };

// GameFreed: the game freed it itself (not a leak). Retry: a check could not finish (the entry stays queued). Leaked: dropped.
inline WhyKind ClassifyWhy(const char* why) {
    if (!why) return WhyKind::Leaked;
    if (!std::strcmp(why, kWhyBlockChanged)) return WhyKind::GameFreed;
    if (!std::strcmp(why, kWhyFaulted) || !std::strcmp(why, kWhyDamaged)) return WhyKind::Retry;
    return WhyKind::Leaked;
}

// A node of the game's list that lies in a heap buffer about to be re-made must leave the list BEFORE the buffer is
// wiped. A dropped old instance that stays linked has its bytes reused by the next make into its slot (fill 0xEFACCAFE,
// float data, a pointer into a live block) and the list goes bad: an intrusive list node outlives the arena that holds
// it.
constexpr bool InRange(std::uint64_t p, std::uint64_t lo, std::uint64_t hi) { return lo < hi && p >= lo && p < hi; }

// A node whose +0x18 (its allocator) is not the live model heap's allocator belongs to a retired heap (the census counts them).
constexpr bool StaleNode(std::uint64_t at18, std::uint64_t liveAllocator) { return liveAllocator && at18 != liveAllocator; }

struct PurgeResult {
    End end = End::Ended;           // how the (read-only) walk ended; anything but Ended = nothing was written
    unsigned steps = 0;             // nodes visited
    unsigned unlinked = 0;          // nodes in [lo, hi) taken off the list
    unsigned kept = 0;              // nodes outside the range, left linked
    bool writeFailed = false;       // a write of a next word failed (the rest of the unlinking stopped)
    std::uint64_t prev = 0, bad = 0;  // where a damaged walk stopped (as WalkResult)
};
constexpr unsigned kPurgeMaxNodes = 4096;

// Unlinks every node of the list (head word at headAddr, next at +0) that lies in [lo, hi). Two phases: the list is read
// whole first through the same checks as WalkList; when it does not end cleanly nothing is written (a damaged list at make
// time is a finding of its own, not something to cut blind). Then one write per run of stale nodes: the kept node before
// the run (or the head word) takes the first kept node after it. The stale nodes' own next words are not touched.
// read(addr, out) / write(addr, value) return false for an unreadable / unwritable address.
template <class ReadFn, class WriteFn>
PurgeResult PurgeRange(ReadFn read, WriteFn write, std::uint64_t headAddr, std::uint64_t lo, std::uint64_t hi, unsigned maxSteps) {
    PurgeResult r;
    std::uint64_t nodes[kPurgeMaxNodes];
    const unsigned cap = maxSteps < kPurgeMaxNodes ? maxSteps : kPurgeMaxNodes;
    unsigned n = 0;
    std::uint64_t tailNext = 0;
    const WalkResult w = WalkList(read, headAddr, 0, 0, cap, [&](std::uint64_t p) {
        nodes[n++] = p;
        return false;
    });
    r.end = w.end;
    r.steps = w.steps;
    r.prev = w.prev;
    r.bad = w.bad;
    if (w.end != End::Ended) return r;  // damaged / too long: nothing written
    if (n && !read(nodes[n - 1], tailNext)) {
        r.end = End::Damaged;
        r.bad = nodes[n - 1];
        return r;
    }
    std::uint64_t prevAddr = headAddr;
    unsigned i = 0;
    while (i < n) {
        if (!InRange(nodes[i], lo, hi)) {
            prevAddr = nodes[i];
            ++r.kept;
            ++i;
            continue;
        }
        unsigned j = i;
        while (j < n && InRange(nodes[j], lo, hi)) ++j;
        const std::uint64_t target = j < n ? nodes[j] : tailNext;
        if (!write(prevAddr, target)) {
            r.writeFailed = true;
            return r;
        }
        r.unlinked += j - i;
        i = j;
    }
    return r;
}

}  // namespace kh2coop::instance_list
