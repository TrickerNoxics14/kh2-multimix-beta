// The rules for moving an AI thread's script pointer with its file (pure arithmetic, no game). A thread's +0 holds the
// address of its script inside a loaded model file. The game never repoints it when the layout moves the file, so the mod
// notes every such thread before the move and writes the shifted pointer after it, only if the thread still holds the
// noted value (as the effect and BART notes do).
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdio>

#include "ai_stop_rules.hpp"
#include "limit_run.hpp"

namespace kh2coop::ai_follow {

// FlagEnd: end the thread the flag-only way (flag 2 set, owner count dropped once, exit label cleared); the game's
// Stop is never called. It stays last so the other values keep their numbers.
enum class Verdict { Leave, Shift, Stop, FlagEnd };

// Is the script inside the file's old place [oldPlace, oldPlace + size)?
constexpr bool InRange(std::uint64_t script, std::uint64_t oldPlace, std::uint64_t size) {
    return script >= oldPlace && script - oldPlace < size;
}

// The same offset into the file's new place.
constexpr std::uint64_t Shifted(std::uint64_t script, std::uint64_t oldPlace, std::uint64_t newPlace) {
    return newPlace + (script - oldPlace);
}

// After the game's move: `noted` is what the thread held before it, `current` what it holds now. A thread another
// repair already changed is left alone; a file that was read again (its old data freed, nothing was copied) cannot be
// followed, so the thread is stopped; otherwise the pointer moves.
constexpr Verdict AfterMove(std::uint64_t noted, std::uint64_t current, bool fileReread) {
    if (current != noted) return Verdict::Leave;
    return fileReread ? Verdict::Stop : Verdict::Shift;
}

// A thread of a held actor (its look files are moving) does not run this frame.
constexpr bool SkipForHeldOwner(std::uint64_t owner, bool ownerHeld) { return owner != 0 && ownerHeld; }

// ---- threads outside the home walk -----------------------------------------------------------------------------
// Our own Limit's script thread (Limit object +0x48, owner 0) is in neither the game's root list nor an actor's +0x5B0.
// A peer's Drive look can lay the heap out under the running Limit: its file is moved or read again, another file takes
// the place and the thread would run file data as a script (crash at exe+0x41C75D).

// The places an AI thread lives (creator -> home), and whether NoteAiThreads walks each.
enum class Home { RootList, FormThread, LimitObject, ActionObject, ActorD48, FieldObject, GlobalTable, DeferredQueue };

// ---- more homes ----------------------------------------------------------------------------------------------
// The homes, as bits of a mask:
//   bit 0 = the ACT thread (actor +0x4B0 = action controller +0x390 + 0x120): exe+0x3CAD00 clones the +0x5B0 thread with
//           exe+0x3E1970 (same script pointer, owner = the actor); it is in no child chain.
//   bit 1 = the HOOK thread (actor +0xD48, a player-class field: exe+0x42CA20 -> 3D76D0, run every frame by 3D7280).
//   bit 2 = field objects (+0x3A0, list exe+0xAE9688, next = handle at +0x224)   } audit only: their
//   bit 3 = the global table (8 slots of 16 bytes at exe+0x2AE5D88)             } files' other pointers
//   bit 4 = the deferred-free queue (head exe+0x2A25090, link = handle at +0x44) } are not repointed
// The move uses 3 (bits 0 and 1). The audit walks every home whatever the mask says (it must see what the move misses).
constexpr std::uint64_t kActActorOffset = 0x4B0;  // actor -> controller (+0x390) -> act thread (+0x120)
constexpr std::uint64_t kHookActorOffset = 0xD48;                                              // player-class actors only
constexpr std::uint64_t kFieldThreadOffset = 0x3A0, kFieldNextOffset = 0x224;
constexpr std::uint64_t kTableStride = 16, kTableSlots = 8;
constexpr unsigned kHomeAct = 1, kHomeHook = 2, kHomeField = 4, kHomeTable = 8, kHomeQueue = 16, kHomesShipped = kHomeAct | kHomeHook;
constexpr unsigned kHomesAll = kHomeAct | kHomeHook | kHomeField | kHomeTable | kHomeQueue;

// Does the move's walk note this home under `mask`? The homes without a mask bit are always walked.
constexpr bool Noted(Home h, unsigned mask = kHomesShipped) {
    switch (h) {
        case Home::RootList: case Home::FormThread: case Home::LimitObject: return true;
        case Home::ActionObject: return (mask & kHomeAct) != 0;
        case Home::ActorD48: return (mask & kHomeHook) != 0;
        case Home::FieldObject: return (mask & kHomeField) != 0;
        case Home::GlobalTable: return (mask & kHomeTable) != 0;
        case Home::DeferredQueue: return (mask & kHomeQueue) != 0;
    }
    return false;
}
// The audit walks every home; the move's walk only the noted ones.
constexpr bool WalksHome(bool audit, unsigned mask, Home h) { return audit || Noted(h, mask); }

// The act thread is a clone of the actor's +0x5B0 thread: accepted when its owner is the actor or its script
// pointer equals the +0x5B0 thread's (both values read before the move). Rejected when both fail.
constexpr bool ActThreadAccepted(std::uint64_t owner, std::uint64_t actor, std::uint64_t script, std::uint64_t formScript) {
    if (!actor) return false;
    return owner == actor || (script != 0 && script == formScript);
}
// +0xD48 is a field of the player class only. Class test: the actor's vtable equals the list head's (our Sora's).
constexpr bool PlayerClassActor(std::uint64_t vtable, std::uint64_t headVtable) { return vtable != 0 && vtable == headVtable; }
// The hook thread candidate must look like a thread: flags (+0x38) only bits 0 (clone) and 1 (ended), a shared key block
// (+0x58) set, and an owner (+0x60) that is 0 or on the actor list.
constexpr bool HookThreadAccepted(std::uint32_t flags, std::uint64_t sharedBlock, bool ownerZeroOrListed) {
    return (flags & ~3u) == 0 && sharedBlock != 0 && ownerZeroOrListed;
}

// C3: the audit counts a thread as unnoted when its script lies in the old range and its ADDRESS is not in the move's own
// note list (works for an overlapping move, where a shifted script may lie in the old range again).
inline bool AuditUnnoted(std::uint64_t thread, const std::uint64_t* notedThreads, unsigned n, std::uint64_t script,
                         std::uint64_t oldPlace, std::uint64_t size) {
    if (!InRange(script, oldPlace, size)) return false;
    for (unsigned i = 0; i < n; ++i)
        if (notedThreads[i] == thread) return false;
    return true;
}
// C3 / C4: 0 unnoted with notes lost (a full pool) is BLIND, never clean.
enum class AuditVerdict { Clean, Stale, Blind };
constexpr AuditVerdict AuditVerdictOf(unsigned unnoted, unsigned lost) {
    return unnoted ? AuditVerdict::Stale : (lost ? AuditVerdict::Blind : AuditVerdict::Clean);
}
// A clean audit prints at most once per 8 moves (a dirty or blind one always, under the caller's rate limit).
constexpr bool AuditCleanLinePrints(unsigned cleanCount) { return (cleanCount & 7u) == 0; }

// The Limit's thread is never shifted: its file's other users (motion players, effect, data pointer at limit+0x18/+0x80/
// +0x88/+0xE0) are not repointed either, so a shifted thread would run on with stale neighbours. After a move of its file it
// is stopped (flag-only: the Limit's own update then ends the Limit); one a repair already changed is left alone.
constexpr Verdict LimitThreadAfterMove(std::uint64_t noted, std::uint64_t current) {
    return current != noted ? Verdict::Leave : Verdict::Stop;
}

// "A Limit runs": the object exists and its end flag (bit 4 of +0x54) is clear. The pointer exe+0x2A24CC0 alone is NOT the
// test: it stays set up to 135 s after the end (limit_run.hpp).
inline bool LimitRunning(std::uint64_t object, std::uint32_t flags) { return limit_run::LimitRunsNow(object, flags); }

constexpr std::uint64_t kSettleMs = 500;     // after the Limit's end flag the thread is ended; a short settle, then the layout may run
constexpr std::uint64_t kWaitCapMs = 45000;  // a Limit that never ends: the look goes on after this (logged), never a deadlock
constexpr bool SettleOver(std::uint64_t msSinceLimitRan) { return msSinceLimitRan >= kSettleMs; }
constexpr bool WaitExpired(std::uint64_t waitedMs) { return waitedMs >= kWaitCapMs; }

// A peer's look must not ask files (the game's ask + layout, exe+0x3B68E0 family) while our game's Limit runs or in the settle after.
constexpr bool LookAskMustWait(bool limitRunsNow, bool settling) { return limitRunsNow || settling; }

// The 'not tracked but moves' budget (fx_range::ShouldLog) hid the move that mattered: a Limit file's move is always logged.
constexpr char LowerAscii(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : c; }
constexpr bool AlwaysLogMove(const char* name) {
    if (!name) return false;
    constexpr char kPrefix[] = "limit/";
    for (unsigned i = 0; kPrefix[i]; ++i)
        if (LowerAscii(name[i]) != kPrefix[i]) return false;
    return true;
}

// ---- the copy's form thread ------------------------------------------------------------------------------------
// The copy's form thread (actor +0x5B0) keeps its script pointer into its form's .mdlx while a layout moves the file. The
// game sends key 10 to every actor's +0x5B0 (exe+0x3B4C90 from the loop at exe+0x3B4270, run by every story signal
// exe+0x3AABE0: area triggers, Limit commands, Talk scripts) and its thread-key call (exe+0x3E1840) builds a program
// header from thread+0 without an ended test, so a stale pointer of an ended thread crashes as surely as a live one's
// (exe+0x3E13AF).
//
// So an ended thread is noted and shifted too (ai_stop::ShouldNoteSelf, `noteEnded`), and the copies' form threads are
// noted first, by address, outside the visit budget (`formFirst`). The DLL passes true for both.

enum class Note { Skip, Yes, BudgetSpent };

// May this thread's script be noted? The log-only audit walk passes true for both rules (it must see every thread left in
// the old place).
constexpr Note NoteVerdict(unsigned flags, bool formThread, unsigned visited, unsigned budget, bool noteEnded, bool formFirst) {
    if (!(formFirst && formThread) && visited >= budget) return Note::BudgetSpent;  // counted and logged by the caller
    return ai_stop::ShouldNoteSelf(flags, noteEnded) ? Note::Yes : Note::Skip;      // Skip: an ended thread with noteEnded false
}

// The verdict after the move for a thread noted with its flags: an ended thread is shifted like a live one. When its
// file was read again (nothing to follow) a live thread is stopped. An ended one is "stopped" too when the mod's stop only
// flags (stopIsFlagOnly: the flag is already set, so the owner count is not dropped twice, and mode 1 clears the exit
// label the game's teardown would otherwise run through the freed script); it is left when the stop is the game's own
// Stop (not idempotent: a second Stop frees +0x28 / +0x30 again). The copy's own form thread is always stopped (it ends
// through FormScriptOff, nobody else reaps it).
constexpr Verdict AfterMoveFor(unsigned flags, bool formThread, std::uint64_t noted, std::uint64_t current, bool fileReread,
                               bool stopIsFlagOnly) {
    const Verdict v = AfterMove(noted, current, fileReread);
    if (v == Verdict::Stop && ai_stop::EndedFlag(flags) && !formThread && !stopIsFlagOnly) return Verdict::Leave;
    return v;
}

// The act (+0x4B0) and hook (+0xD48) homes are owned by the actor, whose own end (3CAEC0 / 3E1410) stops and frees
// the clone again; the game's Stop is not idempotent (double free of +0x28/+0x30). So without flag-only stops (mode 0)
// these two homes never reach the game's Stop, live or ended. The DLL always stops flag-only (modes 1 / 2).
//
// Leaving such a thread alone keeps thread+0 on the stale script of a file that was read again: a live act / hook thread
// is entered by the run step (exe+0x3E1C80 -> the interpreter exe+0x41B400), an ended one by the game's teardown
// (exe+0x3E1410 runs the exit label +0x40 through the script when it is not 0). The same holds for any ended non-form
// thread in mode 0. `flagEndInMode0` ends them the flag-only way instead: exe+0x3E1C80 returns 1 for an ended childless
// thread (its owner's own end then stops and frees it once), and the cleared exit label no longer runs through the stale
// script. A live thread of the other homes keeps the game's Stop. With the default (false) they are left alone.
constexpr Verdict AfterMoveForHome(Home home, unsigned flags, bool formThread, std::uint64_t noted, std::uint64_t current,
                                   bool fileReread, bool stopIsFlagOnly, bool flagEndInMode0 = false) {
    if (flagEndInMode0 && !stopIsFlagOnly && !formThread && AfterMove(noted, current, fileReread) == Verdict::Stop &&
        (home == Home::ActionObject || home == Home::ActorD48 || ai_stop::EndedFlag(flags)))
        return Verdict::FlagEnd;
    const Verdict v = AfterMoveFor(flags, formThread, noted, current, fileReread, stopIsFlagOnly);
    if (v == Verdict::Stop && !stopIsFlagOnly && (home == Home::ActionObject || home == Home::ActorD48)) return Verdict::Leave;
    return v;
}

// Defence in depth: after a layout re-resolved a form thread's program from the copy's model file; written only when it
// differs and lies inside that model file.
enum class Reresolve { Same, Write, Refuse };
constexpr Reresolve ReresolveVerdict(std::uint64_t current, std::uint64_t resolved, std::uint64_t modelStart, std::uint64_t modelSize) {
    if (!resolved || !modelStart || !modelSize || !InRange(resolved, modelStart, modelSize)) return Reresolve::Refuse;
    return resolved == current ? Reresolve::Same : Reresolve::Write;
}

// ---- the holes part of the per-move "AI notes for X" line -------------------------------------------------------
// Each clause only when its hole fired: the line comes with almost every move of a _MAGF file (the Wisdom threads are
// ended at birth), and a budget clause with a count of 0 would read as a hole.
inline constexpr char kBudgetHoleText[] = "the visit budget was reached";
inline constexpr char kFaultHoleText[] = ", the walk FAULTED (later notes lost)";
inline const char* AiNotesHoles(char* out, std::size_t room, unsigned budgetSpent, bool faulted) {
    if (!out || !room) return "";
    out[0] = '\0';
    std::size_t used = 0;
    if (budgetSpent) {
        const int n = std::snprintf(out, room, ", %u not noted: %s", budgetSpent, kBudgetHoleText);
        if (n < 0) out[0] = '\0';
        else used = static_cast<std::size_t>(n) < room ? static_cast<std::size_t>(n) : room - 1;  // cut: the text ends at room - 1
    }
    if (faulted && used + 1 < room) std::snprintf(out + used, room - used, "%s", kFaultHoleText);
    return out;
}

}  // namespace kh2coop::ai_follow
