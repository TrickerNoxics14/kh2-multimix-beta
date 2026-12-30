// The second-Keyblade slot rules (pure, no game).
// A two-weapon body (owner+0x6C8 bit 2) keeps its weapons at owner+0xD60 + 8 x slot. The game's bone path
// exe+0x3B50F0 -> 0x3B5450 -> 0x3D7600 reads that slot with no null check (exe+0x3B5D57 faults on a null weapon), and
// an ended weapon's teardown (exe+0x3EF520) zeroes its slot whatever the slot holds, so it also empties the slot of a
// successor built in the meantime. Per frame the order is: mod step (group 1 prio 12000), actor walk (prio 20000, where
// the ended blade is deleted), effect task (later). So a successor built in the step loses its slot in the walk, before
// the effect task reads it.
#pragma once
#include <cstdint>

namespace kh2coop::weapon_slot {

constexpr std::uint64_t kFirstWeaponBone = 0x4003;  // 0x4003..0x4008: odd = slot 0, even = slot 1
constexpr std::uint64_t kWeaponBoneCount = 6;
constexpr std::uint32_t kTwoWeaponFlag = 4;         // owner+0x6C8 bit 2: the body's bones come from its weapon slots

enum class BoneAction { Read, OwnPlace };

// One compare, false for every normal bone (0x3B50F0 has ~14 call sites and runs per effect per frame).
inline bool IsWeaponBoneSpec(std::uint64_t spec) { return spec - kFirstWeaponBone < kWeaponBoneCount; }
inline unsigned SlotOfSpec(std::uint64_t spec) { return static_cast<unsigned>((spec - 1) & 1); }

// The guard in front of the game's bone read: a weapon bone of a two-weapon body whose slot is empty must not be read.
// The tests run in the order of cost: the spec, the flag, then the slot (the caller reads it only when the first two hold).
inline BoneAction BoneGuard(std::uint64_t spec, std::uint32_t flags6c8, std::uint64_t slotValue) {
    if (!IsWeaponBoneSpec(spec)) return BoneAction::Read;
    if (!(flags6c8 & kTwoWeaponFlag)) return BoneAction::Read;
    return slotValue == 0 ? BoneAction::OwnPlace : BoneAction::Read;
}

// Is the actor the game just updated an ended Keyblade of ours (the dying list) or the ended taken-off blade of a look?
// Row 0 is "empty", never a match.
inline bool IsEndedBladeUpdate(std::uint64_t updated, const std::uint64_t* dying, unsigned count, std::uint64_t takenEnded) {
    if (!updated) return false;
    if (takenEnded == updated) return true;
    for (unsigned i = 0; i < count; ++i)
        if (dying[i] == updated) return true;
    return false;
}

}  // namespace kh2coop::weapon_slot
