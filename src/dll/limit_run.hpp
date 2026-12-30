// When does "a Limit runs" hold? Pure rule, no game access.
// The game's Limit pointer (exe+0x2A24CC0) is set by the Limit's start and cleared some time after its end; the end itself
// is the flag bit 2 in the object (+0x54), as limit_sync.cpp's OwnLimitPlaying reads it. The pointer can stay set for
// minutes after the end flag (until the next room change), so "pointer != 0" alone does not mean a Limit is running.
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>

namespace kh2coop::limit_run {

constexpr std::uint32_t kEndFlag = 4;  // object +0x54: the Limit's end sets this bit
constexpr std::uint64_t kStaleNoteMs = 3000;

enum class Phase : unsigned { None = 0, Running, PointerLeft };

inline Phase PhaseOf(std::uint64_t object, std::uint32_t flags) {
    if (object == 0) return Phase::None;
    return (flags & kEndFlag) ? Phase::PointerLeft : Phase::Running;
}

inline bool LimitRunsNow(std::uint64_t object, std::uint32_t flags) { return PhaseOf(object, flags) == Phase::Running; }

// One note per episode once the pointer has outlived the end flag by kStaleNoteMs.
inline bool StaleNoteDue(std::uint64_t staleMs, bool alreadyNoted) { return !alreadyNoted && staleMs >= kStaleNoteMs; }


// What keeps the object alive after its end flag. The game's per-frame Limit update (task exe+0x3D8830 ->
// exe+0x3D9130(object, 0)) destroys the object (exe+0x3D8F40 + exe+0x3D83E0, which clears the pointer) only when ALL of
// these hold: +0x30 is 0, +0x50 (the count of motions the Limit waits for) is 0, neither effect holder (+0x88 and +0xE0,
// a handle at +0x40 that is in the effect list) has a live effect, and no member of party slots 0 and 1 (exe+0x3C3270) is
// "away" (exe+0x3BAA80: its +0x120 & 0x10080000). A Limit that never gets there leaves the pointer set until the room is
// torn down.
constexpr std::uint32_t kMemberAwayBits = 0x10080000;
enum : unsigned {
    kBlockSubObject = 1u,    // +0x30 != 0
    kBlockWaitCounter = 2u,  // +0x50 != 0
    kBlockEffectA = 4u,      // +0x88 holder has a handle (it blocks when that effect is still in the list)
    kBlockEffectB = 8u,      // +0xE0 holder has a handle
    kBlockMemberAway = 16u,  // a party member carries the away bits
};

struct Fields {
    std::uint64_t subObject = 0;        // +0x30
    std::uint32_t waitCounter = 0;      // +0x50
    std::uint64_t effectA = 0;          // +0x88 + 0x40
    std::uint64_t effectB = 0;          // +0xE0 + 0x40
    std::uint32_t partnerFlags[2] = {0, 0};  // +0x120 of the two partners the object holds (+0x10, +0x14)
    // What the game's test really reads. The effect holders block only while the effect is IN the effect list (exe+0x166E20),
    // not while the holder pointer is non-zero (it stays non-zero after a natural end); the member test reads the PARTY TABLE
    // (exe+0x3C3270(i)), not the object's partner handles.
    bool effectAListed = false;
    bool effectBListed = false;
    std::uint32_t slotFlags[2] = {0, 0};  // +0x120 of party slots 0 and 1
};

inline bool MemberAway(std::uint32_t actorFlags) { return (actorFlags & kMemberAwayBits) != 0; }

inline unsigned BlockerMask(const Fields& f) {
    unsigned mask = 0;
    if (f.subObject != 0) mask |= kBlockSubObject;
    if (f.waitCounter != 0) mask |= kBlockWaitCounter;
    if (f.effectA != 0 && f.effectAListed) mask |= kBlockEffectA;
    if (f.effectB != 0 && f.effectBListed) mask |= kBlockEffectB;
    if (MemberAway(f.slotFlags[0]) || MemberAway(f.slotFlags[1])) mask |= kBlockMemberAway;
    return mask;
}

// "none" or the blockers, comma separated; always terminated, never longer than size.
inline void BlockerText(unsigned mask, char* out, std::size_t size) {
    if (size == 0) return;
    out[0] = 0;
    if (mask == 0) {
        const char none[] = "none";
        for (std::size_t i = 0; i < sizeof none && i + 1 < size; ++i) { out[i] = none[i]; out[i + 1] = 0; }
        return;
    }
    static const struct { unsigned bit; const char* name; } kNames[] = {
        {kBlockSubObject, "+0x30 set"}, {kBlockWaitCounter, "+0x50 counts motions"}, {kBlockEffectA, "effect +0x88"},
        {kBlockEffectB, "effect +0xE0"}, {kBlockMemberAway, "a party member away"}};
    std::size_t used = 0;
    for (const auto& n : kNames) {
        if (!(mask & n.bit)) continue;
        for (const char* sep = used ? ", " : ""; *sep && used + 1 < size; ++sep) out[used++] = *sep;
        for (const char* c = n.name; *c && used + 1 < size; ++c) out[used++] = *c;
        out[used] = 0;
    }
}

// ---- "Our own Limit is acting" (activity), as opposed to "the game's Limit object is still alive" ---------------------
// The pointer can stay set for minutes after the end flag (the object is held by a party slot stuck 'away' and/or its own
// effects), so every reader that means "our Limit is doing something" (world sync's own-Limit state, who a hit belongs
// to, who owns a motion bank) reads the end flag: active while the flag is clear, and for kOwnGraceMs after it goes up
// (a normal pointer clear takes 0.02 - 8 s; the partners' return runs inside that time).
// Readers that mean "the object is alive" (look/file safety waits, SendMembersAway, party lineup/save) keep the pointer.
constexpr std::uint64_t kOwnGraceMs = kStaleNoteMs;

enum class Verdict : unsigned { Inactive = 0, Running, Ending, Outlived };

// One tracker per process; the net thread and the game thread both ask, so its fields are atomic (a lost race is one extra
// or one missing grace tick at worst).
struct EndTracker {
    std::atomic<std::uint64_t> object{0};
    std::atomic<std::uint64_t> endSeenMs{0};  // 0 = the end flag was not seen up for this object
};

inline Verdict OwnLimitVerdict(std::uint64_t object, std::uint32_t flags, bool ownerIsUs, std::uint64_t nowMs, EndTracker& t,
                               std::uint64_t graceMs = kOwnGraceMs) {
    if (object == 0 || !ownerIsUs) {
        t.object.store(0, std::memory_order_relaxed);
        t.endSeenMs.store(0, std::memory_order_relaxed);
        return Verdict::Inactive;
    }
    if (t.object.load(std::memory_order_relaxed) != object) {
        t.endSeenMs.store(0, std::memory_order_relaxed);
        t.object.store(object, std::memory_order_relaxed);
    }
    if (!(flags & kEndFlag)) {
        t.endSeenMs.store(0, std::memory_order_relaxed);
        return Verdict::Running;
    }
    std::uint64_t seen = t.endSeenMs.load(std::memory_order_relaxed);
    if (seen == 0) {
        seen = nowMs ? nowMs : 1;
        std::uint64_t expected = 0;
        if (!t.endSeenMs.compare_exchange_strong(expected, seen, std::memory_order_relaxed)) seen = expected;
    }
    return (nowMs >= seen && nowMs - seen >= graceMs) ? Verdict::Outlived : Verdict::Ending;
}

// KH2COOP_OWN_LIMIT_BY_FLAG=0: the pointer rule (pointer + owner only).
inline Verdict OwnLimitVerdictByPointer(std::uint64_t object, bool ownerIsUs) {
    return (object != 0 && ownerIsUs) ? Verdict::Running : Verdict::Inactive;
}

inline bool OwnLimitActive(Verdict v) { return v == Verdict::Running || v == Verdict::Ending; }

// One log line per episode, on the first verdict that says the object outlived its end by the grace.
inline bool OutlivedNoteDue(Verdict v, bool alreadyNoted) { return v == Verdict::Outlived && !alreadyNoted; }

}  // namespace kh2coop::limit_run
