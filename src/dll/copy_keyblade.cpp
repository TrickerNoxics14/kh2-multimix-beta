// Each player's own Keyblade on their Sora copy. The copy is a Sora the game builds with our own Sora's equipment
// (solo_copy.cpp), so without this every Sora in a game holds that game's player's Keyblade. Each game sends the
// Keyblade its player has equipped (avatar packet, the save's Sora record +0x24F0) and each game:
// - in the room's preload (character_skin.cpp's AskFiles, the request for our Sora's body, which asks for our
//   Keyblade's files too) also asks for every other player's Keyblade, into the group our own Keyblade's files go
//   to: they are laid out with the room's files. A request in the middle of a room would shift the files laid out
//   after that group under the pointers actors keep into them.
// - when a copy is built, the Sora constructor builds its Keyblade with exe+0x3D7C70(actor, weapon object, slot)
//   from our equipment: for slot 0 it gets that player's Keyblade object instead, once its files are in.
// A Keyblade changed in the pause menu shows from the next room on, as the player's own does (form_look.cpp's
// HookWeaponSwap defers it). The world's variant comes with the copy's own weapon kind (exe+0x3EF8B0(kind, item)).
// A body character (Riku, character_skin.cpp) holds his own weapon, the player's and every copy of him: the room's
// preload asks for its files beside our Keyblade's, and the build gives it to any actor of his whose slot 0 is built
// once they are in. He swings with Sora's moves, whose attacks name the Keyblade's hit sphere groups 1-7; his own
// weapon has group 1 only, so an attack of another group would find no spheres and be dropped. The built weapon gets
// a table of its own (actor +0xAB8) with the Kingdom Key's groups 2-7 added.
// KH2COOP_COPY_KEYBLADE=0: every copy holds our own Keyblade (and Riku Sora's).
#include "copy_keyblade.hpp"

#include <windows.h>

#include <cstdio>
#include <cstring>

#include "avatar_link.hpp"
#include "character_catalog.hpp"
#include "character_skin.hpp"
#include "common.hpp"
#include "copy_clock.hpp"
#include "endless_void.hpp"
#include "party_link.hpp"
#include "party_players.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

constexpr std::uintptr_t kSaveKeyblade = 0x9A98B0 + 0x24F0;  // u16 item: the save's Sora record, weapon first
constexpr std::uintptr_t kWeaponFor = 0x3EF8B0;    // (weapon kind, item) -> that kind's weapon object, 0 none
constexpr std::uintptr_t kObjectEntry = ::kh2coop::offsets::kObjectEntry;  // (object) -> object entry: +8 name, +0x4E weapon kind
constexpr std::uintptr_t kAskFiles = ::kh2coop::offsets::kAskFiles;     // (object, group, flags, options): asks for an object's files
constexpr std::uintptr_t kResHead = 0x29F33C8;     // file list: +1 state (3 = in), +4 name, +0x48 group, next +0x70
constexpr std::uintptr_t kHandle = 0x4AD270;
constexpr std::uintptr_t kListHead = ::kh2coop::offsets::kListHead;  // u64: our Sora's actor
constexpr std::uintptr_t kBuildWeapon = 0x3D7C70;  // (actor, weapon object, slot): builds actor+0xD60 + 8 * slot
constexpr std::uintptr_t kWeaponObject = ::kh2coop::offsets::kWeaponObject;  // (spawn record / object row, slot) -> the weapon object, 0 none
// What exe+0x3D7C70 does with the group it picks: memory for the weapon, its constructor, the slot stored, the
// weapon's motion controller synced to the owner's and started on the owner's motion.
constexpr std::uintptr_t kAlloc = ::kh2coop::offsets::kAlloc;      // (size) -> memory from the game's actor allocator
constexpr std::uintptr_t kNewWeapon = ::kh2coop::offsets::kNewWeapon;  // (mem, weapon entry, owner, weapon kind, slot, group)
constexpr std::uintptr_t kMotionSync = ::kh2coop::offsets::kMotionSync;       // (weapon controller, owner +0x188)
constexpr std::uintptr_t kStartMotion = 0x3C86A0;      // (weapon controller, owner +0x180 motion, 0, owner +0x19C)
constexpr std::uintptr_t kInDriveForm = 0x3AA4F0;      // (actor) -> nonzero for character 1 in Drive Forms 1-6
constexpr std::uint8_t kBuildWeaponBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C,
                                              0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57};

using PFN_BuildWeapon = void(__fastcall*)(std::uintptr_t, std::uint32_t, int);
PFN_BuildWeapon g_realBuild = nullptr;
bool g_on = false;
std::uint16_t g_item[kPartyPlayerCount]{};  // each player's Keyblade as their game last told it
// Each player's Drive Form Keyblades (forms 1-6, Valor first) as their game last told them; seen = at least one packet.
// Our own: the form records at save +0x32F4, 0x38 bytes each, the u16 at +0 their Keyblade.
// An object entry's form number (1 Valor .. 6 Anti, Limit 3) is its byte +0x57, the record's index + 1.
constexpr std::uintptr_t kSaveForms = 0x9A98B0 + 0x32F4;
constexpr std::uintptr_t kEntryForm = 0x57;
std::uint16_t g_formItem[kPartyPlayerCount][6]{};
bool g_formSeen[kPartyPlayerCount]{};
struct Preloaded {
    std::uint16_t item;
    std::uint32_t object;
    int group;
};
Preloaded g_preloaded[kPartyPlayerCount]{};  // asked for in this room's preload
int g_bodyGroup[kCharacterCount]{};          // each body character's weapon: the group it was asked for in (0 none)
int g_building = -2;                        // the player whose copy is being built (-1 the canonical peer), -2 none
std::uint16_t g_roomItem = 0;               // our Keyblade item when this room's files were asked for (CopyKeybladePreload)
std::uint32_t g_roomObject = 0;             // the weapon object of it this room loaded for our Sora's body
unsigned g_heldBackBuilds = 0;
unsigned g_logged = 0;

template <typename T>
T Read(std::uintptr_t a) {
    return *reinterpret_cast<const volatile T*>(a);
}

std::uintptr_t Entry(std::uint32_t object) {
    return object ? reinterpret_cast<std::uintptr_t(__fastcall*)(std::uint32_t)>(GameBase() + kObjectEntry)(object) : 0;
}

// exe+0x3EF8B0 reads the item's row (+4) with no null check: an item this game has no row for (another game's newer
// Keyblade, or Endless Void while its self-check is off here) maps to no object, so its copy keeps a stock Keyblade.
std::uint32_t WeaponFor(int kind, std::uint16_t item) {
    if (!KeybladeItemUsable(item)) return 0;
    return reinterpret_cast<std::uint32_t(__fastcall*)(int, int)>(GameBase() + kWeaponFor)(kind, item);
}

std::uintptr_t NextFile(std::uintptr_t r) {
    return reinterpret_cast<std::uintptr_t(__fastcall*)(std::uint32_t)>(GameBase() + kHandle)(Read<std::uint32_t>(r + 0x70));
}

void FileName(std::uintptr_t entry, const char* ext, char* out, std::size_t size) {
    std::snprintf(out, size, "obj/%.32s.%s", reinterpret_cast<const char*>(entry + 8), ext);
}

// The group a file of this name is asked for or loaded in, among those in use (under 10000); the Sora weapon area
// (2300-2399) first. -1 if none.
int GroupOf(const char* name) {
    int best = -1;
    for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kResHead); r; r = NextFile(r)) {
        const int group = Read<int>(r + 0x48);
        if (group < 0 || group >= 10000 || _stricmp(reinterpret_cast<const char*>(r + 4), name) != 0) continue;
        if (group >= 2300 && group < 2400) return group;
        if (best < 0 || group < best) best = group;
    }
    return best;
}

bool LoadedIn(const char* name, int group) {
    for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kResHead); r; r = NextFile(r))
        if (Read<int>(r + 0x48) == group && Read<std::uint8_t>(r + 1) == 3 &&
            _stricmp(reinterpret_cast<const char*>(r + 4), name) == 0)
            return true;
    return false;
}

// Listed in that group at all (loaded or on its way).
bool ListedIn(const char* name, int group) {
    for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kResHead); r; r = NextFile(r))
        if (Read<int>(r + 0x48) == group && _stricmp(reinterpret_cast<const char*>(r + 4), name) == 0) return true;
    return false;
}

// The group exe+0x3D7C70 builds an actor's weapon from: its class's base (handler +0x70) + slot + 1, or 0x8FD for
// the player's Keyblade (actor +0x6C8 bit 7 and exe+0x3AA4F0).
int BuildGroup(std::uintptr_t actor, int slot, bool& playerFlag) {
    playerFlag = (Read<std::uint32_t>(actor + 0x6C8) >> 7 & 1) != 0;
    const auto handler = reinterpret_cast<std::uintptr_t(__fastcall*)(std::uint32_t)>(GameBase() + kHandle)(
        Read<std::uint32_t>(actor));
    const auto base = reinterpret_cast<int(__fastcall*)(std::uintptr_t, std::uintptr_t)>(
        Read<std::uintptr_t>(Read<std::uintptr_t>(handler) + 0x70))(handler, actor);
    return base + slot + 1;
}

// A weapon's hit spheres (exe+0x3B6250 walks actor +0xAB8): u32 count, u32 groups on by default, entries from +0x40,
// 0x14 each: group, 3 bytes, kind bit (6: attack), shape (3: sphere), u16 bone, s16 x y z, s16, s16 radius, height.
// The Kingdom Key's (W_EX010) groups 2-7 as {group, x, radius}; group 2 lies along the blade and is stretched to the
// weapon's own group 1 reach (68 on the Kingdom Key), the others are wider sweeps and stay as they are.
struct Sphere {
    std::uint8_t group;
    std::int16_t x, radius;
};
constexpr Sphere kKeybladeGroups[] = {{2, 0, 60},     {2, -34, 60},  {2, -68, 60},  {3, -100, 140}, {3, -240, 140},
                                      {3, -380, 140}, {4, 50, 140},  {4, -90, 100}, {5, -80, 120},  {5, -190, 80},
                                      {6, -80, 120},  {7, -42, 130}};
constexpr int kSphereSize = 0x14, kSphereMax = 32;
struct WideTable {
    std::uint32_t object;  // the weapon object it was made for
    std::uint8_t data[0x40 + kSphereSize * kSphereMax];  // read as u32 / s16 fields: 4-aligned is enough
};
// One table per distinct Keyblade object. Four remote copies (five players) can each hold a different one, so
// leave two spare for a Riku weapon or a swap in progress.
WideTable g_wide[kPartyPlayerCount + 1]{};

void WidenWeapon(std::uintptr_t weapon, std::uint32_t object) {
    if (!weapon) return;
    const std::uintptr_t table = Read<std::uintptr_t>(weapon + 0xAB8);
    WideTable* slot = nullptr;
    for (auto& w : g_wide) {
        if (table == reinterpret_cast<std::uintptr_t>(w.data)) return;
        if (!slot && (w.object == object || !w.object)) slot = &w;
    }
    const int count = table ? Read<int>(table) : 0;
    if (!slot || count <= 0 || count > kSphereMax - static_cast<int>(sizeof(kKeybladeGroups) / sizeof(Sphere))) return;
    unsigned groups = 0;
    int reach = 0, template1 = -1;
    for (int i = 0; i < count; ++i) {
        const std::uintptr_t e = table + 0x40 + kSphereSize * i;
        groups |= 1u << (Read<std::uint8_t>(e) & 31);
        if (Read<std::uint8_t>(e) == 1 && Read<std::uint8_t>(e + 4) == 6) {
            if (template1 < 0) template1 = i;
            const int x = Read<std::int16_t>(e + 8);
            if ((x < 0 ? -x : x) > reach) reach = x < 0 ? -x : x;
        }
    }
    if (template1 < 0 || (groups & 0xFC) == 0xFC) return;
    std::memcpy(slot->data, reinterpret_cast<const void*>(table), 0x40 + kSphereSize * count);
    int n = count;
    for (const Sphere& s : kKeybladeGroups) {
        if (groups >> s.group & 1) continue;
        std::uint8_t* e = slot->data + 0x40 + kSphereSize * n++;
        std::memcpy(e, reinterpret_cast<const void*>(table + 0x40 + kSphereSize * template1), kSphereSize);
        const std::int16_t x = s.group == 2 && reach ? static_cast<std::int16_t>(s.x * reach / 68) : s.x;
        e[0] = s.group;
        std::memcpy(e + 8, &x, 2);
        std::memcpy(e + 0x10, &s.radius, 2);
        std::memcpy(e + 0x12, &s.radius, 2);
    }
    std::memcpy(slot->data, &n, 4);
    slot->object = object;
    *reinterpret_cast<volatile std::uintptr_t*>(weapon + 0xAB8) = reinterpret_cast<std::uintptr_t>(slot->data);
    if (g_logged++ < 40)
        LogLine("copy keyblade: weapon %p (object %#x) gets the Keyblade's hit sphere groups: %d spheres -> %d (group 1 "
            "reach %d)", reinterpret_cast<void*>(weapon), object, count, n, reach);
}

// A body character's actor: his own weapon for slot 0 once its files are in the group this build reads. 0: as asked.
std::uint32_t BodyWeapon(std::uintptr_t actor, std::uint32_t object) {
    const std::uint32_t id = Read<std::uint32_t>(actor + 0x914), weapon = CharacterBodyWeapon(id);
    if (!weapon || weapon == object) return 0;
    int asked = 0;
    for (unsigned c = 0; c < kCharacterCount; ++c)
        if (kCharacters[c].weapon == weapon && g_bodyGroup[c]) asked = g_bodyGroup[c];
    const std::uintptr_t entry = Entry(weapon);
    if (!entry) return 0;
    char model[64]{}, texture[64]{};
    FileName(entry, "mdlx", model, sizeof(model));
    FileName(entry, "a.us", texture, sizeof(texture));
    bool playerFlag = false;
    const int group = BuildGroup(actor, 0, playerFlag);
    const bool same = asked && (group == asked || (playerFlag && asked == 0x8FD));
    const bool in = same && LoadedIn(model, asked) && LoadedIn(texture, asked);
    if (g_logged++ < 40)
        LogLine("copy keyblade: %s for %p (object %#x): %s %s (weapon group %d, asked in %d%s)",
            in ? "his own weapon" : "Sora's weapon", reinterpret_cast<void*>(actor), id, model,
            in ? "built" : "not in", group, asked, playerFlag ? ", player flag" : "");
    return in ? weapon : 0;
}

// The player whose copy is built for peer -1 (solo_copy.cpp's canonical copy): the party module's canonical peer
// with three or four players. With two it has none (-1), and the other player's Keyblade is stored under the link's
// peer id (avatar_link.cpp passes CopyKeybladeSeen its CanonicalPeer: the host's peer is 1, the friend's 0); the
// party module's answer there would build every two-player copy with our own Keyblade.
int CanonicalPlayer() {
    if (PartyPlayersEnabled()) return PartyPlayersCanonicalPeer();
    return NetLinkPlayerCount() == 2 ? 1 - static_cast<int>(NetLinkPlayerId()) : -1;
}

std::uint32_t LoadedOwnKeyblade(std::uintptr_t actor, int slot, std::uint32_t object);  // below
bool SameWeaponFamily(std::uintptr_t a, std::uintptr_t b);                               // below

// A file is listed once (exe+0x39E000). A dual-wield Roxas's left Keyblade (slot 1) is W_EX010_10, so a friend who
// holds that Keyblade (item 42) asks for a file that stays in the friend's own Keyblade group (0x8FD), and the group
// the build reads (the copy's class base + slot + 1) never lists it. The weapon's constructor finds its model by name
// in that group (exe+0x3E6120 -> exe+0x39CC40(name, group); its texture the same way when it has one, its motion set
// in any group) and reads through a missing one (crash under exe+0x3D7D0E). Before the build: when the group it reads
// lists the model, the game builds as always (-2); when it doesn't, the group that holds the model and texture loaded
// is returned (as form_look.cpp's BladeFilesGroup does for a copy's form Keyblade), or -1 when none does: no weapon
// then, instead of a build that reads nothing.
unsigned g_movedBuilds = 0;
// The group exe+0x3D7C70 reads, exactly as it picks it: 0x8FD when the actor has the player flag, exe+0x3AA4F0 says it
// is in a Drive Form and the slot is 0; otherwise the class base + slot + 1.
int EffectiveBuildGroup(std::uintptr_t actor, int slot) {
    bool playerFlag = false;
    const int group = BuildGroup(actor, slot, playerFlag);
    if (playerFlag && slot == 0 && reinterpret_cast<char(__fastcall*)(std::uintptr_t)>(GameBase() + kInDriveForm)(actor) != 0)
        return 0x8FD;
    return group;
}
int GroupToBuildFrom(std::uintptr_t actor, std::uint32_t object, int slot) {
    const std::uintptr_t entry = Entry(object);
    if (!entry) return -2;
    char model[64]{}, texture[64]{};
    FileName(entry, "mdlx", model, sizeof(model));
    FileName(entry, "a.us", texture, sizeof(texture));
    const int group = EffectiveBuildGroup(actor, slot);
    if (ListedIn(model, group)) return -2;
    // A group that stays for the room is taken first: the Keyblade area (2300-2399: the player's own is 0x8FD), then any
    // under 5000; a Drive Form's or a look's group (5000 and up) goes when that form or look ends.
    int from = -1, rank = 3;
    for (std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kResHead); r; r = NextFile(r)) {
        const int g = Read<int>(r + 0x48);
        if (g < 0 || g >= 10000 || Read<std::uint8_t>(r + 1) != 3 || _stricmp(reinterpret_cast<const char*>(r + 4), model) != 0 ||
            !LoadedIn(texture, g))
            continue;
        const int r2 = g >= 2300 && g < 2400 ? 0 : g < 5000 ? 1 : 2;
        if (r2 < rank) {
            rank = r2;
            from = g;
        }
    }
    if (g_movedBuilds++ < 20)
        LogLine("copy keyblade: weapon %d of %p (object %#x, %s): its model is not in the group the build reads (%d); %s",
            slot, reinterpret_cast<void*>(actor), object, model, group,
            from >= 0 ? "built from the group that holds them" : "loaded nowhere: not built (no weapon in that hand)");
    if (from >= 0 && g_movedBuilds <= 20) LogLine("copy keyblade:   that group: %d", from);
    return from;
}

// exe+0x3D7C70's steps with the group given (see kAlloc).
void BuildWeaponFrom(std::uintptr_t actor, std::uint32_t object, int slot, int group) {
    const std::uintptr_t mem = reinterpret_cast<std::uintptr_t(__fastcall*)(std::uint64_t)>(GameBase() + kAlloc)(0xC10);
    if (!mem) return;
    const std::uintptr_t owner = reinterpret_cast<std::uintptr_t(__fastcall*)(std::uint32_t)>(GameBase() + kHandle)(
        Read<std::uint32_t>(actor + 8));
    const int kind = owner ? Read<std::uint16_t>(owner + 0x4E) : 0;
    using ConstructFn = std::uintptr_t(__fastcall*)(std::uintptr_t, std::uintptr_t, std::uintptr_t, int, int, int);
    const std::uintptr_t weapon =
        reinterpret_cast<ConstructFn>(GameBase() + kNewWeapon)(mem, Entry(object), actor, kind, slot, group);
    *reinterpret_cast<volatile std::uintptr_t*>(actor + 0xD60 + 8 * static_cast<std::uintptr_t>(slot)) = weapon;
    if (!weapon) return;
    reinterpret_cast<void(__fastcall*)(std::uintptr_t, std::uint32_t)>(GameBase() + kMotionSync)(
        weapon + 0x158, Read<std::uint32_t>(actor + 0x188));
    // While the actor is in a SetMotion cross-fade its clock (+0x19C) is a counter, not a clip frame: the weapon starts
    // the clip where the actor's clip is (negative timeline = after the same cross-fade). KH2COOP_COPY_BLEND=0 = the raw
    // clock.
    float startFrame = Read<float>(actor + 0x19C), blend = 0.0f;
    static const bool blendOn = SettingInt("KH2COOP_COPY_BLEND", 1) != 0;
    if (blendOn) {
        const float timeline = copy_clock::ClipTimeline(startFrame, Read<float>(actor + 0x1A0), Read<float>(actor + 0x1A4));
        if (timeline != startFrame) {
            blend = copy_clock::ReceiverBlend(timeline);
            startFrame = timeline < 0.0f ? 0.0f : timeline;
            static unsigned logs = 0;
            if (logs++ < 10) LogLine("copy keyblade: weapon %d built mid cross-fade: starts at frame %.1f with a %.1f-frame blend", slot, startFrame, blend);
        }
    }
    reinterpret_cast<void(__fastcall*)(std::uintptr_t, int, float, float)>(GameBase() + kStartMotion)(
        weapon + 0x158, Read<int>(actor + 0x180), blend, startFrame);
}

void __fastcall HookBuildWeapon(std::uintptr_t actor, std::uint32_t object, int slot) {
    if (slot == 0) {
        std::uint32_t weapon = 0;
        __try {
            weapon = BodyWeapon(actor, object);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            LogLine("copy keyblade: exception choosing a body character's weapon: as asked");
        }
        if (weapon) {
            g_realBuild(actor, weapon, slot);
            __try {
                WidenWeapon(Read<std::uintptr_t>(actor + 0xD60), weapon);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                LogLine("copy keyblade: exception widening a body character's weapon's hit spheres");
            }
            return;
        }
    }
    if (g_building != -2 && slot == 0) {
        __try {
            const int player = g_building >= 0 ? g_building : CanonicalPlayer();
            const Preloaded p = player >= 0 && player < static_cast<int>(kPartyPlayerCount) ? g_preloaded[player]
                                                                                           : Preloaded{};
            const std::uintptr_t entry = Entry(p.object);
            const std::uintptr_t asked = Entry(object);
            // Only a Keyblade for a Keyblade: another body's own weapon (Mickey's stand-in, W_EX200) stays its own.
            if (p.object && p.object != object && entry && (!asked || SameWeaponFamily(asked, entry))) {
                char model[64]{}, texture[64]{};
                FileName(entry, "mdlx", model, sizeof(model));
                FileName(entry, "a.us", texture, sizeof(texture));
                bool playerFlag = false;
                const int group = BuildGroup(actor, slot, playerFlag);
                const bool same = group == p.group || (playerFlag && p.group == 0x8FD);
                if (same && LoadedIn(model, p.group) && LoadedIn(texture, p.group)) {
                    if (g_logged++ < 40)
                        LogLine("copy keyblade: player %d's copy holds their Keyblade (item %u, object %#x, %s) instead of "
                            "ours (object %#x)", player + 1, p.item, p.object, model, object);
                    object = p.object;
                } else if (g_logged++ < 40) {
                    LogLine("copy keyblade: player %d's Keyblade (item %u, %s) not built: its files %s in group %d, the "
                        "copy's weapon group %d%s: ours", player + 1, p.item, model,
                        LoadedIn(model, p.group) && LoadedIn(texture, p.group) ? "are in" : "are not in", p.group,
                        group, playerFlag ? " (player flag)" : "");
                }
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            LogLine("copy keyblade: exception choosing the copy's Keyblade: ours");
        }
    }
    const std::uint32_t chosen = LoadedOwnKeyblade(actor, slot, object);
    int from = -2;
    __try {
        from = GroupToBuildFrom(actor, chosen, slot);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        from = -2;  // unreadable: the game's own build, as before
    }
    if (from == -2) {
        g_realBuild(actor, chosen, slot);
        return;
    }
    if (from < 0) return;
    __try {
        BuildWeaponFrom(actor, chosen, slot, from);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("copy keyblade: exception building weapon %d of %p from group %d", slot, reinterpret_cast<void*>(actor), from);
    }
}

// The pause menu's Keyblade change is held until the next room load (form_look.cpp HookWeaponSwap): the menu changes
// the equipped item, but the game's swap, which asks for the new Keyblade's files, is skipped. A weapon build before
// that room load (a Drive Form's end or start) would build the new Keyblade from files that were never loaded (crash
// under exe+0x3D7D0E). Our Sora's Keyblade is built only from files that are there: when the asked one's model or
// texture isn't loaded where the build reads it, the Keyblade this room loaded is built instead (the new one shows
// from the next room load, as the held change intends).
bool WeaponFilesLoaded(std::uintptr_t actor, int slot, std::uint32_t object) {
    const std::uintptr_t entry = Entry(object);
    if (!entry) return false;
    char model[64]{}, texture[64]{};
    FileName(entry, "mdlx", model, sizeof(model));
    FileName(entry, "a.us", texture, sizeof(texture));
    bool playerFlag = false;
    const int group = BuildGroup(actor, slot, playerFlag);
    const int at = playerFlag ? 0x8FD : group;
    return LoadedIn(model, at) && LoadedIn(texture, at);
}

// A weapon model's family: its name up to the second '_' ("W_EX010" for every Keyblade of Sora's, "W_EX200" Mickey's).
std::size_t FamilyLength(const char* name) {
    int unders = 0;
    std::size_t i = 0;
    for (; i < 32 && name[i]; ++i)
        if (name[i] == '_' && ++unders == 2) break;
    return i;
}

bool SameWeaponFamily(std::uintptr_t a, std::uintptr_t b) {
    const char* x = reinterpret_cast<const char*>(a + 8);
    const char* y = reinterpret_cast<const char*>(b + 8);
    const std::size_t n = FamilyLength(x);
    return n == FamilyLength(y) && std::strncmp(x, y, n) == 0;
}

std::uint32_t LoadedOwnKeyblade(std::uintptr_t actor, int slot, std::uint32_t object) {
    if (slot != 0 || !g_roomObject || actor != Read<std::uintptr_t>(GameBase() + kListHead)) return object;
    __try {
        if (WeaponFilesLoaded(actor, slot, object)) return object;
        const std::uintptr_t entry = Entry(object);
        if (!entry) return object;
        const std::uint32_t loaded = g_roomObject;
        // Another body's own weapon is no Keyblade of this room's: Mickey's (W_EX200), when he comes for a downed party, is
        // in the player's slot too. Built as asked: a Sora Keyblade built for Mickey crashes the game.
        if (const std::uintptr_t roomEntry = Entry(loaded); roomEntry && !SameWeaponFamily(entry, roomEntry)) {
            if (g_heldBackBuilds++ < 10)
                LogLine("copy keyblade: our player's weapon (object %#x, %.32s) is not a Keyblade like this room's (object "
                    "%#x, %.32s): built as asked", object, reinterpret_cast<const char*>(entry + 8), loaded,
                    reinterpret_cast<const char*>(roomEntry + 8));
            return object;
        }
        if (!loaded || loaded == object || !WeaponFilesLoaded(actor, slot, loaded)) {
            if (g_heldBackBuilds++ < 10) {
                char asked[64]{}, room[64]{};
                FileName(entry, "mdlx", asked, sizeof(asked));
                if (const std::uintptr_t roomEntry = Entry(loaded)) FileName(roomEntry, "mdlx", room, sizeof(room));
                bool playerFlag = false;
                const int group = BuildGroup(actor, slot, playerFlag);
                LogLine("copy keyblade: our Keyblade (object %#x, %s, in group %d) isn't loaded and this room's (item %u, "
                    "object %#x, %s, in group %d) isn't either; the build reads group %d%s: built as asked", object, asked,
                    GroupOf(asked), g_roomItem, loaded, room, room[0] ? GroupOf(room) : -1, group,
                    playerFlag ? " (player flag: 0x8FD)" : "");
            }
            return object;
        }
        if (g_heldBackBuilds++ < 10)
            LogLine("copy keyblade: our new Keyblade (object %#x, %.32s) isn't loaded until the next room: this room's "
                "(item %u, object %#x) is built", object, reinterpret_cast<const char*>(entry + 8), g_roomItem, loaded);
        return loaded;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("copy keyblade: exception checking our Keyblade's files: built as asked");
        return object;
    }
}

}  // namespace

void CopyKeybladeSeen(unsigned playerId, std::uint16_t item) {
    if (playerId >= kPartyPlayerCount || g_item[playerId] == item) return;
    if (g_on && item && !KeybladeItemUsable(item))
        LogLine("copy keyblade: player %u's Keyblade %u is not usable here (no row in this game's item table, or its files "
                "are missing): their copy keeps a stock Keyblade", playerId + 1, item);
    else if (g_on && item)
        LogLine("copy keyblade: player %u has Keyblade item %u equipped (their copy holds it from the next room on)",
            playerId + 1, item);
    g_item[playerId] = item;
}

bool CopyKeybladeOn() { return g_on; }

bool CopyKeybladeSeenItems(unsigned playerId, std::uint16_t& main, std::uint16_t* forms6) {
    if (playerId >= kPartyPlayerCount || !g_formSeen[playerId]) return false;
    main = g_item[playerId];
    if (forms6) std::memcpy(forms6, g_formItem[playerId], sizeof(g_formItem[0]));
    return true;
}

void CopyKeybladeFormsSeen(unsigned playerId, const std::uint16_t* items) {
    if (playerId >= kPartyPlayerCount || !items) return;
    if (g_formSeen[playerId] && std::memcmp(g_formItem[playerId], items, sizeof(g_formItem[0])) == 0) return;
    std::memcpy(g_formItem[playerId], items, sizeof(g_formItem[0]));
    g_formSeen[playerId] = true;
    if (g_on)
        LogLine("copy keyblade: player %u's Drive Form Keyblades: Valor %u, Wisdom %u, Limit %u, Master %u, Final %u, Anti %u",
            playerId + 1, items[0], items[1], items[2], items[3], items[4], items[5]);
}

std::uint32_t CopyKeybladeFormWeapon(int playerId, std::uintptr_t formEntry, bool& known) {
    known = false;
    if (!g_on || !formEntry) return 0;
    __try {
        const int player = playerId >= 0 ? playerId : CanonicalPlayer();
        const int form = Read<std::uint8_t>(formEntry + kEntryForm);
        if (player < 0 || player >= static_cast<int>(kPartyPlayerCount) || !g_formSeen[player] || form < 1 || form > 6)
            return 0;
        known = true;
        return WeaponFor(Read<std::uint16_t>(formEntry + 0x4E), g_formItem[player][form - 1]);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        known = false;
        return 0;
    }
}

std::uint32_t CopyKeybladeOwnFormWeapon(std::uintptr_t formEntry) {
    if (!formEntry) return 0;
    __try {
        const int form = Read<std::uint8_t>(formEntry + kEntryForm);
        if (form < 1 || form > 6) return 0;
        return WeaponFor(Read<std::uint16_t>(formEntry + 0x4E),
                         Read<std::uint16_t>(GameBase() + kSaveForms + 0x38 * static_cast<std::uintptr_t>(form - 1)));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

void CopyKeybladePreload(std::uint32_t body, int flags, bool bodies, bool roomy) {
    if (!g_on) return;
    for (auto& p : g_preloaded) p = {};
    for (int& g : g_bodyGroup) g = 0;
    __try {
        const std::uintptr_t bodyEntry = Entry(body & 0xFFFFFFF);
        if (!bodyEntry) return;
        const int kind = Read<std::uint16_t>(bodyEntry + 0x4E);
        const std::uint16_t ours = Read<std::uint16_t>(GameBase() + kSaveKeyblade);
        const std::uint32_t ourObject = WeaponFor(kind, ours);
        g_roomItem = ours;
        g_roomObject = ourObject;
        const std::uintptr_t ourEntry = Entry(ourObject);
        if (!ourEntry) return;
        char name[64]{};
        FileName(ourEntry, "mdlx", name, sizeof(name));
        const int group = GroupOf(name);
        if (group < 0) {
            if (g_logged++ < 40) LogLine("copy keyblade: preload of body %#x: our Keyblade %s not asked for: none", body, name);
            return;
        }
        for (unsigned character = 0; bodies && character < kCharacterCount; ++character) {
            const std::uint32_t weapon = kCharacters[character].weapon;
            const std::uintptr_t entry = Entry(weapon);
            if (!entry) continue;
            if (!roomy && weapon != CharacterBodyWeapon(CharacterSkinObject(body, false))) continue;  // our own stays
            reinterpret_cast<void(__fastcall*)(std::uint64_t, int, int, int)>(GameBase() + kAskFiles)(
                weapon | (body & 0x40000000u), group, flags, -1);
            g_bodyGroup[character] = group;
            if (g_logged++ < 40)
                LogLine("copy keyblade: room preload: %s's own weapon (object %#x, %.32s) asked for in group %d",
                    kCharacters[character].label, weapon, reinterpret_cast<const char*>(entry + 8), group);
        }
        if (!roomy) return;  // no room for the others' (character_skin.cpp logs it): their copies hold ours
        for (unsigned player = 0; player < kPartyPlayerCount; ++player) {
            const std::uint16_t item = g_item[player];
            if (!item || item == ours || player == NetLinkPlayerId()) continue;
            const std::uint32_t object = WeaponFor(kind, item);
            const std::uintptr_t entry = Entry(object);
            if (!object || object == ourObject || !entry) continue;
            reinterpret_cast<void(__fastcall*)(std::uint64_t, int, int, int)>(GameBase() + kAskFiles)(
                object | (body & 0x40000000u), group, flags, -1);
            g_preloaded[player] = {item, object, group};
            if (g_logged++ < 40)
                LogLine("copy keyblade: room preload: player %u's Keyblade (item %u, object %#x, %.32s) asked for in group "
                    "%d beside ours (item %u, %s)", player + 1, item, object, reinterpret_cast<const char*>(entry + 8),
                    group, ours, name);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("copy keyblade: exception in the room preload");
    }
}

void CopyKeybladeBuilding(int playerId) { g_building = playerId; }
void CopyKeybladeBuilt() { g_building = -2; }

// Dual-wield Roxas's second Keyblade after a build that was not a room load. The look's row carries weapon kind 10 and
// form 10 (character_skin.cpp), and the player constructor exe+0x3A7A40 builds weapon 1 only when the form value it is
// given is 1-6 or 10; a room load gives it the row's 10, a Drive Form's Revert (form change exe+0x40CE60 to 0), a Game
// Over continue and the like give 0, so the body comes out with weapon 0 only. The same call the constructor makes
// (exe+0x3D7C70(actor, exe+0x3E0CC0(row, 1), 1)) is made here once the body has stood for a moment. It goes through
// the hook above, so a model listed in another group is built from the group that holds it, or not at all. Returns
// 1 built, 0 nothing to do (slot filled, or no Sora Keyblade for the row), -1 not built (files not loaded, or an
// unreadable actor).
int CopyKeybladeGiveDualSecond(std::uintptr_t actor, std::uintptr_t row) {
    int result = -1;
    __try {
        if (!actor || !row) return -1;
        if (Read<std::uintptr_t>(actor + 0xD68) != 0) return 0;
        if (Read<std::uintptr_t>(actor + 0xD60) == 0) return -1;
        auto pick = [&]() {
            return static_cast<std::uint32_t>(
                reinterpret_cast<std::uint64_t(__fastcall*)(std::uintptr_t, int)>(GameBase() + kWeaponObject)(row, 1));
        };
        // The row's own pick (as the constructor makes it). The pick reads the row, not the form (actor+0xDE0); a failed
        // pick logs its object and entry name.
        const std::uint32_t object = pick();
        const std::uintptr_t entry = Entry(object);
        auto good = [&]() { return entry && std::strncmp(reinterpret_cast<const char*>(entry + 8), "W_EX010", 7) == 0; };
        // Only a Keyblade of Sora's family (W_EX010...): the row's own pick, as the constructor makes it.
        if (!good()) {
            static unsigned noPick = 0;
            if (noPick++ < 10) {
                LogLine("copy keyblade: dual wield: no second Keyblade to give on %p (row pick object %#x, entry %p, %.32s)",
                    reinterpret_cast<void*>(actor), object, reinterpret_cast<void*>(entry),
                    entry ? reinterpret_cast<const char*>(entry + 8) : "none");
            }
            return 0;
        }
        // The hook's own build (-2) trusts a model that is merely listed in the slot-1 group; a file still on its way crashes
        // the constructor. Build only when the model and its texture are loaded (state 3) in that group; a model listed
        // elsewhere is built from the group that holds it (loaded-checked in GroupToBuildFrom). This step never asks for the
        // files itself.
        {
            char model[64]{}, texture[64]{};
            FileName(entry, "mdlx", model, sizeof(model));
            FileName(entry, "a.us", texture, sizeof(texture));
            const int group = EffectiveBuildGroup(actor, 1);
            if (ListedIn(model, group) && !(LoadedIn(model, group) && LoadedIn(texture, group))) {
                static unsigned waits = 0;
                if (waits++ < 5) LogLine("copy keyblade: dual wield: %s is listed in group %d but not loaded yet: build skipped (will retry)", model, group);
                return -1;
            }
        }
        reinterpret_cast<void(__fastcall*)(std::uintptr_t, std::uint32_t, int)>(GameBase() + kBuildWeapon)(actor, object, 1);
        const std::uintptr_t weapon1 = Read<std::uintptr_t>(actor + 0xD68);
        const bool built = weapon1 != 0;
        // A new weapon starts hidden (the constructor ends with vtbl+0x80); weapon 0 drawn means this one is shown too
        // (vtbl+0x88, as the live-swap procedure does). Weapon 0 sheathed: both stay hidden.
        if (built) {
            const std::uintptr_t weapon0 = Read<std::uintptr_t>(actor + 0xD60);
            if (weapon0 && (Read<std::uint32_t>(weapon0 + 0x124) & 0x400) == 0) {
                void** handler = reinterpret_cast<void**(__fastcall*)(std::uint32_t)>(GameBase() + 0x4AD270)(Read<std::uint32_t>(weapon1));
                if (handler && *handler)
                    reinterpret_cast<void(__fastcall*)(void**, std::uintptr_t)>(reinterpret_cast<void**>(*handler)[0x88 / sizeof(void*)])(handler, weapon1);
            }
        }
        static unsigned buildLogs = 0;
        if (!built || buildLogs++ < 10) {
            LogLine("copy keyblade: dual wield: our second Keyblade (object %#x, %.32s) %s on %p after a build that gave no weapon 1",
                object, reinterpret_cast<const char*>(entry + 8), built ? "built" : "not built (its files are not loaded)",
                reinterpret_cast<void*>(actor));
        }
        result = built ? 1 : -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static unsigned excLogs = 0;
        if (excLogs++ < 10) LogLine("copy keyblade: exception giving the dual-wield body its second Keyblade");
        result = -1;
    }
    return result;
}

void CopyKeybladeInit() {
    if (SettingInt("KH2COOP_COPY_KEYBLADE", 1) == 0) {
        LogLine("copy keyblade: off (KH2COOP_COPY_KEYBLADE=0): the copies hold our own Keyblade");
        return;
    }
    // Always on: a body character's own weapon (Riku's Way to the Dawn) shows in single player too; the copies' part only
    // runs while a copy is built (g_building) or a peer's Keyblade is known.
    g_on = InstallHookAlways(kBuildWeapon, kBuildWeaponBytes, sizeof(kBuildWeaponBytes),
                        reinterpret_cast<void*>(HookBuildWeapon), reinterpret_cast<void**>(&g_realBuild),
                        "weapon build (each copy's own Keyblade)");
}

}  // namespace kh2coop
