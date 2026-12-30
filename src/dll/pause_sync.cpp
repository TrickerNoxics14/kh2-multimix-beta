// The party pause.
//
// The Start button has two meanings in KH2. In calm field areas it opens the full menu, and that menu is never
// shared. In fights, missions and minigames it opens a lighter pause (open-menu byte 8) instead. This module watches
// that lighter pause: whoever opens it pauses everybody. Start or Resume is then a vote to go on, for which the window
// stays up; more than half of the paused players end the pause, the host's second press ends it alone.
// The host decides (HostPauseModel in pause_sync.hpp).
// In a story cutscene Start pauses nobody (live_menu.cpp).
// A guest tells the host "I opened a window", "my game stands in it" and "I want to go on" (KH2m); the host broadcasts its
// decision and the count (KH2c); every game that has no window while the party pause holds taps Start to open one, and all
// of them close once it is over.
// KH2m also says whether any menu is open in the guest's game: the host's enemies then leave him alone (aggro.cpp).
// While the party pause holds, every game shows who paused and how many want to go on, or "<name> is in the pause menu" where the
// game goes on.
// Game memory is only ever read, and the one thing we change is the Start tap we inject.
#include <windows.h>

#include <cstdint>
#include <cstring>
#include <cwchar>

#include "avatar_link.hpp"
#include "common.hpp"
#include "diag_hud.hpp"
#include "game_over.hpp"
#include "link_watch.hpp"
#include "link_menu.hpp"
#include "live_menu.hpp"
#include "name_tags.hpp"
#include "pause_sync.hpp"
#include "party_link.hpp"
#include "party_vote.hpp"
#include "party_players.hpp"
#include "puppet.hpp"
#include "result_sync.hpp"
#include "scene_guard.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

// Wire. Both packets carry the sender's session (a random number made at start-up) and a sequence that counts inside it:
// a restarted game has a new session, so its low sequence numbers are not taken for old ones (the restart-safe rule).
constexpr std::uint32_t TAG_VOTE = 0x6D32484B;   // "KH2m": a guest's window and its vote to go on
constexpr std::uint32_t TAG_PARTY = 0x6332484B;  // "KH2c": the host's party pause decision
constexpr std::uint16_t PKT_REV = 4;

#pragma pack(push, 1)
struct VoteMsg {
    std::uint32_t tag;
    std::uint16_t rev;
    std::uint32_t buildId;
    std::uint32_t session;
    std::uint32_t seq;
    std::uint8_t pausing;  // in a window its player opened
    std::uint8_t held;     // its game stands in the pause, whoever opened it
    std::uint8_t inMenu;  // 1: the sender's game shows a menu or shop
    std::uint8_t menu;    // its menu byte, for the host's log
    std::uint8_t goOn;    // the party pause (PartyMsg::id) its player wants to end, 0 none
};
struct PartyMsg {
    std::uint32_t tag;
    std::uint16_t rev;
    std::uint32_t buildId;
    std::uint32_t session;
    std::uint32_t seq;
    std::uint8_t on;
    std::uint8_t who;     // on: who paused; off: who ended it (kPauseByVote, kPauseNobody)
    std::uint8_t id;      // counts the party pauses, 1 to 255 (0: none yet)
    std::uint8_t votes;   // the players who want to go on, bit n is player n
    std::uint8_t voters;  // the players who are asked
};
#pragma pack(pop)
static_assert(sizeof(VoteMsg) == 23, "vote packet size is fixed by the wire format");
static_assert(sizeof(PartyMsg) == 23, "party packet size is fixed by the wire format");

// Addresses inside the game process, relative to the exe base.
namespace gm {
constexpr std::uintptr_t MenuState   = 0x7435D0;    // byte: 0xFF closed, 0x0A full menu, 0x08 light pause
constexpr std::uintptr_t MenuRoot    = 0xBEF528;    // the open menu 8 list: +0x16 s16 item count
constexpr std::uintptr_t MenuItems   = 0xBEF538;    // its u16 item ids
constexpr std::uintptr_t PauseLists  = 0x2A114A0;   // six lists of 0x40 bytes: a mission or minigame puts its own pause into 1 to 5
constexpr std::uintptr_t kAntiInBattle  = ::kh2coop::offsets::kAntiInBattle;   // dword, nonzero when hostiles are present
constexpr std::uintptr_t SceneKind   = 0xB65210;    // signed dword, 3 during a story cutscene
constexpr std::uintptr_t kInField   = ::kh2coop::offsets::kInField;    // byte
constexpr std::uintptr_t kNow     = ::kh2coop::offsets::kNow;    // byte, 0xFF at the title screen
constexpr std::uintptr_t SoraHealth  = 0x2A23598;   // dword
}  // namespace gm

constexpr std::uint8_t MENU_LIGHT_PAUSE = 0x08;
constexpr std::int32_t SCENE_STORY = 3;
constexpr std::uint16_t PAD_START = 0x0008;

// Tuning. Taps are counted in game frames (the game reads its pad once a frame); everything that waits for the NETWORK is
// in milliseconds (kPauseResendMs, kPauseSilenceMs in pause_sync.hpp), so a slow game keeps the same rhythm.
constexpr std::uint64_t PRESS_GAP = 45;       // minimum spacing of injected taps, also how long a change counts as ours
constexpr unsigned long long EARLY_CLOSE_MS = 2000;   // a guest's own window closed before the host's answer to it came
constexpr unsigned long long REOPEN_GRACE_MS = 1000;  // a window that closed all the same (it was a vote) waits this long for the host's answer
constexpr unsigned long long GIVE_UP_RETRY_MS = 5000; // after giving up matching, try again after this
constexpr unsigned long long NO_LIST_MS = 500;        // a small menu without a list for longer than this is a pause all the same
constexpr unsigned long long NEW_LIST_MS = 200;       // in a mission: how long a small menu must be up to say what it is
constexpr unsigned long long INJECTED_MS = 150;
constexpr int PRESS_LIMIT = 3;                // taps before we give up on matching
constexpr int PRESS_HOLD = 3;                 // frames each tap is held
constexpr int ANNOUNCE_COPIES = 3;            // copies sent whenever the state changes
constexpr unsigned SILENCE_MS = kPauseSilenceMs;  // a vote or a party pause older than this is gone (the sender left or restarted)

constexpr std::uint8_t MENU_CLOSED = 0xFF;

struct Vote {
    bool pausing = false;
    bool held = false;
    bool inMenu = false;
    std::uint8_t goOn = 0;
    unsigned long long at = 0;  // GetTickCount64 of the last packet
    std::uint32_t session = 0;
    std::uint32_t seq = 0;
};

struct SyncState {
    bool enabled = false;
    std::uint64_t now = 0;                    // frame counter
    bool localPause = false;                  // last observed local window (menu byte 8)
    bool ownWindow = false;                   // the window is one the player opened himself
    bool partyWindow = false;                 // the window is one we opened because the party pause holds
    std::uint32_t session = 0;
    std::uint32_t mySeq = 0;                  // our own packets' sequence, in our session
    std::uint8_t menu = MENU_CLOSED;     // our open menu, as last seen
    // the party pause as we know it
    bool partyOn = false;
    std::uint8_t pausedBy = kPauseNobody;     // whose name "Paused by" shows
    unsigned votes = 0, voters = 0;           // the count everybody sees
    HeldButton start;                         // the player's Start while the pause holds
    unsigned long long partyAt = 0;           // when the host last told us (guests)
    std::uint32_t partySession = 0, partySeq = 0;
    std::uint8_t pauseId = 0;                 // the party pause that holds, or the last one
    // host only
    Vote guests[kPartyPlayerCount];
    HostPauseModel model;                     // the decision we broadcast last
    unsigned long long lastBroadcastMs = 0;
    unsigned long long fastUntilMs = 0;
    // guest only
    std::uint8_t goOn = 0;                    // the party pause our player wants to end
    unsigned long long closedEarlyMs = 0;     // the guest closed his own window with no party pause on; 0: no
    unsigned long long reopenAfterMs = 0;     // the guest who closed a party window waits for the host's answer until then
    bool goalOpen = false;                    // we must open a window / close the one the party pause opened
    bool chasing = false;
    int taps = 0;
    std::uint64_t lastTap = 0;
    std::uint64_t ownedUntil = 0;
    unsigned long long injectedMs = 0;        // our last tap: the event it makes is not the player's
    unsigned long long lastVoteSentMs = 0;
};
SyncState ps;

template <typename T>
T ReadGame(std::uintptr_t rva) {
    const volatile T* src = reinterpret_cast<const volatile T*>(GameBase() + rva);
    return *src;
}

bool IsHost() { return NetLinkPlayerId() == 0; }

unsigned long long NowMs() { return GetTickCount64(); }

void SendVote() {
    VoteMsg m{};
    m.tag = TAG_VOTE;
    m.rev = PKT_REV;
    m.buildId = NetLinkBuild();
    m.session = ps.session;
    m.seq = ++ps.mySeq;
    m.pausing = (ps.localPause && ps.ownWindow) ? 1 : 0;
    m.held = ps.localPause ? 1 : 0;
    m.inMenu = ps.menu != MENU_CLOSED && !LiveMenuOn() ? 1 : 0;  // with a live menu up enemies treat us as always
    m.menu = ps.menu;
    m.goOn = ps.goOn;
    NetLinkSendRawTo(0, &m, static_cast<int>(sizeof(m)));
    ps.lastVoteSentMs = NowMs();
}

void SendParty() {
    PartyMsg m{};
    m.tag = TAG_PARTY;
    m.rev = PKT_REV;
    m.buildId = NetLinkBuild();
    m.session = ps.session;
    m.seq = ++ps.mySeq;
    m.on = ps.model.On() ? 1 : 0;
    m.who = ps.model.On() ? ps.model.By() : ps.model.EndedBy();
    m.id = ps.pauseId;
    m.votes = static_cast<std::uint8_t>(ps.votes);
    m.voters = static_cast<std::uint8_t>(ps.voters);
    NetLinkSendRaw(&m, static_cast<int>(sizeof(m)));
    ps.lastBroadcastMs = NowMs();
}

// The Game Over screen also reports menu value 8, so it has to be told apart from a real pause. Sora can still have health
// there: a mission is lost when its gate or its ally falls, and "Paused by Player 1" then stood over everybody's Game Over.
bool OnGameOverScreen() {
    if (GameOverScreenUp()) return true;
    if (ReadGame<std::uint8_t>(gm::kNow) == 0xFF) return false;
    return ReadGame<std::uint32_t>(gm::SoraHealth) == 0;
}

// Start opens the small pause in a fight and wherever a mission has put up a pause list of its own (exe+0x3AD540 looks at the
// same five places); anywhere else it opens the full menu.
bool MissionPauses() {
    for (std::uintptr_t i = 1; i <= 5; ++i)
        if (ReadGame<std::uint16_t>(gm::PauseLists + 0x40 * i)) return true;
    return false;
}

// What the open small menu is. Its byte is up some frames before its list and stays some frames after it (0.1 s in the logs): a
// mission's Retry / Quit list looked like a pause of the party for that long. A story scene's pause is never a result list,
// whatever the list pointers still hold.
enum class SmallList { kNotYet, kResult, kPause };
SmallList WhichList() {
    if (ReadGame<std::int32_t>(gm::SceneKind) == SCENE_STORY) return SmallList::kPause;
    __try {
        const auto root = ReadGame<std::uintptr_t>(gm::MenuRoot);
        const auto items = ReadGame<std::uintptr_t>(gm::MenuItems);
        if (!root || !items) return SmallList::kNotYet;
        const int count = *reinterpret_cast<const volatile std::int16_t*>(root + 0x16);
        if (count < 1 || count > 16) return SmallList::kNotYet;
        return IsResultList(reinterpret_cast<const std::uint16_t*>(items), count) ? SmallList::kResult : SmallList::kPause;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return SmallList::kNotYet;
    }
}

// Host: which players are in what, bit n is player n.
struct Party {
    unsigned opened = 0, held = 0, goOn = 0;
};
Party PartyNow() {
    Party p;
    if (ps.localPause) p.held |= 1u;
    if (ps.localPause && ps.ownWindow) p.opened |= 1u;
    const unsigned long long t = NowMs();
    for (unsigned id = 1; id < kPartyPlayerCount; ++id) {
        const Vote& v = ps.guests[id];
        if (t - v.at > SILENCE_MS || !NetLinkPlayerPlays(id)) continue;
        if (v.pausing) p.opened |= 1u << id;
        if (v.held) p.held |= 1u << id;
        if (v.goOn && v.goOn == ps.pauseId) p.goOn |= 1u << id;
    }
    return p;
}

// Our player wants to go on.
void WantsToGoOn() {
    if (!ps.partyOn) return;
    if (IsHost()) {
        LogLine("pause sync: our player (the host) wants to go on");
        ps.model.HostPress(NowMs());
        return;
    }
    if (ps.goOn == ps.pauseId) return;
    ps.goOn = ps.pauseId;
    LogLine("pause sync: our player wants to go on");
    for (int copy = 0; copy < ANNOUNCE_COPIES; ++copy) SendVote();
}

// A flip of the local window. A player's own press changes his vote; a tap of ours (or the World Map relay) does not.
void LocalPauseFlipped(bool nowPaused) {
    ps.localPause = nowPaused;
    const char* word = nowPaused ? "opened" : "closed";
    bool injected = FlipIsOurs(ps.now, ps.ownedUntil, nowPaused, ps.goalOpen);
    if (injected) ps.ownedUntil = 0;
    if (!injected) injected = SceneGuardRelayArmed();
    if (injected) {
        LogLine("pause sync: %s our combat pause to match the party pause", word);
        ps.partyWindow = nowPaused;
        ps.ownWindow = false;
        ps.chasing = false;
        return;
    }
    if (nowPaused) {
        ps.ownWindow = true;
        ps.partyWindow = false;
        ps.closedEarlyMs = 0;
        LogLine("pause sync: our player opened the combat pause (his own window)");
    } else {
        ps.ownWindow = false;
        ps.partyWindow = false;
        LogLine("pause sync: our player closed the combat pause%s", ps.partyOn ? " while the party pause holds" : "");
        if (ps.partyOn && IsHost()) {
            ps.model.HostLeft();
        } else if (ps.partyOn) {
            WantsToGoOn();
            ps.reopenAfterMs = NowMs() + REOPEN_GRACE_MS;  // if the host still holds the party pause by then, we open again
        } else if (!IsHost()) {
            ps.closedEarlyMs = NowMs();  // the host may have made it the party's pause already: it counts as our vote then
        }
    }
    if (!IsHost()) {
        for (int copy = 0; copy < ANNOUNCE_COPIES; ++copy) SendVote();
    }
}

void ShowWhoEnded(std::uint8_t who) {
    wchar_t text[64];
    if (who == kPauseByVote) {
        std::swprintf(text, 64, L"The party voted to go on.");
    } else if (who < kPartyPlayerCount) {
        char name[32];
        NameTagsPlayerName(who, name, sizeof(name));
        std::swprintf(text, 64, L"%hs ended the pause.", name);
    } else {
        return;
    }
    InfoPanelNotice(text, 2500);
    if (who == kPauseByVote) LogLine("pause sync: showing that the party voted to go on");
    else LogLine("pause sync: showing that P%d ended the pause", who + 1);
}

// The pause is over: every window closes, whoever opened it.
void PauseOver(std::uint8_t who) {
    ps.partyOn = false;
    ps.votes = ps.voters = 0;
    ps.goOn = 0;  // the ids start over after 255: this vote must not count for that later pause
    if (ps.localPause && ps.ownWindow) {
        ps.ownWindow = false;
        ps.partyWindow = true;
    }
    ShowWhoEnded(who);
}

// Nobody else is in the game: our pause is the game's own. A window the party opened closes (its friend left).
bool PlayingAlone() {
    for (unsigned id = 1; id < kPartyPlayerCount; ++id)
        if (NetLinkPlayerPlays(id)) return false;
    if (ps.partyOn) LogLine("pause sync: PARTY PAUSE OFF (nobody else is in the game)");
    ps.model = HostPauseModel{};
    ps.partyOn = false;
    ps.votes = ps.voters = 0;
    return true;
}

void DecideAsHost() {
    const unsigned long long t = NowMs();
    if (PlayingAlone()) {
        if (PauseAnnounceDue(t, ps.lastBroadcastMs, false)) SendParty();
        return;
    }
    const Party p = PartyNow();
    const HostPauseModel::Change change = ps.model.Update(p.opened, p.held, p.goOn, t);
    const bool counted = ps.model.On() && (ps.votes != ps.model.Votes() || ps.voters != ps.model.Voters());
    if (change == HostPauseModel::kOn) {
        ps.pauseId = static_cast<std::uint8_t>(ps.pauseId % 255 + 1);
        ps.partyOn = true;
        ps.pausedBy = ps.model.By();
        LogLine("pause sync: PARTY PAUSE ON (player %u paused)", ps.pausedBy + 1);
    } else if (change == HostPauseModel::kOff) {
        LogLine("pause sync: PARTY PAUSE OFF");
        PauseOver(ps.model.EndedBy());
    }
    if (ps.model.On()) {
        ps.votes = ps.model.Votes();
        ps.voters = ps.model.Voters();
    }
    if (change != HostPauseModel::kNone || counted) {
        if (counted) LogLine("pause sync: %u of %u want to go on (%u needed)", PauseCount(ps.votes), ps.voters, PauseVotesNeeded(ps.voters));
        ps.fastUntilMs = t + 1000;
        for (int copy = 0; copy < ANNOUNCE_COPIES; ++copy) SendParty();
    } else if (PauseAnnounceDue(t, ps.lastBroadcastMs, t < ps.fastUntilMs)) {
        SendParty();
    }
}

// The older rule in story scenes, where they can't play on behind the small menu (SceneStartBlocked).
bool ScenesPlayOn() { return LiveMenuBehindScenes(); }

void SceneStartGuard() {
    static bool blocking = false;
    const bool want = SceneStartBlocked(IsHost(), LinkGuardHostHere(), ReadGame<std::int32_t>(gm::SceneKind) == SCENE_STORY, ScenesPlayOn());
    if (want) {
        PadBlock(PadOwner::Scene, PAD_START);
        if (!blocking) LogLine("pause sync: in a story scene: our player's Start does nothing (a guest has no window there)");
        blocking = true;
    } else if (blocking) {
        PadBlock(PadOwner::Scene, 0);
        blocking = false;
        LogLine("pause sync: our player's Start works again (the scene ended, or the host is gone)");
    }
}

// Who paused and how the vote stands, at the top centre, for as long as the party pause holds (renewed every frame). held: it
// stops our game too; a player away from the fight walks on and must not read that he is paused.
void ShowWhoPaused(bool held) {
    static unsigned shown = 0;
    static ULONGLONG since = 0;  // held, but our game hasn't stopped yet
    const std::uint8_t who = ps.partyOn ? ps.pausedBy : kPauseNobody;
    if (who >= kPartyPlayerCount) {
        shown = 0;
        return;
    }
    // The game keeps its last picture while it is paused: a message shown before it stops would stay in it, under every later one.
    if (!held || ps.localPause) since = 0;
    else if (!since) since = GetTickCount64();
    if (since && GetTickCount64() - since < 1000) return;
    char name[32];
    NameTagsPlayerName(who, name, sizeof(name));
    const unsigned votes = PauseCount(ps.votes), needed = PauseVotesNeeded(ps.voters);
    const bool mine = (ps.votes >> NetLinkPlayerId() & 1u) != 0;
    wchar_t text[96];
    if (!held) std::swprintf(text, 96, L"%hs is in the pause menu", name);
    else if (!votes) std::swprintf(text, 96, L"Paused by %hs. Press Start to go on.", name);
    else
        std::swprintf(text, 96, L"Paused by %hs. %u of %u needed to go on.%hs", name, votes, needed,
            !mine ? " Press Start." : IsHost() ? " Press again to decide." : "");
    InfoPanelNotice(text, 500);
    const unsigned line = 1u + who + held * 8u + votes * 16u + needed * 128u + mine * 1024u;
    if (line != shown) {
        if (held) LogLine("pause sync: showing that P%d paused, %u of %u needed to go on", who + 1, votes, needed);
        else LogLine("pause sync: showing that P%d paused; our game goes on", who + 1);
    }
    shown = line;
}

// While the pause holds the player's Start is a vote, not the game's.
void StartIsAVote() {
    const bool holding = ps.partyOn && ps.localPause && !SceneGuardRelayArmed();
    PadBlock(PadOwner::Pause, holding ? PAD_START : 0);
    if (ps.start.Pressed(holding, (PadBlockedHeld() & PAD_START) != 0)) WantsToGoOn();
}

}  // namespace

void PauseShareInit() {
    if (SettingInt("KH2COOP_PAUSE_SYNC", 1) != 1) return;
    ps.enabled = PadInjectEnable();
    ps.session = static_cast<std::uint32_t>(((GetTickCount64() * 2654435761ull) ^ (static_cast<unsigned long long>(GetCurrentProcessId()) << 16)) >> 3) | 1u;
    if (ps.enabled)
        LogLine("pause sync: %s", "on (any player's combat pause pauses the party; more than half go on; the host's second press decides alone; the full menu stays local)");
    else
        LogLine("pause sync: %s", "OFF: the input hook could not be installed");
}

void PauseShareOnPacket(const char* buf, int n) {
    if (!ps.enabled) return;
    std::uint32_t tag = 0;
    if (n < 4) return;
    std::memcpy(&tag, buf, 4);
    const unsigned from = NetLinkReceivePlayerId();
    if (from >= kPartyPlayerCount) return;
    if (tag == TAG_VOTE) {
        if (n != static_cast<int>(sizeof(VoteMsg)) || !IsHost() || from == 0) return;
        VoteMsg m;
        std::memcpy(&m, buf, sizeof(m));
        if (m.rev != PKT_REV || m.buildId != NetLinkBuild()) return;
        Vote& v = ps.guests[from];
        if (m.session == v.session && m.seq <= v.seq) return;  // a duplicate or an old one of the same run
        const bool changed = v.pausing != (m.pausing != 0);
        v.session = m.session;
        v.seq = m.seq;
        v.pausing = m.pausing != 0;
        v.held = m.held != 0;
        v.goOn = m.goOn;
        if (v.inMenu != (m.inMenu != 0))
            LogLine("pause sync: player %u %s (menu 0x%02X)", from,
                m.inMenu ? "is in a menu: enemies leave him while somebody else is free" : "is out of his menu", m.menu);
        v.inMenu = m.inMenu != 0;
        v.at = NowMs();
        if (changed) LogLine("pause sync: player %u is %s his own window", from, v.pausing ? "in" : "out of");
    } else if (tag == TAG_PARTY) {
        if (n != static_cast<int>(sizeof(PartyMsg)) || IsHost() || from != 0) return;
        PartyMsg m;
        std::memcpy(&m, buf, sizeof(m));
        if (m.rev != PKT_REV || m.buildId != NetLinkBuild()) return;
        if (m.session == ps.partySession && m.seq <= ps.partySeq) return;
        ps.partySession = m.session;
        ps.partySeq = m.seq;
        ps.partyAt = NowMs();
        const bool on = m.on != 0;
        if (on) {
            ps.pausedBy = m.who;
            ps.votes = m.votes;
            ps.voters = m.voters;
        }
        ps.pauseId = m.id;
        if (on != ps.partyOn) {
            LogLine("pause sync: the host says the party pause is %s", on ? "ON" : "OFF");
            if (on) {
                ps.partyOn = true;
                ps.reopenAfterMs = 0;
                if (ps.closedEarlyMs && NowMs() - ps.closedEarlyMs < EARLY_CLOSE_MS && m.who == NetLinkPlayerId()) {
                    WantsToGoOn();
                    ps.reopenAfterMs = NowMs() + REOPEN_GRACE_MS;
                }
                ps.closedEarlyMs = 0;
            } else {
                PauseOver(m.who);
            }
        }
    }
}

void PauseShareOnPeerRestart(unsigned playerId) {
    if (playerId >= kPartyPlayerCount) return;
    ps.guests[playerId] = Vote{};
    if (playerId == 0) {
        ps.partySession = 0;
        ps.partySeq = 0;
        ps.goOn = 0;
        if (ps.partyOn) {
            LogLine("pause sync: the host restarted: its party pause is gone");
            PauseOver(kPauseNobody);
        }
    }
}

// A pause kept from another party would open again each time its window closes (a friend who leaves while the host
// has paused, then hosts).
void PauseShareSetRole() {
    SyncState fresh;
    fresh.enabled = ps.enabled;
    fresh.now = ps.now;
    fresh.localPause = ps.localPause;
    fresh.ownWindow = ps.ownWindow || ps.partyWindow;  // a window that is up is his own to close
    fresh.session = ps.session;
    fresh.mySeq = ps.mySeq;
    fresh.menu = ps.menu;
    ps = fresh;
    PadBlock(PadOwner::Pause, 0);
}

void PauseShareDebugRestart() {
    ps.session = (ps.session * 2654435761u + 0x9E3779B9u) | 1u;
    ps.mySeq = 0;
    LogLine("pause sync: debug: new session %08X, sequence from 1", ps.session);
}

bool PauseShareInOwnWindow() { return ps.enabled && ps.localPause && ps.ownWindow && !IsHost(); }

bool PauseSharePartyPaused() { return ps.enabled && ps.partyOn; }

bool PauseShareInMenu(unsigned playerId) {
    if (!ps.enabled || playerId >= kPartyPlayerCount) return false;
    const Vote& v = ps.guests[playerId];  // only the host gets votes
    return v.inMenu && NowMs() - v.at <= SILENCE_MS;
}

int PauseShareEvent(std::uintptr_t list, int event) {
    constexpr int kNoPress = -1, kBack = -2, kBackToo = -4;
    constexpr std::uint16_t kResume = 6;
    if (!ps.enabled || !ps.partyOn || !ps.localPause || event == kNoPress || SceneGuardRelayArmed()) return event;
    if (ReadGame<std::uint8_t>(gm::MenuState) != MENU_LIGHT_PAUSE || ReadGame<std::uintptr_t>(gm::MenuRoot) != list) return event;
    const int rows = *reinterpret_cast<const volatile std::int16_t*>(list + 0x16);
    const auto items = ReadGame<const std::uint16_t*>(gm::MenuItems);
    const bool resume = event >= 0 && event < rows && rows <= 16 && items && items[event] == kResume;
    if (!resume && event != kBack && event != kBackToo) return event;
    if (NowMs() - ps.injectedMs < INJECTED_MS) return event;
    WantsToGoOn();
    return kNoPress;
}

void PauseShareFrame() {
    if (!ps.enabled) return;
    ps.now += 1;

    const std::uint8_t menu = ReadGame<std::uint8_t>(gm::MenuState);
    const bool gameOver = OnGameOverScreen();
    bool paused = (menu == MENU_LIGHT_PAUSE) && !gameOver;
    static unsigned long long s_noListSince = 0, s_smallSince = 0;
    if (menu != MENU_LIGHT_PAUSE) s_smallSince = 0;
    else if (!s_smallSince) s_smallSince = NowMs();
    if (paused) paused = !LostLinkMenuUp() && !LiveMenuInScene();
    const SmallList list = paused ? WhichList() : SmallList::kPause;
    if (list != SmallList::kNotYet) s_noListSince = 0;
    else if (!s_noListSince) s_noListSince = NowMs();
    if (list == SmallList::kResult) paused = false;
    if (list == SmallList::kNotYet && NowMs() - s_noListSince < NO_LIST_MS) paused = ps.localPause;
    if (paused && ResultSyncMission() && NowMs() - s_smallSince < NEW_LIST_MS) paused = ps.localPause;  // the list of the last pause may still be there

    const bool menuChanged = (menu != MENU_CLOSED) != (ps.menu != MENU_CLOSED);
    ps.menu = menu;
    if (paused != ps.localPause) LocalPauseFlipped(paused);
    if (menuChanged && !IsHost()) {
        for (int copy = 0; copy < ANNOUNCE_COPIES; ++copy) SendVote();
    }
    SceneStartGuard();
    StartIsAVote();

    if (IsHost()) {
        DecideAsHost();
    } else {
        // the host's word is only good while it keeps talking (it restarted or left: nothing may stay stuck)
        if (ps.partyOn && NowMs() - ps.partyAt > SILENCE_MS) {
            LogLine("pause sync: the host has been silent: the party pause is over here");
            PauseOver(kPauseNobody);
        }
        const unsigned long long t = NowMs();
        const bool telling = menu != MENU_CLOSED || (ps.partyOn && ps.goOn == ps.pauseId);
        if (PauseAnnounceDue(t, ps.lastVoteSentMs, false) && telling) SendVote();
        else if (t - ps.lastVoteSentMs >= 4ull * kPauseResendMs) SendVote();
    }

    const bool inStory = ReadGame<std::int32_t>(gm::SceneKind) == SCENE_STORY;
    const bool storyScene = inStory && !ScenesPlayOn();
    bool fighting = ReadGame<std::uint32_t>(gm::kAntiInBattle) != 0 || MissionPauses();
    if (fighting) fighting = ReadGame<std::uint8_t>(gm::kInField) != 0 && (!inStory || storyScene);
    ShowWhoPaused(menu != MENU_CLOSED || fighting || storyScene);

    // What the party pause asks of our window.
    const bool needOpen = ps.partyOn && !ps.localPause && NowMs() >= ps.reopenAfterMs;
    const bool needClose = !ps.partyOn && ps.localPause && ps.partyWindow;
    if (!needOpen && !needClose) {
        ps.chasing = false;
        ps.taps = 0;
        return;
    }
    if (!ps.chasing || ps.goalOpen != needOpen) {
        ps.chasing = true;
        ps.goalOpen = needOpen;
        ps.taps = 0;
    }
    if (SceneGuardRelayArmed()) {  // on the World Map the host's own Start reaches us through the pad relay
        ps.chasing = false;
        return;
    }
    if (ps.now - ps.lastTap < PRESS_GAP) return;
    if (ps.taps >= PRESS_LIMIT) {
        LogLine("pause sync: gave up matching the party pause after 3 presses (menu 0x%02X)", menu);
        ps.chasing = false;
        ps.reopenAfterMs = NowMs() + GIVE_UP_RETRY_MS;  // try again in a few seconds
        ps.taps = 0;
        return;
    }

    bool doTap = false;
    if (needOpen) doTap = menu == MENU_CLOSED && (fighting || storyScene);
    else doTap = menu == MENU_LIGHT_PAUSE && !gameOver;

    if (doTap) {
        PadInject(PAD_START, PRESS_HOLD);
        ps.lastTap = ps.now;
        ps.ownedUntil = ps.now + PRESS_GAP;
        ps.injectedMs = NowMs();
        ps.taps += 1;
    } else if (ps.taps == 0 && ps.now % 120 == 0) {
        LogLine("pause sync: not matching the party pause (%s; we're %s)", needOpen ? "open" : "close",
            menu == MENU_CLOSED ? "not in a fight or a mission" : "in another menu");
    }
}

}  // namespace kh2coop
