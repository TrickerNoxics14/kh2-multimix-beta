// The effects of our Sora and our summon that no move of theirs starts, as every other game shows them (own_fx.cpp): the packet and the rules without the
// game, tested by tools/test_own_fx_rules.cpp.
//
// The sender lists every such effect that runs now, 30 times a second and at once when one starts. A receiver starts an
// effect whose number it has not seen, moves the ones that follow no body, and lets go what is gone from the list. So a
// lost packet costs nothing, and a stand-in that comes late still gets the long ones.
#pragma once
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "packet_checks.hpp"

namespace kh2coop::own_fx {

constexpr std::uint32_t kTag = 0x3332484B;  // "KH23"
constexpr std::uint16_t kVersion = 1;
constexpr int kMaxItems = 16;

enum From : std::uint8_t { kSummon0 = 0, kSummon1 = 1, kHelper = 2, kSora = 3, kLimit = 4, kItem = 5, kFromCount = 6 };  // whose effects file
enum To : std::uint8_t { kNoBody = 0, kOnSummon0 = 1, kOnSummon1 = 2, kOnSora = 3, kToCount = 4 };  // the body it follows
constexpr std::uint8_t kFading = 1;  // Item::flags: the script let it go, its particles fade
constexpr std::uint8_t kPlaced = 2;  // it follows no body: pos, rot and scale say where it is
constexpr std::uint8_t kMotion = 4;  // its motion started it, as the summon came: only for a stand-in made after that
constexpr std::uint8_t kRevive = 8;  // an item's light around a player who gets up again: kReviveSize

#pragma pack(push, 1)
struct Item {
    std::uint32_t serial;   // 1, 2, 3 ... in the sender's order
    std::uint16_t effect;   // its number in the effects file
    std::uint16_t object;   // kHelper: the helper's object; kSora: his body then (a Drive Form has another effects file);
                            // kItem: who it is used on (ItemOnPlayer, ItemOnCompanion)
    std::uint16_t c;        // the game's three plain arguments: c, a, b
    std::uint8_t a, b;
    std::uint16_t ageMs10;  // hundredths of a second since it started
    std::uint8_t from, to, flags, spare;
    float pos[3], rot[3], scale[3];
};
struct Packet {
    std::uint32_t tag;
    std::uint16_t ver;
    std::uint32_t build;
    std::uint32_t counter;
    std::uint16_t room;
    std::uint8_t count;
    std::uint8_t spare;
    Item item[kMaxItems];
};
#pragma pack(pop)
static_assert(sizeof(Item) == 54, "wire layout");
static_assert(offsetof(Packet, item) == 18, "wire layout");
constexpr int kHeadBytes = 18;
constexpr int PacketBytes(int count) { return kHeadBytes + count * static_cast<int>(sizeof(Item)); }

// Summons whose script makes other objects with effects of their own: Chicken Little's balls.
struct Helper {
    std::uint32_t summon, object;
};
constexpr Helper kHelpers[] = {{0x6C8, 0x832}};
constexpr std::uint32_t HelperOf(std::uint32_t summon) {
    for (const Helper& h : kHelpers)
        if (h.summon == summon) return h.object;
    return 0;
}
constexpr bool IsHelper(std::uint32_t object) {
    for (const Helper& h : kHelpers)
        if (h.object == object) return true;
    return false;
}

// The light of an item (exe+0x3F6B30) runs in the list every game has, on the body it is used on. The game finds that body by
// its character, and a friend's copy is a Sora too: so the packet says which player, or which companion.
constexpr std::uint16_t kPotionLight = 1;  // of the Potions' (item row +6)
constexpr float kReviveSize = 1.6f;       // the Potion's light goes round his chest: this one round his whole body
constexpr std::uintptr_t kItemOnOne = 0x3F6C66, kItemOnParty = 0x3F6CCD;  // the return places of its two starts
constexpr std::uint16_t kMaxPlayers = 6, kCompanionFrom = 0x10, kMaxCharacter = 0x20;
constexpr std::uint16_t ItemOnPlayer(unsigned player) { return static_cast<std::uint16_t>(player + 1); }
constexpr std::uint16_t ItemOnCompanion(unsigned character) {  // 0: not one that can be told
    return character > 1 && character <= kMaxCharacter ? static_cast<std::uint16_t>(kCompanionFrom + character) : 0;
}
constexpr bool ItemTargetOk(std::uint16_t object) {
    return (object >= 1 && object <= kMaxPlayers) || (object > kCompanionFrom + 1 && object <= kCompanionFrom + kMaxCharacter);
}

// Who may start an effect that is sent, by the place in the game's code: the scripts' calls, Stitch's own effects (he sits on
// the summoner's screen; exe+0x1C9C10) and the two that make a hit's flash (a stand-in never hits; a Limit's go with
// hit_fx_mirror.cpp). A summon's motions start theirs on the stand-in too, so those are not sent. The end of a Drive Form
// lights Sora up with thirteen effects of its own (exe+0x405630), and the script of a Limit Form's Limit starts Sora's own
// effects on him (Ragnarok's ring): the friends' copies play its motions, not its script.
constexpr std::uintptr_t kStartWrappers[] = {0x3B665E, 0x3B66AC, 0x3B6702};  // the return places of the three that call exe+0x2C6B30
constexpr int kWrapperFrameWords = 8;                                        // from there to the wrapper's own return place
constexpr bool IsStartWrapper(std::uintptr_t rva) {
    for (std::uintptr_t w : kStartWrappers)
        if (w == rva) return true;
    return false;
}
constexpr bool FromScript(std::uintptr_t rva) { return (rva >= 0x41B000 && rva < 0x431000) || (rva >= 0x536000 && rva < 0x537000); }
constexpr bool SharedCaller(From from, std::uintptr_t rva, bool inLimit = false) {
    if (from == kSora) return rva == 0x4056E6 || (inLimit && FromScript(rva));
    if (FromScript(rva)) return true;
    if (from == kLimit) return rva == 0x3D9B80;  // the Limit script's own start (exe+0x3D9B60)
    return (rva >= 0x1C7000 && rva < 0x1CE000) || rva == 0x3D11D4 || rva == 0x3F6466;
}

// A moment of a motion starts its effect here, on the stand-in too; but a new summon's first motion runs before the friend's
// stand-in is made, and a Drive Form's before Sora's copy wears it: they miss the light it comes with.
constexpr std::uintptr_t kMotionCaller = 0x40DF01;
constexpr int kNewBodyMs = 3000;
constexpr bool StandInMissedIt(int effectAgeMs, int standInAgeMs) { return standInAgeMs < effectAgeMs; }

// A summon comes on a stage of its own (Stitch's beach, Genie's sky, Chicken Little's road): effects its entrance move starts
// on itself, for the summoner's camera while his game hides the room. In a friend's game the room stays, so the stage would
// stand in the middle of it. What the entrance starts on Sora (the fairy dust) is no part of the stage.
constexpr int kEntranceMotion = 231;
constexpr bool IsStage(std::uintptr_t caller, int motion, bool onItself) {
    return caller == kMotionCaller && motion == kEntranceMotion && onItself;
}

constexpr float kMaxScale = 1000.0f;
constexpr float kMaxTurn = 1000000.0f;  // the game's own turns, added up as they are
constexpr std::uint8_t kMaxArg = 15;
constexpr std::uint16_t kMaxC = 30000;  // a hit's flash gives 10000, a Limit's script 30000, all others 0
constexpr std::uint16_t kMaxEffect = 2000;

inline bool ItemOk(const Item& i) {
    float place[9];
    std::memcpy(place, i.pos, sizeof(place));
    return i.serial != 0 && i.effect <= kMaxEffect && i.from < kFromCount && i.to < kToCount && i.flags <= (kFading | kPlaced | kMotion | kRevive) && i.a <= kMaxArg && i.b <= kMaxArg &&
           i.c <= kMaxC &&
           (i.from == kHelper ? IsHelper(i.object) && (i.flags & kPlaced)
            : i.from == kItem ? ItemTargetOk(i.object) && i.to == kOnSora && (i.flags & ~(kFading | kRevive)) == 0
                              : (i.from == kSora) == (i.object != 0) && (i.flags & kRevive) == 0) &&
           packet_checks::AllFiniteWithin(place, 3, packet_checks::kMaxCoord) &&
           packet_checks::AllFiniteWithin(place + 3, 3, kMaxTurn) &&
           packet_checks::AllFiniteWithin(place + 6, 3, kMaxScale);
}

// The packet in `buf`, or false when it is not one of ours, cut short, or names something no summon has.
inline bool Read(const char* buf, int n, std::uint32_t build, Packet& out) {
    if (n < kHeadBytes) return false;
    out = Packet{};
    std::memcpy(&out, buf, kHeadBytes);
    if (out.tag != kTag || out.ver != kVersion || out.build != build || out.count > kMaxItems || n < PacketBytes(out.count)) return false;
    std::memcpy(out.item, buf + kHeadBytes, static_cast<std::size_t>(out.count) * sizeof(Item));
    for (int k = 0; k < out.count; ++k)
        if (!ItemOk(out.item[k])) return false;
    return true;
}

// Newer than the last one, or the first of a game that started again (its counter fell far back or it was quiet for long).
constexpr std::uint32_t kRestartBack = 64;
constexpr std::uint64_t kQuietMs = 1000;
constexpr bool TakePacket(std::uint32_t counter, std::uint32_t last, std::uint64_t quietMs) {
    return last == 0 || counter > last || counter + kRestartBack < last || quietMs > kQuietMs;
}

// The effects a friend's copy or stand-in here started by its own motions: a packet's effect of a motion is one of them when
// the same number of the same file began in the same group since a moment before it did there.
constexpr int kSameMotionMs = 1000;
constexpr int kFirstStepsMs = 70;  // a new body's first motion starts its effects in its first steps: wait for them
struct SelfStarted {
    struct One {
        std::uint64_t group, file, at;
        std::uint16_t number;
    } one[32] = {};
    int next = 0;
    void Add(std::uint64_t group, std::uint64_t file, std::uint16_t number, std::uint64_t now) {
        one[next] = {group, file, now, number};
        next = (next + 1) % 32;
    }
    bool Has(std::uint64_t group, std::uint64_t file, std::uint16_t number, std::uint64_t now, int ageMs) const {
        for (const One& o : one)
            if (o.at && o.group == group && o.file == file && o.number == number && now - o.at <= static_cast<std::uint64_t>(ageMs) + kSameMotionMs) return true;
        return false;
    }
};

// The effect numbers a receiver already dealt with.
struct Known {
    std::uint32_t serial[64] = {};
    int next = 0;
    bool Has(std::uint32_t s) const {
        for (std::uint32_t v : serial)
            if (v == s) return true;
        return false;
    }
    void Forget(std::uint32_t s) {
        for (std::uint32_t& v : serial)
            if (v == s) v = 0;
    }
    void Add(std::uint32_t s) {
        serial[next] = s;
        next = (next + 1) % 64;
    }
};

// The game marks an effect that it lets go (exe+0x2BE8F0) with bit 0 of its state; one started with a = 1 plays once and
// carries that bit from its first moment.
constexpr bool LetGo(std::uint32_t state, std::uint8_t a) { return (state & 1) != 0 && (a & 1) == 0; }

// A short effect that began too long ago would play when its moment is over; one still running after that is a long one.
constexpr int kLateMs = 700, kLongMs = 2500;
// Those of a change of body wait for the friend's copy to change too, and a Limit's for its first move there, for as long as
// they run.
constexpr bool StartNow(int ageMs, std::uint8_t flags, std::uint8_t from) {
    return !(flags & kFading) && (ageMs <= kLateMs || ageMs >= kLongMs || (flags & kMotion) || from == kSora || from == kLimit);
}

}  // namespace kh2coop::own_fx
