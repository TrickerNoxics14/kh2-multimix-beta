// One set of enemies for the whole party in a Gummi Ship mission.
//
// Every game flies the mission by itself: the rail, the enemies and their shots run in each game (gummi_fly.cpp only adds
// the other players' ships and shots). So without this a friend's kill does nothing in your game. By the rules in
// gummi_share_rules.hpp:
// - Each enemy has the same name in every game: its place in the mission's own list, given when the game makes it. The
//   random numbers of its making come from that name too, so it starts at the same place everywhere.
// - Each game counts the HP its own ship takes from each enemy and sends the totals ("KH2*"); every game takes the others'
//   totals from its own enemy. A copied shot of another player still flashes and sparks here but takes nothing: their game
//   counts it. (A player whose flight is not one with ours, SamePlace, sends no totals for ours: their copied shots hit.)
// - The score is one: each game sends the points its enemies gave with their names, and every enemy counts once (by a
//   shot, a blast or its script; also one that only one of the games still had). The rest of a player's points (10 for a
//   hit, what their ship picked up) comes as a sum.
// - The flight starts together: a game through with the start event waits for the others (20 s at most), and later a
//   friend's place on the rail eases to that of the first player in the mission. A slow PC doesn't run in slow motion.
//
// The game (exe+):
// - 0x1E1BA0: the mode's steps, state 0xAD9474 (gummi_fly.cpp). In state 5 it calls the start event 0x20FF40 every frame
//   while that returns busy; then the rail (0x1E8130) and the enemies (0x1EAE70) begin.
// - 0x729740: the rail. +0x14 the place on it, a float that grows by the frame time (1 = 1/60 s) while +0xD0 is 2.
// - 0x1EE780 (the enemies' list): its step, once a frame: the rail's place starts rows, their timers count the frame time.
// - 0x1548E0 sets the frame time, once a frame: 1, or 2 for any longer frame (0x71741C not 0: what the frame took, 6 at
//   most; the game itself uses that elsewhere).
// - 0xAEA270: the enemies' list: +0x20 its rows (0xB8 bytes each, +0x28 how many). A row makes groups (0x1EC330); a group
//   (+8 its row, +0x1C u16 how many it has made) makes one enemy with each call of 0x1EF230.
// - 0x212F80 and 0x1F66D0 make every enemy (the second one the chasers): (row of the kinds, , place, turn) -> gb::ENEMY;
//   the first makes the enemy's parts too, with itself. A kind's row starts with its number. A chaser no group makes comes
//   from an enemy's gun, for the ship of this game: those are not shared (a friend's copied shots shoot ours down too).
// - gb::ENEMY: +0x450 HP (0 it can't be hurt, -1 shot down: its next step 0x213370 destroys it), +0x454 and +0xA8 the hit
//   flash, +0x470 flags (kDying, kProtected; 0x20 flash), +0x1FC bit 0 gone (its memory goes next frame), +0x474 the next
//   one in the list 0xAF7618 (a handle, 0x4AD270).
// - 0x214190 (enemy, attack): a player's weapon hits an enemy. (0x2142D0 is the enemies' own area attack: every game has
//   it.)
// - 0x783CA0: the mode's random number, u32.
//
// KH2COOP_GUMMI_SHARE: 1 on (default), 0 off. KH2COOP_GUMMI_SHARE_LOG=1: every enemy and hit in the log.
#include "gummi_share.hpp"

#include <windows.h>

#include <cmath>
#include <cstddef>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "gummi_fly.hpp"
#include "gummi_share_rules.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

namespace gs = gummi_share;
using Addr = std::uintptr_t;

constexpr Addr kScene = 0x9006B4;  // u32: 2 = a Gummi Ship mission
constexpr std::uint32_t kMissionScene = 2;
constexpr Addr kRoute = 0x9A8788, kEx = 0x9A878C, kLevel = 0x716C04;  // the mission (0x716C00, the level gummi_fly.cpp reads, stops at 3)
constexpr Addr kModeState = 0xAD9474;
constexpr Addr kRail = 0x729740, kRailPlace = 0x14, kRailState = 0xD0;
constexpr std::uint32_t kRailRuns = 2;
constexpr Addr kSpawner = 0xAEA270, kRows = 0x20, kRowCount = 0x28, kRowSize = 0xB8;
constexpr Addr kGroupRow = 0x08, kGroupMade = 0x1C;
constexpr Addr kEnemies = 0xAF7618;
constexpr Addr kPlace = 0x08, kFlashColor = 0xA8, kHp = 0x450, kFlashTime = 0x454, kFlags = 0x470, kNext = 0x474, kGone = 0x1FC;
constexpr std::uint32_t kFlash = 0x20;
constexpr Addr kFrameTime = 0x717480, kFrameCounted = 0x717484;  // f32: with and without the game's slow motion
constexpr Addr kFramePart = 0x717488;                            // f32: 1 / the first
constexpr Addr kFnFrameTime = 0x1548E0;
constexpr std::uint8_t kSigFrameTime[] = {0x48, 0x83, 0xEC, 0x38, 0x0F, 0x29, 0x74, 0x24, 0x20, 0x48, 0x89, 0x5C, 0x24, 0x30, 0xE8};
constexpr Addr kRandom = 0x783CA0;
constexpr Addr kFnToObject = 0x4AD270;  // (handle) -> object
constexpr std::uint8_t kSigToObject[] = {0x85, 0xC9, 0x75, 0x03, 0x33, 0xC0, 0xC3, 0xE9};
constexpr Addr kFnStartEvent = 0x20FF40;
constexpr std::uint8_t kSigStartEvent[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83,
                                           0xEC, 0x30, 0x40, 0x32, 0xFF, 0x48, 0x8B, 0xD9};
constexpr Addr kFnGroupMakes = 0x1EF230;
constexpr std::uint8_t kSigGroupMakes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x48, 0x89,
                                           0x7C, 0x24, 0x18, 0x55, 0x41, 0x56, 0x41, 0x57, 0x48, 0x8B, 0xEC, 0x48,
                                           0x81, 0xEC, 0x80, 0x00, 0x00, 0x00, 0x4C, 0x8B, 0x51, 0x08};
constexpr Addr kFnWaves = 0x1EE780;
constexpr std::uint8_t kSigWaves[] = {0x40, 0x57, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x83, 0x39, 0x00, 0x48, 0x8B, 0xF9, 0x0F, 0x84};
constexpr Addr kFnEnemy = 0x212F80, kFnChaser = 0x1F66D0;
constexpr std::uint8_t kSigEnemy[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74,
                                      0x24, 0x18, 0x48, 0x89, 0x7C, 0x24, 0x20, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x30,
                                      0x48, 0x8B, 0xF1, 0x49, 0x8B, 0xF9, 0xB9, 0x88, 0x04, 0x00, 0x00};
constexpr std::uint8_t kSigChaser[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74,
                                       0x24, 0x18, 0x48, 0x89, 0x7C, 0x24, 0x20, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x30,
                                       0x4C, 0x8B, 0xF1, 0x49, 0x8B, 0xF9, 0xB9, 0x98, 0x04, 0x00, 0x00};

constexpr std::uint32_t kMagic = 0x2A32484B;  // "KH2*"
constexpr unsigned kReports = 40;             // in one packet
constexpr ULONGLONG kSendEveryMs = 33;
constexpr ULONGLONG kHeardMs = 3000;
constexpr ULONGLONG kLoadQuietMs = 15000;     // a game that loads is quiet for a while
constexpr ULONGLONG kClockFreshMs = 500;
constexpr std::int32_t kHpAside = 0x3FFFFFFF;

#pragma pack(push, 1)
struct Head {
    std::uint32_t magic, seq;
    std::uint32_t flight;  // the sender's flight: another number each time it starts the mission
    std::uint32_t route;
    std::uint8_t level, ex, phase, railRuns;
    float clock;           // its place on the rail
    std::uint32_t points;  // what its game gave besides the shared enemies' points
    std::uint16_t count, pad;
};
struct Packet {
    Head h;
    gs::Report r[kReports];
};
#pragma pack(pop)
static_assert(sizeof(Head) == 32 && sizeof(gs::Report) == 12, "KH2* packet");

struct Mate {
    ULONGLONG at;  // 0: not heard
    std::uint32_t with;  // its flight that is one with ours (SamePlace), 0 none
    std::uint32_t points, before;  // its points besides the shared enemies': in that flight, and in earlier ones with us
    Head h;
};
struct Seen {  // more about an enemy, by its number in the book
    std::uint8_t by;  // who shot it down: 0 nobody, 1 us, 2 another player, 3 nobody, but it fell in another player's game
    std::int32_t hp;
    ULONGLONG waits;  // since when the others' damage waits for its shield, or its fall in their game for ours; 0 no
};

using PFN_Start = std::uint64_t(__fastcall*)(void* event);
using PFN_Group = std::uint64_t(__fastcall*)(void* group);
using PFN_Waves = std::uint64_t(__fastcall*)(void* list);
using PFN_FrameTime = void(__fastcall*)(void* task);
using PFN_Make = void*(__fastcall*)(void* row, std::uint64_t a, void* place, void* turn);
using PFN_ToObject = void*(__fastcall*)(std::uint32_t handle);
PFN_Start g_realStart = nullptr;
PFN_Group g_realGroup = nullptr;
PFN_Make g_realEnemy = nullptr, g_realChaser = nullptr;
PFN_Waves g_realWaves = nullptr;
PFN_FrameTime g_realFrameTime = nullptr;

bool g_on = false, g_log = false;
gs::Ledger g_book;
Seen g_seen[gs::Ledger::kSize];
gs::GroupNames g_groups;
gs::ScriptCounts g_scripts;
Mate g_mates[gs::kPlayers];
std::uint32_t g_flight = 0, g_seq = 0;
gs::Phase g_phase = gs::kAway;
bool g_startOver = false;          // our start event is over (we wait for the others, or fly)
ULONGLONG g_waitSince = 0, g_sentAt = 0, g_sumAt = 0;
gs::LostTime g_lost;
bool g_party = false;              // somebody flies with us
float g_railExtra = 0.0f;          // what our place on the rail got besides the frame time, since the waves' last step
float g_clockSeen = 0.0f;          // the rail's place after our last frame
std::uint32_t g_frameAt = 0;       // the last frame time was set then, by NetLinkNowMs
std::uint32_t g_points = 0;        // what our game gave besides the shared enemies' points
unsigned g_frames = 0;             // since the log's last sum
unsigned g_goodbyes = 0;
unsigned g_made = 0, g_ours = 0, g_taken = 0, g_copied = 0, g_local = 0, g_unnamed = 0, g_faults = 0;  // in this flight

// The enemy being made: the group's or script's, and the number of its next part.
struct Making {
    bool on, script;
    unsigned a, b, c, part;
} g_making = {};

template <class T>
T Get(Addr at) {
    return *reinterpret_cast<const volatile T*>(at);
}
template <class T>
void Put(Addr at, T v) {
    *reinterpret_cast<volatile T*>(at) = v;
}

std::uint32_t MakingKey() {
    const unsigned part = g_making.part++;
    return g_making.script ? gs::ScriptKey(g_making.a, g_making.b, part) : gs::GroupKey(g_making.a, g_making.b, g_making.c, part);
}

void Fault(const char* where) {
    if (++g_faults <= 3) LogLine("gummi share: a read failed (%s)", where);
}

float Clock() { return Get<float>(GameBase() + kRail + kRailPlace); }
void MoveRail(float by) {
    Put<float>(GameBase() + kRail + kRailPlace, Clock() + by);
    g_railExtra += by;
}

gs::Phase PhaseNow() {
    const Addr base = GameBase();
    if (Get<std::uint32_t>(base + kScene) != kMissionScene) return gs::kAway;
    const std::uint32_t s = Get<std::uint32_t>(base + kModeState);
    if (s < 5) return gs::kLoading;
    if (s == 5) return g_startOver ? gs::kWaiting : gs::kLoading;
    if (s <= 9 || s == 0xC || s == 0xD) return gs::kFlying;
    return gs::kOver;
}

bool SameMission(const Head& h) {
    const Addr base = GameBase();
    return h.route == Get<std::uint32_t>(base + kRoute) && h.level == static_cast<std::uint8_t>(Get<std::uint32_t>(base + kLevel)) &&
           h.ex == (Get<std::uint8_t>(base + kEx) ? 1 : 0);
}

// Another player heard lately in our mission.
bool Along(const Mate& m, ULONGLONG now) {
    return m.at && now - m.at < (m.h.phase == gs::kLoading ? kLoadQuietMs : kHeardMs) && m.h.phase != gs::kAway && SameMission(m.h);
}

// Heard lately, and their flight is one with ours.
bool Together(const Mate& m, ULONGLONG now) { return m.with && m.with == m.h.flight && Along(m, now); }

bool AnyAlong() {
    const ULONGLONG now = GetTickCount64();
    for (const Mate& m : g_mates)
        if (Along(m, now)) return true;
    return false;
}

const char* KeyText(std::uint32_t key, char (&out)[12]) {
    wsprintfA(out, "%08X", key);
    return out;
}

// ---- Names

void Named(std::uint32_t key, void* made, const void* row, const void* place) {
    ++g_made;
    gs::Enemy* x = g_book.Made(key, reinterpret_cast<Addr>(made));
    if (!x) {
        g_book.Gone(reinterpret_cast<Addr>(made));
        ++g_unnamed;
        return;
    }
    g_seen[x - g_book.e] = {};
    if (!g_log) return;
    char k[12];
    const float* p = static_cast<const float*>(place);
    LogLine("gummi share: made %s kind %X hp %d clock %.1f at %.1f %.1f %.1f", KeyText(key, k), Get<std::uint32_t>(reinterpret_cast<Addr>(row)),
        Get<std::int32_t>(reinterpret_cast<Addr>(made) + kHp), Clock(), p[0], p[1], p[2]);
}

void* Make(PFN_Make real, void* row, std::uint64_t a, void* place, void* turn) {
    if (!g_on || g_phase == gs::kAway) return real(row, a, place, turn);
    if (real == g_realChaser && !g_making.on) {  // from an enemy's gun
        void* own = real(row, a, place, turn);
        g_book.Gone(reinterpret_cast<Addr>(own));  // a used address
        ++g_local;
        return own;
    }
    bool outer = false;
    std::uint32_t key = gs::kNoKey;
    __try {
        if (!g_making.on) {  // no group makes it: a script's
            outer = true;
            const unsigned kind = Get<std::uint32_t>(reinterpret_cast<Addr>(row));
            g_making = {true, true, kind, g_scripts.Next(kind), 0, 0};
        }
        key = MakingKey();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Fault("an enemy's kind");
    }
    void* made = real(row, a, place, turn);
    if (outer) g_making.on = false;
    __try {
        if (made) Named(key, made, row, place);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Fault("a new enemy");
    }
    return made;
}
void* __fastcall HookEnemy(void* row, std::uint64_t a, void* place, void* turn) { return Make(g_realEnemy, row, a, place, turn); }
void* __fastcall HookChaser(void* row, std::uint64_t a, void* place, void* turn) { return Make(g_realChaser, row, a, place, turn); }

std::uint64_t __fastcall HookGroup(void* group) {
    if (!g_on || g_phase == gs::kAway) return g_realGroup(group);
    const Addr base = GameBase();
    std::uint32_t random = 0;
    bool seeded = false;
    __try {
        const Addr row = Get<Addr>(reinterpret_cast<Addr>(group) + kGroupRow), rows = Get<Addr>(base + kSpawner + kRows);
        const unsigned spawn = Get<std::uint16_t>(reinterpret_cast<Addr>(group) + kGroupMade);
        const unsigned n = row >= rows ? static_cast<unsigned>((row - rows) / kRowSize) : 0xFFFF;
        const unsigned number = g_groups.Number(reinterpret_cast<Addr>(group), n, spawn);
        g_making = {true, false, n, number, spawn, 0};
        const std::uint32_t key = gs::GroupKey(n, number, spawn, 0);
        if (key != gs::kNoKey && AnyAlong()) {
            random = Get<std::uint32_t>(base + kRandom);
            Put<std::uint32_t>(base + kRandom, gs::SpawnSeed(key, Get<std::uint32_t>(base + kRoute), Get<std::uint32_t>(base + kLevel)));
            seeded = true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_making.on = false;
        Fault("a group");
    }
    const std::uint64_t more = g_realGroup(group);
    g_making.on = false;
    if (seeded) Put<std::uint32_t>(base + kRandom, random);
    return more;
}

// The waves' timers get what our place on the rail got.
std::uint64_t __fastcall HookWaves(void* list) {
    if (!g_party) return g_realWaves(list);
    const GummiSteps steps(g_railExtra);
    g_railExtra = 0.0f;
    std::uint64_t result = 1;
    for (unsigned i = 0; i < steps.count; ++i) result = g_realWaves(list);
    return result;
}

// ---- Damage

void OursHit(Addr enemy, std::int32_t before) {
    const std::int32_t after = Get<std::int32_t>(enemy + kHp), took = gs::Taken(before, after);
    if (!took) return;
    gs::Enemy* x = g_book.Ours(enemy, took, GetTickCount64());
    if (!x) return;
    ++g_ours;
    if (after < 0) g_seen[x - g_book.e].by = 1;
    if (!g_log) return;
    char k[12];
    LogLine("gummi share: ours %s -%d total %d hp %d clock %.1f", KeyText(x->key, k), took, x->total[g_book.me], after > 0 ? after : 0, Clock());
}

// What the others did to our enemies since the last frame.
void TakeTheirs(ULONGLONG now) {
    const Addr base = GameBase();
    const auto toObject = reinterpret_cast<PFN_ToObject>(base + kFnToObject);
    static Addr alive[1024];
    unsigned n = 0;
    for (Addr e = Get<Addr>(base + kEnemies); e && n < 1024; e = reinterpret_cast<Addr>(toObject(Get<std::uint32_t>(e + kNext)))) alive[n++] = e;
    for (unsigned i = 0; i < g_book.count; ++i) {
        gs::Enemy& x = g_book.e[i];
        if (!x.obj) continue;
        bool there = false;
        for (unsigned k = 0; k < n && !there; ++k) there = alive[k] == x.obj;
        char key[12];
        if (!there) {
            if (g_log)
                LogLine("gummi share: gone %s hp %d clock %.1f (%s)", KeyText(x.key, key), g_seen[i].hp, Clock(),
                    g_seen[i].by == 1 ? "shot down by us" : g_seen[i].by == 2 ? "shot down by them" : g_seen[i].by == 3 ? "fell as in theirs" : "left");
            x.obj = 0;
            continue;
        }
        const std::int32_t hp = Get<std::int32_t>(x.obj + kHp);
        g_seen[i].hp = hp;
        const std::uint32_t flags = Get<std::uint32_t>(x.obj + kFlags);
        const std::int32_t owed = g_book.Owed(x);
        const bool fell = g_book.FellElsewhere(x);
        if (hp <= 0 || !(owed || fell) || (Get<std::uint8_t>(x.obj + kGone) & 1)) continue;
        ULONGLONG& waits = g_seen[i].waits;
        const std::uint64_t waited = waits ? now - waits : 0;
        if (gs::FallsNow(fell, flags, hp, waited)) {
            Put<std::int32_t>(x.obj + kHp, -1);
            g_seen[i].by = 3;
            LogLine("gummi share: falls %s hp %d clock %.1f: it fell in another player's game", KeyText(x.key, key), hp, Clock());
            continue;
        }
        if (!gs::TakeNow(flags, hp, owed, waited)) {
            if (!waits && !(flags & gs::kDying)) {
                waits = now;
                if (g_log)
                    LogLine("gummi share: %s %s owed %d hp %d flags %X clock %.1f", fell ? "fell there" : "shield", KeyText(x.key, key), owed, hp,
                        flags, Clock());
            }
            continue;
        }
        if (!fell) waits = 0;
        else if (!waits) waits = now;
        const std::int32_t after = gs::HpAfter(hp, owed);
        g_book.Took(x);
        ++g_taken;
        Put<float>(x.obj + kFlashTime, 8.0f);  // as the game marks a hit
        Put<std::uint32_t>(x.obj + kFlashColor, 0x80FFFFFFu);
        Put<std::uint32_t>(x.obj + kFlags, flags | kFlash);
        Put<std::int32_t>(x.obj + kHp, after);
        if (after < 0) g_seen[i].by = 2;
        if (g_log)
            LogLine("gummi share: theirs %s -%d hp %d -> %d clock %.1f", KeyText(x.key, key), owed, hp, after > 0 ? after : 0, Clock());
    }
}

// ---- The start and the clock

std::uint64_t __fastcall HookStart(void* event) {
    if (!g_on) return g_realStart(event);
    if (!g_startOver) {
        const std::uint64_t busy = g_realStart(event);
        if (busy & 0xFF) return busy;
        g_startOver = true;
        g_waitSince = GetTickCount64();
        if (AnyAlong()) LogLine("gummi share: ready to fly, waiting for the others");
    }
    const ULONGLONG now = GetTickCount64();
    const unsigned waited = static_cast<unsigned>(now - g_waitSince);
    gs::Mate m[gs::kPlayers] = {};
    bool here = false;
    __try {
        for (unsigned i = 0; i < gs::kPlayers; ++i) {
            const Mate& x = g_mates[i];
            m[i] = {i != NetLinkPlayerId() && Along(x, now), x.h.phase, x.h.phase == gs::kFlying && Together(x, now)};
            here = here || m[i].expected;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Fault("the mission");
    }
    if (!gs::MayStart(m, gs::kPlayers, waited)) return 1;
    if (!here) LogLine("gummi share: the start is over here at once");
    else if (waited >= gs::kStartWaitMs) LogLine("gummi share: flying without the others (waited %u ms)", waited);
    else LogLine("gummi share: everybody is ready, flying (waited %u ms)", waited);
    return 0;
}

// The frame time is set for this frame: while somebody flies with us, a slow PC counts all of it.
void __fastcall HookFrameTime(void* task) {
    g_realFrameTime(task);
    const std::uint32_t at = NetLinkNowMs(), took = at - g_frameAt;
    g_frameAt = at;
    if (!g_party) {
        g_lost = {};
        return;
    }
    const Addr base = GameBase();
    const float counted = Get<float>(base + kFrameCounted), lost = g_lost.Frame(static_cast<float>(took) * 0.06f, counted);
    const float time = Get<float>(base + kFrameTime);
    if (!(lost > 0.0f) || !(time > 0.0f)) return;
    const float all = time * (counted + lost) / counted;
    Put<float>(base + kFrameCounted, counted + lost);
    Put<float>(base + kFrameTime, all);
    Put<float>(base + kFramePart, 1.0f / all);
}

// The rail stands while the game is paused, at a boss and in some scenes.
bool RailRuns() {
    const bool runs = Get<std::uint32_t>(GameBase() + kRail + kRailState) == kRailRuns && Clock() > g_clockSeen;
    if (!runs) g_railExtra = 0.0f;
    return runs;
}

// The first player flying this mission sets the clock. Returns how far behind it we are (0: it is us, or nobody is near).
float FollowClock(ULONGLONG now, bool runs, float* theirs) {
    *theirs = Clock();
    const unsigned me = NetLinkPlayerId();
    for (unsigned i = 0; i < gs::kPlayers && i < me; ++i) {
        const Mate& m = g_mates[i];
        if (m.h.phase != gs::kFlying || !Together(m, now)) continue;
        if (now - m.at > kClockFreshMs) return 0.0f;
        float clock = m.h.clock;
        if (m.h.railRuns) {  // where it is now
            LinkDiag d {};
            NetLinkDiag(d);
            const float way = d.rttMs > 0 && d.rttMs < 1000 ? static_cast<float>(d.rttMs) * 0.5f : 0.0f;
            clock += (static_cast<float>(now - m.at) + way) * 0.06f;
        }
        *theirs = clock;
        const float behind = clock - Clock();
        if (m.h.railRuns && runs) {
            const float step = gs::ClockStep(behind, Get<float>(GameBase() + kFrameTime));
            if (step != 0.0f) MoveRail(step);
        }
        return behind;
    }
    return 0.0f;
}

void Send(gs::Phase phase, ULONGLONG now) {
    const Addr base = GameBase();
    Packet p {};
    p.h.magic = kMagic;
    p.h.seq = ++g_seq;
    p.h.flight = g_flight;
    p.h.route = Get<std::uint32_t>(base + kRoute);
    p.h.level = static_cast<std::uint8_t>(Get<std::uint32_t>(base + kLevel));
    p.h.ex = Get<std::uint8_t>(base + kEx) ? 1 : 0;
    p.h.phase = phase;
    p.h.clock = Clock();
    p.h.railRuns = Get<std::uint32_t>(base + kRail + kRailState) == kRailRuns ? 1 : 0;
    p.h.points = g_points;
    p.h.count = phase == gs::kFlying ? static_cast<std::uint16_t>(g_book.Reports(p.r, kReports, now)) : 0;
    NetLinkSendRaw(&p, static_cast<int>(sizeof(Head) + p.h.count * sizeof(gs::Report)));
    g_sentAt = now;
}

void FlightOver() {
    LogLine("gummi share: flight %u is over (made %u, hits by us %u, taken for the others %u, copied shots without damage %u, "
        "missiles of the enemies' guns %u)", g_flight, g_made, g_ours, g_taken, g_copied, g_local);
    if (g_unnamed) LogLine("gummi share:   %u enemies had no name (they were not shared)", g_unnamed);
}

void Frame() {
    const ULONGLONG now = GetTickCount64();
    const gs::Phase was = g_phase, phase = g_phase = PhaseNow();
    if (was == gs::kFlying && phase != gs::kFlying) FlightOver();
    g_party = false;
    if (phase == gs::kFlying)
        for (const Mate& m : g_mates) g_party = g_party || Together(m, now);
    if (phase == gs::kAway) {
        if (was != gs::kAway) g_goodbyes = 3;
        if (g_goodbyes) {
            --g_goodbyes;
            Send(phase, now);
        }
        return;
    }
    if (phase == gs::kFlying) {
        float theirs = 0.0f;
        const float behind = FollowClock(now, RailRuns(), &theirs);
        g_clockSeen = Clock();
        TakeTheirs(now);
        ++g_frames;
        if (g_log && now - g_sumAt >= 1000) {
            const unsigned fps = static_cast<unsigned>(g_frames * 1000 / (now - g_sumAt));
            g_sumAt = now;
            g_frames = 0;
            unsigned shown = 0, waiting = 0;
            for (unsigned i = 0; i < g_book.count; ++i) {
                if (!g_book.e[i].obj) continue;
                ++shown;
                waiting += g_seen[i].waits != 0;
            }
            LogLine("gummi share: sum clock %.1f host %.1f behind %.1f made %u known %u shown %u ours %u theirs %u copied %u shields %u points %u fps %u", Clock(),
                theirs, behind, g_made, g_book.count, shown, g_ours, g_taken, g_copied, waiting, g_points, fps);
        }
    }
    if (now - g_sentAt >= kSendEveryMs || phase != was) Send(phase, now);
}

}  // namespace

bool GummiShareOn() { return g_on; }

void GummiShareInit() {
    if (SettingInt("KH2COOP_GUMMI_SHARE", 1) == 0) {
        LogLine("gummi share: OFF: the setting");
        return;
    }
    g_log = SettingInt("KH2COOP_GUMMI_SHARE_LOG", 0) != 0;
    g_flight = static_cast<std::uint32_t>(GetTickCount64() & 0x3FFFFFFF);  // past the numbers of this game's last run
    const bool hooked =
        ExeCodeIs(kFnToObject, kSigToObject, sizeof(kSigToObject)) &&
        InstallHookAlways(kFnStartEvent, kSigStartEvent, sizeof(kSigStartEvent), reinterpret_cast<void*>(HookStart),
            reinterpret_cast<void**>(&g_realStart), "Gummi start event") &&
        InstallHookAlways(kFnGroupMakes, kSigGroupMakes, sizeof(kSigGroupMakes), reinterpret_cast<void*>(HookGroup),
            reinterpret_cast<void**>(&g_realGroup), "Gummi enemy group") &&
        InstallHookAlways(kFnWaves, kSigWaves, sizeof(kSigWaves), reinterpret_cast<void*>(HookWaves),
            reinterpret_cast<void**>(&g_realWaves), "Gummi enemy waves") &&
        InstallHookAlways(kFnFrameTime, kSigFrameTime, sizeof(kSigFrameTime), reinterpret_cast<void*>(HookFrameTime),
            reinterpret_cast<void**>(&g_realFrameTime), "Gummi frame time") &&
        InstallHookAlways(kFnEnemy, kSigEnemy, sizeof(kSigEnemy), reinterpret_cast<void*>(HookEnemy),
            reinterpret_cast<void**>(&g_realEnemy), "Gummi enemy made") &&
        InstallHookAlways(kFnChaser, kSigChaser, sizeof(kSigChaser), reinterpret_cast<void*>(HookChaser),
            reinterpret_cast<void**>(&g_realChaser), "Gummi chaser made");
    g_on = hooked;  // the hooks pass everything through until then
    LogLine("gummi share: %s", hooked ? "on" : "OFF: the Gummi mission code differs");
}

void GummiShareFlightStart() {
    if (!g_on) return;
    if (Get<std::uint32_t>(GameBase() + kModeState) > 5) return;  // the ship comes back in the same flight
    ++g_flight;
    g_book.Reset(NetLinkPlayerId());
    g_groups = {};
    g_scripts = {};
    g_making = {};
    g_lost = {};
    g_party = false;
    g_railExtra = 0.0f;
    g_clockSeen = 0.0f;
    g_startOver = false;
    g_made = g_ours = g_taken = g_copied = g_local = g_unnamed = 0;
    g_points = 0;
    for (Mate& m : g_mates) m.with = m.points = m.before = 0;
    __try {
        const Addr base = GameBase();
        LogLine("gummi share: flight %u starts (route %u, mission %u%s)", g_flight, Get<std::uint32_t>(base + kRoute),
            Get<std::uint32_t>(base + kLevel), Get<std::uint8_t>(base + kEx) ? " EX" : "");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Fault("the mission's number");
    }
}

void GummiShareFrame() {
    if (!g_on) return;
    __try {
        Frame();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        Fault("the frame");
    }
}

void GummiShareOnPacket(const char* buf, int n) {
    if (!g_on || n < static_cast<int>(sizeof(Head)) || n > static_cast<int>(sizeof(Packet))) return;
    const unsigned id = NetLinkReceivePlayerId();
    if (id >= gs::kPlayers || id == NetLinkPlayerId()) return;
    Packet p;
    std::memcpy(&p, buf, static_cast<std::size_t>(n));
    const Head& h = p.h;
    if (h.magic != kMagic || h.count > kReports || n != static_cast<int>(sizeof(Head) + h.count * sizeof(gs::Report))) return;
    if (h.phase > gs::kOver || !(h.clock >= 0.0f && h.clock < 1.0e6f)) return;
    Mate& m = g_mates[id];
    const ULONGLONG now = GetTickCount64();
    const bool stream = m.at && now - m.at < kHeardMs;
    if (stream && static_cast<std::int32_t>(h.flight - m.h.flight) < 0) return;  // from their last flight, late
    if (!m.at || h.flight != m.h.flight) g_book.Forget(id);
    if (!stream || h.flight != m.h.flight || static_cast<std::int32_t>(h.seq - m.h.seq) > 0) {
        m.h = h;
        m.at = now;
    }
    __try {
        const auto flies = [](std::uint8_t phase) { return phase == gs::kFlying || phase == gs::kWaiting; };
        if (!flies(h.phase) || !flies(g_phase) || !SameMission(h)) return;
        if (m.with != h.flight) {
            if (!gs::SamePlace(Clock(), h.clock)) return;
            m.with = h.flight;
            m.before += m.points;
            m.points = 0;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    if (h.points > m.points && h.points <= gs::kMostRest) m.points = h.points;
    for (unsigned i = 0; i < h.count; ++i) g_book.Heard(id, p.r[i].key, p.r[i].total, p.r[i].points);
}

void GummiSharePaid(std::uintptr_t enemy, std::uint32_t points) {
    if (!g_on || g_phase != gs::kFlying) return;
    const gs::Enemy* x = g_book.Paid(enemy, points, GetTickCount64());
    char key[12];
    if (x && g_log) LogLine("gummi share: points %s %u clock %.1f", KeyText(x->key, key), points, Clock());
}

std::uint32_t GummiShareScore(std::uint32_t own) {
    if (g_phase == gs::kAway || g_phase == gs::kLoading) return own;  // the book may still be the last flight's
    const gs::Ledger::Points s = g_book.Score();
    const std::uint32_t rest = own > s.ours ? own - static_cast<std::uint32_t>(s.ours) : 0;
    g_points = rest - rest % 10;  // the last digit is our own
    std::uint64_t all = rest + s.party;
    for (const Mate& m : g_mates) all += static_cast<std::uint64_t>(m.points) + m.before;
    return all > 0xFFFFFFFFu ? 0xFFFFFFFFu : static_cast<std::uint32_t>(all);
}

GummiSteps::GummiSteps(float extra) {
    if (!g_party) return;
    const Addr base = GameBase();
    const float frame = Get<float>(base + kFrameTime);
    const gs::ShortSteps steps = gs::InShortSteps(frame, extra);
    if (steps.each == frame) return;
    saved_[0] = frame;
    saved_[1] = Get<float>(base + kFrameCounted);
    saved_[2] = Get<float>(base + kFramePart);
    cut_ = true;
    count = steps.count;
    Put<float>(base + kFrameTime, steps.each);
    Put<float>(base + kFrameCounted, saved_[1] * steps.each / frame);
    Put<float>(base + kFramePart, 1.0f / steps.each);
}

GummiSteps::~GummiSteps() {
    if (!cut_) return;
    const Addr base = GameBase();
    Put<float>(base + kFrameTime, saved_[0]);
    Put<float>(base + kFrameCounted, saved_[1]);
    Put<float>(base + kFramePart, saved_[2]);
}

std::uint64_t GummiShareHit(void* enemy, void* attack, unsigned whose, GummiHitFn real) {
    if (!enemy) return real(enemy, attack);
    const Addr at = reinterpret_cast<Addr>(enemy);
    if (g_phase != gs::kFlying) return real(enemy, attack);
    const std::int32_t before = Get<std::int32_t>(at + kHp);
    if (!whose) {
        const std::uint64_t r = real(enemy, attack);
        OursHit(at, before);
        return r;
    }
    if (before <= 0) return real(enemy, attack);  // it can't be hurt, or is down already: that changes nothing
    if (whose > gs::kPlayers || !Together(g_mates[whose - 1], GetTickCount64()) || !g_book.ByObj(at))
        return real(enemy, attack);  // not shared with them
    ++g_copied;
    Put<std::int32_t>(at + kHp, kHpAside);        // the flash and the sparks, without the damage
    const std::uint64_t r = real(enemy, attack);
    Put<std::int32_t>(at + kHp, before);
    return r;
}

}  // namespace kh2coop
