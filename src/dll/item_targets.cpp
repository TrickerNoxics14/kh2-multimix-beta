// The other players in the command menu's item target list.
//
// The game: the command menu's build exe+0x3F29E0 (vtable+0x10, every frame) and the target page's own rebuild
// exe+0x3F3610 fill the item target page (menu+0x228: type 4 at +0, count at +0x10, entries of 0xC bytes from +0x14, the
// command id at entry+2) from party places 0-2 (exe+0x3D5C50: the player, then GetFriend(0) and GetFriend(1)). Each
// entry's actor goes to menu+0xB80 + 8*index, which has room for three (menu+0xB98 belongs to the next page). The execute
// step exe+0x3F22E0 (vtable+0x20) reads the chosen target from there on a type-4 page and runs exe+0x3B22D0(menu, the
// item's command record, target info of that actor). puppet.cpp's GetFriend(1) gives the Sora copy an empty party place
// only, so with two companions the copy would never show up.
//
// Here, after each build, every copy (the other players' Soras) that isn't listed yet gets an entry of its own, with the
// command the game uses for that character (exe+0x3E60F0 of its character type: "Sora"). In one of the first three places
// its actor goes where the game reads it; beyond them our execute hook runs the game's own type-4 step with that actor.
// The item then lands on the copy, and puppet.cpp (HookCmdExecute, HookItemApply) sends its heal to that player, as for a
// copy in a party place.

#include "item_targets.hpp"

#include <windows.h>

#include <cstdint>

#include "common.hpp"
#include "party_link.hpp"
#include "mickey_sync.hpp"
#include "party_players.hpp"
#include "puppet.hpp"

namespace kh2coop {
namespace {

constexpr std::uintptr_t kBuild = 0x3F29E0;
constexpr std::uint8_t kBuildBytes[] = {0x40, 0x57, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x8B, 0x91, 0xD8, 0x0B, 0x00, 0x00};
constexpr std::uintptr_t kRebuildTargets = 0x3F3610;
constexpr std::uint8_t kRebuildTargetsBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C,
                                                 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57};
constexpr std::uintptr_t kExecuteSelected = 0x3F22E0;
constexpr std::uint8_t kExecuteSelectedBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x74,
                                                  0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x40};
constexpr std::uintptr_t kAddEntry = 0x3B0F20;       // (page, command id, target info or 0, enabled) -> entry
constexpr std::uintptr_t kTargetCommand = 0x3E60F0;  // (character type) -> the target page's command for it
constexpr std::uintptr_t kCharType = 0x3B5B20;       // (actor) -> character type
constexpr std::uintptr_t kLive = 0x3BA720;           // (actor) -> in the actor list and not going
constexpr std::uintptr_t kCommandRecord = 0x3B68B0;  // (command id) -> command record
constexpr std::uintptr_t kTargetInit = 0x3BDA50;     // (target info): empty
constexpr std::uintptr_t kTargetSet = 0x3BEE60;      // (target info, actor, 0)
constexpr std::uintptr_t kExecute = 0x3B22D0;        // (menu, command record, target info); puppet.cpp hooks it
constexpr std::uintptr_t kTargetPage = 0x228, kPageCount = 0x10, kPageEntries = 0x14, kEntrySize = 0xC;
constexpr std::uintptr_t kTargetActors = 0xB80, kPageStack = 0x9A8, kPageSelected = 0x74;
constexpr std::uintptr_t kActorStats = 0x5C0, kActorFlags = 0x6C8;  // the game lists an actor with stats, flag 22 clear
constexpr int kTargetPageType = 4;
constexpr int kGameTargets = 3;  // places the game keeps an actor for
constexpr int kMaxTargets = 5;   // the player, two companions, two other players (three-player mode)
constexpr unsigned kMaxCopies = kPartyPlayerCount;  // peers that can have a copy here

using PFN_Build = void(__fastcall*)(std::uintptr_t);
using PFN_ExecuteSelected = std::uint64_t(__fastcall*)(std::uintptr_t);
PFN_Build g_realBuild = nullptr;
PFN_Build g_realRebuildTargets = nullptr;
PFN_ExecuteSelected g_realExecuteSelected = nullptr;

bool g_on = false;
std::uintptr_t g_extra[kMaxTargets] = {};  // our entries beyond the game's three places: their actors
std::uint16_t g_loggedRoom = 0xFFFF;

template <typename T>
T Fn(std::uintptr_t rva) { return reinterpret_cast<T>(GameBase() + rva); }

bool Listable(std::uintptr_t actor) {
    return actor && Fn<bool(__fastcall*)(std::uintptr_t)>(kLive)(actor) &&
           *reinterpret_cast<const std::uintptr_t*>(actor + kActorStats) != 0 &&
           !((*reinterpret_cast<const std::uint32_t*>(actor + kActorFlags) >> 22) & 1);
}

// Not a hidden copy: nobody is there to get the item.
int Copies(std::uintptr_t (&out)[kMaxCopies]) {
    int n = 0;
    const auto add = [&](std::uintptr_t a) { if (a && !ProxyCopyHidden(a)) out[n++] = a; };
    if (PartyPlayersEnabled())
        for (unsigned peer = 0; peer < kMaxCopies; ++peer) add(PartyPlayerForPeer(peer));
    else
        add(ProxyCloneActor());
    return n;
}

void AddCopies(std::uintptr_t menu) {
    __try {
        auto* page = reinterpret_cast<std::uint8_t*>(menu + kTargetPage);
        int& count = *reinterpret_cast<int*>(page + kPageCount);
        if (*reinterpret_cast<const int*>(page) != kTargetPageType || count < 1 || count >= kMaxTargets) return;
        std::uintptr_t copies[kMaxCopies] = {};
        const int n = Copies(copies);
        auto* actors = reinterpret_cast<std::uintptr_t*>(menu + kTargetActors);
        for (int c = 0; c < n && count < kMaxTargets; ++c) {
            const std::uintptr_t copy = copies[c];
            if (!Listable(copy)) continue;
            bool listed = false;
            for (int i = 0; i < count && !listed; ++i) listed = (i < kGameTargets ? actors[i] : g_extra[i]) == copy;
            if (listed) continue;
            const int index = count;
            const auto command = Fn<std::uint16_t(__fastcall*)(int)>(kTargetCommand)(
                Fn<int(__fastcall*)(std::uintptr_t)>(kCharType)(copy));
            Fn<std::uintptr_t(__fastcall*)(void*, unsigned, std::uintptr_t, unsigned)>(kAddEntry)(page, command, 0, 1);
            if (count != index + 1) return;  // the game refused the entry
            if (index < kGameTargets) actors[index] = copy;
            else g_extra[index] = copy;
            const std::uint16_t room = *reinterpret_cast<const std::uint16_t*>(GameBase() + 0x717008);
            if (room != g_loggedRoom) {
                g_loggedRoom = room;
                LogLine("item targets: the other player's Sora is target %d of %d (command %#x)%s", index + 1, count,
                    command, index < kGameTargets ? "" : " (beyond the game's three: our execute step)");
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void __fastcall HookBuild(std::uintptr_t menu) {
    g_realBuild(menu);
    AddCopies(menu);
}

void __fastcall HookRebuildTargets(std::uintptr_t menu) {
    g_realRebuildTargets(menu);
    AddCopies(menu);
}

std::uint64_t __fastcall HookExecuteSelected(std::uintptr_t menu) {
    __try {
        const auto stack = *reinterpret_cast<const std::uintptr_t*>(menu + kPageStack);
        const auto page = stack ? *reinterpret_cast<const std::uintptr_t*>(stack) : 0;
        if (page && *reinterpret_cast<const int*>(page) == kTargetPageType) {
            const int index = *reinterpret_cast<const int*>(page + kPageSelected);
            const int count = *reinterpret_cast<const int*>(page + kPageCount);
            if (index >= kGameTargets && index < kMaxTargets && index < count && Listable(g_extra[index])) {
                // The game's type-4 step with our actor: the item is the previous page's chosen entry.
                const auto previous = *reinterpret_cast<const std::uintptr_t*>(stack - 8);
                const int chosen = *reinterpret_cast<const int*>(previous + kPageSelected);
                const auto commandId = *reinterpret_cast<const std::uint16_t*>(previous + kPageEntries + 2 +
                                                                              chosen * kEntrySize);
                const auto record = Fn<std::uintptr_t(__fastcall*)(unsigned)>(kCommandRecord)(commandId);
                std::uint32_t info[8] = {};
                Fn<void(__fastcall*)(void*)>(kTargetInit)(info);
                Fn<void(__fastcall*)(void*, std::uintptr_t, int)>(kTargetSet)(info, g_extra[index], 0);
                LogLine("item targets: command %#x on the other player's Sora (target %d)", commandId, index + 1);
                return Fn<std::uint64_t(__fastcall*)(std::uintptr_t, std::uintptr_t, void*)>(kExecute)(menu, record,
                                                                                                    info);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return g_realExecuteSelected(menu);
}

}  // namespace

void ItemTargetsMenuBuilt(std::uintptr_t menu) {
    if (g_on) AddCopies(menu);
}

void ItemTargetsInit() {
    // Mickey sync hooks the build too (one hook per function): its hook calls ItemTargetsMenuBuilt.
    const bool shared = RescueShareHooksMenuBuild();
    const bool ok =
        (shared || InstallHook(kBuild, kBuildBytes, sizeof(kBuildBytes), reinterpret_cast<void*>(HookBuild),
                                reinterpret_cast<void**>(&g_realBuild), "command menu build (item targets)")) &&
        InstallHook(kRebuildTargets, kRebuildTargetsBytes, sizeof(kRebuildTargetsBytes),
                     reinterpret_cast<void*>(HookRebuildTargets), reinterpret_cast<void**>(&g_realRebuildTargets),
                     "item target page rebuild") &&
        InstallHook(kExecuteSelected, kExecuteSelectedBytes, sizeof(kExecuteSelectedBytes),
                     reinterpret_cast<void*>(HookExecuteSelected), reinterpret_cast<void**>(&g_realExecuteSelected),
                     "command menu execute (item targets)");
    g_on = ok;
    LogLine("item targets: %s%s", ok ? "on (the other players' Soras are in the item target list)" : "hooks failed",
        ok && shared ? "; the build step through mickey sync's hook" : "");
}

}  // namespace kh2coop
