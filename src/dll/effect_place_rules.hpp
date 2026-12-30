#pragma once
// Which place of its table a newly started effect takes (world_mirror.cpp). An effect that loses its place while it still runs
// loses its end as well: three Reversals at once at the Twilight Thorn start more than 64 effects, the friends' copies of the
// forgotten ones never stopped, and their games ran out of drawing memory.

#include <cstddef>

namespace kh2coop::effect_place {

// An empty place, else one whose effect is over, else the oldest one's. Row: host (0 = empty), started.
template <class Row, std::size_t N, class Over>
std::size_t PlaceFor(const Row (&rows)[N], Over over) {
    for (std::size_t i = 0; i < N; ++i)
        if (rows[i].host == 0) return i;
    std::size_t oldest = 0;
    for (std::size_t i = 0; i < N; ++i) {
        if (over(rows[i])) return i;
        if (rows[i].started < rows[oldest].started) oldest = i;
    }
    return oldest;
}

}  // namespace kh2coop::effect_place
