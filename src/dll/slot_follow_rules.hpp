#pragma once
// The file-slot fields of an actor (+0x920 / +0x928 / +0x930) name files by place; the game's actor end releases them
// by that place (exe+0x3E61F7 / 0x3E6205 / 0x3E6213 -> exe+0x39DA10), and the release guard skips a release by a place
// no entry has. A layout that moves a file must therefore keep these fields right:
//   1. a slot equal to a moved file's old place follows it at the move (FollowOnMove), unless another entry starts there;
//   2. the layout snapshot takes the entry that STARTS at a place field's value, not the first entry whose range holds it;
//   3. a census (Classify) reports every slot that names no entry start, once per layout (log only).
// No game access.
#include <cstdint>

namespace kh2coop::slot_follow {

struct Entry { std::uint64_t start, size; };  // a loaded file: where it lies now, how large
enum class Slot { Empty, EntryStart, Stale };

// The actor fields the game's refill and actor end release by place.
constexpr bool IsSlotField(unsigned fieldOffset) { return fieldOffset >= 0x920 && fieldOffset <= 0x930 && (fieldOffset & 7) == 0; }

// Does one list entry take a snapshot capture of `value`? exactOnly: it must START there (a place field); otherwise its range holds it.
constexpr bool EntryMatches(bool exactOnly, std::uint64_t start, std::uint64_t size, std::uint64_t value) {
    if (start == 0) return false;
    return exactOnly ? start == value : (value >= start && value - start < size);
}

// The place to write into a slot when the file at `oldPlace` moved to `newPlace`, or 0 to leave it. `othersAtOldPlace` = other list
// entries that start at oldPlace now (a file that moved there earlier in the same layout): the slot may name that one, so it is left.
constexpr std::uint64_t FollowOnMove(std::uint64_t fieldNow, std::uint64_t oldPlace, std::uint64_t newPlace, int othersAtOldPlace) {
    if (fieldNow == 0 || oldPlace == 0 || newPlace == 0 || oldPlace == newPlace) return 0;
    if (fieldNow != oldPlace) return 0;
    if (othersAtOldPlace > 0) return 0;
    return newPlace;
}

// What a slot value names: nothing (0), exactly the start of a loaded file, or something else (a place that has no file).
inline Slot Classify(const Entry* e, int n, std::uint64_t value) {
    if (value == 0) return Slot::Empty;
    for (int i = 0; i < n; ++i)
        if (e[i].start == value) return Slot::EntryStart;
    return Slot::Stale;
}

// ---------------------------------------------------------------------------------------------------------------------------
// An actor's motion controller (+0x158) names its motion file by place (word +0, released by exe+0x3C7880 at the
// actor's end), +0x160 a second file, and +0x170 / +0x178 point INTO the file (the motion in progress, its event
// table). When a layout moves the file, these words have to follow it like the effect pointers and the slots
// (+0x920..+0x930) do, or the actor releases the old place at its end. One pure plan decides, for one actor and one
// moved file, which words follow it: the DLL's per-move walk calls it.
enum class NoteKind { Effect, FileStart, Interior };
struct FieldNote { unsigned field; NoteKind kind; std::uint64_t oldValue, newValue; };
// secondInterior: +0x160 is carried as an INTERIOR pointer (a boss's extra set is main+offset) instead of an exact
// file start; false = exact start only.
// model: also the actor's model pointer +0xA88 (an interior pointer into its model file); the DLL sets it only for our
// own live summon actors (own_summon_rules.hpp), whose model file a Drive start's drop(5000) layout can move
// (otherwise a crash at exe+0x3CC1E9).
struct MovePolicy { std::uint64_t oldPlace, size, newPlace; bool slots, controller, interior; bool secondInterior = false; bool model = false; };

// `rd(offset)` reads one word of the actor. Writes at most `room` notes; notes that did not fit are added to `lost`. Returns the count.
template <class ReadWord>
int PlanActorMoves(ReadWord&& rd, const MovePolicy& p, FieldNote* out, int room, int& lost) {
    int n = 0;
    const auto add = [&](unsigned field, NoteKind kind, std::uint64_t oldV, std::uint64_t newV) {
        if (n < room) out[n++] = {field, kind, oldV, newV};
        else ++lost;
    };
    const auto inside = [&](std::uint64_t v) { return v >= p.oldPlace && v - p.oldPlace < p.size; };
    for (unsigned f = 0x80; f <= 0x90; f += 8) {  // effect pointers: interior pointers into the actor's .a.us
        const std::uint64_t v = rd(f);
        if (inside(v)) add(f, NoteKind::Effect, v, p.newPlace + (v - p.oldPlace));
    }
    if (p.model) {  // the model pointer (actor+0xA88), set once at the actor's init and never repaired by the game
        const std::uint64_t v = rd(0xA88);
        if (inside(v)) add(0xA88, NoteKind::Interior, v, p.newPlace + (v - p.oldPlace));
    }
    if (p.slots)
        for (unsigned f = 0x920; f <= 0x930; f += 8)
            if (rd(f) == p.oldPlace) add(f, NoteKind::FileStart, p.oldPlace, p.newPlace);
    if (p.controller) {  // the motion controller's file words (+0x158 the motion file): released by exe+0x3C7880 at its exact place
        for (unsigned f = 0x158; f <= (p.secondInterior ? 0x158u : 0x160u); f += 8)
            if (rd(f) == p.oldPlace) add(f, NoteKind::FileStart, p.oldPlace, p.newPlace);
        if (p.secondInterior) {  // +0x160 is the read-only second motion SET, never released; interior pointer or our own memory
            const std::uint64_t v = rd(0x160);
            if (inside(v)) add(0x160, NoteKind::Interior, v, p.newPlace + (v - p.oldPlace));
        }
    }
    if (p.interior)  // its interior pointers (+0x170 the motion in progress, +0x178 its event table): carried by the same offset
        for (unsigned f = 0x170; f <= 0x178; f += 8) {
            const std::uint64_t v = rd(f);
            if (inside(v)) add(f, NoteKind::Interior, v, p.newPlace + (v - p.oldPlace));
        }
    return n;
}

// The new value of one noted field when the move is applied (after the game's copy), or 0 to leave it: only a field still equal to
// what was noted moves (a repair that already moved it is left alone); a file-start word also needs no other entry at the old place.
inline std::uint64_t ResolveNote(const FieldNote& note, std::uint64_t fieldNow, const MovePolicy& p, int othersAtOldPlace) {
    if (fieldNow != note.oldValue) return 0;
    if (note.kind == NoteKind::FileStart) return FollowOnMove(fieldNow, p.oldPlace, p.newPlace, othersAtOldPlace);
    return note.newValue;
}

// ---------------------------------------------------------------------------------------------------------------------------
// +0x158 (controller word 0) is a file place the game releases at the actor's end (exe+0x3EF4A0 / 0x3EF990 ->
// exe+0x3C7880): it must be exactly an entry's start. +0x160 (controller word 1) is only READ as the second motion set
// (FindMotion, exe+0x3C7C50) and never released: for dual-wield Roxas / Riku it is our own VirtualAlloc'd composite
// (body_motion.cpp), for a boss an interior pointer into its own .mset. So it is never 'stale'; only a value that lies
// in the file heap's span but in no entry is a DANGLING read hazard (counted apart, never an ENDING actor).
enum class Word { Empty, EntryStart, InFile, Foreign, Stale, Dangling };

inline Word ClassifyControllerWord(const Entry* e, int n, std::uint64_t value, unsigned field, std::uint64_t compositeLo,
                                   std::uint64_t compositeHi) {
    if (value == 0) return Word::Empty;
    if (field != 0x160) return Classify(e, n, value) == Slot::EntryStart ? Word::EntryStart : Word::Stale;
    if (compositeHi > compositeLo && value >= compositeLo && value < compositeHi) return Word::Foreign;  // exact region first
    std::uint64_t lo = 0, hi = 0;
    for (int i = 0; i < n; ++i) {
        if (e[i].start == 0) continue;
        if (value >= e[i].start && value - e[i].start < e[i].size) return Word::InFile;
        if (lo == 0 || e[i].start < lo) lo = e[i].start;
        if (e[i].start + e[i].size > hi) hi = e[i].start + e[i].size;
    }
    return (lo != 0 && value >= lo && value < hi) ? Word::Dangling : Word::Foreign;
}

// The census mask: bits 0..2 = slots +0x920..+0x930, bit 3 (8) = stale +0x158, bit 4 (16) = DANGLING +0x160.
constexpr unsigned kBitController = 8, kBitSecondDangling = 16;
// Bits that can reach a release at an actor's end (a dangling +0x160 is a read hazard only).
constexpr unsigned kEndingBits = 7u | kBitController;

// The release guard's forwarding backstop. A file move is recorded {entry id, old place, new place, time}. A release by
// a place no entry starts at, whose place is the OLD place of a recent move, belongs to that entry: the holder named it
// before the move and nobody followed the word. `recs` run oldest first; the chain follows a file that moved more than
// once (each next record must be later than the one before). Returns true with the place the file lies at now and its
// entry id; the caller still checks that the entry (same pointer, same name) starts at that place before it releases
// anything.
struct MoveRec { std::uint64_t id, from, to, tickMs; };
inline bool ForwardPlace(const MoveRec* recs, int n, std::uint64_t place, std::uint64_t nowMs, std::uint64_t maxAgeMs,
                         std::uint64_t& finalPlace, std::uint64_t& id) {
    if (place == 0) return false;
    std::uint64_t cur = place;
    int after = -1;  // the next record must lie after this index
    bool any = false;
    for (int hop = 0; hop < 8; ++hop) {
        int pick = -1;
        for (int k = n - 1; k > after; --k)
            if (recs[k].from == cur && recs[k].to != cur && recs[k].to != 0 && nowMs - recs[k].tickMs <= maxAgeMs) { pick = k; break; }
        if (pick < 0) break;
        any = true;
        cur = recs[pick].to;
        id = recs[pick].id;
        after = pick;
    }
    if (any) finalPlace = cur;
    return any;
}

// ---------------------------------------------------------------------------------------------------------------------------
// The per-move walk writes the FINAL value into a controller word (+0x158 / +0x160 / +0x170 / +0x178) or a file slot
// (+0x920..+0x930) while the layout runs. The no-snapshot repair after the layout (RebaseControllers /
// RepointFileSlots) would read that word as a PRE-layout value and carry it again through the worn files' old ranges,
// which hold the new places whenever adjacent files slide by less than their size. So the walk records (field address,
// value it wrote) and the repair skips a word that still holds exactly that value. The value compare is the only
// staleness guard: a record alone never skips.
struct Carried { std::uint64_t addr, value; };
constexpr int kCarriedCap = 64;

// One record per field address: a word moved twice in a layout holds the LAST value written. `lost` counts records that did not fit.
inline void RecordCarried(Carried* pool, int& n, int cap, std::uint64_t addr, std::uint64_t value, int& lost) {
    for (int i = 0; i < n; ++i)
        if (pool[i].addr == addr) { pool[i].value = value; return; }
    if (n < cap) pool[n++] = {addr, value};
    else ++lost;
}

// True when the walk wrote `fieldNow` into this very field and nothing changed it since.
inline bool AlreadyFollowed(const Carried* pool, int n, std::uint64_t addr, std::uint64_t fieldNow) {
    for (int i = 0; i < n; ++i)
        if (pool[i].addr == addr) return pool[i].value == fieldNow;
    return false;
}

// What the no-snapshot repair did with one word. exactSlot: a file slot or file-start word (moves only when it equals a moved file's
// old place); otherwise a pointer carried through the first moved range that holds it. `once`: skip a word the walk already moved.
enum class RepairResult { Untouched, Carried, SkippedFollowed };
inline RepairResult RepairWord(std::uint64_t& word, std::uint64_t addr, bool exactSlot, const Carried* pool, int poolN, bool once,
                               const std::uint64_t* from, const std::uint64_t* size, const std::uint64_t* to, int n) {
    if (once && AlreadyFollowed(pool, poolN, addr, word)) return RepairResult::SkippedFollowed;  // the walk wrote this value: it is final
    for (int r = 0; r < n; ++r) {
        if (exactSlot ? word != from[r] : (word < from[r] || word - from[r] >= size[r])) continue;
        word = to[r] + (word - from[r]);
        return RepairResult::Carried;
    }
    return RepairResult::Untouched;
}

// ---------------------------------------------------------------------------------------------------------------------------
// The 'another entry starts at the old place' guard of a file-start word counts BEFORE the game's call, and only
// entries that PHYSICALLY start at the old place (+0x60, set at the end of an entry's own placement): that is the real
// ambiguity (a duplicated list). Counting planned starts (list entry +0x58) after the call would not work: the layout
// plans every entry up front and the game places files NESTED (an occupant is placed inside the outer call), so at the
// outer file's apply the count would hold in-flight outer entries, pending movers and fresh loads, none of which a word
// noted before the call can name. A word equal to the old place at note time is the moving file's (a word cannot hold
// two places). A dying Keyblade's slots are decided once, by the walk.
// Which word of a list entry says where it starts: +0x60 the physical start (the data is there), +0x58 the planned one.
constexpr unsigned OtherStartField(bool physical) { return physical ? 0x60u : 0x58u; }
// Is this list entry another file that starts at `place`?
constexpr bool EntryIsOtherAt(bool isSelf, std::uint64_t startWord, std::uint64_t place) { return !isSelf && place != 0 && startWord == place; }
// The dying-Keyblade loop (after the per-move walk) may move a slot only when the walk did not decide it: one decision per word.
// walkCovered = the walk ran for this move over the whole actor list with no note lost.
constexpr bool DyingLoopMovesSlots(bool oneDecisionOn, bool walkCovered) { return !(oneDecisionOn && walkCovered); }

}  // namespace kh2coop::slot_follow
