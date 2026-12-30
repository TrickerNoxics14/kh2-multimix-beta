// Each player's equipment for the other players' pause menus (party_gear.hpp). Only the host may change another player's
// equipment, and everyone may change their own.
//
// Every game sends its own Sora's record (save+0x24F0, 0x114 bytes: the Keyblade, armor and accessories with their
// counts, the abilities and their equipped bits), its Drive Forms' Keyblades (save+0x32F4 + 0x38 * k), its four shortcuts
// (save+0x36F8) and its stock (save+0x3580 counts, save+0x36C0 flags) to the others ("KH2q"): when they change, and every
// 3 s so a player who joins late gets them. Each game keeps the latest of each player by id; the pause menu
// (party_menu.cpp) shows them. Sent only in the field with no menu open (the record a menu edits isn't final until it
// closes).
//
// The host may change another player's Keyblade, Drive Form Keyblades, armor and accessories from its menu: an edit
// ("KH2q" type 1: slot, the item there now, the new item) goes to that player. His game applies it in the field with no
// menu open, the way its own equip does (exe+0x354EA0: the old item back into his stock, the new one out of it; only an
// item his stock has), then sends his equipment at once. His own_gear.cpp keeps it in his kh2coop_gear_*.bin, so it is
// still his the next time he joins. Edits from anyone but the host (player 1) are dropped. PARTY_GEAR=0 turns it all off.

#include "party_gear.hpp"

#include <windows.h>

#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "endless_void.hpp"
#include "party_link.hpp"
#include "party_players.hpp"
#include "peer_restart_rules.hpp"
#include "reliable_link.hpp"
#include "sender_rules.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

constexpr std::uint32_t kMagic = 0x7132484B;  // "KH2q"
constexpr std::uint16_t kVersion = 2;         // v2: the stock, the host's edits
constexpr std::uint8_t kTypeState = 0, kTypeEdit = 1;
constexpr std::uintptr_t kSave = 0x9A98B0, kRecord = 0x24F0, kForms = 0x32F4, kShortcuts = 0x36F8;
constexpr std::uintptr_t kStockCounts = 0x3580, kStockFlags = 0x36C0;
constexpr std::uint32_t kSaveMagic = 0x4A32484B;  // "KH2J"
constexpr std::uintptr_t kInField = ::kh2coop::offsets::kInField, kOpenMenu = 0x7435D0, kTitleRows = 0xB1D5D8;
constexpr std::uintptr_t kItemRow = 0x3E39A0;   // (item) -> its row: +0 id, +2 type (2 Keyblade, 14 armor, 15 accessory)
constexpr std::uintptr_t kHave = 0x3C4720;      // (item) -> the party has one
constexpr std::uintptr_t kToStock = 0x3C3F00;   // (item, 100, 0): one back into the stock
constexpr std::uintptr_t kFromStock = 0x3C49C0; // (item, 100): one out of the stock
constexpr unsigned kPlayers = kPartyPlayerCount;  // one stored gear packet per player id, however big the party is
constexpr std::uint32_t kResendMs = 3000;

#pragma pack(push, 1)
struct Packet {
    std::uint32_t magic;
    std::uint16_t version;
    std::uint32_t build;
    std::uint8_t from, type;
    std::uint32_t revision;
    std::uint8_t record[kGearRecordSize];
    std::uint16_t formWeapons[kGearForms];
    std::uint16_t shortcuts[4];
    std::uint8_t stockCounts[kGearStockCounts], stockFlags[kGearStockFlags];
};
struct Edit {
    std::uint32_t magic;
    std::uint16_t version;
    std::uint32_t build;
    std::uint8_t from, type;
    std::uint8_t to, kind, slot, pad;
    std::uint32_t seq;
    std::uint16_t expected, item;
};
#pragma pack(pop)
static_assert(sizeof(Packet) < 1100, "fits one datagram");
static_assert(sizeof(Packet) <= kReliableMaxInner, "gear state rides the reliable channel");
static_assert(sizeof(Edit) <= kReliableMaxInner, "gear edit rides the reliable channel");

bool g_on = false;
Packet g_last{};          // what we sent last
std::uint32_t g_sentMs = 0, g_revision = 0, g_editSeq = 0;
bool g_forceSend = false;
struct Theirs {
    bool have;
    Packet p;
    std::uint32_t atMs;
} g_theirs[kPlayers]{};
Edit g_queue[16]{};
int g_queued = 0;
int g_logs = 0;

template <typename T>
T Read(std::uintptr_t rva) {
    return *reinterpret_cast<const volatile T*>(GameBase() + rva);
}

bool Capture(Packet& p) {
    const std::uint8_t* s = reinterpret_cast<const std::uint8_t*>(GameBase() + kSave);
    if (*reinterpret_cast<const std::uint32_t*>(s) != kSaveMagic) return false;
    std::memcpy(p.record, s + kRecord, sizeof(p.record));
    for (int k = 0; k < kGearForms; ++k) std::memcpy(&p.formWeapons[k], s + kForms + 0x38 * k, 2);
    std::memcpy(p.shortcuts, s + kShortcuts, sizeof(p.shortcuts));
    std::memcpy(p.stockCounts, s + kStockCounts, sizeof(p.stockCounts));
    std::memcpy(p.stockFlags, s + kStockFlags, sizeof(p.stockFlags));
    return true;
}

}  // namespace

bool ReadOwnGear(std::uint8_t& level, std::uint16_t& weapon, std::uint16_t& armor, std::uint16_t& accessory) {
    const std::uint8_t* s = reinterpret_cast<const std::uint8_t*>(GameBase() + kSave);
    if (*reinterpret_cast<const std::uint32_t*>(s) != kSaveMagic) return false;
    const std::uint8_t* r = s + kRecord;
    level = r[0xF];
    std::memcpy(&weapon, r, 2);
    armor = accessory = 0;
    if (r[0x10] > 0) std::memcpy(&armor, r + 0x14, 2);
    if (r[0x11] > 0) std::memcpy(&accessory, r + 0x24, 2);
    return true;
}

namespace {

bool SameGear(const Packet& a, const Packet& b) {
    return !std::memcmp(a.record, b.record, sizeof(a.record)) && !std::memcmp(a.formWeapons, b.formWeapons, sizeof(a.formWeapons)) &&
           !std::memcmp(a.shortcuts, b.shortcuts, sizeof(a.shortcuts)) &&
           !std::memcmp(a.stockCounts, b.stockCounts, sizeof(a.stockCounts)) && !std::memcmp(a.stockFlags, b.stockFlags, sizeof(a.stockFlags));
}

bool ItemOfType(std::uint16_t item, std::uint8_t type) {
    const auto* row = reinterpret_cast<const std::uint8_t*(__fastcall*)(int)>(GameBase() + kItemRow)(item);
    if (!row) return false;
    std::uint16_t id = 0;
    std::memcpy(&id, row, 2);
    return id == item && row[2] == type;
}

// The host's edit, on our own record, the way the game's equip does it. Returns what happened, for the log.
const char* Apply(const Edit& e) {
    std::uint8_t* s = reinterpret_cast<std::uint8_t*>(GameBase() + kSave);
    std::uint8_t* r = s + kRecord;
    std::uint8_t type = 0;
    std::uint8_t* base = r;
    std::size_t off = 0;
    switch (static_cast<PartyGearSlot>(e.kind)) {
    case PartyGearSlot::Weapon:
        if (e.slot || !e.item) return "refused (a Keyblade slot needs a Keyblade)";
        type = 2;
        break;
    case PartyGearSlot::FormWeapon:
        if (e.slot >= kGearForms || !e.item) return "refused (no such Drive Form, or no Keyblade)";
        type = 2;
        base = s + kForms + 0x38 * e.slot;  // the form's record: its Keyblade at +0
        break;
    case PartyGearSlot::Armor:
        if (e.slot >= 8 || e.slot >= r[0x10]) return "refused (no such armor slot)";
        type = 14;
        off = 0x14 + 2 * e.slot;
        break;
    case PartyGearSlot::Accessory:
        if (e.slot >= 8 || e.slot >= r[0x11]) return "refused (no such accessory slot)";
        type = 15;
        off = 0x24 + 2 * e.slot;
        break;
    default:
        return "refused (unknown slot)";
    }
    auto* slot = reinterpret_cast<std::uint16_t*>(base + off);
    if (*slot != e.expected) return "refused (that slot changed meanwhile)";
    if (*slot == e.item) return "already so";
    if (e.item && !KeybladeItemUsable(e.item)) return "refused (not usable in this game: no row, or its files are missing)";
    if (e.item && !ItemOfType(e.item, type)) return "refused (not that kind of item)";
    if (e.item && !reinterpret_cast<bool(__fastcall*)(int)>(GameBase() + kHave)(e.item)) return "refused (not in our stock)";
    if (*slot) reinterpret_cast<int(__fastcall*)(int, int, unsigned char)>(GameBase() + kToStock)(*slot, 100, 0);
    *slot = e.item;
    if (e.item) reinterpret_cast<int(__fastcall*)(int, int)>(GameBase() + kFromStock)(e.item, 100);
    // A Keyblade (or a form's) is in our Sora's hand from the next room load: the game's weapon reload queue
    // (exe+0x36AFA0, *(exe+0xBF0E10)) belongs to the pause menu and is gone in the field.
    return "applied";
}

void ApplyQueued() {
    for (int i = 0; i < g_queued; ++i) {
        const Edit& e = g_queue[i];
        const char* what = "refused";
        __try {
            what = Apply(e);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            what = "refused (exception)";
        }
        LogLine("party gear: the host's edit %u (slot kind %u #%u: %u -> %u) %s", e.seq, e.kind, e.slot, e.expected, e.item, what);
    }
    if (g_queued) g_forceSend = true;  // the host sees the result at once
    g_queued = 0;
}

}  // namespace

void PartyGearInit() {
    g_on = SettingInt("KH2COOP_PARTY_GEAR", 1) == 1;
    LogLine("party gear: %s", g_on ? "on: each player's equipment goes to the others (the pause menu shows it; the host may change it)"
                               : "off (PARTY_GEAR=0)");
}

void PartyGearSetRole(bool host) {
    (void)host;  // the role is read live (NetLinkIsHost); only the per-peer state is reset
    if (!g_on) return;
    g_last = Packet{};
    g_sentMs = g_revision = g_editSeq = 0;
    g_forceSend = false;
    for (Theirs& t : g_theirs) t = Theirs{};
    for (Edit& e : g_queue) e = Edit{};
    g_queued = 0;
    g_logs = 0;
}

void PartyGearOnPeerRestart(unsigned playerId) {
    if (playerId < kPlayers) g_theirs[playerId] = Theirs{};
}

void PartyGearFrame() {
    if (!g_on) return;
    __try {
        if (Read<std::uintptr_t>(kTitleRows) || !Read<std::uint8_t>(kInField) || Read<std::uint8_t>(kOpenMenu) != 0xFF) return;
        ApplyQueued();
        Packet p{};
        if (!Capture(p)) return;
        const std::uint32_t now = NetLinkNowMs();
        const bool changed = !SameGear(p, g_last);
        if (!changed && !g_forceSend && g_sentMs && now - g_sentMs < kResendMs) return;
        const bool forced = g_forceSend;
        if (changed || forced) ++g_revision;
        g_forceSend = false;
        p.magic = kMagic;
        p.version = kVersion;
        p.build = NetLinkBuild();
        p.from = static_cast<std::uint8_t>(NetLinkPlayerId());
        p.type = kTypeState;
        p.revision = g_revision;
        g_last = p;
        g_sentMs = now;
        // A changed or forced state must arrive: one reliable broadcast. The periodic repeat of an unchanged state is
        // superseded by the revision and stays a datagram.
        if (changed || forced) ReliableBroadcast("gear", &p, sizeof(p));
        else NetLinkSendRaw(&p, sizeof(p));
        if (changed && g_logs++ < 10)
            LogLine("party gear: our equipment sent (revision %u, Keyblade %u)", g_revision,
                *reinterpret_cast<const std::uint16_t*>(p.record));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void PartyGearOnPacket(const char* buf, int n) {
    if (!g_on || n < 12) return;
    std::uint32_t magic = 0;
    std::uint16_t version = 0;
    std::memcpy(&magic, buf, 4);
    std::memcpy(&version, buf + 4, 2);
    if (magic != kMagic || version != kVersion) return;
    // Who really sent it (the envelope), not what the payload says: friend B must not pass an "edit from the host" that
    // changes friend A's equipment.
    const unsigned sender = NetLinkReceivePlayerId();
    if (n == static_cast<int>(sizeof(Edit))) {
        Edit e;
        std::memcpy(&e, buf, sizeof(e));
        // Only the host (player 1) changes another player's equipment; only ours is ours to change.
        if (e.type != kTypeEdit || e.build != NetLinkBuild() ||
            !sender_rules::EditAccepted(sender, e.from, e.to, NetLinkPlayerId(), NetLinkIsHost()))
            return;
        // No repeat check: the reliable channel delivers each edit once, not in order, and Apply refuses a stale `expected`.
        if (g_queued < static_cast<int>(sizeof(g_queue) / sizeof(g_queue[0]))) g_queue[g_queued++] = e;
        return;
    }
    if (n != static_cast<int>(sizeof(Packet))) return;
    Packet p;
    std::memcpy(&p, buf, sizeof(p));
    if (p.type != kTypeState || p.build != NetLinkBuild() || p.from >= kPlayers ||
        !sender_rules::ClaimsOwnId(sender, p.from, NetLinkPlayerId()))
        return;
    Theirs& t = g_theirs[p.from];
    const std::uint32_t now = NetLinkNowMs();
    if (t.have && peer_restart::StaleState(p.revision, t.p.revision, now - t.atMs)) return;
    if (!t.have || t.p.revision != p.revision)
        LogLine("party gear: player %u's equipment (revision %u, Keyblade %u)", p.from + 1u, p.revision,
            *reinterpret_cast<const std::uint16_t*>(p.record));
    t.have = true;
    t.p = p;
    t.atMs = now;
}

bool PartyGearOf(unsigned playerId, PartyGearView& out) {
    if (!g_on || playerId >= kPlayers || !g_theirs[playerId].have) return false;
    const Theirs& t = g_theirs[playerId];
    std::memcpy(out.record, t.p.record, sizeof(out.record));
    std::memcpy(out.formWeapons, t.p.formWeapons, sizeof(out.formWeapons));
    std::memcpy(out.shortcuts, t.p.shortcuts, sizeof(out.shortcuts));
    std::memcpy(out.stockCounts, t.p.stockCounts, sizeof(out.stockCounts));
    std::memcpy(out.stockFlags, t.p.stockFlags, sizeof(out.stockFlags));
    out.level = 0;
    out.revision = t.p.revision;
    out.ageMs = NetLinkNowMs() - t.atMs;
    return true;
}

// Test aid (debug command seqrestart): our edits count from 1 again, as in a game that restarted.
void PartyGearDebugRestart() {
    LogLine("party gear: debug: our edits count from 1 again (was %u)", g_editSeq);
    g_editSeq = 0;
}

// Test aid (debug command gearedit <player>): the host sends an edit of that player's accessory slot 0 that expects an
// item it doesn't hold (0xFFFF), so the other game logs the edit and refuses it: nothing changes.
void PartyGearDebugEdit(int playerId) {
    if (playerId < 1) playerId = 1;
    const bool sent = PartyGearRequestEdit(static_cast<unsigned>(playerId), PartyGearSlot::Accessory, 0, 0xFFFF, 0);
    LogLine("party gear: debug: a harmless edit for player %d %s", playerId + 1, sent ? "sent" : "not sent (host only)");
}

bool PartyGearRequestEdit(unsigned playerId, PartyGearSlot kind, int slot, std::uint16_t expected, std::uint16_t item) {
    if (!g_on || !NetLinkIsHost() || playerId == 0 || playerId >= kPlayers || slot < 0 || slot > 7 ||
        (kind == PartyGearSlot::FormWeapon && slot >= kGearForms))
        return false;
    Edit e{};
    e.magic = kMagic;
    e.version = kVersion;
    e.build = NetLinkBuild();
    e.from = static_cast<std::uint8_t>(NetLinkPlayerId());
    e.type = kTypeEdit;
    e.to = static_cast<std::uint8_t>(playerId);
    e.kind = static_cast<std::uint8_t>(kind);
    e.slot = static_cast<std::uint8_t>(slot);
    e.seq = ++g_editSeq;
    e.expected = expected;
    e.item = item;
    // Must-arrive: one reliable packet to that player (the peer on the two-player link).
    if (!ReliableSendNoted("gear-edit", PartyPlayersEnabled() ? static_cast<int>(playerId) : kReliablePeer, &e, sizeof(e))) return false;
    LogLine("party gear: our edit %u to player %u (slot kind %u #%d: %u -> %u)", e.seq, playerId + 1, e.kind, slot, expected, item);
    return true;
}

}  // namespace kh2coop
