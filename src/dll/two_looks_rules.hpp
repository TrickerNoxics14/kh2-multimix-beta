// The pure rules for two simultaneous Drive looks in one game (no game access). form_look.cpp keeps one LookState per
// look (g_looks[2]); these rules decide which group slot a look's files go into and which extra copy the second look is on.
#pragma once

#include <cstdint>

namespace kh2coop {

// The slot (0 or 1, group kLookGroups[slot]) look `look` asks `obj` into. An object a slot holds already keeps that slot
// (the same form on two copies is shared by the game's reference counts). Else look k's own slot, unless the other look wears
// that slot's object, then the other slot.
inline int LookSlotFor(int look, const std::uint32_t groupObject[2], std::uint32_t shown0,
                       std::uint32_t shown1, std::uint32_t obj) {
    if (obj && groupObject[0] == obj) return 0;
    if (obj && groupObject[1] == obj) return 1;
    const int own = look == 0 ? 0 : 1;
    const std::uint32_t otherShown = look == 0 ? shown1 : shown0;
    if (!(otherShown && groupObject[own] == otherShown)) return own;
    return 1 - own;
}

// What a live look needs from the group slots: the object it wears, the one whose files it waits for, the one it asked.
struct LookWants {
    std::uint32_t shown, pending, requested;
};

// A look without a live copy (look 1 whose extra copy is gone) wants no slot, whatever its fields still say.
inline LookWants LiveWants(bool hasCopy, LookWants w) {
    return hasCopy ? w : LookWants{0, 0, 0};
}

// True when some live look (`count` of them) wears, waits for or asked the object slot `slot` holds.
inline bool SlotWantedByLooks(int slot, const std::uint32_t groupObject[2], const LookWants* wants, int count) {
    const std::uint32_t held = groupObject[slot];
    if (!held) return false;
    for (int i = 0; i < count; ++i)
        if (held == wants[i].shown || held == wants[i].pending || held == wants[i].requested) return true;
    return false;
}

// The slot look `look` asks `obj` into, or -1 when none can take it now: LookSlotFor's slot if no live look wants the files
// in it, else the other slot on the same terms, else -1 (the look goes back to its base body first, or waits).
inline int LookSlotChoose(int look, const std::uint32_t groupObject[2], const LookWants wants[2], std::uint32_t obj) {
    const int first = LookSlotFor(look, groupObject, wants[0].shown, wants[1].shown, obj);
    if (obj && groupObject[first] == obj) return first;  // shared: the game counts the references
    if (!SlotWantedByLooks(first, groupObject, wants, 2)) return first;
    if (!SlotWantedByLooks(1 - first, groupObject, wants, 2)) return 1 - first;
    return -1;
}

struct ExtraCopy {
    std::uint64_t id;  // the copy (actor address)
    bool inForm;       // its player is in a Drive Form
    bool idle;         // it is back on its base look with nothing requested or moving (safe to take the look away)
    bool posed = true;  // a fresh pose with an actor arrived
};

// The extra whose pose decides what the copy `target` wears, or -1: keep what it wears. A late pose says nothing about the
// form (a long silence takes the copy itself away, PartyPlayerHere).
inline int LookPoseIndex(std::uint64_t target, const ExtraCopy* extras, unsigned count) {
    for (unsigned i = 0; i < count; ++i)
        if (extras[i].id == target) return extras[i].posed ? static_cast<int>(i) : -1;
    return -1;
}

// The extra copy (id, 0 for none) the second look is on. The first look's own copy (`firstLookCopy`) is never taken. A
// copy keeps the look while it is in a form or not yet idle; once back on its base look and idle, the look moves to the
// first other extra copy in a form, else it is freed. `alsoSkip` = the extra copy look 0 is lent to: never taken.
inline std::uint64_t SecondLookTarget(std::uint64_t current, const ExtraCopy* extras, unsigned count,
                                      std::uint64_t firstLookCopy, std::uint64_t alsoSkip = 0) {
    const ExtraCopy* cur = nullptr;
    const ExtraCopy* firstInForm = nullptr;
    for (unsigned i = 0; i < count; ++i) {
        const ExtraCopy& e = extras[i];
        if (!e.id || e.id == firstLookCopy || (alsoSkip && e.id == alsoSkip)) continue;
        if (current && e.id == current) cur = &e;
        if (!firstInForm && e.inForm && e.id != current) firstInForm = &e;
    }
    if (cur && (cur->inForm || !cur->idle)) return cur->id;
    return firstInForm ? firstInForm->id : 0;
}

// With 4+ players look 0 is bound to the canonical friend's copy, so a third friend's Drive would wait for look 1 while
// look 0 sits idle. Lend and wait: while the canonical friend is plain, look 0 may wear an extra friend's Drive Form; it is
// kept until the borrower's form is over (a canonical Drive in between waits, as under look 1's busy rule) and given back
// once the borrower is plain and idle. Only a cosmetic look moves, through the existing let-go -> gate -> ask path. Three
// players (one extra) can never lend: `count` (live extras) must be 2 or more.
// Off by default: the canonical friend (the host in every friend's game) waits during a lend.
// KH2COOP_LOOK0_LEND=1 turns it on.
constexpr int kLook0LendDefault = 0;
constexpr std::uint64_t kLook0LendCanonPlainMs = 1000;  // the canonical friend must be plain this long (a Drive next frame would wait at once)
constexpr std::uint64_t kLook0LendWaitMs = 1500;        // look 1 only finishing its revert takes the extra itself: lend after this wait

struct Look0Lend {
    bool on;                       // KH2COOP_LOOK0_LEND
    std::uint64_t current;         // the extra copy look 0 is lent to now (0 = none)
    std::uint64_t canonCopy;       // the canonical friend's copy (0 = none)
    bool canonInForm;              // the canonical friend is in a Drive Form
    std::uint64_t canonPlainMs;    // how long the canonical friend has been plain
    bool look0Idle;                // look 0 is on its base look, nothing requested / pending / held
    std::uint64_t look1Target;     // the extra copy look 1 is on (0 = none)
    bool look1InForm;              // look 1's target is in a Drive Form
    std::uint64_t waitedMs;        // how long the waiting extra has waited (any extra in a form that look 1 does not serve)
};

inline std::uint64_t Look0LendTarget(const Look0Lend& c, const ExtraCopy* extras, unsigned count) {
    if (!c.on || !c.canonCopy || count < 2) return 0;
    if (c.current) {
        for (unsigned i = 0; i < count; ++i)
            if (extras[i].id == c.current && extras[i].id != c.canonCopy && (extras[i].inForm || !extras[i].idle))
                return c.current;
    }
    if (c.canonInForm || c.canonPlainMs < kLook0LendCanonPlainMs || !c.look0Idle) return 0;
    if (!c.look1Target || !(c.look1InForm || c.waitedMs >= kLook0LendWaitMs)) return 0;
    for (unsigned i = 0; i < count; ++i) {
        const ExtraCopy& e = extras[i];
        if (!e.id || e.id == c.canonCopy || e.id == c.look1Target || e.id == c.current) continue;
        if (e.inForm) return e.id;
    }
    return 0;
}

// How long each extra friend has waited for a look. The clock lives in a file-static object so a room change, a give-back
// after a fault or a skipped peer can Clear() it: a wait that began in the old room must not count in the next one (the
// 1.5 s debounce would be skipped).
constexpr unsigned kLook0WaitSlots = 8;
struct Look0WaitClock {
    std::uint64_t since[kLook0WaitSlots]{};  // 0 = not waiting
    // waiting: returns the ms waited so far (0 on the first sight); not waiting: forgets the wait, returns 0.
    std::uint64_t Update(unsigned peer, bool waiting, std::uint64_t now) {
        if (peer >= kLook0WaitSlots) return 0;
        if (!waiting) { since[peer] = 0; return 0; }
        if (!since[peer]) since[peer] = now;  // (GetTickCount64 is never 0 in a running game)
        return now - since[peer];
    }
    // forgets every wait; returns how many were running
    unsigned Clear() {
        unsigned n = 0;
        for (std::uint64_t& s : since) { if (s) ++n; s = 0; }
        return n;
    }
};

// The word that names a look in "copy gone". Log checks count "second look: copy gone" as a look 1 event, so look 1's
// text must stay exactly as it is and look 0's must not contain "second look".
inline const char* LookGoneWord(int lookIndex) {
    return lookIndex == 1 ? "second look: copy gone" : "look 0's borrowed copy gone";
}

// g_groupObject[slot] names the object whose files we asked into a group slot. The game drops every look file at a room
// change without clearing that table, so the same form asked again would wait on files that are not loading. A table entry
// is stale when no list entry is left in the slot's groups (asks create their entries synchronously; the grace only covers
// the very moment of the ask).
constexpr std::uint64_t kSlotStaleGraceMs = 500;
inline bool SlotIsStale(std::uint32_t held, unsigned entriesInGroups, std::uint64_t msSinceAsk) {
    return held != 0 && entriesInGroups == 0 && msSinceAsk >= kSlotStaleGraceMs;
}

enum class OtherAsk { Wait, FreeStaleThenAsk, AskNormally };
// What RequireLookFiles does when the object's files are not loaded and the table names it: AskNormally = the table does not
// name it, Wait = the other look's ask is really in the list, FreeStaleThenAsk = the entry is a leftover: zero it and ask.
inline OtherAsk OtherLookAskVerdict(std::uint32_t slotObject, std::uint32_t obj, unsigned entriesInGroups,
                                    std::uint64_t msSinceAsk) {
    if (!obj || slotObject != obj) return OtherAsk::AskNormally;
    return SlotIsStale(slotObject, entriesInGroups, msSinceAsk) ? OtherAsk::FreeStaleThenAsk : OtherAsk::Wait;
}

// Our own Drive / Limit-resource release ends its wait about half a second before the game's real drop(5000). A look
// applied in between sits in the heap the drop shuffles, which crashes. The guard holds new looks from the end of the wait
// until that drop is seen, at most maxMs (kept below the 1500 ms re-apply timer so the look is never held longer than
// that). maxMs 0 = off.
inline bool PostReleaseGuardActive(std::uint64_t armedAt, std::uint64_t now, bool dropSeen, std::uint64_t maxMs) {
    return maxMs != 0 && armedAt != 0 && !dropSeen && now >= armedAt && now - armedAt < maxMs;
}

}  // namespace kh2coop
