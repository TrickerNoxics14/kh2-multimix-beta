// Sync checker (testing only, KH2COOP_SYNC_PROBE=1): see sync_probe.hpp. Reads only; never writes to the game.
// Line format (one per 200 ms of the wall clock):
//   syncprobe: v=1 me=<our player id> n=<party size> host=<0/1> wall=<ms since 1601, the PC's clock> t=<our link clock>
//   room=<world>,<room>,<door> ready=<field ready> menu=<menu id, FF none> kind=<scene kind: exe+0x9006B4> ss=<scene state u32: exe+0xB65210, 3 = a story cutscene (what ~20 modules and DesyncGateOpen read)> ev=<event on> bt=<battle> fps=<frames last second>
//   save=<a save is loaded> story=<digest> chest=<digest> key=<digest> stock=<digest> hp=<our HP> form=<Drive Form>
//   sum=<summon phase> lim=<a Limit object runs> rc=<reaction command offered> sti=<summon stand-in actors in this room>
//   sa=<our own summon slot (exe+0x2A24EE8) holds an actor: 0/1; sum=2 with sa=0 for good = the start task never built one>
//   obj=<our body object id>
//   pos=<x,y,z> yaw=<rad> mot=<motion> mt=<motion frame> bank=<motion from another file> air=<off the ground>
//   al=<n> [a1=<obj hex>,<x>,<y>,<z>,<motion>] [a2=...]  (party list slots 1-2: Donald, Goofy or the guest) dsy=<desync lines so far>
//   [tl=<clip timeline>]  (only while that actor's SetMotion cross-fade runs, when mt= is a counter, not a clip frame)
//   then per other player: " ; p=<id> st=<that player's clock time the copy shows> copy=<a copy here> hid=<hidden>
//   obj= pos= yaw= mot= bank= wform=<form the copy was sent, -1 unknown> wmot=<motion it was sent>"
// Comparing the lines of two games: rooms and digests by the wall clock, a copy with its player's own line by st.
#include "sync_probe.hpp"

#include <windows.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>

#include "avatar_link.hpp"
#include "common.hpp"
#include "desync_log.hpp"
#include "party_players.hpp"
#include "puppet.hpp"
#include "shown_place.hpp"
#include "summon_sync.hpp"
#include "limit_run.hpp"
#include "sync_probe_rules.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {
using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using uptr = std::uintptr_t;

constexpr uptr kNow = static_cast<uptr>(::kh2coop::offsets::kNow);    // world, room, door bytes
constexpr uptr kInField = static_cast<uptr>(::kh2coop::offsets::kInField);   // u8: 0 while a room loads
constexpr uptr kOpenMenu = 0x7435D0;     // u8: the open menu, 0xFF = none
constexpr uptr kSceneState = static_cast<uptr>(::kh2coop::offsets::kSceneState);   // u32: 3 = a story cutscene (the gate's term)
constexpr uptr kSceneKind = 0x9006B4;    // u32: 1 field, 4 title, 5 cutscene only (skip_sync.cpp)
constexpr uptr kEventObject = static_cast<uptr>(::kh2coop::offsets::kEventObject);     // u32: an event runs (dialogue_sync.cpp)
constexpr uptr kAntiInBattle = static_cast<uptr>(::kh2coop::offsets::kAntiInBattle);      // u32: 1 while enemies are around (save_heal.cpp)
constexpr uptr kListHead = static_cast<uptr>(::kh2coop::offsets::kListHead);      // u64: our player's actor
constexpr uptr kHudParty = static_cast<uptr>(::kh2coop::offsets::kHudParty);    // u64[3]: our actor, then the two friend gauges' actors (party_hud.cpp kHudPartyList)
constexpr uptr kSoraStats = 0x2A23598;   // i32 HP, i32 max HP
constexpr uptr kForm = static_cast<uptr>(::kh2coop::offsets::kForm);         // u8: our Drive Form
constexpr uptr kSummonState = static_cast<uptr>(::kh2coop::offsets::kSummonState); // u32: 0 none, 1 appear scene, 2 out, 3 leaving (downed.cpp)
constexpr uptr kSummonSlot0 = 0x2A24EE8; // u64: the summon actor (downed.cpp SummonSlot0)
constexpr uptr kCurrentLimit = static_cast<uptr>(::kh2coop::offsets::kCurrentLimit); // u64: the running Limit object (VERIFIED B)
constexpr uptr kLimitObjFlags = 0x54;    // u32 in that object: bit 2 = the Limit's end (limit_sync.cpp)
constexpr uptr kCommandMenu = static_cast<uptr>(::kh2coop::offsets::kExe_2A10620), kOffered = 0xB42;  // u16: the reaction command offered (save_heal.cpp)
constexpr uptr kSave = 0x9A98B0;         // the save, "KH2J" while one is loaded
constexpr u32 kSaveMagic = 0x4A32484B;
constexpr uptr kStoryFlags = 0x1C90;     // 0x260 bytes (story_sync.cpp)
constexpr unsigned kStoryBytes = 0x260;
constexpr uptr kChestBits = 0x23AC;      // 0x34 bytes (chest_sync.cpp)
constexpr unsigned kChestBytes = 0x34;
constexpr uptr kKeyItems = 0x36C0;       // 0x20 bytes (stock_sync.cpp)
constexpr unsigned kKeyBytes = 0x20;
constexpr uptr kStockCounts = 0x3580;    // 0x140 bytes (stock_sync.cpp)
constexpr unsigned kStockBytes = 0x140;
constexpr u32 kOwnStoryFlags[] = {0x848};  // per player (story_sync.cpp kOwnFlags)
// Actor fields (avatar_link.cpp / world_sync.cpp)
constexpr uptr kMatrix = 0x40, kTransform = 0x640, kPos = 0x30, kYaw = 0x4C, kInAir = 0x104;
constexpr uptr kAnimId = 0x180, kAnimTime = 0x19C, kAnimBlend = 0x1A0, kAnimParked = 0x1A4, kAnimBank = 0x2B8, kObjDef = 0x918;

constexpr int kSpacingMs = 200;
int g_spacingMs = -1; // -1 = settings not read yet, 0 = off
std::uint64_t g_lastStep = 0;
u32 g_frames = 0, g_fps = 0;  // frames of SyncProbeFrame in the current second / in the last full second (0 until one has passed)
std::uint64_t g_fpsRollMs = 0;
char g_line[4096];
u32 g_lines = 0, g_faults = 0;

template <typename T>
T At(uptr address) {
    return *reinterpret_cast<const volatile T*>(address);
}

std::uint64_t WallMs() {
    FILETIME ft;
    GetSystemTimePreciseAsFileTime(&ft);
    return ((static_cast<std::uint64_t>(ft.dwHighDateTime) << 32) | ft.dwLowDateTime) / 10000;
}

u32 ObjectId(uptr actor) {
    const uptr row = At<uptr>(actor + kObjDef);
    const uptr exe = GameBase();
    return sync_probe::ObjectRowReadable(row, exe, CharacterSkinEntry(row)) ? At<u32>(row) : 0;
}

// Appends text when it fits; w grows only then.
void Put(int& w, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    const int space = static_cast<int>(sizeof(g_line)) - w;
    const int extra = std::vsnprintf(g_line + w, space, fmt, args);
    va_end(args);
    if (extra > 0 && extra < space) w += extra;
}

void PutActor(int& w, uptr actor) {
    const uptr t = actor + kTransform;
    char mt[32];  // one decimal
    sync_probe::ClockText(mt, sizeof mt, At<float>(actor + kAnimTime));
    const float* pos = ShownPlace(reinterpret_cast<const float*>(t + kPos), reinterpret_cast<const float*>(actor + kMatrix));
    Put(w, " obj=%X pos=%.0f,%.0f,%.0f yaw=%.2f mot=%d mt=%s bank=%d air=%u", ObjectId(actor), pos[0], pos[1], pos[2],
        At<float>(t + kYaw), At<std::int32_t>(actor + kAnimId),
        mt, At<uptr>(actor + kAnimBank) ? 1 : 0, At<u32>(t + kInAir));
    // The clip timeline while this actor's own SetMotion cross-fade runs (mt= is then a counter); read from the SAME actor
    float tl = 0.0f;
    if (sync_probe::TimelineDiffers(At<float>(actor + kAnimTime), At<float>(actor + kAnimBlend), At<float>(actor + kAnimParked), tl))
        Put(w, " tl=%.1f", tl);
}

// al=<n> a<i>=<obj hex>,<x>,<y>,<z>,<motion> for the party list's slots 1-2 (Donald, Goofy or the guest), then dsy=<desync lines so far>.
// A slot that faults reads as empty; fields are additive (v=1 stays).
void PutAllies(int& w, uptr exe) {
    uptr ally[2] = {0, 0};
    int n = 0;
    for (int i = 0; i < 2; ++i) {
        __try {
            const uptr actor = At<uptr>(exe + kHudParty + 8 * (i + 1));
            if (actor && actor != At<uptr>(exe + kListHead)) {
                (void)At<std::int32_t>(actor + kAnimId);  // readable?
                ally[i] = actor;
                ++n;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            ally[i] = 0;
        }
    }
    Put(w, " al=%d", n);
    for (int i = 0; i < 2; ++i) {
        if (!ally[i]) continue;
        __try {
            // the drawn place, as PutActor prints it: a copy in this slot must read the same as its p= entry
            const float* pos = ShownPlace(reinterpret_cast<const float*>(ally[i] + kTransform + kPos),
                reinterpret_cast<const float*>(ally[i] + kMatrix));
            Put(w, " a%d=%X,%.0f,%.0f,%.0f,%d", i + 1, ObjectId(ally[i]), pos[0], pos[1], pos[2],
                At<std::int32_t>(ally[i] + kAnimId));
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    Put(w, " dsy=%u", DesyncTotal());
}

// lim=: a Limit runs NOW. The game's Limit pointer outlives the Limit's end flag (run3: 135 s after a 13 s Limit), so
// the pointer alone says "running" long after (kh2coop::limit_run). A fault reads as no Limit.
int LimitRunsNow(uptr exe) {
    __try {
        const uptr object = At<uptr>(exe + kCurrentLimit);
        return limit_run::LimitRunsNow(object, object ? At<u32>(object + kLimitObjFlags) : 0) ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// Builds the line; a fault (a room tearing down under us) drops the sample.
bool BuildLine(std::uint64_t wall) {
    __try {
        const uptr exe = GameBase();
        const unsigned me = NetLinkPlayerId(), n = NetLinkPlayerCount();
        int w = 0;
        Put(w, "v=1 me=%u n=%u host=%d wall=%llu t=%u room=%02X,%02X,%02X ready=%u menu=%02X kind=%u ss=%u ev=%u bt=%u fps=%u", me, n,
            NetLinkIsHost() ? 1 : 0, static_cast<unsigned long long>(wall), NetLinkNowMs(), At<u8>(exe + kNow),
            At<u8>(exe + kNow + 1), At<u8>(exe + kNow + 2), At<u8>(exe + kInField), At<u8>(exe + kOpenMenu),
            At<u32>(exe + kSceneKind), At<u32>(exe + kSceneState), At<u32>(exe + kEventObject) ? 1 : 0, At<u32>(exe + kAntiInBattle), g_fps);
        const uptr save = exe + kSave;
        const bool saveOn = At<u32>(save) == kSaveMagic;
        if (saveOn) {
            const auto* s = reinterpret_cast<const u8*>(save);
            Put(w, " save=1 story=%08X chest=%08X key=%08X stock=%08X",
                sync_probe::StoryHash(s + kStoryFlags, kStoryBytes, kOwnStoryFlags, 1),
                sync_probe::Hash(s + kChestBits, kChestBytes), sync_probe::Hash(s + kKeyItems, kKeyBytes),
                sync_probe::Hash(s + kStockCounts, kStockBytes));
        } else {
            Put(w, " save=0");
        }
        uptr standIns[kStandInsAtMost];
        Put(w, " hp=%d form=%u sum=%u lim=%d rc=%X sti=%u sa=%u", At<std::int32_t>(exe + kSoraStats), At<u8>(exe + kForm),
            At<u32>(exe + kSummonState), LimitRunsNow(exe), At<u16>(exe + kCommandMenu + kOffered),
            SummonSyncStandInActors(standIns, kStandInsAtMost), At<uptr>(exe + kSummonSlot0) != 0 ? 1u : 0u);
        {  // ps=: level, Drive Form, full body id, Drive bars now/max, read by the status sender's own function
            status::StatusBlock own {};
            if (NetLinkBuildOwnStatus(own)) Put(w, " ps=%u,%u,%X,%d/%d", own.level, own.form, own.body, own.driveCur, own.driveMax);
            else Put(w, " ps=-");
        }
        const uptr sora = At<uptr>(exe + kListHead);
        if (sora) PutActor(w, sora);
        PutAllies(w, exe);
        const bool party = PartyPlayersEnabled();
        for (unsigned p = 0; p < n && p < 8; ++p) {
            if (p == me) continue;
            u32 st = NetLinkPlaybackSenderMsOf(p);
            if (!st && !party) st = NetLinkPlaybackSenderMs();
            const uptr copy = party ? PartyPlayerForPeer(p) : ProxyCloneActor();
            Put(w, " ; p=%u st=%u copy=%d", p, st, copy ? 1 : 0);
            if (!copy) continue;
            Put(w, " hid=%d", ProxyCopyHidden(copy) ? 1 : 0);
            if (const status::PeerStatus* ps = NetLinkPeerStatus(static_cast<int>(p)))
                Put(w, " ps=%u,%u,%X,%d/%d", ps->level, ps->form, ps->body, ps->driveCur, ps->driveMax);
            else Put(w, " ps=-");
            PutActor(w, copy);
            PeerPose pose{};
            if (party && PartyPlayerPoseForActor(copy, pose)) {
                Put(w, " wform=%u wmot=%u wbody=%X", pose.form, pose.motion, pose.body);
                char wmt[32];  // the owner clock the copy driver itself works from (packet + age) and the offset behind st
                sync_probe::ClockText(wmt, sizeof wmt, pose.motionTime);
                Put(w, " wmt=%s", wmt);
            } else {
                Put(w, " wform=-1");
            }
            std::int32_t off = 0;
            if (NetLinkPlaybackOffsetOf(p, off)) Put(w, " off=%d", off);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ++g_faults;
        return false;
    }
}
}  // namespace

void SyncProbeFrame() {
    if (g_spacingMs < 0) {
        g_spacingMs = SettingInt("KH2COOP_SYNC_PROBE", 0) == 1 ? kSpacingMs : 0;
        if (g_spacingMs) LogLine("sync probe: on, one line every %d ms of the wall clock (tools/sync_check.py)", g_spacingMs);
    }
    if (!g_spacingMs) return;
    const std::uint64_t wall = WallMs();
    ++g_frames;  // before the Due early return: the rate is real between lines too
    if (!g_fpsRollMs) g_fpsRollMs = wall;
    if (wall - g_fpsRollMs >= 1000) {
        g_fps = g_frames;
        g_frames = 0;
        g_fpsRollMs = wall;
    }
    if (!sync_probe::Due(wall, g_spacingMs, g_lastStep)) return;
    if (BuildLine(wall)) {
        LogLine("syncprobe: %s", g_line);
        ++g_lines;
    }
    if (g_lines % 3000 == 1 && g_faults) LogLine("sync probe: %u lines, %u samples dropped on a fault", g_lines, g_faults);
}

}  // namespace kh2coop
