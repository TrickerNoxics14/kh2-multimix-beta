// World mirror ("one brain"): only the host's game decides what enemies do. The friend's game copies the
// visible results onto the enemies both games have in common.
//
// Overview
//  * Host: the call thunks in world_census.cpp report every script call that alters an enemy's looks or
//    behaviour (effects, visibility, collision, drops, lights, mission timers, attack strikes aimed at the
//    friend's copy of Sora, vacuums, ...). Each call becomes one fixed-size event in a ring. Every frame a
//    packet of waiting events goes out ("KH2V") and each event is repeated until it has left three times. A copy goes
//    on the reliable link ("KH22"), for when all three are lost; the friend plays them in order (replay_order_rules.hpp).
//    Values that change continuously (an effect's position / scale / rotation / colour, an enemy's rotation)
//    are sent as "state" entries ("KH2Y"): only the newest value per target, and each change goes out three times.
//  * Friend: an enemy bound to a host enemy does not run its own brain (aggro.cpp asks HostWorldSkipsBrain).
//    Incoming events are replayed on that enemy through the game's own script-call functions, and incoming
//    states are written directly into the effect or the enemy.
// Both games must run the same build; the packet headers carry the build number.
//
// Nothing here installs a hook or reads a setting. EnemyReplayInit is the single on-switch.

#include <windows.h>

#include <algorithm>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>

#include "aggro.hpp"
#include "avatar_link.hpp"
#include "common.hpp"
#include "effect_place_rules.hpp"
#include "file_heap.hpp"
#include "hit_fx_mirror.hpp"
#include "party_link.hpp"
#include "party_players.hpp"
#include "prize_guard.hpp"
#include "prize_sync_rules.hpp"
#include "puppet.hpp"
#include "summon_sync.hpp"
#include "reliable_link.hpp"
#include "replay_call_rules.hpp"
#include "replay_order_rules.hpp"
#include "world_census.hpp"
#include "world_mirror.hpp"
#include "world_sync.hpp"
#include "offsets.hpp"

namespace kh2coop {

namespace wm_detail {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using uptr = std::uintptr_t;

// ===== Wire constants ===============================================================================
constexpr u32 kEventsTag = 0x5632484B;   // ASCII "KH2V"
constexpr u16 kEventsRev = 4;
constexpr u32 kStatesTag = 0x5932484B;   // ASCII "KH2Y"
constexpr u16 kStatesRev = 1;
// Script arguments that carry an object handle have this value in their upper 32 bits.
constexpr u64 kHandleTag = static_cast<u64>(0x52444140) << 32;
constexpr int kEventsPerPacket = 24;
constexpr u32 kCopyTag = 0x3232484B;     // ASCII "KH22"
constexpr int kEventsPerCopy = 20;
constexpr u32 kRunningTag = 0x3D32484B;  // ASCII "KH2=": the effects that run at the host
constexpr int kStatesPerPacket = 44;

// ===== Game memory map (RVAs are relative to the exe base) ============================================
constexpr uptr kListHead = static_cast<uptr>(::kh2coop::offsets::kListHead);    // holds the first actor of the list (our Sora)
constexpr uptr kActorNextHandle = 0xA90;         // actor: handle of the following actor
constexpr uptr kActorObjectEntry = 0x918;        // actor: object entry (u32 id, model name from +8)
constexpr uptr kActorTeam = static_cast<uptr>(::kh2coop::actor_field::kTeam);               // actor: team number; 2 and 3 are enemies / field objects
constexpr uptr kRvaHandleBases = 0x2B0D720;      // table of 64 bases used to turn a handle into a pointer
constexpr uptr kRvaEncodeHandle = 0x4AD240;      // u32 f(object)
constexpr uptr kActorDamageSheet = 0x5C0;        // actor: damage sheet (its first int is the HP)
constexpr uptr kSheetOwnerHandle = 0x268;        // sheet: handle of the owning actor
constexpr uptr kActorRotation = 0x680;           // actor: four floats
constexpr uptr kRvaSetActorRotation = 0x3B65F0;  // void f(actor, float*)
constexpr uptr kEffectStartAt = static_cast<uptr>(::kh2coop::offsets::kEffectStartAt);     // uptr f(actor, id, float* place, a, b)
constexpr uptr kRvaEffectsMode = 0xB63628;       // u32; 1 while the field's effects are running
constexpr uptr kRvaFxFieldGetter[5] = {0, 0x2BE970, 0x2BEA80, 0x2BE1B0, 0x2BE1E0};  // float* f(effect), by state kind
constexpr uptr kFxFlagsOff = 0xC;                // effect: u32 flags
constexpr uptr kFxPartOff = 0x30;                // effect: pointer to its part
constexpr u32 kFxFlagKilled = 0x10000;
constexpr uptr kRvaFxLetGo = 0x2BE8F0;           // (effect): its loop ends, what is there fades by itself
constexpr u32 kFreedMemoryFill = 0xEFACCAFE;
constexpr uptr kAlloc = static_cast<uptr>(::kh2coop::offsets::kAlloc);
constexpr uptr kRvaRelease = 0x152570;
constexpr uptr kRvaVacuumUnlink = 0x3F8FB0;
constexpr uptr kRvaVacuumListHead = 0x2AE7DC0;
constexpr uptr kRvaVacuumListTail = 0x2AE7DC8;
constexpr uptr kVacuumSize = 0x34;               // size of one vacuum record
constexpr uptr kVacuumMaskOff = 0x10;            // vacuum: u32 bit mask
constexpr uptr kVacuumNextOff = 0x30;            // vacuum: handle of the next one
constexpr int kVacuumsMost = 32;                 // the game has no limit of its own
constexpr uptr kRvaLightListHead = 0x2AE76A8;    // the lights in use
constexpr uptr kRvaLightsFree = 0x2AE7C40;       // i32; the game makes a light without looking at it
constexpr uptr kLightNextOff = 0x4;              // light: handle of the next one in use
constexpr uptr kRvaSetElementRate = 0x3C2650;    // void f(sheet, element, rate)
constexpr uptr kRvaDropById = 0x3DC170;          // void f(place, id)         table 6 / 1
constexpr uptr kRvaDropTr = 0x42A980;            // void f(place, n)          table 1 / 279
constexpr uptr kRvaDropCount = 0x3DC3D0;         // void f(place, id, n)      table 1 / 342
constexpr uptr kRvaDropXaldin = 0x42AD40;        // void f(place, n)          table 1 / 363
constexpr uptr kRvaDropManager = 0x2A24E40;
constexpr uptr kDropManagerPool = 0xBF8;         // manager: pool pointer
constexpr uptr kDropPoolFreeSlots = 0x30;        // pool: i32, free places

// Capacities of the rings and tables below.
constexpr int kQueueLen = 512;
constexpr int kStateSlots = 128;
constexpr int kFxSlots = 256;
constexpr int kVacSlots = 16;
constexpr int kMarkSlots = 64;
constexpr int kAttackSlots = 128;
constexpr int kPendingLen = 2048;
constexpr int kHeldLen = 64;
constexpr int kGroupSlots = 8;

// ===== Packet layouts (byte exact) ====================================================================
#pragma pack(push, 1)
struct WireEvent {
    u32 seq;
    u8 tbl;
    u16 idx;
    u8 nargs;
    u32 subject;
    u32 objectId;
    u64 arg[4];
    u32 ret;
    u16 net;
    u16 inst;
};
struct EventsHeader {
    u32 tag;
    u16 rev;
    u32 build;
    u8 count;
};
struct WireState {
    u8 kind;
    u32 key;
    u16 net;
    u16 inst;
    u32 objectId;    // of an effect: the number of the call that started it (0 from an older build)
    float vec[4];
};
struct StatesHeader {
    u32 tag;
    u16 rev;
    u32 build;
    u32 senderMs;
    u8 count;
};
// The copy on the reliable link: the same calls, with the time they went out at.
struct CopyHeader {
    u32 tag;
    u16 rev;
    u32 build;
    u32 senderMs;
    u8 count;
};
struct CopyPacket {
    CopyHeader head;
    WireEvent items[kEventsPerCopy];
};
struct RunningPacket {
    u32 tag;
    u16 rev;
    u32 build;
    u32 seq;    // the newest call when it was written
    u16 count;
    struct {
        u32 host, seq;    // the effect's handle there, the number of the call that started it
    } effects[140];
};
struct EventsPacket {
    EventsHeader head;
    WireEvent items[kEventsPerPacket];
};
struct StatesPacket {
    StatesHeader head;
    WireState items[kStatesPerPacket];
};
#pragma pack(pop)

static_assert(sizeof(WireEvent) == 56, "WireEvent must stay 56 bytes");
static_assert(sizeof(EventsHeader) == 11, "EventsHeader must stay 11 bytes");
static_assert(sizeof(WireState) == 29, "WireState must stay 29 bytes");
static_assert(sizeof(StatesHeader) == 15, "StatesHeader must stay 15 bytes");
static_assert(sizeof(EventsPacket) == 11 + 24 * 56, "EventsPacket size changed");
static_assert(sizeof(RunningPacket) <= kReliableMaxInner, "the list of effects fits the reliable link");
static_assert(sizeof(CopyPacket) <= kReliableMaxInner, "a copy fits the reliable link");
static_assert(sizeof(StatesPacket) == 15 + 44 * 29, "StatesPacket size changed");

// ===== Classifying script calls =======================================================================
// Which calls travel, their class and the numbers they may carry: replay_call_rules.hpp.
using replay_rules::CallClass;
using replay_rules::Classify;

constexpr u8 kStFxPos = 1;
constexpr u8 kStFxScale = 2;
constexpr u8 kStFxRot = 3;
constexpr u8 kStFxColor = 4;
constexpr u8 kStActorRot = 5;

// Does a call of this class name an actor (so it is replayed on a bound enemy)?
bool NamesActor(CallClass c) {
    return c != CallClass::None && c != CallClass::FxEnd && c != CallClass::FxCall && c != CallClass::State &&
           c != CallClass::Strike && c != CallClass::Vacuum;
}

constexpr int kShakeArgs = 7;

constexpr uptr kRvaBelt = 0x2AE5D68;             // float[4]: the way per frame of whoever stands on a conveyor belt
constexpr u64 kBeltAgainMs = 2000;               // the belts are told again: for a player who loads the room later
constexpr uptr kRvaFog = 0x2AE7B70;              // the room's fog: near, far, least and most at +0x18 to +0x24

bool StartsEffect(CallClass c) { return c == CallClass::FxStart || c == CallClass::FxStartPos || c == CallClass::FxStartOther; }
bool MakesEffect(CallClass c) { return StartsEffect(c) || c == CallClass::HitFlash; }
bool KillsEffect(int table, int index) { return table == 0 && (index == 51 || index == 85); }
// The three table-2 calls that build, strike with and release an attack.
bool IsStrikeFamily(int table, int index) { return table == 2 && (index == 10 || index == 13 || index == 17); }

u8 StateKindOf(int table, int index) {
    if (table == 8) return kStActorRot;
    if (index == 38) return kStFxPos;
    if (index == 39) return kStFxScale;
    if (index == 67) return kStFxColor;
    return kStFxRot;
}

// ===== Module state =======================================================================================
bool gEnabled = false;
bool gIsHost = false;
u64 gLastHostPacketMs = 0;  // GetTickCount64 of the newest KH2V / KH2Y packet that passed its header checks (friend)

struct QueuedEvent {
    WireEvent ev;
    int sends;
    uptr pendingActor;  // remembered until the actor has a network number
    u32 born;           // frame it was queued in
};

struct StateSlot {
    WireState st;
    u8 left;  // sends still to do
    u8 toldAtRest;    // times
    u64 changedAt;
};

// Remembers the last call of a "toggle" family on an actor, so that identical repeats can be dropped.
struct RepeatMark {
    uptr actor;
    u8 family;
    u32 argKey;
    u16 idx;
    u64 value;
    u64 at;
};

struct OpenAttack {
    u64 handle;
    uptr owner;
    u64 id, group, flags;
};

// An effect the host's scripts started: its handle there and ours for it (at the host the same one).
struct WatchedEffect {
    u32 host, ours;
    uptr part, owner;
    u64 started;
    u32 seq;     // the number of the host's call that started it
    int id;
    bool over;   // host: its script has ended it, it only fades
    u8 checks;
    char label[40];
    WireEvent start;    // host: the call that started it
};

struct SendSide {
    QueuedEvent queue[kQueueLen];
    int cursor;
    u32 nextSeq;
    u32 vacHandles[kVacSlots];
    int vacNext;
    StateSlot states[kStateSlots];
    int stateFree;
    int stateStart;
    RepeatMark marks[kMarkSlots];
    int markNext;
    OpenAttack attacks[kAttackSlots];
    int attackNext;
    struct {
        WireEvent ev;
        uptr actor;
        u32 room;
        u64 at;
    } belts[2];  // the last call 1/158 and 1/159
    CopyPacket copy;    // filling up
    u64 copySince;
    u64 behindSince[6];    // this friend may have missed calls from then on; 0 = none
    u32 events, statesOut, strikes, repeats, vacuums;
};

struct PendingState {
    u32 senderMs;
    u64 arrived;
    WireState st;
};

struct HeldEvent {
    WireEvent ev;
    u64 arrived;
};

struct VacuumSamplePair {
    u32 host;
    uptr ours;
};

struct GroupMap {
    u64 host, ours;
};

struct RecvSide {
    replay_order::Inbox<WireEvent> inbox;
    RunningPacket running;    // waits for the calls before it; tag 0 = none
    u64 runningAt;
    WireState early[64];    // states of effects whose start isn't here yet
    int earlyNext;
    WireEvent missed[replay_order::kCopiesWaiting * kEventsPerCopy];    // starts that came too late: played after all when the host's list says the effect still runs
    int missedNext;
    int startedLate;    // for the log
    struct {
        u32 host, seq;
    } ends[256];    // the last ends played: a start from before its end stays missed
    int endsNext;
    bool hostCopies;    // the host's build sends the copies: a missing call is worth waiting for
    PendingState pending[kPendingLen];
    int pendHead, pendTail;
    HeldEvent held[kHeldLen];
    int heldCount;
    VacuumSamplePair vacuums[kVacSlots];
    int vacNext;
    GroupMap groups[kGroupSlots];
    int groupNext;
    u32 lights[replay_rules::kLights];  // our light (a handle) for each place in the host's list, 0 = none
    bool refusedLogged[replay_rules::kCallTotal + 1];  // one log line per call; the last: a call we don't know
    u32 applied, foreign, noFx, fxGone, fxFinished, failed, byNumber, appliedLogs, strikes, strikesFailed, modeHeld,
        modeDropped, vacMade, vacCalls, heldTotal, heldRan, stApplied, stNoFx, stNoActor, refused, noLight;
};

struct SharedSide {
    u32 frame;
    WatchedEffect effects[kFxSlots];
    struct { uptr owner; u64 at; } lastStart[128];    // by the effect's number
    u32 effectsLost;  // running ones that had to give up their place
    u64 statsAt;
};

SendSide tx;
RecvSide rx;
SharedSide sh;

// ===== Small memory helpers ================================================================================
template <class T>
T Peek(uptr address) {
    return *reinterpret_cast<volatile const T*>(address);
}

template <class T>
void Poke(uptr address, T value) {
    *reinterpret_cast<volatile T*>(address) = value;
}

float FloatLo(u64 v) { return std::bit_cast<float>(static_cast<u32>(v)); }
float FloatHi(u64 v) { return std::bit_cast<float>(static_cast<u32>(v >> 32)); }

u64 Join64(u32 lo, u32 hi) { return static_cast<u64>(lo) | (static_cast<u64>(hi) << 32); }
u32 LowWord(u64 v) { return static_cast<u32>(v); }
u32 HighWord(u64 v) { return static_cast<u32>(v >> 32); }
int AsInt(u64 v) { return static_cast<int>(static_cast<std::int32_t>(v)); }

template <class Arr, class Pred>
int FindIndex(const Arr& arr, Pred match) {
    for (int i = 0; i < static_cast<int>(std::size(arr)); ++i)
        if (match(arr[i])) return i;
    return -1;
}

// ===== Handles and actors ===================================================================================
u32 HandleOf(uptr object) {
    return reinterpret_cast<u32(__fastcall*)(uptr)>(GameBase() + kRvaEncodeHandle)(object);
}

// Handle to object pointer; 0 when the handle is not valid.
uptr ObjectOf(u32 handle) {
    if ((handle & 0x80000000u) == 0) return 0;
    const uptr bank = (handle >> 25) & 0x3F;
    const u64 base = Peek<u64>(GameBase() + kRvaHandleBases + 8 * bank);
    if (base == 0 || base == ~static_cast<u64>(0)) return 0;
    return static_cast<uptr>(base | (handle & 0x1FFFFFF));
}

bool ActorListed(uptr x) {
    if (x == 0) return false;
    __try {
        uptr node = Peek<uptr>(GameBase() + kListHead);
        int steps = 0;
        while (steps < 512 && node != 0) {
            if (node == x) return true;
            node = ObjectOf(Peek<u32>(node + kActorNextHandle));
            ++steps;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

u32 ObjectIdOf(uptr actor) {
    __try {
        const uptr entry = Peek<uptr>(actor + kActorObjectEntry);
        if (IsObjectEntry(entry)) return Peek<u32>(entry);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return 0;
}

const char* ModelNameOf(uptr actor) {
    __try {
        const uptr entry = Peek<uptr>(actor + kActorObjectEntry);
        if (IsObjectEntry(entry)) return reinterpret_cast<const char*>(entry + 8);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return "?";
}

// Enemies, field objects and story helpers: what the host's game runs for everybody.
bool HostRunsIt(uptr actor) {
    __try {
        return HostWorldRuns(actor);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

// Part pointer of a live effect, 0 if the effect is gone or killed.
uptr FxPartOf(u32 handle) {
    __try {
        const uptr fx = ObjectOf(handle);
        if (fx == 0) return 0;
        if (Peek<u32>(fx + kFxFlagsOff) & kFxFlagKilled) return 0;
        return Peek<uptr>(fx + kFxPartOff);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return 0;
}

// True if the game itself ended the effect (killed, no loop flag, part released) rather than a script call.
bool FxEndedOnItsOwn(u32 handle) {
    __try {
        const uptr fx = ObjectOf(handle);
        if (fx == 0) return false;
        const u32 flags = Peek<u32>(fx + kFxFlagsOff);
        if (flags == kFreedMemoryFill) return false;
        if ((flags & kFxFlagKilled) == 0) return false;
        if (flags & 1) return false;
        return Peek<uptr>(fx + kFxPartOff) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

// Script argument with a handle tag -> the actor it points at (itself, or through an object holding its handle).
uptr ActorFromArg(u64 arg) {
    if (HighWord(arg) != static_cast<u32>(kHandleTag >> 32)) return 0;
    __try {
        const uptr direct = ObjectOf(LowWord(arg));
        if (ActorListed(direct)) return direct;
        const uptr viaObject = ObjectOf(Peek<u32>(direct + 4));
        if (ActorListed(viaObject)) return viaObject;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return 0;
}

// Damage sheet argument -> the actor that owns the sheet.
uptr SheetOwnerFromArg(u64 arg) {
    __try {
        const uptr sheet = ObjectOf(LowWord(arg));
        const uptr owner = ObjectOf(Peek<u32>(sheet + kSheetOwnerHandle));
        if (ActorListed(owner) && Peek<uptr>(owner + kActorDamageSheet) == sheet) return owner;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return 0;
}

// Field objects have no sheet; everything else must have HP left.
bool StillAlive(uptr actor) {
    __try {
        const uptr sheet = Peek<uptr>(actor + kActorDamageSheet);
        return sheet == 0 || Peek<int>(sheet) > 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

u32 EffectsModeNow() { return Peek<u32>(GameBase() + kRvaEffectsMode); }
bool EffectsNotRunning() { return EffectsModeNow() != 1; }

// An effect start cannot run while the effects system is not in field mode.
bool MustWaitForMode(const WireEvent& e) { return MakesEffect(Classify(e.tbl, e.idx)) && EffectsNotRunning(); }

int DropPlacesFree() {
    __try {
        const uptr manager = Peek<uptr>(GameBase() + kRvaDropManager);
        if (manager == 0) return -1;
        const uptr pool = Peek<uptr>(manager + kDropManagerPool);
        if (pool == 0) return -1;
        return Peek<int>(pool + kDropPoolFreeSlots);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return -1;
}

// ===== Host: queueing and sending ==============================================================================
void QueueEvent(const WireEvent& e, uptr actor = 0) {
    QueuedEvent& slot = tx.queue[tx.cursor];
    slot.ev = e;
    slot.sends = 0;
    slot.pendingActor = (e.net == 0) ? actor : 0;
    slot.born = sh.frame;
    tx.cursor = (tx.cursor + 1) % kQueueLen;
}

bool IsBeltCall(const WireEvent& e) { return e.tbl == 1 && (e.idx == 158 || e.idx == 159); }
u32 RoomNow() { return Peek<u32>(GameBase() + offsets::kNow) & 0xFFFF; }

void TellBeltsAgain(u64 now) {
    for (auto& b : tx.belts) {
        if (b.actor == 0 || now - b.at < kBeltAgainMs) continue;
        if (b.room != RoomNow() || HostWorldNetIdOf(b.actor, nullptr) == 0) {
            b.actor = 0;
            continue;
        }
        b.at = now;
        b.ev.net = HostWorldNetIdOf(b.actor, &b.ev.inst);
        b.ev.seq = tx.nextSeq++;
        QueueEvent(b.ev, b.actor);
    }
}

void SendCopy() {
    if (tx.copy.head.count == 0) return;
    CopyHeader& head = tx.copy.head;
    head.tag = kCopyTag;
    head.rev = kEventsRev;
    head.build = NetLinkBuild();
    const int size = static_cast<int>(sizeof(CopyHeader) + head.count * sizeof(WireEvent));
    ReliableBroadcastSpare("enemy calls", &tx.copy, size, replay_order::kCopiesWaiting);
    head.count = 0;
}

void AddToCopy(const WireEvent& e) {
    if (tx.copy.head.count == 0) {
        tx.copySince = GetTickCount64();
        tx.copy.head.senderMs = NetLinkNowMs();
    }
    tx.copy.items[tx.copy.head.count++] = e;
    if (tx.copy.head.count == kEventsPerCopy) SendCopy();
}

void SendQueuedEvents() {
    EventsPacket pk;
    pk.head.tag = kEventsTag;
    pk.head.rev = kEventsRev;
    pk.head.build = NetLinkBuild();
    pk.head.count = 0;
    int filled = 0;
    for (int step = 0; step < kQueueLen && filled < kEventsPerPacket; ++step) {
        QueuedEvent& q = tx.queue[(tx.cursor + step) % kQueueLen];
        if (q.ev.seq == 0 || q.sends >= 3) continue;
        WireEvent out = q.ev;
        if (q.sends == 0 && q.pendingActor != 0) {
            u16 inst = 0;
            const u16 net = HostWorldNetIdOf(q.pendingActor, &inst);
            // Stored back into the queue so that the repeat sends carry the same numbers.
            q.ev.net = net;
            q.ev.inst = inst;
            out = q.ev;
            if (net != 0) {
                q.pendingActor = 0;
            } else if (sh.frame - q.born < 6) {
                break;  // events behind this one wait too, to keep the order
            }
        }
        pk.items[filled++] = out;
        if (q.sends++ == 0) AddToCopy(out);
    }
    int waiting = 0;
    for (int id = 0; id < (NetLinkPartyOnline() ? 6 : 1); ++id) waiting = std::max(waiting, ReliableWaiting(id));
    if (GetTickCount64() - tx.copySince >= replay_order::GatherMs(waiting)) SendCopy();
    if (filled == 0) return;
    pk.head.count = static_cast<u8>(filled);
    NetLinkSendRaw(&pk, static_cast<int>(sizeof(EventsHeader) + filled * sizeof(WireEvent)));
}

int HostFxSlot(u32 handle);
bool StillRuns(const WatchedEffect& p);

// The starts of the effects that began since then and still run, once more for this friend.
void SendStartsAgain(int id, u64 since) {
    CopyPacket pk;
    pk.head.tag = kCopyTag;
    pk.head.rev = kEventsRev;
    pk.head.build = NetLinkBuild();
    pk.head.senderMs = NetLinkNowMs();
    pk.head.count = 0;
    const auto send = [&] {
        if (pk.head.count != 0) ReliableSendNoted("effects missed", id, &pk, static_cast<int>(sizeof(CopyHeader) + pk.head.count * sizeof(WireEvent)));
        pk.head.count = 0;
    };
    for (const WatchedEffect& p : sh.effects) {
        if (p.start.seq == 0 || p.started < since || p.over || !StillRuns(p) || !StillAlive(p.owner)) continue;
        WireEvent e = p.start;
        u16 inst = 0;
        e.net = HostWorldNetIdOf(p.owner, &inst);
        e.inst = inst;
        if (e.net == 0 && GetTickCount64() - p.started < 200) continue;    // the call itself still waits for its enemy's number
        pk.items[pk.head.count++] = e;
        if (pk.head.count == kEventsPerCopy) send();
    }
    send();
}

// To a friend whose copies piled up and are answered or given up now: what runs. It lets go of the rest.
void TellWhoWasBehind() {
    const u64 now = GetTickCount64();
    for (int id = 0; id < (NetLinkPartyOnline() ? 6 : 1); ++id) {
        const int waiting = ReliableWaiting(id);
        const u64 oldest = ReliableOldestAt(id);
        if (tx.behindSince[id] == 0 && replay_order::FallsBehind(waiting, oldest, now)) tx.behindSince[id] = oldest - 500;    // gathered before
        if (waiting < 0 || tx.behindSince[id] == 0 || !replay_order::CaughtUp(waiting, oldest, now)) continue;
        RunningPacket pk;
        pk.tag = kRunningTag;
        pk.rev = kEventsRev;
        pk.build = NetLinkBuild();
        pk.seq = tx.nextSeq - 1;
        pk.count = 0;
        int run = 0;
        for (const WatchedEffect& p : sh.effects) {
            if (p.host == 0 || p.over || !StillRuns(p)) continue;
            if (run++ < static_cast<int>(std::size(pk.effects))) pk.effects[pk.count++] = {p.host, p.seq};
        }
        if (run > pk.count) continue;    // a part of the list would end the rest: later, when fewer run
        SendStartsAgain(id, tx.behindSince[id]);
        tx.behindSince[id] = 0;
        for (StateSlot& slot : tx.states)
            if (const int fx = slot.st.kind == kStActorRot || slot.st.key == 0 ? -1 : HostFxSlot(slot.st.key); fx >= 0 && sh.effects[fx].seq == slot.st.objectId && slot.left == 0) slot.left = 1;
        ReliableSendNoted("running effects", id, &pk, static_cast<int>(offsetof(RunningPacket, effects) + pk.count * sizeof pk.effects[0]));
    }
}

void SendQueuedStates() {
    // An effect's value that no longer changes is told again a little later: all three of its packets can be lost at once.
    const u64 now = GetTickCount64();
    for (StateSlot& slot : tx.states) {
        if (slot.left != 0 || slot.toldAtRest >= replay_order::kRestTells || slot.changedAt == 0 ||
            now - slot.changedAt < replay_order::kRestTellMs[slot.toldAtRest]) continue;
        ++slot.toldAtRest;
        const int fx = slot.st.kind == kStActorRot ? -1 : HostFxSlot(slot.st.key);
        if (fx >= 0 && sh.effects[fx].seq == slot.st.objectId && StillRuns(sh.effects[fx])) slot.left = 1;    // not a newer one with its handle
    }
    for (int pass = 0; pass < 2; ++pass) {
        StatesPacket pk;
        int filled = 0;
        for (int step = 0; step < kStateSlots && filled < kStatesPerPacket; ++step) {
            StateSlot& slot = tx.states[(tx.stateStart + step) % kStateSlots];
            if (slot.left == 0) continue;
            pk.items[filled++] = slot.st;
            --slot.left;
        }
        if (filled == 0) break;
        pk.head.tag = kStatesTag;
        pk.head.rev = kStatesRev;
        pk.head.build = NetLinkBuild();
        pk.head.senderMs = NetLinkNowMs();
        pk.head.count = static_cast<u8>(filled);
        NetLinkSendRaw(&pk, static_cast<int>(sizeof(StatesHeader) + filled * sizeof(WireState)));
        tx.statesOut += filled;
        tx.stateStart = (tx.stateStart + 37) % kStateSlots;
    }
}

// Decides which "toggle family" a call belongs to; false for calls that are never thinned out.
bool RepeatFamilyOf(int table, int index, u32 second, u8* family, u32* argKey, bool* dropValue) {
    *argKey = 0;
    *dropValue = false;
    if (table == 6) {
        if (index == 45 || index == 64) {
            *family = 1;
            *dropValue = true;
            return true;
        }
        if (index == 65) {
            *family = 3;
            return true;
        }
        return false;
    }
    if (table == 1) {
        if (index == 85 || index == 86) {
            *family = 2;
            *argKey = second;
            *dropValue = true;
            return true;
        }
        if (index == 1) {
            *family = 4;
            return true;
        }
        if (index == 133 || index == 134) {
            *family = 5;
            *dropValue = true;
            return true;
        }
        if (index >= 52 && index <= 54) {
            *family = 6;
            *argKey = second;
            *dropValue = true;
            return true;
        }
    }
    return false;
}

// True when this call repeats the previous identical one on the same actor within a second.
bool IsThinnedRepeat(uptr actor, int table, int index, const u64* args, int argc) {
    const u32 second = argc >= 2 ? LowWord(args[1]) : 0;
    u8 family = 0;
    u32 argKey = 0;
    bool dropValue = false;
    if (!RepeatFamilyOf(table, index, second, &family, &argKey, &dropValue)) return false;
    const u64 value = dropValue ? 0 : (argc >= 2 ? args[1] : 0);

    const u64 now = GetTickCount64();
    RepeatMark* mark = nullptr;
    for (RepeatMark& m : tx.marks) {
        if (m.actor == actor && m.family == family && m.argKey == argKey) {
            mark = &m;
            break;
        }
    }
    if (mark != nullptr) {
        if (mark->idx == index && mark->value == value && now - mark->at < 1000) return true;
    } else {
        mark = &tx.marks[tx.markNext];
        tx.markNext = (tx.markNext + 1) % kMarkSlots;
        mark->actor = actor;
        mark->family = family;
        mark->argKey = argKey;
    }
    mark->idx = static_cast<u16>(index);
    mark->value = value;
    mark->at = now;
    return false;
}

// Slot for a new state: the first one (from the ring cursor) with nothing left to send, else the cursor itself.
int ChooseStateSlot() {
    int chosen = tx.stateFree % kStateSlots;
    for (int step = 0; step < kStateSlots; ++step) {
        const int candidate = (tx.stateFree + step) % kStateSlots;
        if (tx.states[candidate].left == 0) {
            chosen = candidate;
            break;
        }
    }
    tx.stateFree = (chosen + 1) % kStateSlots;
    return chosen;
}

// Keeps a state for sending; a value equal to the stored one for the same target is not sent again.
void KeepState(const WireState& st) {
    int at = -1;
    for (int i = 0; i < kStateSlots; ++i)
        if (tx.states[i].st.kind == st.kind && tx.states[i].st.key == st.key) at = i;
    if (at >= 0 && tx.states[at].st.objectId == st.objectId && std::memcmp(tx.states[at].st.vec, st.vec, sizeof st.vec) == 0) return;
    if (at < 0) at = ChooseStateSlot();
    tx.states[at].st = st;
    tx.states[at].left = 3;
    tx.states[at].toldAtRest = 0;
    tx.states[at].changedAt = GetTickCount64();
}

// Slot of a host effect handle in the table of started effects, -1 if unknown.
int HostFxSlot(u32 handle) {
    for (int i = 0; i < kFxSlots; ++i)
        if (sh.effects[i].host == handle) return i;
    return -1;
}

bool StillRuns(const WatchedEffect& p) { return p.part != 0 && FxPartOf(p.ours) == p.part; }

void LetEffectGo(u32 ours) { reinterpret_cast<void(__fastcall*)(uptr)>(GameBase() + kRvaFxLetGo)(ObjectOf(ours)); }

void NoteEffect(u32 host, u32 ours, uptr actor, int id, u32 seq) {
    for (WatchedEffect& p : sh.effects)
        if (p.ours == ours) p = {};
    WatchedEffect& p = sh.effects[effect_place::PlaceFor(sh.effects, [](const WatchedEffect& q) { return !StillRuns(q); })];
    if (p.host != 0 && StillRuns(p)) {
        if (sh.effectsLost++ < 10) LogLine("world mirror: %s, still running, gives up its place: %d run at once", p.label, kFxSlots);
        if (!gIsHost) LetEffectGo(p.ours);  // its end can't find it any more
    }
    p = {host, ours, FxPartOf(ours), actor, GetTickCount64(), seq, id};
    if (id >= 0 && id < static_cast<int>(std::size(sh.lastStart))) sh.lastStart[id] = {actor, p.started};
    std::snprintf(p.label, sizeof p.label, "%s effect %d", ModelNameOf(actor), id);
}

// A state call just ran here: read back the value it set and keep it for sending.
void HostStateCall(int table, int index, const u64* args, int argc) {
    if (argc < 2) return;
    __try {
        WireState st;
        std::memset(&st, 0, sizeof st);
        st.kind = StateKindOf(table, index);
        if (st.kind == kStActorRot) {
            const uptr actor = ActorFromArg(args[0]);
            if (actor == 0 || !HostRunsIt(actor)) return;
            st.key = static_cast<u32>(actor - GameBase());
            st.objectId = ObjectIdOf(actor);
            u16 inst = 0;
            st.net = HostWorldNetIdOf(actor, &inst);
            st.inst = inst;
            for (int i = 0; i < 4; ++i) st.vec[i] = Peek<float>(actor + kActorRotation + 4 * i);
        } else {
            const u32 handle = LowWord(args[0]);
            const int slot = HostFxSlot(handle);
            if (slot < 0 || handle == 0 || FxPartOf(handle) != sh.effects[slot].part) return;
            st.key = handle;
            st.objectId = sh.effects[slot].seq;
            const auto getField = reinterpret_cast<float*(__fastcall*)(uptr)>(GameBase() + kRvaFxFieldGetter[st.kind]);
            const float* field = getField(ObjectOf(handle));
            if (field == nullptr) return;
            for (int i = 0; i < 4; ++i) st.vec[i] = field[i];
        }
        KeepState(st);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// ===== Host: strikes aimed at the friend's Sora copy, and vacuums ===========================================
OpenAttack* FindOpenAttack(u64 handle) {
    for (OpenAttack& a : tx.attacks)
        if (a.handle != 0 && a.handle == handle) return &a;
    return nullptr;
}

// Table 2 / 10 just made an attack: remember it (owner, id, group, flags) for later strikes.
void NoteAttackMade(const u64* args, int argc, u64 result) {
    const uptr owner = argc >= 4 ? ActorFromArg(args[0]) : 0;
    if (owner == 0 || result == 0) return;
    if (!HostRunsIt(owner)) return;
    OpenAttack* place = FindOpenAttack(result);  // an older attack's handle, used again
    for (OpenAttack& free : tx.attacks)
        if (!place && free.handle == 0) place = &free;
    if (!place) {
        place = &tx.attacks[tx.attackNext];
        tx.attackNext = (tx.attackNext + 1) % kAttackSlots;
    }
    OpenAttack& a = *place;
    a.handle = result;
    a.owner = owner;
    a.id = args[1];
    a.group = args[2];
    a.flags = args[3];
}

void HostAttackCall(int index, const u64* args, int argc, u64 result) {
    if (index == 10) {
        NoteAttackMade(args, argc, result);
        return;
    }
    OpenAttack* attack = FindOpenAttack(args[0]);
    if (attack == nullptr) return;
    if (index == 13) {
        std::memset(attack, 0, sizeof *attack);
        return;
    }
    // Index 17 is the strike itself.
    const uptr clone = ProxyCloneActor();
    const uptr target = argc >= 3 ? ActorFromArg(args[1]) : 0;
    const uptr owner = attack->owner;
    if (target != 0) ThreatBossActedOn(owner, target, "struck");  // our Sora, or a player's copy
    // Only the player whose copy was struck plays the strike. With two players that is the friend (-1).
    int to;
    if (target == 0) {
        to = -2;
    } else if (target == clone && clone != 0) {
        to = PartyPlayersEnabled() ? PartyPlayersCanonicalPeer() : -1;
    } else {
        to = PartyPeerForActor(target);
    }
    if (to == -2 || (to < 0 && target != clone)) return;

    WireEvent e;
    std::memset(&e, 0, sizeof e);
    e.tbl = 2;
    e.idx = 17;
    e.subject = static_cast<u32>(owner - GameBase());
    e.objectId = ObjectIdOf(owner);
    u16 inst = 0;
    e.net = HostWorldNetIdOf(owner, &inst);
    e.inst = inst;
    e.nargs = 4;
    e.arg[0] = attack->id;
    e.arg[1] = attack->group;
    e.arg[2] = attack->flags;
    e.arg[3] = args[2];
    e.ret = to >= 0 ? static_cast<u32>(to + 1) : 0;  // player number + 1 the strike is meant for; 0 = the friend
    e.seq = tx.nextSeq++;
    QueueEvent(e);
    ++tx.events;
    if (tx.strikes++ < 60) {
        char whom[16] = "the friend";
        if (to >= 0) std::snprintf(whom, sizeof whom, "player %d", to + 1);
        LogLine("world mirror: %s struck %s's Sora copy with attack %d: sent to them", ModelNameOf(owner), whom,
            AsInt(attack->id));
    }
    if (argc >= 4 && static_cast<std::int32_t>(args[3]) != 0) {
        static int oddLogs = 0;
        if (oddLogs++ < 5)
            LogLine("world mirror: that strike's fourth argument was 0x%llX (not sent)",
                static_cast<unsigned long long>(args[3]));
    }
}

// Copies the three words a vector handle points at into out[0..2].
bool ReadVectorWords(u64 handle, u64* out) {
    __try {
        const uptr vec = ObjectOf(LowWord(handle));
        if (vec == 0) return false;
        for (int i = 0; i < 3; ++i) out[i] = Peek<u32>(vec + 4 * i);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

void HostVacuumCall(int index, const u64* args, int argc, u64 result) {
    WireEvent e;
    std::memset(&e, 0, sizeof e);
    e.tbl = 2;
    e.idx = static_cast<u16>(index);
    if (index == 77) {
        e.subject = LowWord(result);
        if (e.subject == 0 || argc < 2 || !ReadVectorWords(args[0], e.arg)) return;
        e.arg[3] = LowWord(args[1]);
        for (u32& h : tx.vacHandles)
            if (h == e.subject) h = 0;
        tx.vacHandles[tx.vacNext] = e.subject;
        tx.vacNext = (tx.vacNext + 1) % kVacSlots;
    } else {
        e.subject = LowWord(args[0]);
        const int slot = FindIndex(tx.vacHandles, [&](u32 h) { return h == e.subject; });
        if (slot < 0 || e.subject == 0) return;
        if (index == 78) {
            tx.vacHandles[slot] = 0;
        } else if (index == 80) {
            if (argc < 2 || !ReadVectorWords(args[1], e.arg)) return;
        } else if (index == 81) {
            for (int k = 0; k < 3 && k + 1 < argc; ++k) e.arg[k] = LowWord(args[k + 1]);
        } else {
            e.arg[0] = argc >= 2 ? LowWord(args[1]) : 0;
        }
    }
    e.nargs = 4;
    e.seq = tx.nextSeq++;
    QueueEvent(e);
    ++tx.events;
    if (index == 77 && tx.vacuums++ < 30) LogLine("world mirror: a vacuum made here: sent to the friend");
}

// ===== Friend: replaying the host's calls ===========================================================================
using ScriptFn = void (*)(u64* args);

// Group number for the strike: the host's group is mapped to one of ours, made on first use.
u64 OurGroupFor(u64 hostGroup, ScriptFn makeGroup) {
    const int at = FindIndex(rx.groups, [&](const GroupMap& g) { return g.host == hostGroup; });
    if (at >= 0) return rx.groups[at].ours;
    u64 made[16] = {};
    makeGroup(made);
    rx.groups[rx.groupNext].host = hostGroup;
    rx.groups[rx.groupNext].ours = made[0];
    rx.groupNext = (rx.groupNext + 1) % kGroupSlots;
    return made[0];
}

// The same strike lands on our Sora, thrown by our copy of the attacker.
void ReplayStrike(const WireEvent& e) {
    if (e.ret != 0 && e.ret != NetLinkPlayerId() + 1) return;  // meant for another player's copy
    const uptr bound = HostWorldBoundActor(e.net, e.inst);
    const uptr exe = GameBase();
    const uptr actor = bound != 0 ? bound : exe + e.subject;
    const bool listed = bound != 0 || ActorListed(actor);
    if (!listed || ObjectIdOf(actor) != e.objectId || !HostWorldSkipsBrain(actor)) {
        if (rx.foreign++ < 20)
            LogLine("world mirror: the host's strike on our copy by host#%u (obj 0x%X) not run: no enemy of ours bound to it",
                static_cast<unsigned>(e.net), static_cast<unsigned>(e.objectId));
        return;
    }
    const uptr sora = Peek<uptr>(exe + kListHead);
    const auto makeAttack = reinterpret_cast<ScriptFn>(ScriptCensusTrapReal(2, 10));
    const auto strikeFn = reinterpret_cast<ScriptFn>(ScriptCensusTrapReal(2, 17));
    const auto releaseFn = reinterpret_cast<ScriptFn>(ScriptCensusTrapReal(2, 13));
    const auto makeGroup = reinterpret_cast<ScriptFn>(ScriptCensusTrapReal(2, 67));
    if (!sora || !makeAttack || !strikeFn || !releaseFn) {
        ++rx.strikesFailed;
        return;
    }
    bool attackMade = true;
    __try {
        u64 group = e.arg[1];
        if (static_cast<std::int32_t>(group) != -1 && makeGroup) group = OurGroupFor(group, makeGroup);
        u64 build[16] = {};
        build[0] = kHandleTag | HandleOf(actor);
        build[1] = e.arg[0];
        build[2] = group;
        build[3] = e.arg[2];
        makeAttack(build);
        const u64 attackHandle = build[0];
        if (attackHandle == 0) {
            attackMade = false;
        } else {
            u64 hit[16] = {};
            hit[0] = attackHandle;
            hit[1] = kHandleTag | HandleOf(sora);
            hit[2] = e.arg[3];
            hit[3] = e.arg[3] & 0xFFFFFFFF00000000ull;
            strikeFn(hit);
            u64 drop[16] = {};
            drop[0] = attackHandle;
            releaseFn(drop);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (rx.strikesFailed++ < 5)
            LogLine("world mirror: the host's strike by %s failed here (exception)", ModelNameOf(actor));
        return;
    }
    if (!attackMade) {
        ++rx.strikesFailed;
        return;
    }
    if (rx.strikes++ < 60)
        LogLine("world mirror: the host's %s struck our copy with attack %d: the same strike on our Sora",
            ModelNameOf(actor), AsInt(e.arg[0]));
}

// Place of `wanted` in one of the game's linked lists, -1 if it isn't there. wanted 0: the list's length.
int PlaceInList(uptr head, uptr nextOff, uptr wanted) {
    __try {
        uptr node = Peek<uptr>(GameBase() + head);
        int steps = 0;
        while (steps < 64 && node != 0) {
            if (node == wanted) return steps;
            node = ObjectOf(Peek<u32>(node + nextOff));
            ++steps;
        }
        if (wanted == 0) return steps;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return -1;
}

bool VacuumLinked(uptr v) { return v != 0 && PlaceInList(kRvaVacuumListHead, kVacuumNextOff, v) >= 0; }

// Table 2 / 77: builds the host's vacuum here and links it at the end of the game's list.
void SpawnVacuum(const WireEvent& e) {
    const uptr exe = GameBase();
    if (PlaceInList(kRvaVacuumListHead, kVacuumNextOff, 0) >= kVacuumsMost) return;
    const uptr v = reinterpret_cast<uptr(__fastcall*)(u64)>(exe + kAlloc)(kVacuumSize);
    if (v == 0) return;
    float* w = reinterpret_cast<float*>(v);
    for (int i = 0; i < 3; ++i) w[i] = FloatLo(e.arg[i]);
    w[3] = 1.0f;
    Poke<u64>(v + kVacuumMaskOff, 0);
    for (int i = 0; i < 3; ++i) w[6 + i] = FloatLo(e.arg[3]);
    w[9] = 0.0f;
    w[10] = 100.0f;
    w[11] = 0.01f;
    Poke<u32>(v + kVacuumNextOff, HandleOf(0));
    const uptr tail = Peek<uptr>(exe + kRvaVacuumListTail);
    if (tail == 0)
        Poke<uptr>(exe + kRvaVacuumListHead, v);
    else
        Poke<u32>(tail + kVacuumNextOff, HandleOf(v));
    Poke<uptr>(exe + kRvaVacuumListTail, v);
    rx.vacuums[rx.vacNext].host = e.subject;
    rx.vacuums[rx.vacNext].ours = v;
    rx.vacNext = (rx.vacNext + 1) % kVacSlots;
    if (rx.vacMade++ < 30)
        LogLine("world mirror: made the host's vacuum here at (%.0f, %.0f, %.0f), speed %.0f", FloatLo(e.arg[0]),
            FloatLo(e.arg[1]), FloatLo(e.arg[2]), FloatLo(e.arg[3]));
}

// Table 2 / 78..84: change or remove a vacuum that SpawnVacuum made earlier.
void ChangeVacuum(const WireEvent& e) {
    const uptr exe = GameBase();
    const int slot = FindIndex(rx.vacuums, [&](const VacuumSamplePair& p) { return p.host == e.subject; });
    if (slot < 0 || e.subject == 0) return;
    const uptr v = rx.vacuums[slot].ours;
    if (e.idx == 78) std::memset(&rx.vacuums[slot], 0, sizeof rx.vacuums[slot]);
    if (!VacuumLinked(v)) return;
    ++rx.vacCalls;
    float* w = reinterpret_cast<float*>(v);
    switch (e.idx) {
    case 78:
        reinterpret_cast<void(__fastcall*)(uptr)>(exe + kRvaVacuumUnlink)(v);
        reinterpret_cast<void(__fastcall*)(uptr)>(exe + kRvaRelease)(v);
        break;
    case 79:
        Poke<u32>(v + kVacuumMaskOff, Peek<u32>(v + kVacuumMaskOff) | (1u << (e.arg[0] & 31)));
        break;
    case 80:
        for (int i = 0; i < 3; ++i) w[i] = FloatLo(e.arg[i]);
        break;
    case 81:
        for (int i = 0; i < 3; ++i) w[6 + i] = FloatLo(e.arg[i]);
        break;
    case 82:
        w[9] = FloatLo(e.arg[0]);
        break;
    case 83:
        w[10] = FloatLo(e.arg[0]);
        break;
    case 84:
        w[11] = FloatLo(e.arg[0]);
        break;
    }
}

void ReplayVacuum(const WireEvent& e) {
    __try {
        if (e.idx == 77)
            SpawnVacuum(e);
        else
            ChangeVacuum(e);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (rx.failed++ < 5)
            LogLine("world mirror: the host's vacuum call 2/%u failed here (exception)", static_cast<unsigned>(e.idx));
    }
}

// Is this event for a bound enemy whose binding is not there yet?
bool MustWaitForBind(const WireEvent& e) {
    return NamesActor(Classify(e.tbl, e.idx)) && e.net != 0 && HostWorldBoundActor(e.net, e.inst) == 0;
}

// An effect end or pause must not overtake the start of the same effect while that start is held.
bool QueuedBehindStart(const WireEvent& e, int heldBefore) {
    const CallClass c = Classify(e.tbl, e.idx);
    if (c != CallClass::FxEnd && c != CallClass::FxCall) return false;
    if (e.subject == 0) return false;
    for (int i = 0; i < heldBefore; ++i) {
        const WireEvent& earlier = rx.held[i].ev;
        if (StartsEffect(Classify(earlier.tbl, earlier.idx)) && earlier.ret == e.subject) return true;
    }
    return false;
}

// Calls the game function that makes drops at a place (chosen by table / index).
void DropAtPlace(const WireEvent& e, const float* place) {
    const uptr exe = GameBase();
    const u32 first = LowWord(e.arg[2]);
    const u32 second = LowWord(e.arg[3]);
    float where[4] = {place[0], place[1], place[2], place[3]};
    using DropFn = void(__fastcall*)(float*, u32);
    if (e.tbl == 6) {
        reinterpret_cast<DropFn>(exe + kRvaDropById)(where, first);
    } else if (e.idx == 279) {
        reinterpret_cast<DropFn>(exe + kRvaDropTr)(where, first);
    } else if (e.idx == 363) {
        reinterpret_cast<DropFn>(exe + kRvaDropXaldin)(where, first);
    } else {
        reinterpret_cast<void(__fastcall*)(float*, u32, u32)>(exe + kRvaDropCount)(where, first, second);
    }
}

// Effect end / effect call: find our copy of the host's effect. False means nothing to run.
bool PrepareEffectCall(const WireEvent& e, u64* args) {
    int slot = -1;
    if (e.subject != 0) slot = FindIndex(sh.effects, [&](const WatchedEffect& p) { return p.host == e.subject; });
    if (slot < 0) {
        ++rx.noFx;
        return false;
    }
    const WatchedEffect pair = sh.effects[slot];
    if (pair.seq > e.seq) return false;    // the late end of an older effect that had this handle
    const bool ends = KillsEffect(e.tbl, e.idx);
    if (ends) std::memset(&sh.effects[slot], 0, sizeof sh.effects[slot]);
    const bool stillThere = pair.part != 0 && FxPartOf(pair.ours) == pair.part;
    if (!stillThere) {
        if (pair.part == 0 || !ends || !FxEndedOnItsOwn(pair.ours)) {
            ++rx.fxGone;
            return false;
        }
        ++rx.fxFinished;
    }
    args[0] = kHandleTag | pair.ours;
    return true;
}

// Calls that name an actor: find our enemy bound to the host's. False means nothing to run.
bool PrepareActorCall(const WireEvent& e, uptr exe, uptr* actorOut, u64* args) {
    const uptr bound = HostWorldBoundActor(e.net, e.inst);
    const uptr actor = bound != 0 ? bound : exe + e.subject;
    const bool listed = bound != 0 || ActorListed(actor);
    const u32 objectId = listed ? ObjectIdOf(actor) : 0;
    if (!listed || objectId != e.objectId || !HostWorldSkipsBrain(actor)) {
        if (rx.foreign++ < 20) {
            const char* why = !listed ? "no actor of ours bound to it or there"
                                      : (objectId != e.objectId ? "another object there"
                                                                : "ours there is not bound or is dead");
            LogLine("world mirror: host call %u/%u for host#%u at exe+0x%X (obj 0x%X) not run: %s",
                static_cast<unsigned>(e.tbl), static_cast<unsigned>(e.idx), static_cast<unsigned>(e.net),
                static_cast<unsigned>(e.subject), static_cast<unsigned>(e.objectId), why);
        }
        return false;
    }
    if (actor != exe + e.subject) ++rx.byNumber;
    args[0] = kHandleTag | HandleOf(actor);
    *actorOut = actor;
    return true;
}

// Puts the event's payload into the script argument array. False means the call cannot be built.
bool FillScriptArgs(const WireEvent& e, CallClass cls, u64* args) {
    const int n = std::min<int>(e.nargs, 4);
    if (cls == CallClass::Shake) {
        for (int i = 0; i < kShakeArgs; ++i) args[i] = i % 2 ? HighWord(e.arg[i / 2]) : LowWord(e.arg[i / 2]);
        return true;
    }
    if (cls == CallClass::Room || cls == CallClass::Mission) {
        for (int i = 0; i < n; ++i) args[i] = e.arg[i];
        return true;
    }
    if (cls == CallClass::Fog) {
        args[0] = kHandleTag | HandleOf(GameBase() + kRvaFog);
        args[1] = e.arg[0];
        return true;
    }
    if (cls == CallClass::FxStartOther) {
        const u32 player = LowWord(e.arg[1]);
        const uptr body = player == NetLinkPlayerId() ? Peek<uptr>(GameBase() + kListHead) : SummonSyncCopyOfPlayer(player);
        if (body == 0) return false;
        args[1] = e.arg[0];
        args[2] = kHandleTag | HandleOf(body);
        args[3] = e.arg[2];
        args[4] = e.arg[3];
        return true;
    }
    if (cls == CallClass::Light) {
        // The host's light is another place in our list: ours is the one made here for its create call.
        const int place = replay_rules::LightPlace(e.ret);
        if (e.idx == 181) {
            args[0] = e.arg[0];
            return place >= 0 && Peek<std::int32_t>(GameBase() + kRvaLightsFree) > 0;
        }
        const u32 light = place >= 0 ? rx.lights[place] : 0;
        if (light == 0 || PlaceInList(kRvaLightListHead, kLightNextOff, ObjectOf(light)) < 0) {
            ++rx.noLight;
            return false;
        }
        args[0] = kHandleTag | light;
        for (int i = 0; i < n; ++i) args[1 + i] = e.arg[i];
        return true;
    }
    if (cls != CallClass::FxStartPos && cls != CallClass::DropAt && cls != CallClass::SheetRate && cls != CallClass::HitFlash && cls != CallClass::Belt) {
        for (int i = 0; i < n; ++i) args[1 + i] = e.arg[i];
    }
    return true;
}

// The host made a new light or effect: what we have at that place of its lists belongs to its older one. Forgotten before the
// call runs, so when ours is not made, the new one's later calls find nothing instead of changing our older one.
void ForgetOlderPair(const WireEvent& e) {
    const CallClass cls = Classify(e.tbl, e.idx);
    const int light = cls == CallClass::Light && e.idx == 181 ? replay_rules::LightPlace(e.ret) : -1;
    if (light >= 0) rx.lights[light] = 0;
    if (!StartsEffect(cls) || e.ret == 0) return;
    for (WatchedEffect& p : sh.effects) {
        if (p.host != e.ret) continue;
        if (StillRuns(p)) LetEffectGo(p.ours);    // over at the host, and its end never came
        std::memset(&p, 0, sizeof p);
    }
}

void ApplyWireSnapshot(const WireState& st);

// Remember which of our effects answers to the host's effect that was just started.
void PairStartedEffect(const WireEvent& e, uptr actor, u32 ours) {
    if (ours == 0) return;
    NoteEffect(e.ret, ours, actor, AsInt(LowWord(e.arg[0])), e.seq);
    for (WireState& s : rx.early) {
        if (s.key != e.ret || s.objectId != e.seq) continue;
        ApplyWireSnapshot(s);
        s = {};
    }
}

void KeepEarlyState(const WireState& st) {
    int at = FindIndex(rx.early, [&](const WireState& s) { return s.key == st.key && s.kind == st.kind; });
    if (at < 0) {
        at = rx.earlyNext;
        rx.earlyNext = (rx.earlyNext + 1) % static_cast<int>(std::size(rx.early));
    }
    rx.early[at] = st;
}

void PlayEvent(int row, WireEvent e);

// A start that comes late: the effect has ended since, or its handle belongs to a newer one.
bool StartIsPast(const WireEvent& e) {
    return FindIndex(sh.effects, [&](const WatchedEffect& p) { return p.host == e.ret && p.seq >= e.seq; }) >= 0 ||
           FindIndex(rx.ends, [&](const auto& x) { return x.host == e.ret && x.seq > e.seq; }) >= 0;
}

// The host's list of what runs, once the calls before it are played: the end of anything else was lost.
void ApplyRunningList() {
    if (rx.running.tag == 0 || (!rx.inbox.Past(rx.running.seq) && GetTickCount64() - rx.runningAt < 1500)) return;
    rx.running.tag = 0;
    const auto runs = [](u32 host, u32 seq) {
        for (int i = 0; i < rx.running.count; ++i)
            if (rx.running.effects[i].host == host && rx.running.effects[i].seq == seq) return true;
        return false;
    };
    int gone = 0, back = 0;
    for (WatchedEffect& p : sh.effects) {
        if (p.seq == 0 || p.seq > rx.running.seq || !StillRuns(p) || runs(p.host, p.seq)) continue;
        LetEffectGo(p.ours);
        p = {};
        ++gone;
    }
    for (WireEvent& e : rx.missed) {
        if (e.seq > rx.running.seq) continue;    // newer than the list
        if (e.seq != 0 && !StartIsPast(e) && runs(e.ret, e.seq)) {
            PlayEvent(replay_rules::Find(e.tbl, e.idx), e);
            ++back;
        }
        e = {};
    }
    LogLine("world mirror: after a gap in the connection: %u effects run at the host, %d of ours were over, %d started late", rx.running.count, gone, back + rx.startedLate);
    rx.startedLate = 0;
}

// With KH2COOP_DEBUG=1 only: the log of replayed part calls 1/52 to 1/54 (in normal play its lines would fill the
// log).
bool PartCallLogOn() {
    static const bool on = SettingInt("KH2COOP_DEBUG", 0) == 1;
    return on;
}

// Runs one received event in this game.
void ReplayEvent(const WireEvent& e) {
    ForgetOlderPair(e);
    const CallClass cls = Classify(e.tbl, e.idx);
    if (cls == CallClass::Strike) {
        ReplayStrike(e);
        return;
    }
    if (cls == CallClass::Vacuum) {
        ReplayVacuum(e);
        return;
    }
    if (MustWaitForMode(e)) {
        if (rx.modeDropped++ < 10)
            LogLine("world mirror: the host's effect start %u/%u not run: our effects are still in mode %u",
                static_cast<unsigned>(e.tbl), static_cast<unsigned>(e.idx), EffectsModeNow());
        return;
    }
    const uptr exe = GameBase();
    u64 args[16] = {};
    uptr actor = 0;

    if (cls == CallClass::FxEnd || cls == CallClass::FxCall) {
        if (cls == CallClass::FxEnd) {
            rx.ends[rx.endsNext] = {e.subject, e.seq};
            rx.endsNext = (rx.endsNext + 1) % static_cast<int>(std::size(rx.ends));
        }
        if (!PrepareEffectCall(e, args)) return;
    } else if (NamesActor(cls)) {
        if (!PrepareActorCall(e, exe, &actor, args)) return;
    } else {
        return;
    }

    if (!FillScriptArgs(e, cls, args)) return;

    const bool direct = cls == CallClass::FxStartPos || cls == CallClass::DropAt || cls == CallClass::SheetRate || cls == CallClass::HitFlash || cls == CallClass::Belt;
    const auto scriptFn = reinterpret_cast<ScriptFn>(ScriptCensusTrapReal(e.tbl, e.idx));
    if (!scriptFn && !direct) {
        ++rx.failed;
        return;
    }
    const bool isDrop = cls == CallClass::Drop || cls == CallClass::DropAt;
    const int freeBefore = isDrop ? DropPlacesFree() : -1;

    bool noSheet = false;
    // Lane drops: the game's drop functions called below are the host's replay, not the friend's own death (prize_guard.cpp).
    prize_guard::ReplayEnter(isDrop);
    __try {
        if (cls == CallClass::DropAt) {
            const float place[4] = {FloatLo(e.arg[0]), FloatHi(e.arg[0]), FloatLo(e.arg[1]), FloatHi(e.arg[1])};
            DropAtPlace(e, place);
        } else if (cls == CallClass::SheetRate) {
            const uptr sheet = Peek<u64>(actor + kActorDamageSheet);
            if (sheet == 0) {
                noSheet = true;
            } else {
                reinterpret_cast<void(__fastcall*)(uptr, int, int)>(exe + kRvaSetElementRate)(sheet, AsInt(e.arg[0]),
                                                                                              AsInt(e.arg[1]));
            }
        } else if (cls == CallClass::FxStartPos) {
            float place[4] = {FloatLo(e.arg[1]), FloatHi(e.arg[1]), FloatLo(e.arg[2]), 1.0f};
            const uptr fx = reinterpret_cast<uptr(__fastcall*)(uptr, u32, float*, u32, u32)>(exe + kEffectStartAt)(
                actor, LowWord(e.arg[0]), place, HighWord(e.arg[0]), HighWord(e.arg[2]));
            args[0] = fx != 0 ? HandleOf(fx) : 0;
        } else if (cls == CallClass::Belt) {
            const float way[4] = {FloatLo(e.arg[0]), FloatHi(e.arg[0]), FloatLo(e.arg[1]), 0.0f};
            std::memcpy(reinterpret_cast<void*>(exe + kRvaBelt), way, sizeof way);
        } else if (cls == CallClass::HitFlash) {
            const float place[3] = {FloatLo(e.arg[1]), FloatHi(e.arg[1]), FloatLo(e.arg[2])}, turn[2] = {FloatHi(e.arg[2]), FloatLo(e.arg[3])};
            HitFxMirrorEnemyFlash(actor, e.arg[0], place, turn);
        } else {
            scriptFn(args);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (rx.failed++ < 5)
            LogLine("world mirror: call %u/%u on %s failed (exception)", static_cast<unsigned>(e.tbl),
                static_cast<unsigned>(e.idx), ModelNameOf(actor));
        prize_guard::ReplayLeave(isDrop);
        return;
    }
    prize_guard::ReplayLeave(isDrop);
    if (noSheet) {
        ++rx.failed;
        return;
    }
    ++rx.applied;
    if (PartCallLogOn() && e.tbl == 1 && e.idx >= 52 && e.idx <= 54 && actor != 0) {
        // Data Xigbar's Break (491) is his own-list record for part 5, offered while his script holds that part
        // open (method_obj_enable_collision(self, 5), 1/52 -> +0x5A8 bit 5, about 0.25 s, then 1/54): every such replay
        // here is logged with the part words after it, to see that a friend's copy of him opens the window too.
        static int partLogs = 0;
        if (partLogs < 200) {
            ++partLogs;
            u32 on = 0, off = 0;
            __try {
                on = Peek<u32>(actor + 0x5A8);
                off = Peek<u32>(actor + 0x5AC);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
            LogLine("world mirror: part call %u/%u (part %u) ran on our %s: +0x5A8 now %08X, +0x5AC %08X",
                static_cast<unsigned>(e.tbl), static_cast<unsigned>(e.idx), static_cast<unsigned>(LowWord(e.arg[0])),
                ModelNameOf(actor), on, off);
        }
    }

    if (isDrop) {
        static int dropLogs = 0;
        const int freeAfter = DropPlacesFree();
        if (dropLogs++ < 60)
            LogLine("world mirror: the host's prize call %u/%u on our %s made %d prizes here (free places %d -> %d)",
                static_cast<unsigned>(e.tbl), static_cast<unsigned>(e.idx), ModelNameOf(actor), freeBefore - freeAfter,
                freeBefore, freeAfter);
    }
    if (cls == CallClass::FxEnd) {
        static int endLogs = 0;
        if (endLogs < 40) {
            ++endLogs;
            u32 flags = 0;
            __try {
                flags = Peek<u32>(ObjectOf(LowWord(args[0])) + kFxFlagsOff);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
            LogLine("world mirror: host's %u/%u ran on our effect 0x%08X, its flags now 0x%X",
                static_cast<unsigned>(e.tbl), static_cast<unsigned>(e.idx), LowWord(args[0]), flags);
        }
    }
    if (StartsEffect(cls) && e.ret != 0) PairStartedEffect(e, actor, LowWord(args[0]));
    if (cls == CallClass::Light && e.idx == 181) rx.lights[replay_rules::LightPlace(e.ret)] = LowWord(args[0]);
    if (rx.appliedLogs < 60) {
        ++rx.appliedLogs;
        LogLine("world mirror: ran the host's call %u/%u on our %s (args %llX %llX)", static_cast<unsigned>(e.tbl),
            static_cast<unsigned>(e.idx), actor ? ModelNameOf(actor) : "effect",
            static_cast<unsigned long long>(e.arg[0]), static_cast<unsigned long long>(e.arg[1]));
    }
}

void NoteRefused(int row, const WireEvent& e) {
    ForgetOlderPair(e);
    ++rx.refused;
    bool& logged = rx.refusedLogged[row >= 0 ? row : replay_rules::kCallTotal];
    if (logged) return;
    logged = true;
    LogLine("world mirror: refused the host's call %u/%u (args %llX %llX %llX %llX): not one our game may run for it",
        static_cast<unsigned>(e.tbl), static_cast<unsigned>(e.idx), static_cast<unsigned long long>(e.arg[0]),
        static_cast<unsigned long long>(e.arg[1]), static_cast<unsigned long long>(e.arg[2]),
        static_cast<unsigned long long>(e.arg[3]));
}

// A received event: run it now, or keep it until its enemy is bound / our effects are ready.
void AcceptEvent(const WireEvent& e) {
    const CallClass cls = Classify(e.tbl, e.idx);
    const bool special = cls == CallClass::Strike || cls == CallClass::Vacuum;
    if (!special && rx.heldCount < kHeldLen) {
        const bool modeWait = MustWaitForMode(e);
        if (MustWaitForBind(e) || modeWait || QueuedBehindStart(e, rx.heldCount)) {
            if (modeWait && rx.modeHeld++ < 10)
                LogLine("world mirror: the host's effect start %u/%u waits: our effects are in mode %u, not the field's",
                    static_cast<unsigned>(e.tbl), static_cast<unsigned>(e.idx), EffectsModeNow());
            rx.held[rx.heldCount].ev = e;
            rx.held[rx.heldCount].arrived = GetTickCount64();
            ++rx.heldCount;
            ++rx.heldTotal;
            return;
        }
    }
    ReplayEvent(e);
}

// A call in its turn: played, if our game may play it.
void PlayEvent(int row, WireEvent e) {
    if (replay_rules::CleanCall(row, e))
        AcceptEvent(e);
    else
        NoteRefused(row, e);
}

// Held events run as soon as nothing holds them any more, and in any case after a second.
void ReleaseHeldEvents() {
    const u64 now = GetTickCount64();
    int keep = 0;
    for (int i = 0; i < rx.heldCount; ++i) {
        const HeldEvent h = rx.held[i];
        const bool waiting = MustWaitForBind(h.ev) || MustWaitForMode(h.ev) || QueuedBehindStart(h.ev, keep);
        if (waiting && now - h.arrived < 1000) {
            rx.held[keep++] = h;
            continue;
        }
        if (!waiting) ++rx.heldRan;
        ReplayEvent(h.ev);
    }
    rx.heldCount = keep;
}

// Applies one state entry; true when a value was written.
bool WriteStateEntry(const WireState& st) {
    const uptr exe = GameBase();
    if (st.kind == kStActorRot) {
        const uptr bound = HostWorldBoundActor(st.net, st.inst);
        const uptr actor = bound != 0 ? bound : exe + st.key;
        if ((bound == 0 && !ActorListed(actor)) || ObjectIdOf(actor) != st.objectId || !HostWorldSkipsBrain(actor)) {
            ++rx.stNoActor;
            return false;
        }
        float rot[4];
        std::memcpy(rot, st.vec, sizeof rot);
        reinterpret_cast<void(__fastcall*)(uptr, float*)>(exe + kRvaSetActorRotation)(actor, rot);
        return true;
    }
    if (st.kind >= kStFxPos && st.kind <= kStFxColor) {
        const int slot = FindIndex(sh.effects, [&](const WatchedEffect& p) { return p.host == st.key; });
        if (st.key != 0 && st.objectId != 0 && (slot < 0 || sh.effects[slot].seq != st.objectId)) {
            if (slot < 0 || sh.effects[slot].seq < st.objectId) KeepEarlyState(st);    // else of an effect that is over
            return false;
        }
        if (slot < 0 || st.key == 0 || sh.effects[slot].part == 0 ||
            FxPartOf(sh.effects[slot].ours) != sh.effects[slot].part) {
            ++rx.stNoFx;
            return false;
        }
        const auto getField = reinterpret_cast<float*(__fastcall*)(uptr)>(exe + kRvaFxFieldGetter[st.kind]);
        float* field = getField(ObjectOf(sh.effects[slot].ours));
        if (field == nullptr) return false;
        std::memcpy(field, st.vec, sizeof st.vec);
        return true;
    }
    return false;
}

void ApplyWireSnapshot(const WireState& st) {
    __try {
        if (WriteStateEntry(st)) ++rx.stApplied;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (rx.failed++ < 5)
            LogLine("world mirror: the host's state %u failed here (exception)", static_cast<unsigned>(st.kind));
    }
}

// A state waits until the playback clock has reached the host time it was sent at, at most half a second.
void ApplyDueStates() {
    const u32 playbackMs = NetLinkPlaybackSenderMs();
    const u64 now = GetTickCount64();
    while (rx.pendHead != rx.pendTail) {
        const PendingState p = rx.pending[rx.pendHead];
        const bool due = static_cast<std::int32_t>(playbackMs - p.senderMs) >= 0 || now - p.arrived >= 500;
        if (!due) break;
        rx.pendHead = (rx.pendHead + 1) % kPendingLen;
        ApplyWireSnapshot(p.st);
    }
}

// ===== Per-frame diagnostics (both sides) =======================================================================
void CheckWatchedEffects(u64 now) {
    static int logged = 0;
    for (WatchedEffect& p : sh.effects) {
        if (p.ours == 0 || p.checks >= 2) continue;
        const u64 age = now - p.started;
        if (age < (p.checks == 0 ? 1000u : 5000u)) continue;
        ++p.checks;
        u32 flags = 0;
        uptr part = 0;
        __try {
            const uptr fx = ObjectOf(p.ours);
            flags = Peek<u32>(fx + kFxFlagsOff);
            part = Peek<uptr>(fx + kFxPartOff);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            flags = 0;
            part = 0;
        }
        if (logged < 80) {
            ++logged;
            const char* life = flags == kFreedMemoryFill ? "freed" : ((flags & kFxFlagKilled) ? "killed" : "alive");
            const char* which = part == p.part ? "same part" : (part ? "another part" : "no part");
            LogLine("world mirror: %s %s after %llu s: %s, %s, flags 0x%X", gIsHost ? "the host's" : "our", p.label,
                static_cast<unsigned long long>(age / 1000), life, which, flags);
        }
    }
}

void LogCounters() {
    if (gIsHost) {
        LogLine("world mirror: script calls sent so far %u (strikes on the copy %u, repeats left out %u), states sent %u",
            tx.events, tx.strikes, tx.repeats, tx.statesOut);
        return;
    }
    LogLine("world mirror: host calls run %u (%u on our enemy bound to the host's at another address), not for a bound "
        "enemy of ours %u, effect not known %u, our effect already gone %u (ended by itself, finished by the host's "
        "kill %u), failed %u; strikes on our Sora %u (failed %u); vacuums made %u, vacuum calls run %u; states set %u "
        "(no effect of ours %u, no actor %u); held for our copy's binding %u (bound in time %u); refused %u, no light of ours %u; calls that never came %u",
        rx.applied, rx.byNumber, rx.foreign, rx.noFx, rx.fxGone, rx.fxFinished, rx.failed, rx.strikes,
        rx.strikesFailed, rx.vacMade, rx.vacCalls, rx.stApplied, rx.stNoFx, rx.stNoActor, rx.heldTotal, rx.heldRan, rx.refused,
        rx.noLight, rx.inbox.Gaps());
}

// ===== Host: turning a reported script call into an event ======================================================
// Effect end / effect call. False: nothing to send.
bool BuildEffectCallEvent(WireEvent& e, CallClass cls, int table, int index, const u64* args) {
    const u32 handle = LowWord(args[0]);
    const int slot = HostFxSlot(handle);
    if (slot < 0 || handle == 0) return false;
    const uptr part = FxPartOf(handle);
    if (part != sh.effects[slot].part && (cls == CallClass::FxCall || part != 0)) return false;
    if (KillsEffect(table, index)) sh.effects[slot] = {};
    e.subject = handle;
    return true;
}

// The player whose Sora or copy this is; -1: nobody's.
int PlayerOfBody(uptr actor) {
    if (actor == 0) return -1;
    if (actor == Peek<uptr>(GameBase() + kListHead)) return static_cast<int>(NetLinkPlayerId());
    for (unsigned p = 0; p < kPartyPlayerCount; ++p)
        if (p != NetLinkPlayerId() && SummonSyncCopyOfPlayer(p) == actor) return static_cast<int>(p);
    return -1;
}

// The payload of a call whose class carries its own argument layout. False: nothing to send.
bool BuildPayload(WireEvent& e, CallClass cls, int index, const u64* args, int argc, u64 result, uptr exe) {
    if (cls == CallClass::Room || cls == CallClass::Mission) {
        e.nargs = static_cast<u8>(std::min(argc, 4));
        for (int i = 0; i < e.nargs; ++i) e.arg[i] = args[i];
    } else if (cls == CallClass::Shake) {
        if (argc < kShakeArgs) return false;
        e.nargs = 4;
        for (int i = 0; i < 4; ++i) e.arg[i] = Join64(LowWord(args[2 * i]), 2 * i + 1 < kShakeArgs ? LowWord(args[2 * i + 1]) : 0);
    } else if (cls == CallClass::Fog) {
        if (argc < 2 || ObjectOf(LowWord(args[0])) != exe + kRvaFog) return false;
        e.nargs = 1;
        e.arg[0] = args[1];
    } else if (cls == CallClass::Belt) {
        const uptr way = argc > 0 ? ObjectOf(LowWord(args[0])) : 0;
        if (way == 0) return false;
        e.nargs = 2;
        e.arg[0] = Join64(Peek<u32>(way), Peek<u32>(way + 4));
        e.arg[1] = Peek<u32>(way + 8);
    } else if (cls == CallClass::FxStartOther) {
        if (argc < 5) return false;
        const int player = PlayerOfBody(ActorFromArg(args[2]));
        if (player < 0) return false;
        e.nargs = 4;
        e.arg[0] = args[1];
        e.arg[1] = static_cast<u64>(player);
        e.arg[2] = args[3];
        e.arg[3] = args[4];
    } else if (cls == CallClass::DropAt) {
        if (argc < 2) return false;
        const uptr place = ObjectOf(LowWord(args[0]));
        u32 words[4];
        __try {
            for (int i = 0; i < 4; ++i) words[i] = Peek<u32>(place + 4 * i);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
        e.nargs = 4;
        e.arg[0] = Join64(words[0], words[1]);
        e.arg[1] = Join64(words[2], words[3]);
        e.arg[2] = args[1];
        e.arg[3] = argc >= 3 ? args[2] : 0;
    } else if (cls == CallClass::SheetRate) {
        if (argc < 3) return false;
        e.nargs = 2;
        e.arg[0] = args[1];
        e.arg[1] = args[2];
    } else if (cls == CallClass::Light) {
        const uptr light = ObjectOf(LowWord(index == 181 ? result : args[0]));
        // A light is a game object: the exe image (pools) or, if a factory puts it in a file, the moved heap. Not proven
        // which; so accept both and log the first few that are NOT in the image (that shows the class).
        u32 lightOff = 0;
        if (!heap_grow::WireOffset32(light, exe, heap_grow::kExeImageBytes, FileHeapStart(), FileHeapEnd(), lightOff))
            return false;
        static int outsideImage = 0;
        if (light >= exe + heap_grow::kExeImageBytes && outsideImage++ < 8)
            LogLine("world mirror: light %p is in the moved file heap (exe+0x%X), sent as an offset", reinterpret_cast<void*>(light),
                    lightOff);
        e.ret = lightOff;
        const bool shortForm = index == 181;
        e.nargs = shortForm ? 1 : static_cast<u8>(std::min(argc - 1, 4));
        if (shortForm)
            e.arg[0] = args[0];
        else
            for (int i = 0; i < e.nargs; ++i) e.arg[i] = args[1 + i];
    } else if (cls == CallClass::FxStartPos) {
        if (argc < 5) return false;
        const uptr place = ObjectOf(LowWord(args[2]));
        if (place == 0) return false;
        u32 xyz[3];
        __try {
            for (int i = 0; i < 3; ++i) xyz[i] = Peek<u32>(place + 4 * i);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return false;
        }
        e.nargs = 3;
        e.arg[0] = Join64(LowWord(args[1]), LowWord(args[3]));
        e.arg[1] = Join64(xyz[0], xyz[1]);
        e.arg[2] = Join64(xyz[2], LowWord(args[4]));
    }
    return true;
}

// Actor-bound calls. False: nothing to send. `sender` receives the actor (for the late network number).
bool BuildActorEvent(WireEvent& e, CallClass cls, int table, int index, const u64* args, int argc, u64 result,
                     uptr exe, uptr* sender) {
    uptr actor;
    if (cls == CallClass::Room || cls == CallClass::Light || cls == CallClass::DropAt || cls == CallClass::Mission || cls == CallClass::Shake ||
        cls == CallClass::Fog || cls == CallClass::Belt)
        actor = ScriptCensusScriptActor();
    else if (cls == CallClass::SheetRate)
        actor = SheetOwnerFromArg(args[0]);
    else
        actor = ActorFromArg(args[0]);
    if (actor == 0 || !HostRunsIt(actor)) return false;
    if ((cls == CallClass::Drop || cls == CallClass::DropAt) && !StillAlive(actor)) return false;
    if (cls == CallClass::Actor && IsThinnedRepeat(actor, table, index, args, argc)) {
        ++tx.repeats;
        return false;
    }
    e.subject = static_cast<u32>(actor - exe);
    e.objectId = ObjectIdOf(actor);
    u16 inst = 0;
    e.net = HostWorldNetIdOf(actor, &inst);
    e.inst = inst;
    *sender = actor;

    if (!BuildPayload(e, cls, index, args, argc, result, exe)) return false;

    if (StartsEffect(cls)) {
        e.ret = LowWord(result);
        if (e.ret != 0) NoteEffect(e.ret, e.ret, actor, AsInt(LowWord(args[1])), tx.nextSeq);    // the number this event gets
    }
    return true;
}

}  // namespace wm_detail

using namespace wm_detail;

// ===== Public entry points =========================================================================================
void EnemyReplaySetRole(bool host) {
    if (!gEnabled) return;
    gIsHost = host;
    gLastHostPacketMs = 0;
    std::memset(&tx, 0, sizeof tx);
    tx.nextSeq = 1;
    std::memset(&rx, 0, sizeof rx);
    std::memset(&sh, 0, sizeof sh);
}

void EnemyReplayInit(bool host) {
    gEnabled = true;
    EnemyReplaySetRole(host);
    LogLine("world mirror (one brain): %s",
        host ? "host: sending enemies' visible script calls" : "friend: bound enemies don't think; running the host's calls");
}

bool EnemyReplayFriendFollowsHost() {
    return gEnabled && !gIsHost && prize_sync::HostHeard(GetTickCount64(), gLastHostPacketMs);
}

bool EnemyReplayWants(int table, int index) {
    if (!gEnabled || !gIsHost) return false;
    return Classify(table, index) != CallClass::None || IsStrikeFamily(table, index);
}

void EnemyReplayOnTrap(int table, int index, const std::uint64_t* args, int argc, std::uint64_t result) {
    if (!gEnabled || !gIsHost) return;
    const CallClass cls = Classify(table, index);
    if (argc < 1 && cls != CallClass::Mission) return;
    if (IsStrikeFamily(table, index)) {
        HostAttackCall(index, args, argc, result);
        return;
    }
    if (cls == CallClass::Vacuum) {
        HostVacuumCall(index, args, argc, result);
        return;
    }
    if (cls == CallClass::State) {
        HostStateCall(table, index, args, argc);
        return;
    }

    const uptr exe = GameBase();
    WireEvent e;
    std::memset(&e, 0, sizeof e);
    e.tbl = static_cast<u8>(table);
    e.idx = static_cast<u16>(index);
    uptr sender = 0;

    if (cls == CallClass::FxEnd || cls == CallClass::FxCall) {
        if (!BuildEffectCallEvent(e, cls, table, index, args)) return;
        if (const int fx = HostFxSlot(e.subject); cls == CallClass::FxEnd && fx >= 0) sh.effects[fx].over = true;
    } else if (NamesActor(cls)) {
        if (!BuildActorEvent(e, cls, table, index, args, argc, result, exe, &sender)) return;
    } else {
        return;
    }

    const bool ownLayout = cls == CallClass::Room || cls == CallClass::Light || cls == CallClass::FxStartPos ||
                           cls == CallClass::DropAt || cls == CallClass::SheetRate || cls == CallClass::Mission || cls == CallClass::Shake ||
                           cls == CallClass::Fog || cls == CallClass::FxStartOther || cls == CallClass::Belt;
    if (!ownLayout) {
        e.nargs = static_cast<u8>(std::max(0, std::min(argc - 1, 4)));
        for (int i = 0; i < e.nargs; ++i) e.arg[i] = args[1 + i];
    }

    if (cls == CallClass::Drop || cls == CallClass::DropAt || cls == CallClass::SheetRate ||
        cls == CallClass::Mission || cls == CallClass::Shake || cls == CallClass::Fog || cls == CallClass::FxStartOther || IsBeltCall(e) || table == 2 || table == 5) {
        static int sentLogs = 0;
        if (sentLogs++ < 200)
            LogLine("world mirror: %s's call %u/%u sent to the friend's game (args %llX %llX)", ModelNameOf(sender),
                static_cast<unsigned>(table), static_cast<unsigned>(index), static_cast<unsigned long long>(e.arg[0]),
                static_cast<unsigned long long>(e.arg[1]));
    }
    e.seq = tx.nextSeq++;
    QueueEvent(e, sender);
    if (const int fx = StartsEffect(cls) && e.ret != 0 ? HostFxSlot(e.ret) : -1; fx >= 0) sh.effects[fx].start = e;
    if (IsBeltCall(e)) tx.belts[index - 158] = {e, sender, RoomNow(), GetTickCount64()};
    ++tx.events;
}

bool EnemyReplayRunsOne(uptr enemy, int first, int last, u64 sinceStartMs) {
    if (!gEnabled || !gIsHost) return false;
    for (int id = first; id <= last && id < static_cast<int>(std::size(sh.lastStart)); ++id)
        if (sh.lastStart[id].owner == enemy && GetTickCount64() - sh.lastStart[id].at < sinceStartMs) return true;
    for (const WatchedEffect& p : sh.effects)
        if (p.owner == enemy && p.id >= first && p.id <= last && StillRuns(p)) return true;
    return false;
}

void EnemyReplayHitFlash(std::uintptr_t enemy, std::uint64_t mask, const float place[3], const float turn[2]) {
    if (!gEnabled || !gIsHost || !HostRunsIt(enemy)) return;
    const auto two = [](float low, float high) { return static_cast<u64>(std::bit_cast<u32>(high)) << 32 | std::bit_cast<u32>(low); };
    WireEvent e{};
    e.tbl = replay_rules::kFlashTable;
    e.idx = replay_rules::kFlashIndex;
    e.subject = static_cast<u32>(enemy - GameBase());
    e.objectId = ObjectIdOf(enemy);
    u16 inst = 0;
    e.net = HostWorldNetIdOf(enemy, &inst);
    e.inst = inst;
    e.nargs = 4;
    e.arg[0] = mask;
    e.arg[1] = two(place[0], place[1]);
    e.arg[2] = two(place[2], turn[0]);
    e.arg[3] = two(turn[1], 0.0f);
    e.seq = tx.nextSeq++;
    QueueEvent(e, enemy);
    ++tx.events;
}

// The host's numbers start again: nothing kept by the old ones counts any more.
void ForgetHostsGame() {
    rx.inbox.Restart();
    rx.hostCopies = false;
    rx.running.tag = 0;
    for (WireState& s : rx.early) s = {};
    for (WireEvent& e : rx.missed) e = {};
    for (auto& x : rx.ends) x = {};
    for (WatchedEffect& p : sh.effects) {
        if (StillRuns(p)) LetEffectGo(p.ours);
        p = {};
    }
}

// The party link says player `id`'s game restarted. The enemy events come from the host only (player 0).
void EnemyReplayOnPeerRestart(unsigned id) {
    if (id == 0 && !gIsHost && gEnabled) ForgetHostsGame();
}

constexpr int kNotCopied = -1;    // it came the direct way

void TakeEvent(const WireEvent& e, int copyAgeMs) {
    const int row = replay_rules::Find(e.tbl, e.idx);
    const CallClass cls = Classify(e.tbl, e.idx);
    using replay_order::Way;
    const bool momentary = cls == CallClass::Strike || cls == CallClass::HitFlash || cls == CallClass::Shake ||
                           (e.tbl == 1 && (e.idx == 262 || e.idx == 318));    // a spoken line, a sound
    const bool late = copyAgeMs > (momentary ? replay_order::kFreshMs : replay_order::kStartOldMs) && (momentary || StartsEffect(cls));
    const Way way = late ? Way::TooLate : momentary ? Way::PassGaps : Way::InOrder;
    const bool copy = copyAgeMs != kNotCopied;
    if (!copy && rx.inbox.BeginsAnew(e.seq)) ForgetHostsGame();
    WireEvent first;
    if (rx.inbox.Full() && rx.inbox.Next(0, 0, first)) PlayEvent(replay_rules::Find(first.tbl, first.idx), first);
    const replay_order::Verdict v = rx.inbox.Put(e, e.seq, way, cls == CallClass::FxEnd, GetTickCount64(), copy);
    if (v == replay_order::Verdict::Late && StartsEffect(cls)) {
        if (!late) {
            if (!StartIsPast(e)) {
                ++rx.startedLate;
                PlayEvent(row, e);
            }
        } else {
            rx.missed[rx.missedNext] = e;
            rx.missedNext = (rx.missedNext + 1) % static_cast<int>(std::size(rx.missed));
        }
    }
    if (v == replay_order::Verdict::Play) PlayEvent(row, e);
}

void EnemyReplayOnRunning(const char* buf, int n) {
    constexpr int kHead = static_cast<int>(offsetof(RunningPacket, effects));
    if (!gEnabled || gIsHost || n < kHead || n > static_cast<int>(sizeof(RunningPacket))) return;
    RunningPacket pk;
    std::memcpy(&pk, buf, n);
    if (pk.rev != kEventsRev || pk.build != NetLinkBuild() || n != kHead + static_cast<int>(pk.count * sizeof pk.effects[0])) return;
    if (rx.running.tag != 0 && pk.seq < rx.running.seq) return;    // an older one, overtaken
    rx.running = pk;
    rx.runningAt = GetTickCount64();
}

void EnemyReplayOnCopy(const char* buf, int n) {
    if (!gEnabled || gIsHost || n < static_cast<int>(sizeof(CopyHeader))) return;
    CopyHeader head;
    std::memcpy(&head, buf, sizeof head);
    if (head.rev != kEventsRev || head.build != NetLinkBuild()) return;
    if (n != static_cast<int>(sizeof(CopyHeader) + head.count * sizeof(WireEvent))) return;
    rx.hostCopies = true;
    const int age = std::max(0, static_cast<int>(NetLinkPlaybackSenderMs() - head.senderMs));
    for (int i = 0; i < head.count; ++i) {
        WireEvent e;
        std::memcpy(&e, buf + sizeof(CopyHeader) + i * sizeof(WireEvent), sizeof e);
        TakeEvent(e, age);
    }
}

void EnemyReplayOnPacket(const char* buf, int n) {
    if (!gEnabled || gIsHost || n < static_cast<int>(sizeof(EventsHeader))) return;
    EventsHeader head;
    std::memcpy(&head, buf, sizeof head);
    if (head.rev != kEventsRev || head.build != NetLinkBuild()) return;
    if (n != static_cast<int>(sizeof(EventsHeader) + head.count * sizeof(WireEvent))) return;
    gLastHostPacketMs = GetTickCount64();
    for (int i = 0; i < head.count; ++i) {
        WireEvent e;
        std::memcpy(&e, buf + sizeof(EventsHeader) + i * sizeof(WireEvent), sizeof e);
        TakeEvent(e, kNotCopied);
    }
}

void EnemyReplayOnStatePacket(const char* buf, int n) {
    if (!gEnabled || gIsHost || n < static_cast<int>(sizeof(StatesHeader))) return;
    StatesHeader head;
    std::memcpy(&head, buf, sizeof head);
    if (head.rev != kStatesRev || head.build != NetLinkBuild()) return;
    if (n != static_cast<int>(sizeof(StatesHeader) + head.count * sizeof(WireState))) return;
    const u64 now = GetTickCount64();
    gLastHostPacketMs = now;
    for (int i = 0; i < head.count; ++i) {
        PendingState& p = rx.pending[rx.pendTail];
        p.senderMs = head.senderMs;
        p.arrived = now;
        std::memcpy(&p.st, buf + sizeof(StatesHeader) + i * sizeof(WireState), sizeof(WireState));
        float sent[4];
        std::memcpy(sent, p.st.vec, sizeof sent);
        if (!replay_rules::CleanVector(p.st.vec, p.st.kind != kStFxColor)) {
            if (++rx.refused <= 5)
                LogLine("world mirror: a state of the host's is left out: kind %u, %g %g %g %g", p.st.kind, sent[0], sent[1], sent[2], sent[3]);
            continue;
        }
        rx.pendTail = (rx.pendTail + 1) % kPendingLen;
        if (rx.pendTail == rx.pendHead) rx.pendHead = (rx.pendHead + 1) % kPendingLen;
    }
}

void EnemyReplayFrame() {
    if (!gEnabled) return;
    ++sh.frame;
    if (gIsHost) {
        TellBeltsAgain(GetTickCount64());
        SendQueuedEvents();
        SendQueuedStates();
        TellWhoWasBehind();
    } else {
        ReleaseHeldEvents();
        WireEvent e;
        while (rx.inbox.Next(GetTickCount64(), rx.hostCopies ? replay_order::kWaitMs : 0, e)) PlayEvent(replay_rules::Find(e.tbl, e.idx), e);
        ApplyRunningList();
        ApplyDueStates();
    }
    const u64 now = GetTickCount64();
    CheckWatchedEffects(now);
    if (now - sh.statsAt >= 10000) {
        sh.statsAt = now;
        LogCounters();
    }
}

}  // namespace kh2coop
