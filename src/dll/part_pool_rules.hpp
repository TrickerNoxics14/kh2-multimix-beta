// Boss part pools (sheet entries 1..5): the pure rules (no game memory; tested by tools/test_part_pool_rules.cpp).
// Design: coop-anything\local\progress\sync\designs\multipart-bosses.md (corrected design, steps 0, 2 and 3).
#pragma once
#include <cstdio>

namespace kh2coop::part_pool {

constexpr int kSlots = 5;

// Friend: what to write into our part pool so it follows the host's value. Returns the value to write, or -1 for "no
// write": the host reports no such pool (wanted < 0), our sheet has no pool there (localMax <= 0), or it already matches.
// The wanted value is clamped to [0, localMax]: a host pool larger than ours must not push our gauge past its own max.
inline int WriteValue(int wanted, int current, int localMax) {
    if (wanted < 0 || localMax <= 0) return -1;
    if (wanted > localMax) wanted = localMax;
    return wanted == current ? -1 : wanted;
}

// The parity field ' ph=c1/m1,c2/m2,...,c5/m5'; a pair is '-' when it is unreadable (readable[p] false). Returns the
// number of characters written (as snprintf), so the caller can apply its buffer guard.
inline int FormatField(char* out, int space, const int cur[kSlots], const int max[kSlots], const bool readable[kSlots]) {
    int w = std::snprintf(out, space, " ph=");
    for (int p = 0; p < kSlots && w > 0 && w < space; ++p) {
        int n = readable[p] ? std::snprintf(out + w, space - w, "%s%d/%d", p ? "," : "", cur[p], max[p])
                            : std::snprintf(out + w, space - w, "%s-", p ? "," : "");
        if (n < 0) return n;
        w += n;
    }
    return w;
}

}  // namespace kh2coop::part_pool

namespace kh2coop::enemy_hp {

// Friend: the main HP to show for a host enemy. Place and motion are drawn from the playback clock, which runs behind
// the link; HP has nothing to blend, so it is the newest the host sent (the bar follows a hit without that wait).
// A newest value below 0 means no stat block: the playback value stays.
inline int Shown(int playbackHp, int newestHp) { return newestHp >= 0 ? newestHp : playbackHp; }

}  // namespace kh2coop::enemy_hp
