// A save point heals the whole party. The game refills its own party at a save point (+1 HP about every 30 ms), but
// the other players are healed there only if they stand in it in their own game. So while our player stands at a save point
// (the game offers its Save command 0x37 in our command menu: only inside the circle and out of battle), every other
// player is healed in their own game: a "KH2R" heal with source 3 (puppet.cpp ProxyOnPeerHeal) on arrival and every 5 s
// while we stay. There it fills HP to the maximum through the game's own stat change and MP to its maximum unless it is
// recharging (MP 0: the game's MP Charge runs its own course).
// The Drive gauge: our own save point fills our gauge one bar every 0.3 s while we stand in it (co-op on or off, as the
// game's own HP refill); another player's save point heal fills it at once in our game (puppet.cpp ApplyOnePeerHeal). The
// gauge is the party slot's stat block (exe+0x2A23598) +0x1B0 points / +0x1B1 bars now / +0x1B2 bars max; left alone
// during a Drive Form (form byte exe+0x9ACDD4 != 0: the gauge is then the form's time) and with no gauge yet (max 0: the
// prologue's Roxas).

#include "save_heal.hpp"

#include "avatar_link.hpp"
#include "common.hpp"
#include "party_players.hpp"

#include <windows.h>

#include <cstdint>
#include "offsets.hpp"

namespace kh2coop {
namespace {
constexpr std::uintptr_t kCommandMenu = 0x2A10620;  // YS::FIELD_COMMAND, our player's command menu
constexpr std::uintptr_t kOfferedCommand = 0xB42;   // u16: the reaction command it offers now (0 = none)
constexpr std::uint16_t kSaveCommand = 0x37;        // the save point's Save
constexpr std::uintptr_t kAntiInBattle = ::kh2coop::offsets::kAntiInBattle;       // u32: 1 while enemies are around
constexpr std::uint64_t kRepeatMs = 5000;
constexpr int kHealSavePoint = 3;                   // puppet.cpp's heal sources: 1 Cure, 2 item, 3 save point
constexpr std::uintptr_t kStatSlot = 0x2A23598;     // our party slot's stat block
constexpr std::uintptr_t kDrivePoints = 0x1B0, kDriveNow = 0x1B1, kDriveMax = 0x1B2;
constexpr std::uintptr_t kAddDrivePoints = 0x3C0AD0;  // (stat block, points): 100 fill a bar, and a full gauge keeps them in its last one
constexpr std::uintptr_t kForm = ::kh2coop::offsets::kForm;      // our Drive Form (0 = none)
constexpr std::uint64_t kDriveStepMs = 300;
constexpr std::uintptr_t kListHead = ::kh2coop::offsets::kListHead;       // our player actor (0 at the title and during loads)
std::uint64_t g_driveStepAt = 0;
unsigned g_driveLogs = 0;
bool g_there = false;
std::uint64_t g_sentAt = 0;
unsigned g_sends = 0;

void SendToEveryone() {
    if (PartyPlayersEnabled()) {
        if (PartyPlayersCanonicalPeer() >= 0) NetLinkSendHealTo(PartyPlayersCanonicalPeer(), 100, kHealSavePoint);
        for (unsigned i = 0; i < PartyPlayersExtraCount(); ++i)
            if (PartyPlayersExtraPeer(i) >= 0) NetLinkSendHealTo(PartyPlayersExtraPeer(i), 100, kHealSavePoint);
    } else {
        NetLinkSendHeal(100, kHealSavePoint);
    }
}
// Our player stands in a save point's circle out of battle (the game offers its Save command).
bool AtSavePoint() {
    __try {
        const std::uintptr_t exe = GameBase();
        return exe && *reinterpret_cast<const volatile std::uint16_t*>(exe + kCommandMenu + kOfferedCommand) == kSaveCommand &&
               *reinterpret_cast<const volatile std::uint32_t*>(exe + kAntiInBattle) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Our own save point: one Drive bar every 0.3 s while we stand in it (with a player in the field: the offered command
// can hold a stale 0x37 from boot).
void OwnSavePointDrive() {
    bool player = false;
    __try {
        player = GameBase() && *reinterpret_cast<const volatile std::uintptr_t*>(GameBase() + kListHead) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    if (!player || !AtSavePoint()) {
        g_driveStepAt = 0;
        return;
    }
    const std::uint64_t now = GetTickCount64();
    if (g_driveStepAt && now - g_driveStepAt < kDriveStepMs) return;
    g_driveStepAt = now;
    SavePointFillDrive(1, "our save point");
}
}  // namespace

bool SavePointFillDrive(int bars, const char* why) {
    if (bars < 1) return false;
    __try {
        const std::uintptr_t exe = GameBase();
        if (!exe || *reinterpret_cast<const volatile std::uint8_t*>(exe + kForm) != 0) return false;
        auto* drive = reinterpret_cast<volatile std::uint8_t*>(exe + kStatSlot);
        const int max = drive[kDriveMax], before = drive[kDriveNow];
        if (max < 1 || max > 9 || (before >= max && drive[kDrivePoints] >= 100)) return false;
        reinterpret_cast<void(__fastcall*)(std::uintptr_t, int)>(exe + kAddDrivePoints)(exe + kStatSlot, bars * 100);
        if (g_driveLogs < 60) {
            ++g_driveLogs;
            LogLine("save point Drive: %s fills our Drive gauge %d -> %d (of %d)", why, before, drive[kDriveNow], max);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void SaveHealFrame() {
    OwnSavePointDrive();  // co-op on or off
    if (!CoopOn()) {
        g_there = false;
        return;
    }
    const bool there = AtSavePoint();
    std::uint64_t now = GetTickCount64();
    if (there && (!g_there || now - g_sentAt >= kRepeatMs)) {
        if (!g_there && g_sends < 40)
            LogLine("save heal: our player is at a save point: every other player is healed (again every %llu s while here)",
                static_cast<unsigned long long>(kRepeatMs / 1000));
        SendToEveryone();
        g_sentAt = now;
        ++g_sends;
    }
    g_there = there;
}

}  // namespace kh2coop
