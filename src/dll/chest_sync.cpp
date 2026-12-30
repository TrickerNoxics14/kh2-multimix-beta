// A chest any player opens is opened for the whole party: every player gets the item.
//
// The game gives a chest's item with exe+0x3A1B60(treasure row): the item through the item get exe+0x3C3F00 (its call
// returns to exe+0x3A1C1B), the "obtained" popup's data, and the chest's opened bit in the save (row +10, bits at
// save+0x23AC). The treasure table is *(exe+0x2A0F7A0): u16 count at +2, rows of 12 bytes from +4
// {u16 id, u16 item, u8 type (0 chest, 1 event reward), u8 world, u8 room, u8 index in the room, u16 event,
// u16 chest number = the opened bit}.
//
// Here the game that opens a chest tells the host ("KH2t": the row's id); the host gives the item and marks the chest with
// the same game call, then tells every friend, whose games do the same. A game that already has the chest's bit ignores
// the word (both players opening it at once each keep their own). The other games get the item only in a calm moment (no
// menu, cutscene or chest window there). A word is sent 5 times over about 2.5 s of a live link (it waits through a
// reconnect); words still waiting when a game goes back to the title are dropped. Only real chests are shared: event
// rewards (type 1) play in every game already.
// The chest in the other games: where the room has that chest, its object plays the steps of the player's own open
// (exe+0x4025C0): its opening motion 0x99 (exe+0x3C86A0 with the open's blend), its 'Open' gone
// (exe+0x40A500(chest + 0x540, 0x20, -1)) and chest+0x120 bit 5. The item gets a box in the game's item window
// (dk::TREASURE_INFO, *(exe+0xABC3C0)): its icon loaded first with exe+0x3B0CC0, as the chest take does, then
// exe+0x159550(name, icon); never the "Obtained" ring (see kPopupRing below). 'Open' on a chest another player took after
// our room was built (its bit set, its object missed the word) only opens it: no item, no window. A friend's follow load
// waits while its item window is up (follow.cpp; a load would end the window unseen).
// CHEST_SYNC=0 in kh2coop.ini turns it off (all PCs). Off while the local shared rewards (shared_progress.cpp) run.

#include "chest_sync.hpp"

#include <windows.h>
#include <intrin.h>

#include <cstdint>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "desync_log.hpp"
#include "party_link.hpp"
#include "reliable_link.hpp"
#include "stock_sync.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

constexpr std::uint32_t kMagic = 0x7432484B;  // "KH2t"
constexpr std::uint16_t kVersion = 1;
constexpr std::uintptr_t kTreasure = 0x3A1B60;   // (treasure row) -> the popup's count; gives the item, sets the bit
constexpr std::uintptr_t kItemGet = 0x3C3F00;    // (item, recipient, equip) -> given
constexpr std::uintptr_t kItemGetFromTreasure = 0x3A1C1B;  // the item get's return address inside kTreasure
constexpr std::uint8_t kPrologue[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10};
// The "Obtained" windows' ring: u32 write index (kTreasure pushes), u32 read index (exe+0x3A1B20 pops and shows one,
// exe+0x3A1B10 = empty), then 8 entries of 0x18 bytes. A chest's own cutscene shows what it pushed; a push of ours outside
// one stays queued, and the next chest window to close pops it with no cutscene behind it and crashes (exe+0x150060 with a
// null task).
constexpr std::uintptr_t kPopupRing = 0x2A0F6D0;
constexpr std::size_t kPopupRingBytes = 8 + 8 * 0x18;
constexpr std::uintptr_t kChestTable = 0x2A0F7A0;     // the treasure table (pointer)
constexpr std::uintptr_t kSave = 0x9A98B0;       // the save; "KH2J" while one is loaded
constexpr std::uintptr_t kChestBits = 0x23AC;    // the chests' opened bits in the save
constexpr unsigned kChestBitBytes = 0x34;
constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow, kInField = ::kh2coop::offsets::kInField, kListHead = ::kh2coop::offsets::kListHead;
// The game's calm state (as follow.cpp warps only then): no menu, no frozen entity group (an event, a chest's own
// "Obtained" window), no story cutscene. A chest from another player is given only then.
constexpr std::uintptr_t kOpenMenu = 0x7435D0;      // u8: 0xFF = no menu
constexpr std::uintptr_t kFrozenGroups = 0x2A171E8; // u32: 0 = no entity group frozen
constexpr std::uintptr_t kSceneState = 0xB65210;    // u32: 3 = a story cutscene is playing
// The chest object and the item window (see the top).
constexpr std::uintptr_t kOpenChest = 0x4025C0;     // (chest, user): a chest object's own open, from its 'Open' (0x20)
constexpr std::uint8_t kOpenChestBytes[] = {0x48, 0x83, 0xEC, 0x48, 0x80, 0xB9, 0xF8, 0x0B, 0x00, 0x00, 0x00, 0x0F, 0x57, 0xDB};
constexpr std::uintptr_t kSetMotion = 0x3C86A0;     // (actor + 0x158, motion, blend, 0)
constexpr std::uint8_t kSetMotionBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x40};
constexpr std::uintptr_t kOpenBlend = 0x623BAC;     // float: the blend the open passes
constexpr std::uintptr_t kChestState = 0x40A500;    // (chest + 0x540, 0x20, -1): the open's 'done' entry, 'Open' gone
constexpr std::uint8_t kChestStateBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x45, 0x33, 0xD2, 0x44, 0x8B, 0xDA};
constexpr std::uintptr_t kItemWindow = 0x159550;    // (name text, icon): one box of the item window
constexpr std::uint8_t kItemWindowBytes[] = {0x4C, 0x8B, 0x05, 0x69, 0x2E, 0x96, 0x00, 0x4C, 0x8B, 0xD1};
constexpr std::uintptr_t kIconLoad = 0x3B0CC0;      // (icon): the box waits until it's in (exe+0x3B0BF0)
constexpr std::uint8_t kIconLoadBytes[] = {0x83, 0xF9, 0xFF, 0x74, 0x4D, 0x53, 0x48, 0x83, 0xEC, 0x40};
constexpr std::uintptr_t kItemRecord = 0x3E39A0;    // (item) -> record (+8 u16 name message, +0x14 u16 icon) or 0
constexpr std::uint8_t kItemRecordBytes[] = {0x48, 0x8B, 0x15, 0xC9, 0x19, 0x64, 0x02, 0x45, 0x33, 0xC0};
constexpr std::uintptr_t kMessage = 0x3AD9A0;       // (message id) -> text or 0 (link_menu.cpp hooks it: no byte check)
constexpr std::uintptr_t kNextActor = 0xA90;        // u32 handle of the next actor in the active list
constexpr std::uintptr_t kDecodeHandle = 0x4AD270;
constexpr std::uintptr_t kChestRow = 0xC00, kChestFlags = 0x120, kChestStates = 0x540, kChestMotion = 0x158;
constexpr std::uint32_t kChestOpenedFlag = 0x20;
constexpr int kMotionOpening = 0x99;                // a chest's motions: 151 closed, 153 opening, 152 opened
// Each word goes out once on the reliable channel, only while the link is alive (a peer known and heard from in the
// last kLinkAliveMs): a chest opened during a reconnect waits for the link.
constexpr std::uint32_t kLinkAliveMs = 2000;
constexpr std::uint32_t kTitleFrames = 120;      // at the title this long: waiting words belong to a save that's gone
constexpr std::uint32_t kWaitMs = 30 * 60 * 1000; // a word we can't apply yet (Gummi flight, title) waits this long

using PFN_Treasure = unsigned(__fastcall*)(const void*);
using PFN_ItemGet = int(__fastcall*)(int, int, unsigned char);
using PFN_OpenChest = void(__fastcall*)(std::uintptr_t, std::uintptr_t);
using PFN_SetMotion = void(__fastcall*)(std::uintptr_t, int, float, float);
using PFN_ChestState = void(__fastcall*)(std::uintptr_t, int, int);
using PFN_ItemWindow = void(__fastcall*)(std::uintptr_t, std::uint32_t);
using PFN_IconLoad = void(__fastcall*)(std::uint32_t);
using PFN_ItemRecord = std::uintptr_t(__fastcall*)(std::uint32_t);
using PFN_Message = std::uintptr_t(__fastcall*)(std::uint32_t);

#pragma pack(push, 1)
struct Packet {
    std::uint32_t magic;
    std::uint16_t version;
    std::uint32_t build;
    std::uint32_t seq;
    std::uint8_t opener;  // the player who opened it (player id; the two-player link: 0 host, 1 friend)
    std::uint8_t pad;
    std::uint16_t id;     // the treasure row's id
    std::uint16_t chest;  // its opened bit, checked against our table
    std::uint16_t item;   // for the log
};
#pragma pack(pop)

static_assert(sizeof(Packet) <= kReliableMaxInner, "chest packet rides the reliable channel");
struct Out {
    Packet p;
};
struct In {
    Packet p;
    std::uint32_t since;
};

bool g_on = false, g_host = false;
PFN_Treasure g_realTreasure = nullptr;
PFN_ItemGet g_realItemGet = nullptr;
bool g_applying = false;  // we give a chest someone else opened: our own hook lets it through
bool g_everyGame = false;  // the treasure call running now is one every game makes (stock_sync.cpp leaves it out)
bool g_noItem = false;    // a chest someone else took: it opens, the item get gives nothing
std::uint32_t g_seq = 0;
std::uint64_t g_frame = 0;
Out g_out[32]{};
int g_outCount = 0;
In g_in[64]{};
int g_inCount = 0;
Packet g_told[64]{};  // host: the newest opens told to the party, for a friend that missed some (as many as g_in holds)
unsigned g_toldCount = 0;
std::uint32_t g_titleFrames = 0;
std::uint32_t g_shared = 0, g_received = 0, g_taken = 0;
PFN_OpenChest g_realOpenChest = nullptr;
bool g_liveChest = false;  // the chest object's opening and the item window: the game's functions are as expected
std::uint32_t g_opened = 0, g_windows = 0;

template <typename T>
T Read(std::uintptr_t rva) {
    return *reinterpret_cast<const volatile T*>(GameBase() + rva);
}

bool SaveLoaded() { return Read<std::uint32_t>(kSave) == 0x4A32484B && Read<std::uint8_t>(kNow) < 19; }
bool InField() { return SaveLoaded() && Read<std::uint8_t>(kInField) != 0 && Read<std::uintptr_t>(kListHead) != 0; }
bool LinkAlive() {
    LinkDiag d{};
    NetLinkDiag(d);
    return d.peerKnown && d.peerAgeMs < kLinkAliveMs;
}

bool Calm() {
    return InField() && Read<std::uint8_t>(kOpenMenu) == 0xFF && Read<std::uint32_t>(kFrozenGroups) == 0 &&
           Read<std::uint32_t>(kSceneState) != 3;
}

std::uint8_t OurId() {
    if (NetLinkPlayerCount() >= 3) return static_cast<std::uint8_t>(NetLinkPlayerId());
    return g_host ? 0 : 1;
}

struct Row {
    std::uint16_t id, item;
    std::uint8_t type, world, room, index;
    std::uint16_t event, chest;
};
static_assert(sizeof(Row) == 12, "treasure row");

// A real chest with an opened bit inside the save's chest bits.
bool Shared(const Row& r) { return r.type == 0 && r.chest != 0 && r.chest < kChestBitBytes * 8; }

bool Opened(std::uint16_t chest) {
    return (Read<std::uint8_t>(kSave + kChestBits + chest / 8) >> (chest % 8)) & 1;
}

const Row* FindRow(std::uint16_t id) {
    __try {
        const std::uintptr_t table = Read<std::uintptr_t>(kChestTable);
        if (!table) return nullptr;
        const std::uint16_t count = *reinterpret_cast<const std::uint16_t*>(table + 2);
        const Row* rows = reinterpret_cast<const Row*>(table + 4);
        for (unsigned i = 0; i < count && i < 4096; ++i)
            if (rows[i].id == id) return &rows[i];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return nullptr;
}

void Remember(const Packet& p) { g_told[g_toldCount++ % (sizeof(g_told) / sizeof(g_told[0]))] = p; }

void Queue(const Row& r, std::uint8_t opener) {
    if (g_outCount >= static_cast<int>(sizeof(g_out) / sizeof(g_out[0]))) {
        LogLine("chest sync: send queue full: chest %u not shared", r.id);
        return;
    }
    Packet p{kMagic, kVersion, NetLinkBuild(), ++g_seq, opener, 0, r.id, r.chest, r.item};
    g_out[g_outCount++] = {p};
    if (g_host) Remember(p);
}

bool BytesAre(std::uintptr_t rva, const std::uint8_t* bytes, std::size_t n) {
    return kh2coop::ExeCodeIs(rva, bytes, n);
}

std::uintptr_t Decode(std::uint32_t handle) {
    return reinterpret_cast<std::uintptr_t(__fastcall*)(std::uint32_t)>(GameBase() + kDecodeHandle)(handle);
}

// Our chest object of this treasure row (its +0xC00 is the row), when the row's room is the one we're in; 0 otherwise.
std::uintptr_t ChestActor(const Row* row) {
    if (!row || row->world != Read<std::uint8_t>(kNow) || row->room != Read<std::uint8_t>(kNow + 1)) return 0;
    __try {
        std::uintptr_t a = Read<std::uintptr_t>(kListHead);  // the active actor list's first (our Sora)
        for (int n = 0; a && n < 512; ++n, a = Decode(*reinterpret_cast<const std::uint32_t*>(a + kNextActor)))
            if (*reinterpret_cast<const std::uintptr_t*>(a + kChestRow) == reinterpret_cast<std::uintptr_t>(row))
                return a;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return 0;
}

// The chest's own steps of the player's open: its opening, its 'Open' gone. False when it is open already (the
// player's own open sets that bit too).
bool PlayOpening(std::uintptr_t chest) {
    auto* const flags = reinterpret_cast<std::uint32_t*>(chest + kChestFlags);
    if (*flags & kChestOpenedFlag) return false;
    reinterpret_cast<PFN_SetMotion>(GameBase() + kSetMotion)(chest + kChestMotion, kMotionOpening, Read<float>(kOpenBlend),
                                                            0.0f);
    reinterpret_cast<PFN_ChestState>(GameBase() + kChestState)(chest + kChestStates, 0x20, -1);
    *flags |= kChestOpenedFlag;
    return true;
}

// The item's box in the game's item window, as a chest of ours shows it.
bool ShowItem(std::uint16_t item) {
    const std::uintptr_t rec = reinterpret_cast<PFN_ItemRecord>(GameBase() + kItemRecord)(item);
    if (!rec) return false;
    const std::uintptr_t name =
        reinterpret_cast<PFN_Message>(GameBase() + kMessage)(*reinterpret_cast<const std::uint16_t*>(rec + 8));
    if (!name) return false;
    const std::uint16_t icon = *reinterpret_cast<const std::uint16_t*>(rec + 0x14);
    reinterpret_cast<PFN_IconLoad>(GameBase() + kIconLoad)(icon);  // first, as the game's chest take does
    reinterpret_cast<PFN_ItemWindow>(GameBase() + kItemWindow)(name, icon);
    return true;
}

// 'Open' on a chest another player took after our room was built (its bit is set; its object missed the word): it
// only opens, without the game's open and chest take (no second item, no window).
void __fastcall HookOpenChest(std::uintptr_t chest, std::uintptr_t user) {
    if (g_on && g_liveChest && chest) {
        std::uint16_t taken = 0;
        bool opened = false;
        __try {
            const Row* const r = *reinterpret_cast<const Row* const*>(chest + kChestRow);
            if (r && Shared(*r) && Opened(r->chest)) {
                taken = r->id;
                opened = PlayOpening(chest);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            taken = 0;
        }
        if (taken) {
            ++g_taken;
            LogLine("chest sync: 'Open' on chest %u, which another player took: %s, no item", taken,
                opened ? "it only opens" : "it was open already");
            return;
        }
    }
    g_realOpenChest(chest, user);
}

// The game's chest call with the "no second item" flag set around it (reset even if the call faults).
unsigned TreasureWithoutItem(const void* rowPtr) {
    unsigned result = 0;
    g_noItem = true;
    __try {
        result = g_realTreasure(rowPtr);
    } __finally {
        g_noItem = false;
    }
    return result;
}

unsigned __fastcall HookTreasure(const void* rowPtr) {
    // g_on false: the item-get hook failed after this one went in; the chest stays the game's own.
    if (!g_on || g_applying || !rowPtr) return g_realTreasure(rowPtr);
    Row r{};
    __try {
        std::memcpy(&r, rowPtr, sizeof(r));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return g_realTreasure(rowPtr);
    }
    if (!Shared(r)) {
        // An event reward (type 1) plays in every game; a chest without a shared bit is this game's own.
        const bool before = g_everyGame;
        g_everyGame = r.type == 1;
        unsigned result = 0;
        __try {
            result = g_realTreasure(rowPtr);
        } __finally {
            g_everyGame = before;
        }
        return result;
    }
    if (Opened(r.chest)) {
        // Another player opened it after this room was built: the chest still plays, its item isn't given twice.
        ++g_taken;
        LogLine("chest sync: chest %u (item %u) was already opened by another player: no second item", r.id, r.item);
        return TreasureWithoutItem(rowPtr);
    }
    // Shared: every game gives it (the host passes it on), so the shared stock counts the host's give only.
    unsigned result = 0;
    g_everyGame = true;
    __try {
        result = g_realTreasure(rowPtr);
    } __finally {
        g_everyGame = false;
    }
    StockSyncShowGive(r.item);
    LogLine("chest sync: we opened chest %u (item %u, %02X/%02X, bit %u): telling the %s", r.id, r.item, r.world, r.room,
        r.chest, g_host ? "party" : "host");
    Queue(r, OurId());
    return result;
}

int __fastcall HookItemGet(int item, int recipient, unsigned char equip) {
    const std::uintptr_t ret = reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - GameBase();
    if (g_noItem && ret == kItemGetFromTreasure) return 1;
    // The shared stock (stock_sync.cpp) measures the gives every game makes on its own, so they aren't sent as changes.
    return StockSyncItemGet(g_realItemGet, item, recipient, equip, ret);
}

// Gives a chest another player opened, with the game's own call, and leaves the "Obtained" ring as it was (its
// window is the item window's box instead), then opens our chest object if the chest is in our room. False: not now
// (come back later). Only while the game is calm, so no chest window of ours is open meanwhile.
bool Apply(const Packet& p) {
    if (!Calm()) return false;
    const Row* row = FindRow(p.id);
    if (!row) {
        LogLine("chest sync: P%u's chest %u isn't in our treasure table: ignored", p.opener + 1u, p.id);
        return true;
    }
    if (!Shared(*row) || row->chest != p.chest) {
        LogLine("chest sync: P%u's chest %u differs here (type %u, bit %u, theirs %u): ignored", p.opener + 1u, p.id,
            row->type, row->chest, p.chest);
        return true;
    }
    if (Opened(row->chest)) return true;  // ours too, or someone's word came twice
    std::uint8_t ring[kPopupRingBytes];
    auto* const live = reinterpret_cast<std::uint8_t*>(GameBase() + kPopupRing);
    std::memcpy(ring, live, sizeof(ring));
    g_applying = true;
    g_everyGame = true;  // another player's chest: every game gives it
    __try {
        g_realTreasure(row);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("chest sync: exception giving chest %u", p.id);
    }
    g_applying = false;
    g_everyGame = false;
    std::memcpy(live, ring, sizeof(ring));
    ++g_received;
    bool shown = false, opened = false;
    std::uintptr_t chest = 0;
    if (g_liveChest) {
        __try {
            shown = ShowItem(row->item);
            chest = ChestActor(row);
            opened = chest && PlayOpening(chest);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            LogLine("chest sync: exception showing chest %u here", p.id);
        }
        g_windows += shown;
        g_opened += opened;
    }
    LogLine("chest sync: P%u opened chest %u (%02X/%02X): item %u given here%s, the chest counts as opened; %s",
        p.opener + 1u, p.id, row->world, row->room, row->item, shown ? " (in the item window)" : "",
        opened ? "our chest object opens" : chest ? "our chest object was open already" : "not in our room");
    return true;
}

// The host, for a member whose game has (again) become known: the chests opened meanwhile. The receiver ignores one that is
// open there already.
void TellAgain(int memberId) {
    if (!g_on || !g_host) return;
    const unsigned kept = sizeof(g_told) / sizeof(g_told[0]);
    const unsigned n = g_toldCount < kept ? g_toldCount : kept;
    unsigned sent = 0;
    for (unsigned i = 0; i < n; ++i) {
        const Packet& p = g_told[(g_toldCount - n + i) % kept];
        bool waiting = false;  // a friend's open we haven't given ourselves yet
        for (int k = 0; k < g_inCount; ++k) waiting = waiting || g_in[k].p.id == p.id;
        if (!waiting && !Opened(p.chest)) continue;  // a save loaded since has it closed
        if (ReliableSendNoted("chest", NetLinkPartyOnline() ? memberId : kReliablePeer, &p, static_cast<int>(sizeof(p)))) ++sent;
    }
    if (sent) LogLine("chest sync: %u opened chests told again to P%d", sent, NetLinkPartyOnline() ? memberId + 1 : 2);
}

// ASCII -> the game's text (sys.bar, us), as save_look.cpp writes its rows.
void EncodeText(const char* s, std::uint8_t* out, std::size_t size) {
    std::size_t n = 0;
    for (; *s && n + 1 < size; ++s) {
        const char c = *s;
        std::uint8_t b = 0x01;  // space
        if (c >= 'A' && c <= 'Z') b = static_cast<std::uint8_t>(0x2E + (c - 'A'));
        else if (c >= 'a' && c <= 'z') b = static_cast<std::uint8_t>(0x9A + (c - 'a'));
        else if (c >= '0' && c <= '9') b = static_cast<std::uint8_t>(0x90 + (c - '0'));
        else if (c == '.') b = 0x4F;
        else if (c == '-') b = 0x54;
        else if (c == '!') b = 0x48;
        else if (c == '?') b = 0x49;
        else if (c == '\'') b = 0xEC;
        out[n++] = b;
    }
    out[n] = 0;
}

}  // namespace

bool ChestSyncShowText(const char* text, std::uint16_t iconItem) {
    // The window keeps the text pointer while its box shows: a ring of buffers, each reused only 8 notices later.
    static std::uint8_t ring[8][96];
    static unsigned next = 0;
    __try {
        if (!Calm() || !Read<std::uintptr_t>(0xABC3C0)) return false;
        const std::uintptr_t rec = reinterpret_cast<PFN_ItemRecord>(GameBase() + kItemRecord)(iconItem);
        if (!rec) return false;
        const std::uint16_t icon = *reinterpret_cast<const std::uint16_t*>(rec + 0x14);
        std::uint8_t* buf = ring[next++ % 8];
        EncodeText(text, buf, sizeof(ring[0]));
        reinterpret_cast<PFN_IconLoad>(GameBase() + kIconLoad)(icon);
        reinterpret_cast<PFN_ItemWindow>(GameBase() + kItemWindow)(reinterpret_cast<std::uintptr_t>(buf), icon);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool ChestSyncOwnsItemGet() { return g_on && g_realItemGet != nullptr; }
bool ChestSyncTreasureEveryGame() { return g_on && g_everyGame; }

void ChestSyncSetRole(bool host) {
    if (!g_on) return;
    g_host = host;
    g_applying = false;
    g_noItem = false;
    g_seq = 0;
    g_frame = 0;
    g_inCount = g_outCount = 0;
    g_toldCount = 0;
    g_titleFrames = 0;
    g_shared = g_received = g_taken = 0;
    g_opened = g_windows = 0;
}

void ChestSyncInit(bool host) {
    g_host = host;
    if (SettingInt("KH2COOP_CHEST_SYNC", 1) != 1) {
        LogLine("chest sync: off (CHEST_SYNC=0)");
        return;
    }
    if (SettingInt("KH2COOP_SHARED_PROGRESS", 0) == 1) {
        LogLine("chest sync: off (the local shared rewards hook the same game calls)");
        return;
    }
    g_on = InstallHook(kTreasure, kPrologue, sizeof(kPrologue), reinterpret_cast<void*>(HookTreasure),
                        reinterpret_cast<void**>(&g_realTreasure), "chest open (a chest opened for the party)") &&
           InstallHook(kItemGet, kPrologue, sizeof(kPrologue), reinterpret_cast<void*>(HookItemGet),
                        reinterpret_cast<void**>(&g_realItemGet), "item get (no second item from a taken chest)");
    LogLine("chest sync: %s", g_on ? "on: a chest any player opens is opened for everyone" : "OFF (hook failed)");
    if (!g_on) return;
    g_liveChest = SettingInt("KH2COOP_CHEST_LIVE", 1) == 1 && BytesAre(kSetMotion, kSetMotionBytes, sizeof(kSetMotionBytes)) &&
                  BytesAre(kChestState, kChestStateBytes, sizeof(kChestStateBytes)) &&
                  BytesAre(kItemWindow, kItemWindowBytes, sizeof(kItemWindowBytes)) &&
                  BytesAre(kIconLoad, kIconLoadBytes, sizeof(kIconLoadBytes)) &&
                  BytesAre(kItemRecord, kItemRecordBytes, sizeof(kItemRecordBytes));
    const bool guard = g_liveChest &&
                       InstallHook(kOpenChest, kOpenChestBytes, sizeof(kOpenChestBytes),
                                    reinterpret_cast<void*>(HookOpenChest), reinterpret_cast<void**>(&g_realOpenChest),
                                    "chest object's open ('Open' on a chest another player took only opens it)");
    LogLine("chest sync: another player's chest %s here%s", g_liveChest ? "opens live and shows its item window" :
        "gives its item only (CHEST_LIVE=0 or the game's functions differ)", g_liveChest && !guard ? " (no 'Open' guard)" : "");
    ChestSyncSetRole(host);
    NetLinkRegisterCapsKnown(&TellAgain);
}

void ChestSyncFrame() {
    if (!g_on) return;
    ++g_frame;
    // Back at the title (the world byte 0xFF for 2 s): the words waiting here were for the save that was playing, and
    // a save loaded next must not get them (it has its own chests).
    g_titleFrames = Read<std::uint8_t>(kNow) == 0xFF ? g_titleFrames + 1 : 0;
    if (g_titleFrames == kTitleFrames) g_toldCount = 0;
    if (g_titleFrames == kTitleFrames && (g_inCount || g_outCount)) {
        LogLine("chest sync: back at the title: %d waiting chests and %d unsent ones dropped", g_inCount, g_outCount);
        g_inCount = g_outCount = 0;
    }
    const bool alive = LinkAlive();
    for (int i = 0; i < g_outCount;) {
        Out& o = g_out[i];
        if (alive) {
            // Chests are host-owned (C-19): the host's own open goes to every friend, a friend's only to the host.
            const bool queued = g_host ? ReliableBroadcast("chest", &o.p, static_cast<int>(sizeof(o.p)))
                                       : ReliableSendNoted("chest", 0, &o.p, static_cast<int>(sizeof(o.p)));
            if (queued) {  // a refused send keeps the record: the next frame retries (a friend that queued twice dedupes by id)
                g_out[i] = g_out[--g_outCount];
                continue;
            }
        }
        ++i;
    }
    const std::uint32_t now = GetTickCount();
    for (int i = 0; i < g_inCount;) {
        const bool done = Apply(g_in[i].p);
        {  // Desync log: a chest another player opened that is still closed here (key: its bit's save offset)
            char key[16];
            std::snprintf(key, sizeof key, "0x%X.%u", static_cast<unsigned>(kChestBits + g_in[i].p.chest / 8),
                static_cast<unsigned>(g_in[i].p.chest % 8));  // the save byte and the chest's bit: one key per chest
            // friend only (the host never reports itself); not while the word is deliberately held back for a calm moment
            const bool waiting = !g_host && !done && Calm() && now - g_in[i].since <= kWaitMs && DesyncDataGateOpen();
            std::uint32_t age = 0;
            if (DesyncDiffers(desync::Domain::Chest, key, waiting, DesyncRoomInstance(), age))
                DesyncNote(desync::Domain::Chest, key, "0", "1", static_cast<int>(g_in[i].p.opener), age);
        }
        if (!done && now - g_in[i].since > kWaitMs)
            LogLine("chest sync: P%u's chest %u waited %u min for a calm moment here: dropped", g_in[i].p.opener + 1u,
                g_in[i].p.id, kWaitMs / 60000);
        if (done || now - g_in[i].since > kWaitMs) {
            g_in[i] = g_in[--g_inCount];
            continue;
        }
        ++i;
    }
    if (g_frame % 18000 == 0 && (g_shared || g_received || g_taken))
        LogLine("chest sync: so far %u chests from other players given here (%u in the item window, %u chest objects "
            "opened live), %u passed on, %u taken ones opened", g_received, g_windows, g_opened, g_shared, g_taken);
}

void ChestSyncOnPacket(const char* buf, int n) {
    if (!g_on || n != static_cast<int>(sizeof(Packet))) return;
    Packet p;
    std::memcpy(&p, buf, sizeof(p));
    if (p.magic != kMagic || p.version != kVersion || p.build != NetLinkBuild()) return;
    if (g_host) {
        // The opener is the envelope's sender, not the payload's claim; only a new chest of our own table is passed on.
        const unsigned sender = NetLinkReceivePlayerId();
        if (sender == 0 || sender >= kPartyPlayerCount) return;
        p.opener = static_cast<std::uint8_t>(sender);
        const Row* const row = FindRow(p.id);
        if (!row || !Shared(*row) || row->chest != p.chest) {
            LogLine("chest sync: P%u's chest %u (bit %u) doesn't match our treasure table: ignored", sender + 1u, p.id, p.chest);
            return;
        }
        if (Opened(p.chest)) return;  // opened and passed on already
    }
    // Our own word passed back by the host.
    if (p.opener == OurId()) return;
    for (int i = 0; i < g_inCount; ++i)
        if (g_in[i].p.id == p.id) return;  // the same chest, already waiting
    // The host passes a friend's word on to every friend right away, reliably (each friend talks to the host only;
    // a friend that receives a word applies it and never forwards it).
    if (g_host) {
        ReliableBroadcast("chest", &p, static_cast<int>(sizeof(p)));  // refusals are logged; the friend's own word also reaches it again
        ++g_shared;
        Remember(p);
    }
    if (g_inCount >= static_cast<int>(sizeof(g_in) / sizeof(g_in[0]))) {
        LogLine("chest sync: receive queue full: P%u's chest %u not given here", p.opener + 1u, p.id);
        return;
    }
    g_in[g_inCount++] = {p, GetTickCount()};
}

}  // namespace kh2coop
