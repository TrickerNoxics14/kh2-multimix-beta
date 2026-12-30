#pragma once
// Capability bitmask and receive robustness rules (wire v10). Header-only, no windows.h.
// Every cap is one bit of the capability datagram's `caps` word; all eight ship in wire v10, so a build advertises every
// bit it has (kOwnCaps). Receivers of kinds that may grow accept a longer tail.
#include <cstddef>
#include <cstdint>

namespace kh2coop::capability {

enum Cap : std::uint32_t {
    kCapReliable = 1u << 0,
    kCapPoseV2 = 1u << 1,
    kCapStatus = 1u << 2,
    kCapEntityIdV2 = 1u << 3,
    kCapSessionSettings = 1u << 4,
    kCapHitV2 = 1u << 5,
    kCapClaimV2 = 1u << 6,
    kCapEdition = 1u << 7,
};
constexpr std::uint32_t kOwnCaps = 0xFF;

// All bits of `cap` are set in `mask`; an empty cap is never "had".
constexpr bool HasCap(std::uint32_t mask, std::uint32_t cap) { return cap != 0 && (mask & cap) == cap; }

// A kind that may grow: at least its base size, a longer tail is ignored.
constexpr bool TailTolerant(std::size_t n, std::size_t base) { return n >= base; }

// The one edition encoding of the whole batch.
constexpr int kEditionUnknown = -1, kEditionFull = 0, kEditionBeta = 1;
constexpr int EditionFromWire(std::uint8_t wire) { return wire == 0 ? kEditionFull : (wire == 1 ? kEditionBeta : kEditionUnknown); }
// The edition bit of a join packet's flags byte (avatar_link.cpp kJoinFlagBeta has the same value).
constexpr std::uint8_t kJoinFlagBetaBit = 2;
inline std::int8_t EditionFromJoinFlags(std::uint8_t flags) { return static_cast<std::int8_t>((flags & kJoinFlagBetaBit) ? kEditionBeta : kEditionFull); }
// The host's welcome also names which of its friends (players 2 to 6) play the beta, in the flags byte's upper five bits: a friend
// hears another friend's own capability datagram only once that one is in the world, minutes after it joined.
constexpr std::uint8_t MemberBetaBit(int id) { return static_cast<std::uint8_t>(id >= 1 && id <= 5 ? 1u << (id + 2) : 0u); }
constexpr bool EditionMayBeBeta(int e) { return e != kEditionFull; }

constexpr bool CapsBecameKnown(std::uint32_t before, std::uint32_t after) { return before == 0 && after != 0; }

// True once per tag (64 distinct tags are remembered; a 65th is not stored and returns false).
class UnknownTagLog {
public:
    bool FirstTime(std::uint32_t tag) {
        for (int i = 0; i < count_; ++i)
            if (seen_[i] == tag) return false;
        if (count_ >= kCap) return false;
        seen_[count_++] = tag;
        return true;
    }
    void Reset() { count_ = 0; }

private:
    static constexpr int kCap = 64;
    std::uint32_t seen_[kCap] = {};
    int count_ = 0;
};

// The tag's little-endian bytes as four characters; a non-printable byte shows as '?'.
inline void TagText(std::uint32_t tag, char out[5]) {
    for (int i = 0; i < 4; ++i) {
        const unsigned c = (tag >> (8 * i)) & 0xFF;
        out[i] = (c >= 0x20 && c < 0x7F) ? static_cast<char>(c) : '?';
    }
    out[4] = 0;
}

}  // namespace kh2coop::capability
