// Host-side healing support for the second player's Sora stand-in ("the copy").
//
// The party AI companions on the host decide whom to heal through a per-actor "needs help" pointer. While a remote
// player is low on HP or knocked down, we point that field at the copy actor that represents them. With more than
// two players the copy of the most needy player is chosen, whichever seat they sit in.
// Cure spells and HP items aimed at the copy are forwarded to the real player by puppet.cpp, which reports each one
// through the notification functions at the bottom of this file. This module never sends packets itself.

#include <windows.h>

#include <cstdint>

#include "ally_leads.hpp"
#include "avatar_link.hpp"
#include "common.hpp"
#include "companion_heal.hpp"
#include "party_players.hpp"
#include "puppet.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

// ---- addresses, offsets and layouts of the game --------------------------------------------------------------
constexpr std::uintptr_t kHookTargetRva = 0x1B3A30;
constexpr std::uint8_t kHookExpectedBytes[11] = {0x4C, 0x8B, 0xDC, 0x56, 0x48, 0x81, 0xEC, 0xA0, 0x00, 0x00, 0x00};

constexpr std::uintptr_t kPartyArrayRva = 0xAD6A18;   // three 64-bit actor pointers: player, ally 1, ally 2
constexpr std::uintptr_t kHandleTableRva = 0x2B0D720; // one 64-bit base per handle bucket
constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;  // 16-bit room number
constexpr std::uintptr_t kCureActionRva = 0x1CC1A0;   // code address stored in a Cure action record
constexpr std::uintptr_t kItemActionRva = 0x1CC970;   // code address stored in an HP item action record

constexpr std::uintptr_t kNeedsHelpRva = 0x3C1D30;    // (stats): a quarter of the HP or less
constexpr std::uintptr_t kActorStats = 0x5C0;         // actor: its numbers
constexpr std::uintptr_t kActorHelpPtr = 0xF78;       // actor: who this ally believes needs help
constexpr std::uintptr_t kActorActionPtr = 0xEE8;     // actor: the action record it just chose
constexpr std::uintptr_t kActorTargetHandle = 0xBF8;  // actor: 32-bit handle of that action's target
constexpr std::uintptr_t kActorObjectRow = 0x918;     // actor: pointer to its object table row
constexpr std::uintptr_t kActionCodeField = 8;        // action record: code address
constexpr std::uintptr_t kRowNameField = 8;           // object row: model name text

// ---- tuning values ---------------------------------------------------------------------------------------------
constexpr std::uint64_t kCooldownAfterForwardMs = 1500;  // stay quiet this long after a heal was forwarded
constexpr std::uint64_t kItemMatchMs = 4000;             // an item choice stays claimable this long
constexpr std::uint32_t kMaxLogsPerRoom = 60;
constexpr std::uint64_t kSummaryIntervalMs = 30000;
constexpr int kNeedHelpFraction = 4;  // help starts at max HP / 4

using HealPickFn = std::uint64_t(__fastcall*)(std::uintptr_t);

// ---- module state ----------------------------------------------------------------------------------------------
// An HP item an ally chose for a copy, waiting for puppet.cpp to claim it.
struct ClaimableItem {
    std::uintptr_t ally;
    std::uint64_t stamp;
    int player;  // owner of the copy (-1: the single copy of a two-player game)
};

// What we last did for one ally in the current room.
struct CompanionNote {
    std::uintptr_t ally;
    std::uintptr_t target;  // copy its help pointer was aimed at (0: left alone)
    int player;
    std::uintptr_t lastAction;
};

// A copy that qualifies for help, with its owner and health.
struct Candidate {
    std::uintptr_t actor = 0;
    int player = -1;
    PeerPose health{};
};

HealPickFn s_realPick = nullptr;
bool s_installed = false;  // hook placed (only done once, whatever the role)
bool s_active = false;     // installed and running as host
std::uint64_t s_forwardStamp = 0;
ClaimableItem s_claimable[2] = {};
CompanionNote s_notes[2] = {};
std::uint32_t s_roomTag = 0;
std::uint32_t s_logCount = 0;
std::uint32_t s_cntNeeded = 0;
std::uint32_t s_cntCure = 0;
std::uint32_t s_cntItem = 0;
std::uint32_t s_cntClaimed = 0;
std::uint32_t s_cntForwarded = 0;
std::uint64_t s_summaryStamp = 0;

// ---- memory helpers --------------------------------------------------------------------------------------------
template <typename T>
T ReadAt(std::uintptr_t where) {
    return *reinterpret_cast<const volatile T*>(where);
}

// Turns a game object handle into the actor address, or 0 if it is not a live handle.
std::uintptr_t ActorFromHandle(std::uint32_t handle) {
    if ((handle & 0x80000000u) == 0) return 0;
    const std::uint32_t bucket = (handle >> 25) & 0x3Fu;
    const std::uint64_t base = ReadAt<std::uint64_t>(GameBase() + kHandleTableRva + bucket * 8u);
    if (base == 0 || base == ~std::uint64_t(0)) return 0;
    return static_cast<std::uintptr_t>(base | (handle & 0x1FFFFFFu));
}

const char* ActorModelName(std::uintptr_t actor) {
    std::uintptr_t row = 0;
    if (actor != 0) row = ReadAt<std::uintptr_t>(actor + kActorObjectRow);
    if (!IsObjectEntry(row)) return "?";
    return reinterpret_cast<const char*>(row + kRowNameField);
}

// Finds (or claims) the note of this ally. A change of room wipes all notes and the log budget.
CompanionNote* NoteOf(std::uintptr_t ally) {
    const std::uint32_t tag = 0x10000u | ReadAt<std::uint16_t>(GameBase() + kNow);
    if (tag != s_roomTag) {
        s_roomTag = tag;
        s_logCount = 0;
        s_notes[0] = CompanionNote{};
        s_notes[1] = CompanionNote{};
    }
    CompanionNote* freeSlot = nullptr;
    for (int i = 0; i < 2; ++i) {
        if (s_notes[i].ally == ally) return &s_notes[i];
    }
    for (int i = 0; i < 2; ++i) {
        if (s_notes[i].ally == 0) {
            freeSlot = &s_notes[i];
            break;
        }
    }
    if (freeSlot) *freeSlot = CompanionNote{ally, 0, -1, 0};
    return freeSlot;
}

// ---- choosing whom to help -------------------------------------------------------------------------------------
bool NeedsHelp(const PeerPose& hp) {
    if (hp.downed) return true;
    return hp.hp <= hp.maxHp / kNeedHelpFraction;
}

// True when `a` is in worse shape than the current best `b`: downed beats not downed, then the smaller HP ratio.
bool WorseOff(const PeerPose& a, const PeerPose& b) {
    if (a.downed != b.downed) return a.downed && !b.downed;
    return static_cast<long long>(a.hp) * b.maxHp < static_cast<long long>(b.hp) * a.maxHp;
}

// Offers one copy to the running best; ignored when it does not qualify.
void OfferCopy(std::uintptr_t partyArray, Candidate& best, std::uintptr_t actor, int player, const PeerPose& health) {
    if (actor == 0 || ProxyCopyHidden(actor)) return;  // hidden: the player is in another room
    if (health.maxHp <= 0 || health.gettingUp) return;
    if (!NeedsHelp(health)) return;
    // Copies that already occupy an ally seat are not ours to redirect.
    if (ReadAt<std::uintptr_t>(partyArray + 8) == actor) return;
    if (ReadAt<std::uintptr_t>(partyArray + 16) == actor) return;
    if (best.actor == 0 || WorseOff(health, best.health)) {
        best.actor = actor;
        best.player = player;
        best.health = health;
    }
}

bool FindNeediestCopy(std::uintptr_t partyArray, Candidate& best) {
    PeerPose health{};
    if (NetLinkPeerNow(health)) {
        const int owner = PartyPlayersEnabled() ? PartyPlayersCanonicalPeer() : -1;
        OfferCopy(partyArray, best, ProxyCloneActor(), owner, health);
    }
    if (PartyPlayersEnabled()) {
        const unsigned count = PartyPlayersExtraCount();
        for (unsigned idx = 0; idx < count; ++idx) {
            const int player = PartyPlayersExtraPeer(idx);
            if (player < 0) continue;
            PeerPose other{};
            if (!NetLinkPlayerNow(static_cast<unsigned>(player), other)) continue;
            OfferCopy(partyArray, best, PartyPlayerForPeer(static_cast<unsigned>(player)), player, other);
        }
    }
    return best.actor != 0;
}

// The game's own test (a quarter of the HP or less), on the player's numbers.
bool OwnSoraNeedsHelp(std::uintptr_t player) {
    const std::uintptr_t stats = ReadAt<std::uintptr_t>(player + kActorStats);
    return stats != 0 && reinterpret_cast<bool(__fastcall*)(std::uintptr_t)>(GameBase() + kNeedsHelpRva)(stats);
}

// ---- before and after the game's own pick ----------------------------------------------------------------------
void PrepareHelpPointer(std::uintptr_t ally) {
    CompanionNote* note = NoteOf(ally);
    if (note == nullptr) return;

    if (note->target == 0) note->lastAction = 0;

    const std::uintptr_t partyArray = GameBase() + kPartyArrayRva;
    const std::uintptr_t player = ReadAt<std::uintptr_t>(GameBase() + ::kh2coop::offsets::kPlayer);
    // An ally that goes with a friend looks after that friend first; our own Sora is still one of those it heals.
    if (player != 0 && AllyLeadsAway(ally) && OwnSoraNeedsHelp(player)) {
        *reinterpret_cast<std::uintptr_t*>(ally + kActorHelpPtr) = player;
    }
    const std::uintptr_t helpBefore = ReadAt<std::uintptr_t>(ally + kActorHelpPtr);

    Candidate best{};
    bool redirected = false;
    if (player != 0 && helpBefore != player && GetTickCount64() - s_forwardStamp >= kCooldownAfterForwardMs) {
        redirected = FindNeediestCopy(partyArray, best);
    }

    if (redirected) {
        *reinterpret_cast<std::uintptr_t*>(ally + kActorHelpPtr) = best.actor;
        if (note->target != best.actor) {
            ++s_cntNeeded;
            if (s_logCount < kMaxLogsPerRoom) {
                ++s_logCount;
                const char* previous = "the other companion to help";
                if (helpBefore == 0) {
                    previous = "nobody to help";
                } else if (helpBefore == ally) {
                    previous = "itself to help";
                }
                LogLine("companion heal: %s looks after player %d's Sora copy (their HP %d/%d%s; it had %s)",
                    ActorModelName(ally), best.player + 1, best.health.hp, best.health.maxHp,
                    best.health.downed ? ", down" : "", previous);
            }
        }
    }
    note->target = redirected ? best.actor : 0;
    note->player = redirected ? best.player : -1;
}

void StoreClaimableItem(std::uintptr_t ally, std::uint64_t stamp, int player) {
    for (ClaimableItem& entry : s_claimable) {
        const bool reusable = entry.ally == 0 || stamp - entry.stamp > kItemMatchMs;
        if (entry.ally == ally || reusable) {
            entry.ally = ally;
            entry.stamp = stamp;
            entry.player = player;
            return;
        }
    }
}

void ResolveCompanionChoice(std::uintptr_t ally, bool chose) {
    CompanionNote* note = NoteOf(ally);
    if (note == nullptr || note->target == 0) return;
    const std::uintptr_t copy = note->target;

    std::uintptr_t record = 0;
    std::uintptr_t code = 0;
    if (chose) {
        record = ReadAt<std::uintptr_t>(ally + kActorActionPtr);
        if (record != 0) code = ReadAt<std::uintptr_t>(record + kActionCodeField) - GameBase();
    }
    const std::uintptr_t aimedAt = ActorFromHandle(ReadAt<std::uint32_t>(ally + kActorTargetHandle));
    const bool itemForCopy = aimedAt == copy && code == kItemActionRva;

    if (itemForCopy) StoreClaimableItem(ally, GetTickCount64(), note->player);

    const bool isNew = record != note->lastAction;
    note->lastAction = record;
    if (record == 0 || !isNew) return;

    if (itemForCopy) ++s_cntItem;
    if (code == kCureActionRva) ++s_cntCure;

    if (s_logCount >= kMaxLogsPerRoom) return;
    ++s_logCount;
    const char* kind = "another action";
    if (code == kCureActionRva) {
        kind = "Cure";
    } else if (code == kItemActionRva) {
        kind = "an HP item";
    }
    const char* victim = "none";
    if (aimedAt == copy) {
        victim = "the copy";
    } else if (aimedAt != 0) {
        victim = ActorModelName(aimedAt);
    }
    LogLine("companion heal: %s picks %s for player %d's Sora copy (target %s)", ActorModelName(ally), kind,
        note->player + 1, victim);
}

void LogSummaryIfDue() {
    const std::uint64_t now = GetTickCount64();
    if (now - s_summaryStamp < kSummaryIntervalMs) return;
    if (s_cntNeeded == 0 && s_cntForwarded == 0) return;
    s_summaryStamp = now;
    LogLine("companion heal: so far %u times the copy needed help, %u Cures and %u HP items picked for it, "
        "%u items landed on it, %u heals sent to the other player",
        s_cntNeeded, s_cntCure, s_cntItem, s_cntClaimed, s_cntForwarded);
}

// Exception-guarded entry points (a function with __try must not hold objects that need destructors).
void GuardPrepare(std::uintptr_t ally) {
    __try {
        PrepareHelpPointer(ally);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void GuardInspect(std::uintptr_t ally, bool chose) {
    __try {
        ResolveCompanionChoice(ally, chose);
        LogSummaryIfDue();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

bool HookIsLive(std::uintptr_t ally) {
    return s_active && ally != 0 && CoopOn();
}

std::uint64_t __fastcall HealPickDetour(std::uintptr_t ally) {
    if (HookIsLive(ally)) GuardPrepare(ally);
    const std::uint64_t ret = s_realPick(ally);
    if (HookIsLive(ally)) GuardInspect(ally, (ret & 0xFF) != 0);
    return ret;
}

}  // namespace

void AllyHealInit(bool host) {
    const bool placed = InstallHook(kHookTargetRva, kHookExpectedBytes, sizeof(kHookExpectedBytes),
                                     reinterpret_cast<void*>(&HealPickDetour), reinterpret_cast<void**>(&s_realPick),
                                     "companions' heal pick (the Sora copy too)");
    if (!placed) {
        LogLine("companion heal: off (the function's bytes differ on this build)");
        return;
    }
    s_installed = true;
    AllyHealSetRole(host);
    if (s_active)
        LogLine("companion heal: on (our companions heal the other player's Sora copy when they're at a quarter HP or down)");
}

void AllyHealSetRole(bool host) {
    if (!s_installed) return;
    // Only the host runs the redirect; a guest's companions are left alone.
    s_active = host;
    s_forwardStamp = 0;
    for (ClaimableItem& entry : s_claimable) entry = ClaimableItem{};
    for (CompanionNote& note : s_notes) note = CompanionNote{};
    s_roomTag = 0;
}

bool AllyHealItemForCopy(std::uintptr_t user, int* peer) {
    if (peer) *peer = -1;
    if (!s_active || user == 0) return false;
    const std::uint64_t now = GetTickCount64();
    for (ClaimableItem& entry : s_claimable) {
        if (entry.ally != user || now - entry.stamp > kItemMatchMs) continue;
        if (peer) *peer = entry.player;
        entry = ClaimableItem{};
        ++s_cntClaimed;
        return true;
    }
    return false;
}

bool AllyHealItemIsForCopy(std::uintptr_t user, int* peer) {
    if (!s_active || user == 0) return false;
    const std::uint64_t now = GetTickCount64();
    for (const ClaimableItem& entry : s_claimable) {
        if (entry.ally != user || now - entry.stamp > kItemMatchMs) continue;
        *peer = entry.player;
        return true;
    }
    return false;
}

void AllyHealSentToCopy() {
    s_forwardStamp = GetTickCount64();
    ++s_cntForwarded;
}

}  // namespace kh2coop
