// The file heap's layout arithmetic for the Drive / Limit area at its fullest (no game access, pure).
//
// The layout (exe+0x39D590) places the non-negative files from the heap's start in group order: a general file right
// after the one before it, and a reserved area (groups 1010, 2300-2399, 2410-2419, 2420-2429, 5000-5099 and, while its
// reservation is set, 5100-5199; the ints at exe+0x29FB42C) takes max(its reservation, its files) from its first file on,
// whatever it holds. Only groups 10000 and up are bound by the floor (the top minus the from-the-end files): below that
// nothing stops a file past the floor, and the game's mover (exe+0x39E690) then copies it onto the actor heap.
// Our own Drive (exe+0x40D000) or the Limit-resource reload (exe+0x3E7650, which runs after a Revert brings Donald and
// Goofy back) drops every group from 5000 to 9999 (exe+0x39CCA0(5000)) and asks our own form's or the party's Limit
// files into the Drive area (group 5000); form_look.cpp's OnLookDrop puts the files the copy still uses back first, so
// those come after ours. At its fullest the area holds the most of our own files and the kept ones. Area 5 (5100-5199)
// comes after the Drive area, so its files never move the kept ones (they are not counted).
#pragma once

#include <cstdint>

namespace kh2coop {

constexpr int kLayoutAreaCount = 6;
constexpr int kDriveAreaIndex = 4;

// The checks run before our own Drive or Limit files are asked, so a session's first big fill is not in the area yet.
// Our own fill counts as at least the biggest one measured (dual-wield Roxas's Limit Form, 0x328000 bytes) plus a margin;
// the most seen counts when it is more.
constexpr std::uint64_t kOwnDriveFilesAtLeast = 0x340000;
inline std::uint64_t OwnDriveFilesAtMost(std::uint64_t seenMost) {
    return seenMost > kOwnDriveFilesAtLeast ? seenMost : kOwnDriveFilesAtLeast;
}

// The reserved area group `group` falls in (0-5, the order of exe+0x29FB42C), -1 for a general file.
inline int LayoutAreaOf(int group, const std::uint32_t* reserves) {
    if (group == 1010) return 0;
    if (group >= 2300 && group <= 2399) return 1;
    if (group >= 2410 && group <= 2419) return 2;
    if (group >= 2420 && group <= 2429) return 3;
    if (group >= 5000 && group <= 5099) return 4;
    if (group >= 5100 && group <= 5199 && reserves[5] > 0) return 5;
    return -1;
}

struct DriveAreaTally {
    // general: files below group 5000 in no area; area: each area's files below 5000; kept: files from 5000 to 9999 that
    // stay across our drop; own: our own files in the Drive area now (groups 5000-5049, below the copy's look groups);
    // negative: the from-the-end files
    std::uint64_t general = 0, area[kLayoutAreaCount] = {}, kept = 0, negative = 0, own = 0;
    bool used[kLayoutAreaCount] = {};

    void Add(int group, std::uint64_t size, bool keptAcrossOurDrop, const std::uint32_t* reserves) {
        if (group < 0) {
            negative += size;
            return;
        }
        if (group >= 10000) return;  // cached files: laid out last, freed when they don't fit
        if (group >= 5000) {
            if (keptAcrossOurDrop) kept += size;
            else if (group < 5050) own += size;
            return;
        }
        const int a = LayoutAreaOf(group, reserves);
        if (a < 0) {
            general += size;
        } else {
            area[a] += size;
            used[a] = true;
        }
    }

    // Bytes from the heap's start to where the Drive area starts once our drop has run.
    std::uint64_t AreaStart(const std::uint32_t* reserves) const {
        std::uint64_t at = general;
        for (int a = 0; a < kLayoutAreaCount; ++a)
            if (used[a]) at += area[a] > reserves[a] ? area[a] : reserves[a];
        return at;
    }

    // ... to the end of the files with the Drive area at its fullest: our own files at the most of the area's
    // reservation, our own files now and `ownAtMost` (the most seen before), then the kept files.
    std::uint64_t FullestEnd(const std::uint32_t* reserves, std::uint64_t ownAtMost) const {
        std::uint64_t ours = reserves[kDriveAreaIndex];
        if (own > ours) ours = own;
        if (ownAtMost > ours) ours = ownAtMost;
        return AreaStart(reserves) + ours + kept;
    }

    // Room under the layout's floor at the fullest (`top`: the heap's top, from its start); below 0: past the floor.
    long long Spare(std::uint64_t top, const std::uint32_t* reserves, std::uint64_t ownAtMost) const {
        return static_cast<long long>(top) - static_cast<long long>(negative) -
               static_cast<long long>(FullestEnd(reserves, ownAtMost));
    }
};

// The layout as it places the files now (not at our fullest), with `extra` bytes more asked into the Drive area: a
// friend's summon stand-in, whose files its game asks into groups 5000-5099. Every reserved area takes max(its
// reservation, all its files), a general file (groups 5100-9999 too, unless 5100-5199 is reserved) its size, the
// from-the-end files come off the top, cached files (10000 and up) never count. A summon's files asked while our own
// Limit's stay in the area can push the files after them 1 MB past the floor.
struct LayoutNow {
    std::uint64_t general = 0, area[kLayoutAreaCount] = {}, negative = 0;
    bool used[kLayoutAreaCount] = {};

    void Add(int group, std::uint64_t size, const std::uint32_t* reserves) {
        if (group < 0) {
            negative += size;
            return;
        }
        if (group >= 10000) return;
        const int a = LayoutAreaOf(group, reserves);
        if (a < 0) {
            general += size;
        } else {
            area[a] += size;
            used[a] = true;
        }
    }

    // Room under the floor (`top`: the heap's top, from its start) with `extra` bytes more in the Drive area; below 0:
    // past the floor.
    long long SpareWith(std::uint64_t top, const std::uint32_t* reserves, std::uint64_t extra) const {
        std::uint64_t end = general;
        for (int a = 0; a < kLayoutAreaCount; ++a) {
            const std::uint64_t files = area[a] + (a == kDriveAreaIndex ? extra : 0);
            if (used[a] || files != 0) end += files > reserves[a] ? files : reserves[a];
        }
        return static_cast<long long>(top) - static_cast<long long>(negative) - static_cast<long long>(end);
    }
};

}  // namespace kh2coop
