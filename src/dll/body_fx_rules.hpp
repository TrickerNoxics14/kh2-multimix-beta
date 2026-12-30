// The effects that run on a player's Sora and his two Keyblades, on an ally (the host's, or the partner in the Limit of
// the player whose game drives him then), or on an extra figure of a
// player's Limit (limit_figure_rules.hpp), as every other game
// shows them on its copy of him (body_fx.cpp):
// the packet and the rules without the game, tested by tools/test_body_fx_rules.cpp.
//
// The player's game lists what runs on him, by number. His copy starts most of it by its own motions, at the right moment
// of the motion; the list decides what stays: what the copy never got is started, what has ended there is ended here.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace kh2coop::body_fx {

constexpr std::uint32_t kTag = 0x3932484B;  // "KH29"
constexpr std::uint16_t kVersion = 1;
constexpr int kMaxEntries = 48;
constexpr int kAllies = 2, kLimitFigures = 2;
constexpr int kFirstFigure = 1 + kAllies;
constexpr int kBodies = kFirstFigure + kLimitFigures;  // who: a player's Sora, the two allies, his Limit's figures
constexpr int kParts = 3;  // his body, his Keyblade, the second one
constexpr std::uint16_t kMaxNumber = 2000;
constexpr std::uint64_t kSendMs = 66, kSendEmptyMs = 300, kFreshMs = 1200;

#pragma pack(push, 1)
struct Entry {
    std::uint16_t number;  // in the effects file of that part
    std::uint8_t part;
    std::uint8_t once;  // it was started to play once
};
struct Packet {
    std::uint32_t tag;
    std::uint16_t ver;
    std::uint32_t build;
    std::uint32_t counter;
    std::uint16_t room;
    std::uint16_t object;  // his body: a Drive Form has another effects file
    std::uint8_t who;        // 0 his Sora; 1, 2 the allies his game drives; 3, 4 his Limit's figures
    std::uint8_t count;
    Entry entry[kMaxEntries];
};
#pragma pack(pop)
static_assert(sizeof(Entry) == 4 && offsetof(Packet, entry) == 20, "wire layout");
constexpr int PacketBytes(int count) { return 20 + count * static_cast<int>(sizeof(Entry)); }

inline bool Read(const char* buf, int n, std::uint32_t build, Packet& out) {
    if (n < PacketBytes(0)) return false;
    out = Packet {};
    std::memcpy(&out, buf, static_cast<std::size_t>(PacketBytes(0)));
    if (out.tag != kTag || out.ver != kVersion || out.build != build || out.who >= kBodies || out.count > kMaxEntries || n < PacketBytes(out.count)) return false;
    std::memcpy(out.entry, buf + PacketBytes(0), static_cast<std::size_t>(out.count) * sizeof(Entry));
    for (int k = 0; k < out.count; ++k)
        if (out.entry[k].part >= kParts || out.entry[k].number > kMaxNumber || out.entry[k].once > 1) return false;
    return true;
}

// One effect of one part, as his list and his copy here have it.
struct Track {
    bool used;
    std::uint16_t number;
    std::uint8_t part;
    std::uint64_t listedSince, listedAt;  // 0: not listed yet
    std::uint64_t hereSince, hereAt;      // 0: never ran on the copy
    std::uint64_t triedAt;
    int tries;
    int faded;  // told to end this often since it was listed last
};

// The copy's own motion starts an effect within this time of the list: only what is still missing then was missed.
constexpr std::uint64_t kWaitMs = 250;
// It ran here and is over: a short one just ended a little sooner here. Only one that goes on there is started again.
constexpr std::uint64_t kAgainMs = 600;
// Gone from his list this long, it has ended there (his list comes 15 times a second; the copy's motion may run behind).
constexpr std::uint64_t kGoneMs = 700;
constexpr std::uint64_t kRetryMs = 700;
constexpr int kMaxTries = 4;
constexpr std::uint64_t kBeforeMs = 1000;

constexpr void Listed(Track& t, std::uint64_t now) {
    if (!t.listedAt || now - t.listedAt > kGoneMs) {
        t.listedSince = now;
        t.tries = 0;
        t.triedAt = 0;
        t.faded = 0;
    }
    t.listedAt = now;
}
constexpr void Here(Track& t, std::uint64_t now) {
    if (!t.hereAt || now - t.hereAt > kWaitMs) t.hereSince = now;
    t.hereAt = now;
}
// `inList`: his newest list has it; `here`: it runs on the copy now.
// `wait`: 0 for a Limit's figure, whose script starts them all: its stand-in starts none by itself.
constexpr bool StartNow(const Track& t, bool inList, bool here, std::uint64_t now, std::uint64_t wait = kWaitMs) {
    if (!inList || here || now - t.listedSince < wait || t.tries >= kMaxTries || (t.triedAt && now - t.triedAt < kRetryMs)) return false;
    const bool hadIt = t.hereAt && t.hereAt + kBeforeMs >= t.listedSince;
    return !hadIt || now - t.hereAt >= kAgainMs;
}
// One that was started here from the list has no motion behind it that could run late: it goes as soon as the list drops it.
constexpr std::uint64_t kOursGoneMs = 100;
constexpr bool EndNow(const Track& t, bool inList, bool here, std::uint64_t now) {
    if (!here || inList) return false;
    if (t.tries > 0 && !t.faded && t.listedAt && t.triedAt >= t.listedSince) return now - t.listedAt >= kOursGoneMs;
    return now - t.hereSince >= kGoneMs && (!t.listedAt || now - t.listedAt >= kGoneMs);
}
// The fade only stops new particles: one whose particles never die is still here then, and is ended at once.
constexpr bool EndHard(const Track& t) { return t.faded > 0; }
// Out of particles, and not told to go by whoever started it: its record stays with the actor (VERIFIED_OFFSETS F268).
constexpr std::uint32_t kOverFlag = 1, kNoMoreParticles = 0x10000;
constexpr bool Over(std::uint32_t flags, bool hasPart) { return !hasPart && (flags & kNoMoreParticles) && !(flags & kOverFlag); }
// An ally is one player's at a time: another one's list counts once the last is quiet (it came every 66 ms).
constexpr std::uint64_t kHandOverMs = 200;
constexpr bool TakeAlly(unsigned sender, unsigned last, std::uint64_t quietMs) { return sender == last || quietMs > kHandOverMs; }
constexpr bool Forget(const Track& t, std::uint64_t now) {
    return (!t.listedAt || now - t.listedAt > 5000) && (!t.hereAt || now - t.hereAt > 5000);
}

}  // namespace kh2coop::body_fx
