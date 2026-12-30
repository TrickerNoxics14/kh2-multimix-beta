// Pure bookkeeping for the "file groups" census log line. No game access. The game's file list is sorted by group
// (negative groups last, 39DD70); the census shows what groups 5100-9999 (the pause menu's) hold, how many bytes own files
// (5000-5049) take, and when the set of groups changes.
#pragma once
#include <cstdint>
#include <cstdio>

namespace kh2coop::file_census {

constexpr int kMaxGroups = 48;
constexpr int kCachedGroup = 10000;  // every group >= 10000 (dropped, cached) is summed into this bucket

struct Census {
    int group[kMaxGroups]{};
    unsigned count[kMaxGroups]{};
    std::uint64_t bytes[kMaxGroups]{};
    int groups = 0;
    unsigned overflowFiles = 0;  // files whose group did not fit (more than kMaxGroups distinct groups)

    void Add(int g, std::uint64_t b) {
        if (g >= kCachedGroup) g = kCachedGroup;
        for (int i = 0; i < groups; ++i) {
            if (group[i] == g) {
                ++count[i];
                bytes[i] += b;
                return;
            }
        }
        if (groups >= kMaxGroups) {
            ++overflowFiles;
            return;
        }
        group[groups] = g;
        count[groups] = 1;
        bytes[groups] = b;
        ++groups;
    }
    unsigned CountOf(int g) const {
        for (int i = 0; i < groups; ++i)
            if (group[i] == g) return count[i];
        return 0;
    }
    std::uint64_t BytesOf(int g) const {
        for (int i = 0; i < groups; ++i)
            if (group[i] == g) return bytes[i];
        return 0;
    }
    std::uint64_t BytesIn(int lo, int hi) const {
        std::uint64_t sum = 0;
        for (int i = 0; i < groups; ++i)
            if (group[i] >= lo && group[i] <= hi) sum += bytes[i];
        return sum;
    }
    // Order-independent: changes when a group appears, goes, or holds another number of files.
    std::uint32_t Signature() const {
        std::uint32_t s = 0;
        for (int i = 0; i < groups; ++i) {
            std::uint32_t h = static_cast<std::uint32_t>(group[i]) * 2654435761u;
            h ^= (count[i] + 0x9E3779B9u) * 40503u;
            h ^= h >> 15;
            s += h * 2246822519u;
        }
        return s ^ overflowFiles;
    }
    // "group:count/KB" for every group: non-negative ascending, then negative ascending (the game's list order), then the
    // cached bucket as "10000+". Truncates with "..." when the buffer is small.
    void Format(char* out, std::size_t cap) const {
        if (!out || cap < 8) return;
        std::size_t n = 0;
        out[0] = '\0';
        for (int pass = 0; pass < 3; ++pass) {
            bool used[kMaxGroups] = {};
            for (;;) {
                int best = -1;
                for (int i = 0; i < groups; ++i) {
                    const bool inPass = pass == 0 ? group[i] >= 0 && group[i] < kCachedGroup
                                      : pass == 1 ? group[i] < 0
                                                  : group[i] == kCachedGroup;
                    if (!inPass || used[i]) continue;
                    if (best < 0 || group[i] < group[best]) best = i;
                }
                if (best < 0) break;
                used[best] = true;
                const int w = std::snprintf(out + n, cap - n, "%s%d%s:%u/%lluKB", n ? " " : "", group[best],
                                            group[best] == kCachedGroup ? "+" : "", count[best],
                                            static_cast<unsigned long long>(bytes[best] >> 10));
                if (w < 0 || static_cast<std::size_t>(w) >= cap - n) {
                    std::snprintf(out + (cap > 4 ? cap - 4 : 0), cap > 4 ? 4 : cap, "...");
                    return;
                }
                n += static_cast<std::size_t>(w);
            }
        }
        if (overflowFiles) std::snprintf(out + n, cap - n, " other:%u", overflowFiles);
    }
};

// Cadence: log when the group set changed (at most every 2 s) or every 20 s regardless; never more than maxLines in a run.
inline bool Due(bool changed, std::uint64_t lastMs, std::uint64_t nowMs, unsigned linesSoFar, unsigned maxLines) {
    if (linesSoFar >= maxLines) return false;
    if (lastMs == 0 || nowMs < lastMs) return true;
    const std::uint64_t d = nowMs - lastMs;
    return d >= 20000 || (changed && d >= 2000);
}

}  // namespace kh2coop::file_census
