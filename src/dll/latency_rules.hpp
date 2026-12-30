#pragma once

// Pure rules of the latency measurements (follow.cpp, load_barrier.cpp, avatar_link.cpp): no game memory, no clock of its
// own (the caller passes milliseconds). Tested by tools/test_latency_rules.cpp (no game). Measurement only: nothing here
// changes what the game or the link does.
#include <cstdint>

namespace kh2coop::latency {

// ---- Friend: from the first news of the host's new room to the start of our follow ----
enum class FollowPath : std::uint8_t { None = 0, Barrier = 1, Pose = 2 };

inline const char* PathName(FollowPath p) {
    switch (p) {
        case FollowPath::Barrier: return "barrier";
        case FollowPath::Pose: return "pose";
        default: return "none";
    }
}

struct FollowLatency {
    bool live = false;
    std::uint8_t world = 0xFF, room = 0xFF;
    std::uint64_t learnedMs = 0;
    FollowPath learnedVia = FollowPath::None;
    std::uint32_t deferrals = 0;
    const char* lastReason = nullptr;  // a string literal of the caller's, never freed

    struct Started {
        bool known = false;
        std::uint64_t ms = 0;
        FollowPath learnedVia = FollowPath::None;
        std::uint32_t deferrals = 0;
        const char* reason = nullptr;
    };

    // News that the host is in another room: the clock starts (or starts over when the host moved on again).
    void Learn(std::uint8_t w, std::uint8_t r, FollowPath via, std::uint64_t nowMs) {
        live = true;
        world = w;
        room = r;
        learnedMs = nowMs;
        learnedVia = via;
        deferrals = 0;
        lastReason = nullptr;
    }
    // Something kept our game from following yet; only while news is open.
    void Defer(const char* reason) {
        if (!live) return;
        ++deferrals;
        lastReason = reason;
    }
    // Our follow starts for this room: the answer for the log line; the record ends.
    Started Start(std::uint8_t w, std::uint8_t r, std::uint64_t nowMs) {
        Started out;
        if (live && w == world && r == room) {
            out.known = true;
            out.ms = nowMs >= learnedMs ? nowMs - learnedMs : 0;
            out.learnedVia = learnedVia;
            out.deferrals = deferrals;
            out.reason = lastReason;
        }
        live = false;
        return out;
    }
};

// ---- Host: the game's room-change request, seen again when the barrier announces the load ----
struct RequestNote {
    bool have = false;
    std::uint8_t world = 0xFF, room = 0xFF;
    std::uint64_t atMs = 0;

    void Note(std::uint8_t w, std::uint8_t r, std::uint64_t nowMs) {
        have = true;
        world = w;
        room = r;
        atMs = nowMs;
    }
    // ms since the request for this room, false when there is none, it is for another room or it is older than maxAgeMs.
    bool MsSince(std::uint8_t w, std::uint8_t r, std::uint64_t nowMs, std::uint64_t maxAgeMs, std::uint64_t* ms) const {
        if (!have || w != world || r != room || nowMs < atMs || nowMs - atMs > maxAgeMs) return false;
        *ms = nowMs - atMs;
        return true;
    }
};

// ---- World stream: offset spread and the share of frames the newest sample is behind the playback clock ----
// max - min of the (our clock - their clock) offsets of the last packets; 0 for none.
inline std::int32_t OffsetSpread(const std::int32_t* offsets, int count) {
    if (count <= 0) return 0;
    std::int32_t lowest = offsets[0], highest = offsets[0];
    for (int i = 1; i < count; ++i) {
        if (offsets[i] < lowest) lowest = offsets[i];
        if (offsets[i] > highest) highest = offsets[i];
    }
    return highest - lowest;
}

// The newest sample (sender clock) is older than the playback clock (sender clock): playback has nothing newer to show.
// Wrap safe over the 32-bit millisecond clock.
inline bool NewestBehind(std::uint32_t newestSentMs, std::uint32_t clockMs) {
    return static_cast<std::int32_t>(newestSentMs - clockMs) < 0;
}

struct StarveWindow {
    std::uint32_t frames = 0, behind = 0;
    void Note(bool isBehind) {
        ++frames;
        if (isBehind) ++behind;
    }
    void Reset() { frames = behind = 0; }
    // behind / frames in tenths of a percent, rounded; 0 for no frames.
    std::uint32_t TenthPercent() const {
        if (frames == 0) return 0;
        return static_cast<std::uint32_t>((static_cast<std::uint64_t>(behind) * 1000 + frames / 2) / frames);
    }
};

// One summary line per interval.
inline bool SummaryDue(std::uint64_t nowMs, std::uint64_t lastMs, std::uint64_t intervalMs) {
    return nowMs >= lastMs && nowMs - lastMs >= intervalMs;
}

}  // namespace kh2coop::latency
