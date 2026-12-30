// The party votes: Skip Scene in a story scene's small menu, Continue at Game Over and Retry / Quit of a mission. Load
// at Game Over is the host's alone; a guest's row there reads Return to Title. More than half of the players decide; the
// host's second pick of the same row decides alone.
//
// Every list of the game takes its input from exe+0x2F9440, which native_config.cpp hooks: a pick of one of those rows
// becomes a vote there and the list never hears of it. A friend sends its vote to the host ("KH2(") for as long as it
// stands; the host counts and tells everybody ("KH2)"). Once enough players picked a row, the host's own list gets that
// pick (PartyVoteMake), and from there everything runs as when the host alone chooses: skip_sync.cpp, game_over.cpp and
// result_sync.cpp carry it to the friends.
//
// A vote is gone when its scene ended or its list closed, or when its player is silent for kVoteLivesMs.
#include "party_vote.hpp"

#include <windows.h>

#include <cstdio>
#include <cstring>
#include <cwchar>

#include "avatar_link.hpp"
#include "common.hpp"
#include "diag_hud.hpp"
#include "game_over.hpp"
#include "link_watch.hpp"
#include "name_tags.hpp"
#include "native_config.hpp"
#include "party_link.hpp"
#include "party_vote_rules.hpp"
#include "puppet.hpp"
#include "result_sync.hpp"
#include "skip_sync.hpp"

namespace kh2coop {
namespace {

using namespace party_vote;
using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using Addr = std::uintptr_t;

constexpr Addr kMenuId = 0x7435D0, kMenuRoot = 0xBEF528, kMenuItems = 0xBEF538;  // the small menu's list and its row ids
constexpr Addr kMenuTables = 0x2A11498;  // -> u32, count, 0x40-byte lists: +2 rows, +4 {row id, text id} ...
constexpr Addr kScenePhase = 0xB65210, kSceneName = 0xB65578;
constexpr u8 kSmallMenu = 8, kNoMenu = 0xFF;
constexpr int kNoPress = -1, kEventBack = -2;
constexpr unsigned kResendMs = 400, kVoteLivesMs = 3000, kSaidMs = 4000, kAskMs = 5000;
constexpr int kCounterSlot = 46, kCounterX = -64, kCounterY = 385, kCounterSize = 0x0C;  // bottom left, beside the subtitles
constexpr u32 kCounterColor = 0x80F0F0F0;
constexpr int kAskSlot = 47, kAskX = 256, kAskY = 346, kAskSize = 0x14;  // under the rows of the Game Over menu

constexpr u32 kVoteTag = 0x2832484B, kCountTag = 0x2932484B;  // "KH2(", "KH2)"
constexpr u16 kVersion = 1;
#pragma pack(push, 1)
struct Head {
    u32 tag;
    u16 version;
    u32 build, session, seq;
    u8 kind;
    u32 key;
};
struct VotePacket {
    Head head;
    u8 option, press;
};
struct CountPacket {
    Head head;
    u8 players;
    u8 option[kPartyPlayerCount];
};
#pragma pack(pop)

struct Heard {
    Ballot ballot;
    u32 session = 0, seq = 0;
    std::uint64_t at = 0;
    u8 carriedOut = 0;  // its pick with this number has been done
};

bool g_on = false;
u32 g_session = 0, g_seq = 0;
Ballot g_mine;
u8 g_presses = 0;
HostPicks g_picks;
Heard g_heard[kPartyPlayerCount];  // host: [0] is unused, our own vote is g_mine
CountPacket g_count{};             // what everybody sees: the host's own, or the last one heard
u32 g_countSession = 0, g_countSeq = 0;
std::uint64_t g_countAt = 0, g_sentAt = 0;
CountPacket g_said{};  // what the player was told last
HostScenes g_hostScenes;  // friend
Topic g_ourScene;         // friend: the scene that runs here
int g_make = 0;        // the row our own list picks by itself
bool g_closeScene = false;
bool g_titleRow = false;            // friend: the Load row on screen reads Return to Title
std::uint64_t g_titleAskedUntil = 0;  // friend: a second pick of it before then goes there

template <typename T>
T Read(Addr rva) {
    return *reinterpret_cast<const volatile T*>(GameBase() + rva);
}

bool IsHost() { return NetLinkPlayerId() == 0; }

unsigned Players() {
    unsigned n = 1;
    for (unsigned id = 0; id < kPartyPlayerCount; ++id) {
        if (id != NetLinkPlayerId() && NetLinkPlayerPlays(id)) ++n;
    }
    return n;
}

u32 HashOf(const char* text) {
    u32 h = 2166136261u;
    for (int i = 0; i < 32 && text[i]; ++i) h = (h ^ static_cast<unsigned char>(text[i])) * 16777619u;
    return h ? h : 1;
}

// The rows of the open small menu; 0 without one.
int Rows(const u16*& items) {
    if (Read<u8>(kMenuId) != kSmallMenu) return 0;
    const Addr root = Read<Addr>(kMenuRoot);
    items = Read<const u16*>(kMenuItems);
    if (!root || !items) return 0;
    const int count = *reinterpret_cast<const volatile std::int16_t*>(root + 0x16);
    return count >= 1 && count <= 16 ? count : 0;
}

int RowOf(int option) {
    const u16* items = nullptr;
    const int count = Rows(items);
    for (int i = 0; i < count; ++i)
        if (OptionOf(items[i]) == option) return i;
    return -1;
}

Topic TopicNow() {
    if (DefeatChoiceShown()) return {Kind::kGameOver, 1};
    if (Read<std::int32_t>(kScenePhase) == 3) return {Kind::kSkip, HashOf(reinterpret_cast<const char*>(GameBase() + kSceneName))};
    if (RowOf(kRetry) >= 0 || RowOf(kQuit) >= 0) return {Kind::kResult, ResultSyncMission()};
    return {};
}

Head HeadOf(u32 tag, const Topic& topic) {
    return {tag, kVersion, NetLinkBuild(), g_session, ++g_seq, static_cast<u8>(topic.kind), topic.key};
}

void SendMine() {
    const VotePacket p{HeadOf(kVoteTag, g_mine.topic), g_mine.option, g_mine.press};
    NetLinkSendRawTo(0, &p, sizeof p);
    g_sentAt = GetTickCount64();
}

const char* OptionName(int option) {
    constexpr const char* kNames[] = {"-", "Load", "Continue", "Retry", "Quit", "Skip"};
    return option >= 0 && option <= kSkipScene ? kNames[option] : "?";
}

// Our player's pick becomes our vote.
void Vote(const Topic& topic, int option) {
    const bool counted = g_count.option[NetLinkPlayerId() % kPartyPlayerCount] == option;  // no longer, once it was carried out
    if (g_mine.option == option && Same(g_mine.topic, topic) && counted) return;
    g_mine = {topic, static_cast<u8>(option), ++g_presses};
    LogLine("party vote: our player votes for %s", OptionName(option));
    if (!IsHost()) SendMine();
}

// Host: everybody's votes that stand, in player order.
void Ballots(Ballot (&out)[kPartyPlayerCount]) {
    const std::uint64_t now = GetTickCount64();
    out[0] = g_mine;
    for (unsigned id = 1; id < kPartyPlayerCount; ++id) {
        const Heard& h = g_heard[id];
        const bool stands = h.ballot.option && now - h.at < kVoteLivesMs && h.ballot.press != h.carriedOut && NetLinkPlayerPlays(id);
        out[id] = stands ? h.ballot : Ballot{};
    }
}

// The votes for this pick are used up: a list that comes back (the host backed out of its load list) starts from none.
void CarriedOut(const char* how, const Topic& topic, int option) {
    LogLine("party vote: %s (%s)", OptionName(option), how);
    for (Heard& h : g_heard)
        if (Same(h.ballot.topic, topic)) h.carriedOut = h.ballot.press;
    g_mine = Ballot{};
    g_picks.Clear();
}

void CountVotes(Topic topic) {
    Ballot ballots[kPartyPlayerCount];
    Ballots(ballots);
    if (topic.kind == Kind::kNone) {  // a friend votes in its own pause of our mission: everybody hears of it
        const Topic mission{Kind::kResult, ResultSyncMission()};
        for (const Ballot& b : ballots)
            if (mission.key && b.option && Same(b.topic, mission)) topic = mission;
    }
    const unsigned players = Players();
    CountPacket now{};
    now.head.kind = static_cast<u8>(topic.kind);
    now.head.key = topic.key;
    now.players = static_cast<u8>(players);
    for (unsigned id = 0; id < kPartyPlayerCount; ++id)
        now.option[id] = Same(ballots[id].topic, topic) ? ballots[id].option : 0;
    const bool changed = now.head.kind != g_count.head.kind || now.head.key != g_count.head.key || now.players != g_count.players ||
                         std::memcmp(now.option, g_count.option, sizeof now.option) != 0;
    const std::uint64_t t = GetTickCount64();
    if (changed || (topic.kind != Kind::kNone && t - g_sentAt >= kResendMs)) {
        now.head = HeadOf(kCountTag, topic);
        for (int copy = changed ? 2 : 1; copy; --copy) NetLinkSendRaw(&now, sizeof now);
        g_sentAt = t;
        g_count = now;
        g_countAt = t;
    }
    const int winner = topic.kind == Kind::kNone || g_make ? 0 : Winner(topic, ballots, kPartyPlayerCount, players);
    if (!winner || (topic.kind != Kind::kSkip && RowOf(winner) < 0)) return;  // Retry and Quit need our own list
    g_make = winner;
    CarriedOut("enough players want it", topic, winner);
}

// What the players read: each new vote as it comes, and the standing at a list that stays up.
void Tell() {
    const std::uint64_t now = GetTickCount64();
    const Kind kind = static_cast<Kind>(g_count.head.kind);
    if (kind == Kind::kNone || now - g_countAt > kVoteLivesMs) {
        g_said = CountPacket{};
        return;
    }
    const bool sameTopic = g_said.head.kind == g_count.head.kind && g_said.head.key == g_count.head.key;
    static wchar_t text[96];
    static std::uint64_t until = 0;
    for (unsigned id = 0; id < kPartyPlayerCount; ++id) {
        const int option = g_count.option[id];
        if (!option || (sameTopic && g_said.option[id] == option)) continue;
        unsigned votes = 0;
        for (const u8 other : g_count.option) votes += other == option;
        const bool mine = id == NetLinkPlayerId();
        char name[32] = "You";
        if (!mine) NameTagsPlayerName(id, name, sizeof name);
        const char* const again = mine && IsHost() && kind != Kind::kSkip ? " Pick it again to decide." : "";
        std::swprintf(text, 96, L"%hs voted: %hs. %u of %u needed.%hs", name, OptionName(option), votes, Needed(g_count.players), again);
        LogLine("party vote: showing that P%u voted for %s (%u of %u needed)", id + 1, OptionName(option), votes, Needed(g_count.players));
        until = now + kSaidMs;
    }
    g_said = g_count;
    bool any = false;
    for (const u8 option : g_count.option) any = any || option;
    if (any && (now < until || kind != Kind::kSkip)) InfoPanelNotice(text, 300);
}

// At Game Over: who picked Return to Title. Its game stays in the party, so nothing else says that it is gone.
void TellWhoLeft() {
    static bool played[kPartyPlayerCount] = {};
    static wchar_t text[64];
    static std::uint64_t until = 0;
    const bool over = DefeatChoiceShown();  // not while the host's Load takes everybody there
    for (unsigned id = 0; id < kPartyPlayerCount; ++id) {
        const bool plays = over && id != NetLinkPlayerId() && NetLinkPlayerPlays(id);
        PeerPose pose{};
        if (over && played[id] && !plays && NetLinkPlayerRecent(id, pose, kPresentPoseMs)) {
            char name[32] = "";
            NameTagsPlayerName(id, name, sizeof name);
            std::swprintf(text, 64, L"%hs went back to the title.", name);
            until = GetTickCount64() + kSaidMs;
            LogLine("party vote: showing that P%u went back to its title", id + 1);
        }
        played[id] = plays;
    }
    if (GetTickCount64() < until) InfoPanelNotice(text, 300);
}

// Friend: Return to Title. The first pick says what it does, a second one goes: one slip must not cost the fight.
void PickTitle(const Topic& topic) {
    const std::uint64_t now = GetTickCount64();
    const bool again = g_picks.Again(topic, kLoad, now) && now < g_titleAskedUntil;
    LogLine("party vote: our player picks Return to Title%s", again ? " again" : "");
    g_titleAskedUntil = again ? 0 : now + kAskMs;
    if (!again) return;
    g_picks.Clear();
    if (g_mine.option) {
        g_mine = Ballot{};
        SendMine();
    }
    DefeatReturnToTitle();
}

// The text id of a row of the game's small menus; -1 when no list has it.
int TextOfRow(int row) {
    const Addr table = Read<Addr>(kMenuTables);
    const int lists = table ? *reinterpret_cast<const int*>(table + 4) : 0;
    for (int i = 0; i < lists && i < 256; ++i) {
        const Addr record = table + 8 + 0x40 * static_cast<Addr>(i);
        const int rows = *reinterpret_cast<const u8*>(record + 2);
        for (int r = 0; r < rows && r < 4; ++r)
            if (reinterpret_cast<const u16*>(record + 4)[2 * r] == row) return reinterpret_cast<const u16*>(record + 4)[2 * r + 1] & 0x7FFF;
    }
    return -1;
}

// Bottom left of the scene while a vote to skip it stands: how many of the players want to.
void ShowCounter(const Topic& topic) {
    static unsigned shown = 0;
    unsigned votes = 0;
    const Topic counted{static_cast<Kind>(g_count.head.kind), g_count.head.key};
    if (topic.kind == Kind::kSkip && Same(topic, counted) && GetTickCount64() - g_countAt <= kVoteLivesMs)
        for (const u8 option : g_count.option) votes += option == kSkipScene;
    const unsigned now = votes ? votes << 8 | g_count.players : 0;
    if (now == shown) return;
    shown = now;
    if (!now) {
        ScreenTextClear(kCounterSlot);
        return;
    }
    char text[16];
    std::snprintf(text, sizeof text, "Skip %u/%u", votes, static_cast<unsigned>(g_count.players));
    ScreenTextSet(kCounterSlot, text, kCounterX, kCounterY, kCounterColor, kCounterSize, 0, kScreenTextAlways);
    LogLine("party vote: the scene's counter shows %s", text);
}

// What a second pick does at Game Over, under the two rows: a friend's Return to Title, or the host's Continue while votes are missing.
void ShowAsk() {
    static const char* shown = nullptr;
    const char* now = nullptr;
    if (GetTickCount64() < g_titleAskedUntil) now = "Pick it again to leave. The others play on.";
    else if (IsHost() && g_mine.option == kContinue && g_mine.topic.kind == Kind::kGameOver && GameOverScreenUp() && PartyVoteOn())
        now = "Pick Continue again to go on without waiting.";
    if (now == shown) return;
    shown = now;
    if (now) ScreenTextSet(kAskSlot, now, kAskX, kAskY, kCounterColor, kAskSize, 2, kScreenTextAlways);
    else ScreenTextClear(kAskSlot);
}

}  // namespace

bool PartyVoteEnabled() { return g_on; }

bool PartyVoteOn() {
    if (!g_on || !CoopOn() || (!IsHost() && !LinkGuardHostHere())) return false;
    return Players() > 1;
}

int PartyVoteEvent(Addr list, int event) {
    if (!g_on || Read<u8>(kMenuId) != kSmallMenu || Read<Addr>(kMenuRoot) != list) return event;
    const u16* items = nullptr;
    const int count = Rows(items);
    if (!count) return event;
    if (g_make) {
        const int row = RowOf(g_make);
        if (row >= 0) {
            if (g_make == kSkipScene) SkipShareLetNext();
            g_make = 0;
            return row;
        }
    }
    const Topic topic = TopicNow();
    if (g_closeScene) {
        if (RowOf(kSkipScene) >= 0) return kEventBack;
        g_closeScene = false;
    }
    if (event < 0 || event >= count) return event;
    const int option = OptionOf(items[event]);
    if (topic.kind == Kind::kGameOver && option == kLoad) {
        if (IsHost()) {
            if (PartyVoteOn()) CarriedOut("the host's own choice", topic, option);  // votes given before are not for the next list
            return event;
        }
        if (!g_titleRow && !PartyVoteOn()) return event;
        PickTitle(topic);
        return kNoPress;
    }
    if (!Votable(topic.kind, option) || !PartyVoteOn()) return event;
    if (IsHost()) {
        if (ResultSyncDebugPressing()) return event;
        const bool again = g_picks.Again(topic, option, GetTickCount64());
        Vote(topic, option);
        if (again) {
            CarriedOut("the host picked it again", topic, option);
            if (option == kSkipScene) SkipShareLetNext();
            return event;
        }
    } else {
        if (topic.kind == Kind::kSkip && SkipShareOwnSkipAllowed()) return event;
        if (topic.kind == Kind::kGameOver && DefeatOwnChoice()) return event;
        if (option == kRetry || option == kQuit) {
            if (ResultSyncOwnAllowed()) return event;
            if (ResultSyncPressing(option)) return event;
        }
        Vote(topic, option);
    }
    return topic.kind == Kind::kSkip ? kEventBack : kNoPress;  // the scene's menu closes, the other lists stay up
}

bool PartyVoteScenePressed() {
    if (!PartyVoteOn()) return true;
    const Topic topic = TopicNow();
    if (topic.kind != Kind::kSkip) return true;
    const bool again = IsHost() && g_picks.Again(topic, kSkipScene, GetTickCount64());
    Vote(topic, kSkipScene);
    if (again) CarriedOut("the host pressed again", topic, kSkipScene);
    return again;
}

bool PartyVoteHostPassedScene() {
    const std::uint64_t now = GetTickCount64();
    return g_on && !IsHost() &&
           g_hostScenes.Passed(TopicNow(), {static_cast<Kind>(g_count.head.kind), g_count.head.key}, now - g_countAt <= kVoteLivesMs, now);
}

void PartyVoteMake(int option) { g_make = option; }

void PartyVoteCloseSceneMenu() { g_closeScene = true; }

// The Skip row reads "Skip for Everyone" in the host's menu once its own vote is in; a guest's Load row at Game Over reads
// "Return to Title", it has no save here to load. An open menu keeps the texts it was made with: see ShowAsk.
const u8* PartyVoteMessage(int id) {
    static u8 skip[32], title[32];
    static int skipText = 0, loadText = 0;
    if (!g_on) return nullptr;
    if (IsHost()) {
        if (g_mine.option != kSkipScene) return nullptr;
        if (!skipText) skipText = TextOfRow(kSkipScene);
        if (!skip[0]) NativeConfigEncode("Skip for Everyone", skip, sizeof skip);
        return (id & 0x7FFF) == skipText && Same(g_mine.topic, TopicNow()) ? skip : nullptr;
    }
    if (!GameOverScreenUp()) return nullptr;
    if (!loadText) loadText = TextOfRow(kLoad);
    if ((id & 0x7FFF) != loadText) return nullptr;
    const bool before = g_titleRow;
    g_titleRow = PartyVoteOn();
    if (g_titleRow != before) LogLine("party vote: our second row reads %s", g_titleRow ? "Return to Title" : "Load Game");
    if (!title[0]) NativeConfigEncode("Return to Title", title, sizeof title);
    return g_titleRow ? title : nullptr;
}

void PartyVoteInit() {
    if (SettingInt("KH2COOP_PARTY_VOTE", 1) != 1) {
        LogLine("party vote: off (PARTY_VOTE=0): the host alone skips scenes and chooses at Game Over");
        return;
    }
    g_on = true;
    PartyVoteSetRole();
    LogLine("party vote: on: more than half of the players skip a scene, retry or quit; the host's second pick decides alone");
}

void PartyVoteSetRole() {
    LARGE_INTEGER ticks;
    QueryPerformanceCounter(&ticks);
    g_session = (static_cast<u32>(ticks.QuadPart) ^ (GetCurrentProcessId() * 2654435761u)) | 1u;
    g_seq = g_countSession = g_countSeq = 0;
    g_mine = Ballot{};
    g_picks.Clear();
    for (Heard& h : g_heard) h = Heard{};
    g_count = g_said = CountPacket{};
    g_hostScenes = HostScenes{};
    g_make = 0;
    g_closeScene = g_titleRow = false;
    g_titleAskedUntil = 0;
}

void PartyVoteOnPeerRestart(unsigned playerId) {
    if (playerId < kPartyPlayerCount) g_heard[playerId] = Heard{};
    if (playerId != 0) return;
    g_count = CountPacket{};
    g_hostScenes = HostScenes{};
}

void PartyVoteOnPacket(const char* buf, int n) {
    if (!g_on || n < static_cast<int>(sizeof(Head))) return;
    Head head;
    std::memcpy(&head, buf, sizeof head);
    if (head.version != kVersion || head.build != NetLinkBuild() || head.kind > static_cast<u8>(Kind::kResult)) return;
    const unsigned from = NetLinkReceivePlayerId();
    if (head.tag == kVoteTag && IsHost()) {
        if (n != sizeof(VotePacket) || from == 0 || from >= kPartyPlayerCount) return;
        VotePacket p;
        std::memcpy(&p, buf, sizeof p);
        Heard& h = g_heard[from];
        const bool newSession = p.head.session != h.session;
        if (!newSession && p.head.seq <= h.seq) return;
        if (newSession) h = Heard{};
        h.session = p.head.session;
        h.seq = p.head.seq;
        h.at = GetTickCount64();
        const Kind kind = static_cast<Kind>(p.head.kind);
        const u8 option = Votable(kind, p.option) ? p.option : 0;
        if (option != h.ballot.option || p.press != h.ballot.press)
            LogLine("party vote: player %u %s %s", from + 1, option ? "votes for" : "takes back", OptionName(option ? option : h.ballot.option));
        h.ballot = {{kind, p.head.key}, option, p.press};
    } else if (head.tag == kCountTag && !IsHost()) {
        if (n != sizeof(CountPacket) || from != 0) return;
        if (head.session == g_countSession && head.seq <= g_countSeq) return;
        g_countSession = head.session;
        g_countSeq = head.seq;
        std::memcpy(&g_count, buf, sizeof g_count);
        g_countAt = GetTickCount64();
        if (static_cast<Kind>(g_count.head.kind) == Kind::kSkip) g_hostScenes.Named(g_count.head.key, g_countAt);
    }
}

void PartyVoteFrame() {
    if (!g_on) return;
    const Topic topic = TopicNow();
    if (Read<u8>(kMenuId) == kNoMenu) g_closeScene = false;
    if (topic.kind != Kind::kSkip && RowOf(kSkipScene) >= 0) g_closeScene = true;  // its scene is over
    if (g_make && topic.kind == Kind::kNone) g_make = 0;
    if (g_ourScene.kind == Kind::kSkip && !Same(g_ourScene, topic)) g_hostScenes.Ended(g_ourScene.key);
    g_ourScene = topic;
    if (g_mine.option && !Same(g_mine.topic, topic)) {
        g_mine = Ballot{};
        if (!IsHost()) SendMine();
    }
    if (IsHost()) {
        if (!g_mine.option) g_picks.Clear();
        CountVotes(topic);
        if (g_make == kSkipScene && RowOf(kSkipScene) < 0 && SkipShareSkipNow("the party voted")) g_make = 0;
    } else if (g_mine.option && GetTickCount64() - g_sentAt >= kResendMs) {
        SendMine();
    }
    if (!GameOverScreenUp()) {
        g_titleRow = false;
        g_titleAskedUntil = 0;
    }
    Tell();
    TellWhoLeft();
    ShowAsk();
    ShowCounter(topic);
}

}  // namespace kh2coop
