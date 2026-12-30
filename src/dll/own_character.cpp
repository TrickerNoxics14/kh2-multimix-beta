// Each friend's own character in the host's playthrough (who owns what: own_rules.hpp).
//
// The playthrough: a KH2 save has no id of its own, so the host gives each one a random one: a party NEW GAME makes a new
// one; a slot loaded at the title brings the one that slot was last saved with (kh2coop_playthroughs.txt beside the game:
// "slot id" lines), or a new one the first time. The id rides on the save offer and the NEW GAME packet (party_save.cpp).
//
// A friend keeps, per playthrough (kh2coop_char_<id>_sora.bin), what own_rules::Character holds. With no file yet the
// character the save gives stays, and is ours from then on, without the host's battle items. The bag, the story and the
// chests stay the host's.
//
// Munny and battle items go back in time with the host's bag: what they were at each save of the host's is kept in
// kh2coop_savemunny_<id>.bin.

#include "own_character.hpp"

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "character_catalog.hpp"
#include "common.hpp"
#include "diag_hud.hpp"
#include "offsets.hpp"
#include "own_gear.hpp"
#include "own_rules.hpp"
#include "party_save.hpp"
#include "tips.hpp"

namespace kh2coop {
namespace {

constexpr std::uintptr_t kSave = 0x9A98B0;
constexpr std::uint32_t kSaveMagic = 0x4A32484B;  // "KH2J"
constexpr std::uintptr_t kBonusTable = 0x2AE58F8;  // u64: u32 count at +4, then 16-byte rows
constexpr std::uintptr_t kTreasureTable = 0x2A0F7A0;  // u16 count at +2, 12-byte rows from +4
constexpr std::uintptr_t kItemRecord = 0x3E39A0;   // (item) -> record: +2 u8 type (0x13 ability)
using own_rules::Character;

std::uint32_t g_hostId = 0;    // friend: the host's playthrough
std::uint32_t g_readyFor = 0;  // friend: the host's playthrough whose save is loaded here (0: one of our own)
std::uint32_t g_ourId = 0;     // host: the playthrough of the save we play
bool g_hostSaveLoading = false;  // friend: the load our title runs is the host's save (not one of our own)
bool g_newGame = false;          // friend: that load is the host's NEW GAME
Character g_last{};
bool g_haveLast = false;
bool g_bagTip = false;  // friend: its item slots start empty in this playthrough, and it was not told why
std::uint32_t g_lastFor = 0;

std::uint8_t* Save() { return reinterpret_cast<std::uint8_t*>(GameBase() + kSave); }
bool SaveThere() { return *reinterpret_cast<const std::uint32_t*>(Save()) == kSaveMagic; }

std::uint32_t NewId() {
    LARGE_INTEGER t{};
    QueryPerformanceCounter(&t);
    std::uint32_t x = static_cast<std::uint32_t>(t.QuadPart) ^ static_cast<std::uint32_t>(t.QuadPart >> 32) ^
                      (GetCurrentProcessId() * 2654435761u) ^ static_cast<std::uint32_t>(GetTickCount64() * 40503u);
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    return x ? x : 1;
}

void SlotsPath(char* out, std::size_t size) { std::snprintf(out, size, "%s\\kh2coop_playthroughs.txt", OwnGearDir()); }

// ---- host: which playthrough each slot holds ----
std::uint32_t SlotIdRead(int slot) {
    char path[MAX_PATH];
    SlotsPath(path, sizeof(path));
    FILE* f = nullptr;
    if (fopen_s(&f, path, "r") != 0 || !f) return 0;
    std::uint32_t found = 0;
    int s = 0;
    unsigned id = 0;
    while (fscanf_s(f, "%d %x", &s, &id) == 2)
        if (s == slot) found = id;  // the last line for a slot wins
    fclose(f);
    return found;
}

void SlotIdWrite(int slot, std::uint32_t id) {
    char path[MAX_PATH];
    SlotsPath(path, sizeof(path));
    FILE* f = nullptr;
    if (fopen_s(&f, path, "a") != 0 || !f) {
        LogLine("own character: %s can't be written", path);
        return;
    }
    std::fprintf(f, "%d %08X\n", slot, id);
    fclose(f);
}

// ---- friend: our character ----
// What our file held (0: none we can use).
std::size_t Load(std::uint32_t id, Character& c) {
    char path[MAX_PATH];
    // A file may still carry the name of a look: the one written last that can be read is ours.
    for (unsigned i = 0; i < kCharacterCount && OwnGearNewestFile("char", id, path, sizeof(path)); ++i) {
        c = {};
        std::size_t got = 0;
        FILE* f = nullptr;
        if (fopen_s(&f, path, "rb") == 0 && f) {
            got = fread(&c, 1, sizeof(c), f);
            fclose(f);
        }
        if (own_rules::CharacterFileOk(c, got, id)) return got;
        OwnGearSetAside(path);
    }
    c = {};
    return 0;
}

// The abilities boss bonus `id` hands Sora. A row: +0 the bonus, +1 the character (1 Sora), +8 and +0xA its items.
template <typename Give>
void BonusAbilities(unsigned id, Give give) {
    const auto* table = *reinterpret_cast<const std::uint8_t* const*>(GameBase() + kBonusTable);
    if (!table) {
        LogLine("own character: no bonus table: bonus %u's abilities are left as they are", id);
        return;
    }
    std::uint32_t count = 0;
    std::memcpy(&count, table + 4, 4);
    if (count > 1024) return;
    using ItemRecordFn = const std::uint8_t*(__fastcall*)(int);
    const auto itemRecord = reinterpret_cast<ItemRecordFn>(GameBase() + kItemRecord);
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint8_t* row = table + 8 + i * 16;
        if (row[0] != id || row[1] != 1) continue;
        for (int at = 8; at <= 10; at += 2) {
            std::uint16_t item = 0;
            std::memcpy(&item, row + at, 2);
            const std::uint8_t* record = item ? itemRecord(item) : nullptr;
            if (!record || record[2] != 0x13) continue;
            LogLine("own character: bonus %u differs from what we left with: ability %u follows the save", id, item);
            give(item);
        }
    }
}

// The abilities the chest or event reward with opened bit `chest` hands Sora. A treasure row (chest_sync.cpp):
// +2 u16 item, +10 u16 opened bit.
template <typename Give>
void ChestAbilities(unsigned chest, Give give) {
    const auto* table = *reinterpret_cast<const std::uint8_t* const*>(GameBase() + kTreasureTable);
    if (!table || !chest) return;
    std::uint16_t count = 0;
    std::memcpy(&count, table + 2, 2);
    using ItemRecordFn = const std::uint8_t*(__fastcall*)(int);
    const auto itemRecord = reinterpret_cast<ItemRecordFn>(GameBase() + kItemRecord);
    for (unsigned i = 0; i < count && i < 4096; ++i) {
        const std::uint8_t* row = table + 4 + i * 12;
        std::uint16_t item = 0, bit = 0;
        std::memcpy(&item, row + 2, 2);
        std::memcpy(&bit, row + 10, 2);
        if (bit != chest) continue;
        const std::uint8_t* record = item ? itemRecord(item) : nullptr;
        if (!record || record[2] != 0x13) continue;
        LogLine("own character: reward %u differs from what we left with: ability %u follows the save", chest, item);
        give(item);
    }
}

void Store(const Character& c) {
    char path[MAX_PATH];
    std::snprintf(path, sizeof(path), "%s\\kh2coop_char_%08X_%s.bin", OwnGearDir(), c.playthrough, kCharacters[0].id);
    if (!OwnGearWriteFile(path, &c, sizeof(c))) {
        LogLine("own character: %s can't be written", path);
        return;
    }
    g_last = c;
    g_haveLast = true;
    g_lastFor = c.playthrough;
}

// ---- friend: our munny and battle items at the host's saves ----
own_rules::PurseFile g_purses;

void PursePath(char* out, std::size_t size) {
    std::snprintf(out, size, "%s\\kh2coop_savemunny_%08X.bin", OwnGearDir(), g_readyFor);
}

// This playthrough's table into g_purses (an empty one when there is none).
void ReadPurses() {
    char path[MAX_PATH];
    PursePath(path, sizeof(path));
    OwnGearSettleFiles();
    FILE* f = nullptr;
    if (fopen_s(&f, path, "rb") == 0 && f) {
        const std::size_t got = fread(&g_purses, 1, sizeof(g_purses), f);
        fclose(f);
        if (own_rules::PurseFileOk(g_purses, got)) return;
        OwnGearSetAside(path);
    }
    g_purses = {own_rules::kPurseMagic, own_rules::kPurseVersion};
}

}  // namespace

void OwnCharacterKeepPurse(std::uint32_t save) {
    ReadPurses();
    g_purses.count = own_rules::RememberSave(g_purses.at, g_purses.count, own_rules::kPurses, own_rules::CapturePurse(Save(), save));
    char path[MAX_PATH];
    PursePath(path, sizeof(path));
    if (!OwnGearWriteFile(path, &g_purses, own_rules::PurseFileBytes(g_purses.count)))
        LogLine("own character: our munny can't be kept with the host's save %08X", save);
}

void OwnCharacterPutBackPurse(std::uint32_t save) {
    ReadPurses();
    if (own_rules::PutPurse(Save(), g_purses, save))
        LogLine("own character: our munny and battle items are those of the save being loaded (%08X)", save);
}

void OwnCharacterNewSaveFile() {
    char path[MAX_PATH], old[MAX_PATH];
    SlotsPath(path, sizeof(path));
    std::snprintf(old, sizeof(old), "%s.old", path);
    if (MoveFileExA(path, old, MOVEFILE_REPLACE_EXISTING))
        LogLine("own character: a new co-op save file: its slots start new playthroughs (the old list: %s)", old);
}

void OwnCharacterInit() {
    LogLine("own character: on: in the party each friend keeps its own level, stats, abilities, growth, Drive Forms, "
            "munny and battle items per host playthrough (kh2coop_char_<playthrough>_sora.bin)");
}

std::uint32_t OwnCharacterHostPlaythrough() {
    if (!g_ourId) g_ourId = NewId();
    return g_ourId;
}

void OwnCharacterHostNewGame() {
    g_ourId = NewId();
    LogLine("own character: a new playthrough %08X (the party's NEW GAME)", g_ourId);
}

void OwnCharacterHostLoaded(int slot) {
    const std::uint32_t id = SlotIdRead(slot);
    if (id) {
        g_ourId = id;
        LogLine("own character: slot %d holds playthrough %08X", slot, id);
        return;
    }
    g_ourId = NewId();
    SlotIdWrite(slot, g_ourId);
    LogLine("own character: slot %d had no playthrough yet: %08X from now on", slot, g_ourId);
}

void OwnCharacterHostSaved(int slot) {
    const std::uint32_t id = OwnCharacterHostPlaythrough();
    if (SlotIdRead(slot) == id) return;
    SlotIdWrite(slot, id);
    LogLine("own character: slot %d now holds playthrough %08X", slot, id);
}

void OwnCharacterSetHostPlaythrough(std::uint32_t id, bool newGame) {
    if (id != g_hostId) LogLine("own character: the host's playthrough is %08X%s", id, newGame ? " (a new game)" : "");
    g_hostId = id;
    // A new game is ours from the start. An offer alone changes nothing about the save loaded here.
    if (newGame) g_readyFor = id;
    g_hostSaveLoading = g_newGame = newGame;
    g_haveLast = false;
}

void OwnCharacterHostSaveLoading(bool loading) {
    g_hostSaveLoading = loading;
    g_newGame = false;
}

std::uint32_t OwnCharacterGearKey() { return g_readyFor; }

bool OwnCharacterMayKeep() {
    PartyView v;
    PartyGetView(v);
    return own_rules::MayKeep(g_readyFor, g_hostId, v.linked && !v.leader);
}

void OwnCharacterAtTitle() { g_readyFor = 0; }

bool OwnCharacterPutBack() {
    if (!g_hostId) return false;
    if (!g_hostSaveLoading) {
        // One of our own saves (a friend back at its title can load one): our character in the host's playthrough
        // isn't put on it, and it isn't kept as ours there.
        if (g_readyFor) LogLine("own character: a save of our own loaded: our character in playthrough %08X is left alone",
                                g_hostId);
        g_readyFor = own_rules::ReadyFor(g_hostId, false);
        return false;
    }
    g_hostSaveLoading = false;
    const std::uint32_t ready = own_rules::ReadyFor(g_hostId, true);
    __try {
        if (!SaveThere()) return false;
        Character c{};
        const std::size_t got = Load(g_hostId, c);
        std::uint8_t* s = Save();
        const unsigned hostLevel = s[own_rules::kRecordAt + 0xF];
        own_rules::PutCharacter(s, c, got, g_newGame, [](unsigned id, auto give) { BonusAbilities(id, give); },
            [](unsigned chest, auto give) { ChestAbilities(chest, give); });
        g_readyFor = ready;
        g_haveLast = false;  // the next keep writes: an older file gets the munny and the item slots
        g_bagTip = !got && !g_newGame;
        if (!got) {
            LogLine("own character: no character of ours in playthrough %08X yet: the save's stays (ours from now "
                "on: level %u), its battle item slots emptied unless a new game", g_hostId, hostLevel);
            return true;
        }
        LogLine("own character: ours put back in playthrough %08X: level %u (the save's %u), growth %u, EXP %u%s",
            g_hostId, c.stats[0xF - own_rules::kStatFirst], hostLevel, c.stats[0xE - own_rules::kStatFirst], c.exp,
            got >= offsetof(Character, bonuses) ? ", munny and battle items" : "");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("own character: exception putting ours back");
    }
    return true;
}

void OwnCharacterKeep() {
    if (!g_readyFor || !OwnCharacterMayKeep()) return;
    if (g_bagTip && !*reinterpret_cast<const std::uint32_t*>(GameBase() + offsets::kFrozenGroups) &&  // not in a scene
        ShowTip(L"The party shares one bag. Put items on Sora from the Items menu.", GetTickCount64(), InfoPanelNotice))
        g_bagTip = false;
    __try {
        if (!SaveThere()) return;
        const Character c = own_rules::CaptureCharacter(Save(), g_readyFor);
        if (g_haveLast && g_lastFor == g_readyFor && std::memcmp(&c, &g_last, sizeof(c)) == 0) return;
        const bool levelMoved = !g_haveLast || g_last.stats[0xF - own_rules::kStatFirst] != c.stats[0xF - own_rules::kStatFirst] ||
                                g_last.stats[0xE - own_rules::kStatFirst] != c.stats[0xE - own_rules::kStatFirst];
        Store(c);
        static unsigned keeps = 0;
        if (levelMoved || ++keeps % 100 == 1)  // the EXP changes with every kill: a line for a new level, now and then
            LogLine("own character: ours kept (playthrough %08X: level %u, growth %u, EXP %u)", g_readyFor,
                c.stats[0xF - own_rules::kStatFirst], c.stats[0xE - own_rules::kStatFirst], c.exp);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

}  // namespace kh2coop
