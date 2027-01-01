// Enemy aiming for co-op.
//
// Two jobs live here. First, deciding which player each enemy chases (its stored target handle is
// rewritten when a nearer or standing player exists). Second, deciding which player an enemy's AI
// script believes is "the player" for the duration of one script run: the global player pointer is
// swapped to another player's actor before the run and put back afterwards.
// A few counters can be dumped to the log with KH2COOP_AGGRO_LOG=1.
//
// Nothing in this file touches the network. It only reads game memory, asks the other modules
// questions and edits target records.

#include <windows.h>

#include <cfloat>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "aggro.hpp"
#include "dodge_share.hpp"
#include "ai_follow.hpp"
#include "avatar_link.hpp"
#include "boss_lock_rules.hpp"
#include "boss_stand_rules.hpp"
#include "character_skin.hpp"
#include "common.hpp"
#include "downed.hpp"
#include "form_look.hpp"
#include "grab_sync.hpp"
#include "log_words.hpp"
#include "party_link.hpp"
#include "party_players.hpp"
#include "pause_sync.hpp"
#include "puppet.hpp"
#include "reaction_sync.hpp"
#include "riku_hold.hpp"
#include "shared_move.hpp"
#include "watch.hpp"
#include "world_census.hpp"
#include "world_mirror.hpp"
#include "world_sync.hpp"
#include "offsets.hpp"

namespace kh2coop {

using Word = std::uint32_t;
using Qword = std::uint64_t;
using Addr = std::uintptr_t;

namespace {  // everything below is private to this file

// ---- Where things live in the game (offsets from the exe base) ----
constexpr Addr kListHead = static_cast<Addr>(::kh2coop::offsets::kListHead);      // holds the address of the local Sora actor
constexpr Addr kFriend1Actor = static_cast<Addr>(::kh2coop::offsets::kFriend1Actor);  // two companion actor cells, 8 bytes apart
constexpr Addr kExeObjectBases = 0x2B0D720;   // 64 bases; a handle picks one with its bits 25..30
constexpr Addr kPlayer = static_cast<Addr>(::kh2coop::offsets::kPlayer);    // the global player pointer that AI scripts dereference
constexpr Addr kNow = static_cast<Addr>(::kh2coop::offsets::kNow);
constexpr Addr kExeRoomByte = 0x717009;
constexpr Addr kExeMakeHandle = 0x4AD240;
constexpr Addr kExeActorCheck = 0x3BA720;

// ---- Fields inside an actor ----
constexpr Addr kFieldMotion = 0x180;
constexpr Addr kFieldPlayedOn = 0x18C;
constexpr Word kInTheirMotion = 1u << 14;  // a motion somebody else plays on it (script call 1/29)
constexpr Addr kFieldTeam = static_cast<Addr>(::kh2coop::actor_field::kTeam);
constexpr Addr kFieldHealthPtr = 0x5C0;
constexpr Addr kFieldAiThread = 0x5B0;
constexpr Addr kFieldPosition = 0x670;
constexpr Addr kFieldAttachedTo = 0x6A0;
constexpr Addr kFieldDrawnPosition = 0x70;
constexpr Addr kFieldModelRow = 0x918;
constexpr Addr kFieldBodyObject = 0x914;
constexpr Addr kFieldNextActor = 0xA90;
constexpr Addr kFieldTargetBlock = 0xBF8;
constexpr Addr kFieldPartyAttacker = 0xD40;
constexpr Addr kFieldThreadOwner = 0x60;  // inside an AI thread, not an actor

// ---- Tuning ----
constexpr float kFarDistance = 1500.0f;
constexpr float kFarDistanceSq = kFarDistance * kFarDistance;
constexpr float kBossSwitchGap = 300.0f;
constexpr Qword kBossStickMs = 4000;
constexpr Qword kBossStrikeStickMs = 2000;
constexpr int kAttackerLogCap = 150;
constexpr int kStandMotion = 0;

constexpr Word kMotionDownId = 54;
constexpr Word kMotionRiseId = 55;

constexpr int kSwapCatchAll = EXCEPTION_EXECUTE_HANDLER;

constexpr const char* kKindNames[5] = {"none", "Sora", "companion", "Sora copy", "other"};

using AiRunFn = int(__fastcall*)(Addr, void*, void*, void*);
using NoteAttackerFn = void(__fastcall*)(Addr, Addr);
using PutTargetFn = void(__fastcall*)(Word*, int, Addr);
using ActorCheckFn = bool(__fastcall*)(Addr);
using MakeHandleFn = Word(__fastcall*)(Addr);
using BrainFn = void(__fastcall*)(Addr);

// ---- Switches (read once at init) and trampolines ----
bool s_logOn = false;
// KH2COOP_COPY_AGGRO is a session setting (the host's value while in a session): read per use, never cached.
bool NearerCopyOn() { return SessionSettingInt("KH2COOP_COPY_AGGRO", 1) == 1; }
bool s_leaveDowned = false;
bool s_stayOnDowned = false;
bool s_waitForDowned = false;
bool s_scriptSwap = false;
bool s_bossesPickNearest = false;

AiRunFn s_origAiRun = nullptr;
NoteAttackerFn s_origNoteAttacker = nullptr;
PutTargetFn s_origPutTarget = nullptr;
BrainFn s_origBrain = nullptr;  // 0x3B4460: its choice of attacks (+0x5B0), then its running attacks (kRunMoves)
constexpr Addr kRunMoves = 0x3CA550, kFieldMoves = 0x390;

thread_local Addr s_runningThread = 0;

Qword s_tickCount = 0;

// ---- Counters shown in the periodic log ----
int s_attackerLines = 0;
Word s_hitsFromCopy = 0;
Word s_copyIsPartyAttacker = 0;
Word s_targetsMoved = 0;
Word s_missingCopy = 0;
Word s_copyFarther = 0;
Word s_movedOffDowned = 0;
Word s_heldOnDowned = 0;
Word s_hostPicksApplied = 0;
Word s_scriptSwaps = 0;
// A friend's bound enemy script sees the host's pick as "the player" (KH2COOP_FRIEND_BOSS_STAND_IN / _ENEMY_STAND_IN).
int s_friendBossMode = boss_stand::kBossDefault;
int s_friendEnemyMode = boss_stand::kEnemyDefault;
Word s_friendStandActs = 0;      // script steps that really saw a copy / the proxy as the player (mode 1)
Word s_friendStandOwn = 0;       // verdicts "the host's enemy chases this friend": our own Sora (already right)
Word s_friendStandNoActor = 0;   // the verdict named a peer but no copy was there: old behaviour kept
Word s_friendStandLogged = 0;    // verdicts computed in log-only mode (mode 2), the caller kept our own Sora
Word s_ringAgree = 0, s_ringMismatch = 0, s_ringNoData = 0;
Word s_waitSkips = 0;
Word s_idleResets = 0;
Word s_boundBrainSkips = 0;
Word s_bossRepicks = 0;
Word s_bossStrikeHolds = 0;
Word s_followLines = 0;
Word s_pickTally[8][5] = {};

// What a boss currently chases (who, lockedAt, stickUntil: strike hold, playerId: the chased player's id, ours when it
// is our Sora). The table and its recycling rules are in boss_lock_rules.hpp (32 slots, LRU, dead locks first, strike
// holds kept).
using BossLock = boss_lock::Lock;
boss_lock::Table s_bossLocks;
int s_bossLockMode = 1;  // KH2COOP_BOSS_LOCK_TABLE: 1 (default) the new table rules, 0 the old 8 slots recycled by the smallest lockedAt
Word s_bossLockDeadFreed = 0, s_bossLockEvictedLive = 0, s_bossLockEvictedHeld = 0, s_bossLockPurges = 0;
Addr s_testFlipBoss = 0;  // ThreatTestFlip: this boss's next pick goes to another player

// Small ring remembering which summoned objects were made to follow whom (log only).
struct FollowNote {
    Addr object;
    bool onCopy;
};
FollowNote s_followNotes[16] = {};
int s_followCursor = 0;

// One entry per player that is present in this room.
struct Present {
    unsigned id;
    Addr actor;
    bool down;
};

// ---------------------------------------------------------------------------------------------
// Raw memory access (no guard here; callers that may meet a bad pointer use __try)
// ---------------------------------------------------------------------------------------------
inline Qword Peek64(Addr at) { return *reinterpret_cast<const Qword*>(at); }
inline Word Peek32(Addr at) { return *reinterpret_cast<const Word*>(at); }
inline std::int32_t PeekS32(Addr at) { return *reinterpret_cast<const std::int32_t*>(at); }
inline float PeekFloat(Addr at) { return *reinterpret_cast<const float*>(at); }

Addr LocalSora() { return static_cast<Addr>(Peek64(GameBase() + kListHead)); }

// Our field Sora for target choices; 0 for the few frames the game's list head is another object (a story cutscene's
// start, a Game Over). LocalSora stays the list head for walks and identity tests.
Addr LocalFieldSora() {
    const Addr sora = LocalSora();
    return sora != 0 && ProxyIsFieldPlayer(sora) ? sora : 0;
}

// Handle -> actor address; 0 when the handle is not live.
Addr ActorOfHandle(Word handle) {
    if ((handle & 0x80000000u) == 0) return 0;
    const unsigned slot = (handle >> 25) & 0x3F;
    const Qword base = Peek64(GameBase() + kExeObjectBases + slot * 8);
    return static_cast<Addr>(base | (handle & 0x1FFFFFFu));
}

Word HandleOfActor(Addr actor) {
    const auto fn = reinterpret_cast<MakeHandleFn>(GameBase() + kExeMakeHandle);
    return fn(actor);
}

bool IsLiveActor(Addr actor) {
    const auto fn = reinterpret_cast<ActorCheckFn>(GameBase() + kExeActorCheck);
    return fn(actor);
}

// Fills `name` with the actor's model name, or "?" when it cannot be read.
const char* ModelNameOf(Addr actor, char (&name)[33]) {
    name[0] = '?';
    name[1] = '\0';
    __try {
        const Addr row = static_cast<Addr>(Peek64(actor + kFieldModelRow));
        if (IsObjectEntry(row)) {
            std::memcpy(name, reinterpret_cast<const void*>(row + 8), 32);
            name[32] = '\0';
        }
    }
    __except (kSwapCatchAll) {}
    return name;
}

bool NameIsBoss(const char* name) { return name[0] == 'B' && name[1] == '_'; }

// The last Xemnas fight: "B_EX170_LAST", also with a suffix such as "_LV99" (Data fight).
bool NameIsLastXemnas(const char* name) {
    if (std::strncmp(name, "B_EX170_LAST", 12) != 0) return false;
    const char next = name[12];
    return next == '\0' || next == '_';
}

bool RowIsPlayerKind(Addr actor) {
    __try {  // the row pointer may be stale
        const Addr row = static_cast<Addr>(Peek64(actor + kFieldModelRow));
        if (!IsObjectEntry(row)) return false;
        return *reinterpret_cast<const std::uint8_t*>(row + 4) == 0;
    }
    __except (kSwapCatchAll) { return false; }
}

// 0 nothing, 1 local Sora, 2 companion, 3 a Sora copy, 4 anything else
int KindOfActor(Addr actor) {
    if (actor == 0) return 0;
    const Addr exe = GameBase();
    if (actor == static_cast<Addr>(Peek64(exe + kListHead))) return 1;
    const Addr first = static_cast<Addr>(Peek64(exe + kFriend1Actor));
    const Addr second = static_cast<Addr>(Peek64(exe + kFriend1Actor + 8));
    if (actor == first || actor == second) return 2;
    return RowIsPlayerKind(actor) ? 3 : 4;
}

Word TeamOf(Addr actor) {
    __try { return Peek32(actor + kFieldTeam); }
    __except (kSwapCatchAll) { return 0xFFFFFFFFu; }
}

float SquaredGap(Addr one, Addr two) {
    const float ex = PeekFloat(one + kFieldPosition) - PeekFloat(two + kFieldPosition);
    const float ey = PeekFloat(one + kFieldPosition + 4) - PeekFloat(two + kFieldPosition + 4);
    const float ez = PeekFloat(one + kFieldPosition + 8) - PeekFloat(two + kFieldPosition + 8);
    return ex * ex + ey * ey + ez * ez;
}

// Position used for "how far is it from me": attached actors ride on another actor, so their
// drawn position (a matrix row) is the true one.
const float* PositionForDistance(Addr actor) {
    const Addr base = Peek32(actor + kFieldAttachedTo) != 0 ? kFieldDrawnPosition : kFieldPosition;
    return reinterpret_cast<const float*>(actor + base);
}

float DrawnGap(Addr one, Addr two) {
    const float* p = PositionForDistance(one);
    const float* q = PositionForDistance(two);
    const float ex = p[0] - q[0], ey = p[1] - q[1], ez = p[2] - q[2];
    return std::sqrt(ex * ex + ey * ey + ez * ez);
}

bool ActorIsBoss(Addr actor) {
    if (actor == 0) return false;
    char name[33];
    return NameIsBoss(ModelNameOf(actor, name));
}

// Host, two players: the friend stands in a menu or shop while our Sora is up: left alone as a downed player is.
bool PeerLeftAloneInMenu() {
    bool down[2] = {KnockDownIsDown(), false};
    const bool inMenu[2] = {false, PauseShareInMenu(1)};
    MarkLeftAlone(down, inMenu, 2);
    return down[1];
}

bool PeerIsDown() {
    if (PeerLeftAloneInMenu()) return true;
    PeerPose pose{};
    if (!NetLinkPeerNow(pose)) return false;
    return pose.downed;
}

// Enemies wait beside a downed player while nobody who stands is near, but not for ever: they are what keeps the fight on, so
// both would wait. After this long they go for whoever stands.
constexpr ULONGLONG kWaitForDownedMs = 30000;
ULONGLONG s_downSince[kPartyPlayerCount] = {};

void NoteDowns() {
    for (unsigned who = 0; who < kPartyPlayerCount; ++who) {
        PeerPose pose{};
        bool down = KnockDownIsLying();
        if (who != NetLinkPlayerId()) {
            if (NetLinkPlayerNow(who, pose)) down = pose.downed;
            else if (NetLinkPlayerRecent(who, pose, 5000)) continue;  // silent for a moment
            else down = false;
        }
        if (!down) s_downSince[who] = 0;
        else if (s_downSince[who] == 0) s_downSince[who] = GetTickCount64();
    }
}

bool DownForLong(unsigned who) {
    return who < kPartyPlayerCount && s_downSince[who] != 0 && GetTickCount64() - s_downSince[who] >= kWaitForDownedMs;
}

bool PeerNotUpYet() {
    if (PeerLeftAloneInMenu()) return true;
    PeerPose pose{};
    if (!NetLinkPeerNow(pose)) return false;
    return pose.downed || pose.gettingUp;
}

// ---------------------------------------------------------------------------------------------
// Party roster and companions
// ---------------------------------------------------------------------------------------------

// Another player's copy here (0 = none): the party registry's, or with two players the proxy clone.
Addr CopyOfPlayer(unsigned id) {
    const bool party = PartyPlayersEnabled();
    const Addr registry = party ? PartyPlayerForPeer(id) : 0;
    switch (boss_stand::StandSource(registry != 0, party, id, PartyPlayersCanonicalPeer())) {
    case boss_stand::Source::Registry: return registry;
    case boss_stand::Source::ProxyClone: return ProxyCloneActor();
    case boss_stand::Source::None: break;
    }
    return 0;
}

// Lists the players that are in this room and have a valid actor; returns how many entries it wrote.
int GatherPresentPlayers(Present* list, int room_for) {
    if (list == nullptr || room_for <= 0) return 0;
    const unsigned me = NetLinkPlayerId();
    const Addr mySora = LocalFieldSora();  // a target candidate: our field Sora only
    const std::uint8_t curWorld = *reinterpret_cast<volatile const std::uint8_t*>(GameBase() + kNow);
    const std::uint8_t curRoom = *reinterpret_cast<volatile const std::uint8_t*>(GameBase() + kExeRoomByte);
    const unsigned everyone = NetLinkPlayerCount();
    int written = 0;
    for (unsigned who = 0; who < everyone && written < room_for; ++who) {
        Addr actor;
        bool isDown;
        if (who == me) {
            actor = mySora;
            isDown = KnockDownIsDown();
        } else {
            PeerPose pose{};
            if (!NetLinkPlayerNow(who, pose)) continue;
            if (!pose.hasActor) continue;
            if (pose.world != curWorld || pose.room != curRoom) continue;
            actor = PartyPlayersEnabled() ? PartyPlayerForPeer(who) : ProxyCloneActor();
            isDown = pose.downed || pose.gettingUp;
        }
        if (actor == 0 || !IsLiveActor(actor)) continue;
        list[written++] = Present{who, actor, isDown};
    }
    bool down[kPartyPlayerCount] = {};
    bool inMenu[kPartyPlayerCount] = {};
    for (int i = 0; i < written; ++i) {
        down[i] = list[i].down;
        inMenu[i] = PauseShareInMenu(list[i].id);
    }
    MarkLeftAlone(down, inMenu, written);
    for (int i = 0; i < written; ++i) list[i].down = down[i];
    return written;
}

// Nearest friendly companion that is standing and closer than the far distance to `enemy`, else 0.
Addr NearestStandingCompanion(Addr enemy) {
    const Addr exe = GameBase();
    const Addr mySora = LocalSora();
    const Addr cloneActor = ProxyCloneActor();
    Addr pick = 0;
    float pickDistSq = kFarDistanceSq;
    for (int slot = 0; slot < 2; ++slot) {
        const Addr who = static_cast<Addr>(Peek64(exe + kFriend1Actor + 8 * slot));
        if (who == 0 || who == mySora || who == cloneActor) continue;
        if (TeamOf(who) != 1 || !IsLiveActor(who)) continue;
        const Addr health = static_cast<Addr>(Peek64(who + kFieldHealthPtr));
        if (health == 0 || PeekS32(health) <= 0) continue;
        const Word motion = Peek32(who + kFieldMotion);
        if (motion == kMotionDownId || motion == kMotionRiseId) continue;
        const float gap = SquaredGap(enemy, who);
        if (gap < pickDistSq) {
            pickDistSq = gap;
            pick = who;
        }
    }
    return pick;
}

// ---------------------------------------------------------------------------------------------
// Boss locks
// ---------------------------------------------------------------------------------------------

// True while `actor` is in the game's actor list (a boss that died or was removed is not). When the list cannot be read (loading) the
// actor counts as listed: no lock is dropped on a guess.
bool BossStillListed(Addr actor) {
    if (actor == 0) return false;
    bool walked = false, found = false;
    __try {
        Addr cursor = LocalSora();
        for (int hops = 0; cursor != 0 && hops < 4096; ++hops) {
            walked = true;
            if (cursor == actor) {
                found = true;
                break;
            }
            cursor = ActorOfHandle(Peek32(cursor + kFieldNextActor));
        }
    } __except (kSwapCatchAll) {
        return true;
    }
    return !walked || found;
}

struct BossListedTest {
    bool operator()(Addr actor) const { return BossStillListed(actor); }
};

// Finds the lock for `boss` (a hit counts as a use: the table recycles the least recently used lock). Now and then the locks of bosses
// that are gone are freed, so a new actor at a dead boss's address does not inherit its player and strike hold.
BossLock* LockFor(Addr boss) {
    if (s_bossLockMode == 0) {
        for (BossLock& lock : s_bossLocks.locks)
            if (boss != 0 && lock.who == boss) return &lock;
        return nullptr;
    }
    const Qword now = GetTickCount64();
    const unsigned freed = boss_lock::PurgeDead(s_bossLocks, now, 2000, BossListedTest{});
    if (freed != 0) {
        s_bossLockDeadFreed += freed;
        if (s_bossLockPurges++ < 8)
            LogLine("aggro: boss lock table: freed %u lock(s) of bosses that are gone (%u in all)", freed,
                s_bossLockDeadFreed);
    }
    return boss_lock::Find(s_bossLocks, boss, now);
}

// A fresh lock for a boss that has none (the caller sets player and side). Evicting a lock of a boss that is still listed is logged.
BossLock* NewLockFor(Addr boss, Qword now) {
    if (s_bossLockMode == 0) {  // the old table: 8 slots, the smallest lockedAt is recycled, nothing is asked
        BossLock* oldest = s_bossLocks.locks;
        for (int i = 0; i < 8; ++i)
            if (s_bossLocks.locks[i].lockedAt < oldest->lockedAt) oldest = &s_bossLocks.locks[i];
        boss_lock::Reset(*oldest, boss, now);
        return oldest;
    }
    boss_lock::Why why = boss_lock::Why::Empty;
    BossLock victimCopy = {};
    BossLock* lock = boss_lock::Take(s_bossLocks, boss, now, BossListedTest{}, &why, &victimCopy);
    if (why == boss_lock::Why::LeastRecent || why == boss_lock::Why::HeldEvicted) {
        const unsigned n = ++s_bossLockEvictedLive;
        if (why == boss_lock::Why::HeldEvicted) ++s_bossLockEvictedHeld;
        if (boss_lock::ShouldLogEviction(n))
            LogLine("aggro: boss lock table full (%u slots): the lock of a boss still in the room (exe+0x%llX) was recycled%s for exe+0x%llX; "
                "%u such evictions so far, %u of them with a strike hold",
                boss_lock::kSlots, static_cast<unsigned long long>(victimCopy.who - GameBase()),
                why == boss_lock::Why::HeldEvicted ? " although it held a strike" : "",
                static_cast<unsigned long long>(boss - GameBase()), n, s_bossLockEvictedHeld);
    }
    return lock;
}

int MyPlayerId() { return static_cast<int>(NetLinkPlayerId()); }

// Display name of a player for the log. The returned text lives in a small rotating pool so one
// log call can name several players.
const char* NameOfPlayer(int id) {
    static char pool[8][24];
    static unsigned next = 0;
    if (id == MyPlayerId()) return "our Sora";
    if (!PartyPlayersEnabled()) return "the friend's copy";
    char* slot = pool[next++ % 8];
    std::snprintf(slot, sizeof pool[0], "player %d's copy", id + 1);
    return slot;
}

// Player id behind an actor (our Sora or a copy); -1 when it is neither.
int PlayerIdForActor(Addr actor) {
    if (actor == 0) return -1;
    if (actor == LocalSora()) return MyPlayerId();
    if (actor == ProxyCloneActor()) {
        if (PartyPlayersEnabled()) return PartyPlayersCanonicalPeer();
        return MyPlayerId() == 0 ? 1 : 0;
    }
    return PartyPeerForActor(actor);
}

// Index into `list` of the player with this id, or -1.
int IndexOfPlayer(const Present* list, int count, int id) {
    for (int i = 0; i < count; ++i) {
        if (static_cast<int>(list[i].id) == id) return i;
    }
    return -1;
}

// The last boss seen holding a player, for the log line of BossChoice.
Addr s_gripBoss = 0;
int s_gripPlayer = -1;
Word s_gripLines = 0;

// Roxas's thirteen light balls hang on him: when he turns to another player they are flung round with him. The lights of
// effect 70 come just before them. He picks his player between two swings, when one wave is over and the next is not out yet.
constexpr Qword kRoxasSwingMs = 1500;
bool RoxasBallsOut(Addr boss, const char* model) {
    return std::strcmp(model, "B_EX390") == 0 && (EnemyReplayRunsOne(boss, 1, 13, kRoxasSwingMs) || EnemyReplayRunsOne(boss, 70, 70, kRoxasSwingMs));
}

// Host: id of the player this boss should treat as "the player". It is the nearest one
// that is standing, kept for a while so the boss does not flip back and forth.
int BossChoice(Addr boss, const char* model) {
    Present roster[kPartyPlayerCount];
    const int count = GatherPresentPlayers(roster, kPartyPlayerCount);
    const Qword now = GetTickCount64();
    BossLock* lock = LockFor(boss);
    const int curIdx = lock != nullptr ? IndexOfPlayer(roster, count, lock->playerId) : -1;
    // Test only (KH2COOP_DEBUG=1 + KH2COOP_TEST_BOSS_PICK=N): the boss always goes for player N (1 = the host), to see
    // what that player is offered; for as long as they stand.
    static const bool debugOn = SettingInt("KH2COOP_DEBUG", 0) == 1;  // a test key: read once; the pick itself follows the session
    const int testPick = debugOn ? SessionSettingInt("KH2COOP_TEST_BOSS_PICK", 0) : 0;
    const int testIdx = testPick > 0 ? IndexOfPlayer(roster, count, testPick - 1) : -1;
    if (testIdx >= 0 && !roster[testIdx].down) {
        if (lock != nullptr) lock->playerId = testPick - 1;
        return testPick - 1;
    }
    if (s_testFlipBoss == boss && lock != nullptr && count > 1) {
        s_testFlipBoss = 0;
        for (int i = 0; i < count; ++i) {
            if (static_cast<int>(roster[i].id) == lock->playerId) continue;
            lock->playerId = static_cast<int>(roster[i].id);
            lock->lockedAt = now;
            lock->stickUntil = now + 6000;  // past the move's end (Xigbar's shot: about 4.3 s)
            LogLine("aggro: test: boss %s made to go for %s", model, NameOfPlayer(lock->playerId));
            return lock->playerId;
        }
    }
    // Whoever this boss has in its grip stays its player until it lets go, as an ordinary enemy's captive does (HolderSeesItsCaptive).
    // The strike hold (2 s) is shorter than some grabs: Groundshaker had the host's Sora in its jaws, "now went for" the friend, the
    // end of the grab (the throw and the let go) ran on the friend's copy and the host was held for the rest of the fight.
    const int captive = PlayerIdForActor(GrabShareCaptiveOf(boss));
    if (IndexOfPlayer(roster, count, captive) >= 0) {
        if (lock == nullptr) lock = NewLockFor(boss, now);
        if (boss != s_gripBoss || captive != s_gripPlayer) {
            s_gripBoss = boss;
            s_gripPlayer = captive;
            if (s_gripLines++ < 40) LogLine("aggro: boss %s holds %s: they stay its player until it lets go", model, NameOfPlayer(captive));
        }
        lock->playerId = captive;
        lock->lockedAt = now;
        lock->awaySince = 0;
        return captive;
    }
    if (boss == s_gripBoss) s_gripBoss = 0;  // it let go: the next grab is news again
    // The Lingering Will's shots fly at "the player": the one he aims at, not whoever is nearest to the shot.
    if (std::strcmp(model, "B_EX430") == 0) {
        for (const BossLock& his : s_bossLocks.locks) {
            char name[33];
            if (his.who && his.who != boss && std::strncmp(ModelNameOf(his.who, name), "B_EX420", 7) == 0 &&
                IndexOfPlayer(roster, count, his.playerId) >= 0) return his.playerId;
        }
    }
    if (lock != nullptr && curIdx >= 0 && now < lock->stickUntil) return lock->playerId;

    bool someoneUp = false;
    for (int i = 0; i < count; ++i) {
        if (!roster[i].down) someoneUp = true;
    }
    int bestIdx = -1;
    float bestGap = FLT_MAX;
    for (int i = 0; i < count; ++i) {
        const bool skip = s_leaveDowned && someoneUp && roster[i].down;
        if (skip) continue;
        const float gap = DrawnGap(boss, roster[i].actor);
        if (gap < bestGap) {
            bestGap = gap;
            bestIdx = i;
        }
    }
    if (bestIdx < 0) {
        if (lock != nullptr && curIdx >= 0) return lock->playerId;
        return MyPlayerId();
    }
    const int chosen = static_cast<int>(roster[bestIdx].id);
    if (lock == nullptr) {
        lock = NewLockFor(boss, now);
        lock->playerId = chosen;
        lock->lockedAt = now;
        lock->stickUntil = 0;
        LogLine("aggro: boss %s goes for the nearest player: %s (%.0f away)", model, NameOfPlayer(chosen), bestGap);
        return chosen;
    }
    if (chosen == lock->playerId) {
        lock->awaySince = 0;
        return chosen;
    }
    if (curIdx >= 0 && (CommandShareBusy(boss) || GrabShareScopeBusy(boss))) return lock->playerId;
    const bool curMissing = curIdx < 0;
    const bool pushed = curMissing || (s_leaveDowned && roster[curIdx].down && !roster[bestIdx].down);
    const bool clearlyCloser = curMissing || (bestGap + kBossSwitchGap < DrawnGap(boss, roster[curIdx].actor));
    if (!pushed) {
        if (!clearlyCloser) {
            lock->awaySince = 0;
            return lock->playerId;
        }
        if (now - lock->lockedAt < kBossStickMs) return lock->playerId;
        if (boss_lock::WaitsForShots(*lock, now, RoxasBallsOut(boss, model))) return lock->playerId;
    }
    lock->awaySince = 0;
    lock->playerId = chosen;
    lock->lockedAt = now;
    if (s_bossRepicks++ < 60) {
        const char* why = curMissing ? (NetLinkPlayerCount() > 2 ? "the player it was on is not here" : "the other player is not here")
                                     : (pushed ? kh2coop::OtherDownWords(NetLinkPlayerCount()) : "");
        LogLine("aggro: boss %s now goes for %s (%.0f away%s%s)", model, NameOfPlayer(chosen), bestGap, why[0] ? ", " : "", why);
    }
    return chosen;
}

// ---- the friend's boss copy sees the host's pick as "the player" ----
// What each recently seen friend-side boss copy was told by the host (1 + player id; 0 = nothing), for the log-only
// agreement check.
struct StandNote {
    Addr actor = 0;
    int key = -1;       // memo of the last verdict logged for this actor (kind * 16 + peer)
    int pick = -1;      // the host's pick for it (player id), -1 none
    Qword at = 0;
    bool arm = false;
};
constexpr unsigned kStandNotes = 32;  // searched by actor, the oldest is evicted (the Lords, 6 arms and fire bosses all live here)
StandNote s_standNotes[kStandNotes];
Addr s_ringSeen[32] = {};
Qword s_ringSeenAt[32] = {};
unsigned s_ringSeenNext = 0;
constexpr Qword kRingSeenTtlMs = 3000;  // a freed arm's address is reused by a later ring: older entries do not count
Word s_standLines = 0, s_ringLines = 0;

bool NameIsArm(const char* name) { return std::strncmp(name, "B_AL120", 7) == 0; }

// The first time a bound arm has a host pick, compare its ring centre (the host arm's target) with the picks the other bosses
// got in the last second: the spawner must be bound to the host Lord that made the ring (skeptic C1). Log only; counts every time.
void NoteRingAgreement(Addr arm, int centre, Qword now) {
    if (!boss_stand::NoteRing(s_ringSeen, s_ringSeenAt, 32, s_ringSeenNext, arm, now, kRingSeenTtlMs)) return;  // a hit refreshes
    int picks[16];
    unsigned n = 0;
    for (const StandNote& note : s_standNotes) {
        if (note.actor == 0 || note.arm || note.pick < 0 || now - note.at > 1000) continue;
        picks[n++] = note.pick;
    }
    const boss_stand::Agreement a = boss_stand::SpawnerAgreement(centre, picks, n);
    if (a == boss_stand::Agreement::Agree) ++s_ringAgree;
    else if (a == boss_stand::Agreement::Disagree) ++s_ringMismatch;
    else ++s_ringNoData;
    if (a != boss_stand::Agreement::NoData && s_ringLines < 60) {
        ++s_ringLines;
        char list[96] = "";
        size_t used = 0;
        for (unsigned i = 0; i < n && used + 12 < sizeof list; ++i)
            used += static_cast<size_t>(std::snprintf(list + used, sizeof list - used, "%s%d", i ? "," : "", picks[i]));
        LogLine("aggro: arm ring centre is player %d, the other bosses' picks in the last second: [%s] -> %s (agree %u, mismatch %u)",
            centre, list, a == boss_stand::Agreement::Agree ? "spawner agrees" : "SPAWNER MISMATCH", s_ringAgree, s_ringMismatch);
    }
}

struct FriendStand {
    bool opinion = false;  // the host has a pick for this enemy and the switch is on
    Addr stand = 0;        // the actor its script should see as the player (0 = our own Sora)
};

// Friend side: what the host's pick says its bound enemy should see as the player. `isBoss` also feeds the agreement check.
FriendStand FriendStandFor(Addr enemy, const char* model, bool isBoss, int mode) {
    FriendStand out;
    if (NetLinkIsHost() || !boss_stand::Computes(mode)) return out;
    const int hostSays = HostWorldHostTargetOf(enemy);
    const Qword now = GetTickCount64();
    uint64_t noteActors[kStandNotes], noteAts[kStandNotes];
    for (unsigned i = 0; i < kStandNotes; ++i) {
        noteActors[i] = s_standNotes[i].actor;
        noteAts[i] = s_standNotes[i].at;
    }
    StandNote& note = s_standNotes[boss_stand::NoteSlot(noteActors, noteAts, kStandNotes, enemy)];
    if (note.actor != enemy) note = StandNote{};
    if (hostSays <= 0)  // the host has no pick (arm gone / unbound): forget its ring so a reused address counts as a new ring
        for (unsigned i = 0; i < 32; ++i)
            if (s_ringSeen[i] == enemy) s_ringSeen[i] = 0;
    note.actor = enemy;
    note.at = now;
    note.arm = isBoss && NameIsArm(model);
    note.pick = hostSays > 0 ? hostSays - 1 : -1;
    if (note.arm && hostSays > 0) NoteRingAgreement(enemy, hostSays - 1, now);

    const boss_stand::Verdict v = boss_stand::FriendStandIn(false, isBoss && NameIsLastXemnas(model), hostSays, NetLinkPlayerId(), mode);
    if (v.kind == boss_stand::Kind::NoOpinion) return out;
    if (v.kind == boss_stand::Kind::Peer) {
        out.stand = CopyOfPlayer(v.peer);
    }
    const int key = static_cast<int>(v.kind) * 16 + static_cast<int>(v.peer);
    if (note.key != key && s_standLines < 40) {
        ++s_standLines;
        LogLine("aggro: our bound %s's script %s %s as the player (the host's pick, %s)", model,
            boss_stand::Acts(mode) ? "sees" : "would see", v.kind == boss_stand::Kind::OwnSora ? "our own Sora" : NameOfPlayer(static_cast<int>(v.peer)),
            boss_stand::Acts(mode) ? "acting" : "log only");
    }
    note.key = key;
    if (!boss_stand::Acts(mode)) {
        ++s_friendStandLogged;
        return out;
    }
    if (v.kind == boss_stand::Kind::OwnSora) {
        ++s_friendStandOwn;
        out.opinion = true;
        return out;
    }
    if (out.stand == 0) {
        ++s_friendStandNoActor;
        return out;  // no copy to show: the old behaviour
    }
    out.opinion = true;
    ++s_friendStandActs;
    return out;
}

// The actor a boss's script should see as the player, or 0 for our own Sora. The host asks its own lock; a friend
// follows the host's pick for the bound copy.
Addr BossStandIn(Addr boss) {
    if (!s_bossesPickNearest) return 0;
    char nameBuf[33];
    const char* model = ModelNameOf(boss, nameBuf);
    if (!NetLinkIsHost()) {
        const FriendStand f = FriendStandFor(boss, model, true, s_friendBossMode);
        if (f.opinion) {
            ++s_scriptSwaps;
            return f.stand;
        }
        return 0;
    }
    if (NameIsLastXemnas(model) && RikuHoldOwnMove(boss)) return 0;  // the laser barrage: every game plays it with its own Sora
    const int chosen = BossChoice(boss, model);
    if (chosen < 0 || chosen == MyPlayerId()) return 0;
    const Addr stand = CopyOfPlayer(static_cast<unsigned>(chosen));
    if (stand == 0) return 0;
    ++s_scriptSwaps;
    return stand;
}

// ---------------------------------------------------------------------------------------------
// Changing target records
// ---------------------------------------------------------------------------------------------
void WriteTarget(Word* block, Addr actor) {
    block[0] = HandleOfActor(actor);
    block[1] = 0;
}

// Friend side: the host chooses every enemy's target and we copy it. Returns true when the host
// has an opinion about this enemy.
bool CopyHostChoice(Word* block, Addr enemy) {
    if (NetLinkIsHost()) { return false; }
    const int hostSays = HostWorldHostTargetOf(enemy);
    if (hostSays == 0) return false;
    Addr wanted;
    if (PartyPlayersEnabled()) {
        const unsigned id = static_cast<unsigned>(hostSays - 1);
        wanted = id == NetLinkPlayerId() ? LocalFieldSora() : PartyPlayerForPeer(id);
    } else {
        wanted = hostSays == 2 ? LocalFieldSora() : ProxyCloneActor();
    }
    if (wanted == 0) return false;
    if (ActorOfHandle(block[0]) != wanted) {
        WriteTarget(block, wanted);
        ++s_hostPicksApplied;
    }
    return true;
}

void RetargetInParty(Word* block, Addr enemy, Addr current) {
    Present roster[kPartyPlayerCount];
    const int count = GatherPresentPlayers(roster, kPartyPlayerCount);
    int curIdx = -1;
    int upIdx = -1;
    float curGap = 0.0f;
    float upGap = FLT_MAX;
    for (int i = 0; i < count; ++i) {
        if (roster[i].actor == current) {
            curIdx = i;
            curGap = SquaredGap(enemy, current);
        }
        if (s_leaveDowned && roster[i].down) continue;
        const float gap = SquaredGap(enemy, roster[i].actor);
        if (gap < upGap) {
            upGap = gap;
            upIdx = i;
        }
    }
    if (curIdx < 0) {
        // Current target is not a player we track; only another peer's actor may be redirected.
        if (PartyPeerForActor(current) < 0) return;
        if (upIdx < 0) return;
        WriteTarget(block, roster[upIdx].actor);
        ++s_targetsMoved;
        return;
    }
    const bool curDown = roster[curIdx].down;
    const bool upIsOther = upIdx >= 0 && roster[upIdx].actor != current;
    Addr result = current;
    if (s_leaveDowned && curDown && upIsOther) {
        if (s_stayOnDowned && !DownForLong(roster[curIdx].id) && upGap >= kFarDistanceSq) {
            const Addr buddy = NearestStandingCompanion(enemy);
            if (buddy != 0) {
                result = buddy;
            } else {
                ++s_heldOnDowned;
            }
        } else {
            result = roster[upIdx].actor;
        }
    } else if (NearerCopyOn() && upIsOther && !(s_leaveDowned && curDown) && upGap < curGap) {
        result = roster[upIdx].actor;
    }
    if (result == current) return;
    if (curDown) ++s_movedOffDowned;
    WriteTarget(block, result);
    ++s_targetsMoved;
}

// Two players: the friend's copy, 0 while nobody stands in it (nobody joined, or the friend left or is in another room).
Addr PairCopy() {
    const Addr copy = ProxyCloneActor();
    return ProxyCopyHidden(copy) ? 0 : copy;
}

// Two players: the target is either our Sora or the friend's copy.
void RetargetInPair(Word* block, Addr enemy, Addr current) {
    const Addr sora = LocalFieldSora();
    if (sora == 0) return;  // no field Sora of ours this frame: no target is moved
    const Addr copy = PairCopy();
    if (copy == 0 && current == ProxyCloneActor()) {  // it still wants the friend who is gone
        WriteTarget(block, sora);
        ++s_targetsMoved;
        return;
    }
    const bool isSora = current == sora;
    const bool isCopy = copy != 0 && current == copy;
    if (!isSora && !isCopy) return;

    const bool soraStanding = !(s_leaveDowned && KnockDownIsDown());
    const bool copyStanding = copy != 0 && !(s_leaveDowned && PeerIsDown());
    auto isDownSide = [&](Addr who) { return (who == sora && !soraStanding) || (who == copy && !copyStanding); };

    Addr result = current;
    const bool oneSideOnly = soraStanding != copyStanding;
    if (s_stayOnDowned && copy != 0 && oneSideOnly && !DownForLong(0) && !DownForLong(1) &&
        SquaredGap(enemy, soraStanding ? sora : copy) >= kFarDistanceSq) {
        const Addr buddy = NearestStandingCompanion(enemy);
        result = buddy != 0 ? buddy : (soraStanding ? copy : sora);
    } else if (isSora) {
        if (!soraStanding && copyStanding) {
            result = copy;
        } else if (NearerCopyOn() && soraStanding) {
            if (copy == 0) {
                ++s_missingCopy;
            } else if (copyStanding && SquaredGap(enemy, copy) < SquaredGap(enemy, sora)) {
                result = copy;
            } else {
                ++s_copyFarther;
            }
        }
    } else if (soraStanding && !copyStanding) {
        result = sora;
    }
    if (result == current) return;
    if (s_stayOnDowned && isDownSide(result)) ++s_heldOnDowned;
    WriteTarget(block, result);
    ++s_targetsMoved;
    if (isDownSide(current)) ++s_movedOffDowned;
}

void ReviewTarget(Word* block, int mode, Addr enemy) {
    if (CopyHostChoice(block, enemy)) return;
    if (mode < 0 || mode > 2) return;
    // A boss's target is its lock's (BossStandIn); moving the target slot too would get past the lock and the Last Xemnas rule.
    if (ActorIsBoss(enemy)) return;
    const Addr current = ActorOfHandle(block[0]);
    if (current == 0) return;
    if (PartyPlayersEnabled()) {
        RetargetInParty(block, enemy, current);
        return;
    }
    RetargetInPair(block, enemy, current);
}

// Walks the linked list of actors, starting at our Sora, and reviews every enemy.
void ReviewEveryEnemy() {
    Addr cursor = LocalSora();
    for (int hops = 0; cursor != 0 && hops < 512; ++hops) {
        if (Peek32(cursor + kFieldTeam) == 2) {
            Word* block = reinterpret_cast<Word*>(cursor + kFieldTargetBlock);
            ReviewTarget(block, static_cast<int>(block[3]), cursor);
        }
        cursor = ActorOfHandle(Peek32(cursor + kFieldNextActor));
    }
}

// ---------------------------------------------------------------------------------------------
// Game hooks: attacker note and target put
// ---------------------------------------------------------------------------------------------
void __fastcall OnNoteAttacker(Addr enemy, Addr attacker) {
    s_origNoteAttacker(enemy, attacker);
    HostWorldAttackerRecorded(enemy, attacker);
    if (!s_logOn) return;

    const int kind = KindOfActor(attacker);
    if (kind == 3) {
        ++s_hitsFromCopy;
        if (ActorOfHandle(Peek32(enemy + kFieldPartyAttacker)) == attacker) ++s_copyIsPartyAttacker;
    }
    if (s_attackerLines >= kAttackerLogCap) return;
    ++s_attackerLines;
    const bool live = attacker != 0 && IsLiveActor(attacker);
    char name[33];
    const char* modelName = ModelNameOf(attacker, name);
    const int teamNow = static_cast<int>(TeamOf(attacker));
    const int storedKind = KindOfActor(ActorOfHandle(Peek32(enemy + kFieldPartyAttacker)));
    LogLine("aggro: enemy exe+0x%llX hit by %s 0x%llX (model %s, team %d, valid %d); +0xD40 now %s",
        static_cast<unsigned long long>(enemy - GameBase()), kKindNames[kind],
        static_cast<unsigned long long>(attacker), modelName, teamNow, live ? 1 : 0, kKindNames[storedKind]);
}

void __fastcall OnPutTarget(Word* block, int mode, Addr actor) {
    s_origPutTarget(block, mode, actor);
    if ((NearerCopyOn() || s_leaveDowned) && actor != 0) ReviewTarget(block, mode, actor);
    const int row = (mode >= 0 && mode < 8) ? mode : 7;
    const int kind = KindOfActor(ActorOfHandle(block[0]));
    ++s_pickTally[row][kind];
}

// ---------------------------------------------------------------------------------------------
// Which player an AI script sees
// ---------------------------------------------------------------------------------------------

const char* PairSideName(bool onCopy) { return onCopy ? "the friend's copy" : "our Sora"; }

// LogLine-only memory of which summoned objects follow whom.
void RememberFollow(Addr object, Addr maker, bool onCopy, bool viaHook) {
    int found = -1;
    for (int i = 0; i < 16; ++i) {
        if (s_followNotes[i].object == object) found = i;
    }
    if (found >= 0 && s_followNotes[found].onCopy == onCopy) return;
    if (found < 0) found = s_followCursor++ % 16;
    s_followNotes[found].object = object;
    s_followNotes[found].onCopy = onCopy;
    if (s_followLines++ < 60) {
        char objName[33], makerName[33];
        const char* how = viaHook ? "the player its maker hooked" : "its maker's target";
        LogLine("aggro: %s (made by %s) follows %s (%s)", ModelNameOf(object, objName),
            ModelNameOf(maker, makerName), PairSideName(onCopy), how);
    }
}

// Something an enemy's script spawned follows whatever its maker follows.
Addr SubstituteForSpawn(Addr object) {
    const Addr maker = ScriptCensusMadeBy(object);
    if (maker == 0 || maker == object) return 0;
    if (TeamOf(maker) != 2) return 0;
    const Addr hooked = GrabShareHookedActor(maker, false);
    Addr stand;
    if (hooked != 0) {
        stand = hooked == LocalSora() ? 0 : hooked;
    } else {
        stand = ThreatPlayerSwapFor(maker);
    }
    RememberFollow(object, maker, stand != 0, hooked != 0);
    return stand;
}

// The player nearest to `from`, -1 = nobody. Downed players count only when everybody is down.
int NearestIndex(const Present* roster, int count, Addr from) {
    bool someoneUp = false;
    for (int i = 0; i < count; ++i) someoneUp = someoneUp || !roster[i].down;
    int best = -1;
    float bestGap = FLT_MAX;
    for (int i = 0; i < count; ++i) {
        if (s_leaveDowned && someoneUp && roster[i].down) continue;
        const float gap = SquaredGap(from, roster[i].actor);
        if (gap < bestGap) {
            bestGap = gap;
            best = i;
        }
    }
    return best;
}

Addr NearestPresentPlayer(Addr from) {
    Present roster[kPartyPlayerCount];
    const int best = NearestIndex(roster, GatherPresentPlayers(roster, kPartyPlayerCount), from);
    return best < 0 ? 0 : roster[best].actor;
}

// An ordinary (non boss) enemy in a 3 or 4 player party: if our Sora is far away and another
// player is clearly nearer, that player is the one it sees.
Addr SubstituteForPartyEnemy(Addr enemy) {
    if (!NetLinkIsHost() && boss_stand::Computes(s_friendEnemyMode)) {  // the host's pick first (KH2COOP_FRIEND_ENEMY_STAND_IN)
        char nameBuf[33];
        const FriendStand f = FriendStandFor(enemy, ModelNameOf(enemy, nameBuf), false, s_friendEnemyMode);
        if (f.opinion) {
            ++s_scriptSwaps;
            return f.stand;
        }
    }
    Present roster[kPartyPlayerCount];
    const int count = GatherPresentPlayers(roster, kPartyPlayerCount);
    const int meIdx = IndexOfPlayer(roster, count, NetLinkPlayerId());
    if (meIdx < 0) return 0;
    const float myGap = SquaredGap(enemy, roster[meIdx].actor);
    if (myGap < kFarDistanceSq) return 0;
    const int bestIdx = NearestIndex(roster, count, enemy);
    if (bestIdx < 0 || bestIdx == meIdx) return 0;
    if (SquaredGap(enemy, roster[bestIdx].actor) >= myGap) return 0;
    ++s_scriptSwaps;
    return roster[bestIdx].actor;
}

// Two players: which actor (the friend's copy or nothing) an ordinary enemy's script sees.
Addr SubstituteForPairEnemy(Addr enemy, Addr sora) {
    const Addr copy = PairCopy();
    if (copy == 0 || PeerLeftAloneInMenu()) return 0;

    if (!NetLinkIsHost()) {
        const int hostSays = HostWorldHostTargetOf(enemy);
        if (hostSays != 0) return hostSays == 1 ? copy : 0;
    }

    const float mine = SquaredGap(enemy, sora);
    if (mine < kFarDistanceSq) return 0;
    if (SquaredGap(enemy, copy) >= mine) return 0;
    ++s_scriptSwaps;
    const Addr stand = copy;
    return stand;
}

// Host: an ordinary enemy whose script holds a player right now (a grab, or a reaction command that player pressed:
// the Samurai's duel, 301) sees that player as "the player" until it lets go, as the objects it makes already do
// (SubstituteForSpawn). Its scripted follow-through aims at "the player": if the script saw our Sora, the duel strike
// would hit our Sora (not in the duel) and never the friend's copy it holds, so the copy would stay held and the friend
// could not move. Bosses do the same in BossChoice, which also keeps the player they act on (ThreatBossActedOn,
// CommandShareBusy). True while the enemy holds someone, with `stand` set to them (0 for our own Sora).
Addr s_lastHolder = 0, s_lastCaptive = 0;
Word s_holderLines = 0;
bool HolderSeesItsCaptive(Addr enemy, Addr& stand) {
    if (!NetLinkIsHost() || ActorIsBoss(enemy)) return false;
    Addr held = GrabShareHookedActor(enemy, true);
    // Only the enemy holding them now: an earlier hooker's entry stays while somebody else holds that player.
    if (held != 0 && GrabShareHolderOf(held) == enemy) {
        GrabShareNoteHeld(enemy, held);
    } else {
        // Its next move is still about them: the Gambler lets the loser go and then turns "the player" into a die, and that was the
        // host, not the friend who lost.
        held = GrabShareJustHeldBy(enemy);
        if (held == 0) return false;
    }
    stand = held == LocalSora() ? 0 : held;
    if (stand != 0) ++s_scriptSwaps;
    if ((enemy != s_lastHolder || held != s_lastCaptive) && s_holderLines < 40) {
        ++s_holderLines;
        char nameBuf[33];
        LogLine("aggro: %s holds %s: it sees them as its player until it lets go", ModelNameOf(enemy, nameBuf),
            NameOfPlayer(PlayerIdForActor(held)));
    }
    s_lastHolder = enemy;
    s_lastCaptive = held;
    return true;
}

// A field object's script sees the friend whose command it carries out (logged when it changes).
Addr s_lastFieldObject = 0, s_lastFieldUser = 0;
Word s_fieldUserLines = 0;
void NoteFieldUser(Addr object, Addr user) {
    ++s_scriptSwaps;
    if ((object != s_lastFieldObject || user != s_lastFieldUser) && s_fieldUserLines < 40) {
        ++s_fieldUserLines;
        char nameBuf[33];
        LogLine("aggro: %s carries out %s's command: it sees them as its player until it is over",
            ModelNameOf(object, nameBuf), NameOfPlayer(PlayerIdForActor(user)));
    }
    s_lastFieldObject = object;
    s_lastFieldUser = user;
}

// The reaction command being started now (ThreatCommandBegins).
Addr s_commandEnemy = 0, s_commandUser = 0;

Addr SubstituteUnguarded(Addr actor) {
    if (!s_scriptSwap) return 0;
    const Addr sora = static_cast<Addr>(Peek64(GameBase() + kPlayer));
    if (sora == 0) return 0;

    if (actor == s_commandEnemy) return s_commandUser == LocalSora() ? 0 : s_commandUser;
    if (Addr held = 0; RikuHoldPlayerFor(actor, held)) return held;
    // The step of a move that holds a player: "the player" is the one it holds, also with a second one in the same move.
    if (const Addr held = HeldStepActor(); held != 0 && TeamOf(actor) == 2 && PlayerIdForActor(held) >= 0)
        return held == LocalSora() ? 0 : held;

    const Word team = TeamOf(actor);
    if (team == 3) {
        // A field object carrying out a friend's command (the prologue's sack, F_TT110 507) or holding a friend's
        // copy sees that copy as "the player" until the command is over, as enemies do (HolderSeesItsCaptive);
        // otherwise its follow-up capture takes the host's own Sora and holds it for good. Otherwise the maker's
        // stand-in.
        const Addr user = CommandShareUserOf(actor);
        if (user != 0) {
            NoteFieldUser(actor, user);
            return user;
        }
        Addr captive = 0;
        if (HolderSeesItsCaptive(actor, captive) && captive != 0) return captive;
        char nameBuf[33];
        const char* model = ModelNameOf(actor, nameBuf);
        // The Seven Wonders bag offers "jump on" to a player within 300: that is whoever is nearest while nobody rides it. It
        // only looked at the host, so a friend beside it got nothing while the host stood across the hill.
        if (std::strncmp(model, "F_TT110", 7) == 0 && NetLinkIsHost() && !CommandShareHostUses(actor)) {
            const Addr nearest = NearestPresentPlayer(actor);
            if (nearest == 0 || nearest == LocalFieldSora()) return 0;
            ++s_scriptSwaps;
            return nearest;
        }
        // The bins on the Seven Wonders hill get in the way of whoever rides the bag, and offer that rider the jump over them.
        if (std::strncmp(model, "F_TT100", 7) == 0)
            if (const Addr rider = CommandShareRiderOf("F_TT110")) {
                static Addr s_lastRider = 0;
                if (rider != s_lastRider) LogLine("aggro: the bins see %s on the bag as the player", NameOfPlayer(PlayerIdForActor(rider)));
                s_lastRider = rider;
                ++s_scriptSwaps;
                return rider;
            }
        return SubstituteForSpawn(actor);
    }

    if (team != 2) return 0;
    Addr captive = 0;
    if (HolderSeesItsCaptive(actor, captive)) return captive;

    if (ActorIsBoss(actor)) return BossStandIn(actor);
    if (PartyPlayersEnabled()) return SubstituteForPartyEnemy(actor);
    return SubstituteForPairEnemy(actor, sora);
}

// Runs the original AI script routine while recording which thread is inside it.
int RunScriptTracked(Addr thread, void* table, void* argA, void* argB) {
    const Addr enclosing = s_runningThread;
    s_runningThread = thread;
    int rc = 0;
    __try {
        rc = s_origAiRun(thread, table, argA, argB);
    } __finally {
        s_runningThread = enclosing;
    }
    return rc;
}

int __fastcall OnAiRun(Addr thread, void* table, void* argA, void* argB) {
    FormSkinRebaseAiThread(thread);  // a no-op: threads follow their file at the move

    // Playable body characters (Riku) have no party AI script; only their own AI program may run.
    Addr owner = 0;
    volatile bool isBodyRun = false;  // written inside __try, read after a possible fault
    volatile bool ownerIsBody = false;
    __try {  // the thread or its owner may be garbage
        owner = thread != 0 ? static_cast<Addr>(Peek64(thread + kFieldThreadOwner)) : 0;
        if (owner != 0 && CharacterBodyRow(*reinterpret_cast<const volatile Word*>(owner + kFieldBodyObject))) {
            ownerIsBody = true;
            const Addr ownAi = *reinterpret_cast<const volatile Addr*>(owner + kFieldAiThread);
            if (ownAi != 0 && ownAi != thread) FormSkinRebaseAiThread(ownAi);
            if (ownAi == 0 || ownAi == thread) {
                isBodyRun = true;
            } else {
                const Addr mine = *reinterpret_cast<const volatile Addr*>(thread);
                const Addr theirs = *reinterpret_cast<const volatile Addr*>(ownAi);
                isBodyRun = mine == theirs;
            }
        }
    }
    __except (kSwapCatchAll) {
        isBodyRun = ownerIsBody;
        owner = Addr{0};
    }
    if (isBodyRun) return 0;

    // A held actor's look files are moving; its threads (and their children, by their own owner) wait until the hold
    // ends, when the layout's moves have been followed and CompleteMovedLook has run.
    if (ai_follow::SkipForHeldOwner(owner, owner != 0 && FormSkinActorPending(owner))) {
        static unsigned skipLogged = 0;
        if (skipLogged++ < 8)
            LogLine("form look: AI thread %p of a held actor skipped this frame", reinterpret_cast<void*>(thread));
        return 0;
    }

    if (!CoopOn()) return RunScriptTracked(thread, table, argA, argB);

    const Addr stand = owner != 0 ? ThreatPlayerSwapFor(owner) : 0;
    if (stand == 0) return RunScriptTracked(thread, table, argA, argB);

    Addr volatile* cell = reinterpret_cast<Addr volatile*>(GameBase() + kPlayer);
    const Addr realPlayer = *cell;
    *cell = stand;
    const bool wasSwapped = g_swapActive;
    g_swapActive = stand != 0;
    int rc = 0;
    __try {
        rc = RunScriptTracked(thread, table, argA, argB);
    } __finally {  // also after a fault that a friend's command survives: the copy stayed "the player" for the rest of the fight
        g_swapActive = wasSwapped;
        if (*cell == stand) *cell = realPlayer;
    }
    return rc;
}

// ---------------------------------------------------------------------------------------------
// Enemy brain: bound enemies skip it; so do enemies waiting for a downed player
// ---------------------------------------------------------------------------------------------
// The one player still up is in a boss's hands. The catch is that boss's own move, and it has to run to its end: stopped
// halfway, the command that frees the player found nothing to undo and crashed the game.
bool HeldByAnEnemy(Addr player) {
    return player != 0 && ((Peek32(player + kFieldPlayedOn) & kInTheirMotion) != 0 || RikuHoldKeeps(player));
}

bool EnemyShouldWait(Addr actor) {
    if (TeamOf(actor) != 2) return false;
    const Addr health = static_cast<Addr>(Peek64(actor + kFieldHealthPtr));
    if (health == 0 || PeekS32(health) <= 0) return false;
    if (!IsLiveActor(actor)) return false;

    if (PartyPlayersEnabled()) {
        Present roster[kPartyPlayerCount];
        const int count = GatherPresentPlayers(roster, kPartyPlayerCount);
        bool standingExists = false;
        bool standingClose = false;
        bool downedClose = false;
        for (int i = 0; i < count; ++i) {
            const bool close = SquaredGap(actor, roster[i].actor) < kFarDistanceSq;
            if (roster[i].down) {
                if (close && !DownForLong(roster[i].id)) downedClose = true;
                continue;
            }
            if (HeldByAnEnemy(roster[i].actor)) return false;
            standingExists = true;
            if (close) standingClose = true;
        }
        if (!standingExists || !downedClose || standingClose) return false;
        return NearestStandingCompanion(actor) == 0;
    }

    const Addr copy = PairCopy();
    if (copy == 0) return false;
    const Addr sora = LocalSora();
    const bool soraIsDown = KnockDownIsDown();
    const bool copyIsDown = PeerNotUpYet();
    if (soraIsDown == copyIsDown || DownForLong(0) || DownForLong(1)) return false;
    const Addr standing = soraIsDown ? copy : sora;
    const Addr fallen = soraIsDown ? sora : copy;
    if (HeldByAnEnemy(standing)) return false;
    if (SquaredGap(actor, standing) < kFarDistanceSq) return false;
    if (SquaredGap(actor, fallen) >= kFarDistanceSq) return false;
    return NearestStandingCompanion(actor) == 0;
}

// Returns 1 to skip the game's brain this step, 0 to let it run.
int BrainVerdict(Addr actor) {
    __try {  // actor may be half torn down
        if (actor != 0 && HostWorldSkipsBrain(actor)) {
            ++s_boundBrainSkips;
            return 1;
        }
        const bool waiting = s_waitForDowned && actor != 0 && EnemyShouldWait(actor);
        if (waiting && Peek32(actor + kFieldMotion) != 0 && ProxyHasMotion(actor, kStandMotion)) {
            ProxySetMotion(actor, kStandMotion);
            ++s_idleResets;
        }
        if (waiting) {
            ++s_waitSkips;
            return 1;
        }
    }
    __except (kSwapCatchAll) {}
    return 0;
}

void __fastcall OnBrain(Addr actor) {
    if (BrainVerdict(actor) == 1) return;
    // The friend's copy of a boss plays one move of the host's (shared_move.cpp): the move runs (actor+0x390), his choice of the
    // next one doesn't. Its script stands at the start of the fight here, and its opening attack cut the move short.
    if (BossMoveShareOwnBrain(actor)) {
        reinterpret_cast<void(__fastcall*)(Addr)>(GameBase() + kRunMoves)(actor + kFieldMoves);
        return;
    }
    s_origBrain(actor);
}

// ---------------------------------------------------------------------------------------------
// Answers that need a guard around them
// ---------------------------------------------------------------------------------------------
int TargetIdUnguarded(Addr actor) {
    if (actor == 0) return 0;
    if (s_bossesPickNearest) {
        char nameBuf[33];
        const char* model = ModelNameOf(actor, nameBuf);
        if (NameIsBoss(model)) {
            if (NameIsLastXemnas(model) && RikuHoldOwnMove(actor)) return MyPlayerId() + 1;
            const BossLock* lock = LockFor(actor);
            if (lock != nullptr) return lock->playerId + 1;
        }
    }
    return PlayerIdForActor(ActorOfHandle(Peek32(actor + kFieldTargetBlock))) + 1;  // not a player: -1 + 1
}

void ReviewEveryEnemyGuarded() {
    __try { ReviewEveryEnemy(); }
    __except (kSwapCatchAll) {}
}

// True (and remembers the value) when a cumulative counter moved since its last print.
bool CounterMoved(Word now, Word& previous) {
    if (now == previous) return false;
    previous = now;
    return true;
}

bool EnvOn(const char* key, int fallback) { return SettingInt(key, fallback) == 1; }

}  // namespace

// ---------------------------------------------------------------------------------------------
// Public interface
// ---------------------------------------------------------------------------------------------
std::uintptr_t AggroCurrentAiThread() { return s_runningThread; }

std::uintptr_t ThreatPlayerSwapFor(std::uintptr_t actor) {
    __try { return SubstituteUnguarded(actor); }
    __except (kSwapCatchAll) { return 0; }
}

void ThreatBossActedOn(std::uintptr_t boss, std::uintptr_t player, const char* what) {
    if (!s_bossesPickNearest) return;
    if (boss == 0) return;
    const int victim = PlayerIdForActor(player);
    if (victim < 0) return;  // not a player
    char nameBuf[33];
    const char* model = ModelNameOf(boss, nameBuf);
    if (!NameIsBoss(model)) return;

    const Qword now = GetTickCount64();
    BossLock* lock = LockFor(boss);
    const bool isNews = lock == nullptr || lock->playerId != victim;
    if (lock == nullptr) {
        lock = NewLockFor(boss, now);
        lock->playerId = victim;
        lock->lockedAt = now;
        lock->stickUntil = 0;
    } else if (isNews && std::strcmp(what, "struck") == 0 && RoxasBallsOut(boss, model)) {
        if (++s_bossStrikeHolds <= 60) LogLine("aggro: boss %s %s %s with his balls out: stays with %s", model, what, NameOfPlayer(victim), NameOfPlayer(lock->playerId));
        return;    // a blow that caught somebody else on its way
    } else if (isNews) {
        lock->playerId = victim;
        lock->lockedAt = now;
    }
    lock->stickUntil = now + kBossStrikeStickMs;
    lock->awaySince = 0;
    if (!isNews && s_bossStrikeHolds >= 20) return;
    ++s_bossStrikeHolds;
    if (s_bossStrikeHolds > 60) return;
    LogLine("aggro: boss %s %s %s: keeps it as its player for %llu s%s", model, what, NameOfPlayer(victim),
        static_cast<unsigned long long>(kBossStrikeStickMs / 1000), isNews ? " (switched to it)" : "");
}

void ThreatCommandBegins(std::uintptr_t enemy, std::uintptr_t user) {
    s_commandEnemy = 0;
    if (!NetLinkIsHost() || PlayerIdForActor(user) < 0) return;
    __try {
        char nameBuf[33];
        if (NameIsLastXemnas(ModelNameOf(enemy, nameBuf)) && RikuHoldOwnMove(enemy)) return;
    } __except (kSwapCatchAll) {
        return;
    }
    ThreatBossActedOn(enemy, user, "starts a command of");
    s_commandEnemy = enemy;
    s_commandUser = user;
}

void ThreatCommandEnds() { s_commandEnemy = s_commandUser = 0; }

std::uintptr_t ThreatCommandUser(std::uintptr_t enemy) { return enemy != 0 && enemy == s_commandEnemy ? s_commandUser : 0; }

void ThreatTestFlip(std::uintptr_t boss) {
    static const bool debugOn = SettingInt("KH2COOP_DEBUG", 0) == 1;
    const bool on = debugOn && SessionSettingInt("KH2COOP_TEST_FLIP_AFTER_FLAG", 0) == 1;
    if (on) s_testFlipBoss = boss;
}

// A boss (a team-2 actor whose model starts with B_) is in our actor list (join where I am: the join waits for it).
bool ThreatBossHere() {
    __try {
        Addr cursor = LocalSora();
        for (int hops = 0; cursor != 0 && hops < 512; ++hops) {
            if (Peek32(cursor + kFieldTeam) == 2 && ActorIsBoss(cursor)) return true;
            cursor = ActorOfHandle(Peek32(cursor + kFieldNextActor));
        }
    } __except (kSwapCatchAll) {
    }
    return false;
}

bool ThreatEnemyAlive() {
    __try {
        Addr cursor = LocalSora();
        for (int hops = 0; cursor != 0 && hops < 512; ++hops) {
            const Addr health = Peek32(cursor + kFieldTeam) == 2 ? static_cast<Addr>(Peek64(cursor + kFieldHealthPtr)) : 0;
            if (health != 0 && PeekS32(health) > 0) return true;
            cursor = ActorOfHandle(Peek32(cursor + kFieldNextActor));
        }
    } __except (kSwapCatchAll) {
        return true;
    }
    return false;
}

int ThreatTargetOf(std::uintptr_t actor) {
    __try { return TargetIdUnguarded(actor); }
    __except (kSwapCatchAll) { return 0; }
}

// ---------------------------------------------------------------------------------------------
// Setup and per-frame work
// ---------------------------------------------------------------------------------------------
void ThreatInit() {  // called once at start-up
    s_logOn = EnvOn("KH2COOP_AGGRO_LOG", 0);
    s_leaveDowned = EnvOn("KH2COOP_DOWNED", 1);
    const bool wantScriptSwap = EnvOn("KH2COOP_AI_NEAREST_PLAYER", 1);
    s_bossesPickNearest = EnvOn("KH2COOP_BOSS_NEAREST_PLAYER", 1);
    s_bossLockMode = SettingInt("KH2COOP_BOSS_LOCK_TABLE", 1) == 0 ? 0 : 1;
    s_friendBossMode = SettingInt("KH2COOP_FRIEND_BOSS_STAND_IN", boss_stand::kBossDefault);
    s_friendEnemyMode = SettingInt("KH2COOP_FRIEND_ENEMY_STAND_IN", boss_stand::kEnemyDefault);
    if (!boss_stand::Computes(s_friendBossMode)) s_friendBossMode = boss_stand::kModeOff;
    if (!boss_stand::Computes(s_friendEnemyMode)) s_friendEnemyMode = boss_stand::kModeOff;
    LogLine("aggro: a friend's bound boss copy follows the host's pick as the player: %s (KH2COOP_FRIEND_BOSS_STAND_IN=%d); ordinary enemies: %s (KH2COOP_FRIEND_ENEMY_STAND_IN=%d)",
        s_friendBossMode == boss_stand::kModeAct ? "on" : (s_friendBossMode == boss_stand::kModeLog ? "log only" : "off"), s_friendBossMode,
        s_friendEnemyMode == boss_stand::kModeAct ? "on" : (s_friendEnemyMode == boss_stand::kModeLog ? "log only" : "off"), s_friendEnemyMode);
    if (s_bossLockMode == 0) LogLine("aggro: boss lock table: the old 8 slots (KH2COOP_BOSS_LOCK_TABLE=0)");

    static const std::uint8_t aiPrologue[9] = {0x48, 0x8B, 0xC4, 0x55, 0x53, 0x56, 0x57, 0x41, 0x54};
    const bool aiRunHooked = InstallHookAlways(0x41B400, aiPrologue, sizeof(aiPrologue),
                                                reinterpret_cast<void*>(&OnAiRun),
                                                reinterpret_cast<void**>(&s_origAiRun),
                                                "AI script run (nearest player; body characters)");
    s_scriptSwap = wantScriptSwap && aiRunHooked;
    if (s_scriptSwap) {
        LogLine("aggro: enemies far from our Sora see the Sora copy as the player when it is closer "
            "(they stay and fight it instead of vanishing)%s",
            s_bossesPickNearest ? "; bosses (one brain) go for the nearer player" : "");
    }

    static const std::uint8_t brainPrologue[9] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9};
    const bool waitHookWanted = s_leaveDowned && EnvOn("KH2COOP_DOWNED_STAY", 1) && EnvOn("KH2COOP_DOWNED_WAIT", 1);
    if (!waitHookWanted) {
        InstallHook(0x3B4460, brainPrologue, sizeof(brainPrologue), reinterpret_cast<void*>(&OnBrain),
                     reinterpret_cast<void**>(&s_origBrain), "enemy brain (one brain)");
    }

    if (s_logOn || EnvOn("KH2COOP_OWN_HITS_ONLY", 1)) {
        static const std::uint8_t attackerPrologue[10] = {0x48, 0x89, 0x5C, 0x24, 0x08,
                                                          0x57, 0x48, 0x83, 0xEC, 0x20};
        InstallHook(0x411300, attackerPrologue, sizeof(attackerPrologue),
                     reinterpret_cast<void*>(&OnNoteAttacker), reinterpret_cast<void**>(&s_origNoteAttacker),
                     "RecordAttacker "
                     "(each hit's attacker)");
    }

    if (!s_logOn && !NearerCopyOn() && !s_leaveDowned) return;

    static const std::uint8_t putTargetPrologue[11] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48,
                                                       0x89, 0x6C, 0x24, 0x18, 0x57};
    InstallHook(0x3BE2B0, putTargetPrologue, sizeof(putTargetPrologue), reinterpret_cast<void*>(&OnPutTarget),
                 reinterpret_cast<void**>(&s_origPutTarget), "SetTarget (aggro log)");

    if (NearerCopyOn()) {
        LogLine("aggro: experiment on: enemies that would target Sora "
            "target the copy when it is closer");
    }

    if (!s_leaveDowned) return;
    s_stayOnDowned = EnvOn("KH2COOP_DOWNED_STAY", 1);
    const char* stayNote = s_stayOnDowned ? " (those far from that one stay on the downed player)" : "";
    LogLine("aggro: enemies leave a downed player for the one still up%s", stayNote);
    s_waitForDowned = s_stayOnDowned && EnvOn("KH2COOP_DOWNED_WAIT", 1) &&
                      InstallHook(0x3B4460, brainPrologue, sizeof(brainPrologue),
                                   reinterpret_cast<void*>(&OnBrain), reinterpret_cast<void**>(&s_origBrain),
                                   "enemy brain (wait while a player is down)");
    if (s_waitForDowned) {
        LogLine("aggro: those enemies wait in place (idle, no attacks) "
            "until the downed player is up");
    }
}

void ThreatFrame() {  // called every frame
    ThreatCommandEnds();  // also after a fault inside the command
    if (s_origPutTarget == nullptr) return;
    ++s_tickCount;
    NoteDowns();

    const bool reviewNow = s_tickCount % 10 == 0 || !NetLinkIsHost();
    if ((NearerCopyOn() || s_leaveDowned) && reviewNow) ReviewEveryEnemyGuarded();

    const bool everyTenSeconds = s_tickCount % 600 == 0;
    if (everyTenSeconds) {
        static struct {
            Word hostPicks, swaps, offDowned, held, boundSkips, waitSkips;
        } shown = {};
        static Word shownStand = 0;  // every counter of the friend stand-in in one number
        const Word standTotal = s_friendStandActs + s_friendStandOwn + s_friendStandNoActor + s_friendStandLogged + s_ringAgree +
                                s_ringMismatch;
        if (CounterMoved(standTotal, shownStand)) {
            LogLine("aggro: friend boss stand-in so far: acted %u, own Sora %u, no copy %u, log only %u; arm rings: spawner agrees %u, MISMATCH %u, no data %u",
                s_friendStandActs, s_friendStandOwn, s_friendStandNoActor, s_friendStandLogged, s_ringAgree, s_ringMismatch, s_ringNoData);
        }
        if (CounterMoved(s_hostPicksApplied, shown.hostPicks)) {
            LogLine("aggro: our enemies' targets set to the host's pick "
                "so far: %u",
                s_hostPicksApplied);
        }
        if (CounterMoved(s_scriptSwaps, shown.swaps)) {
            LogLine("aggro: enemy updates with the Sora copy as the "
                "player so far: %u",
                s_scriptSwaps);
        }
        if (CounterMoved(s_movedOffDowned, shown.offDowned)) {
            LogLine("aggro: enemies moved off a downed player so far: %u", s_movedOffDowned);
        }
        if (CounterMoved(s_heldOnDowned, shown.held)) {
            LogLine("aggro: enemies kept in place while a player is down "
                "(far from the one still up) so far: %u",
                s_heldOnDowned);
        }
        if (CounterMoved(s_boundBrainSkips, shown.boundSkips)) {
            LogLine("aggro: brain steps of bound enemies skipped "
                "so far (one brain): %u",
                s_boundBrainSkips);
        }
        if (CounterMoved(s_waitSkips, shown.waitSkips)) {
            LogLine("aggro: enemy brain steps skipped while waiting for a downed "
                "player so far: %u (idle motion set %u)",
                s_waitSkips, s_idleResets);
        }
    }

    if (!s_logOn || !everyTenSeconds) return;

    bool anything = s_hitsFromCopy != 0;
    for (const auto& row : s_pickTally) {
        for (Word cell : row) anything = anything || cell != 0;
    }
    if (!anything) return;

    LogLine("aggro: last 10 s: copy hits recorded %u (as party attacker %u); "
        "Sora -> copy %u (no copy %u, copy not closer %u). "
        "SetTarget picks by mode (none / Sora / companion / Sora copy / other):",
        s_hitsFromCopy, s_copyIsPartyAttacker, s_targetsMoved, s_missingCopy, s_copyFarther);
    s_targetsMoved = 0;
    s_missingCopy = 0;
    s_copyFarther = 0;
    for (int mode = 0; mode < 8; ++mode) {
        const Word* r = s_pickTally[mode];
        if (r[0] + r[1] + r[2] + r[3] + r[4] == 0) continue;
        LogLine("  mode %d: %u / %u / %u / %u / %u", mode, r[0], r[1], r[2], r[3], r[4]);
    }
    std::memset(s_pickTally, 0, sizeof(s_pickTally));
    s_hitsFromCopy = 0;
    s_copyIsPartyAttacker = 0;
}

}  // namespace kh2coop
