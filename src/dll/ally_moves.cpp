// What the host's Donald, Goofy or guest does, shown in the friends' games.
//
// world_sync.cpp puts a friend's Donald where the host's is and plays the same animation. Two things were missing:
// - Where the animation stands. A move he did twice in a row played once (the animation's number did not change), and each one
//   began at its first frame without the game's cross-fade. The host now sends the place in the animation every frame; the
//   friend follows it with the rules of the players' copies (copy_clock.hpp, ProxyFollowMotion).
// - His abilities and spells. Their light, shots and sounds come from an action script that his own brain starts, by name, with
//   exe+0x3CAA90; a friend's Donald has no brain (the host's does the thinking). The host sends each start with its target, and
//   the friend starts the same script at the same moment of the picture. What it does to HP stays the host's.
//   The script starts the cast's animation itself, waits for a mark in it and stops when another one plays by then (Donald's
//   script file, all his spells). So that one request of a mirrored ally goes through (AllyMovesLetMotion), and the host's
//   picture leaves it alone until it shows the same animation (AllyMovesKeepMotion).
//
// The game (exe+): 0x3CAA90(script, name): script = actor+0x390, the name from the ability's row. actor+0xBF8: the target, a
// {handle, point} twice (the second is the first again or nothing) and a mode; actor+0xD58: the ability's number (u8).
// script+0x120: the running action (0 = none); exe+0x2A23D48: the script whose step runs now.
//
// KH2COOP_ALLY_MOVES: 1 on (default), 2 only log the starts, 0 off.
#include "ally_moves.hpp"

#include <windows.h>

#include <cstring>
#include <limits>

#include "ally_moves_rules.hpp"
#include "avatar_link.hpp"
#include "common.hpp"
#include "offsets.hpp"
#include "party_players.hpp"
#include "puppet.hpp"
#include "reliable_link.hpp"
#include "world_sync.hpp"

namespace kh2coop {
namespace {

using Addr = std::uintptr_t;

constexpr std::uint32_t kTag = 0x3632484B;  // "KH26"
constexpr std::uint16_t kRev = 1;
constexpr Addr kFnStart = 0x3CAA90, kFnStartNow = 0x3CAE60, kFnFindRow = 0x3CA700, kFnEnd = 0x3CAEC0, kFnInAir = 0x3BA9A0, kScript = 0x390, kFnToHandle = 0x4AD240, kFnToObject = 0x4AD270;
constexpr std::uint8_t kSigStart[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0xF6, 0x81, 0x2C, 0x01, 0x00, 0x00, 0x01, 0x48, 0x8B, 0xD9};
constexpr Addr kAllies = ::kh2coop::offsets::kFriend1Actor, kObjectRow = 0x918;
constexpr Addr kMotion = 0x180, kClock = 0x19C, kBlend = 0x1A0, kParked = 0x1A4;
constexpr Addr kTarget = 0xBF8, kAbility = 0xD58, kEffectMode = 0xB63628;
constexpr Addr kRunning = kScript + 0x120, kScriptNow = 0x2A23D48;

enum Kind : std::uint8_t { kClips, kStart };
enum Whom : std::uint8_t { kNobody, kPlayer, kEnemy, kAlly };
#pragma pack(push, 1)
struct Head {
    std::uint32_t tag;
    std::uint16_t rev;
    std::uint32_t build;
    std::uint8_t kind, count;
    std::uint32_t at;
};
struct ClipEntry {
    std::uint32_t objectId;
    std::int32_t motion;
    float time;
};
struct ClipPacket {
    Head h;
    ClipEntry ally[2];
};
struct Target {
    std::uint32_t handle, point, handle2, point2, mode;
};
struct StartPacket {
    Head h;
    std::uint16_t room, instance, enemy;
    std::uint32_t objectId;
    char name[16];
    std::uint8_t whom, player, ability;
    std::uint32_t targetObject;
    Target target;  // its handles are the host's: only "none" and "the same" mean something to us
};
#pragma pack(pop)

void(__fastcall* g_realStart)(Addr, const char*) = nullptr;
void(__fastcall* g_realStartNow)(Addr, const char*) = nullptr;
int g_mode = 0;
bool g_host = false, g_ours = false;
bool g_command = false;  // a player's command on an ally runs right now
ally_moves::Track g_tracks[2];
struct Show {  // one of our mirrored allies plays the host's ability
    Addr actor = 0, action = 0;  // action: 0 once it has ended
    ally_moves::OwnClip clip;
    ULONGLONG began = 0;
    char name[16] = {};
    bool moved = false;  // the script has started an animation
    bool told = false;   // the log has said that it waits
};
Show g_shows[2];
StartPacket g_due[16];
int g_dueCount = 0;
unsigned g_logs = 0;

template <typename T>
T Get(Addr address) {
    return *reinterpret_cast<const volatile T*>(address);
}

std::uint32_t ObjectId(Addr actor) {
    const Addr row = actor ? Get<Addr>(actor + kObjectRow) : 0;
    return IsObjectEntry(row) ? Get<std::uint32_t>(row) : 0;
}

int AllySlot(Addr actor) {
    for (int i = 0; i < 2; ++i)
        if (actor && actor == Get<Addr>(GameBase() + kAllies + 8 * i)) return i;
    return -1;
}

void NoteTarget(StartPacket& p, Addr actor) {
    std::memcpy(&p.target, reinterpret_cast<const void*>(actor + kTarget), sizeof p.target);
    const Addr target = p.target.handle ? reinterpret_cast<Addr(__fastcall*)(std::uint32_t)>(GameBase() + kFnToObject)(p.target.handle) : 0;
    if (!target) return;
    p.targetObject = ObjectId(target);
    const int copy = PlayerIdOfCopy(target);
    if (target == Get<Addr>(GameBase() + offsets::kListHead)) p.whom = kPlayer, p.player = static_cast<std::uint8_t>(NetLinkPlayerId());
    else if (copy >= 0) p.whom = kPlayer, p.player = static_cast<std::uint8_t>(copy);
    else if (AllySlot(target) >= 0) p.whom = kAlly;
    else if ((p.enemy = HostWorldNetIdOf(target, &p.instance)) != 0) p.whom = kEnemy;
}

Addr PlayerActor(unsigned player) {
    const Addr copy = PartyPlayerForPeer(player);
    return copy || player != 0 ? copy : ProxyCloneActor();  // a two-player game has one copy: the host's
}

Addr FindTarget(const StartPacket& p) {
    if (p.whom == kEnemy) return HostWorldBoundActor(p.enemy, p.instance);
    if (p.whom == kAlly) return HostWorldMirroredCompanion(p.targetObject);
    if (p.whom != kPlayer) return 0;
    return p.player == NetLinkPlayerId() ? Get<Addr>(GameBase() + offsets::kListHead) : PlayerActor(p.player);
}

void NoteStart(Addr script, const char* name) {
    const Addr actor = script - kScript;
    if (!g_ours && name && AllySlot(actor) >= 0) {
        StartPacket p{};
        p.objectId = ObjectId(actor);
        std::strncpy(p.name, name, sizeof p.name - 1);
        p.ability = Get<std::uint8_t>(actor + kAbility);
        NoteTarget(p, actor);
        if (g_logs++ < 400)
            LogLine("ally moves: %X starts \"%s\" (ability %u, motion %d) at %s %X (%X:%X %X:%X %X) %s", p.objectId, p.name, p.ability, Get<int>(actor + kMotion),
                    p.whom == kPlayer ? "player" : p.whom == kEnemy ? "enemy" : p.whom == kAlly ? "ally" : "nobody", p.targetObject,
                    p.target.handle, p.target.point, p.target.handle2, p.target.point2, p.target.mode,
                    g_host ? "" : "(our own game)");
        if (g_host && g_mode == 1 && !HostWorldSkipAi(actor)) {
            p.h = {kTag, kRev, NetLinkBuild(), kStart, 1, NetLinkNowMs()};
            p.room = Get<std::uint16_t>(GameBase() + offsets::kNow);
            p.instance = p.whom == kEnemy ? p.instance : static_cast<std::uint16_t>(WorldRoomInstance());
            ReliableBroadcast("ally move", &p, sizeof p);
        }
    }
}

void __fastcall HookStart(Addr script, const char* name) {
    NoteStart(script, name);
    g_realStart(script, name);
}

// trap_obj_act_start: an action started whatever runs. Allies use it for "appear", "leave" and the like too, which each game
// does by itself; only what a player's command starts (Riku's Dark Aura and Dark Shield) is told to the others.
void __fastcall HookStartNow(Addr script, const char* name) {
    if (g_command) NoteStart(script, name);
    g_realStartNow(script, name);
}

void SendClips() {
    ClipPacket p{};
    for (int i = 0; i < 2; ++i) {
        const Addr actor = Get<Addr>(GameBase() + kAllies + 8 * i);
        const std::uint32_t id = ObjectId(actor);
        if (!id || PlayerIdOfCopy(actor) >= 0) continue;
        p.ally[p.h.count++] = {id, Get<int>(actor + kMotion),
                               copy_clock::ClipTimeline(Get<float>(actor + kClock), Get<float>(actor + kBlend), Get<float>(actor + kParked))};
    }
    if (!p.h.count) return;
    p.h = {kTag, kRev, NetLinkBuild(), kClips, p.h.count, NetLinkNowMs()};
    NetLinkSendRaw(&p, static_cast<int>(sizeof(Head) + p.h.count * sizeof(ClipEntry)));
}

// An action that nothing may cut short (Simba's "event" at the start of a room, flag 1 or a higher priority) refuses every
// start until it ends. The host's ally has ended it, or he would not cast now; ours may wait for a brain it does not have.
void EndLockedAction(Addr actor, const char* name) {
    const Addr script = actor + kScript, running = Get<Addr>(actor + kRunning);
    const Addr row = reinterpret_cast<Addr(__fastcall*)(Addr, const char*)>(GameBase() + kFnFindRow)(Get<Addr>(script + 0x110), name);
    const std::uint32_t flags = Get<std::uint32_t>(script + 0x12C);
    const int priority = Get<int>(script + 0x128);
    if (!running || !row || (!(flags & 1) && priority <= Get<std::uint16_t>(row + 4))) return;
    if (g_logs++ < 400) LogLine("ally moves: ended our ally's locked action (priority %d, flags %X) for the host's \"%s\"", priority, flags, name);
    reinterpret_cast<void(__fastcall*)(Addr)>(GameBase() + kFnEnd)(script);
    *reinterpret_cast<std::uint64_t*>(script) = 0;
    *reinterpret_cast<std::uint32_t*>(script + 0x128) = 0;
    *reinterpret_cast<std::uint32_t*>(script + 0x12C) = 0;
}

// The host's ability start is on the screen now: our ally starts the same script.
void Play(const StartPacket& p) {
    const Addr actor = HostWorldMirroredCompanion(p.objectId);
    if (!actor || p.room != Get<std::uint16_t>(GameBase() + offsets::kNow) || Get<std::uint32_t>(GameBase() + kEffectMode) != 1) return;
    const Addr target = FindTarget(p);
    Target t = p.target;
    t.handle = target ? reinterpret_cast<std::uint32_t(__fastcall*)(Addr)>(GameBase() + kFnToHandle)(target) : 0;
    t.handle2 = p.target.handle2 == p.target.handle ? t.handle : 0;
    std::memcpy(reinterpret_cast<void*>(actor + kTarget), &t, sizeof t);
    *reinterpret_cast<std::uint8_t*>(actor + kAbility) = p.ability;
    if (g_logs++ < 400) LogLine("ally moves: our %X plays the host's \"%s\" at %X", p.objectId, p.name, target ? p.targetObject : 0);
    EndLockedAction(actor, p.name);
    g_ours = true;
    g_realStart(actor + kScript, p.name);
    g_ours = false;
    Show& s = g_shows[AllySlot(actor) == 1 ? 1 : 0];
    s = {};
    s.actor = actor;
    s.action = Get<Addr>(actor + kRunning);
    s.began = GetTickCount64();
    std::memcpy(s.name, p.name, sizeof s.name);
    static unsigned notStarted = 0;
    if (!s.action && notStarted++ < 40) {
        const Addr script = actor + kScript, brain = Get<Addr>(actor + 0x5B0);
        const Addr row = reinterpret_cast<Addr(__fastcall*)(Addr, const char*)>(GameBase() + kFnFindRow)(Get<Addr>(script + 0x110), p.name);
        LogLine("ally moves: \"%s\" did not start: row %d (priority %d), script flags %X, priority %d, brain flags %X, ground %X", p.name,
                row ? 1 : 0, row ? Get<std::uint16_t>(row + 4) : -1, Get<std::uint32_t>(script + 0x12C), Get<int>(script + 0x128),
                brain ? Get<std::uint32_t>(brain + 0x38) : 0xFFFFFFFFu, Get<std::uint32_t>(actor + 0x744));
    }
}

Show* ShowOf(Addr actor) {
    for (Show& s : g_shows)
        if (s.actor && s.actor == actor && s.action && Get<Addr>(actor + kRunning) == s.action) return &s;
    return nullptr;
}

void EndShows() {
    for (Show& s : g_shows) {
        if (AllySlot(s.actor) < 0) s = {};
        if (s.action && !s.moved && !s.told && GetTickCount64() - s.began > 500) {
            s.told = true;
            static unsigned waits = 0;
            if (waits++ < 60)
                LogLine("ally moves: \"%s\" still waits: script flags %X, in the air %d, +0x18C %X, +0x6C8 %X, motion %d, +0x744 %X", s.name,
                        Get<std::uint32_t>(s.actor + kScript + 0x12C),
                        reinterpret_cast<bool(__fastcall*)(Addr)>(GameBase() + kFnInAir)(s.actor) ? 1 : 0, Get<std::uint32_t>(s.actor + 0x18C),
                        Get<std::uint32_t>(s.actor + 0x6C8), Get<int>(s.actor + kMotion), Get<std::uint32_t>(s.actor + 0x744));
        }
        if (!s.action || ShowOf(s.actor)) continue;
        s.action = 0;
        if (g_logs++ < 400)
            LogLine("ally moves: \"%s\" ran for %llu ms", s.name, static_cast<unsigned long long>(GetTickCount64() - s.began));
    }
}

}  // namespace

void AllyMovesInit(bool host) {
    g_host = host;
    g_mode = SettingInt("KH2COOP_ALLY_MOVES", 1);
    if (g_mode && !InstallHook(kFnStart, kSigStart, sizeof kSigStart, reinterpret_cast<void*>(HookStart), reinterpret_cast<void**>(&g_realStart),
                               "ally moves: an ability starts"))
        g_mode = 0;
    if (g_mode)
        InstallHook(kFnStartNow, kSigStart, sizeof kSigStart, reinterpret_cast<void*>(HookStartNow), reinterpret_cast<void**>(&g_realStartNow),
                    "ally moves: a command's action starts");
    LogLine("ally moves: %s (KH2COOP_ALLY_MOVES)", g_mode == 1 ? "on" : g_mode ? "log only" : "off");
}

void AllyMovesCommand(bool runs) {
    g_command = runs;
}

std::uint32_t AllyMovesObjectId(std::uintptr_t actor) {
    return ObjectId(actor);
}

bool AllyMovesIsAlly(std::uintptr_t actor) {
    return AllySlot(actor) >= 0 && PlayerIdOfCopy(actor) < 0;
}

std::uintptr_t AllyMovesOurs(std::uint32_t objectId) {
    for (int i = 0; i < 2; ++i) {
        const Addr actor = Get<Addr>(GameBase() + kAllies + 8 * i);
        if (objectId && ObjectId(actor) == objectId && PlayerIdOfCopy(actor) < 0 && !HostWorldSkipAi(actor)) return actor;
    }
    return 0;
}

std::uintptr_t AllyMovesOursAt(int place) {
    const Addr actor = Get<Addr>(GameBase() + kAllies + 8 * place);
    return actor && AllyMovesOurs(ObjectId(actor)) == actor ? actor : 0;
}

std::uintptr_t AllyMovesShown(std::uint32_t objectId) {
    for (int i = 0; i < kAllyPlaces; ++i) {
        const Addr actor = Get<Addr>(GameBase() + kAllies + 8 * i);
        if (objectId && ObjectId(actor) == objectId && PlayerIdOfCopy(actor) < 0 && HostWorldSkipAi(actor)) return actor;
    }
    return 0;
}

bool AllyMovesOn() {
    return g_mode == 1;
}

void AllyMovesSetRole(bool host) {
    g_host = host;
    g_dueCount = 0;
    g_tracks[0] = g_tracks[1] = {};
    g_shows[0] = g_shows[1] = {};
}

bool AllyMovesLetMotion(std::uintptr_t actor, int motion) {
    if (g_mode != 1 || g_host || Get<Addr>(GameBase() + kScriptNow) != actor + kScript) return false;
    Show* s = ShowOf(actor);
    if (!s) return false;
    s->clip.Started(motion, GetTickCount64());
    s->moved = true;
    return true;
}

bool AllyMovesWaits(std::uintptr_t actor) {
    const Show* s = ShowOf(actor);
    return s && !s->moved && (Get<std::uint32_t>(actor + kScript + 0x12C) & 4) != 0;
}

bool AllyMovesKeepMotion(std::uintptr_t actor, int hostMotion, float hostTime, int& last, copy_clock::ClockState& clock) {
    for (Show& s : g_shows)
        if (s.actor == actor) return s.clip.Stays(Get<int>(actor + kMotion), Get<float>(actor + kClock), hostMotion, hostTime, GetTickCount64(), last, clock);
    return false;
}

void AllyMovesFrame() {
    if (g_mode != 1) return;
    if (g_host) {
        if (Get<std::uint8_t>(GameBase() + offsets::kInField)) SendClips();
        return;
    }
    EndShows();
    const std::uint32_t shown = NetLinkPlaybackSenderMs();
    int left = 0;
    for (int i = 0; i < g_dueCount; ++i) {
        const std::int32_t late = static_cast<std::int32_t>(shown - g_due[i].h.at);
        if (late < 0) g_due[left++] = g_due[i];
        else if (late < 300) Play(g_due[i]);  // an older one was lost and sent again: the host's does something else by now
    }
    g_dueCount = left;
}

void AllyMovesOnPacket(const char* buf, int n) {
    Head h;
    if (g_mode != 1 || g_host || n < static_cast<int>(sizeof h)) return;
    std::memcpy(&h, buf, sizeof h);
    if (h.rev != kRev || h.build != NetLinkBuild()) return;
    if (h.kind == kStart && n == static_cast<int>(sizeof(StartPacket))) {
        if (g_dueCount == static_cast<int>(sizeof g_due / sizeof g_due[0])) return;
        std::memcpy(&g_due[g_dueCount], buf, sizeof(StartPacket));
        g_due[g_dueCount++].name[sizeof(StartPacket::name) - 1] = 0;
        return;
    }
    if (h.kind != kClips || h.count > 2 || n != static_cast<int>(sizeof h + h.count * sizeof(ClipEntry))) return;
    for (int i = 0; i < h.count; ++i) {
        ClipEntry e;
        std::memcpy(&e, buf + sizeof h + i * sizeof e, sizeof e);
        ally_moves::Track* t = e.objectId == g_tracks[0].objectId ? &g_tracks[0] : e.objectId == g_tracks[1].objectId ? &g_tracks[1] : nullptr;
        if (!t) {
            t = &g_tracks[i];
            *t = {};
            t->objectId = e.objectId;
        }
        t->Add({h.at, e.motion, e.time});
    }
}

float AllyClipTime(std::uint32_t objectId, int motion, std::uint32_t hostMs) {
    for (const ally_moves::Track& t : g_tracks)
        if (objectId && t.objectId == objectId) return t.TimeAt(motion, hostMs);
    return std::numeric_limits<float>::quiet_NaN();
}

}  // namespace kh2coop
