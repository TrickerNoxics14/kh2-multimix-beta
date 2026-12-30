// When an enemy the host has stopped listing is really gone (used by world_sync.cpp). No game access.
//
// The host sends everything in its room once a frame, in several packets when it doesn't fit into one. Only a frame whose
// packets have ALL arrived says that something is missing from it. Judging by a frame's last packet alone and
// by how old the enemy's newest listing is would be wrong: when a frame's first packet comes in behind the next frame's
// last one several times running, or an outage ends in the middle of a frame, everything in the first packet would count
// as gone. At the MCP that is the MCP, the two allies and half of the charge plates; the friend's game removes them,
// and a boss is never made a second time.
#pragma once
#include <cstdint>

namespace kh2coop::host_listing {

constexpr int kRemembered = 32;    // frames, half a second: a packet later than that says nothing any more
constexpr int kMaxParts = 64;      // one entry each would still fit
constexpr int kMissingFrames = 4;  // so many whole frames without it: gone (the game itself drops one from its list for a moment)

class Frames {
public:
    void Clear() { *this = Frames{}; }

    // One packet of the host's frame `seq` arrived, in whatever order.
    void Part(std::uint32_t seq, int part, bool last) {
        if (part < 0 || part >= kMaxParts) return;
        Frame& frame = frames_[seq % kRemembered];
        if (frame.used && Newer(frame.seq, seq)) return;
        if (!frame.used || frame.seq != seq) frame = {seq, 0, 0, true};
        frame.arrived |= 1ull << part;
        if (last) frame.parts = part + 1;
    }

    // Is something listed for the last time in frame `lastListed` gone by now?
    bool Gone(std::uint32_t lastListed) const {
        int whole = 0;
        for (const Frame& frame : frames_) whole += frame.used && Newer(frame.seq, lastListed) && Whole(frame);
        return whole >= kMissingFrames;
    }

private:
    struct Frame {
        std::uint32_t seq = 0;
        int parts = 0;  // how many the frame has, 0 until its last one is here
        std::uint64_t arrived = 0;
        bool used = false;
    };
    static bool Newer(std::uint32_t a, std::uint32_t b) { return static_cast<std::int32_t>(a - b) > 0; }
    static bool Whole(const Frame& frame) {
        if (!frame.parts) return false;
        const std::uint64_t all = frame.parts == kMaxParts ? ~0ull : (1ull << frame.parts) - 1;
        return (frame.arrived & all) == all;
    }
    Frame frames_[kRemembered];
};

}  // namespace kh2coop::host_listing
