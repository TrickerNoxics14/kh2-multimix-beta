// Boss move played on both machines at once: Final Xemnas's desperation attack.
//
// Only the host's game executes the boss scripts. The host spots the moment its Xemnas begins the attack and sends a
// small "KH2X" datagram carrying the name of the animation act that began. The friend's game owns a copy of that boss
// (kept in step by the world sync). For a limited time the copy is allowed to think for itself, and the same act is
// launched on it, so the attack lands on the friend's Sora as well. Control goes back to the host's data when the
// script releases our Sora, when the room changes, or when the time budget is used up.
//
//   Host side:   when the attack's cutscene begins, a packet naming the boss and the attack's first act goes out (three
//                copies, to survive loss).
//   Friend side: the newest packet is kept; once no attack is in progress, the act is started on the bound boss while it
//                runs its own logic (queried through BossMoveShareOwnBrain by the world sync).

#include "shared_move.hpp"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "downed.hpp"
#include "world_census.hpp"
#include "world_sync.hpp"
#include "offsets.hpp"
#include "riku_hold.hpp"

namespace kh2coop {
namespace {

// ---- wire format -------------------------------------------------------------------------------------------------
constexpr std::uint32_t kWireTag = 0x5832484B;  // bytes 'K','H','2','X'
constexpr std::uint16_t kWireRevision = 1;

#pragma pack(push, 1)
struct WireMsg {
    std::uint32_t tag;
    std::uint16_t revision;
    std::uint32_t buildId;
    std::uint32_t serial;
    std::uint16_t bossNet;
    std::uint16_t bossSlot;
    char actName[32];
};
#pragma pack(pop)
static_assert(sizeof(WireMsg) == 50, "datagram must stay 50 bytes");

// ---- game addresses (offsets from the module base) -----------------------------------------------------------------
constexpr std::uintptr_t kListHead = ::kh2coop::offsets::kListHead;  // holds the pointer to our Sora
constexpr std::uintptr_t kRvaHandleTable = 0x2B0D720;  // 64 buckets of 8 bytes
constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;        // 16-bit current room
constexpr std::uintptr_t kRvaStartAct = 0x3CAE60;      // void f(controller, const char* act)
constexpr std::uintptr_t kActorModelRow = 0x918;       // pointer to the model row, name text sits 8 bytes in
constexpr std::uintptr_t kActorNext = 0xA90;           // handle of the next actor in the list
constexpr std::uintptr_t kActorActRow = 0x390 + 0x118;  // the running act's table row
constexpr std::uintptr_t kActorActCtl = 0x390;         // embedded act controller

using StartActFn = void(__fastcall*)(std::uintptr_t, const char*);

// ---- tuning ---------------------------------------------------------------------------------------------------------
constexpr std::uint64_t kLastSteps = 120;
constexpr std::uint64_t kOwnBrainBudget = 10800;  // ticks (three minutes at 60 per second)

// A boss/cutscene pair this feature reacts to.
struct BossMove {
    const char* sceneName;
    const char* modelName;
    const char* actName;  // the act the move begins with
};
const BossMove kBossMoves[] = {
    {"re_b_ex170-60", "B_EX170_LAST", "atk_crowd_laser"},
};

// ---- state -----------------------------------------------------------------------------------------------------------
struct Common {
    bool enabled = false;
    bool isHost = false;
    std::uint64_t tick = 0;
};
struct HostState {
    std::uint32_t nextSerial = 0;
};
struct FriendState {
    std::uint32_t newestSerial = 0;
    WireMsg held = {};
    bool havePacket = false;
    std::uintptr_t boss = 0;
    std::uint64_t since = 0;
    std::uint32_t roomAtStart = 0;
    std::uintptr_t releasedBy = 0;  // the act (its table row) that let go of our Sora
    std::uint64_t releasedAt = 0;
    char act[32] = "";
};

Common g_c;
HostState g_h;
FriendState g_f;

// ---- memory helpers ------------------------------------------------------------------------------------------------
template <typename T>
T Peek(std::uintptr_t where) {
    return *reinterpret_cast<volatile const T*>(where);
}

// Turns a game handle into an address; 0 if the handle is not live.
std::uintptr_t HandleToAddr(std::uint32_t handle) {
    if ((handle & 0x80000000u) == 0) return 0;
    const std::uintptr_t bucket = (handle >> 25) & 0x3F;
    const std::uintptr_t start = Peek<std::uintptr_t>(GameBase() + kRvaHandleTable + bucket * 8);
    if (start == 0 || start == ~static_cast<std::uintptr_t>(0)) return 0;
    return start | (handle & 0x1FFFFFFu);
}

// A script argument is a handle to a record whose +4 field is the actor's handle.
std::uintptr_t ScriptArgToActor(std::uint64_t argument) {
    __try {
        const std::uintptr_t record = HandleToAddr(static_cast<std::uint32_t>(argument));
        if (record == 0) return 0;
        return HandleToAddr(Peek<std::uint32_t>(record + 4));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// True when the actor's model name is `wanted`, optionally followed by the "_LV99" suffix.
bool ActorHasModel(std::uintptr_t actor, const char* wanted) {
    __try {
        if (!actor) return false;
        const std::uintptr_t row = Peek<std::uintptr_t>(actor + kActorModelRow);
        if (!IsObjectEntry(row)) return false;
        const char* text = reinterpret_cast<const char*>(row + 8);
        const size_t len = std::strlen(wanted);
        if (std::strncmp(text, wanted, len) != 0) return false;
        if (text[len] == '\0') return true;
        return std::memcmp(text + len, "_LV99", 6) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool IsTrackedBoss(std::uintptr_t actor) {
    for (const BossMove& bm : kBossMoves) {
        if (ActorHasModel(actor, bm.modelName)) return true;
    }
    return false;
}

std::uint32_t CurrentRoomKey() {
    const std::uint32_t room = Peek<std::uint16_t>(GameBase() + kNow);
    return room | 0x10000u;
}

// Invokes the game's act start on the actor's controller; false if it faults.
bool LaunchAct(std::uintptr_t actor, const char* act) {
    __try {
        const StartActFn fn = reinterpret_cast<StartActFn>(GameBase() + kRvaStartAct);
        fn(actor + kActorActCtl, act);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ---- host ------------------------------------------------------------------------------------------------------------
// The cutscene began: the boss that plays the move now is announced, with the act the whole move begins with (the catch of
// the player comes before the scene).
void AnnounceMove(const BossMove& bm) {
    std::uintptr_t boss = Peek<std::uintptr_t>(GameBase() + kListHead);
    for (int i = 0; boss && i < 512 && !(ActorHasModel(boss, bm.modelName) && RikuHoldOwnMove(boss)); ++i)
        boss = HandleToAddr(Peek<std::uint32_t>(boss + kActorNext));
    if (!boss) {
        LogLine("shared move: scene '%s' started, but no %s plays it: not sent", bm.sceneName, bm.modelName);
        return;
    }
    std::uint16_t slot = 0;
    const std::uint16_t net = HostWorldNetIdOf(boss, &slot);
    if (net == 0) {
        LogLine("shared move: scene '%s': %s isn't tracked by world sync: not sent", bm.sceneName, bm.modelName);
        return;
    }
    WireMsg msg = {kWireTag, kWireRevision, NetLinkBuild(), ++g_h.nextSerial, net, slot, {}};
    std::snprintf(msg.actName, sizeof(msg.actName), "%s", bm.actName);
    NetLinkSendRaw(&msg, sizeof(msg));
    NetLinkSendRaw(&msg, sizeof(msg));
    NetLinkSendRaw(&msg, sizeof(msg));
    LogLine("shared move: scene '%s' started: the friend's %s (host#%u) plays it too, from act '%s'", bm.sceneName,
        bm.modelName, static_cast<unsigned>(net), msg.actName);
}

// ---- friend ----------------------------------------------------------------------------------------------------------
// Begins the announced move on our copy of the boss.
void BeginOwnMove() {
    g_f.havePacket = false;
    const std::uintptr_t boss = HostWorldBoundActor(g_f.held.bossNet, g_f.held.bossSlot);
    if (boss == 0 || !IsTrackedBoss(boss)) {  // the number names any enemy; another model may lack the act
        LogLine("shared move: the host's move (host#%u, act '%s') not played: no such boss of ours bound to it",
            static_cast<unsigned>(g_f.held.bossNet), g_f.held.actName);
        return;
    }
    if (KnockDownIsDown()) {  // it would wait for us to get up, long after everyone else's
        LogLine("shared move: our Sora is down, so the move (act '%s') is left out here", g_f.held.actName);
        return;
    }
    std::memcpy(g_f.act, g_f.held.actName, sizeof(g_f.act));
    g_f.act[sizeof(g_f.act) - 1] = '\0';
    g_f.boss = boss;
    g_f.since = g_c.tick;
    g_f.roomAtStart = CurrentRoomKey();
    g_f.releasedBy = 0;
    const bool launched = LaunchAct(boss, g_f.act);
    LogLine("shared move: our %s (bound to host#%u) runs its own brain and starts act '%s'%s", "B_EX170_LAST",
        static_cast<unsigned>(g_f.held.bossNet), g_f.act,
        launched ? "" : ": the act start faulted, back to the host's brain");
    if (!launched) g_f.boss = 0;
}

void FinishOwnMove(const char* reason) {
    LogLine("shared move: our Xemnas back on the host's brain after %llu frames (%s)",
        static_cast<unsigned long long>(g_c.tick - g_f.since), reason);
    g_f.boss = 0;
    g_f.releasedBy = 0;
}

}  // namespace

void BossMoveShareInit(bool host) {
    g_c.isHost = host;
    g_c.enabled = true;  // the other entry points do nothing before this
    LogLine("shared move: on (%s)", host ? "Final Xemnas's desperation move is sent to the friend's game"
                                     : "the host's Final Xemnas desperation move plays in our game too");
    BossMoveShareSetRole(host);
}

void BossMoveShareSetRole(bool host) {
    if (!g_c.enabled) return;
    g_c.isHost = host;
    g_c.tick = 0;
    g_h = HostState{};
    g_f = FriendState{};
}

void BossMoveShareOnCall(int table, int index, const std::uint64_t* args) {
    if (!g_c.enabled || g_c.isHost || table != 1 || !CoopOn()) return;
    // Index 214 lets go of a player's Sora; when our boss's own script does that to us, the shared move is over.
    if (index != 214 || g_f.boss == 0) return;
    if (ScriptCensusScriptActor() != g_f.boss) return;
    if (ScriptArgToActor(args[0]) == Peek<std::uintptr_t>(GameBase() + kListHead) && !g_f.releasedBy) {
        g_f.releasedBy = Peek<std::uintptr_t>(g_f.boss + kActorActRow);
        g_f.releasedAt = g_c.tick;
    }
}

void BossMoveShareOnScene(const char* name) {
    if (!g_c.enabled || !g_c.isHost || !name || !CoopOn()) return;
    for (const BossMove& bm : kBossMoves) {
        if (std::strncmp(name, bm.sceneName, 20) == 0) AnnounceMove(bm);
    }
}

void BossMoveShareOnPacket(const char* buf, int n) {
    if (!g_c.enabled || g_c.isHost) return;
    if (n != static_cast<int>(sizeof(WireMsg))) return;
    WireMsg msg;
    std::memcpy(&msg, buf, sizeof(msg));
    if (msg.revision != kWireRevision || msg.buildId != NetLinkBuild()) return;
    // Duplicates (each send is repeated) and stale packets are ignored.
    if (msg.serial <= g_f.newestSerial) return;
    g_f.newestSerial = msg.serial;
    msg.actName[sizeof(msg.actName) - 1] = 0;
    g_f.held = msg;
    g_f.havePacket = true;
}

void BossMoveShareFrame() {
    if (!g_c.enabled) return;
    g_c.tick++;
    if (g_c.isHost) return;
    if (g_f.havePacket && g_f.boss == 0) BeginOwnMove();
    if (g_f.boss == 0) return;
    // Reasons to stop, checked in this order.
    // The act that lets go has a frame to run still: it switches the player's controls off, and on again after a halt.
    if (g_f.releasedBy && (Peek<std::uintptr_t>(g_f.boss + kActorActRow) != g_f.releasedBy || g_c.tick - g_f.releasedAt > kLastSteps))
        FinishOwnMove("its script let go of our Sora");
    else if (CurrentRoomKey() != g_f.roomAtStart)
        FinishOwnMove("room changed");
    else if (g_c.tick - g_f.since > kOwnBrainBudget)
        FinishOwnMove("time limit");
}

// Our boss is freed in the middle of the move (the party fell and the fight starts again in the same room): the next one
// may get its address, and a move announced for the old fight is over too.
void BossMoveShareForgetActor(std::uintptr_t actor) {
    if (!actor || actor != g_f.boss) return;
    FinishOwnMove("the game freed it");
    g_f.havePacket = false;
}

bool BossMoveShareOwnBrain(std::uintptr_t actor) {
    if (!g_c.enabled || g_c.isHost) return false;
    return actor != 0 && actor == g_f.boss;
}

}  // namespace kh2coop
