// The pure rules for a look's "ask in flight" record (no game access). A look's filesPending says "its files are on their
// way". The game's drop(5000) (our own Drive's task) and our own layouts free the files without telling the record, and
// the wait for them would last until the 15 s time-out (an 8 s Drive ends first, so the friend's Drive look never shows).
// The file-list ENTRIES of the slot decide whether an ask is live; the slot table (g_groupObject) alone does not
// (OnLookDrop zeroes it only in some cases).
#pragma once

#include <cstdint>

#include "two_looks_rules.hpp"

namespace kh2coop::look_ask {

// After the game's drop: the pending ask is lost when the slot that owns its object has no list entry left (owner slot not
// known: when no slot has any). Entries decide; a table entry may outlive its files.
inline bool AskLostToDrop(std::uint32_t filesPending, bool ownerKnown, unsigned ownerEntries, unsigned totalEntries) {
    if (!filesPending) return false;
    return ownerKnown ? ownerEntries == 0 : totalEntries == 0;
}

enum class Audit { Waiting, Lost };
// The wait branch's backstop for drops the hook misses (a layout, ClearLookSlot, a room): reuses OtherLookAskVerdict (the audit
// the other look's wait already has). A slot that names the object and still has entries = Waiting; every naming slot stale =
// Lost; no slot names it = Lost only when both slots are empty (the grace covers the moment of the ask).
inline Audit AskAudit(std::uint32_t obj, std::uint32_t table0, std::uint32_t table1, unsigned entries0, unsigned entries1,
                      std::uint64_t msSinceAsk) {
    const std::uint32_t table[2] = {table0, table1};
    const unsigned entries[2] = {entries0, entries1};
    bool named = false;
    for (int s = 0; s < 2; ++s) {
        if (table[s] != obj) continue;
        named = true;
        if (OtherLookAskVerdict(table[s], obj, entries[s], msSinceAsk) == OtherAsk::Wait) return Audit::Waiting;
    }
    if (named) return Audit::Lost;
    return (entries0 + entries1 == 0 && msSinceAsk >= kSlotStaleGraceMs) ? Audit::Lost : Audit::Waiting;
}

// The peer is plain again and the look it was asked for was never worn: the record is stale (it poisoned the next ask of the
// same object in chaos25v) and its loaded, unworn files must be released.
inline bool PlainDropsAsk(std::uint32_t filesPending, std::uint32_t shownObject, bool wantedIsBase) {
    return filesPending != 0 && wantedIsBase && shownObject != filesPending;
}

constexpr std::uint64_t kReconcileFormMs = 5000, kReconcileGapMs = 1000;
constexpr int kReconcileMaxTries = 3;
// The class guard: the peer has been in a followed form for a while, the copy does not show it and nothing is queued,
// asked, refused or held: ask again (logged; it should never be needed).
inline bool ReconcileDue(std::uint64_t inFormMs, bool wantedIsForm, bool shownIsWanted, std::uint32_t requested,
                         std::uint32_t pending, std::uint32_t heapRefused, bool held, std::uint64_t sinceLastMs, int tries) {
    return wantedIsForm && !shownIsWanted && !requested && !pending && !heapRefused && !held && inFormMs >= kReconcileFormMs &&
           sinceLastMs >= kReconcileGapMs && tries < kReconcileMaxTries;
}

// The pick clock of one look: which Drive object it runs for, since when, and how many reconcile tries went out. A retry (the
// reconcile net or the 'asking again' path zeroes lastPickedLook so the same object is picked again) must NOT restart it, or
// the try cap and the gap never take effect. Only another object, or a plain look in between, restarts it.
struct PickClock {
    std::uint32_t object = 0;
    std::uint64_t pickedAt = 0;
    int tries = 0;
};
inline PickClock NextPickClock(PickClock prev, std::uint32_t wanted, bool wantedIsForm, std::uint64_t now) {
    if (!wantedIsForm) return PickClock{};
    if (prev.object == wanted && prev.pickedAt != 0) return prev;
    return PickClock{wanted, now, 0};
}

}  // namespace kh2coop::look_ask
