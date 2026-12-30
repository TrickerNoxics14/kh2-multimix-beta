// Watches how stale the remote game's avatar packets are and turns that into a four-way link state
// (Waiting, Connected, Lost, Solo). It also performs whatever the player chose on the "Connection lost"
// screen. This module sends no packets and installs no hooks; LinkGuardFrame() is called once per
// game-thread frame.
#include "link_watch.hpp"

#include <windows.h>

#include <cstdint>
#include <cstring>

#include "aggro.hpp"
#include "avatar_link.hpp"
#include "common.hpp"
#include "follow.hpp"
#include "link_menu.hpp"
#include "mission_sync.hpp"
#include "party_players.hpp"
#include "puppet.hpp"
#include "scene_guard.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

// Game constants.
constexpr std::uintptr_t kRvaSoftReset = 0x154DB0;
constexpr std::uint8_t kSoftResetPrologue[8] = {0xC6, 0x05, 0xA3, 0x5E, 0x96, 0x00, 0x01, 0xC3};
constexpr std::uintptr_t kInField = ::kh2coop::offsets::kInField;
constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;

// Frame budgets (the game runs at 60 frames per second).
constexpr std::uint64_t kTitleWaitBudget = 600;
constexpr std::uint32_t kNoPacketYet = 0xFFFFFFFFu;

enum class LinkState { Waiting, Connected, Lost, Solo };

struct Watch {
    bool isHost = false;
    LinkState state = LinkState::Waiting;
    std::uint32_t worstGapMs = 0;      // largest packet age observed while connected
    std::uint32_t lastAgeMs = 0;       // packet age at the previous poll
    std::uint64_t frameNo = 0;
    bool reloadPending = false;        // the peer came back from Solo: reload for its copy when it is safe
    std::uint64_t resetCalledAt = 0;   // frame at which the soft reset was invoked (0 = none)
    std::uint64_t titleRequestAt = 0;  // frame at which leaving was requested (0 = none)
    bool titleWaitLogged = false;      // the "waiting for the room change" line was already written
};

Watch w;

const char* PeerLabel() { return w.isHost ? "the friend's" : "the host's"; }

std::uint8_t PeekByte(std::uintptr_t rva) {
    const volatile std::uint8_t* p = reinterpret_cast<const volatile std::uint8_t*>(GameBase() + rva);
    return *p;
}

bool FieldNotActive() { return PeekByte(kInField) == 0; }

bool LeaveInFlight() { return w.resetCalledAt != 0 || w.titleRequestAt != 0; }

void RequestTitleLeave() {
    w.titleRequestAt = w.frameNo;
    RoomFollowHoldRoomChanges(true);
}

// Looks at the newest packet age and moves the state machine.
void PollPeerAge() {
    if (SceneGuardPeerInMission()) return;  // the peer is silent on purpose during a Gummi mission

    const std::uint32_t ageMs = NetLinkPartyAgeMs();
    if (ageMs == kNoPacketYet) return;

    if (ageMs >= kSilenceLimitMs) {
        if (w.state == LinkState::Connected) {
            w.state = LinkState::Lost;
            LogLine("link watch: connection lost: nothing from %s game for %u ms; %s", PeerLabel(), ageMs,
                w.isHost ? "we play on" : "the 'Connection lost' screen asks our player");
        }
        return;
    }

    if (w.state == LinkState::Connected) {
        const bool recovered = ageMs < w.lastAgeMs;
        if (recovered && w.lastAgeMs >= 500 && w.lastAgeMs > w.worstGapMs) {
            w.worstGapMs = w.lastAgeMs;
            LogLine("link watch: longest silence so far %u ms", w.worstGapMs);
        }
        w.lastAgeMs = ageMs;
        return;
    }

    if (w.state == LinkState::Solo) {
        ProxySetSolo(false);
        w.reloadPending = true;
        LogLine("link watch: %s game is back: co-op again; our room reloads for the Sora copy once that player is back in a room and no fight is on",
            PeerLabel());
    } else if (w.state == LinkState::Lost) {
        LogLine("link watch: %s game is back: co-op goes on", PeerLabel());
    } else {
        LogLine("link watch: %s game connected", PeerLabel());
    }
    w.state = LinkState::Connected;
    w.lastAgeMs = ageMs;
}

// The pose of a player whose return ends Solo, once that player is in a room: for the host any friend in the party
// (the first one found), for a friend the host. Reading only the canonical friend (NetLinkPeerNow) would never reload
// when player 3 comes back before player 2.
bool ReturnedPlayerPose(PeerPose& out) {
    if (!w.isHost) return NetLinkPeerNow(out) && out.hasActor && out.world != 0xFF;
    const unsigned count = NetLinkPlayerCount();
    for (unsigned id = 1; id < count; ++id) {
        PeerPose pose{};
        if (!NetLinkPlayerNow(id, pose) || !pose.hasActor || pose.world == 0xFF) continue;
        out = pose;
        return true;
    }
    return false;
}

bool ReloadWouldRestartAFight() {
    return CopyReloadWaits(ThreatBossHere(), MissionShareRunningHere(),
                           *reinterpret_cast<const volatile std::uint32_t*>(GameBase() + offsets::kAntiInBattle) != 0);
}

// Once the peer is back after Solo, reload our room one time so the Sora copy gets spawned.
void ServiceRoomReload() {
    if (!w.reloadPending) return;

    if (w.state != LinkState::Connected) {
        w.reloadPending = false;
        return;
    }
    if (FieldNotActive()) {
        LogLine("link watch: a room load came first (following the host?): the Sora copy comes with it");
        w.reloadPending = false;
        return;
    }
    if (ReloadWouldRestartAFight()) return;

    PeerPose pose{};
    if (!ReturnedPlayerPose(pose)) return;

    if (!w.isHost) {
        if (pose.world != PeekByte(kNow)) return;
        if (pose.room != PeekByte(kNow + 1)) return;
    }

    const char* reason = nullptr;
    if (!RoomFollowReloadRoom(&reason)) return;

    LogLine("link watch: %s player is back in a room: ours reloads so the Sora copy is here now",
        w.isHost ? "the friend's" : "the host's");
    w.reloadPending = false;
}

// The party got more places after our room was built, and somebody on a new one is here: a load builds the copy and its ring.
void ServiceNewPlace() {
    const int peer = PartyPlayersMissingCopy();
    if (peer < 0 || w.state != LinkState::Connected || w.reloadPending || FieldNotActive() || ReloadWouldRestartAFight()) return;
    const char* reason = nullptr;
    if (!RoomFollowReloadRoom(&reason)) return;
    PartyPlayersReloaded();
    LogLine("link watch: P%d is here on a place added after this room was built: our room reloads for the Sora copy", peer + 1);
}

void InvokeSoftReset() {
    using SoftResetFn = void(__fastcall*)();
    const std::uintptr_t addr = GameBase() + kRvaSoftReset;
    if (!kh2coop::ExeCodeIs(kRvaSoftReset, kSoftResetPrologue, sizeof kSoftResetPrologue)) {
        LogLine("link watch: leaving to the title screen FAILED: the soft reset code differs (other game build?)");
        RoomFollowHoldRoomChanges(false);
        return;
    }
    LogLine("link watch: leaving to the title screen (the game's soft reset)");
    w.resetCalledAt = w.frameNo;
    reinterpret_cast<SoftResetFn>(addr)();
}

// Calling the soft reset in the middle of a room change crashes the teardown, so hold it back
// until no room change is running.
void ServiceTitleRequest() {
    if (w.titleRequestAt == 0) return;

    const bool loadingNow = FieldNotActive();
    const bool startingNow = RoomFollowRoomChangeStarting();

    if (loadingNow || startingNow) {
        const char* phase = loadingNow ? "loading" : "starting";
        if (!w.titleWaitLogged) LogLine("link watch: title screen: waiting for the room change that is %s first", phase);
        w.titleWaitLogged = true;

        if (w.frameNo - w.titleRequestAt > kTitleWaitBudget) {
            LogLine("link watch: title screen NOT done: still %s after 10 s; pick it again", phase);
            w.titleRequestAt = 0;
            w.titleWaitLogged = false;
            RoomFollowHoldRoomChanges(false);
        }
        return;
    }

    if (w.titleWaitLogged)
        LogLine("link watch: the room change is done (%llu frames)",
            static_cast<unsigned long long>(w.frameNo - w.titleRequestAt));
    w.titleRequestAt = 0;
    w.titleWaitLogged = false;
    InvokeSoftReset();
}

void ContinueWithCompanions() {
    ProxySetSolo(true);
    const char* reason = "a fight is on";
    const bool reloaded = !ReloadWouldRestartAFight() && RoomFollowReloadRoom(&reason);
    if (reloaded) {
        LogLine("link watch: playing on with Donald and Goofy: this room reloads so they are here now");
        return;
    }
    const bool copyGone = ProxyRemoveCopy();
    LogLine("link watch: playing on with Donald and Goofy: no reload now (%s); %s; they come back at the next room change",
        reason ? reason : "?", copyGone ? "the Sora copy taken away" : "no Sora copy in this room");
}

}  // namespace

void LinkGuardSetRole(bool host) {
    w.isHost = host;
    LostLinkMenuSetRole(host);
    // Only the "playing on with Donald and Goofy" state owns the solo flag here: at startup the flag may
    // come from the diagnostic solo (kh2coop.cpp, DIAGNOSTIC_SOLO), which was set earlier.
    if (w.state == LinkState::Solo) ProxySetSolo(false);
    w.state = LinkState::Waiting;
    w.worstGapMs = 0;
    w.lastAgeMs = 0;
    w.frameNo = 0;
    w.reloadPending = false;
    w.resetCalledAt = 0;
    RoomFollowHoldRoomChanges(false);  // a way to the title that was asked for and never came belongs to the old party
    w.titleRequestAt = 0;
    w.titleWaitLogged = false;
}

void LinkGuardInit(bool host) {
    LostLinkMenuInit(host);
    LinkGuardSetRole(host);
    LogLine("link watch: on: %s game counts as gone after %u s without a packet", PeerLabel(), kSilenceLimitMs / 1000);
}

bool LinkGuardLost() { return w.state == LinkState::Lost || w.state == LinkState::Solo; }
bool LinkGuardHostAtTitle() {
    PeerPose host{};  // player 0; a host asking about itself gets none
    return !SceneGuardPeerInMission() && NetLinkPlayerRecent(0, host, kSilenceLimitMs) && host.world == 0xFF;
}

bool LinkGuardHostHere() {
    return HostHereRule(w.state == LinkState::Connected, NetLinkPartyAgeMs(), CoopOn(), SceneGuardPeerInMission(),
        LinkGuardHostAtTitle());
}

void LinkGuardLeaveForPartyLoad() {
    if (LeaveInFlight()) return;
    // The host picked Load at its Game Over, or loaded another game while we played. From our Game Over the soft reset
    // is safe (the title in 3 s; no room change runs there, the field flag stays 1); ServiceTitleRequest still waits
    // one out.
    LogLine("link watch: the host loads: our game goes to its title to join it");
    RequestTitleLeave();
}

void LinkGuardReturnToTitle() {
    if (LeaveInFlight()) return;
    LogLine("link watch: our player goes back to the title");
    RequestTitleLeave();
}

void LinkGuardChoose(int choice) {
    const bool gone = LinkGuardLost();
    if (choice == 4) {  // debug entry point, valid while connected too
        if (LeaveInFlight()) return;
        LogLine("link watch: debug: leaving to the title screen while %s",
            gone ? "the other game is gone" : "connected");
        RequestTitleLeave();
        return;
    }
    if (choice == 2 && gone) {
        if (LeaveInFlight()) return;
        RequestTitleLeave();
        return;
    }
    if (w.state != LinkState::Lost) {
        LogLine("link watch: choice %d ignored: only while %s game is gone%s", choice, PeerLabel(),
            w.state == LinkState::Solo ? " (already playing on with Donald and Goofy)" : "");
        return;
    }
    switch (choice) {
        case 1:
            LogLine("link watch: waiting for %s game", PeerLabel());
            break;
        case 3:
            w.state = LinkState::Solo;
            ContinueWithCompanions();
            break;
        default:
            LogLine("link watch: unknown choice %d (1 wait, 2 leave, 3 play on with Donald and Goofy)", choice);
            break;
    }
}

// Debug builds only (KH2COOP_DEBUG=1). Once per 10 s, logs the largest packet age seen from the canonical
// peer (NetLinkPeerAgeMs) and from the freshest party member (NetLinkPartyAgeMs). With 3-5 players,
// once P2 has left, the canonical peer only stays fresh through the lobby packets of the other friends.
static void ReportAgeWindow() {
    static const bool enabled = SettingInt("KH2COOP_DEBUG", 0) == 1;
    if (!enabled) return;
    static std::uint32_t peerMax = 0, partyMax = 0;
    static ULONGLONG windowStart = 0;
    const std::uint32_t peerAge = NetLinkPeerAgeMs();
    const std::uint32_t partyAge = NetLinkPartyAgeMs();
    if (peerAge != kNoPacketYet && peerAge > peerMax) peerMax = peerAge;
    if (partyAge != kNoPacketYet && partyAge > partyMax) partyMax = partyAge;
    const ULONGLONG tick = GetTickCount64();
    if (windowStart == 0) windowStart = tick;
    if (tick - windowStart < 10000) return;
    LogLine("link watch: ages in the last 10 s: canonical peer up to %u ms, the party up to %u ms", peerMax, partyMax);
    peerMax = partyMax = 0;
    windowStart = tick;
}

void LinkGuardFrame() {
    ++w.frameNo;
    PollPeerAge();
    ReportAgeWindow();

    if (w.resetCalledAt != 0) {
        const bool overdue = w.frameNo - w.resetCalledAt > kTitleWaitBudget;
        if (FieldNotActive() || overdue) {
            if (overdue) LogLine("link watch: still in the field 10 s after the soft reset");
            w.resetCalledAt = 0;
            RoomFollowHoldRoomChanges(false);
        }
    }

    const int picked = LostLinkMenuTakeChoice();
    if (picked != 0) LinkGuardChoose(picked);

    ServiceTitleRequest();
    ServiceRoomReload();
    ServiceNewPlace();

    // Only a friend's game needs its host. The host plays on (party_save.cpp says who left): the party size is a maximum.
    LostLinkMenuFrame(!w.isHost && w.state == LinkState::Lost && !LeaveInFlight());
}

}  // namespace kh2coop
