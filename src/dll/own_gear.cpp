// Each player's own equipment and shortcuts, kept in kh2coop_gear_*.bin beside the game. Who owns what: own_rules.hpp.
// Put back the way the game's equip does it (exe+0x354EA0): only an item the party has (exe+0x3C4720), the old one back
// into the stock (exe+0x3C3F00), the new one out of it (exe+0x3C49C0); ability bits only for the host or a lone player
// (a friend's are own_character.cpp's) and only when the save lists the same abilities; the shortcuts as they were. Put
// back when a friend has loaded the host's save (before the room builds Sora), and when a look changes at a save point.

#include "own_gear.hpp"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "character_catalog.hpp"
#include "character_skin.hpp"
#include "common.hpp"
#include "endless_void.hpp"
#include "kept_files.hpp"
#include "own_character.hpp"
#include "own_rules.hpp"
#include "session_cap_rules.hpp"
#include "stock_sync.hpp"
#include "story_weapon_rules.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

constexpr std::uintptr_t kSave = 0x9A98B0;
constexpr std::uint32_t kSaveMagic = 0x4A32484B;  // "KH2J"
constexpr std::uintptr_t kRecord = 0x24F0;          // Sora's record
constexpr std::uintptr_t kPlayTimeAt = 0x2444;       // the save's play time, 60 a second
constexpr std::uintptr_t kForms = 0x32F4;           // + 0x38 * k: the Drive Forms' records, +0 their Keyblade
constexpr std::uintptr_t kShortcuts = 0x36F8;       // 4 x u16
constexpr std::uintptr_t kTtFlags = 0x1C90 + 0x20 * 2;  // the save's Twilight Town story flags (world 2, from flag 0x800)
constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;           // u8 world, room
constexpr std::uintptr_t kInField = ::kh2coop::offsets::kInField;       // u8: 0 while a room loads
constexpr std::uintptr_t kTitleRows = 0xB1D5D8;     // non-zero while the title's menu is up
constexpr std::uintptr_t kOpenMenu = 0x7435D0;      // u8: 0xFF = no menu
constexpr std::uintptr_t kListHead = ::kh2coop::offsets::kListHead;    // our Sora's actor (0 until the first room builds him)
constexpr std::uintptr_t kHave = 0x3C4720;          // (item) -> the party has one
constexpr std::uintptr_t kToStock = 0x3C3F00;       // (item, 100, 0): one back into the stock
constexpr std::uintptr_t kFromStock = 0x3C49C0;     // (item, 100): one out of the stock
constexpr int kFormCount = 5;

constexpr std::uint32_t kFileMagic = 0x4732484B, kFileVersion = 1;  // "KH2G"
#pragma pack(push, 1)
struct Gear {
    std::uint32_t magic, version;
    std::uint16_t weapon;
    std::uint8_t armorCount, accessoryCount;
    std::uint16_t armor[8], accessory[8];
    std::uint16_t abilities[80];
    std::uint16_t forms[kFormCount];
    std::uint16_t shortcuts[4];
    std::uint32_t lent;  // own_rules.hpp; not in older files (ReadGear)
};
#pragma pack(pop)
constexpr std::uint32_t kUnmarked = 0xFFFFFFFFu;  // a file without the loan marks

// What we wore when the host wrote a save (own_rules::RememberSave), one file per playthrough.
struct SavedGear {
    std::uint32_t save, look;
    Gear gear;
};
constexpr unsigned kSavedSets = 128;
SavedGear g_sets[kSavedSets];
// The host's save and load number we are loading (OwnGearHostSaveLoading); the number our running game belongs to, and
// the one last written beside the gear files (kh2coop_load_<playthrough>.bin).
std::uint32_t g_setTime = 0;  // the play time when our set last changed
std::uint32_t g_loadingSave = 0, g_loadingLoad = 0, g_runLoad = 0, g_markedLoad = 0;

bool g_on = false;
char g_dir[MAX_PATH] = {};
Gear g_saved[kCharacterCount]{};
bool g_haveSaved[kCharacterCount]{}, g_loaded[kCharacterCount]{};
std::uint32_t g_cacheKey = 0;  // the playthrough the cache above belongs to (0: the per-look files)
bool g_titleSeen = false, g_titleUp = false;
unsigned g_loadSerial = 0;  // OwnGearLoadSerial  // the title was up: the next save loaded may be the leader's
std::uint64_t g_lastCheck = 0;

template <typename T>
T Read(std::uintptr_t rva) {
    return *reinterpret_cast<const volatile T*>(GameBase() + rva);
}
std::uint8_t* Save() { return reinterpret_cast<std::uint8_t*>(GameBase() + kSave); }
std::uint16_t* Slot16(std::uint8_t* p) { return reinterpret_cast<std::uint16_t*>(p); }

unsigned Look() {
    const unsigned look = CharacterSkinOwnLook();
    return look < kCharacterCount ? look : 0;
}

// One file per look; a friend's (key) carries the host playthrough's id.
void PathOf(unsigned look, char* out, std::size_t size, std::uint32_t key) {
    if (key)
        std::snprintf(out, size, "%s\\kh2coop_gear_%08X_%s.bin", g_dir, key, kCharacters[look].id);
    else
        std::snprintf(out, size, "%s\\kh2coop_gear_%s.bin", g_dir, kCharacters[look].id);
}

// The cache follows the playthrough: a new key reads the files again.
std::uint32_t Key() {
    const std::uint32_t key = OwnCharacterGearKey();
    if (key != g_cacheKey) {
        g_cacheKey = key;
        for (unsigned i = 0; i < kCharacterCount; ++i) g_loaded[i] = g_haveSaved[i] = false;
    }
    return key;
}

bool ReadGear(const char* path, Gear& g) {
    OwnGearSettleFiles();
    FILE* f = nullptr;
    if (fopen_s(&f, path, "rb") != 0 || !f) return false;
    const std::size_t got = fread(&g, 1, sizeof(g), f);
    const std::size_t unmarked = sizeof(g) - sizeof(g.lent);
    if (got == unmarked) g.lent = kUnmarked;
    const bool ok = (got == sizeof(g) || got == unmarked) && g.magic == kFileMagic && g.version == kFileVersion;
    fclose(f);
    return ok;
}

unsigned ReadSets(std::uint32_t key) {
    char path[MAX_PATH];
    std::snprintf(path, sizeof(path), "%s\\kh2coop_savegear_%08X.bin", g_dir, key);
    OwnGearSettleFiles();
    FILE* f = nullptr;
    if (fopen_s(&f, path, "rb") != 0 || !f) return 0;
    const auto count = static_cast<unsigned>(fread(g_sets, sizeof(SavedGear), kSavedSets, f));
    fclose(f);
    return count;
}

void LoadPath(std::uint32_t key, char* out, std::size_t size) {
    std::snprintf(out, size, "%s\\kh2coop_load_%08X.bin", g_dir, key);
}

// The host's load number our latest set of this playthrough was kept in, and the save's play time then (0: none).
struct Played {
    std::uint32_t load, time;
};
Played LastPlayed() {
    char path[MAX_PATH];
    LoadPath(Key(), path, sizeof(path));
    Played p{};
    OwnGearSettleFiles();
    FILE* f = nullptr;
    if (fopen_s(&f, path, "rb") != 0 || !f) return p;
    if (fread(&p, 1, sizeof(p), f) < sizeof(p.load)) p = {};  // an older build kept no time
    fclose(f);
    return p;
}

// The kept set is what we wear in the running game: we have played its load.
void KeepPlayedLoad() {
    const std::uint32_t key = Key();
    if (!key || !g_runLoad || g_markedLoad == g_runLoad || !OwnCharacterMayKeep()) return;
    char path[MAX_PATH];
    LoadPath(key, path, sizeof(path));
    const Played p{g_runLoad, g_setTime ? g_setTime : LastPlayed().time};
    if (OwnGearWriteFile(path, &p, sizeof(p))) g_markedLoad = g_runLoad;
}

// The save offset of a worn slot's weapon word (0: armor or accessory).
std::size_t WeaponWordAt(int slot) {
    if (slot == 0) return kRecord;
    return slot >= own_rules::kFormSlot ? kForms + 0x38 * (slot - own_rules::kFormSlot) : 0;
}

std::uint32_t PlayTime() { return *reinterpret_cast<const std::uint32_t*>(Save() + kPlayTimeAt); }

bool Capture(Gear& g) {
    std::uint8_t* s = Save();
    if (*reinterpret_cast<const std::uint32_t*>(s) != kSaveMagic) return false;
    std::uint8_t* r = s + kRecord;
    g = {};
    g.magic = kFileMagic;
    g.version = kFileVersion;
    std::uint16_t worn[own_rules::kWornSlots];
    OwnGearOwnWorn(worn);
    g.weapon = worn[0];
    g.armorCount = r[0x10];
    g.accessoryCount = r[0x11];
    std::memcpy(g.armor, r + 0x14, sizeof(g.armor));
    std::memcpy(g.accessory, r + 0x24, sizeof(g.accessory));
    std::memcpy(g.abilities, r + 0x54, sizeof(g.abilities));
    for (int k = 0; k < kFormCount; ++k) g.forms[k] = worn[own_rules::kFormSlot + k];
    std::memcpy(g.shortcuts, s + kShortcuts, sizeof(g.shortcuts));
    g.lent = own_rules::LentSlots(worn, [](std::uint16_t item) { return StockSyncLentCount(item); });
    return true;
}

void Store(unsigned look, const Gear& g);

// In Roxas's prologue the Keyblade is the story's (story_weapon_rules.hpp): not put back, not kept.
bool WeaponIsStoryForced() {
    return story_weapon::WeaponIsStoryForced(Save() + kTtFlags);
}

// A capture about to be kept: while the story forces the weapon, the look's kept weapon stays what it was (0: none yet).
void KeepStoryWeapon(unsigned look, Gear& g);

// That look's kept gear (its file read once).
bool Have(unsigned look) {
    const std::uint32_t key = Key();
    if (!g_loaded[look]) {
        g_loaded[look] = true;
        char path[MAX_PATH];
        PathOf(look, path, sizeof(path), key);
        Gear g{};
        if (ReadGear(path, g)) {
            g_saved[look] = g;
            g_haveSaved[look] = true;
        } else if (GetFileAttributesA(path) != INVALID_FILE_ATTRIBUTES) {
            OwnGearSetAside(path);
        }
    }
    return g_haveSaved[look];
}

void KeepStoryWeapon(unsigned look, Gear& g) {
    if (!WeaponIsStoryForced()) return;
    const bool have = Have(look);
    g.weapon = have ? g_saved[look].weapon : 0;
    g.lent = (g.lent & ~1u) | (have && g_saved[look].lent != kUnmarked ? g_saved[look].lent & 1u : 0u);
}

void Store(unsigned look, const Gear& g) {
    const std::uint32_t key = Key();
    if (!OwnCharacterMayKeep()) return;  // the cache stays as the file is: written once the link is back
    char path[MAX_PATH];
    PathOf(look, path, sizeof(path), key);
    if (!OwnGearWriteFile(path, &g, sizeof(g))) {
        LogLine("own gear: %s can't be written", path);
        return;
    }
    g_saved[look] = g;
    g_haveSaved[look] = g_loaded[look] = true;
    g_setTime = PlayTime();
    g_markedLoad = 0;  // KeepPlayedLoad writes the new time
}

bool g_carry = false;                  // a friend's join with the shared stock (own_rules::Carried)
std::uint32_t g_wantLent = kUnmarked;  // the lent mask of the gear being put back
std::uint32_t g_ours = 0;              // the slots that put-back gave us: the others still hold the host's (lent)

// Slot `index` to `want`, as the game's equip does it; false when the party doesn't have it.
bool Equip(std::uint16_t* slot, std::uint16_t want, int index) {
    // A carried item is written with no stock lookup, so this comes first.
    if (!session_cap::MayPutOn(want, KeybladeItemUsable)) return false;
    if (own_rules::Carried(g_carry, g_wantLent != kUnmarked, g_wantLent, index, *slot == want)) {
        *slot = want;
        g_ours |= 1u << index;
        return true;
    }
    if (*slot == want) return true;
    auto have = reinterpret_cast<bool(__fastcall*)(int)>(GameBase() + kHave);
    if (want && !have(want)) return false;
    if (*slot) reinterpret_cast<int(__fastcall*)(int, int, unsigned char)>(GameBase() + kToStock)(*slot, 100, 0);
    *slot = want;
    if (want) reinterpret_cast<int(__fastcall*)(int, int)>(GameBase() + kFromStock)(want, 100);
    g_ours |= 1u << index;
    return true;
}

std::uint64_t Written(const char* path) {
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &a)) return 0;
    return (static_cast<std::uint64_t>(a.ftLastWriteTime.dwHighDateTime) << 32) | a.ftLastWriteTime.dwLowDateTime;
}

// The look a friend wore when it left this playthrough (kCharacterCount: nothing is carried).
unsigned CarriedLook() {
    const std::uint32_t key = Key();
    std::uint64_t written[kCharacterCount] = {};
    for (unsigned i = 0; i < kCharacterCount; ++i) {
        if (!key || !Have(i) || !own_rules::Carries(g_saved[i].lent)) continue;
        char path[MAX_PATH];
        PathOf(i, path, sizeof(path), key);
        written[i] = Written(path);
    }
    const unsigned newest = own_rules::Newest(written, kCharacterCount);
    if (newest >= kCharacterCount) return newest;
    return own_rules::JoinLook(newest, g_saved[newest].lent != kUnmarked, Look(), Have(Look()));
}

// The ability bits and shortcuts that go with a put-back gear.
void PutBackRest(const Gear& want, int missing) {
    std::uint8_t* s = Save();
    std::uint8_t* r = s + kRecord;
    // A friend's abilities are its character's (own_character.cpp), not the look's.
    bool abilities = !OwnCharacterGearKey() && missing == 0;
    // Only with every slot really set: a Keyblade or accessory the party lacks must not leave its ability marked.
    for (int i = 0; i < 80 && abilities; ++i)
        abilities = (Slot16(r + 0x54)[i] & 0x7FFF) == (want.abilities[i] & 0x7FFF);
    if (abilities) std::memcpy(r + 0x54, want.abilities, sizeof(want.abilities));
    std::memcpy(s + kShortcuts, want.shortcuts, sizeof(want.shortcuts));
}

// A look change: what is worn goes back to the stock and the new look's set comes out of it (own_rules::Dress).
void Wear(unsigned look) {
    if (!Have(look)) {
        LogLine("own gear: no gear kept for %s yet: the gear it has now stays (kept from now on)", kCharacters[look].id);
        return;
    }
    const Gear& kept = g_saved[look];
    std::uint8_t* s = Save();
    std::uint8_t* r = s + kRecord;
    std::uint16_t worn[own_rules::kWornSlots], want[own_rules::kWornSlots];
    OwnGearWorn(worn);
    OwnGearWorn(want);
    if (kept.weapon && !WeaponIsStoryForced()) want[0] = kept.weapon;
    for (int i = 0; i < 8 && i < r[0x10]; ++i) want[own_rules::kArmorSlot + i] = kept.armor[i];
    for (int i = 0; i < 8 && i < r[0x11]; ++i) want[own_rules::kAccessorySlot + i] = kept.accessory[i];
    for (int k = 0; k < kFormCount; ++k)
        if (kept.forms[k]) want[own_rules::kFormSlot + k] = kept.forms[k];
    for (int i = 0; i < own_rules::kWornSlots; ++i)
        if (!session_cap::MayPutOn(want[i], KeybladeItemUsable)) want[i] = worn[i];
    const auto has = [](std::uint16_t item) { return reinterpret_cast<bool(__fastcall*)(int)>(GameBase() + kHave)(item); };
    const auto take = [](std::uint16_t item) { reinterpret_cast<int(__fastcall*)(int, int)>(GameBase() + kFromStock)(item, 100); };
    const auto put = [](std::uint16_t item) {
        reinterpret_cast<int(__fastcall*)(int, int, unsigned char)>(GameBase() + kToStock)(item, 100, 0);
    };
    own_rules::Dress(worn, want, has, take, put);
    for (int i = 0; i < own_rules::kWornSlots; ++i) {
        const std::size_t at = WeaponWordAt(i);
        if (!at || (i == 0 && WeaponIsStoryForced())) continue;
        const std::uint16_t mine = i == 0 ? kept.weapon : kept.forms[i - own_rules::kFormSlot];
        const auto step = session_cap::LookWordStep(EndlessVoidAway(), EndlessVoidPutAwayAt(at), mine, worn[i],
            kEndlessVoidItem, kEndlessVoidStandIn);
        if (step == session_cap::LookWord::PutAway) {
            if (worn[i]) put(worn[i]);
            worn[i] = kEndlessVoidStandIn;
            EndlessVoidSetPutAway(at, true);
        } else if (step == session_cap::LookWord::Real && has(kEndlessVoidStandIn)) {
            take(kEndlessVoidStandIn);
            EndlessVoidSetPutAway(at, false);
        }
    }
    *Slot16(r) = worn[0];
    for (int i = 0; i < 8 && i < r[0x10]; ++i) *Slot16(r + 0x14 + 2 * i) = worn[own_rules::kArmorSlot + i];
    for (int i = 0; i < 8 && i < r[0x11]; ++i) *Slot16(r + 0x24 + 2 * i) = worn[own_rules::kAccessorySlot + i];
    for (int k = 0; k < kFormCount; ++k) *Slot16(s + kForms + 0x38 * k) = worn[own_rules::kFormSlot + k];
    int missing = 0;
    std::uint16_t now[own_rules::kWornSlots];
    OwnGearOwnWorn(now);
    for (int i = 0; i < own_rules::kWornSlots; ++i) missing += now[i] != want[i];
    PutBackRest(kept, missing);
    LogLine("own gear: %s's gear put on (%d slots the stock couldn't fill stay as they were)", kCharacters[look].id, missing);
}

void ChangeLook(unsigned before, unsigned after) {
    Gear g{};
    if (!Capture(g)) return;
    KeepStoryWeapon(before, g);
    if (OwnCharacterGearKey()) g.lent = own_rules::TakenOffMask(WeaponIsStoryForced(), g.weapon, g.lent);
    Store(before, g);
    Wear(after);
    // Kept at once: a friend leaving now must have the worn look as the carried one.
    if (!Capture(g)) return;
    KeepStoryWeapon(after, g);
    Store(after, g);
}

void KeepForSave(std::uint32_t save) {
    SavedGear set{};
    set.save = save;
    set.look = Look();
    if (!Capture(set.gear)) return;
    KeepStoryWeapon(set.look, set.gear);
    const std::uint32_t key = Key();
    const unsigned count = own_rules::RememberSave(g_sets, ReadSets(key), kSavedSets, set);
    char path[MAX_PATH];
    std::snprintf(path, sizeof(path), "%s\\kh2coop_savegear_%08X.bin", g_dir, key);
    if (OwnGearWriteFile(path, g_sets, count * sizeof(SavedGear)))
        LogLine("own gear: the host saved (%08X): what we wear is kept with that save", save);
    else
        LogLine("own gear: %s can't be written", path);
}

// The set recorded at the save being loaded, or nullptr.
const SavedGear* SetAt(std::uint32_t save) {
    const std::uint32_t key = Key();
    if (!key || !save) return nullptr;
    const SavedGear* at = own_rules::FindSave(g_sets, ReadSets(key), save);
    return at && at->look < kCharacterCount && at->gear.magic == kFileMagic && at->gear.version == kFileVersion ? at : nullptr;
}

// A friend's join: the gear it left with, or the one it wore when the save being loaded was written (`then`).
void PutBack(unsigned look, const Gear* then) {
    if (!then && !Have(look)) {
        LogLine("own gear: no gear kept for %s yet: the gear it has now stays (kept from now on)", kCharacters[look].id);
        return;
    }
    Gear want = then ? *then : g_saved[look];
    // The shortcuts are a preference, not an item: the latest ones.
    if (then && Have(look)) std::memcpy(want.shortcuts, g_saved[look].shortcuts, sizeof(want.shortcuts));
    g_wantLent = want.lent;
    std::uint8_t* s = Save();
    std::uint8_t* r = s + kRecord;
    int set = 0, missing = 0;
    if (want.weapon && !WeaponIsStoryForced()) Equip(Slot16(r), want.weapon, 0) ? ++set : ++missing;
    for (int i = 0; i < 8 && i < r[0x10]; ++i) Equip(Slot16(r + 0x14 + 2 * i), want.armor[i], own_rules::kArmorSlot + i) ? ++set : ++missing;
    for (int i = 0; i < 8 && i < r[0x11]; ++i) Equip(Slot16(r + 0x24 + 2 * i), want.accessory[i], own_rules::kAccessorySlot + i) ? ++set : ++missing;
    for (int k = 0; k < kFormCount; ++k)
        if (want.forms[k]) Equip(Slot16(s + kForms + 0x38 * k), want.forms[k], own_rules::kFormSlot + k) ? ++set : ++missing;
    PutBackRest(want, missing);
    LogLine("own gear: %s's own gear put back (%d slots%s; shortcuts)", kCharacters[look].id, set,
        missing ? ", some items the party doesn't have stay as they were" : "");
}

}  // namespace

void OwnGearWorn(std::uint16_t (&out)[own_rules::kWornSlots]) {
    std::uint8_t* s = Save();
    std::uint8_t* r = s + kRecord;
    std::memset(out, 0, sizeof(out));
    out[0] = *Slot16(r);
    for (int i = 0; i < 8 && i < r[0x10]; ++i) out[own_rules::kArmorSlot + i] = *Slot16(r + 0x14 + 2 * i);
    for (int i = 0; i < 8 && i < r[0x11]; ++i) out[own_rules::kAccessorySlot + i] = *Slot16(r + 0x24 + 2 * i);
    for (int k = 0; k < kFormCount; ++k) out[own_rules::kFormSlot + k] = *Slot16(s + kForms + 0x38 * k);
}

void OwnGearOwnWorn(std::uint16_t (&out)[own_rules::kWornSlots]) {
    OwnGearWorn(out);
    for (int i = 0; i < own_rules::kWornSlots; ++i)
        if (const std::size_t at = WeaponWordAt(i))
            out[i] = session_cap::OwnWord(EndlessVoidPutAwayAt(at), out[i], kEndlessVoidItem, kEndlessVoidStandIn);
}

static_assert(stock_swap::kSlots == own_rules::kWornSlots + 8, "the worn slots and the battle item slots");

void OwnGearSlots(std::uint16_t (&out)[stock_swap::kSlots]) {
    std::uint16_t worn[own_rules::kWornSlots];
    OwnGearWorn(worn);
    std::memcpy(out, worn, sizeof(worn));
    std::memcpy(out + own_rules::kWornSlots, Save() + kRecord + own_rules::kItemsAt, 8 * sizeof(std::uint16_t));
}

void OwnGearSetSlot(unsigned slot, std::uint16_t item) {
    std::uint8_t* s = Save();
    std::uint8_t* r = s + kRecord;
    if (slot == 0) *Slot16(r) = item;
    else if (slot < own_rules::kAccessorySlot) *Slot16(r + 0x14 + 2 * (slot - own_rules::kArmorSlot)) = item;
    else if (slot < own_rules::kFormSlot) *Slot16(r + 0x24 + 2 * (slot - own_rules::kAccessorySlot)) = item;
    else if (slot < own_rules::kWornSlots) *Slot16(s + kForms + 0x38 * (slot - own_rules::kFormSlot)) = item;
    else if (slot < stock_swap::kSlots) *Slot16(r + own_rules::kItemsAt + 2 * (slot - own_rules::kWornSlots)) = item;
}

std::uint32_t OwnGearRunLoad() {
    return g_runLoad;
}

void OwnGearHostSaveLoading(std::uint32_t save, std::uint32_t load) {
    g_loadingSave = save;
    g_loadingLoad = load;
}

void OwnGearHostSaved(std::uint32_t save, std::uint32_t playthrough, std::uint32_t load) {
    // A game of an earlier load still running (the host went on to another) records nothing.
    if (!g_on || !save || !playthrough || !own_rules::SameLoad(load, g_runLoad)) return;
    __try {
        if (OwnCharacterGearKey() == playthrough && OwnCharacterMayKeep() && !Read<std::uintptr_t>(kTitleRows)) {
            KeepForSave(save);
            OwnCharacterKeepPurse(save);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("own gear: exception keeping the gear with the host's save");
    }
}

unsigned OwnGearLoadSerial() {
    return g_loadSerial;
}

const char* OwnGearDir() { return g_dir; }

namespace {
// Never freed: its thread runs until the process ends.
kept_files::Writer& Files() {
    static auto* files = new kept_files::Writer(
        [](const char* path) { LogLine("own gear: %s can't be written: tried again every 2 s", path); });
    return *files;
}
}  // namespace

bool OwnGearWriteFile(const char* path, const void* data, std::size_t size) { return Files().Put(path, data, size); }

void OwnGearSettleFiles() { Files().Settle(); }

void OwnGearExitDrain() {
    if (g_on) Files().ExitDrain();
}

void OwnGearSetAside(const char* path) {
    OwnGearSettleFiles();
    char bad[MAX_PATH];
    std::snprintf(bad, sizeof(bad), "%s.bad", path);
    const bool moved = MoveFileExA(path, bad, MOVEFILE_REPLACE_EXISTING) != 0;
    LogLine("own gear: %s can't be read: %s", path, moved ? "set aside with .bad added to its name" : "and it can't be set aside");
}

bool OwnGearNewestFile(const char* kind, std::uint32_t id, char* out, std::size_t size) {
    OwnGearSettleFiles();
    char paths[kCharacterCount][MAX_PATH];
    std::uint64_t written[kCharacterCount] = {};
    for (unsigned i = 0; i < kCharacterCount; ++i) {
        std::snprintf(paths[i], MAX_PATH, "%s\\kh2coop_%s_%08X_%s.bin", g_dir, kind, id, kCharacters[i].id);
        written[i] = Written(paths[i]);
    }
    const unsigned newest = own_rules::Newest(written, kCharacterCount);
    if (newest == kCharacterCount) return false;
    std::snprintf(out, size, "%s", paths[newest]);
    return true;
}

void OwnGearInit() {
    g_on = true;
    Files();
    char exe[MAX_PATH] = {};
    GetModuleFileNameA(nullptr, exe, MAX_PATH);
    char* slash = std::strrchr(exe, '\\');
    if (slash) *slash = 0;
    std::snprintf(g_dir, sizeof(g_dir), "%s", exe);
    // The second game on this PC keeps its gear in its own profile folder: two players with the same look must not share a file.
    char profile[MAX_PATH] = {};
    const DWORD profileLen = GetEnvironmentVariableA("KH2COOP_PROFILE_DIR", profile, MAX_PATH);
    if (profileLen > 0 && profileLen < MAX_PATH) {
        CreateDirectoryA(profile, nullptr);  // second_game.cpp / the settings file made it already, normally
        std::snprintf(g_dir, sizeof(g_dir), "%s", profile);
    }
    LogLine("own gear: on (%s\\kh2coop_gear_*.bin)", g_dir);
}

void OwnGearLookChanged(unsigned before, unsigned after) {
    if (!g_on || before == after || before >= kCharacterCount || after >= kCharacterCount) return;
    __try {
        ChangeLook(before, after);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("own gear: exception changing the gear with the look");
    }
}

void OwnGearFrame() {
    if (!g_on) return;
    __try {
        const std::uint8_t world = Read<std::uint8_t>(kNow);
        const bool titleUp = Read<std::uintptr_t>(kTitleRows) != 0;
        if (titleUp && !g_titleUp) OwnCharacterAtTitle();
        g_titleUp = titleUp;
        if (titleUp) g_titleSeen = true;
        // The leader's save, just loaded: the game copies the slot into memory while the title's rows are still up,
        // then the rows go and the save's room loads; our Sora isn't built yet. NOW keeps the last room at the title,
        // so waiting for it to leave the title's place would never put anything back after a rejoin into the room
        // that was left.
        if (g_titleSeen && !Read<std::uintptr_t>(kTitleRows) && Read<std::uint8_t>(kInField) == 0 && world != 0xFF &&
            Read<std::uintptr_t>(kListHead) == 0 && *reinterpret_cast<const std::uint32_t*>(Save()) == kSaveMagic) {
            g_titleSeen = false;
            ++g_loadSerial;  // endless_void.cpp puts its places back on this (before the room builds our Sora)
            // Asked at every load: it is also what stops one of our own saves being kept as the party's.
            // Our level, stats and abilities go in first: the gear's ability check sees ours.
            const std::uint32_t save = g_loadingSave, load = g_loadingLoad;
            g_loadingSave = g_loadingLoad = g_markedLoad = g_setTime = 0;
            g_runLoad = load;
            if (OwnCharacterPutBack()) {
                const Played played = LastPlayed();
                const std::uint32_t recorded = own_rules::GearSave(save, load, played.load);
                OwnCharacterPutBackPurse(recorded);
                // The shared stock (stock_sync.cpp): a fresh baseline first; a host's item handed back here isn't ours.
                StockSyncJoinBegin();
                g_ours = 0;
                // What left with us is the look worn then, not the one we picked since.
                const SavedGear* at = SetAt(recorded);
                const unsigned look = Look(), carried = at ? at->look : CarriedLook();
                const unsigned from = carried < kCharacterCount ? carried : look;
                if (at) LogLine("own gear: the save being loaded (%08X) has its own set of ours", save);
                const bool tooNew = recorded && !at && own_rules::FromBeforeOurSet(PlayTime(), played.time);
                if (tooNew) LogLine("own gear: this save is from before our set (%u, ours %u): only what its bag has goes on", PlayTime(), played.time);
                g_carry = StockSyncOn() && !tooNew;
                PutBack(from, at ? &at->gear : nullptr);
                g_carry = false;
                StockSyncJoinEnd();
                std::uint16_t worn[own_rules::kWornSlots];
                OwnGearWorn(worn);
                for (int i = 0; i < own_rules::kWornSlots; ++i)
                    if (worn[i] && !((g_ours >> i) & 1u)) StockSyncLoan(worn[i]);
                if (from != look) ChangeLook(from, look);
            }
        }
        const std::uint64_t now = GetTickCount64();
        if (now - g_lastCheck < 2000) return;
        g_lastCheck = now;
        // Kept by every player, alone or in a party (each look its own), in the field with no menu open.
        if (Read<std::uintptr_t>(kTitleRows) || !Read<std::uint8_t>(kInField) || Read<std::uint8_t>(kOpenMenu) != 0xFF ||
            world == 0xFF)
            return;
        OwnCharacterKeep();
        const unsigned look = Look();
        Gear g{};
        if (!Capture(g)) return;
        KeepStoryWeapon(look, g);
        if (Have(look) && std::memcmp(&g, &g_saved[look], sizeof(g)) == 0) {
            KeepPlayedLoad();
            return;
        }
        if (!OwnCharacterMayKeep()) return;
        Store(look, g);
        LogLine("own gear: %s's gear kept (Keyblade %u, shortcuts %u %u %u %u)", kCharacters[look].id, g.weapon,
            g.shortcuts[0], g.shortcuts[1], g.shortcuts[2], g.shortcuts[3]);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_carry = false;
    }
}

}  // namespace kh2coop
