// Game Over screen shared by the whole party.
//
// The party votes for Continue or Load (party_vote.cpp) and the host's game makes the pick. A guest's own pick is its vote
// while the host is reachable, and then its list makes the host's pick (without the vote its buttons are locked and the pick is
// pressed with injected input). A guest that has not heard
// from the host for a few seconds goes back to choosing alone; one the host plays on without is continued.
// The host's Load is the party's, and only the host has that row; a guest's reads Return to Title. A guest does not open its own load
// screen (it would load its own older copy of the party's save, or wait there) but goes to its title and joins the
// host's game as it is now once the host is in (link_watch.cpp's soft reset, party_save.cpp's late join).
#include <windows.h>

#include <cstdint>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "downed.hpp"
#include "game_over.hpp"
#include "game_over_rules.hpp"
#include "log_words.hpp"
#include "link_watch.hpp"
#include "mickey_sync.hpp"
#include "party_link.hpp"
#include "party_save.hpp"
#include "party_vote.hpp"
#include "puppet.hpp"
#include "reliable_link.hpp"

namespace kh2coop {

namespace {

// Addresses are offsets from the exe base.
constexpr std::uintptr_t kRvaScreenObject = 0x2AE8050;  // pointer to the screen object, zero when hidden
constexpr std::uintptr_t kFieldPhase = 0x10;            // i32 phase inside the screen object
constexpr std::uintptr_t kFieldRescue = 0x14;           // u8, non-zero once the Mickey rescue was picked
constexpr std::int32_t kPhaseChoose = 6;                // Continue/Load list showing
constexpr std::int32_t kPhaseChooseRescue = 8;          // the same list, reached through the rescue path
constexpr std::uintptr_t kRvaOverlayMenu = 0x7435D4;    // i32 id of the menu stacked on top, -1 for none
constexpr std::int32_t kOverlayIsLoad = 0x0C;
constexpr std::uintptr_t kRvaPickHandler = 0x3FCBE0;    // void __fastcall(int option)

constexpr std::int32_t kPickLoad = 1;
constexpr std::int32_t kPickContinue = 2;
constexpr std::uint16_t kPadConfirm = 0x4000;
constexpr std::uint16_t kPadDown = 0x0040;

constexpr int kFramesBeforeInput = 60;
constexpr int kFramesPickLifetime = 20 * 60;
constexpr int kFramesBetweenPresses = 20;
constexpr int kFramesTitleLeaveLimit = 15 * 60;  // the host's Load: our game should be at its title well before this
constexpr std::uint32_t kHostSilentMs = 3000;
constexpr std::uint32_t kReportFreshMs = 1000;
constexpr unsigned kLargePartySize = 3;

#pragma pack(push, 1)
struct WirePacket {
    std::uint32_t magic;
    std::uint16_t version;
    std::uint32_t build;
    std::uint8_t atMenu;   // sender is looking at the Continue/Load list
    std::uint32_t epoch;   // how many picks the host has made
    std::int32_t option;   // the latest pick
};
#pragma pack(pop)
static_assert(sizeof(WirePacket) == 19, "KH2G packet must stay 19 bytes");
static_assert(sizeof(WirePacket) <= kReliableMaxInner, "KH2G packet rides the reliable channel");

constexpr std::uint32_t kWireMagic = 0x4732484B;
constexpr std::uint16_t kWireVersion = 1;

using PickFn = void(__fastcall*)(int);

// Module-wide switches.
PickFn gOriginalPick = nullptr;
bool gEnabled = false;
bool gPickHooked = false;
bool gInjectReady = false;
bool gIsHost = false;
std::uint64_t gTick = 0;

// What the host tracks.
struct HostSide {
    std::uint32_t epoch;
    std::int32_t lastOption;
    bool loadOpened;  // the Load list was up at this Game Over and no Continue came since
};
HostSide gHost = {};

// Shared by both roles.
unsigned long long gLoadScreenLastSeen = 0;

// What a guest tracks.
struct GuestSide {
    bool hostAtMenu;
    std::uint32_t hostHeardMs;
    std::uint32_t seenEpoch;
    bool havePick;
    std::int32_t pickOption;
    std::uint64_t pickTick;
    std::uint64_t menuTick;
    bool locked;
    int phase;  // 0 nothing pressed, 1 Down pressed, 2 confirmed
    std::uint64_t lastPressTick;
    std::uint64_t titleLeaveTick;  // the host's Load sent us to our title on this frame (0: not)
    bool pickWaitedDown;           // we were down while holding the pick (getting up without a Game Over drops it)
};
GuestSide gGuest = {};

std::int32_t PeekI32(std::uintptr_t rva) {
    return *reinterpret_cast<volatile std::int32_t*>(GameBase() + rva);
}

// True when the Continue/Load list is showing in our own game; any fault counts as no.
bool MenuShowingHere() {
    __try {
        const std::uintptr_t screen = *reinterpret_cast<volatile std::uintptr_t*>(GameBase() + kRvaScreenObject);
        if (screen == 0) return false;
        const bool viaRescue = *reinterpret_cast<volatile std::uint8_t*>(screen + kFieldRescue) != 0;
        const std::int32_t phase = *reinterpret_cast<volatile std::int32_t*>(screen + kFieldPhase);
        return phase == (viaRescue ? kPhaseChooseRescue : kPhaseChoose);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// True when our Load screen is stacked over the list; guarded.
bool LoadStackedOverMenu() {
    __try {
        if (!MenuShowingHere()) return false;
        return PeekI32(kRvaOverlayMenu) == kOverlayIsLoad;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void RememberLoadScreen() {
    __try {
        if (MenuShowingHere() && PeekI32(kRvaOverlayMenu) == kOverlayIsLoad) gLoadScreenLastSeen = GetTickCount64();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void Broadcast(bool atMenu) {
    WirePacket pkt{kWireMagic, kWireVersion, NetLinkBuild(), static_cast<std::uint8_t>(atMenu ? 1 : 0),
                   gHost.epoch, gHost.lastOption};
    NetLinkSendRaw(&pkt, sizeof(pkt));
}

// The decision is must-arrive: one packet on the reliable channel (the host's 10-tick menu report Broadcast stays
// unreliable: it is superseded every 10 ticks).
void BroadcastDecision() {
    WirePacket pkt{kWireMagic, kWireVersion, NetLinkBuild(), static_cast<std::uint8_t>(0), gHost.epoch,
                   gHost.lastOption};
    ReliableBroadcast("gameover", &pkt, sizeof(pkt));
}

void HostMadePick(int option) {
    gHost.epoch += 1;
    gHost.lastOption = option;
    BroadcastDecision();
}

unsigned long long gContinuePickedAt = 0;  // GetTickCount64 of our player's last Continue pick
constexpr unsigned long long kContinueMoveMs = 5000;

void __fastcall PickDetour(int option) {
    LogLine("game over: our player chose option %d", option);
    // Only Continue is decided here; the host's Load is sent once it has started (HostFrame).
    if (option == kPickContinue) {
        gContinuePickedAt = GetTickCount64();
        gHost.loadOpened = false;
        if (gEnabled && gIsHost) HostMadePick(option);
    }
    gOriginalPick(option);
}

// What the host's newest pose tells: it stands in its own game, or it is at its title (world 0xFF).
struct HostPose {
    bool up;
    bool atTitle;
};
HostPose SeeHost() {
    PeerPose pose{};
    const bool heard = NetLinkPlayerCount() < kLargePartySize ? NetLinkPeerRecent(pose, kReportFreshMs)
                                                              : NetLinkPlayerRecent(0, pose, kReportFreshMs);
    const bool atTitle = heard && pose.world == 0xFF;
    return {heard && !atTitle && !pose.downed && pose.hp > 0, atTitle};
}

void GuestUnlock(const char* reason) {
    if (!gGuest.locked) return;
    gGuest.locked = false;
    PadBlock(PadOwner::GameOver, 0);
    LogLine("game over: our buttons work again (%s)", reason);
}

void GuestFrame(bool atMenu) {
    // Remember the frame the list first appeared on; zero while it is hidden.
    if (!atMenu) {
        gGuest.menuTick = 0;
    } else if (gGuest.menuTick == 0) {
        gGuest.menuTick = gTick;
    }

    const std::uint32_t nowMs = NetLinkNowMs();
    const bool hostShowsMenu = gGuest.hostAtMenu && (nowMs - gGuest.hostHeardMs < kReportFreshMs);
    const bool hostAlive = gGuest.hostHeardMs != 0 && (nowMs - gGuest.hostHeardMs < kHostSilentMs);

    // The host's pick waits for our own Game Over while we are down or our Game Over screen is coming: it ages only while
    // we stand in the field. A plain timeout would not do: the host's later copies carry the same epoch, so a friend whose
    // list shows later would stay locked there for good. Once we were down and get up again without a Game Over, the pick is
    // not ours (a later Game Over gets the host's next).
    if (gGuest.havePick) {
        const bool down = KnockDownIsDown();
        if (down || GameOverScreenUp()) {
            gGuest.pickTick = gTick;
            gGuest.pickWaitedDown = gGuest.pickWaitedDown || down;
        } else if (gGuest.pickWaitedDown) {
            LogLine("game over: we got up again without a Game Over: the host's choice isn't ours");
            gGuest.havePick = false;
        }
    }
    if (gGuest.havePick && gTick - gGuest.pickTick > kFramesPickLifetime) {
        LogLine("game over: the host's choice wasn't used (we weren't at the Game Over menu)");
        gGuest.havePick = false;
    }

    if (!atMenu) {
        GuestUnlock("the Game Over menu closed");
        gGuest.phase = 0;
        if (gGuest.titleLeaveTick) gGuest.havePick = false;  // a pick that came on our way out is not for our next Game Over
        gGuest.titleLeaveTick = 0;
        return;
    }

    // The way to our title didn't open (the soft reset refused, or a room change held it past its budget): the buttons
    // are ours again rather than locked at Game Over for good.
    if (gGuest.titleLeaveTick && gTick - gGuest.titleLeaveTick > kFramesTitleLeaveLimit) {
        gGuest.titleLeaveTick = 0;
        LogLine("game over: our game did not reach its title for the host's Load: our player chooses");
        GuestUnlock("the way to the title did not open");
        return;
    }

    if ((hostAlive || gGuest.havePick) && !gGuest.locked && gGuest.phase != 2) {
        gGuest.locked = true;
        if (!PartyVoteOn()) PadBlock(PadOwner::GameOver, 0xFFFF);
        if (hostShowsMenu || gGuest.havePick) {
            LogLine("game over: %s; %s", kh2coop::AllAtGameOverWords(NetLinkPlayerCount()), PartyVoteOn() ? "we vote" : "the host chooses");
        } else {
            LogLine("game over: the host is still playing (Mickey?); we wait for its choice");
        }
    }

    if (game_over::GiveButtonsBack(gGuest.locked, gGuest.havePick, gGuest.titleLeaveTick != 0, hostAlive)) {
        GuestUnlock("the host is gone: our player chooses");
        return;
    }

    const std::uint64_t waiting = gTick - (gGuest.lastPressTick > gGuest.menuTick ? gGuest.lastPressTick : gGuest.menuTick);
    const HostPose host = SeeHost();
    if (game_over::ContinueAlone(gGuest.locked, gGuest.havePick, gGuest.titleLeaveTick != 0, hostShowsMenu, host.up,
                                 RescueTheirsOut(), waiting, host.atTitle)) {
        LogLine("game over: the host %s and shows no Game Over: we Continue by ourselves",
                host.atTitle ? "is at its title" : "plays on");
        gGuest.havePick = true;
        gGuest.pickOption = kPickContinue;
        gGuest.pickTick = gTick;
        gGuest.pickWaitedDown = false;
        gGuest.phase = 0;
    }

    if (gGuest.titleLeaveTick || !gGuest.havePick) return;  // on our way out a late pick of the host's is not ours
    if (gTick - gGuest.menuTick < kFramesBeforeInput) return;
    if (gTick - gGuest.lastPressTick < kFramesBetweenPresses) return;

    const bool wantsLoad = gGuest.pickOption != kPickContinue;
    gGuest.lastPressTick = gTick;
    if (wantsLoad && gGuest.phase == 0 && PartyCanJoinFromTitle()) {
        // No press here: our buttons stay locked until the Game Over screen goes with the soft reset.
        gGuest.phase = 2;
        gGuest.havePick = false;
        gGuest.titleLeaveTick = gTick;
        LogLine("game over: the host chose Load: we go to our title and join its game once it is in (not our own load screen)");
        PartyJoinOnTitle();
        LinkGuardLeaveForPartyLoad();
        return;
    }
    if (PartyVoteEnabled()) {  // also with nobody left to vote: a press would take the row our player's hand is on
        gGuest.phase = 2;
        gGuest.havePick = false;
        PartyVoteMake(wantsLoad ? kPickLoad : kPickContinue);
        LogLine("game over: chose %s like the host", wantsLoad ? "Load" : "Continue");
        if (wantsLoad) GuestUnlock("the load screen needs our player");
        return;
    }
    if (wantsLoad && gGuest.phase == 0) {
        // Load is the row under Continue, so step down now and confirm on the next press.
        gGuest.phase = 1;
        PadInject(kPadDown, 3);
        return;
    }
    gGuest.phase = 2;
    gGuest.havePick = false;
    PadInject(kPadConfirm, 3);
    LogLine("game over: chose %s like the host", wantsLoad ? "Load" : "Continue");
    if (wantsLoad) GuestUnlock("the load screen needs our player");
}

void HostFrame(bool atMenu) {
    // Deliberately read without a guard.
    const bool screenUp = *reinterpret_cast<volatile std::uintptr_t*>(GameBase() + kRvaScreenObject) != 0;
    const bool listUp = atMenu && PeekI32(kRvaOverlayMenu) == kOverlayIsLoad;
    if (game_over::StepHostLoad(gHost.loadOpened, screenUp, listUp)) {
        LogLine("game over: our player chose Load");
        HostMadePick(kPickLoad);
    }

    if (gTick % 10 == 0) Broadcast(atMenu);  // the Load list counts: a friend must not give up on us there
}

}  // namespace

void DefeatShareInit(bool host) {
    if (SettingInt("KH2COOP_GAMEOVER_SYNC", 1) != 1) return;
    static const std::uint8_t kPrologue[] = {0x48, 0x83, 0xEC, 0x58, 0x66, 0xC7, 0x44, 0x24, 0x30, 0xFF, 0xFF};
    const bool ok = InstallHook(kRvaPickHandler, kPrologue, sizeof(kPrologue), reinterpret_cast<void*>(&PickDetour),
                                 reinterpret_cast<void**>(&gOriginalPick), "Game Over choice");
    if (!ok) return;
    gPickHooked = true;
    gInjectReady = PadInjectEnable();  // set up for both roles, only guests use it
    DefeatShareSetRole(host);
}

void DefeatShareSetRole(bool host) {
    if (!gPickHooked) return;
    gIsHost = host;
    gEnabled = host || gInjectReady;
    // Wipe all per-session state.
    gHost = HostSide{};
    gGuest = GuestSide{};
    PadBlock(PadOwner::GameOver, 0);
    gLoadScreenLastSeen = 0;
    const char* line;
    if (!gEnabled) {
        line = "OFF: the input hook could not be installed";
    } else if (host) {
        line = "on (our choice at Game Over is the friends' too)";
    } else {
        line = "on (the host chooses at Game Over; we wait while it is connected; its Load takes us to our title to join "
               "its game)";
    }
    LogLine("game over sync: %s", line);
}

void DefeatShareOnPacket(const char* buf, int n) {
    if (!gEnabled) return;
    if (n != static_cast<int>(sizeof(WirePacket))) return;
    WirePacket pkt;
    std::memcpy(&pkt, buf, sizeof(pkt));
    if (pkt.magic != kWireMagic || pkt.version != kWireVersion || pkt.build != NetLinkBuild()) return;
    const unsigned from = NetLinkReceivePlayerId();
    const unsigned players = NetLinkPlayerCount();

    if (gIsHost) return;

    if (players >= kLargePartySize && from != 0) return;
    gGuest.hostAtMenu = pkt.atMenu != 0;
    gGuest.hostHeardMs = NetLinkNowMs();
    const game_over::Pick pick = game_over::TakePick(gGuest.seenEpoch, pkt.epoch);
    if (pick == game_over::Pick::Old) return;
    if (pick != game_over::Pick::Use) return;
    LogLine("game over: the host chose option %d", pkt.option);
    gGuest.havePick = true;
    gGuest.pickOption = pkt.option;
    gGuest.pickTick = gTick;
    gGuest.pickWaitedDown = false;
    gGuest.phase = 0;
}

void DefeatShareOnPeerRestart(unsigned playerId) {
    if (gIsHost || playerId != 0) return;
    gGuest.seenEpoch = 0;
    gGuest.havePick = false;
}

void DefeatShareFrame() {
    RememberLoadScreen();
    if (!gEnabled) return;
    ++gTick;
    const bool atMenu = MenuShowingHere();
    if (gIsHost) {
        HostFrame(atMenu);
    } else {
        GuestFrame(atMenu);
    }
}

bool DefeatLoadScreenOpen() {
    if (LoadStackedOverMenu()) return true;
    if (gLoadScreenLastSeen == 0) return false;
    return GetTickCount64() - gLoadScreenLastSeen < 1000;
}

bool DefeatChoiceShown() { return MenuShowingHere(); }

bool DefeatOwnChoice() { return !gEnabled || gIsHost || !gGuest.locked; }

void DefeatReturnToTitle() {
    gGuest.phase = 2;
    gGuest.havePick = false;
    gGuest.titleLeaveTick = gTick;
    LogLine("game over: our player goes back to its title, the others play on");
    PartyStayAtTitle();
    LinkGuardReturnToTitle();
}

bool DefeatContinuePickedRecently() {
    return gContinuePickedAt != 0 && GetTickCount64() - gContinuePickedAt < kContinueMoveMs;
}

bool GameOverScreenUp() {
    const std::uintptr_t screen = *reinterpret_cast<volatile std::uintptr_t*>(GameBase() + kRvaScreenObject);
    return screen != 0 || DefeatLoadScreenOpen();
}

}  // namespace kh2coop
