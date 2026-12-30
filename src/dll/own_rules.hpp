#pragma once
// Whose gear and levels are whose (own_gear.cpp, own_character.cpp).
//   - A friend OWNS one character (level, stats, abilities, EXP, forms, munny, battle item slots) per host playthrough,
//     whatever its look. Max HP and MP are the story's (boss bonuses only): always the loaded save's, so a bonus won
//     while the friend was away is there, and one in an older save isn't counted before its fight is replayed.
//     A bonus's abilities too, and a chest's or event reward's: the file keeps which of them its list has, and a join
//     adds or takes the difference.
//   - GEAR is one set per look (separate everywhere). Only the worn look's items are out of the stock: a look change
//     swaps through the stock (Dress), and the old look's file then takes every slot from the stock (kAllLent).
//     So at a join only the look worn at leaving is carried.
//   - LENT: a slot still holding the host's item that the friend's join started with. It never goes to the stock.
//   - At the next join an owned item is written back without the stock (it left with the friend); a lent one is only
//     taken if the stock has it, else the slot keeps the host's item as a new loan.
//   - AN OLDER SAVE: the bag of a save lacks exactly what each friend wore when it was written. So a friend keeps that
//     set under the save's sum at every save of the host's it sees, and wears it again when that save is the one loaded.
//     A friend that has played since the load, or was away at the save, wears its latest set. Is the save from before that
//     set, by the save's play time, then it may hold what this story has not given yet: only what its bag has is worn.
//     Its munny and battle items follow the save the same way (Purse), with the bag they were bought from and sold to.
//   - LOAD NUMBER: the host makes a new one at every title load and new game. A friend remembers the one its latest set
//     was kept in (played since that load), and records a save only while its running game is that load's.
//   - SAVED every 2 s in the field with no menu open. The files follow the save that is loaded, and the host's are
//     written only while the link is up: a friend playing on alone changes a copy the host never sees.
//   - The host and a lone player keep gear per look too; every equip goes through the stock.
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>

namespace kh2coop::own_rules {

// The worn slots: the Keyblade, 8 armor, 8 accessories, 5 Drive Form Keyblades. Bit i of a lent mask is slot i.
constexpr int kWornSlots = 22, kArmorSlot = 1, kAccessorySlot = 9, kFormSlot = 17;

// A friend's join with the shared stock: is the kept item written without taking it from the stock? A file from before
// the loan marks (!marked) can't say: the item the host's record already holds there is taken as the host's.
constexpr bool Carried(bool sharedJoin, bool marked, std::uint32_t lent, int slot, bool sameAsHosts) {
    return sharedJoin && (marked ? ((lent >> slot) & 1u) == 0 : !sameAsHosts);
}

// The lent mask of what is worn: as many slots of an item as we have loans of it.
template <typename LoanCount>
constexpr std::uint32_t LentSlots(const std::uint16_t (&worn)[kWornSlots], LoanCount loans) {
    std::uint32_t mask = 0;
    for (int i = 0; i < kWornSlots; ++i) {
        if (!worn[i]) continue;
        int earlier = 0;
        for (int j = 0; j < i; ++j) earlier += worn[j] == worn[i];
        if (earlier < loans(worn[i])) mask |= 1u << i;
    }
    return mask;
}

// The lent mask of a look no longer worn (its items went back to the stock). A story-forced Keyblade slot was not
// swapped, so a weapon kept there keeps its own mark.
constexpr std::uint32_t kAllLent = (1u << kWornSlots) - 1;
constexpr std::uint32_t TakenOffMask(bool storyWeapon, std::uint16_t weapon, std::uint32_t lent) {
    return storyWeapon && weapon ? (kAllLent & ~1u) | (lent & 1u) : kAllLent;
}
// Does a file hold anything that is out of the stock?
constexpr bool Carries(std::uint32_t lent) { return lent != kAllLent; }

// Change what is worn into `want` through the stock. Everything leaving goes back first, so two slots can trade. A slot
// whose item isn't there keeps what it had; a slot that took that item meanwhile gives it up and keeps its own too.
template <typename Have, typename Take, typename Put>
void Dress(std::uint16_t (&worn)[kWornSlots], const std::uint16_t (&want)[kWornSlots], Have have, Take take, Put put) {
    std::uint16_t old[kWornSlots];
    for (int i = 0; i < kWornSlots; ++i) old[i] = worn[i];
    for (int i = 0; i < kWornSlots; ++i)
        if (want[i] != old[i]) {
            if (old[i]) put(old[i]);
            worn[i] = 0;
        }
    for (int i = 0; i < kWornSlots; ++i)
        if (want[i] != old[i] && want[i] && have(want[i])) {
            take(want[i]);
            worn[i] = want[i];
        }
    for (int i = 0; i < kWornSlots; ++i) {
        if (worn[i] == want[i]) continue;
        for (int s = i; s >= 0 && old[s] && worn[s] != old[s];) {
            int next = -1;
            if (!have(old[s]))
                for (int k = 0; k < kWornSlots && next < 0; ++k)
                    if (worn[k] == old[s] && old[k] != old[s]) {
                        put(worn[k]);
                        worn[k] = 0;
                        next = k;
                    }
            if (have(old[s])) {
                take(old[s]);
                worn[s] = old[s];
            }
            s = next;
        }
    }
}

// A friend playing the host's save dresses its own Sora only (row 0 of the equipment picker): Donald, Goofy and guests wear the
// host's gear, and taking it off would put a second one in the shared stock.
constexpr bool MayEquip(bool onHostsSave, int pickerRow) { return !onHostsSave || pickerRow <= 0; }

// The same friend using an item from the shared stock in the menu: his Donald and Goofy are stand-ins for the host's, who would
// get nothing for it. So it must help his own Sora, also when it is one for the whole party.
constexpr bool MayUseItem(bool onHostsSave, bool wholeParty, bool onOwnSora, bool helpsOwnSora) {
    return !onHostsSave || (wholeParty ? helpsOwnSora : onOwnSora);
}

// Whose files a load from the title works on: the host's playthrough, or our own (0).
constexpr std::uint32_t ReadyFor(std::uint32_t hostId, bool hostSave) { return hostSave ? hostId : 0; }

// May those files be written? Ours always; the host's only while we are its friend and that playthrough is still its.
constexpr bool MayKeep(std::uint32_t readyFor, std::uint32_t hostId, bool friendLinked) {
    return !readyFor || (readyFor == hostId && friendLinked);
}

// The host's load `load`, against the one a friend's set or running game belongs to (0: none, never the same).
constexpr bool SameLoad(std::uint32_t load, std::uint32_t ours) { return load && load == ours; }

// A friend's join: the save whose recorded set it wears (0: its latest set, it has played this load already).
constexpr std::uint32_t GearSave(std::uint32_t loadedSave, std::uint32_t load, std::uint32_t playedLoad) {
    return SameLoad(load, playedLoad) ? 0 : loadedSave;
}

// A loaded save with no set of ours: was it written before our latest set was kept? Both are the save's play time (60 a
// second), a set kept by an older build has none. The two games' clocks may be a little apart.
constexpr std::uint32_t kPlayTimeApart = 60 * 60 * 5;
constexpr bool FromBeforeOurSet(std::uint32_t saveTime, std::uint32_t setTime) {
    return setTime > kPlayTimeApart && saveTime < setTime - kPlayTimeApart;
}

// The sets a friend wore at the host's saves, newest last; `Entry::save` is that save's sum. A save seen again replaces its
// entry and the oldest falls out of a full table. Returns the new count.
template <typename Entry>
unsigned RememberSave(Entry* entries, unsigned count, unsigned cap, const Entry& add) {
    unsigned kept = 0;
    for (unsigned i = 0; i < count; ++i)
        if (entries[i].save != add.save) entries[kept++] = entries[i];
    if (kept == cap) {
        for (unsigned i = 1; i < kept; ++i) entries[i - 1] = entries[i];
        --kept;
    }
    entries[kept++] = add;
    return kept;
}

template <typename Entry>
const Entry* FindSave(const Entry* entries, unsigned count, std::uint32_t save) {
    for (unsigned i = 0; save && i < count; ++i)
        if (entries[i].save == save) return &entries[i];
    return nullptr;
}

// How many of `gain` items are loans coming back: only the loans no longer worn can have come back.
constexpr int LoanReturned(int gain, int loans, int worn) {
    const int off = loans - worn;
    return gain <= 0 || off <= 0 ? 0 : gain < off ? gain : off;
}

// The character, as its file holds it. Offsets: the save's, then Sora's record's.
constexpr int kMunnyAt = 0x2440, kRecordAt = 0x24F0, kFormsAt = 0x32F4, kExpAt = 0x36E0;
constexpr int kStatFirst = 4, kStatCount = 12;  // record +4 .. +0xF: HP, max HP, MP, max MP, AP .. growth, level
constexpr int kGrownFirst = 8;                  // AP onwards is put back; HP and MP before it stay the save's
constexpr int kItemsAt = 0x34, kItemBytes = 32;  // record: the 8 battle item slots, then the battle list's 8
constexpr int kAbilitiesAt = 0x54, kAbilityCount = 80, kFormCount = 5;
constexpr int kBonusesAt = 0x3704, kBonusBytes = 32;  // save: one bit per boss bonus claimed
constexpr int kFormFirst = 2, kFormBytes = 6;  // form record (0x38 each) +2 level .. +4 EXP (u32)
constexpr int kChestsAt = 0x23AC, kChestBytes = 0x34;  // save: one bit per chest or event reward taken
constexpr int kAntiAt = kFormsAt + 0x38 * 5 + 4;        // form record 5's EXP: the Anti points (u32)
constexpr std::uint32_t kCharacterMagic = 0x4332484B, kCharacterVersion = 1;  // "KH2C"
#pragma pack(push, 1)
struct Character {
    std::uint32_t magic, version, playthrough;
    std::uint8_t stats[kStatCount];
    std::uint16_t abilities[kAbilityCount];
    std::uint32_t exp;
    std::uint8_t forms[kFormCount][kFormBytes];
    // Older files end here.
    std::uint32_t munny;
    std::uint8_t items[kItemBytes];
    // Older files end here.
    std::uint8_t bonuses[kBonusBytes];
    // Older files end here.
    std::uint32_t antiPoints;
    std::uint8_t chests[kChestBytes];
};
#pragma pack(pop)

// Is what was read (`bytes` of it, the rest zero) this playthrough's character?
constexpr bool CharacterFileOk(const Character& c, std::size_t bytes, std::uint32_t playthrough) {
    return (bytes == sizeof(Character) || bytes == offsetof(Character, antiPoints) ||
            bytes == offsetof(Character, bonuses) || bytes == offsetof(Character, munny)) &&
           c.magic == kCharacterMagic && c.version == kCharacterVersion && c.playthrough == playthrough;
}

inline Character CaptureCharacter(const std::uint8_t* save, std::uint32_t playthrough) {
    const std::uint8_t* r = save + kRecordAt;
    Character c{};
    c.magic = kCharacterMagic;
    c.version = kCharacterVersion;
    c.playthrough = playthrough;
    std::memcpy(c.stats, r + kStatFirst, kStatCount);
    std::memcpy(c.abilities, r + kAbilitiesAt, sizeof(c.abilities));
    std::memcpy(&c.exp, save + kExpAt, 4);
    for (int k = 0; k < kFormCount; ++k) std::memcpy(c.forms[k], save + kFormsAt + 0x38 * k + kFormFirst, kFormBytes);
    std::memcpy(&c.munny, save + kMunnyAt, 4);
    std::memcpy(c.items, r + kItemsAt, kItemBytes);
    std::memcpy(c.bonuses, save + kBonusesAt, kBonusBytes);
    std::memcpy(&c.antiPoints, save + kAntiAt, 4);
    std::memcpy(c.chests, save + kChestsAt, kChestBytes);
    return c;
}

// One copy of an ability: a new one goes in the first empty place, switched off; the one taken is a switched-off copy
// if there is one (bit 15: switched on), and the rest keep their order.
inline void GiveAbility(std::uint16_t (&list)[kAbilityCount], std::uint16_t ability) {
    for (std::uint16_t& a : list)
        if (!a) {
            a = ability;
            return;
        }
}
inline void TakeAbility(std::uint16_t (&list)[kAbilityCount], std::uint16_t ability) {
    int at = -1;
    for (int i = 0; i < kAbilityCount; ++i)
        if ((list[i] & 0x7FFF) == ability && (at < 0 || !(list[i] & 0x8000))) at = i;
    if (at < 0) return;
    for (int i = at; i + 1 < kAbilityCount; ++i) list[i] = list[i + 1];
    list[kAbilityCount - 1] = 0;
}

// Our list made to match the rewards the save has claimed (`bytes` of bits): `had` are the ones it was kept with.
// gives(id, give) calls give(ability) for each ability reward `id` hands Sora.
template <typename Gives>
void MatchRewards(std::uint16_t (&list)[kAbilityCount], const std::uint8_t* had, const std::uint8_t* claimed, int bytes,
                  Gives gives) {
    for (const bool adding : {false, true})  // taken first: that makes room
        for (unsigned id = 0; id < static_cast<unsigned>(bytes) * 8; ++id) {
            const bool was = (had[id / 8] >> (id % 8)) & 1u, is = (claimed[id / 8] >> (id % 8)) & 1u;
            if (was == is || is != adding) continue;
            gives(id, [&](std::uint16_t ability) { adding ? GiveAbility(list, ability) : TakeAbility(list, ability); });
        }
}

// Over a save just loaded from the host. `bytes`: what our file held (0: no character of ours yet). The item slots in
// that save are the host's own items, never ours: without ours to write they are emptied (not in a new game).
template <typename Gives, typename ChestGives>
void PutCharacter(std::uint8_t* save, const Character& c, std::size_t bytes, bool newGame, Gives gives,
                  ChestGives chestGives) {
    std::uint8_t* r = save + kRecordAt;
    const bool full = bytes >= offsetof(Character, bonuses);
    if (full) std::memcpy(r + kItemsAt, c.items, kItemBytes);
    else if (!newGame) std::memset(r + kItemsAt, 0, kItemBytes);
    if (!newGame) r[4] = r[5], r[6] = r[7];  // full HP and MP: the save may be the host's game in the middle of a fight
    if (!bytes) return;
    if (full) std::memcpy(save + kMunnyAt, &c.munny, 4);
    std::memcpy(r + kGrownFirst, c.stats + (kGrownFirst - kStatFirst), kStatCount - (kGrownFirst - kStatFirst));
    std::uint16_t list[kAbilityCount];
    std::memcpy(list, c.abilities, sizeof(list));
    if (bytes >= offsetof(Character, antiPoints)) MatchRewards(list, c.bonuses, save + kBonusesAt, kBonusBytes, gives);
    if (bytes == sizeof(Character)) {
        MatchRewards(list, c.chests, save + kChestsAt, kChestBytes, chestGives);
        std::memcpy(save + kAntiAt, &c.antiPoints, 4);
    }
    std::memcpy(r + kAbilitiesAt, list, sizeof(list));
    std::memcpy(save + kExpAt, &c.exp, 4);
    for (int k = 0; k < kFormCount; ++k)
        if (c.forms[k][0])  // never had a level in it: the save's stays
            std::memcpy(save + kFormsAt + 0x38 * k + kFormFirst, c.forms[k], kFormBytes);
}

// A friend's munny and battle items when the host wrote save `save` (its sum). A table of them is one file per
// playthrough, newest last: the header, then `count` entries.
struct Purse {
    std::uint32_t save, munny;
    std::uint8_t items[kItemBytes];
};
constexpr unsigned kPurses = 128;
constexpr std::uint32_t kPurseMagic = 0x5032484B, kPurseVersion = 1;  // "KH2P"
struct PurseFile {
    std::uint32_t magic, version, count;
    Purse at[kPurses];
};
constexpr std::size_t PurseFileBytes(unsigned count) { return offsetof(PurseFile, at) + count * sizeof(Purse); }

constexpr bool PurseFileOk(const PurseFile& f, std::size_t bytes) {
    return bytes >= PurseFileBytes(0) && f.magic == kPurseMagic && f.version == kPurseVersion && f.count <= kPurses &&
           bytes == PurseFileBytes(f.count);
}

inline Purse CapturePurse(const std::uint8_t* save, std::uint32_t sum) {
    Purse p{};
    p.save = sum;
    std::memcpy(&p.munny, save + kMunnyAt, 4);
    std::memcpy(p.items, save + kRecordAt + kItemsAt, kItemBytes);
    return p;
}

// Over our character just put back: false when the loaded save has no entry, and our latest values stay.
inline bool PutPurse(std::uint8_t* save, const PurseFile& f, std::uint32_t sum) {
    const Purse* p = FindSave(f.at, f.count, sum);
    if (!p) return false;
    std::memcpy(save + kMunnyAt, &p->munny, 4);
    std::memcpy(save + kRecordAt + kItemsAt, p->items, kItemBytes);
    return true;
}

// The index of the file written last (0: not there); n when none is.
constexpr unsigned Newest(const std::uint64_t* written, unsigned n) {
    unsigned best = n;
    for (unsigned i = 0; i < n; ++i)
        if (written[i] && (best == n || written[i] > written[best])) best = i;
    return best;
}

// The look whose file a join writes back as carried. Files from before the loan marks can't say which look was worn at
// leaving, and the old build wrote the previous look last: then the look worn now is taken, if it has a file.
constexpr unsigned JoinLook(unsigned newest, bool newestMarked, unsigned wornNow, bool wornNowHasFile) {
    return !newestMarked && wornNowHasFile ? wornNow : newest;
}

}  // namespace kh2coop::own_rules
