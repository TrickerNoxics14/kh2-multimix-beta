// One shared item stock for the whole party: every item a player gains, uses, equips, buys or sells changes the party's
// one stock; gear is in the stock too; what a player wears stays theirs; every pickup goes to everyone. Munny stays each
// player's. Key items (the stock's flag bits, save+0x36C0: Drive Forms, maps, ...) are the party's too, add-only: the
// story does not give them to every game (the Mysterious Tower's rewards run in the host's scenes only; a friend only
// follows the room and gets the scene's story flag, and would keep '?' for Magic and Drive until a restart). The host's
// bits ride in its snapshot and are added to a friend's at calm moments; a friend's own new bit goes to the host in its
// next change.
// The command menu's Magic and Drive rows are only built again at a room change (the magic slots exe+0x3C5DC0 and the
// menu's list; the Drive row is a latch, menu +0x24 bit 5 set while no form is owned, and never looked at again): when
// the spells or forms this game owns change, they are built again at the next calm moment (every role).
//
// The stock is the save's count table, save+0x3580, 0x140 cells (an item's cell is its record's u16 at +0x12, the
// record from exe+0x3E39A0; gear sits there too: equipping takes one out, exe+0x3C49C0(item, 100), and puts the old one
// back, exe+0x3C3F00(item, 100, 0); a worn item is in the character's record, not in the stock).
//   - The host's table is the party's stock (in an online party every friend plays the host's save; only the host saves).
//     The host sends it to everyone ("KH2i" snapshot: the 320 counts, an epoch, a revision and, per player, the last of
//     their changes it applied) once a second and within a few frames of any change.
//   - A friend's game finds its own changes by comparing its table every frame with the last one it knew: whatever
//     changed it (a pickup, using an item, equipping, a shop, synthesis, a slot refill) shows as a count that moved. Such
//     a change goes to the host as a numbered transaction of cell deltas (resent until the host's snapshot acks it); the
//     host adds it to its table (0..99) at a calm moment. The friend shows the host's counts plus its own changes the
//     host hasn't applied yet, written into its table at calm moments (no menu, no frozen event, no cutscene).
//   - Not a friend's change: what every game gives on its own - a chest (chest_sync.cpp gives it in every game) and an
//     event reward through the treasure call (exe+0x3A1B60, its item get returns to exe+0x3A1C1B), a script's item trap
//     (exe+0x41E8A0, returns to exe+0x41E8B6), the gear of a member who leaves the party in a scene (exe+0x3FD8D0) -, what
//     every game takes on its own (a story item, a Torn Page) and, at a friend's join, the host's items its record started
//     with that own_gear.cpp hands back; those calls are measured (the table before and after) and left out. A host's
//     item the friend keeps wearing is a loan: when it comes back to the stock later it is absorbed, not sent.
//   - A load (the save appears, more than 40 counts change in one frame, a spell's level drops, the stock is empty at
//     once or its play time jumps with a count: a Game Over reload, a new save) starts over:
//     the host takes a new epoch, a friend drops its unacked changes and waits for the host's next snapshot.
// Puzzle pieces (Jiminy's Journal; when any player collects a golden crown in the field, every player gets that piece):
// one bit each at save+0x24A0 (jigsaw_merge.hpp), add-only, the same road as the key items. A friend's new bit goes to the
// host in its next change (kJigsawEntry | bit), the host's bits ride in its snapshot (version 3) and are added to a
// friend's at calm moments, silently: only the player who touched the crown sees the "got" message. A crown still lying
// in another game's room vanishes there at its next room load (the object checks the bit when it is made).
// The last of an item (stock_swap_rules.hpp): a friend's table is not written while its menu is open, so two menus can both
// take it. The first change to reach the host's stock wins. A later friend's trade of a slot is left out as a whole and the
// host says so ("KH2i" refusals, sent ahead of each snapshot); that friend's game puts the old item back in the slot at a
// calm moment. A use with no slot (a potion from the menu, a sale) stops at 0. The player is told either way.
// The host owes the old item until the friend says it has it again: a friend who leaves first gets no refusals for its
// queued changes, and what is still owed goes to the bag.
// A save (the host's): the changes that wait for its save screen to close are added just before the game copies the live save.
// KH2COOP_SHARED_STOCK=0 turns it off (every game its own stock).

#include "stock_sync.hpp"

#include <windows.h>
#include <intrin.h>

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "avatar_link.hpp"
#include "chest_sync.hpp"
#include "common.hpp"
#include "desync_log.hpp"
#include "diag_hud.hpp"
#include "downed.hpp"
#include "game_over.hpp"
#include "game_over_rules.hpp"
#include "jigsaw_merge.hpp"
#include "own_character.hpp"
#include "own_gear.hpp"
#include "party_link.hpp"
#include "endless_void.hpp"
#include "session_cap_rules.hpp"
#include "stock_defer_rules.hpp"
#include "stock_swap_rules.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

constexpr std::uint32_t kMagic = 0x6932484B;  // "KH2i"
constexpr std::uint16_t kVersion = kStockVersion;  // 2: the snapshot carries the host's key items; 3: and the puzzle bytes
constexpr std::uintptr_t kSave = 0x9A98B0;     // the save; "KH2J" while one is loaded
constexpr std::uint32_t kSaveMagic = 0x4A32484B;
constexpr std::uintptr_t kCounts = 0x3580;     // the stock's counts (u8 per cell)
constexpr unsigned kCells = 0x140;
constexpr std::uintptr_t kPlayTime = 0x2444;   // u32, 60 a second
constexpr std::uintptr_t kFlags = 0x36C0;      // the key items: one bit each (the item record's u16 at +0x12)
constexpr unsigned kFlagBytes = 0x20;
constexpr std::uint16_t kFlagEntry = 0x8000;   // a change entry for a key item: kFlagEntry | bit, delta +1
// The command menu's Magic and Drive rows.
constexpr std::uintptr_t kFieldMenu = 0x2A10620;    // the field command menu (one object, every local player's)
constexpr std::uintptr_t kMenuLatch = 0x24;         // u32: bit 5 = no Drive Form (set, the Drive row isn't built again)
constexpr std::uint32_t kNoDriveBit = 0x20;
constexpr std::uintptr_t kMagicRows = 0x2A23C68;    // the magic slot rows (null until the system files are read)
constexpr std::uintptr_t kMagicSlots = 0x3C5DC0;    // (): the six magic slots from the spells owned (a room change's)
constexpr std::uint8_t kMagicSlotsBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C,
                                             0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57};
constexpr std::uintptr_t kMenuMagicList = 0x3F2910;  // (menu): its Magic list (+0xB68) from the slots (no other caller)
constexpr std::uint8_t kMenuMagicListBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C,
                                                0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x48};
constexpr std::uintptr_t kMenuBuild = 0x3F29E0;      // the menu's build: checked, so the two above are this build's
constexpr std::uint8_t kMenuBuildBytes[] = {0x40, 0x57, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x8B,
                                            0x91, 0xD8, 0x0B, 0x00, 0x00, 0x48, 0x8B, 0xF9};
using stock_defer::kSpellCells;
struct FormBit {
    std::uint16_t bit;
    const char* name;
};
constexpr FormBit kFormBits[] = {{1, "Valor"}, {2, "Wisdom"}, {4, "Final"}, {5, "Anti"}, {6, "Master"}, {83, "Limit Form"}};
constexpr std::uintptr_t kItemRecord = 0x3E39A0;  // (item) -> record: +2 u8 type (0x13 ability), +3 bit 0 flag item, +0x12 u16 cell
constexpr std::uintptr_t kItemGet = 0x3C3F00;     // (item, recipient, equip) -> given
constexpr std::uint8_t kItemGetBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10};
constexpr std::uintptr_t kFromTreasure = 0x3A1C1B;    // the item get's return inside the treasure call (chests, events)
constexpr std::uintptr_t kFromScriptTrap = 0x41E8B6;  // ... inside the script's item trap (exe+0x41E8A0)
// The bonus function (exe+0x3EDCA0, shared_progress.cpp hooks it as each game's boss bonus) and its rows (exe+0x3EDF90):
// an item it gives is every game's too.
constexpr std::uintptr_t kBonusFrom = 0x3EDCA0, kBonusTo = 0x3EE200;
// The end of a scene that takes a member out of the party (its one caller, exe+0x3A497F): what he wore and carried goes back
// into the stock, in every game.
constexpr std::uintptr_t kLeaverFrom = 0x3FD8D0, kLeaverTo = 0x3FDC77;
// The item take (exe+0x3C49C0; party_menu.cpp's hook) as every game makes it: a room script's (exe+0x41E8D0 jumps there, so it
// returns into the script engine) and the story flag setter's (a Torn Page, when a chapter of the 100 Acre Wood opens).
constexpr std::uintptr_t kTakeFromScript = 0x41C4FC, kTakeFromFlag = 0x39B368;
// (dest; null: the save list's buffer): the live save copied, then its checksum made. Only the save screen calls it, on a save.
constexpr std::uintptr_t kBuildSave = 0x2ED110;
constexpr std::uint8_t kBuildSaveBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C,
                                            0x24, 0x18, 0x48, 0x89, 0x74, 0x24, 0x20, 0x57};
constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow, kInField = ::kh2coop::offsets::kInField, kListHead = ::kh2coop::offsets::kListHead;
constexpr std::uintptr_t kOpenMenu = 0x7435D0;       // u8: 0xFF = no menu
constexpr std::uintptr_t kFrozenGroups = 0x2A171E8;  // u32: 0 = no entity group frozen
constexpr std::uintptr_t kSceneState = 0xB65210;     // u32: 3 = a story cutscene is playing
constexpr int kMaxCount = 99;
constexpr unsigned kMaxPlayers = 8;
constexpr unsigned kMaxEntries = 40;  // more cells than this in one frame: a load, not a player's change
constexpr int kPendingMax = 48;
constexpr std::uint64_t kSnapshotEvery = 60, kKickGap = 6, kResendEvery = 6;

#pragma pack(push, 1)
struct Snapshot {
    std::uint32_t magic;
    std::uint16_t version;
    std::uint8_t kind;  // 1
    std::uint8_t pad;
    std::uint32_t build, epoch, rev;
    std::uint32_t ack[kMaxPlayers];  // per player id: the last of its transactions the host applied
    std::uint8_t counts[kCells];
    std::uint8_t flags[kFlagBytes];  // the host's key items
    std::uint8_t jigsaw[kJigsawBytes];  // the host's puzzle pieces (version 3)
    std::uint32_t playthrough;          // the host's playthrough id (version 3, round 3): epoch and id arrive together
};
struct Entry {
    std::uint16_t cell;
    std::int16_t delta;
};
struct Txn {
    std::uint32_t magic;
    std::uint16_t version;
    std::uint8_t kind;  // 2
    std::uint8_t from;  // the sender's player id
    std::uint32_t build, epoch, seq;
    std::uint8_t n;
    std::uint8_t orphan;  // host only: queued from a player who has left since
    std::uint16_t stamp;  // the friend's join or load the change was made in (stock_swap_rules.hpp)
    Entry e[kMaxEntries];
};
struct Report {
    std::uint8_t player, slot;  // slot kNoSlot: no slot to put back, only the player to tell
    std::uint16_t cell, back;
    std::uint32_t seq;
};
constexpr unsigned kMaxReports = 16;
constexpr std::uint8_t kNoSlot = 0xFF;
struct Refusals {
    std::uint32_t magic;
    std::uint16_t version;
    std::uint8_t kind;  // 3
    std::uint8_t n;
    std::uint32_t build, epoch;
    Report r[kMaxReports];
};
#pragma pack(pop)
static_assert(sizeof(Snapshot) == kStockSnapshotBytesV3, "the snapshot is 404 bytes + the puzzle block + the playthrough id");
constexpr std::uint8_t kKindSnapshot = 1, kKindTxn = 2, kKindRefusals = 3;

using PFN_ItemGet = int(__fastcall*)(int, int, unsigned char);
using PFN_ItemRecord = std::uintptr_t(__fastcall*)(std::uint32_t);

bool g_on = false, g_host = false;
std::uint64_t g_frame = 0;
PFN_ItemGet g_ownRealItemGet = nullptr;  // our own hook (chest sync off)
void(__fastcall* g_realBuildSave)(void*) = nullptr;

// Host
std::uint32_t g_epoch = 0, g_rev = 0;
std::uint32_t g_ack[kMaxPlayers] = {};
Txn g_toApply[64]{};
int g_toApplyCount = 0;
std::uint8_t g_lastSent[kCells] = {};
std::uint8_t g_hostPrev[kCells] = {};  // the host's table at the end of its last frame (our own applies included)
bool g_hostHavePrev = false;
std::uint8_t g_hostPrevJig[kJigsawBytes] = {};  // the host's pieces and key items at the end of its last frame (round 3: a loss = a reload)
std::uint8_t g_hostPrevFlags[kFlagBytes] = {};
std::uint64_t g_lastSendFrame = 0;
bool g_kick = false;
bool g_hostHadSave = false;
stock_swap::Held g_held[kMaxPlayers][stock_swap::kSlots];
std::uint16_t g_heldStamp[kMaxPlayers] = {};
bool g_left[kMaxPlayers] = {};  // gone with old items maybe still owed: returned at the next calm moment
constexpr std::uint32_t kGoneMs = 10000;  // the two-player link: a friend this quiet has left
Report g_reports[kMaxReports] = {};  // the last refusals, sent with every snapshot of this epoch
unsigned g_reportCount = 0, g_reportAt = 0;

// Friend
bool g_havePrev = false;   // lastKnown is valid (a save is loaded and we took its counts)
bool g_synced = false;     // a snapshot of the host's current epoch was adopted
std::uint32_t g_epochSeen = 0, g_revSeen = 0;
std::uint32_t g_epochBefore = 0;  // the host's epoch before its last start-over: a late snapshot of it is ignored
std::uint8_t g_base[kCells] = {};
std::uint8_t g_lastKnown[kCells] = {};
std::int16_t g_glob[kCells] = {};  // this frame's gives and takes that aren't ours (every game makes them)
std::uint8_t g_loan[kCells] = {};
Txn g_pending[kPendingMax]{};
int g_pendingCount = 0;
std::uint32_t g_seq = 0;
std::uint16_t g_stamp = 0;  // this join or load
std::uint64_t g_lastResend = 0;
std::uint16_t g_slots[stock_swap::kSlots] = {};  // our slots as of lastKnown
constexpr unsigned kTrades = 32;
stock_swap::Trade g_trades[kTrades];
unsigned g_tradeAt = 0;
std::uint32_t g_toldSeq = 0;  // the last of our changes we showed the player a refusal for
game_over::StockHold g_afterGameOver;
game_over::LostScreen g_lostScreen;
bool g_joining = false;   // own_gear's join put-back: item gets hand back the host's copies
int g_forceGlobal = 0;    // debug: the next item get counts as one every game makes
std::uint32_t g_sent = 0, g_applied = 0, g_clamped = 0, g_globals = 0, g_loansAbsorbed = 0, g_written = 0;

template <typename T>
T Read(std::uintptr_t rva) {
    return *reinterpret_cast<const volatile T*>(GameBase() + rva);
}
std::uint8_t* Table() { return reinterpret_cast<std::uint8_t*>(GameBase() + kSave + kCounts); }
std::uint8_t* Flags() { return reinterpret_cast<std::uint8_t*>(GameBase() + kSave + kFlags); }
std::uint8_t* Jigsaw() { return reinterpret_cast<std::uint8_t*>(GameBase() + kSave + kJigsawSaveOffset); }

bool SaveLoaded() { return Read<std::uint32_t>(kSave) == kSaveMagic && Read<std::uint8_t>(kNow) < 19; }
bool Calm() {
    return SaveLoaded() && Read<std::uint8_t>(kInField) != 0 && Read<std::uintptr_t>(kListHead) != 0 &&
           Read<std::uint8_t>(kOpenMenu) == 0xFF && Read<std::uint32_t>(kFrozenGroups) == 0 &&
           Read<std::uint32_t>(kSceneState) != 3;
}

// Log only (KH2COOP_STOCK_DEFER_LOG=0 turns it off): how long the party's stock waited here for a calm moment, and why.
// A wait can last seconds (a pause-type screen open) and looks like a lost update without the line.
struct DeferWatch {
    ULONGLONG since = 0;
    std::uint8_t menu = 0xFF;
    bool frozen = false, scene = false;
    unsigned logged = 0;
    unsigned reported = 0;     // "still waiting" lines printed for this wait
    std::uint32_t mask = 0;    // the Calm() terms that were false at the last look
};
DeferWatch g_defer;
DeferWatch g_hostDefer;  // the host's own wait to apply the friends' queued changes
bool DeferLogOn() {
    static const bool on = SettingInt("KH2COOP_STOCK_DEFER_LOG", 1) != 0;
    return on;
}
// The Calm() terms that are false right now (all six, see stock_defer_rules.hpp).
std::uint32_t CalmMask() {
    return kh2coop::stock_defer::WaitMask(SaveLoaded(), Read<std::uint8_t>(kInField) != 0, Read<std::uintptr_t>(kListHead) != 0,
                                          Read<std::uint8_t>(kOpenMenu), Read<std::uint32_t>(kFrozenGroups),
                                          Read<std::uint32_t>(kSceneState));
}
// A wait that has not ended: 10 s, 60 s, then every 5 min one line naming every false Calm() term. A screen (the post-boss
// reward) can hold Calm() false for many minutes, and the other line prints only when a wait ends.
void DeferStill(DeferWatch& w, const char* who, unsigned count) {
    const ULONGLONG age = GetTickCount64() - w.since;
    if (!kh2coop::stock_defer::Due(age, w.reported)) return;
    w.reported = kh2coop::stock_defer::Stage(age);
    char why[96];
    kh2coop::stock_defer::Describe(w.mask, why, sizeof why);
    LogLine("stock sync: %s still waiting for a calm moment after %llu s (not calm: %s; mask 0x%02X, menu byte 0x%02X, frozen groups %u, "
            "scene state %u; %u change(s) waiting)",
            who, static_cast<unsigned long long>(age / 1000), why, w.mask, Read<std::uint8_t>(kOpenMenu),
            Read<std::uint32_t>(kFrozenGroups), Read<std::uint32_t>(kSceneState), count);
}
void DeferWaiting(bool wanted) {  // our table differs from the party's target but Calm() is false
    if (!DeferLogOn()) return;
    if (!wanted) {
        g_defer.since = 0;
        g_defer.reported = 0;
        return;
    }
    if (g_defer.since == 0) g_defer.since = GetTickCount64();
    g_defer.mask = CalmMask();
    g_defer.menu = Read<std::uint8_t>(kOpenMenu);  // the latest reason wins
    g_defer.frozen = Read<std::uint32_t>(kFrozenGroups) != 0;
    g_defer.scene = Read<std::uint32_t>(kSceneState) == 3;
    DeferStill(g_defer, "the friend's table", 1);
}
void DeferDone() {  // Calm() is true again: say how long the write waited when it was long
    if (g_defer.since == 0) return;
    const ULONGLONG waited = GetTickCount64() - g_defer.since;
    if (waited >= 1000 && g_defer.logged++ < 20)
        LogLine("stock sync: the party's stock waited %llu ms for a calm moment (menu byte 0x%02X, frozen group %d, cutscene %d)",
                static_cast<unsigned long long>(waited), g_defer.menu, g_defer.frozen ? 1 : 0, g_defer.scene ? 1 : 0);
    g_defer.since = 0;
    g_defer.reported = 0;
}
// The host side: friends' changes sit in g_toApply until Calm(). Called every frame from HostApplyQueued.
void HostDeferWatch(bool queued, bool calm) {
    if (!DeferLogOn()) return;
    if (!queued || calm) {
        if (queued && g_hostDefer.reported != 0)  // calm again with the queue still full: it is applied right after this
            LogLine("stock sync: the host's queue is applied now, after %llu s of waiting",
                    static_cast<unsigned long long>((GetTickCount64() - g_hostDefer.since) / 1000));
        g_hostDefer.since = 0;
        g_hostDefer.reported = 0;
        return;
    }
    if (g_hostDefer.since == 0) g_hostDefer.since = GetTickCount64();
    g_hostDefer.mask = CalmMask();
    DeferStill(g_hostDefer, "the host's queue of friend changes", static_cast<unsigned>(g_toApplyCount));
}

// Key items.
std::uint8_t g_lastSentFlags[kFlagBytes] = {};  // host: the key items in its last snapshot
std::uint8_t g_hostFlags[kFlagBytes] = {};      // friend: the host's key items, from its last snapshot
bool g_haveHostFlags = false;
KeyItemFriend g_keys;                           // friend: the key items our own game set and what the host's last block holds
static_assert(kKeyItemBytes == kFlagBytes, "jigsaw_merge.hpp's key item block is the stock's");
unsigned g_flagBitsAdded = 0, g_flagBitsSent = 0, g_flagBitsApplied = 0;

// Puzzle pieces.
std::uint8_t g_lastSentJigsaw[kJigsawBytes] = {};  // host: the pieces in its last snapshot
JigsawFriend g_jig;                                // friend: what we knew last frame and the host's last block
unsigned g_jigSent = 0, g_jigApplied = 0, g_jigAdded = 0;

const char* PuzzleName(unsigned puzzle) {
    static const char* const names[] = {"Awakening", "Heart", "Duality", "Frontier", "Daylight", "Sunset"};
    return puzzle < 6 ? names[puzzle] : "?";
}

const char* FormName(unsigned bit) {
    for (const FormBit& f : kFormBits)
        if (f.bit == bit) return f.name;
    return nullptr;
}

// The command menu's Magic and Drive rows, built again when the spells or forms we own change.
bool g_menuCode = false;  // the three functions are this build's
std::uint32_t g_menuOwned = 0;
bool g_menuOwnedValid = false, g_menuRebuildWanted = false;
unsigned g_menuRebuilds = 0;
unsigned g_menuFaults = 0;  // calls of the game's menu code that faulted (each logged and counted)

// Bits 0-5 the spells owned, 8-13 the forms, 16-27 each spell's level (two bits): a menu built for Fire keeps Fire when
// the party gets Fira, so a new level is a change too.
constexpr unsigned kSpellLevelShift = 16;
std::uint32_t OwnedSpellsAndForms() {
    std::uint32_t mask = 0;
    const std::uint8_t* t = Table();
    for (unsigned i = 0; i < sizeof(kSpellCells) / sizeof(kSpellCells[0]); ++i) {
        const std::uint32_t level = t[kSpellCells[i]] < 3 ? t[kSpellCells[i]] : 3u;
        if (level) mask |= 1u << i | level << (kSpellLevelShift + 2 * i);
    }
    const std::uint8_t* f = Flags();
    for (unsigned i = 0; i < sizeof(kFormBits) / sizeof(kFormBits[0]); ++i)
        if (f[kFormBits[i].bit >> 3] >> (kFormBits[i].bit & 7) & 1) mask |= 0x100u << i;
    return mask;
}

// False when one of the game's two calls faulted. Each fault is logged and counted; the second call is not made after
// the first one faulted.
bool RebuildCommandMenu(std::uint32_t owned) {
    const std::uintptr_t b = GameBase();
    __try {
        reinterpret_cast<void(__fastcall*)()>(b + kMagicSlots)();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ++g_menuFaults;
        LogLine("stock sync: the game's Magic slot refill (exe+0x%llX) faulted while building the command menu again "
            "(fault %u)", static_cast<unsigned long long>(kMagicSlots), g_menuFaults);
        return false;
    }
    __try {
        reinterpret_cast<void(__fastcall*)(std::uintptr_t)>(b + kMenuMagicList)(b + kFieldMenu);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ++g_menuFaults;
        LogLine("stock sync: the game's Magic list build (exe+0x%llX) faulted while building the command menu again "
            "(fault %u)", static_cast<unsigned long long>(kMenuMagicList), g_menuFaults);
        return false;
    }
    // The Drive row's latch, only with a form owned: the menu's build (exe+0x3F29E0) looks at the forms again only when
    // the area allows Drive, and otherwise leaves the latch clear, which shows an empty Drive row.
    const std::uint32_t forms = owned >> 8 & 0xFF;
    if (forms) *reinterpret_cast<volatile std::uint32_t*>(b + kFieldMenu + kMenuLatch) &= ~kNoDriveBit;
    if (g_menuRebuilds++ < 30)
        LogLine("stock sync: the command menu's Magic and Drive built again (spells owned %02X, levels %03X, forms owned %02X)",
            owned & 0xFF, owned >> kSpellLevelShift, forms);
    return true;
}

// Every role, each frame: when what we own changed, the menu is built again at the next calm moment. A load sets a new
// baseline (its room load builds the menu).
void MenuFrame() {
    if (!g_menuCode) return;
    if (!SaveLoaded()) {
        g_menuOwnedValid = g_menuRebuildWanted = false;
        return;
    }
    const std::uint32_t owned = OwnedSpellsAndForms();
    if (!g_menuOwnedValid) {
        g_menuOwned = owned;
        g_menuOwnedValid = true;
        return;
    }
    if (owned != g_menuOwned) {
        g_menuOwned = owned;
        g_menuRebuildWanted = true;
    }
    if (g_menuRebuildWanted && Calm() && Read<std::uintptr_t>(kMagicRows) != 0) {
        g_menuRebuildWanted = false;
        if (!RebuildCommandMenu(owned)) {
            g_menuCode = false;  // as after a fault in the frame step: the menu stays as the game builds it
            LogLine("stock sync: the command menu's rebuild faulted (%u so far): left to the game from now on", g_menuFaults);
        }
    }
}

std::uint8_t OurId() {
    if (NetLinkPlayerCount() >= 3) return static_cast<std::uint8_t>(NetLinkPlayerId());
    return g_host ? 0 : 1;
}
std::uint8_t SenderId() {
    if (NetLinkPlayerCount() >= 3) return static_cast<std::uint8_t>(NetLinkReceivePlayerId());
    return 1;
}

// The stock cell of an item; -1 for an ability (never counted), a flag item or no record.
int ItemCell(std::uint16_t item) {
    __try {
        const std::uintptr_t rec = reinterpret_cast<PFN_ItemRecord>(GameBase() + kItemRecord)(item);
        if (!rec) return -1;
        const std::uint8_t type = *reinterpret_cast<const std::uint8_t*>(rec + 2);
        const std::uint8_t flags = *reinterpret_cast<const std::uint8_t*>(rec + 3);
        const std::uint16_t cell = *reinterpret_cast<const std::uint16_t*>(rec + 0x12);
        if (type == 0x13 || (flags & 1) || cell >= kCells) return -1;
        return cell;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

int Clamp(int v, int old) {
    const int hi = old > kMaxCount ? old : kMaxCount;
    return v < 0 ? 0 : v > hi ? hi : v;
}

std::uint32_t NewEpoch() {
    std::uint32_t e = (GetTickCount() * 2654435761u) ^ static_cast<std::uint32_t>(g_frame);
    return e ? e : 1;
}

// With a beta in the party a full-only cell is nobody's to share: every game keeps its own count. The host decides
// (CellShared); a friend goes by the host's last snapshot (FriendShares) and by having put Endless Void away itself.
bool CellShared(bool partyBeta, unsigned cell) { return session_cap::StockCellShared(EditionIsBeta(), partyBeta, cell); }

// ------------------------------------------------------------------------------------------------ host

void HostNewEpoch(const char* why) {
    g_epoch = NewEpoch();
    g_rev = 0;
    std::memset(g_ack, 0, sizeof(g_ack));
    g_toApplyCount = 0;
    for (auto& player : g_held)
        for (auto& h : player) h = {};
    std::memset(g_left, 0, sizeof(g_left));
    g_reportCount = g_reportAt = 0;
    g_kick = true;
    LogLine("stock sync: the party's stock starts over (%s): epoch %08X", why, g_epoch);
}

void HostSendSnapshot() {
    Snapshot s{};
    s.magic = kMagic;
    s.version = kVersion;
    s.kind = kKindSnapshot;
    s.build = NetLinkBuild();
    s.epoch = g_epoch;
    s.rev = ++g_rev;
    std::memcpy(s.ack, g_ack, sizeof(s.ack));
    std::memcpy(s.counts, Table(), kCells);
    std::memcpy(g_lastSent, s.counts, kCells);
    const bool partyBeta = NetLinkPartyHasBeta() || EndlessVoidAway();
    for (unsigned c : session_cap::kFullOnlyStockCells)
        s.counts[c] = session_cap::StockWireCount(CellShared(partyBeta, c), s.counts[c]);
    std::memcpy(s.flags, Flags(), kFlagBytes);
    std::memcpy(g_lastSentFlags, s.flags, kFlagBytes);
    std::memcpy(s.jigsaw, Jigsaw(), kJigsawBytes);
    std::memcpy(g_lastSentJigsaw, s.jigsaw, kJigsawBytes);
    s.playthrough = OwnCharacterHostPlaythrough();
    if (g_reportCount) {  // ahead of the snapshot that acks the change
        Refusals r{kMagic, kVersion, kKindRefusals, static_cast<std::uint8_t>(g_reportCount), s.build, g_epoch, {}};
        for (unsigned i = 0; i < g_reportCount; ++i)  // oldest first
            r.r[i] = g_reports[(g_reportAt + kMaxReports - g_reportCount + i) % kMaxReports];
        NetLinkSendRaw(&r, static_cast<int>(offsetof(Refusals, r) + sizeof(Report) * g_reportCount));
    }
    NetLinkSendRaw(&s, static_cast<int>(sizeof(s)));
    g_lastSendFrame = g_frame;
    g_kick = false;
}

void HostReport(unsigned player, unsigned slot, unsigned cell, unsigned back, std::uint32_t seq) {
    g_reports[g_reportAt] = {static_cast<std::uint8_t>(player), static_cast<std::uint8_t>(slot),
                             static_cast<std::uint16_t>(cell), static_cast<std::uint16_t>(back), seq};
    g_reportAt = (g_reportAt + 1) % kMaxReports;
    if (g_reportCount < kMaxReports) ++g_reportCount;
    static unsigned logged = 0;
    if (logged++ < 40)
        LogLine("stock sync: P%u was too late for the last of cell %u (slot %d, change %u): the first one keeps it", player + 1u,
            cell, slot == kNoSlot ? -1 : static_cast<int>(slot), seq);
}

// A friend with an older version sends another save's stock as uses.
bool TakesASpell(const Txn& x) {
    for (unsigned k = 0; k < x.n && k < kMaxEntries; ++k)
        if (stock_defer::IsSpellCell(x.e[k].cell) && x.e[k].delta < 0) return true;
    return false;
}

void HostApplyQueued(bool saving = false) {
    const bool calmNow = g_toApplyCount != 0 && (saving || Calm());
    HostDeferWatch(g_toApplyCount != 0, calmNow);
    if (!g_toApplyCount || !calmNow) return;
    std::uint8_t* t = Table();
    int kept = 0;
    bool chestWaits[kMaxPlayers] = {};
    for (int i = 0; i < g_toApplyCount; ++i) {
        Txn& x = g_toApply[i];
        if (x.from >= kMaxPlayers) continue;
        // Our own game gives a friend's chest item at the next calm moment, not at a save: what he did with it waits for
        // that, or it would be refused as an item the party doesn't have.
        if (saving && x.n && (x.e[0].cell & 0xF000) == stock_defer::kShownEntry) chestWaits[x.from] = true;
        if (chestWaits[x.from]) {
            g_toApply[kept++] = x;
            continue;
        }
        if (x.seq != g_ack[x.from] + 1) continue;  // out of order: its sender resends
        if (TakesASpell(x)) {
            g_ack[x.from] = x.seq;
            LogLine("stock sync: P%u's change %u would take a spell from the party (another save's stock): left out", x.from + 1u,
                x.seq);
            continue;
        }
        stock_swap::Refused refused[stock_swap::kSlots];
        unsigned n = x.n < kMaxEntries ? x.n : kMaxEntries;
        for (unsigned k = 0; k < n; ++k) {  // a cell the party doesn't share is no trade to settle
            Entry& e = x.e[k];
            if (!stock_swap::IsSwap(e.cell)) continue;
            const auto shared = [&](unsigned c) {
                return c < kCells && CellShared(NetLinkPeerIsBeta(x.from), c) ? c : stock_swap::kNoCell;
            };
            e = {stock_swap::Cell(shared(stock_swap::NewCell(e.cell))),
                 stock_swap::Delta(stock_swap::SlotOf(e.delta), shared(stock_swap::OldCell(e.delta)))};
        }
        if (!x.orphan) stock_swap::NewStamp(t, g_held[x.from], g_heldStamp[x.from], x.stamp);
        const unsigned late = stock_swap::Settle(t, x.e, n, kMaxEntries, g_held[x.from], refused, x.orphan != 0);
        x.n = static_cast<std::uint8_t>(n);
        for (unsigned k = 0; k < late; ++k)
            HostReport(x.from, refused[k].slot, refused[k].cell, refused[k].back, x.seq);
        for (unsigned k = 0; k < x.n && k < kMaxEntries; ++k) {
            const Entry& e = x.e[k];
            if (IsJigsawEntry(e.cell)) {
                // A puzzle piece the friend's own game gave it: the party's (add-only).
                const unsigned bit = JigsawEntryBit(e.cell);
                if (JigsawSetBit(Jigsaw(), bit) && g_jigApplied++ < 40)
                    LogLine("jigsaw sync: P%u's puzzle piece (%s %u) is the party's now", x.from + 1u, PuzzleName(bit >> 6),
                        bit & 63u);
                continue;
            }
            if (e.cell & kFlagEntry) {
                // A key item the friend's own game gave it: the party's (add-only).
                const unsigned bit = e.cell & ~kFlagEntry;
                if (bit < kFlagBytes * 8 && !(Flags()[bit >> 3] >> (bit & 7) & 1)) {
                    Flags()[bit >> 3] = static_cast<std::uint8_t>(Flags()[bit >> 3] | (1u << (bit & 7)));
                    if (g_flagBitsApplied++ < 40) {
                        const char* name = FormName(bit);
                        LogLine("stock sync: P%u's key item (bit %u%s%s) is the party's now", x.from + 1u, bit,
                            name ? ", " : "", name ? name : "");
                    }
                }
                continue;
            }
            if (e.cell >= kCells) continue;
            // Not "the party has a beta": a full friend's change queued before the beta joined is still its own.
            if (!CellShared(NetLinkPeerIsBeta(x.from), e.cell)) continue;
            const int old = t[e.cell], want = old + e.delta, got = Clamp(want, old);
            if (got != want && g_clamped++ < 20)
                LogLine("stock sync: P%u's change to cell %u (%+d) clamped: %d -> %d (wanted %d)", x.from + 1u, e.cell,
                    e.delta, old, got, want);
            t[e.cell] = static_cast<std::uint8_t>(got);
            if (want < 0 && !x.orphan) HostReport(x.from, kNoSlot, e.cell, stock_swap::kNoCell, x.seq);
        }
        g_ack[x.from] = x.seq;
        if (g_applied++ < 40)
            LogLine("stock sync: P%u's change %u applied to the party's stock (%u cells)", x.from + 1u, x.seq, x.n);
    }
    g_toApplyCount = kept;
    g_kick = true;
}

// A friend who left has nobody to refuse: its queued changes are marked, and what it is still owed goes to the bag.
void HostNoteLeavers() {
    for (unsigned p = 1; p < kMaxPlayers; ++p) {
        const bool present = NetLinkPartyOnline() ? (NetLinkPartyMask() >> p & 1u) != 0
                                                  : p != 1 || NetLinkPeerAgeMs() < kGoneMs;
        if (present) continue;
        g_left[p] = true;
        for (int i = 0; i < g_toApplyCount; ++i)
            if (g_toApply[i].from == p) g_toApply[i].orphan = 1;
    }
}

void HostReturnOwed(bool saving = false) {
    if (!saving && !Calm()) return;  // calm: the queue, the leaver's changes included, was applied just before
    for (unsigned p = 1; p < kMaxPlayers; ++p) {
        if (!g_left[p]) continue;
        if (const unsigned back = stock_swap::Return(Table(), g_held[p]))
            LogLine("stock sync: P%u left without its old item(s) back: %u go to the party's stock", p + 1u, back);
        g_left[p] = false;
    }
}

// Our frames' view of the save's play time. True: it jumped since the last one, so what changed with it came with another save.
bool PlayTimeJumped() {
    static std::uint32_t last = 0;
    const std::uint32_t now = *reinterpret_cast<const std::uint32_t*>(GameBase() + kSave + kPlayTime), before = last;
    last = now;
    return stock_defer::AnotherSavesTime(before, now);
}

void HostFrame() {
    const bool loaded = SaveLoaded();
    if (loaded && !g_hostHadSave) HostNewEpoch("a save loaded");
    g_hostHadSave = loaded;
    const bool jumped = loaded && PlayTimeJumped();
    if (!loaded) {
        g_hostHavePrev = false;
        return;
    }
    if (!g_epoch) HostNewEpoch("start");
    // A load while one was loaded (a Game Over reload) moves many cells in one frame: a new epoch, friends start over.
    // Only what the game changed since our last frame counts (the friends' changes we apply are ours).
    unsigned moved = 0;
    const std::uint8_t* t = Table();
    if (g_hostHavePrev)
        for (unsigned c = 0; c < kCells; ++c) moved += t[c] != g_hostPrev[c];
    if (moved > kMaxEntries && g_rev > 0) HostNewEpoch("many counts changed at once (a load)");
    else if (moved && g_rev > 0 && (jumped || stock_defer::AnotherSave(g_hostPrev, t, kCells))) HostNewEpoch("another save's stock (a load)");
    else if (g_hostHavePrev && g_rev > 0) {
        // A reload that moves few counts does not start a new epoch above, but friends re-offer their own bits once per epoch
        // only (round 3). Puzzle pieces are add-only (the game never clears one outside a load): any piece lost since our last
        // frame is a reload. A key item flag the game itself may clear: it counts only together with a moved count.
        unsigned lostPieces = 0, lostKeys = 0;
        for (unsigned i = 0; i < kJigsawBytes; ++i) lostPieces += (g_hostPrevJig[i] & ~Jigsaw()[i] & 0xFFu) != 0;
        for (unsigned i = 0; i < kFlagBytes; ++i) lostKeys += (g_hostPrevFlags[i] & ~Flags()[i] & 0xFFu) != 0;
        if (lostPieces || (lostKeys && moved)) HostNewEpoch(lostPieces ? "puzzle pieces lost (a reload)" : "key items lost with the counts (a reload)");
    }
    HostNoteLeavers();
    HostApplyQueued();
    HostReturnOwed();
    if (moved || std::memcmp(t, g_lastSent, kCells) != 0 || std::memcmp(Flags(), g_lastSentFlags, kFlagBytes) != 0 ||
        std::memcmp(Jigsaw(), g_lastSentJigsaw, kJigsawBytes) != 0)
        g_kick = true;
    std::memcpy(g_hostPrev, t, kCells);
    std::memcpy(g_hostPrevJig, Jigsaw(), kJigsawBytes);
    std::memcpy(g_hostPrevFlags, Flags(), kFlagBytes);
    g_hostHavePrev = true;
    if ((g_kick && g_frame - g_lastSendFrame >= kKickGap) || g_frame - g_lastSendFrame >= kSnapshotEvery) HostSendSnapshot();
}

// The save screen is no calm moment, but it shows no counts, and each friend notes its munny and gear with this save
// (own_gear.cpp OwnGearHostSaved): a purchase still in the queue would be paid there and missing here.
void HostBeforeSave() {
    if (!g_host || !SaveLoaded() || g_afterGameOver.armed) return;  // after a Game Over the queue is the lost try's
    HostApplyQueued(true);
    HostReturnOwed(true);
    std::memcpy(g_hostPrev, Table(), kCells);  // our own changes: not a load
}

void __fastcall HookBuildSave(void* dest) {
    __try {
        HostBeforeSave();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("stock sync: exception adding the friends' changes to the save");
    }
    g_realBuildSave(dest);
}

void HostOnTxn(const Txn& x) {
    const std::uint8_t from = SenderId();
    if (NetLinkPlayerCount() >= 3 && from != x.from) return;
    if (x.from == 0 || x.from >= kMaxPlayers) return;
    if (x.epoch != g_epoch) {
        static unsigned logged = 0;
        if (logged++ < 10) LogLine("stock sync: P%u's change %u is for another epoch: left out", x.from + 1u, x.seq);
        return;
    }
    if (x.seq <= g_ack[x.from]) {
        g_kick = true;  // applied already: the next snapshot acks it again
        return;
    }
    for (int i = 0; i < g_toApplyCount; ++i)
        if (g_toApply[i].from == x.from && g_toApply[i].seq == x.seq) return;
    if (x.seq != g_ack[x.from] + 1 + [&] {
            int queued = 0;
            for (int i = 0; i < g_toApplyCount; ++i) queued += g_toApply[i].from == x.from;
            return queued;
        }())
        return;  // a gap: the sender resends in order
    if (g_toApplyCount >= static_cast<int>(sizeof(g_toApply) / sizeof(g_toApply[0]))) return;
    g_toApply[g_toApplyCount] = x;
    g_toApply[g_toApplyCount++].orphan = 0;
}

// ------------------------------------------------------------------------------------------------ friend

// The table as known from now on. An unshared cell keeps its old value, so what we gain meanwhile is still a change of ours
// when the cell is shared again.
bool FriendShares(unsigned c) {
    return session_cap::StockFriendShares(EditionIsBeta(), c, g_base[c], EndlessVoidAway());
}

void FriendRemember(const std::uint8_t* t) {
    // A cell we emptied ourselves is remembered too, or it would go to the host as a use once it is shared again.
    for (unsigned c = 0; c < kCells; ++c)
        if (FriendShares(c) || (EndlessVoidAway() && session_cap::IsFullOnlyStockCell(c))) g_lastKnown[c] = t[c];
}

// keepPieces: the host's epoch changed (our queue is gone, our own game is the same): the puzzle pieces our game set
// stay ours to deliver (a piece collected once is never lost to a host reload of the same playthrough). Key items don't: the
// host may be back in a save whose story has not given them (a Drive Form), and that story gives them again. A host playthrough
// that CHANGED (a new game, another save lineage) is told apart by FriendCheckPlaythrough below, which drops them. Any other
// start-over (our own load, a join) forgets them.
void FriendRebase(const char* why, bool keepPieces = false) {
    std::memcpy(g_lastKnown, Table(), kCells);
    g_haveHostFlags = false;
    if (keepPieces) {
        g_jig.HostRestarted();  // not Rebase(own): a bit set since our last poll must still count as ours
        g_keys.Forget(Flags());
    } else {
        g_jig.Forget(Jigsaw());
        g_keys.Forget(Flags());
    }
    std::memset(g_glob, 0, sizeof(g_glob));
    g_pendingCount = 0;
    g_seq = 0;  // renumbered from the host's ack at the next snapshot
    g_stamp = static_cast<std::uint16_t>(NewEpoch());
    OwnGearSlots(g_slots);
    for (auto& trade : g_trades) trade = {};
    g_toldSeq = 0;
    g_synced = false;
    g_havePrev = true;
    LogLine("stock sync: our stock starts over (%s): waiting for the host's", why);
}

// The host's playthrough changed (own_character.cpp's id: a party new game, another save slot's lineage): what our game gave
// the old playthrough is not pushed into the new one. Same id (a reload of the same save): everything stays ours to deliver.
void FriendCheckPlaythrough(std::uint32_t id) {
    const bool pieces = g_jig.SetPlaythrough(id, Jigsaw());
    const bool keys = g_keys.SetPlaythrough(id, Flags());
    if (pieces || keys)
        LogLine("stock sync: the host's playthrough is %08X now: the puzzle pieces and key items our game gave the old one stay "
                "with it", id);
}

void FriendTarget(std::uint8_t* target) {
    for (unsigned c = 0; c < kCells; ++c) {
        if (!FriendShares(c)) {
            target[c] = EditionIsBeta() ? 0 : Table()[c];
            continue;
        }
        int v = g_base[c];
        for (int i = 0; i < g_pendingCount; ++i)
            for (unsigned k = 0; k < g_pending[i].n; ++k)
                if (stock_defer::EntryOnCell(g_pending[i].e[k].cell, c)) v += g_pending[i].e[k].delta;
        target[c] = static_cast<std::uint8_t>(Clamp(v, g_base[c]));
    }
}

// The slots this change filled or emptied, noted beside its counts (stock_swap_rules.hpp): only what moved in the stock.
void FriendNoteTrades(Txn& x, unsigned& n, const std::uint16_t (&now)[stock_swap::kSlots], const std::uint8_t (&back)[kCells]) {
    const unsigned cells = n;
    const auto moved = [&](int cell, int sign) {
        for (unsigned k = 0; k < cells; ++k)
            if (cell >= 0 && x.e[k].cell == cell) return x.e[k].delta * sign > 0;
        return false;
    };
    for (unsigned s = 0; s < stock_swap::kSlots && n < kMaxEntries; ++s) {
        if (now[s] == g_slots[s]) continue;
        const int took = now[s] ? ItemCell(now[s]) : -1, gave = g_slots[s] ? ItemCell(g_slots[s]) : -1;
        const bool loan = gave >= 0 && back[gave] != 0;
        const bool tookStock = moved(took, -1), gaveStock = moved(gave, 1);
        if (!tookStock && !gaveStock) continue;
        x.e[n++] = {stock_swap::Cell(tookStock ? took : stock_swap::kNoCell),
                    stock_swap::Delta(s, gaveStock ? gave : stock_swap::kNoCell)};
        stock_swap::Keep(g_trades, kTrades, g_tradeAt,
                         {g_seq + 1, static_cast<std::uint8_t>(s), g_slots[s], now[s], loan, false});
    }
}

void Enqueue(Txn& x, unsigned n);

// A refused trade: what was in the slot comes back (the counts are the host's already), and the host is told.
void FriendPutBack() {
    for (auto& trade : g_trades) {
        if (!trade.seq || !trade.refused) continue;
        if (g_pendingCount >= kPendingMax) return;  // the word to the host needs a place
        std::uint16_t now[stock_swap::kSlots];
        OwnGearSlots(now);
        const stock_swap::Back back = stock_swap::PutBack(g_trades, kTrades, trade, now[trade.slot]);
        if (back != stock_swap::Back::Leave) {
            Txn x{};
            unsigned n = 0;
            x.e[n++] = {stock_swap::Cell(stock_swap::kNoCell), stock_swap::Delta(trade.slot, stock_swap::kNoCell)};
            if (back == stock_swap::Back::Slot) {
                OwnGearSetSlot(trade.slot, trade.before);
                g_slots[trade.slot] = trade.before;
                if (trade.loan) StockSyncLoan(trade.before);
                LogLine("stock sync: too late for item %u: slot %u has item %u again", trade.after, trade.slot, trade.before);
            } else if (const int cell = ItemCell(trade.before); cell >= 0) {
                x.e[n++] = {static_cast<std::uint16_t>(cell), 1};
                LogLine("stock sync: too late for item %u: slot %u moved on, item %u goes back to the stock", trade.after,
                        trade.slot, trade.before);
            }
            Enqueue(x, n);
        }
        trade = {};
    }
}

void FriendOnRefusals(const Refusals& r) {
    if (!g_havePrev || !g_synced || r.epoch != g_epochSeen) return;
    const std::uint8_t me = OurId();
    for (unsigned i = 0; i < r.n; ++i) {
        const Report& x = r.r[i];
        if (x.player != me) continue;
        if (x.slot != kNoSlot) stock_swap::Refuse(g_trades, kTrades, x.seq, x.slot);
        if (x.seq > g_toldSeq) {
            g_toldSeq = x.seq;
            InfoPanelNotice(L"Someone else took the last one first.", 5000);
            LogLine("stock sync: our change %u was too late for the last of cell %u", x.seq, x.cell);
        }
    }
}

// Our change, numbered on, into the queue the host acks.
void Enqueue(Txn& x, unsigned n) {
    x.magic = kMagic;
    x.version = kVersion;
    x.kind = kKindTxn;
    x.from = OurId();
    x.build = NetLinkBuild();
    x.epoch = g_epochSeen;
    x.seq = ++g_seq;
    x.stamp = g_stamp;
    x.n = static_cast<std::uint8_t>(n);
    g_pending[g_pendingCount++] = x;
}

void FriendSendPending(bool all) {
    if (!g_synced) return;
    int sent = 0;
    for (int i = 0; i < g_pendingCount && sent < 16; ++i, ++sent) {
        NetLinkSendRaw(&g_pending[i], static_cast<int>(offsetof(Txn, e) + sizeof(Entry) * g_pending[i].n));
        if (!all) break;
    }
    g_lastResend = g_frame;
}

// Desync log: our table against the party's stock the host sent (plus our own unacked changes), and the host's key
// items we lack. Keys: the save offset of the first differing byte. Every 15 frames, only in the field.
void FriendDesyncCheck(const std::uint8_t* t) {
    static DesyncSlot stockSlot, keySlot;
    if (g_frame % 15 != 0) return;
    const bool gate = g_synced && Calm() && DesyncDataGateOpen();  // !Calm: our merge waits on purpose
    char key[16] = "";
    unsigned ours = 0, theirs = 0;
    bool differs = false;
    if (gate) {
        std::uint8_t target[kCells];
        FriendTarget(target);
        for (unsigned c = 0; c < kCells && !differs; ++c) {
            if (target[c] == t[c]) continue;
            differs = true;
            std::snprintf(key, sizeof key, "0x%X", static_cast<unsigned>(kCounts + c));
            ours = t[c];
            theirs = target[c];
        }
    }
    std::uint32_t age = 0;
    if (stockSlot.Update(kh2coop::desync::Domain::Stock, differs ? key : nullptr, DesyncRoomInstance(), age)) {
        char o[8], h[8];
        std::snprintf(o, sizeof o, "%u", ours);
        std::snprintf(h, sizeof h, "%u", theirs);
        DesyncNote(kh2coop::desync::Domain::Stock, stockSlot.Key(), o, h, 0, age);
    }
    differs = false;
    if (gate && g_haveHostFlags) {
        const std::uint8_t* own = Flags();
        for (unsigned i = 0; i < kFlagBytes && !differs; ++i) {
            if (!(g_hostFlags[i] & ~own[i] & 0xFFu)) continue;
            differs = true;
            std::snprintf(key, sizeof key, "0x%X", static_cast<unsigned>(kFlags + i));
            ours = own[i];
            theirs = g_hostFlags[i];
        }
    }
    if (keySlot.Update(kh2coop::desync::Domain::KeyItems, differs ? key : nullptr, DesyncRoomInstance(), age)) {
        char o[8], h[8];
        std::snprintf(o, sizeof o, "%u", ours);
        std::snprintf(h, sizeof h, "%u", theirs);
        DesyncNote(kh2coop::desync::Domain::KeyItems, keySlot.Key(), o, h, 0, age);
    }
}

// The worn slots of our Sora holding an item of this cell.
int WornOfCell(unsigned cell) {
    std::uint16_t worn[own_rules::kWornSlots];
    OwnGearOwnWorn(worn);
    int n = 0;
    for (std::uint16_t item : worn) n += item && ItemCell(item) == static_cast<int>(cell);
    return n;
}

void FriendFrame() {
    if (!SaveLoaded()) {
        if (g_havePrev) LogLine("stock sync: no save loaded: our stock waits for the next one");
        g_havePrev = g_synced = false;
        g_pendingCount = 0;
        std::memset(g_loan, 0, sizeof(g_loan));
        return;
    }
    std::uint8_t* t = Table();
    const bool jumped = PlayTimeJumped();
    if (!g_havePrev) FriendRebase("a save loaded");
    // Our own changes since the last frame (gives every game makes, and loans coming back, left out).
    Txn x{};
    unsigned n = 0, moved = 0;
    std::uint8_t back[kCells] = {};  // loans returned, taken off only when this frame's change goes out
    for (unsigned c = 0; c < kCells; ++c) {
        if (!FriendShares(c)) continue;
        int d = static_cast<int>(t[c]) - g_lastKnown[c] - g_glob[c];
        if (d > 0 && g_loan[c]) {
            back[c] = static_cast<std::uint8_t>(own_rules::LoanReturned(d, g_loan[c], WornOfCell(c)));
            d -= back[c];
        }
        if (!d) continue;
        ++moved;
        if (n < kMaxEntries) x.e[n++] = {static_cast<std::uint16_t>(c), static_cast<std::int16_t>(d)};
    }
    // Our own new key items (a bit our game set; the host's we add below are known already): to the host, add-only. Every bit
    // our game set stays ours (g_keys) while the host's last block lacks it, so a host that reloaded without one gets it
    // again. Entries ride in the same transaction; they count as queued only when it goes out (below).
    std::uint16_t keyOut[kMaxEntries];
    unsigned keyN = 0, newBits = 0;
    g_keys.Poll(Flags(), keyOut, n < kMaxEntries ? kMaxEntries - n : 0, keyN, newBits, g_pendingCount == 0);
    for (unsigned i = 0; i < keyN; ++i) x.e[n++] = {keyOut[i], 1};
    const unsigned flagEntries = keyN;
    // Our own new puzzle pieces (the trap or exe+0x3E7570 set a bit in our save): to the host, add-only, unless its last
    // snapshot had them. Entries ride in the same transaction; they count as known only when it goes out (below).
    std::uint16_t jigOut[kMaxEntries];
    unsigned jigN = 0, jigFresh = 0;
    g_jig.Poll(Jigsaw(), jigOut, n < kMaxEntries ? kMaxEntries - n : 0, jigN, jigFresh, g_pendingCount == 0);
    for (unsigned i = 0; i < jigN; ++i) x.e[n++] = {jigOut[i], 1};
    if (moved && moved <= kMaxEntries && (jumped || stock_defer::AnotherSave(g_lastKnown, t, kCells))) {
        FriendRebase("another save's stock (a load)");
        return;
    }
    if (moved > kMaxEntries || newBits > 16 || JigsawLooksLikeLoad(jigFresh)) {
        FriendRebase(moved > kMaxEntries ? "many counts changed at once (a load)" :
                     newBits > 16 ? "many key items changed at once (a load)" : "many puzzle pieces changed at once (a load)");
        return;
    }
    if (n && g_pendingCount >= kPendingMax) {
        // The host hasn't acked for a while (a long cutscene or menu there): this change waits in our table, unsent and not
        // overwritten, and is taken again next frame.
        static unsigned logged = 0;
        if (logged++ < 5) LogLine("stock sync: %d changes wait for the host already: this one (%u cells) waits here", g_pendingCount, n);
        return;
    }
    std::memset(g_glob, 0, sizeof(g_glob));  // after the check above: a change that waits keeps its gives left out
    std::uint16_t slots[stock_swap::kSlots];
    OwnGearSlots(slots);
    if (n) FriendNoteTrades(x, n, slots, back);
    std::memcpy(g_slots, slots, sizeof(g_slots));
    for (unsigned c = 0; c < kCells; ++c) {
        if (!back[c]) continue;
        g_loan[c] = static_cast<std::uint8_t>(g_loan[c] - back[c]);
        if (g_loansAbsorbed++ < 20)
            LogLine("stock sync: cell %u: %u of the host's items we wore came back to our stock: not the party's", c, back[c]);
    }
    FriendRemember(t);
    g_keys.Commit(keyOut, keyN);
    g_jig.Commit(jigOut, jigN);
    if (jigN && g_jigSent < 40) {
        g_jigSent += jigN;
        LogLine("jigsaw sync: %u puzzle piece(s) our game gave us go to the host", jigN);
    }
    if (flagEntries && g_flagBitsSent < 40) {
        g_flagBitsSent += flagEntries;
        LogLine("stock sync: %u key item(s) our game gave us go to the host", flagEntries);
    }
    if (n) {
        Enqueue(x, n);
        if (g_sent++ < 40)
            LogLine("stock sync: our change %u (%u cells, first: cell %u %+d)%s", x.seq, n, x.e[0].cell, x.e[0].delta,
                g_synced ? ": sent to the host" : ": kept until the host's stock arrives");
        if (g_synced) NetLinkSendRaw(&g_pending[g_pendingCount - 1], static_cast<int>(offsetof(Txn, e) + sizeof(Entry) * n));
    }
    if (g_synced && g_pendingCount && g_frame - g_lastResend >= kResendEvery) FriendSendPending(true);
    FriendDesyncCheck(t);
    // The host's stock and our changes it hasn't applied yet, in our table at calm moments.
    if (g_synced && !Calm() && DeferLogOn()) {
        std::uint8_t waiting[kCells];
        FriendTarget(waiting);
        DeferWaiting(std::memcmp(waiting, t, kCells) != 0);
    }
    if (g_synced && Calm()) {
        DeferDone();
        FriendPutBack();
        std::uint8_t target[kCells];
        FriendTarget(target);
        if (std::memcmp(target, t, kCells) != 0) {
            unsigned changed = 0;
            for (unsigned c = 0; c < kCells; ++c) changed += target[c] != t[c];
            std::memcpy(t, target, kCells);
            if (g_written++ < 30) LogLine("stock sync: the party's stock written here (%u cells)", changed);
        }
        FriendRemember(t);
        // The host's puzzle pieces we lack (add-only; silently: no "got" message, only the picker has one).
        if (const unsigned added = g_jig.MergeHost(Jigsaw())) {
            if (g_jigAdded < 40) {
                g_jigAdded += added;
                LogLine("jigsaw sync: %u puzzle piece(s) of the party's are ours now", added);
            }
        }
        // The host's key items we lack (add-only: one we have and the host doesn't stays, and goes to the host above). g_keys
        // adds them and marks them known: they are not ours to send back.
        if (g_haveHostFlags) {
            std::uint8_t before[kFlagBytes];
            std::memcpy(before, Flags(), kFlagBytes);
            g_keys.MergeHost(Flags());
            const std::uint8_t* own = Flags();
            for (unsigned i = 0; i < kFlagBytes; ++i) {
                const unsigned add = own[i] & ~before[i] & 0xFFu;
                for (unsigned b = 0; b < 8; ++b) {
                    if (!(add >> b & 1) || g_flagBitsAdded++ >= 40) continue;
                    const char* name = FormName(i * 8 + b);
                    LogLine("stock sync: the host's key item (bit %u%s%s) is ours now", i * 8 + b, name ? ", " : "",
                        name ? name : "");
                }
            }
        }
    }
}

void FriendOnSnapshot(const Snapshot& s) {
    if (!g_havePrev) return;  // no save loaded here
    if (s.epoch == g_epochBefore && g_epochBefore != 0) return;  // a late one from before the host started over
    if (s.epoch != g_epochSeen) {
        if (g_synced) {
            // The host started over (a load): our unacked changes were for the old stock.
            FriendRebase("the host's stock started over", true);
            g_epochBefore = g_epochSeen;
        }
        g_epochSeen = s.epoch;
        g_revSeen = 0;
    } else if (s.rev <= g_revSeen) {
        return;
    }
    g_revSeen = s.rev;
    std::memcpy(g_base, s.counts, kCells);
    std::memcpy(g_hostFlags, s.flags, kFlagBytes);
    g_haveHostFlags = true;
    FriendCheckPlaythrough(s.playthrough);  // before OnSnapshot: a new playthrough's clear runs before any offer
    g_keys.OnSnapshot(s.flags);
    g_jig.OnSnapshot(s.jigsaw);
    const std::uint8_t me = OurId();
    const std::uint32_t acked = me < kMaxPlayers ? s.ack[me] : 0;
    if (!g_synced) {
        // Adopted (a join, a rejoin after a restart, a start-over): our changes made meanwhile are numbered on from what the
        // host has of ours, which may be from before our restart. A fresh 1.. would be taken for changes already applied, and an
        // old number kept after a start-over for a gap, losing every later change.
        for (int i = 0; i < g_pendingCount; ++i) {
            g_pending[i].epoch = s.epoch;
            g_pending[i].seq = acked + 1 + static_cast<std::uint32_t>(i);
        }
        g_seq = acked + static_cast<std::uint32_t>(g_pendingCount);
        for (auto& trade : g_trades)
            if (trade.seq) trade.seq += acked;
        g_toldSeq = acked;
        g_synced = true;
        LogLine("stock sync: the host's stock is ours now (epoch %08X, %d of our changes still to send, numbered from %u)",
            s.epoch, g_pendingCount, acked + 1);
        FriendSendPending(true);
        return;
    }
    int kept = 0;
    for (int i = 0; i < g_pendingCount; ++i)
        if (g_pending[i].seq > acked) g_pending[kept++] = g_pending[i];
    g_pendingCount = kept;
}

// One of the game's item calls that every game makes: what it moves in the stock is no change of ours. A get can hold a take
// (a Torn Page that opens a chapter at once): the outer call's difference is the whole of it.
template <typename Call>
auto NotOurs(Call call) {
    std::uint8_t before[kCells];
    std::int16_t glob[kCells];
    std::memcpy(before, Table(), sizeof(before));
    std::memcpy(glob, g_glob, sizeof(glob));
    const auto result = call();
    const std::uint8_t* after = Table();
    for (unsigned c = 0; c < kCells; ++c) g_glob[c] = static_cast<std::int16_t>(glob[c] + (after[c] - before[c]));
    return result;
}

int __fastcall OwnHookItemGet(int item, int recipient, unsigned char equip) {
    return StockSyncItemGet(g_ownRealItemGet, item, recipient, equip,
                            reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - GameBase());
}

}  // namespace

bool StockSyncOn() { return g_on; }

int StockSyncItemGet(StockItemGetFn real, int item, int recipient, unsigned char equip, std::uintptr_t returnRva) {
    if (!real) return 0;
    // The treasure call: an event reward or a chest every game opens (chest sync on and the chest shared); a chest only
    // this game opened (chest sync off, a chest without a shared bit) is our own change.
    const bool leaver = returnRva >= kLeaverFrom && returnRva < kLeaverTo;
    const bool everyGame = (returnRva == kFromTreasure && ChestSyncTreasureEveryGame()) || returnRva == kFromScriptTrap ||
                           (returnRva >= kBonusFrom && returnRva < kBonusTo) || leaver;
    static const bool trace = SettingInt("KH2COOP_STOCK_TRACE", 0) == 1;
    if (trace && g_on) {
        static unsigned traced = 0;
        if (traced++ < 400) LogLine("stock trace: item get %d (recipient %d) from exe+0x%llX%s", item, recipient,
                                    static_cast<unsigned long long>(returnRva), everyGame ? " (every game's)" : "");
    }
    const bool forced = g_forceGlobal > 0;
    if (!g_on || g_host || !g_havePrev || !(everyGame || g_joining || forced)) return real(item, recipient, equip);
    if (forced) --g_forceGlobal;
    const int result = NotOurs([&] { return real(item, recipient, equip); });
    if (g_globals++ < 30)
        LogLine("stock sync: item %d %s: not our change (every game gets it, or the host's)", item,
            g_joining ? "handed back at our join" : everyGame ? (returnRva == kFromTreasure ? "from a chest or event" :
                                                                 leaver ? "from a member who left the party" :
                                                                          "from a script") : "(debug: as every game)");
    return result;
}

std::uintptr_t StockSyncItemTake(StockItemTakeFn real, unsigned item, int owner, std::uintptr_t returnRva) {
    const bool everyGame = returnRva == kTakeFromScript || returnRva == kTakeFromFlag;
    if (!everyGame || !g_on || g_host || !g_havePrev) return real(item, owner);
    if (g_globals++ < 30) LogLine("stock sync: the story takes item %u: not our change (every game takes it)", item);
    return NotOurs([&] { return real(item, owner); });
}

void StockSyncShowGive(std::uint16_t item) {
    if (!g_on || g_host || !g_havePrev || g_pendingCount >= kPendingMax) return;
    const int cell = ItemCell(item);
    if (cell < 0) return;
    Txn x{};
    x.e[0] = {static_cast<std::uint16_t>(stock_defer::kShownEntry | cell), 1};
    Enqueue(x, 1);  // sent by the next frame's resend, after the chest's own word
}

void StockSyncJoinBegin() {
    if (!g_on || g_host || !SaveLoaded()) return;
    g_afterGameOver = {};
    FriendRebase("we joined (the leader's save)");
    std::memset(g_loan, 0, sizeof(g_loan));
    g_joining = true;
}

void StockSyncJoinEnd() {
    if (!g_on || g_host) return;
    OwnGearSlots(g_slots);  // the slots the join wrote are no trade of ours
    // The join's hand-backs are this frame's: counted out of the diff the next frame, as every game's gives are.
    g_joining = false;
}

int StockSyncLentCount(std::uint16_t item) {
    if (!g_on || g_host) return 0;
    const int cell = ItemCell(item);
    return cell < 0 ? 0 : g_loan[cell];
}

void StockSyncLoan(std::uint16_t item) {
    if (!g_on || g_host) return;
    const int cell = ItemCell(item);
    if (cell < 0 || g_loan[cell] == 255) return;
    ++g_loan[cell];
    LogLine("stock sync: we wear the host's item %u (cell %d): a loan, not the party's when it comes back", item, cell);
}

void StockSyncSetRole(bool host) {
    if (!g_on) return;
    g_host = host;
    g_epoch = g_rev = 0;
    std::memset(g_ack, 0, sizeof(g_ack));
    g_toApplyCount = 0;
    for (auto& player : g_held)
        for (auto& h : player) h = {};
    std::memset(g_left, 0, sizeof(g_left));
    g_reportCount = g_reportAt = 0;
    for (auto& trade : g_trades) trade = {};
    g_toldSeq = 0;
    g_hostHadSave = false;
    g_havePrev = g_synced = false;
    g_epochSeen = g_revSeen = 0;
    g_pendingCount = 0;
    g_seq = 0;
    std::memset(g_loan, 0, sizeof(g_loan));
    std::memset(g_glob, 0, sizeof(g_glob));
    g_haveHostFlags = false;
    g_afterGameOver = {};
    std::memset(g_base, 0, sizeof(g_base));  // the last host's marks are not this one's
    std::memset(g_lastSentFlags, 0, sizeof(g_lastSentFlags));
    std::memset(g_lastSentJigsaw, 0, sizeof(g_lastSentJigsaw));
}

void StockSyncInit(bool host) {
    g_host = host;
    if (SettingInt("KH2COOP_SHARED_STOCK", 1) != 1) {
        LogLine("stock sync: off (SHARED_STOCK=0): every game keeps its own stock");
        return;
    }
    if (SettingInt("KH2COOP_SHARED_PROGRESS", 0) == 1) {
        LogLine("stock sync: off (the local shared rewards hook the same game calls)");
        return;
    }
    bool hooked = ChestSyncOwnsItemGet();
    if (!hooked) {
        hooked = InstallHook(kItemGet, kItemGetBytes, sizeof(kItemGetBytes), reinterpret_cast<void*>(OwnHookItemGet),
                             reinterpret_cast<void**>(&g_ownRealItemGet), "item get (gives every game makes: not a change)");
    }
    g_on = hooked;
    if (g_on)
        InstallHook(kBuildSave, kBuildSaveBytes, sizeof(kBuildSaveBytes), reinterpret_cast<void*>(HookBuildSave),
                    reinterpret_cast<void**>(&g_realBuildSave), "the save is made (the friends' changes go in first)");
    LogLine("stock sync: %s", g_on ? "on: one item stock for the whole party (the host's), key items too" :
                                     "OFF (item get hook failed)");
    const auto codeIs = [](std::uintptr_t rva, const std::uint8_t* bytes, std::size_t n) {
        return kh2coop::ExeCodeIs(rva, bytes, n);
    };
    g_menuCode = g_on && codeIs(kMagicSlots, kMagicSlotsBytes, sizeof kMagicSlotsBytes) &&
                 codeIs(kMenuMagicList, kMenuMagicListBytes, sizeof kMenuMagicListBytes) &&
                 codeIs(kMenuBuild, kMenuBuildBytes, sizeof kMenuBuildBytes);
    if (g_on)
        LogLine("stock sync: the command menu's Magic and Drive %s", g_menuCode ? "are built again when our spells or forms "
                "change" : "are left to the game (its code differs)");
    StockSyncSetRole(host);
}

void StockSyncFrame() {
    if (!g_on) return;
    ++g_frame;
    __try {
        const bool lost = g_lostScreen.Up(GameOverScreenUp(), KnockDownTinkerBellComes());
        const auto step = game_over::StepStock(g_afterGameOver, SaveLoaded(), lost, Calm());
        if (step == game_over::Stock::StartOver) {
            // The host's new epoch also drops friends' queued changes from the lost try.
            if (g_host) {
                HostNewEpoch("after a Game Over");
                g_hostHavePrev = false;
            } else if (g_havePrev) {
                FriendRebase("after a Game Over", true);
            }
        }
        if (step != game_over::Stock::Wait) {
            if (g_host) HostFrame();
            else FriendFrame();
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static unsigned logged = 0;
        if (logged++ < 5) LogLine("stock sync: exception in the frame step");
    }
    __try {
        MenuFrame();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_menuCode = false;  // never again this launch: the menu stays as the game builds it
        LogLine("stock sync: exception building the command menu again: left to the game from now on");
    }
    if (g_frame % 36000 == 0 && (g_sent || g_applied || g_written))
        LogLine("stock sync: so far %u changes sent, %u applied (as host), %u writes here, %u clamped, %u gives left out, "
            "%u loans absorbed", g_sent, g_applied, g_written, g_clamped, g_globals, g_loansAbsorbed);
}

void StockSyncOnPacket(const char* buf, int n) {
    if (!g_on || n < 8) return;
    std::uint32_t magic = 0;
    std::memcpy(&magic, buf, 4);
    std::uint16_t version = 0;
    std::memcpy(&version, buf + 4, 2);
    if (magic != kMagic || !StockPacketVersionOk(version)) return;  // another version: dropped before anything is read
    const std::uint8_t kind = static_cast<std::uint8_t>(buf[6]);
    __try {
        if (kind == kKindSnapshot && !g_host && n == static_cast<int>(sizeof(Snapshot))) {
            Snapshot s;
            std::memcpy(&s, buf, sizeof(s));
            if (s.build == NetLinkBuild()) FriendOnSnapshot(s);
        } else if (kind == kKindRefusals && !g_host && n >= static_cast<int>(offsetof(Refusals, r)) &&
                   n <= static_cast<int>(sizeof(Refusals))) {
            Refusals r{};
            std::memcpy(&r, buf, n);
            if (r.build == NetLinkBuild() && r.n <= kMaxReports &&
                n == static_cast<int>(offsetof(Refusals, r) + sizeof(Report) * r.n))
                FriendOnRefusals(r);
        } else if (kind == kKindTxn && g_host && n >= static_cast<int>(offsetof(Txn, e)) && n <= static_cast<int>(sizeof(Txn))) {
            Txn x{};
            std::memcpy(&x, buf, n);
            if (x.build == NetLinkBuild() && x.n <= kMaxEntries &&
                n == static_cast<int>(offsetof(Txn, e) + sizeof(Entry) * x.n))
                HostOnTxn(x);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// amount: op | cell << 4 | value << 16 (value signed). 0 show, 1 set a cell's count (a raw write, as an unknown writer
// would), 2 give an item (value) through the item get, 3 the same as a give every game makes (as a script's), 4 take a puzzle
// piece through the game's own function (exe+0x3E7570; value = puzzle << 8 | piece).
void StockSyncDebug(int amount) {
    const int op = amount & 0xF;
    const unsigned cell = (static_cast<unsigned>(amount) >> 4) & 0xFFF;
    const int value = static_cast<std::int16_t>(static_cast<unsigned>(amount) >> 16);
    __try {
        if (op == 1 && cell < kCells && SaveLoaded()) {
            Table()[cell] = static_cast<std::uint8_t>(value < 0 ? 0 : value > 255 ? 255 : value);
            LogLine("stock sync: debug: cell %u set to %d", cell, value);
        } else if (op == 4 && SaveLoaded()) {
            std::uint8_t row[2] = {static_cast<std::uint8_t>(value >> 8), static_cast<std::uint8_t>(value & 0xFF)};
            if (row[0] < 6 && row[1] < 64) {
                reinterpret_cast<void(__fastcall*)(std::uint8_t*)>(GameBase() + 0x3E7570)(row);
                LogLine("jigsaw sync: debug: puzzle %u piece %u taken through the game's own function", row[0], row[1]);
            } else {
                LogLine("jigsaw sync: debug: puzzle %u piece %u is out of range: not called", row[0], row[1]);
            }
        } else if (op == 2 || op == 3) {
            if (op == 3) g_forceGlobal = 1;
            const int got = reinterpret_cast<PFN_ItemGet>(GameBase() + kItemGet)(value, 100, 0);
            g_forceGlobal = 0;
            LogLine("stock sync: debug: item %d given%s (%d; cell %d)", value, op == 3 ? " as every game's" : "", got,
                ItemCell(static_cast<std::uint16_t>(value)));
        }
        const std::uint8_t* t = Table();
        unsigned total = 0, nonzero = 0;
        char list[256] = {};
        int len = 0;
        for (unsigned c = 0; c < kCells; ++c) {
            total += t[c];
            if (!t[c]) continue;
            ++nonzero;
            if (len < 220) len += wsprintfA(list + len, " %u:%u", c, t[c]);
        }
        LogLine("stock sync: %s, %s epoch %08X rev %u; %u items in %u cells;%s | pending %d, toApply %d", g_on ? "on" : "off",
            g_host ? "host" : (g_synced ? "friend (synced)" : "friend (waiting)"), g_host ? g_epoch : g_epochSeen,
            g_host ? g_rev : g_revSeen, total, nonzero, list, g_pendingCount, g_toApplyCount);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("stock sync: debug: exception");
    }
}

}  // namespace kh2coop
