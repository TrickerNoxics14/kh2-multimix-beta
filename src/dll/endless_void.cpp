// Endless Void: the self-check, the item-row guard, the grant and the save guard; its ability, Berserking, is
// endless_combo.cpp.
//
// Grant: everyone has one. Only the save owner gives (the player alone, or the host of a linked party: friends play the
// host's save and its stock is the party's, stock_sync.cpp), with the game's own item get, so the stock sync carries it to
// every friend. Owned = the stock cell plus every present player's worn copies (Sora's Keyblade and the Drive Form
// records'; a friend's from party_gear, else from their avatar packets); the target is the number of players. It tops up
// and never removes. A friend's equip takes one out of the stock a moment before their gear packet shows it worn, so a
// shortfall must last 8 s before the grant fills it (otherwise every equip would add a copy).
//
// Self-check: the merged item table and the Keyblade's files come with the installer. A game whose install is partial or
// old, or whose 03system.bin another mod replaced, must never be given item 602: the game's lookups have no null check for
// an item with no row (exe+0x3E3EF0 reads [row+2], exe+0x3EF8B0 reads [row+4]). The check runs once the item table is in
// memory; until it passes, Endless Void is off in this game (no grant, no endless combo, a friend's 602 shows as a stock
// Keyblade on their copy).
//
// Item-row guard: exe+0x3E3EF0(row) gives an equipment row's stat record (types 2-13 by +6, 14-15 by +4, a bsearch);
// exe+0x3C1190 (the stat sheet build) and the menus call it with the result of the item lookup exe+0x3E39A0, which is null
// for an item with no row, and the read of [null+2] crashes (a Sora copy built with an unknown item in Sora's second
// weapon word). The guard answers null for a null row, which exe+0x3C1190 already handles (no stats).
//
// A beta player here (guest or host): item 602 has no rows or files in that game, so every full game puts it away on its
// own live save at calm moments (AwayFrame): each weapon word holding it gets the Kingdom Key, its stock cell empties,
// the grant and Berserking stop. The places are remembered and get 602 back once no beta is here; a save written
// meanwhile files them in the sidecar too. The Keyblade in hand changes with the next room.
//
// Save guard: a written save never holds item 602, so a game without the mod (or with it turned off) loads it safely.
// Every save the game files passes party_save.cpp's container hook (exe+0x101590 copies the bytes into the container,
// so it is handed a scrubbed copy; the live save keeps Endless Void). EndlessVoidScrubSave puts the Kingdom Key where
// 602 was (13 character records' two weapon words, six form records' Keyblades) and empties its stock cell; the
// weapon places go to the sidecar under the scrubbed save's equipment key. When the save owner's game reads that slot
// again (a load from the title or from the Game Over list), 602 goes back into the bytes read, at each place that still
// holds the Kingdom Key, and the checksum is made right again; the grant then tops up the stock as always. The slot on
// disk is not touched. A save changed without the mod (other equipment: another key) is left alone.
// The game checks a loaded save (exe+0x2ECC00): +8 holds an MSB-first CRC32 (poly 0x04C11DB7, start 0xFFFFFFFF,
// inverted; exe+0x325DC0 / 0x325D70; its table built by exe+0x325E20 with 255 shift steps per entry, not 8) over
// bytes 0..7 and 0xC up to 0x10FC0, then the magic and version 0x3A. A save
// with no matching sum is refused at the load. The scrub recomputes it; it first checks that the save handed to it
// carries the sum this formula gives, and files it unchanged otherwise (a refused save would be worse).

#include "endless_void.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <intrin.h>
#include <vector>

#include "avatar_link.hpp"
#include "character_skin.hpp"
#include "chest_sync.hpp"
#include "common.hpp"
#include "party_link.hpp"
#include "session_cap_rules.hpp"
#include "copy_keyblade.hpp"
#include "follow.hpp"
#include "own_gear.hpp"
#include "party_gear.hpp"
#include "party_save.hpp"
#include "puppet.hpp"

namespace kh2coop {
namespace {

constexpr std::uintptr_t kItemTable = 0x2A25370;   // u64: the live item table (count at +4)
constexpr std::uintptr_t kSave = 0x9A98B0;         // the live save: magic 'KH2J', Sora's record, forms, stock
constexpr std::uint32_t kSaveMagic = 0x4A32484B;
constexpr std::uintptr_t kRecord = 0x24F0;          // Sora's record: +0 the Keyblade
constexpr std::uintptr_t kForms = 0x32F4;           // six Drive Form records of 0x38 bytes: +0 the form's Keyblade
constexpr std::uintptr_t kStock = 0x3580;           // u8 count per stock cell
constexpr std::size_t kSaveSize = 0x10FC0;          // the KH2 save the game files
constexpr std::uintptr_t kRecordSize = 0x114;       // character records from +0x24F0 up to the form records
constexpr int kRecordCount = static_cast<int>((kForms - kRecord) / kRecordSize);  // 13
constexpr unsigned kEndlessVoidCell = 312;          // the merged table's cell, until the self-check reads the row's
constexpr std::uint32_t kSidecarMagic = 0x4532484B; // "KH2E"
constexpr std::uint32_t kSidecarVersion = 2;  // 2: entries name their save slot
constexpr std::size_t kSidecarEntries = 32, kSidecarPlaces = 16;
constexpr std::uintptr_t kItemGet = 0x3C3F00;       // (item, recipient, equip) -> given
constexpr ULONGLONG kGrantEveryMs = 2000, kShortfallMs = 8000;
constexpr std::uintptr_t kRowStats = 0x3E3EF0;     // (item row) -> stat record, or 0
constexpr std::uint8_t kRowStatsBytes[] = {0x0F, 0xB6, 0x41, 0x02, 0x3C, 0x02, 0x72, 0x1A,
                                           0x3C, 0x0D, 0x76, 0x0D, 0x3C, 0x0F, 0x77, 0x12};
using RowStatsFn = std::uintptr_t(__fastcall*)(std::uintptr_t, std::uintptr_t, std::uintptr_t, std::uintptr_t);

bool g_on = false;        // KH2COOP_ENDLESS_VOID
int g_testMissing = 0;    // KH2COOP_TEST_ENDLESS_VOID_MISSING: 1 = act as if the row were missing, 2 = the files
bool g_checked = false;   // the self-check has run (once the item table is in memory)
bool g_ready = false;
RowStatsFn g_realRowStats = nullptr;
unsigned g_noRowLogs = 0;
unsigned g_cell = 0x140;            // item 602's stock cell, read from its row at the self-check (312)
unsigned g_standInCell = 0x140;     // the Kingdom Key's, read the same way
session_cap::EndlessVoidAwayState g_away;
std::vector<std::uint16_t> g_putAway;  // save offsets of the weapon words that got the Kingdom Key while away
unsigned g_putAwaySerial = 0;          // the OwnGearLoadSerial they belong to
bool g_told = false, g_noticeWaiting = false;
ULONGLONG g_lastGrantCheck = 0, g_shortfallSince = 0;
bool g_waitLogged = false;
bool g_readRestored = false;  // a save read got its places back: log once what the running game wears
bool g_scrubLayoutLogged = false;

#pragma pack(push, 1)
struct SidecarEntry {
    std::uint32_t key;      // EndlessVoidEquipKey of the scrubbed save
    std::uint32_t slot;     // PartySaveSlotTag of the slot it was filed in
    std::uint8_t count;     // places used
    std::uint8_t unused;
    std::uint16_t offsets[kSidecarPlaces];  // save offsets of the weapon words that held 602
};
struct SidecarHeader {
    std::uint32_t magic, version, count;
};
#pragma pack(pop)
static_assert(sizeof(SidecarEntry) == 42 && sizeof(SidecarHeader) == 12, "the sidecar's file layout");

std::uint8_t* Save() { return reinterpret_cast<std::uint8_t*>(GameBase() + kSave); }

std::uint32_t CrcMore(std::uint32_t crc, const std::uint8_t* data, std::size_t n) {
    for (std::size_t i = 0; i < n; ++i) {
        crc ^= data[i];
        for (int k = 0; k < 8; ++k) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return crc;
}

// The game's save checksum (exe+0x2ECC00): MSB-first CRC32 over bytes 0..7 and 0xC..0x10FBF, the game's own table.
std::uint32_t SaveChecksum(const std::uint8_t* save) {
    static std::uint32_t table[256];
    static bool built = false;
    if (!built) {
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i << 24;
            // 255 shift steps per entry, as the game's own builder exe+0x325E20 does (not the usual 8)
            for (int k = 0; k < 255; ++k) c = (c & 0x80000000u) ? (c << 1) ^ 0x04C11DB7u : c << 1;
            table[i] = c;
        }
        built = true;
    }
    std::uint32_t crc = 0xFFFFFFFFu;
    auto run = [&](std::size_t from, std::size_t to) {
        for (std::size_t i = from; i < to; ++i) crc = (crc << 8) ^ table[((crc >> 24) ^ save[i]) & 0xFF];
    };
    run(0, 8);
    run(0xC, kSaveSize);
    return ~crc;
}

std::uint16_t Word(const std::uint8_t* save, std::size_t off) {
    std::uint16_t v = 0;
    std::memcpy(&v, save + off, sizeof(v));
    return v;
}

void SetWord(std::uint8_t* save, std::size_t off, std::uint16_t v) {
    std::memcpy(save + off, &v, sizeof(v));
}

// The sidecar, oldest entry first: one per slot whose save was last written here with Endless Void taken out.
std::vector<SidecarEntry> ReadSidecar(char* path, std::size_t pathSize) {
    std::snprintf(path, pathSize, "%s\\kh2coop_endless_void.bin", OwnGearDir());
    std::vector<SidecarEntry> entries;
    FILE* f = nullptr;
    if (fopen_s(&f, path, "rb") != 0 || !f) return entries;
    SidecarHeader h{};
    if (std::fread(&h, sizeof(h), 1, f) == 1 && h.magic == kSidecarMagic && h.version == kSidecarVersion &&
        h.count <= kSidecarEntries) {
        entries.resize(h.count);
        if (h.count && std::fread(entries.data(), sizeof(SidecarEntry), h.count, f) != h.count) entries.clear();
    }
    std::fclose(f);
    return entries;
}

bool WriteSidecar(const char* path, const std::vector<SidecarEntry>& entries) {
    char temp[MAX_PATH + 8]{};
    std::snprintf(temp, sizeof(temp), "%s.new", path);
    FILE* f = nullptr;
    if (fopen_s(&f, temp, "wb") != 0 || !f) return false;
    const SidecarHeader h{kSidecarMagic, kSidecarVersion, static_cast<std::uint32_t>(entries.size())};
    bool ok = std::fwrite(&h, sizeof(h), 1, f) == 1;
    if (ok && !entries.empty()) ok = std::fwrite(entries.data(), sizeof(SidecarEntry), entries.size(), f) == entries.size();
    ok = std::fclose(f) == 0 && ok;
    return ok && MoveFileExA(temp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
}


bool SaveInMemory() {
    __try {
        return *reinterpret_cast<const std::uint32_t*>(Save()) == kSaveMagic;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Our own Sora's worn copies: the Keyblade and the six Drive Form records'.
int WornHere() {
    int n = 0;
    std::uint8_t* s = Save();
    if (*reinterpret_cast<const std::uint16_t*>(s + kRecord) == kEndlessVoidItem) ++n;
    for (int k = 0; k < 6; ++k)
        if (*reinterpret_cast<const std::uint16_t*>(s + kForms + 0x38 * k) == kEndlessVoidItem) ++n;
    return n;
}

// A present friend's worn copies, or -1 while nothing tells us what they wear.
int WornBy(unsigned playerId) {
    PartyGearView view{};
    if (PartyGearOf(playerId, view)) {
        std::uint16_t main = 0;
        std::memcpy(&main, view.record, sizeof(main));
        int n = main == kEndlessVoidItem;
        for (std::uint16_t form : view.formWeapons) n += form == kEndlessVoidItem;
        return n;
    }
    std::uint16_t main = 0, forms[6]{};
    if (!CopyKeybladeSeenItems(playerId, main, forms)) return -1;
    int n = main == kEndlessVoidItem;
    for (std::uint16_t form : forms) n += form == kEndlessVoidItem;
    return n;
}

bool SaveOwner() {
    PartyView v{};
    PartyGetView(v);
    return !v.linked || v.leader;
}

// Settles in the field whether the game loaded the bytes we put it back into.
void RestoredFrame() {
    const char* why = nullptr;
    if (!g_readRestored || !SaveInMemory() || !GameCalm(&why)) return;
    g_readRestored = false;
    LogLine("endless void: in the field after a restored save read: %d worn", WornHere());
}

// Every weapon word that holds Endless Void gets the Kingdom Key (each place noted in `e`), its stock cell empties.
std::size_t ClearPlaces(std::uint8_t* save, SidecarEntry& e, unsigned& stocked) {
    const unsigned cell = g_cell < 0x140 ? g_cell : kEndlessVoidCell;
    std::size_t words = 0;
    auto scrub = [&](std::size_t off) {
        if (Word(save, off) != kEndlessVoidItem) return;
        SetWord(save, off, kEndlessVoidStandIn);
        ++words;
        if (e.count < kSidecarPlaces) e.offsets[e.count++] = static_cast<std::uint16_t>(off);
    };
    for (int r = 0; r < kRecordCount; ++r)
        for (std::size_t w = 0; w < 4; w += 2) scrub(kRecord + kRecordSize * static_cast<std::size_t>(r) + w);
    for (int k = 0; k < 6; ++k) scrub(kForms + 0x38 * static_cast<std::size_t>(k));
    stocked = save[kStock + cell];
    save[kStock + cell] = 0;
    return words;
}

// The remembered places against what they hold now (session_cap::StandInStep), then, while away, whatever 602 is back
// (a look change or a join puts kept gear on again).
void AwayPlaces(std::uint8_t* save) {
    for (std::size_t i = g_putAway.size(); i-- > 0;) {
        const std::size_t off = g_putAway[i];
        const auto step = session_cap::StandInStep(g_away.away, Word(save, off), kEndlessVoidItem, kEndlessVoidStandIn);
        if (step == session_cap::StandIn::Wait) continue;
        if (step == session_cap::StandIn::GiveBack) SetWord(save, off, kEndlessVoidItem);
        if (step == session_cap::StandIn::TakeSpare && g_standInCell < 0x140 && save[kStock + g_standInCell])
            --save[kStock + g_standInCell];
        g_putAway.erase(g_putAway.begin() + static_cast<std::ptrdiff_t>(i));
    }
    if (!g_away.away) return;
    SidecarEntry e{};
    unsigned stocked = 0;
    const std::size_t words = ClearPlaces(save, e, stocked);
    if (!words && !stocked) return;
    for (unsigned p = 0; p < e.count; ++p)
        if (std::find(g_putAway.begin(), g_putAway.end(), e.offsets[p]) == g_putAway.end()) g_putAway.push_back(e.offsets[p]);
    LogLine("endless void: put away, a beta player is here (%zu weapon words to the Kingdom Key, %u out of the bag)", words,
        stocked);
    if (!g_told) g_told = g_noticeWaiting = true;
}

// The put-away places belong to the running game: after the title or another load its Kingdom Keys are its own.
void FreshPutAway() {
    if (OwnGearLoadSerial() == g_putAwaySerial && !GameAtTitle()) return;
    g_putAwaySerial = OwnGearLoadSerial();
    g_putAway.clear();
}

// Every frame: whether a beta player is here; the swap only in the field with no menu open and no scene.
void AwayFrame() {
    const bool wasAway = g_away.away;
    g_away.Update(session_cap::EndlessVoidOffered(BetaBuild()) && NetLinkPartyHasKnownBeta(), GetTickCount64());
    if (wasAway && !g_away.away) g_told = g_noticeWaiting = false;
    FreshPutAway();
    if (!g_ready || !SaveInMemory()) return;
    const char* why = nullptr;
    if ((g_away.away || !g_putAway.empty()) && GameCalm(&why) && !FollowGameCannotStep()) {
        __try {
            AwayPlaces(Save());
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            LogLine("endless void: putting it away faulted");
        }
    }
    static const char kNotice[] = "Endless Void is put away while a beta player is here.";
    if (g_noticeWaiting && ChestSyncShowText(kNotice, kEndlessVoidStandIn)) {
        g_noticeWaiting = false;
        LogLine("notice: %s", kNotice);
    }
}

void GrantFrame() {
    if (g_away.away) g_shortfallSince = 0;  // the 8 s start again once it is back
    if (!g_ready || g_cell >= 0x140 || g_away.away) return;
    const ULONGLONG now = GetTickCount64();
    if (now - g_lastGrantCheck < kGrantEveryMs) return;
    g_lastGrantCheck = now;
    const char* why = nullptr;
    if (!SaveOwner() || !SaveInMemory() || !GameCalm(&why)) {
        g_shortfallSince = 0;
        return;
    }
    const int target = EndlessVoidTarget(), owned = EndlessVoidOwned();
    if (owned < 0) {
        if (!g_waitLogged) LogLine("endless void: a friend's gear is not known yet: the grant waits for it");
        g_waitLogged = true;
        g_shortfallSince = 0;
        return;
    }
    g_waitLogged = false;
    if (owned >= target) {
        g_shortfallSince = 0;
        return;
    }
    if (!g_shortfallSince) {
        g_shortfallSince = now;
        return;
    }
    if (now - g_shortfallSince < kShortfallMs) return;
    g_shortfallSince = 0;
    int given = 0;
    __try {
        const auto itemGet = reinterpret_cast<int(__fastcall*)(int, int, unsigned char)>(GameBase() + kItemGet);
        for (int k = owned; k < target; ++k) given += itemGet(kEndlessVoidItem, 100, 0) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("endless void: the item get faulted");
    }
    LogLine("endless void: granted %d (target %d, owned %d)", given, target, owned);
}

std::uintptr_t __fastcall HookRowStats(std::uintptr_t row, std::uintptr_t b, std::uintptr_t c, std::uintptr_t d) {
    if (row == 0) {
        if (g_noRowLogs < 20) {
            ++g_noRowLogs;
            LogLine("item row guard: no row (caller exe+0x%llX): no stats from it",
                static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - GameBase()));
        }
        return 0;
    }
    return g_realRowStats(row, b, c, d);
}

bool FileThere(const char* ext) {
    const char* root = CharacterSkinAssetRoot();
    if (!root || !root[0]) return false;
    char path[MAX_PATH]{};
    std::snprintf(path, sizeof(path), "%s\\obj\\%s.%s", root, kEndlessVoidModel, ext);
    const DWORD attributes = GetFileAttributesA(path);
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
}

bool ItemTableLoaded() {
    __try {
        const std::uintptr_t table = *reinterpret_cast<const std::uintptr_t*>(GameBase() + kItemTable);
        return table != 0 && *reinterpret_cast<const int*>(table + 4) > 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Runs once, as soon as the item table is in memory.
void SelfCheck() {
    if (g_checked || !g_on || !ItemTableLoaded()) return;
    g_checked = true;
    const bool row = ItemTableHasRow(kEndlessVoidItem) && g_testMissing != 1;
    if (row) {
        __try {  // item 602's stock cell: its row's +0x12 (312 in the merged table)
            const std::uintptr_t table = *reinterpret_cast<const std::uintptr_t*>(GameBase() + kItemTable);
            const int count = *reinterpret_cast<const int*>(table + 4);
            for (int i = 0; i < count && i < 4096; ++i) {
                const std::uintptr_t r = table + 8 + static_cast<std::uintptr_t>(i) * 0x18;
                const std::uint16_t id = *reinterpret_cast<const std::uint16_t*>(r);
                if (id == kEndlessVoidItem) g_cell = *reinterpret_cast<const std::uint16_t*>(r + 0x12);
                if (id == kEndlessVoidStandIn) g_standInCell = *reinterpret_cast<const std::uint16_t*>(r + 0x12);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    const bool files = FileThere("mdlx") && FileThere("a.us") && g_testMissing != 2;
    const bool guard = PartySaveWriteGuardOn();
    g_ready = row && files && guard;
    if (g_ready) {
        LogLine("endless void: on (item %u, object %#x, %s)", kEndlessVoidItem, kEndlessVoidObject, kEndlessVoidModel);
    } else if (!row) {
        LogLine("endless void: off (no item row %u)%s: this game's 03system.bin is not the mod's merged one",
            kEndlessVoidItem, g_testMissing == 1 ? " [test setting]" : "");
    } else if (!files) {
        LogLine("endless void: off (%s files missing)%s: obj\\%s.mdlx and .a.us are not in %s", kEndlessVoidModel,
            g_testMissing == 2 ? " [test setting]" : "", kEndlessVoidModel, CharacterSkinAssetRoot());
    } else {
        LogLine("endless void: off (its save guard is not in: party_save.cpp's save hooks are off (KH2COOP_PARTY=0) "
                "or failed, so written saves could not be kept free of item %u)", kEndlessVoidItem);
    }
}

}  // namespace

bool EndlessVoidAway() { return g_away.away; }

bool EndlessVoidPutAwayAt(std::size_t saveOffset) {
    FreshPutAway();
    return std::find(g_putAway.begin(), g_putAway.end(), saveOffset) != g_putAway.end();
}

void EndlessVoidSetPutAway(std::size_t saveOffset, bool putAway) {
    if (EndlessVoidPutAwayAt(saveOffset) == putAway) return;
    if (putAway)
        g_putAway.push_back(static_cast<std::uint16_t>(saveOffset));
    else
        g_putAway.erase(std::find(g_putAway.begin(), g_putAway.end(), saveOffset));
}

void EndlessVoidInit() {
    // Every game needs the item-row guard: the other edition, or a save, can hand it an item it has no row for.
    InstallHookAlways(kRowStats, kRowStatsBytes, sizeof(kRowStatsBytes), reinterpret_cast<void*>(HookRowStats),
        reinterpret_cast<void**>(&g_realRowStats), "item row guard (no stats for an item with no row)");
    if (!session_cap::EndlessVoidOffered(BetaBuild())) {  // the beta zip has none of its files
        g_on = false;
        LogLine("endless void: not in the beta build");
        return;
    }
    g_on = SettingInt("KH2COOP_ENDLESS_VOID", 1) != 0;
    g_testMissing = SettingInt("KH2COOP_TEST_ENDLESS_VOID_MISSING", 0);
    if (!g_on) {
        LogLine("endless void: off (KH2COOP_ENDLESS_VOID=0): no grant, no endless combo");
    }
}

void EndlessVoidFrame() {
    SelfCheck();
    AwayFrame();  // before the grant: what is given back counts as owned
    GrantFrame();
    RestoredFrame();
}

std::uint32_t EndlessVoidEquipKey(const std::uint8_t* save) {
    std::uint32_t crc = 0xFFFFFFFFu;
    crc = CrcMore(crc, save + kRecord, 4);            // the two weapon words
    crc = CrcMore(crc, save + kRecord + 0x10, 0x24);  // armor and accessory counts and slots
    for (int k = 0; k < 6; ++k) crc = CrcMore(crc, save + kForms + 0x38 * k, 2);
    return ~crc;
}

void EndlessVoidRestoreRead(std::uint8_t* save, std::size_t size, std::uint32_t slotTag) {
    if (!save || size < kSaveSize || *reinterpret_cast<const std::uint32_t*>(save) != kSaveMagic ||
        !EndlessVoidReady() || !SaveOwner())
        return;
    char path[MAX_PATH + 40]{};
    const std::vector<SidecarEntry> entries = ReadSidecar(path, sizeof(path));
    const std::uint32_t key = EndlessVoidEquipKey(save);
    const SidecarEntry* e = session_cap::SavedPlaces(entries.data(), entries.size(), key, slotTag);
    if (!e) return;
    std::uint32_t stored = 0;
    std::memcpy(&stored, save + 8, sizeof(stored));
    if (stored != SaveChecksum(save)) return;  // a damaged save stays one the game refuses
    std::uint16_t offsets[kSidecarPlaces];
    std::memcpy(offsets, e->offsets, sizeof(offsets));
    const unsigned back = session_cap::PutPlacesBack(save, kSaveSize, offsets,
        std::min<std::size_t>(e->count, kSidecarPlaces), kEndlessVoidItem, kEndlessVoidStandIn);
    if (!back) return;
    const std::uint32_t resum = SaveChecksum(save);
    std::memcpy(save + 8, &resum, sizeof(resum));
    g_readRestored = true;
    LogLine("endless void: restored %u of %u places in the save read (slot %08X, key %08X)", back, e->count, slotTag, key);
}

std::size_t EndlessVoidScrubSave(std::uint8_t* save, std::size_t size, std::uint32_t slotTag) {
    if (!save || size < kSaveSize || *reinterpret_cast<const std::uint32_t*>(save) != kSaveMagic) return 0;
    const unsigned cell = g_cell < 0x140 ? g_cell : kEndlessVoidCell;
    std::uint32_t stored = 0;
    std::memcpy(&stored, save + 8, sizeof(stored));
    const std::uint32_t sum = SaveChecksum(save);
    if (sum != stored) {
        LogLine("endless void: a written save's checksum is %08X, not %08X as the game's formula gives: it is filed "
                "unchanged (it may hold Endless Void)", stored, sum);
        return 0;
    }
    if (!g_scrubLayoutLogged) {
        g_scrubLayoutLogged = true;
        LogLine("endless void: a written save is cleared of it in %d character records (+0x%X, 0x%X each, two weapon "
                "words), 6 form records (+0x%X) and stock cell %u", kRecordCount, static_cast<unsigned>(kRecord),
            static_cast<unsigned>(kRecordSize), static_cast<unsigned>(kForms), cell);
    }
    SidecarEntry e{};
    e.slot = slotTag;
    unsigned stocked = 0;
    const std::size_t words = ClearPlaces(save, e, stocked);
    for (std::uint16_t off : g_putAway)  // put away for a beta player: the load gives these back too
        if (e.count < kSidecarPlaces && Word(save, off) == kEndlessVoidStandIn) e.offsets[e.count++] = off;
    if (words || stocked) {
        const std::uint32_t resum = SaveChecksum(save);
        std::memcpy(save + 8, &resum, sizeof(resum));
    }
    e.key = EndlessVoidEquipKey(save);
    // The slot's entry follows this save: an older one for the same slot goes (the slot now holds this save, so it
    // would put Endless Void back over a Kingdom Key worn for real), and a new one is kept when weapon places were
    // cleared. Only the save owner's game keeps entries, as only it restores: a friend's game files the host's save too (into
    // its own copy), and two games on one PC share the folder, so a friend's clean write would drop the host's entry.
    bool kept = true, dropped = false;
    if (SaveOwner()) {
        char path[MAX_PATH + 40]{};
        std::vector<SidecarEntry> entries = ReadSidecar(path, sizeof(path));
        for (std::size_t i = entries.size(); i-- > 0;) {
            if (slotTag && entries[i].slot == slotTag) {
                entries.erase(entries.begin() + static_cast<std::ptrdiff_t>(i));
                dropped = true;
            }
        }
        if (e.count) entries.push_back(e);
        if (entries.size() > kSidecarEntries) entries.erase(entries.begin());
        if (dropped || e.count) kept = WriteSidecar(path, entries);
    } else {
        e.count = 0;  // nothing kept: the log says so
    }
    if (!words && !stocked) {
        if (dropped) LogLine("endless void: slot %08X saved without it: its old entry dropped", slotTag);
        return 0;
    }
    LogLine("endless void: save scrubbed: %zu places (%zu weapon words to the Kingdom Key, stock cell %u from %u to 0), "
            "key %08X, slot %08X%s", words + (stocked ? 1 : 0), words, cell, stocked, e.key, slotTag,
        !kept ? "; the sidecar could not be written (the load will not put them back)"
              : e.count ? "" : " (a friend's copy: no sidecar entry)");
    return words + (stocked ? 1 : 0);
}

std::size_t EndlessVoidScrubCopy(std::uint8_t* save, std::size_t size) {
    if (!save || size < kSaveSize || *reinterpret_cast<const std::uint32_t*>(save) != kSaveMagic) return 0;
    SidecarEntry unused{};
    unsigned stocked = 0;
    const std::size_t words = ClearPlaces(save, unused, stocked);
    if (!words && !stocked) return 0;
    const std::uint32_t resum = SaveChecksum(save);  // consistent with what it now holds
    std::memcpy(save + 8, &resum, sizeof(resum));
    return words + (stocked ? 1 : 0);
}

int EndlessVoidTarget() {
    PartyView v{};
    PartyGetView(v);
    if (!v.linked) return 1;
    int players = 0;
    for (unsigned mask = NetLinkPartyMask(); mask; mask &= mask - 1) ++players;
    return players > 0 ? players : 1;
}

int EndlessVoidOwned() {
    if (!SaveInMemory() || g_cell >= 0x140) return -1;
    int owned = 0;
    __try {
        owned = Save()[kStock + g_cell] + WornHere();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
    PartyView v{};
    PartyGetView(v);
    if (!v.linked) return owned;
    const unsigned mask = NetLinkPartyMask(), self = NetLinkPlayerId();
    for (unsigned id = 0; id < 8; ++id) {
        if (!(mask & (1u << id)) || id == self) continue;
        const int theirs = WornBy(id);
        if (theirs < 0) return -1;
        owned += theirs;
    }
    return owned;
}

bool EndlessVoidReady() {
    SelfCheck();
    return g_ready;
}

bool KeybladeItemUsable(std::uint16_t item) {
    if (item == 0) return false;
    if (item == kEndlessVoidItem) return EndlessVoidReady();
    return ItemTableHasRow(item);
}

}  // namespace kh2coop
