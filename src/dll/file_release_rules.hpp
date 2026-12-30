// File-release rules (pure, no game).
// The game's release of a file by its data place (exe+0x39DA10) walks the file list for the entry whose +0x58 equals the
// place and adds 0xFFFF to that entry's use count (+2). No entry = it writes through null (crash exe+0x39DA55, seen with
// the Limit object's file handle at limit+4 after our Drive start's drop(5000), and a copy Keyblade's motion pointer at
// +0x158). The rules below decide, without touching the game, what the guard and the heal do.
#pragma once
#include <cstddef>
#include <cstdint>

namespace kh2coop::file_release {

struct FileSpan {
    std::uint64_t data;  // entry +0x58: where the file's bytes are
    std::uint64_t size;  // entry +0x50
    int group;           // entry +0x48
};

constexpr std::size_t kNoEntry = static_cast<std::size_t>(-1);

// Index of the entry whose data place is exactly `place` (what the game's release matches), kNoEntry if none.
inline std::size_t EntryAtPlace(const FileSpan* spans, std::size_t n, std::uint64_t place) {
    if (place == 0) return kNoEntry;
    for (std::size_t i = 0; i < n; ++i)
        if (spans[i].data == place) return i;
    return kNoEntry;
}

// A pointer into the file heap that no list entry covers: its file is gone (freed or moved). Zero, a pointer outside the
// heap and an interior pointer of a live file are not stale.
inline bool StaleHeapPointer(std::uint64_t p, std::uint64_t heapStart, std::uint64_t heapTop, const FileSpan* spans,
                             std::size_t n) {
    if (p == 0 || p < heapStart || p >= heapTop) return false;
    for (std::size_t i = 0; i < n; ++i)
        if (spans[i].data && p >= spans[i].data && p - spans[i].data < spans[i].size) return false;
    return true;
}

// What to do with the file the running Limit object holds (limit+4) when the game drops groups >= `from`.
enum class LimitHold { None, Keep, ZeroAfter, ZeroNow };
inline LimitHold LimitHoldAction(bool limitObjectSet, std::uint64_t heldPlace, const FileSpan* spans, std::size_t n, int from,
                                 bool canKeep) {
    if (!limitObjectSet || heldPlace == 0) return LimitHold::None;
    const std::size_t at = EntryAtPlace(spans, n, heldPlace);
    if (at == kNoEntry) return LimitHold::ZeroNow;  // already gone: the object's end would release nothing
    const int group = spans[at].group;
    if (group < from || group >= 10000) return LimitHold::None;  // the drop leaves it alone
    return canKeep ? LimitHold::Keep : LimitHold::ZeroAfter;
}

// ---- A remote copy's Keyblade left on a file of OUR Drive group, freed by our own drop ----
// An exact stale test for a field the game releases by place: no entry STARTS there (an interior pointer of a live
// file is stale too: the release matches +0x58 exactly). Small values are not pointers.
inline bool ExactStalePointer(std::uint64_t p, const FileSpan* spans, std::size_t n) {
    if (p < 0x100) return false;
    return EntryAtPlace(spans, n, p) == kNoEntry;
}

// Offset +0x158 is a file place only in a WEAPON holder: a body's +0x158 is not known to be one, so the
// exact test is applied to weapons only (bodies keep the heap-range test). The repair writes the single cached base motion set
// (g_baseWeaponMotions = the first Keyblade of g_knownCopy), so it may touch only that Keyblade's motion field.
inline bool HealUsesExactTest(bool weaponHolder, std::uint64_t off) { return weaponHolder && off == 0x158; }
inline bool HealMayRepair(bool weaponHolder, std::uint64_t off, std::uint64_t holder, std::uint64_t baseOwnerBlade) {
    return weaponHolder && off == 0x158 && baseOwnerBlade != 0 && holder == baseOwnerBlade;
}

// A body's weapon slot can hold data that is no pointer (seen around cutscene actors). Following it faults and drops the
// whole actor walk, so a holder's file words (the last ends at +0x938) are read only from readable memory.
constexpr std::size_t kHolderBytes = 0x938;
template <typename Readable>
bool HolderReadable(std::uint64_t holder, Readable&& readable) { return holder != 0 && readable(holder, kHolderBytes); }

// Our own Drive's files live in groups 5000-5049; a copy's Keyblade must not hold one (its owner frees it at its revert).
constexpr int kOurDriveGroupLo = 5000, kOurDriveGroupHi = 5049;
inline bool CopyMayUseFileGroup(int group) { return group < kOurDriveGroupLo || group > kOurDriveGroupHi; }

// The entries (group >= from, < 10000) that some holder (any copy's file pointers) points into, up to `cap`; `dropped`
// receives how many more did not fit. Holder pointers may be interior (the existing keep test is containment).
inline std::size_t KeepSetAcrossDrop(const FileSpan* spans, std::size_t n, const std::uint64_t* held, std::size_t heldCount,
                                     int from, std::size_t* kept, std::size_t cap, std::size_t& dropped) {
    std::size_t count = 0;
    dropped = 0;
    for (std::size_t i = 0; i < n; ++i) {
        if (spans[i].group < from || spans[i].group >= 10000 || !spans[i].data) continue;
        bool held_ = false;
        for (std::size_t h = 0; h < heldCount && !held_; ++h)
            held_ = held[h] >= spans[i].data && held[h] - spans[i].data < spans[i].size;
        if (!held_) continue;
        if (count < cap) kept[count++] = i;
        else ++dropped;
    }
    return count;
}

// Log lines of a counter that may fire often: the first 8, then every 100th.
inline bool ShouldLogGuard(unsigned count) { return count != 0 && (count <= 8 || count % 100 == 0); }

// ---- The game's drop(5000) under OUR OWN ending Limit Form body / weapon ----
// The keep list covers copies and mod-ended blades only. The probe names the entries (group >= from, < 10000) that an own
// lingering actor holds and no copy keeps already (indexes into `spans`, up to `cap`; the return value is the count found
// up to `cap`). LOG ONLY: no keep rule acts on it.
inline std::size_t OwnHeldNotKept(const FileSpan* spans, std::size_t n, const std::uint64_t* ownHeld, std::size_t ownCount,
                                  const std::uint64_t* copyHeld, std::size_t copyCount, int from, std::size_t* out,
                                  std::size_t cap) {
    std::size_t count = 0;
    for (std::size_t i = 0; i < n && count < cap; ++i) {
        if (spans[i].group < from || spans[i].group >= 10000 || !spans[i].data) continue;
        auto holds = [&](const std::uint64_t* h, std::size_t c) {
            for (std::size_t k = 0; k < c; ++k)
                if (h[k] >= spans[i].data && h[k] - spans[i].data < spans[i].size) return true;
            return false;
        };
        if (holds(ownHeld, ownCount) && !holds(copyHeld, copyCount)) out[count++] = i;
    }
    return count;
}
// A debug summon / Limit pick right after a form change: wait while an own old body or weapon still holds Drive
// files, give up (and say so) after maxWaitMs; maxWaitMs 0 = switched off.
enum class PickSettle { Go, Wait, GiveUp };
inline PickSettle DebugPickSettle(std::size_t ownLingering, std::uint64_t waitedMs, std::uint64_t maxWaitMs) {
    if (maxWaitMs == 0 || ownLingering == 0) return PickSettle::Go;
    return waitedMs >= maxWaitMs ? PickSettle::GiveUp : PickSettle::Wait;
}
// Rate limit for the wait's log line: the first 8, then every 100th.
inline bool ShouldLogOwnLingering(unsigned count) { return count != 0 && (count <= 8 || count % 100 == 0); }

// ---- A let-go that moves files under our own actors ----
// A look's let-go raises the group of the files only that look uses; the game's layout then packs the file heap down in
// order of place and every file ABOVE a freed one moves. A file one of OUR actors points at (shared with the copy's look)
// is kept, but kept is not safe: it moves, and the actor's pointer is repaired only after the loader is quiet (~45 ms),
// a window in which the actor ticks and reads the middle of the moved file. So a let-go waits while a freed file lies
// below a file that one of our own actors holds (compared by real place, not list order: a kept file below every freed
// one does not move).

enum class LetGoVerdict { Release, Wait };

// The wait is retried every few hundred ms: log the first 3 waits of a slot, then every 40th.
inline bool ShouldLogLetGoWait(unsigned count) { return count != 0 && (count <= 3 || count % 40 == 0); }

// ---- Pinning with two looks ----
// A look copy is not our body: the look-move repair (RetargetMovedFiles / CompleteMovedLook) follows a moved file for
// both looks, so the other look's copy (and its Keyblades) must not count as "our own actor" and hold the let-go.
// So an actor is classified by identity (never by which look is in focus):
enum class HolderKind { Skip, LookCopy, Own };

// ---- Which copies are exempt for a slot ----
// The slot's own copy never holds its own files. The per-frame retry (ReleaseUnwantedSlots) and the shuffle loop run with
// look 0 ambient while slot 1 belongs to look 1, so taking the ambient look's copy would skip the wrong one (dual Roxas,
// wearing the group-5060 P_EX100_KH1F.mset by name): the file would look unheld, be freed, and the copy would keep
// pointing at it. The slot's owners are the looks that ASKED it or JOINED it (two looks can wear
// one object in one slot): a bit mask. The exempt copies are those looks' copies, never the ambient look by chance.
// A slot with no recorded owner (or ownerRuleOn false) falls back to the ambient look's copy. `lookIds` lists every look's
// copy, both of its Keyblades and its extra Keyblade (zeros are ignored). Anything else stays an own-class holder.
inline std::size_t SlotExemptCopies(unsigned ownerMask, const std::uint64_t* lookCopies, std::size_t nLooks, std::size_t ambientLook,
                                    bool ownerRuleOn, std::uint64_t (&out)[2]) {
    std::size_t n = 0;
    if (ownerRuleOn && ownerMask != 0) {
        for (std::size_t k = 0; k < nLooks && k < 2; ++k)
            if ((ownerMask & (1u << k)) != 0 && lookCopies[k] != 0) out[n++] = lookCopies[k];
        return n;
    }
    if (ambientLook < nLooks && lookCopies[ambientLook] != 0) out[n++] = lookCopies[ambientLook];
    return n;
}
inline HolderKind HolderKindOf(std::uint64_t actor, const std::uint64_t* exempt, std::size_t nExempt, const std::uint64_t* lookIds,
                               std::size_t n) {
    for (std::size_t i = 0; i < nExempt; ++i)
        if (exempt[i] != 0 && exempt[i] == actor) return HolderKind::Skip;
    for (std::size_t i = 0; i < n; ++i)
        if (lookIds[i] != 0 && lookIds[i] == actor) return HolderKind::LookCopy;
    return HolderKind::Own;
}
// The tripwire's rate limit: the first 8 times a let-go ran with a look ambient that does not own the slot, then every 20th.
inline bool ShouldLogLetGoOwner(unsigned count) { return count != 0 && (count <= 8 || count % 20 == 0); }

// ---- An exempt copy that still uses a file ----
// The exemption assumes a look's copy never plays from its own slot's files once the slot is let go. It can:
// (a) after the look-slot hand-over ("second look moves to peer N's copy") the exempt copy is a DIFFERENT copy that shares
// a file of that slot by NAME (the alias skin's motion set is Sora's P_EX100_KH1F.mset, loaded by the other look in
// slot 1); (b) the owner mask is stale: a look that reverted and then asked the OTHER slot keeps its bit in the old slot's
// mask. (a) An exempt copy that still uses a file is a look-copy holder for that file (kept, repaired by the slot follow
// like any look copy), never a Skip. Only a Skip changes; own-class and look-copy holders keep their kind.
inline HolderKind ExemptHolderKind(HolderKind base, bool keepUsedOn, bool exemptUsesFile) {
    return base == HolderKind::Skip && keepUsedOn && exemptUsesFile ? HolderKind::LookCopy : base;
}
// (b) The owner mask of the slot a look just LEFT (it asked or joined the other slot): its bit goes (when clearOn).
inline unsigned OwnerMaskWithoutLook(unsigned mask, int lookIndex, bool clearOn) {
    return clearOn ? (mask & ~(1u << (lookIndex & 1))) : mask;
}
// The keep line's rate limit: the first 8, then every 20th.
inline bool ShouldLogLetGoKeep(unsigned count) { return count != 0 && (count <= 8 || count % 20 == 0); }

// One file of the slot's groups, as one walk of the actor list found it.
struct PinFile {
    std::uint64_t place;   // entry +0x58
    bool ownHolder;        // some own-class actor uses it
    bool lookCopyHolder;   // some look copy / look Keyblade uses it (and no own-class actor needs to be looked at further)
    bool bladeKeeps;       // the slot copy's Keyblade or an ended Keyblade keeps it (never freed, never a pin)
    bool inSlot = true;    // false = a file of ANOTHER group (the other look's, ours): it can only be held, never freed
};

// ---- The pin looks beyond the slot's own groups ----
// A let-go of one slot can free files below files that another look loaded (group 5060 can stay as orphans after that
// look's let-go kept them), and the layout packs them down under our body's model pointer. The same insertion happens on
// the ask side (an ask into 5050 moves everything above it up). So the pin must look at EVERY loaded heap file above the
// lowest file the layout will change, whatever its group.
// The second walk (after the slot walk found the lowest freed place): true for a loaded heap file outside the slot's
// groups that lies above the lowest freed place. Groups >= 10000 are let-go leftovers (never held); unloaded entries have
// no place that moves.
inline bool PinWalkWantsFile(int group, int firstGroup, bool loaded, std::uint64_t place, std::uint64_t minFreedPlace) {
    if (group < 0 || group >= 10000) return false;
    if (group >= firstGroup && group < firstGroup + 3) return false;  // the slot walk's own
    return loaded && place != 0 && minFreedPlace != 0 && place > minFreedPlace;
}
// The ask side: a new file asked into `askGroup` is inserted after that group's files, so every loaded file of a HIGHER group moves up.
inline bool AskMovesFile(int askGroup, int group, bool loaded, std::uint64_t place) {
    return group > askGroup && group < 10000 && loaded && place != 0;
}

// ---- The pin must never fail open because a list is full ----
// With capped lists, a held file past the cap (above a freed one) would never be seen and the verdict would be Release.
// The verdict is only "the lowest freed place lies below the highest held place", so it needs two scalars over an
// UNCAPPED walk, no lists. `maxHeldOld` counts a look copy's file as held, for the diagnostic.
struct PinScan {
    std::uint64_t minFreed = 0, maxHeld = 0, maxHeldOld = 0;
    std::size_t nSlotFiles = 0, nFreed = 0, nHeld = 0, nLookCopyOnly = 0, nOutside = 0;
    void AddSlot(const PinFile& f, bool lookCopyPinOn) {
        ++nSlotFiles;
        if (f.ownHolder || f.lookCopyHolder) maxHeldOld = f.place > maxHeldOld ? f.place : maxHeldOld;
        if (f.ownHolder || (f.lookCopyHolder && !lookCopyPinOn)) {
            ++nHeld;
            if (f.place > maxHeld) maxHeld = f.place;
        } else if (f.lookCopyHolder) {
            ++nLookCopyOnly;
        } else if (!f.bladeKeeps) {
            ++nFreed;
            if (f.place != 0 && (minFreed == 0 || f.place < minFreed)) minFreed = f.place;
        }
    }
    void AddOutside(std::uint64_t place) {  // a loaded file of another group that one of our own actors holds
        ++nOutside;
        ++nHeld;
        if (place > maxHeld) maxHeld = place;
        if (place > maxHeldOld) maxHeldOld = place;
    }
    LetGoVerdict Verdict() const { return minFreed != 0 && maxHeld > minFreed ? LetGoVerdict::Wait : LetGoVerdict::Release; }
    bool OldPinWouldWait() const { return minFreed != 0 && maxHeldOld > minFreed; }
};
// The new wait that only the uncapped walk found is logged: the first 3, then every 40th.
inline bool ShouldLogPinFailsafe(unsigned count) { return count != 0 && (count <= 3 || count % 40 == 0); }

// The postponed ask / let-go wait is logged: the first, then every 20th.
inline bool ShouldLogSlotWait(unsigned count) { return count == 1 || (count != 0 && count % 20 == 0); }

}  // namespace kh2coop::file_release
