// Crash exe+0x192085: the party list's gauge asks for the face of a copy whose files are moving; the face lookup
// (exe+0x3B57B0) hands the game a layout that is not a SEQD any more, and the sprite sequence (exe+0x192050) reads
// seq[idx] through a garbage +0x2C. Pure rules, no game access.
#pragma once
#include <cstddef>
#include <cstdint>

namespace kh2coop::hud_face_guard {

constexpr std::uint32_t kSeqdSignature = 0x44514553;
constexpr std::uint32_t kMaxLayoutBytes = 0x40000;  // the game's face layouts are a few KB; anything past this is not one
constexpr std::uint32_t kMaxCount = 4000;  // title_layout.cpp bounds every SEQD table count by this
constexpr int kMaxRefused = 8;
constexpr int kMaxTries = 3;  // a layout that stays unusable with the actor not pending is re-armed this often, then left

// The fields the game reads straight from a face layout (exe+0x192EB0 / 0x192050). SEQD header, 12 words: signature,
// version, then (count, offset) for sprites, parts, sprite groups, animations, animation groups. The five tables are
// contiguous from 0x30 in every SEQD parsed so far (title_layout.cpp), so the animation
// group offset (+0x2C, the "sequence offset" the crash read) is at least 0x30 and inside the layout. The limits are kept
// loose on purpose (the crash row is a garbage 0xFFFFFFFE): a false refusal blanks every friend face. `h` = at least 12
// readable u32 words.
inline bool FaceLayoutUsable(const std::uint32_t* h) {
    if (!h || h[0] != kSeqdSignature) return false;
    if (h[4] > kMaxCount || h[10] > kMaxCount) return false;                 // parts, animation groups
    if (h[9] > kMaxLayoutBytes || h[5] > kMaxLayoutBytes) return false;       // animations / parts tables
    if (h[11] < 0x30 || h[11] > kMaxLayoutBytes) return false;                // +0x2C: animation group table
    const std::uint64_t partsEnd = static_cast<std::uint64_t>(h[5]) + static_cast<std::uint64_t>(h[4]) * 0x14;
    return partsEnd <= kMaxLayoutBytes;
}

// A party gauge waits (its flag stays set, so it runs again later) while the actor it shows, or the one the party
// list is about to give it (gauge+0x40 still holds the old value until its update reloads it), has its files moving.
inline bool GaugeMustWait(bool shownPending, bool incomingPending) { return shownPending || incomingPending; }

// Actors whose face lookup was refused: the game clears the refresh flag before it asks and never retries a "not
// found", so the face would stay blank; each is re-armed (flag bit 0 set again) once it is no longer pending.
struct RefusalSet {
    std::uintptr_t actor[kMaxRefused] = {};
    int tries[kMaxRefused] = {};
    bool waiting[kMaxRefused] = {};
    std::uint32_t age[kMaxRefused] = {};
    std::uint32_t stamp = 0;

    // true: the refusal is kept and a re-arm will follow; false: no more waiting for this actor (or no room).
    // `countTry`: a layout that is bad (the actor not pending) counts toward the limit; a refusal because the actor is
    // pending does not (it is asked every frame until it is released).
    // A slot nobody waits on any more (re-armed, never looked up again: the actor was destroyed or no gauge shows it) is
    // taken over when no slot is free: the one with no tries first, then the oldest.
    bool Refuse(std::uintptr_t a, bool countTry = true) {
        int slot = -1;
        for (int i = 0; i < kMaxRefused; ++i)
            if (actor[i] == a) slot = i;
        if (slot < 0)
            for (int i = 0; i < kMaxRefused && slot < 0; ++i)
                if (!actor[i]) slot = i;
        if (slot < 0)
            for (int i = 0; i < kMaxRefused; ++i) {
                if (waiting[i]) continue;
                if (slot < 0 || (tries[i] == 0) > (tries[slot] == 0) ||
                    ((tries[i] == 0) == (tries[slot] == 0) && age[i] < age[slot]))
                    slot = i;
            }
        if (slot < 0) return false;
        if (actor[slot] != a) { actor[slot] = a; tries[slot] = 0; waiting[slot] = false; }
        if (countTry) {
            if (tries[slot] >= kMaxTries) return false;
            ++tries[slot];
        }
        waiting[slot] = true;
        age[slot] = ++stamp;
        return true;
    }
    // A successful lookup: forget the actor.
    void Clear(std::uintptr_t a) {
        for (int i = 0; i < kMaxRefused; ++i)
            if (actor[i] == a) { actor[i] = 0; tries[i] = 0; waiting[i] = false; }
    }
    // Actors to re-arm now (no longer pending); at most `cap` are returned. An actor refused only while pending (no
    // tries) frees its slot here: a later bad layout makes a new refusal.
    template <class PendingFn>
    int Poll(PendingFn pending, std::uintptr_t* out, int cap) {
        int n = 0;
        for (int i = 0; i < kMaxRefused; ++i) {
            if (!actor[i] || !waiting[i] || pending(actor[i])) continue;
            if (n >= cap) break;
            waiting[i] = false;
            out[n++] = actor[i];
            if (tries[i] == 0) actor[i] = 0;
        }
        return n;
    }
};

}  // namespace kh2coop::hud_face_guard
