// What a script call may do with an actor the game already removed (pure rules, no game access).
//
// The game's actor handles carry no generation, and a script checks "does it exist" (trap_sysobj_is_exist, exe+0x42B0E0)
// once before a long action. An actor removed during that action (B_AL110's "friend_burning" holds a party member while
// our own summon removes it) is then still moved, pushed and read through the freed block, which faults (exe+0x3C70DF).
// Here: a ring of recently removed team-0/1 actors (noted by the game's actor-free hook and by the friend-table watcher)
// and a table of the script calls that name an actor and what each answers when it names a removed one.
#pragma once
#include <atomic>
#include <cstdint>

#include "freed_actor_calls.hpp"

namespace kh2coop::freed_actor {

// What a call does when one of its actor arguments names a removed actor.
//   Skip:     left out; it returns nothing (writers: motion push, idle, move request, attach, set_pos, dump).
//   Answer:   left out; answers `answer` (is_end 1 so the script's wait ends, motion id / capture -1, flags 0).
//   ReadSelf: a pure read that answers a vector (pos, dir): it runs on the grabber (the running script's actor) instead, so the
//             script never reads the freed block and never carries the garbage on (B_AL110 sets ITS OWN position to the
//             victim's: the parity line at 14.670 shows -1.07e29 = 0xEFACCAFE read as a float).
enum class Action { Skip, Answer, ReadSelf };

struct Rule {
    unsigned table;
    unsigned index;
    unsigned argMask;  // bit i: argument i is (or leads to) an actor
    Action action;
    int answer;
};

// Argument conventions (decoded B_AL110: the script pushes the victim's 16-byte local, so an argument is either the actor's own
// handle or an object whose +4 holds it; the census resolves both, like ActorFromArg). 1/147 and 1/201 take the victim as their
// only argument; 1/148 takes (self, vector): its actor is slot 0; 1/89 takes (victim, vector, scalar).
constexpr Rule kRules[] = {
    {1, 13, 1, Action::Skip, 0},      // trap_sysobj_motion_push: writes a ring entry at actor+0x158
    {1, 14, 1, Action::Answer, 1},    // trap_sysobj_motion_is_end: 1 ends the script's wait
    {1, 15, 1, Action::Answer, -1},   // trap_sysobj_motion_id
    {1, 18, 0x23, Action::Skip, 0},   // trap_obj_attach: puts a child into the victim's child list (+0x230); slot 5 = parent
    {1, 29, 3, Action::Answer, -1},   // trap_obj_motion_capture
    {1, 74, 1, Action::Skip, 0},      // trap_obj_idle
    {1, 89, 1, Action::Skip, 0},      // trap_obj_move_request
    {1, 101, 1, Action::Answer, 0},   // trap_obj_motion_is_capture
    {1, 122, 1, Action::Skip, 0},     // trap_obj_dump (the script's mismatch path, every frame)
    {1, 147, 1, Action::ReadSelf, 0}, // trap_obj_pos
    {1, 148, 1, Action::Skip, 0},     // trap_obj_set_pos
    {1, 151, 1, Action::Answer, 0},   // trap_obj_motion_check_trigger
    {1, 201, 1, Action::ReadSelf, 0}, // trap_obj_dir
    {1, 225, 1, Action::Answer, 0},   // trap_obj_is_star
    // The same loop reads 1/238 (+0x184) on the freed block; the camera calls store into it.
    {1, 238, 1, Action::Answer, -1},  // trap_obj_motion_capture_id
    {1, 237, 0x1F, Action::Skip, 0},  // trap_command_override_top: slot 4 resolves an actor
    {6, 35, 1, Action::Skip, 0},      // trap_obj_attach_camera: stores +0x124 / +0x8C8 / +0x908
    {6, 36, 1, Action::Skip, 0},      // trap_obj_detach_camera: stores
    {6, 37, 1, Action::Answer, 0},    // trap_obj_is_attach_camera: reads +0x124
};

// Every OTHER table-1 call that resolves an actor (freed_actor_calls.hpp, generated from the exe: 274 of the 363) gets a
// default by what it returns, so a stale handle never reaches a call nobody listed. Slots 0..3 are scanned (an actor can
// sit in any of the first four arguments) unless the exe shows that the slot is never an actor (NotActors); only an argument
// that names a ringed, removed actor ever triggers a rule.
constexpr unsigned kDefaultArgMask = 0xF;
constexpr Rule kDefaultSkip{1, 0, kDefaultArgMask, Action::Skip, 0};          // kind 1: no result
constexpr Rule kDefaultAnswer{1, 0, kDefaultArgMask, Action::Answer, 0};      // kind 2: a scalar result
constexpr Rule kDefaultReadSelf{1, 0, kDefaultArgMask, Action::ReadSelf, 0};  // kind 3: a vector result

// Which argument slots the guard looks at. The game allows up to 8 arguments; the wrappers that resolve an actor in slot
// 4 or 5 (1/18, 1/237) need the scan to go past slot 3, so the bound is min(argc, kMaxScanSlots).
constexpr unsigned kMaxScanSlots = 6;
constexpr unsigned SlotsToScan(unsigned argc, unsigned argMask) {
    const unsigned n = argc < kMaxScanSlots ? argc : kMaxScanSlots;
    return argMask & ((1u << n) - 1u);
}

// Count only: a script argument is a slot = low dword + tag dword (Int 0x544E4940, Float 0x544C4640, Address 0x52444140).
// Only an Address-tagged one is meant to be a handle; the guard still tests every bit-31 value and counts a stale hit
// whose tag is not Address.
constexpr std::uint32_t kTagAddress = 0x52444140u, kTagInt = 0x544E4940u, kTagFloat = 0x544C4640u;
constexpr unsigned ArgTagBucket(std::uint64_t arg) {
    const std::uint32_t t = static_cast<std::uint32_t>(arg >> 32);
    return t == kTagAddress ? 0u : t == kTagInt ? 1u : t == kTagFloat ? 2u : 3u;
}

// Why a kind-3 (vector read) call has no stand-in and the game's own call goes ahead on the freed block.
enum class NoStandIn : unsigned { HasStandIn = 0, SelfNone = 1, SelfIsStale = 2, SelfNotLive = 3 };
constexpr NoStandIn NoStandInReason(std::uintptr_t self, std::uintptr_t stale, bool selfLive) {
    if (self == 0) return NoStandIn::SelfNone;
    if (self == stale) return NoStandIn::SelfIsStale;
    return selfLive ? NoStandIn::HasStandIn : NoStandIn::SelfNotLive;
}

constexpr bool IsDefaultRule(const Rule* r) { return r == &kDefaultSkip || r == &kDefaultAnswer || r == &kDefaultReadSelf; }

// Calls that must run on a removed actor: the game's own existence test (trap_sysobj_is_exist, exe+0x42B0E0).
constexpr bool IsGameLivenessTest(unsigned table, unsigned index) { return table == 1 && index == 94; }

// The generated row of a table-1 call, or nullptr.
constexpr const CallKind* RowOf(unsigned table, unsigned index) {
    if (table != 1) return nullptr;
    unsigned lo = 0, hi = static_cast<unsigned>(sizeof(kTable1Kinds) / sizeof(kTable1Kinds[0]));
    while (lo < hi) {
        const unsigned mid = (lo + hi) / 2;
        if (kTable1Kinds[mid].index == index) return &kTable1Kinds[mid];
        if (kTable1Kinds[mid].index < index) lo = mid + 1; else hi = mid;
    }
    return nullptr;
}

// The kind (0 none, 1 void, 2 scalar, 3 vector) of a table-1 call, or -1 when the call is not in the generated table.
constexpr int KindOf(unsigned table, unsigned index) {
    const CallKind* row = RowOf(table, index);
    return row ? row->kind : -1;
}

// The slots of a table-1 call that are never an actor. A search writes the actor it found into the box of its first argument,
// so what lies in that box before the call (the handle of an actor removed since) says nothing about the call. Leaving the
// search out kept the removed actor in the script for good: Data Final Xemnas then held a Riku who no longer existed.
constexpr unsigned NotActors(unsigned table, unsigned index) {
    const CallKind* row = RowOf(table, index);
    return row ? row->notActors : 0u;
}

// The rule of a call, or nullptr. The explicit rows win; a default row's table/index fields are not the call's (use the pointer
// only for action, answer and argMask).
constexpr const Rule* FindRule(unsigned table, unsigned index) {
    for (const Rule& r : kRules)
        if (r.table == table && r.index == index) return &r;
    if (IsGameLivenessTest(table, index)) return nullptr;
    switch (KindOf(table, index)) {
        case 1: return &kDefaultSkip;
        case 2: return &kDefaultAnswer;
        case 3: return &kDefaultReadSelf;
        default: return nullptr;
    }
}

// The slots of a call the guard looks at: the explicit rows name theirs, a default row takes every slot that can be an actor.
constexpr unsigned ActorSlots(const Rule& rule, unsigned table, unsigned index) {
    return IsDefaultRule(&rule) ? rule.argMask & ~NotActors(table, index) : rule.argMask;
}

// A ring of removed actors. Slots are atomics (the free hook runs on the main thread, script calls may run on the AI thread): a
// reader sees a whole address or none. The tick is only for the log line.
class Ring {
public:
    static constexpr unsigned kSlots = 256;

    void Note(std::uintptr_t actor, std::uint64_t tick) {
        if (actor == 0) return;
        for (unsigned i = 0; i < kSlots; ++i)
            if (addr_[i].load(std::memory_order_acquire) == actor) {
                tick_[i].store(tick, std::memory_order_release);
                return;
            }
        const unsigned slot = head_.fetch_add(1, std::memory_order_relaxed) % kSlots;
        tick_[slot].store(tick, std::memory_order_release);
        addr_[slot].store(actor, std::memory_order_release);
    }

    // False until the first Note: before any party-side actor was ever removed the script-call guard costs one load.
    bool EverNoted() const { return head_.load(std::memory_order_relaxed) != 0; }

    bool Contains(std::uintptr_t actor) const {
        if (actor == 0) return false;
        for (unsigned i = 0; i < kSlots; ++i)
            if (addr_[i].load(std::memory_order_acquire) == actor) return true;
        return false;
    }

    std::uint64_t TickOf(std::uintptr_t actor) const {
        if (actor == 0) return 0;
        for (unsigned i = 0; i < kSlots; ++i)
            if (addr_[i].load(std::memory_order_acquire) == actor) return tick_[i].load(std::memory_order_acquire);
        return 0;
    }

    // One pass that says whether the address is in the ring AND what its tick is. TickOf returns 0 for "absent", which would
    // read as an age of GetTickCount64() (machine uptime); here "absent" is the return value, never a 0 tick.
    bool TryTick(std::uintptr_t actor, std::uint64_t* tick) const {
        if (actor == 0) return false;
        for (unsigned i = 0; i < kSlots; ++i)
            if (addr_[i].load(std::memory_order_acquire) == actor) {
                *tick = tick_[i].load(std::memory_order_acquire);
                return true;
            }
        return false;
    }

    void Drop(std::uintptr_t actor) {
        if (actor == 0) return;
        for (unsigned i = 0; i < kSlots; ++i) {
            std::uintptr_t expect = actor;
            addr_[i].compare_exchange_strong(expect, 0, std::memory_order_acq_rel);
        }
    }

private:
    std::atomic<std::uintptr_t> addr_[kSlots] = {};
    std::atomic<std::uint64_t> tick_[kSlots] = {};
    std::atomic<unsigned> head_{0};
};

// The one ring of the process (world_sync.cpp's free hook and companion_sync.cpp's cell watcher note, world_census.cpp judges).
inline Ring& SharedRing() {
    static Ring ring;
    return ring;
}

enum class Verdict {
    Live,           // never noted, or the actor is (still / again) in the game's actor list (the entry stays until it expires)
    Freed,          // noted as removed and not listed: the call must not touch it
    ReusedUnlisted  // noted, not listed yet, but the block already looks built (+4 round-trips): a new actor being set up
};

// The bits of actor+0x120 the game's own existence test (trap_sysobj_is_exist -> exe+0x3BA720: listed AND (+0x120 & bits) == 0) treats
// as gone: bit 28 (set by exe+0x3B4700 at the end of every party-side removal, 0x3D6770 -> 0x3D36D0 -> 0x3B4700) and bit 19.
constexpr std::uint32_t kDyingBits = 0x10080000;
constexpr bool IsDying(std::uint32_t flags120) { return (flags120 & kDyingBits) != 0; }

// `listedNow`: the game's own list membership (IsLiveActor, exe+0x3BFB70 semantics). `looksConstructed`: only for the log.
// `dying`: +0x120 carries a dying bit (IsDying). The block of a dying actor is intact until the sweep (exe+0x3BF3B5), so this is not
// a crash cure: it makes the guard answer like the game's own is_exist. Only a noted actor can be judged Freed either way.
// An entry older than kMaxAgeMs is forgotten: no script holds a handle that long, and the block may be anything by now.
constexpr std::uint64_t kMaxAgeMs = 300000;

// The verdict of a noted, unexpired actor (Judge's tail; JudgeAged shares it so the two can never disagree).
constexpr Verdict VerdictOfNoted(bool listedNow, bool looksConstructed, bool dying) {
    // Listed and not dying: live, but the entry stays. The game's free (exe+0x3B4E80) only tells the actor's manager to take
    // it, so the actor can still be in the active list when our hook or the cell watcher notes it; dropping here would blind
    // the guard once the actor is really removed. kMaxAgeMs expires the entry; a fresh free re-notes it. Listed and dying
    // (as the game's is_exist sees it): gone for the game, so gone for the guard; the entry stays until the sweep unlinks it.
    if (listedNow && !dying) return Verdict::Live;
    if (listedNow) return Verdict::Freed;  // dying: its block is intact (the +4 round trip holds), so it is not "a reused block"
    return looksConstructed ? Verdict::ReusedUnlisted : Verdict::Freed;
}

inline Verdict Judge(Ring& ring, std::uintptr_t actor, bool listedNow, bool looksConstructed, std::uint64_t nowTick, bool dying = false) {
    if (!ring.Contains(actor)) return Verdict::Live;
    const std::uint64_t at = ring.TickOf(actor);
    if (nowTick > at && nowTick - at > kMaxAgeMs) {
        ring.Drop(actor);
        return Verdict::Live;
    }
    return VerdictOfNoted(listedNow, looksConstructed, dying);
}

// Log-only helper: Judge plus the age of the note, read ONCE before the entry can be dropped. Judge drops an entry older
// than kMaxAgeMs and returns Live; asking TickOf afterwards gives 0, which would print the machine uptime as the age.
// `known` is false when the address is not (or no longer) in the ring: the age is then unknown, never 0. The verdict and
// the ring state after the call are exactly Judge's.
struct AgedVerdict {
    Verdict verdict;
    std::uint64_t ageMs;  // now - note tick (0 when !known, or when the clock reads before the note)
    bool expired;         // the entry was older than kMaxAgeMs and was dropped by this call
    bool known;           // the entry was found in the ring
};

inline AgedVerdict JudgeAged(Ring& ring, std::uintptr_t actor, bool listedNow, bool looksConstructed, std::uint64_t nowTick,
                             bool dying = false) {
    AgedVerdict r{Verdict::Live, 0, false, false};
    std::uint64_t at = 0;
    if (!ring.TryTick(actor, &at)) return r;  // never noted, or overwritten by the other thread since the caller's Contains
    r.known = true;
    r.ageMs = nowTick > at ? nowTick - at : 0;
    if (nowTick > at && nowTick - at > kMaxAgeMs) {
        ring.Drop(actor);
        r.expired = true;
        return r;
    }
    r.verdict = VerdictOfNoted(listedNow, looksConstructed, dying);
    return r;
}

// Which readings of one script argument the guard judges: bit 0 the block the argument names (`direct`), bit 1 the actor
// the handle at that block's +4 names (`viaLink`). A script's obj argument is either an actor (its +4 is its own handle)
// or the address of a small obj struct in the script's own data whose +4 holds an actor handle (limit_goofy pc 0x224
// push.addr wp+0x20, +4 = trap_sysobj_player). When +4 names ANOTHER actor that the game still lists, the block is such a
// struct, not that actor: only the listed actor is judged. The struct's address may equal a long-removed actor's base
// (the heap reuses blocks within the note's kMaxAgeMs), and judging it would refuse a live call.
// A removed actor keeps its own handle at +4 (viaLink == direct) or garbage (unlisted): it is still judged.
constexpr unsigned kJudgeDirect = 1, kJudgeLink = 2;
constexpr unsigned CandidatesToJudge(std::uintptr_t direct, std::uintptr_t viaLink, bool viaLinkListed) {
    const bool objStruct = direct && viaLink && viaLink != direct && viaLinkListed;
    return (direct && !objStruct ? kJudgeDirect : 0u) | (viaLink ? kJudgeLink : 0u);
}

// The first 8 refusals get a log line, then one per 100.
constexpr bool ShouldLog(unsigned n) { return n >= 1 && (n <= 8 || n % 100 == 0); }

// Guard modes: 0 off, 1 on, 2 count and log only (the call goes through; shows how many stale calls an unguarded run
// makes).
constexpr bool Acts(int mode) { return mode == 1; }

}  // namespace kh2coop::freed_actor
