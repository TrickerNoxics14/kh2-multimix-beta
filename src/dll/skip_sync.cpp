// Cutscene skipping is host-authoritative.
//
// The party votes for a skip (party_vote.cpp) and the host carries it out. When it does, it sends a short notice to the
// other players, whose games then skip the same scene as soon as that is possible (a scene is
// running and the pause menu is shut). While a host is connected, a guest's own Skip Scene
// request is only a vote, except in a scene the host has already skipped. Setting
// KH2COOP_SKIP_SYNC=0 (or SKIP_SYNC=0 in the ini) disables all of it.
//
// A friend keeps every host skip it has not carried out yet: a host can skip two or three scenes of a chain before a
// slow friend has loaded the first one.
//
// Two more rules keep a friend from being stranded in a scene:
//  - Every notice carries its host's session number. A host that starts over (a crash and a new game, a new host)
//    numbers its notices from 1 again; without the session number, ids a friend remembers from the old host's session
//    would swallow the new host's first ones as duplicates. A new session makes the friend forget the old one's ids,
//    waiting skips and skipped scenes.
//  - When the host leaves the scene a friend is still in (the load barrier gave up waiting for the friend's own script
//    to move it, load_barrier.cpp), the friend ends its own copy of that scene itself; its own Skip Scene is let
//    through meanwhile.

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "follow.hpp"
#include "link_watch.hpp"
#include "party_vote.hpp"
#include "scene_guard.hpp"
#include "reliable_link.hpp"
#include "sender_rules.hpp"
#include "skip_sync.hpp"

namespace kh2coop {
namespace {

// Addresses below are relative to the game executable's load address.
constexpr std::uintptr_t kSkipFuncRva    = 0x2CFCD0;  // the function behind the pause menu's Skip Scene entry
constexpr std::uintptr_t kSkipFlagAddr   = 0xB64F9C;  // byte, set to 1 to finish the scene on the next frame
constexpr std::uintptr_t kFrameCountAddr = 0xB64F98;  // signed 32-bit frames elapsed in the scene
constexpr std::uintptr_t kPhaseAddr      = 0xB65210;  // scene phase: 3 while running, 4 while winding down
constexpr std::uintptr_t kNameAddr       = 0xB65578;  // NUL-terminated scene name text
constexpr std::uintptr_t kMenuAddr       = 0x7435D0;  // byte, 0xFF when no menu is open
constexpr std::uintptr_t kKindAddr       = 0x9006B4;  // 32-bit: 1 = field, 4 = title, 5 = cutscene only

constexpr std::int32_t kPhaseRunning = 3;
constexpr std::uint32_t kKindMovieOnly = 5;
constexpr std::uint8_t kMenuClosed = 0xFF;

// Wire format of the skip notice.
constexpr std::uint32_t kNoticeMagic = 0x4B32484B;  // spells "KH2K" in memory order
constexpr std::uint16_t kNoticeVersion = 2;
constexpr int kNameLen = 32;

#pragma pack(push, 1)
struct SkipNotice {
    std::uint32_t magic;
    std::uint16_t version;
    std::uint32_t build;
    std::uint32_t session;  // the sender's session: never 0; a new one whenever its ids start from 1 again
    std::uint32_t id;
    char scene[kNameLen];
};
#pragma pack(pop)
static_assert(sizeof(SkipNotice) == 50, "SkipNotice must stay 50 bytes");
static_assert(sizeof(SkipNotice) <= kReliableMaxInner, "SkipNotice rides the reliable channel");

// How long a host skip waits for its scene. A scene that hasn't started yet gets a minute (a slow load, behind
// earlier scenes of the chain the host skipped too); one that is already running waits for our pause menu to close
// as long as it keeps running (capped at a minute).
constexpr std::uint64_t kWaitFrames = 3600;
constexpr std::uint64_t kRunningCapFrames = 3600;
// The host sends each notice again every half second for 10 s, so a friend that lost the first burst still gets it.
constexpr std::uint64_t kResendEvery = 30;
constexpr std::uint64_t kResendFor = 600;
constexpr std::uint32_t kMaxRefusalLogs = 50;
// Skips waiting on a friend, notices the host is still sending, ids a friend has seen, scenes the host skipped.
constexpr int kQueueMax = 8;
constexpr int kRecentMax = 8;
constexpr int kSeenMax = 32;
constexpr int kSkippedMax = 16;
// A scene the host skipped stays skippable by the friend itself for its next play only (up to 2 minutes): a replay
// of it later (a retry after Game Over) is the host's to skip again.
constexpr std::uint64_t kSkippedFrames = 7200;
constexpr std::uint32_t kMaxLetThroughLogs = 50;
// A friend whose scene the host has left keeps trying to end it (its pause menu may be open) for up to a minute.
constexpr std::uint64_t kLeftCapFrames = 3600;

using SkipSceneFn = void(__fastcall*)();
const std::uint8_t kSkipFuncPrologue[8] = {0xC6, 0x05, 0xC5, 0x52, 0x89, 0x00, 0x01, 0xE9};

// A host skip that arrived but has not been carried out yet.
struct QueuedSkip {
    bool armed = false;
    bool sawItRun = false;  // our copy of that scene has been running since the skip arrived
    char scene[kNameLen] = {};
    std::uint64_t deadline = 0;
};

// Host: a notice it is still sending again.
struct RecentNotice {
    SkipNotice msg = {};
    std::uint64_t until = 0;
};

// Friend: a scene the host skipped (our own Skip Scene is let through in it).
struct SkippedScene {
    char scene[kNameLen] = {};
    std::uint64_t until = 0;
    bool seen = false;  // our copy of it has run since; the record ends when that play ends
};

// Friend: the host has left the scene we are in, so ours is ended as soon as the game allows it.
struct LeftScene {
    bool armed = false;
    char scene[kNameLen] = {};
    char why[64] = {};
    std::uint64_t deadline = 0;
    std::uint64_t nextTry = 0;  // the game refused the last try: not before this tick
};

bool s_enabled = false;
bool s_isHost = false;
bool s_selfInvoked = false;  // set while we call the real function ourselves
bool s_letNext = false;      // the next Skip Scene is decided: no vote about it
std::uint64_t s_tick = 0;
std::uint32_t s_noticesSent = 0;
bool s_quiet = false;  // testing: our notices are not sent (as if they were lost)
std::uint32_t s_session = 0;      // host: the session number of our notices
std::uint32_t s_hostSession = 0;  // friend: the session of the host whose ids we remember (0 = none yet)
LeftScene s_left;
RecentNotice s_recent[kRecentMax];  // host: the notices being sent again
int s_recentNext = 0;
std::uint32_t s_seenIds[kSeenMax] = {};  // friend: notice ids already taken (0 = free)
int s_seenNext = 0;
SkippedScene s_skipped[kSkippedMax];     // friend: scenes the host skipped
int s_skippedNext = 0;
std::uint32_t s_refusals = 0;
std::uint32_t s_letThrough = 0;
QueuedSkip s_queue[kQueueMax];
SkipSceneFn s_original = nullptr;

template <typename T>
T ReadGame(std::uintptr_t offset) {
    return *reinterpret_cast<const volatile T*>(GameBase() + offset);
}

std::int32_t CurrentPhase() { return ReadGame<std::int32_t>(kPhaseAddr); }
std::int32_t CurrentFrame() { return ReadGame<std::int32_t>(kFrameCountAddr); }
std::uint8_t SkipFlag() { return ReadGame<std::uint8_t>(kSkipFlagAddr); }

// Copies the running scene's name into dst, always NUL-terminated and zero padded.
void CopySceneName(char (&dst)[kNameLen]) {
    const volatile char* text = reinterpret_cast<const volatile char*>(GameBase() + kNameAddr);
    std::memset(dst, 0, sizeof(dst));
    for (int i = 0; i < kNameLen - 1; ++i) {
        const char ch = text[i];
        if (ch == 0) break;
        dst[i] = ch;
    }
}

bool SameName(const char* a, const char* b) { return std::strncmp(a, b, kNameLen) == 0; }

// A session number that is never 0 and never the previous one.
std::uint32_t NewSession(std::uint32_t previous) {
    for (std::uint32_t salt = 1;; ++salt) {
        const std::uint64_t mixed = (GetTickCount64() * 2654435761ull) ^ (static_cast<std::uint64_t>(GetCurrentProcessId()) << 20) ^
                                    (previous * 40503ull) ^ (salt * 0x9E3779B9ull);
        const std::uint32_t pick = static_cast<std::uint32_t>(mixed ^ (mixed >> 32));
        if (pick != 0 && pick != previous) return pick;
    }
}

void ForgetHostNotices();

// Friend: true when the notice id was taken before. A notice from another session than the one remembered means the host
// started over: its ids restart at 1, so everything remembered about the old host is dropped first.
bool SeenNotice(std::uint32_t session, std::uint32_t id) {
    if (session != s_hostSession) {
        if (s_hostSession != 0)
            LogLine("skip sync: the host started a new session (%08X after %08X): its notice ids start over", session,
                s_hostSession);
        ForgetHostNotices();
        s_hostSession = session;
    }
    for (std::uint32_t seen : s_seenIds)
        if (seen == id) return true;
    s_seenIds[s_seenNext] = id;
    s_seenNext = (s_seenNext + 1) % kSeenMax;
    return false;
}

void NoteHostSkipped(const char (&scene)[kNameLen]) {
    for (SkippedScene& done : s_skipped)
        if (done.until != 0 && SameName(done.scene, scene)) {
            done.until = s_tick + kSkippedFrames;
            done.seen = false;
            return;
        }
    SkippedScene& slot = s_skipped[s_skippedNext];
    s_skippedNext = (s_skippedNext + 1) % kSkippedMax;
    std::memcpy(slot.scene, scene, kNameLen);
    slot.until = s_tick + kSkippedFrames;
    slot.seen = false;
}

// Friend, every frame: a record ends once the play of its scene it was meant for is over.
void AgeSkippedScenes(bool running, const char (&mine)[kNameLen]) {
    for (SkippedScene& done : s_skipped) {
        if (done.until == 0) continue;
        const bool ours = running && SameName(mine, done.scene);
        if (ours)
            done.seen = true;
        else if (done.seen || s_tick > done.until)
            done = SkippedScene();
    }
}

// Friend: the host has left the scene named here and our copy of it is still running.
bool HostLeftOurScene(const char (&scene)[kNameLen]) {
    return s_left.armed && scene[0] != 0 && SameName(s_left.scene, scene);
}

bool HostSkippedAlready(const char (&scene)[kNameLen]) {
    if (scene[0] == 0) return false;
    for (const SkippedScene& done : s_skipped)
        if (done.until != 0 && s_tick <= done.until && SameName(done.scene, scene)) return true;
    return false;
}

QueuedSkip* QueuedFor(const char* scene) {
    for (QueuedSkip& q : s_queue)
        if (q.armed && SameName(q.scene, scene)) return &q;
    return nullptr;
}

// A free slot, or the one closest to its deadline when all are taken.
QueuedSkip& FreeSlot() {
    QueuedSkip* pick = &s_queue[0];
    for (QueuedSkip& q : s_queue) {
        if (!q.armed) return q;
        if (q.deadline < pick->deadline) pick = &q;
    }
    LogLine("skip sync: %d host skips waiting: '%s' dropped for a newer one", kQueueMax, pick->scene);
    return *pick;
}

// Cutscene-only scenes (the opening after NEW GAME, for instance) run with co-op paused yet still
// take part in skip syncing.
bool InStandaloneMovie() {
    if (ReadGame<std::uint32_t>(kKindAddr) != kKindMovieOnly) return false;
    return SceneGuardCoopPaused() && NetLinkLobbyUp();
}

bool SyncApplies() { return CoopOn() || InStandaloneMovie(); }

bool CanSkipNow() {
    if (CurrentPhase() != kPhaseRunning) return false;
    if (CurrentFrame() <= 9) return false;
    return SkipFlag() == 0;
}

// Friend: what we remember of one host's notices (ids, skips waiting for their scene, scenes it skipped).
void ForgetHostNotices() {
    for (std::uint32_t& id : s_seenIds) id = 0;
    s_seenNext = 0;
    for (QueuedSkip& q : s_queue) q = QueuedSkip();
    for (SkippedScene& done : s_skipped) done = SkippedScene();
    s_skippedNext = 0;
}

void SendNotice(const char (&scene)[kNameLen]) {
    SkipNotice msg;
    std::memset(&msg, 0, sizeof(msg));
    msg.magic = kNoticeMagic;
    msg.version = kNoticeVersion;
    msg.build = NetLinkBuild();
    msg.session = s_session;
    msg.id = ++s_noticesSent;
    std::memcpy(msg.scene, scene, kNameLen);
    msg.scene[kNameLen - 1] = 0;
    if (s_quiet) {
        LogLine("skip sync: debug: notice %u for '%s' not sent", msg.id, msg.scene);
        return;
    }
    ReliableBroadcast("skip", &msg, static_cast<int>(sizeof(msg)));  // must-arrive: one reliable send; s_recent serves late starters
    RecentNotice& slot = s_recent[s_recentNext];
    s_recentNext = (s_recentNext + 1) % kRecentMax;
    slot.msg = msg;
    slot.until = s_tick + kResendFor;
}

// Replacement for the game's Skip Scene function.
void __fastcall SkipSceneDetour() {
    if (!SyncApplies()) {
        s_original();
        return;
    }
    char name[kNameLen];
    CopySceneName(name);
    const bool decided = s_letNext || s_selfInvoked;
    s_letNext = false;

    const bool guestBlocked = OwnSkipHeld(s_isHost, s_selfInvoked, LinkGuardHostHere());
    if (guestBlocked && HostLeftOurScene(name)) {
        s_left = LeftScene();
        RoomFollowHostSkipped();
        s_original();
        LogLine("skip sync: our Skip Scene let through in '%s': the host has left it", name);
        return;
    }
    if (guestBlocked && HostSkippedAlready(name)) {
        if (QueuedSkip* q = QueuedFor(name)) q->armed = false;
        RoomFollowHostSkipped();
        s_original();
        if (s_letThrough < kMaxLetThroughLogs) {
            ++s_letThrough;
            LogLine("skip sync: our Skip Scene let through in '%s': the host skipped it already", name);
        }
        return;
    }
    if (guestBlocked && PartyVoteHostPassedScene()) {  // as if ours had ended by itself: no pass through a door
        s_original();
        LogLine("skip sync: our Skip Scene let through in '%s': the host is through with it", name);
        return;
    }
    if (guestBlocked) {
        if (!PartyVoteScenePressed()) return;  // our vote
        if (s_refusals < kMaxRefusalLogs) {
            ++s_refusals;
            LogLine("skip sync: our Skip Scene refused in '%s': only the host skips cutscenes", name);
        }
        return;
    }
    if (!decided && !PartyVoteScenePressed()) return;

    const bool wasRunning = CurrentPhase() == kPhaseRunning;
    s_original();
    if (!(s_isHost && wasRunning)) return;

    SendNotice(name);
    LogLine("skip sync: we skipped '%s'; telling the friend's game to skip too", name);
}

// Carries out a queued skip by calling the game's own function.
void RunQueuedSkip(QueuedSkip& q) {
    char name[kNameLen];
    CopySceneName(name);
    q.armed = false;
    RoomFollowHostSkipped();
    s_selfInvoked = true;
    s_original();
    s_selfInvoked = false;
    const bool accepted = SkipFlag() != 0;
    LogLine("skip sync: skipped '%s' like the host%s", name, accepted ? "" : " (the game didn't take it)");
}

// Carries out the end of a scene the host has left, by calling the game's own function.
void EndLeftScene() {
    char name[kNameLen];
    CopySceneName(name);
    char why[sizeof(s_left.why)];
    std::memcpy(why, s_left.why, sizeof(why));
    LeftScene saved = s_left;
    s_left = LeftScene();
    RoomFollowHostSkipped();
    __try {
        s_selfInvoked = true;
        s_original();
        s_selfInvoked = false;
        const bool taken = SkipFlag() != 0;
        LogLine("skip sync: ended '%s' ourselves: the host had left it (%s)%s", name, why,
            taken ? "" : " (the game didn't take it: trying again in half a second, within the minute)");
        if (!taken) {  // keep the rule (and the player's own Skip) until the scene ends or the minute is up
            saved.nextTry = s_tick + 30;
            s_left = saved;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        s_selfInvoked = false;
        LogLine("skip sync: ending '%s' failed (exception)", name);
    }
}

}  // namespace

// Friend: the host has gone on without us while our own copy of its scene still runs (the load barrier's wait for our
// script to move us expired, or the host's notice never came). Our copy is ended as soon as the game allows it.
void SkipShareHostLeftScene(const char* why) {
    if (!s_enabled || s_isHost || !SyncApplies()) return;
    if (CurrentPhase() != kPhaseRunning) return;
    CopySceneName(s_left.scene);
    if (s_left.scene[0] == 0) return;
    std::snprintf(s_left.why, sizeof(s_left.why), "%s", why ? why : "the host left");
    s_left.armed = true;
    s_left.deadline = s_tick + kLeftCapFrames;
    LogLine("skip sync: the host has left '%s' (%s): ending ours", s_left.scene, s_left.why);
}

void SkipShareDebugRestart() {
    if (!s_enabled) return;
    LogLine("skip sync: debug: our notices start again from 1 as a new session (was %u after %u), as in a restarted game",
        s_noticesSent, s_session);
    for (RecentNotice& r : s_recent) r = RecentNotice();
    s_recentNext = 0;
    s_noticesSent = 0;
    s_session = NewSession(s_session);
}

// Testing only: our notices stop going out (or start again), as if every one were lost on the way.
void SkipShareDebugQuiet(bool quiet) {
    s_quiet = quiet;
    LogLine("skip sync: debug: our notices are %s", quiet ? "not sent" : "sent again");
}

void SkipShareSetRole(bool host) {
    if (!s_enabled) return;
    s_isHost = host;
    // Wipe all bookkeeping: a newly chosen host numbers its notices from 1 again, so a leftover
    // last-seen id could swallow the first one.
    for (QueuedSkip& q : s_queue) q = QueuedSkip();
    for (RecentNotice& r : s_recent) r = RecentNotice();
    ForgetHostNotices();
    s_hostSession = 0;
    s_left = LeftScene();
    s_recentNext = 0;
    s_noticesSent = 0;
    s_session = NewSession(s_session);
    s_letThrough = 0;
    s_tick = 0;
    s_refusals = 0;
    s_selfInvoked = false;
}

void SkipShareInit(bool host) {
    if (SettingInt("KH2COOP_SKIP_SYNC", 1) != 1) {
        LogLine("skip sync: off (SKIP_SYNC=0): each player skips cutscenes on their own");
        return;
    }
    s_enabled = InstallHookAlways(kSkipFuncRva, kSkipFuncPrologue, sizeof(kSkipFuncPrologue),
                                   reinterpret_cast<void*>(&SkipSceneDetour),
                                   reinterpret_cast<void**>(&s_original), "Skip Scene");
    const char* status;
    if (!s_enabled)
        status = "OFF: the hook failed";
    else if (host)
        status = "on: when a cutscene is skipped here, the friend's game skips it too";
    else
        status = "on: ours follow the host's game, which skips when the party voted (party_vote.cpp)";
    LogLine("skip sync: %s", status);
    SkipShareSetRole(host);
}

bool SkipShareOwnSkipAllowed() {
    if (!s_enabled || !OwnSkipHeld(s_isHost, false, LinkGuardHostHere())) return true;
    char name[kNameLen];
    CopySceneName(name);
    return HostLeftOurScene(name) || HostSkippedAlready(name) || PartyVoteHostPassedScene();
}

void SkipShareLetNext() { s_letNext = true; }

// Skips the running cutscene ourselves, as the pause menu's Skip Scene does (NEW GAME's Skip the Prologue: the opening
// movie and scenes go by themselves). Through our hook when it is in, so a host's skip reaches the party and a friend's
// is refused while its host is there; without the hook only when the game's function is the build we know.
bool SkipShareSkipNow(const char* why) {
    __try {
        if (!CanSkipNow() || ReadGame<std::uint8_t>(kMenuAddr) != kMenuClosed) return false;
        if (!s_enabled && !kh2coop::ExeCodeIs(kSkipFuncRva, kSkipFuncPrologue, sizeof(kSkipFuncPrologue)))
            return false;
        char name[kNameLen];
        CopySceneName(name);
        s_letNext = s_enabled;
        reinterpret_cast<SkipSceneFn>(GameBase() + kSkipFuncRva)();
        s_letNext = false;
        const bool taken = SkipFlag() != 0;
        LogLine("skip sync: skipped '%s' ourselves (%s)%s", name, why, taken ? "" : ": the game didn't take it");
        return taken;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("skip sync: skipping '%s' faulted", why);
        return false;
    }
}

void SkipShareOnPacket(const char* buf, int n) {
    if (!s_enabled || s_isHost) return;
    if (!sender_rules::FromHost(NetLinkReceivePlayerId())) return;  // only the host skips
    if (n != static_cast<int>(sizeof(SkipNotice))) return;
    if (!CoopOn() && !InStandaloneMovie()) return;

    SkipNotice msg;
    std::memcpy(&msg, buf, sizeof(msg));
    if (msg.version != kNoticeVersion) return;
    if (msg.build != NetLinkBuild()) return;
    if (msg.id == 0 || msg.session == 0 || SeenNotice(msg.session, msg.id)) return;
    msg.scene[kNameLen - 1] = 0;
    NoteHostSkipped(msg.scene);

    // Only the scene the host named is skipped. When ours is another one (we're behind or ahead of the host), the
    // skip waits for the named scene, next to any other host skip still waiting (one slot used to keep only the
    // newest: a friend behind by two scenes then watched the first one through).
    char mine[kNameLen];
    CopySceneName(mine);
    const bool running = CurrentPhase() == kPhaseRunning;
    const bool sameScene = running && SameName(mine, msg.scene);
    QueuedSkip* q = QueuedFor(msg.scene);
    if (q == nullptr) q = &FreeSlot();
    q->armed = true;
    q->sawItRun = sameScene;
    std::memcpy(q->scene, msg.scene, kNameLen);
    q->deadline = s_tick + (sameScene ? kRunningCapFrames : kWaitFrames);

    if (sameScene) {
        LogLine("skip sync: the host skipped '%s'; skipping ours as soon as our pause menu is closed", msg.scene);
    } else if (running) {
        LogLine("skip sync: the host skipped '%s'; ours is '%s': skipping '%s' when it starts", msg.scene, mine,
            msg.scene);
    } else {
        LogLine("skip sync: the host skipped '%s'; we aren't in a cutscene yet: skipping it when it starts",
            msg.scene);
    }
    RoomFollowHostSkipped();
}

void SkipShareFrame() {
    if (!s_enabled) return;
    if (s_isHost) {
        ++s_tick;
        if (s_tick % kResendEvery == 0)
            for (const RecentNotice& r : s_recent)
                if (r.until != 0 && s_tick <= r.until) NetLinkSendRaw(&r.msg, static_cast<int>(sizeof(r.msg)));
        return;
    }
    if (!SyncApplies()) return;
    ++s_tick;

    const bool running = CurrentPhase() == kPhaseRunning;
    char mine[kNameLen];
    CopySceneName(mine);
    AgeSkippedScenes(running, mine);
    QueuedSkip* ready = nullptr;
    for (QueuedSkip& q : s_queue) {
        if (!q.armed) continue;
        const bool ours = running && SameName(mine, q.scene);
        if (q.sawItRun && !ours) {
            LogLine("skip sync: our cutscene ended before the host's skip of '%s' could run", q.scene);
            q.armed = false;
            continue;
        }
        if (ours) q.sawItRun = true;
        if (s_tick > q.deadline) {
            LogLine("skip sync: the host's skip of '%s' wasn't used: no such cutscene here within %u s", q.scene,
                static_cast<unsigned>(kWaitFrames / 60));
            q.armed = false;
            continue;
        }
        if (ours) ready = &q;
    }
    if (s_left.armed) {
        if (!running || !SameName(mine, s_left.scene)) {
            LogLine("skip sync: our cutscene '%s' ended by itself after the host left it", s_left.scene);
            s_left = LeftScene();
        } else if (s_tick > s_left.deadline) {
            LogLine("skip sync: '%s' is still running a minute after the host left it (%s): leaving it to the player",
                s_left.scene, s_left.why);
            s_left = LeftScene();
        } else if (ready == nullptr && s_tick >= s_left.nextTry && CanSkipNow()) {
            if (ReadGame<std::uint8_t>(kMenuAddr) == kMenuClosed) EndLeftScene();
            else PartyVoteCloseSceneMenu();
            return;
        }
    }
    if (ready == nullptr) return;
    if (!CanSkipNow()) return;
    if (ReadGame<std::uint8_t>(kMenuAddr) != kMenuClosed) {
        PartyVoteCloseSceneMenu();
        return;
    }

    __try {
        RunQueuedSkip(*ready);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        s_selfInvoked = false;
        LogLine("skip sync: skipping failed (exception)");
    }
}

}  // namespace kh2coop
