#pragma once
// The pure rules of the open beta's session cap (no game code).
// SessionPlayerCap() is 3 in the beta build (KH2COOP_BETA, a build-time switch) and 6 otherwise.
// It is the HOST's cap: a beta player who joins a full version's party plays in it with up to 6.
// envLowerTo can only LOWER it (the DLL passes 0); it never raises it.
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "capability_rules.hpp"

namespace kh2coop::session_cap {

// The edition encoding (capability_rules.hpp): -1 unknown, 0 full, 1 beta. EditionMayBeBeta(e) is
// e != kEditionFull, so an unknown edition counts as maybe beta and only a known full build is full.
using capability::kEditionUnknown;
using capability::kEditionFull;
using capability::kEditionBeta;
using capability::EditionFromWire;
using capability::EditionMayBeBeta;

constexpr unsigned kMaxPlayers = 6;  // = kPartyPlayerCount (party_link.hpp): the per-player arrays are this big
constexpr unsigned kBetaPlayers = 3;  // the host and up to two friends
// A two-player link (the host picked 2) on UDP follows its partner: a packet from another address is dropped until the partner has
// been quiet this long (then the new sender may take over, as after a real reconnect).
constexpr unsigned long long kPartnerQuietMs = 8000;

constexpr unsigned SessionPlayerCap(bool betaBuild, unsigned envLowerTo) {
    unsigned cap = betaBuild ? kBetaPlayers : kMaxPlayers;
    if (envLowerTo != 0 && envLowerTo < cap) cap = envLowerTo;
    return cap < 2 ? 2 : cap;
}

// The host's wish (menu row, ini, env) cut to the cap; never below a two-player session.
constexpr unsigned ClampHostPlayers(unsigned requested, unsigned cap) {
    const unsigned n = requested > cap ? cap : requested;
    return n < 2 ? 2 : n;
}

// The party's limit is how many may be in it; the host can change it while the party plays. Its tables have room for at least
// kPartyRoom players and for everyone who is in it (`mask`, a bit per player id), and never get smaller (`before`).
constexpr unsigned kPartyRoom = 3;
constexpr unsigned PartyRoom(unsigned limit, unsigned mask, unsigned before) {
    unsigned room = limit < kPartyRoom ? kPartyRoom : limit > kMaxPlayers ? kMaxPlayers : limit;
    for (unsigned id = 0; id < kMaxPlayers; ++id)
        if (((mask >> id) & 1u) && id + 1 > room) room = id + 1;
    return room < before ? before : room;
}
// The limits a host can pick now: up to its cap, never below the players it has (`taken`: with itself and the kept places).
constexpr unsigned LowestLimit(unsigned taken, unsigned cap) { return taken < 2 ? 2 : taken > cap ? cap : taken; }
constexpr unsigned LimitFor(unsigned wish, unsigned taken, unsigned cap) {
    const unsigned low = LowestLimit(taken, cap), n = ClampHostPlayers(wish, cap);
    return n < low ? low : n;
}

// The next choice when a menu row is pressed: one more, after the cap the lowest again.
constexpr unsigned NextPlayerCount(unsigned players, unsigned cap, unsigned low = 2) { return players >= cap || players < low ? low : players + 1; }

// A new member may join while fewer than `cap` are alive (the host counts).
constexpr bool JoinAllowed(unsigned aliveMembersIncludingHost, unsigned cap) { return aliveMembersIncludingHost < cap; }

// A friend takes a host's welcome into a party of 2 to 6. A beta friend (cap 3) takes one above its own cap only when the
// host is a full build; a beta host's party is within the cap.
constexpr bool WelcomeCountOk(unsigned count, unsigned cap, bool hostIsFull) {
    return count >= 2 && count <= kMaxPlayers && (hostIsFull || count <= cap);
}

// A saved KH2COOP_PLAYERS above the cap (a 4-6 player build leaves PLAYERS=4..6 in the ini) is cut to the cap, never
// refused: a refusal would end NetLinkInit before any role, leaving the whole ONLINE feature dead (0 = not set).
constexpr unsigned EnvPlayersEffective(unsigned count, unsigned cap) { return count > cap ? cap : count; }
constexpr bool EnvPlayersCut(unsigned count, unsigned cap) { return count > cap; }
// A friend's KH2COOP_PLAYER_ID wish that the cut party has no place for is dropped (0 = no wish; the host picks), not an error.
constexpr unsigned PlayerIdWishEffective(unsigned wish, unsigned effectiveCount) { return wish < effectiveCount ? wish : 0; }

// The source lock belongs to the plain two-player link, in both builds; a party of 3 has its own members and is not locked.
constexpr bool SourceLockApplies(bool partyEnabled) { return !partyEnabled; }

// A test command (magic "KH2D") that DebugCommandAllowed takes (debug commands on, sent from this PC) is not a link
// packet: the lock never drops it. Test tools send from ephemeral 127.0.0.1 ports, which the lock would take for a
// third PC. Everything else is checked.
constexpr bool SourceLockSkips(bool testCommand, bool testCommandAllowed) { return testCommand && testCommandAllowed; }

// The beta has no playable Riku (the body "riku" and his skin "riku_sora") and no dual-wield Roxas ("roxas_dual"): the
// beta zip does not hold their files. Matching is by whole id (characters.inc), never by prefix.
constexpr bool SameId(const char* a, const char* b) {
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}
constexpr bool BetaLookRemoved(const char* id) {
    return SameId(id, "riku") || SameId(id, "riku_sora") || SameId(id, "roxas_dual");
}
// A full player's look the beta has no files for is shown to a beta as the nearest look it has
// (a stand-in): Riku and his skin as Sora, the dual-wield Roxas as Roxas. Whole-id match; any other id comes back unchanged.
constexpr const char* StandInId(const char* id) {
    return (SameId(id, "riku") || SameId(id, "riku_sora")) ? "sora" : SameId(id, "roxas_dual") ? "roxas" : id;
}
// A look the pickers may offer / a stored CHARACTER may keep: everything in the normal build, all but the removed ones in the beta.
constexpr bool LookOffered(bool betaBuild, const char* id) { return !betaBuild || !BetaLookRemoved(id); }

// The beta has no Invincible. Rule indexes are party_rules.hpp's PartyRule (the wire keeps its 3 values, the beta's
// Invincible is always 0): its feature, its Party Rules row and its Game Mods row are gone, and a stored setting that
// turns it on is ignored with one log line.
constexpr int kRuleInvincible = 1;
constexpr bool PartyRuleOffered(bool betaBuild, int ruleIndex) { return !(betaBuild && ruleIndex == kRuleInvincible); }
constexpr int PartyRuleEffective(bool betaBuild, int ruleIndex, int value) { return PartyRuleOffered(betaBuild, ruleIndex) ? value : 0; }
constexpr bool InvincibleStoredDropped(bool betaBuild, int storedValue) { return betaBuild && storedValue != 0; }

// The beta zip holds none of Endless Void's files, so no grant and no combo hooks there; the guard for an item without a
// row is installed in every build.
constexpr bool EndlessVoidOffered(bool betaBuild) { return !betaBuild; }

// A beta player's game has no item 602, so while one is here every full game puts Endless Void away. It goes at once and
// comes back only after nobody has been beta for a while: a short drop must not swap twice.
constexpr std::uint64_t kBetaGoneMs = 8000;
struct EndlessVoidAwayState {
    bool away = false;
    std::uint64_t betaSeenMs = 0;
    constexpr bool Update(bool betaHere, std::uint64_t nowMs) {
        if (betaHere) {
            away = true;
            betaSeenMs = nowMs;
        } else if (away && nowMs - betaSeenMs >= kBetaGoneMs) {
            away = false;
        }
        return away;
    }
};

// What happens to a weapon word that got the stand-in in Endless Void's place. TakeSpare: the player changed the Keyblade
// meanwhile, so the game put a stand-in into the bag that never came out of it.
enum class StandIn { Wait, GiveBack, Forget, TakeSpare };
constexpr StandIn StandInStep(bool away, std::uint16_t worn, std::uint16_t item, std::uint16_t standIn) {
    if (worn == standIn) return away ? StandIn::Wait : StandIn::GiveBack;
    if (worn == item) return away ? StandIn::Wait : StandIn::Forget;
    return StandIn::TakeSpare;
}

// The player's own word where the stand-in is worn for a put-away Endless Void: what is kept, and what counts as worn.
constexpr std::uint16_t OwnWord(bool putAway, std::uint16_t worn, std::uint16_t item, std::uint16_t standIn) {
    return putAway && worn == standIn ? item : worn;
}

// A weapon word after a look change dressed it from the bag; `kept` is the new look's. PutAway: it wears Endless Void while
// that is away: the word's Keyblade goes back to the bag and it gets the stand-in. Real: it wears a stand-in of its own
// where a put-away one sits: that one has to come out of the bag.
enum class LookWord { Keep, PutAway, Real };
constexpr LookWord LookWordStep(bool away, bool putAway, std::uint16_t kept, std::uint16_t worn, std::uint16_t item,
                                std::uint16_t standIn) {
    const bool standing = putAway && worn == standIn;
    if (away && kept == item) return standing || worn == item ? LookWord::Keep : LookWord::PutAway;
    return standing && kept == standIn ? LookWord::Real : LookWord::Keep;
}

// The sidecar entry for the save just read, the newest first (nullptr: none): the same slot and the same gear. A slot
// written since dropped its entry then, so a match stays good for every later load of that save.
template <typename Entry>
constexpr const Entry* SavedPlaces(const Entry* entries, std::size_t count, std::uint32_t key, std::uint32_t slot) {
    for (std::size_t i = count; slot && i-- > 0;)
        if (entries[i].key == key && entries[i].slot == slot) return &entries[i];
    return nullptr;
}

// A save just read gets its places back: `item` goes over each noted weapon word that still holds `standIn`.
inline unsigned PutPlacesBack(std::uint8_t* save, std::size_t size, const std::uint16_t* offsets, std::size_t count,
                              std::uint16_t item, std::uint16_t standIn) {
    unsigned back = 0;
    for (std::size_t i = 0; i < count; ++i) {
        std::uint16_t word = 0;
        if (offsets[i] + sizeof(word) > size) continue;
        std::memcpy(&word, save + offsets[i], sizeof(word));
        if (word != standIn) continue;
        std::memcpy(save + offsets[i], &item, sizeof(item));
        ++back;
    }
    return back;
}

// Auto Atlantica is on by default in both builds (the DLL rule, the personal ini the DLL writes, the menus).
constexpr int kAutoAtlanticaDefault = 1;

// The stock cells only a full build owns (Endless Void's cell 312;
// the full build's merged 03system holds item 602 there). Item 603 (its ability row, ABILITY_BIT 199) has no stock cell of its own: the row is a
// copy of the ability template whose +0x12 cell is 0 like every ability row (the stock table counts no abilities). Its ability bit 199 is
// cleared by the existing save scrub (party_save.cpp EndlessVoidScrubSave); a beta never gets the row's files.
constexpr unsigned kFullOnlyStockCells[] = {312};
constexpr unsigned kFullOnlyStockCellCount = sizeof(kFullOnlyStockCells) / sizeof(kFullOnlyStockCells[0]);
constexpr bool IsFullOnlyStockCell(unsigned cell) {
    for (unsigned i = 0; i < kFullOnlyStockCellCount; ++i)
        if (kFullOnlyStockCells[i] == cell) return true;
    return false;
}
// A shared stock cell is shared unless it is full-only and either side is a beta (a beta never holds, shows or saves it).
// `fullOnlyAway`: this game has put its Endless Void away, so emptying that cell is never sent as a use.
constexpr bool StockCellShared(bool selfBeta, bool otherBeta, unsigned cell) {
    return !(IsFullOnlyStockCell(cell) && (selfBeta || otherBeta));
}
// The host's snapshot marks a full-only cell it does not share, so a friend never has to guess from its own party mask: the
// host updates that mask up to 2 s after the host's own, and a 0 taken in that window wiped the friend's count.
constexpr std::uint8_t kStockNotShared = 0xFF;  // never a real count (they stop at 99)
constexpr std::uint8_t StockWireCount(bool shared, std::uint8_t count) { return shared ? count : kStockNotShared; }
constexpr bool StockFriendShares(bool selfBeta, unsigned cell, std::uint8_t hostCount, bool fullOnlyAway = false) {
    return !IsFullOnlyStockCell(cell) || (!selfBeta && !fullOnlyAway && hostCount != kStockNotShared);
}

// Crossplay: every player is told of a mixed party once, when it turns out mixed and again at each later join. The masks
// are by player id: who is here, and who of them is known to play the full and the beta build.
struct MixedPartyNotice {
    unsigned told = 0;
    constexpr bool Step(unsigned present, unsigned full, unsigned beta) {
        told &= present;
        if (!(present & full) || !(present & beta) || !(present & ~told)) return false;
        told = present;
        return true;
    }
    constexpr void Forget(unsigned id) { told &= ~(1u << id); }  // another game took that slot
};

// The two editions ship different file lists, so install ids are only comparable within one edition.
constexpr bool InstallIdsComparable(bool selfBeta, int peerEdition) { return peerEdition == (selfBeta ? kEditionBeta : kEditionFull); }

// An item out of a kept file may be one this game has no row or files for (the full version's, written on this PC). It
// is never put on: the game's lookups have no null check. 0 (nothing worn) always may.
template <class Usable>
constexpr bool MayPutOn(std::uint16_t item, Usable usable) {
    return item == 0 || usable(item);
}

// Another player's equipment as this game can show it. The sheet build and the menu look items up with no null check, so one
// with no row here (the other edition's Keyblade) shows as `standIn` in a weapon word and as nothing in armor / accessory.
// `record` is his 0x114-byte character record: weapon words +0 and +2, eight armor and eight accessory words from +0x14.
template <class Usable>
inline void ShowableGear(std::uint8_t* record, std::uint16_t* forms, std::size_t formCount, std::uint16_t standIn, Usable usable) {
    auto word = [&](std::size_t at, std::uint16_t instead) {
        std::uint16_t item = 0;
        std::memcpy(&item, record + at, sizeof(item));
        if (item && !usable(item)) std::memcpy(record + at, &instead, sizeof(instead));
    };
    word(0, standIn);
    word(2, standIn);
    for (std::size_t at = 0x14; at < 0x34; at += 2) word(at, 0);
    for (std::size_t k = 0; k < formCount; ++k)
        if (forms[k] && !usable(forms[k])) forms[k] = standIn;
}

}  // namespace kh2coop::session_cap
