// Script-call hooks and the optional diagnostic logs around them.
//
// Parts of this module:
//  * Log output: the host logs the calls that never reach the friend; off unless asked for: an actor census
//    (KH2COOP_CENSUS) and a line per script call plus a count table every ten seconds (KH2COOP_TRAP_LOG).
//  * One thunk per script call, installed at start-up whatever the settings say. With co-op off a thunk only
//    forwards to the game's function. With co-op on it lets the sync modules hold a call, patches the result
//    of a call that would crash, and reports the call to the world mirror.
//  * A few lookups for other modules: the game's own function behind a call, a call's name, the actor whose
//    script is running, and the actor whose script created an object.
// Nothing is sent over the network from here.

#include <windows.h>
#include <intrin.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <bit>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <utility>

#include "avatar_link.hpp"
#include "capture_guard.hpp"
#include "common.hpp"
#include "effect_kill_guard.hpp"
#include "freed_actor_rules.hpp"
#include "sheet_call_rules.hpp"
#include "motion_mirror.hpp"
#include "form_look.hpp"
#include "puppet.hpp"
#include "grab_sync.hpp"
#include "aggro.hpp"
#include "party_players.hpp"
#include "mission_sync.hpp"
#include "shared_move.hpp"
#include "spawn_sync.hpp"
#include "reaction_sync.hpp"
#include "ride_twin.hpp"
#include "riku_hold.hpp"
#include "world_census.hpp"
#include "world_mirror.hpp"
#include "world_sync.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

using Byte = std::uint8_t;
using Word = std::uint16_t;
using Dword = std::uint32_t;
using Qword = std::uint64_t;
using Addr = std::uintptr_t;

// ---------------------------------------------------------------------------------------------
// Addresses inside the game
// ---------------------------------------------------------------------------------------------

// Offsets from the exe image base: data.
namespace rva {
constexpr Addr kNow = static_cast<Addr>(::kh2coop::offsets::kNow);         // byte world, byte room
constexpr Addr kInField = static_cast<Addr>(::kh2coop::offsets::kInField);        // byte, non-zero while in a field
constexpr Addr kListHead = static_cast<Addr>(::kh2coop::offsets::kListHead);   // first actor in the live list
constexpr Addr HandleBaseTable = 0x2B0D720; // 64 base pointers, indexed by handle bits 25..30
constexpr Addr TrapTableArray = 0x753490;   // 12 pointers, one per script call table
constexpr Addr kScriptThread = static_cast<Addr>(::kh2coop::offsets::kScriptThread);   // the script thread being executed
constexpr Addr kWorldModeWord = static_cast<Addr>(::kh2coop::offsets::kWorldModeWord);
constexpr Addr StarWordB = 0x2A23598;

// Offsets from the exe image base: functions.
constexpr Addr kFactory = static_cast<Addr>(::kh2coop::offsets::kFactory);
constexpr Addr kPlayerProtected = static_cast<Addr>(::kh2coop::offsets::kPlayerProtected);
constexpr Addr kProtectedFlags = static_cast<Addr>(::kh2coop::offsets::kProtectedFlags);
}  // namespace rva

// Field offsets inside an actor.
namespace off {
constexpr Addr NextLink = 0xA90;
constexpr Addr ObjectRow = 0x918;
constexpr Addr SpawnRecord = 0x9F0;
constexpr Addr Team = static_cast<Addr>(::kh2coop::actor_field::kTeam);
constexpr Addr Motion = 0x180;
constexpr Addr MotionBank = 0x2B8;
constexpr Addr Stats = 0x5C0;
constexpr Addr ThreadCount = 0x5B8;
constexpr Addr Position = 0x670;
constexpr Addr Flags120 = 0x120;
constexpr Addr Flags9B8 = 0x9B8;
constexpr Addr Fade = 0xA08;
}  // namespace off

constexpr std::size_t kSnapshotBytes = 0xD50;  // how much of an actor is copied to see what a call changed
constexpr int kListWalkLimit = 512;            // longest actor list we will follow

// The upper 32 bits of a script argument say what the lower 32 bits are.
namespace tag {
constexpr Dword Int = 0x544E4940;
constexpr Dword Float = 0x544C4640;
constexpr Dword Address = 0x52444140;
}  // namespace tag

using ScriptCallFn = void(__fastcall*)(Qword* args);

// One row of the call table: name first, then where the game keeps it.
struct TrapEntry {
    const char* callName;
    Byte table;
    Word index;
    Dword flags;  // low 16 bits: argument count; bit 30: the call returns a value
};

#define TRAP_ROW(name_, table_, index_, flags_) {name_, table_, index_, flags_},
const TrapEntry kTraps[] = {
#include "trap_names.inc"
};
#undef TRAP_ROW
constexpr int kTrapSlots = static_cast<int>(std::size(kTraps));

constexpr Dword kReturnsValueBit = 0x40000000;
constexpr Dword kArgCountMask = 0xFFFF;

// ---------------------------------------------------------------------------------------------
// Module state
// ---------------------------------------------------------------------------------------------
bool g_censusOn = false;
bool g_trapLogOn = false;
bool g_starLogOn = false;

// The game's own functions, reached through our hooks.
Addr(__fastcall* g_origFactory)(Dword, const float*, float) = nullptr;

Qword g_tick = 0;               // frames counted while a research log is on
Dword g_curRoom = 0xFFFF;       // world << 8 | room
Dword g_roomEpoch = 1;          // bumped every time the room changes
bool g_prevInField = false;
Qword g_nextFullDump = 0;

// Actors seen by the census so far in this room.
struct SeenActor {
    Addr actor;
    Dword objId;
    Qword firstTick;
    Qword lastTick;
    char model[16];
};
constexpr int kSeenCapacity = 300;
SeenActor g_seenActors[kSeenCapacity];
int g_seenTotal = 0;

// Recent actors created by the factory, newest overwrites oldest.
struct MadeRecord {
    Addr actor;
    Dword objId;
    int trapIdx;  // -1 when game code (not a script call) made it
    Addr scriptOwner;
    char chain[100];
};
constexpr unsigned kMadeCapacity = 64;
MadeRecord g_madeRing[kMadeCapacity];
unsigned g_madeCursor = 0;

// Which script actor made which object (kept for other modules).
struct OwnerRecord {
    Addr actor;
    Dword objId;
    Addr owner;
};
constexpr unsigned kOwnerCapacity = 128;
OwnerRecord g_ownerRing[kOwnerCapacity];
unsigned g_ownerCursor = 0;

// Per script call bookkeeping.
struct TrapStats {
    void* real;
    Dword count;
    Dword epoch;
    Dword linesThisRoom;
    Dword diffsThisRoom;
    Dword repeatRun;
    Qword lastHash;
    bool quiet;
    bool makes;
    bool unsentSkip;
};
TrapStats g_trapStats[kTrapSlots];

// The calls currently running on the game thread (they can nest).
constexpr int kMaxNesting = 8;
struct ActiveCall {
    int trapIdx;
    Qword* args;
};
int g_nesting = 0;
ActiveCall g_active[kMaxNesting];
DWORD g_activeThread = 0;

ULONGLONG g_countsAt = 0;
Dword g_unsentLineTotal = 0;
Dword g_deadCaptureTotal = 0;


// ---------------------------------------------------------------------------------------------
// Reading game memory
// ---------------------------------------------------------------------------------------------
template <class T>
T Peek(Addr address) {
    const volatile T* source = reinterpret_cast<const volatile T*>(address);
    return *source;
}

// Runs fn under a structured exception handler. False if it faulted (fn may have done part of its work).
template <class Fn>
bool RunGuarded(Fn&& fn) {
    __try {
        fn();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

bool TryCopy(void* dst, const void* src, std::size_t count) {
    return RunGuarded([&] { std::memcpy(dst, src, count); });
}

// Appends formatted text at out[n] and advances n by what snprintf reported.
void AppendF(char* out, std::size_t cap, std::size_t& n, const char* fmt, ...) {
    va_list va;
    va_start(va, fmt);
    n += std::vsnprintf(out + n, cap - n, fmt, va);
    va_end(va);
}

bool IsExeAddress(Addr value) {
    const Addr base = GameBase();
    return value > base && value < base + 0x3000000;
}

// Turns an object handle into a pointer; zero when the handle is not valid.
Addr ResolveHandle(Dword handle) {
    if ((handle & 0x80000000u) == 0) return 0;
    const Qword base = Peek<Qword>(GameBase() + rva::HandleBaseTable + 8 * ((handle >> 25) & 0x3F));
    if (base == 0 || base == ~0ull) return 0;
    return static_cast<Addr>(base | (handle & 0x1FFFFFFu));
}

Addr PlayerActor() {
    Addr result = 0;
    if (!RunGuarded([&] { result = Peek<Addr>(GameBase() + rva::kListHead); })) return 0;
    return result;
}

Addr RunningScriptActor() {
    Addr result = 0;
    const bool ok = RunGuarded([&] {
        const Addr thread = Peek<Addr>(GameBase() + rva::kScriptThread);
        if (thread) result = Peek<Addr>(thread + 0x60);
    });
    return ok ? result : 0;
}

int RunningScriptPc() {
    int result = -1;
    const bool ok = RunGuarded([&] {
        const Addr thread = Peek<Addr>(GameBase() + rva::kScriptThread);
        if (thread) result = Peek<int>(thread + 8);
    });
    return ok ? result : -1;
}

bool IsLiveActor(Addr candidate) {
    if (!candidate) return false;
    bool found = false;
    RunGuarded([&] {
        Addr node = Peek<Addr>(GameBase() + rva::kListHead);
        for (int steps = 0; node && steps < kListWalkLimit; ++steps) {
            if (node == candidate) {
                found = true;
                return;
            }
            node = ResolveHandle(Peek<Dword>(node + off::NextLink));
        }
    });
    return found;
}

// Some objects point back at their actor through the handle stored at +4.
Addr BackLinkOf(Addr object) {
    Addr result = 0;
    const bool ok = RunGuarded([&] { result = ResolveHandle(Peek<Dword>(object + 4)); });
    return ok ? result : 0;
}

// The live actor a script argument refers to, or 0.
Addr ActorFromArg(Qword arg) {
    if (static_cast<Dword>(arg >> 32) != tag::Address) return 0;
    const Addr direct = ResolveHandle(static_cast<Dword>(arg));
    if (IsLiveActor(direct)) return direct;
    if (!direct) return 0;
    const Addr viaLink = BackLinkOf(direct);
    return IsLiveActor(viaLink) ? viaLink : 0;
}

struct ActorFacts {
    Dword objId;
    Byte type;
    char modelName[24];
    Word serial;
};

void ReadActorFacts(Addr actor, ActorFacts& facts) {
    std::memset(&facts, 0, sizeof(facts));
    facts.modelName[0] = '?';
    RunGuarded([&] {
        const Addr row = Peek<Addr>(actor + off::ObjectRow);
        if (IsExeAddress(row)) {
            facts.objId = Peek<Dword>(row);
            facts.type = Peek<Byte>(row + 4);
            std::memcpy(facts.modelName, reinterpret_cast<const void*>(row + 8), 23);
            facts.modelName[23] = 0;
        }
        const Addr spawn = Peek<Addr>(actor + off::SpawnRecord);
        if (spawn) facts.serial = Peek<Word>(spawn + 0x1E);
    });
}

// "model#ABCDEF" (the low 24 bits of the address) or "-" for no actor.
void ActorLabel(Addr actor, char* out, std::size_t cap) {
    if (!actor) {
        std::snprintf(out, cap, "-");
        return;
    }
    ActorFacts facts;
    ReadActorFacts(actor, facts);
    std::snprintf(out, cap, "%s#%llX", facts.modelName, static_cast<unsigned long long>(actor & 0xFFFFFF));
}

// The room as world << 8 | room, read straight from the game.
Dword RoomFromGame() {
    const Addr pair = GameBase() + rva::kNow;
    return (static_cast<Dword>(Peek<Byte>(pair)) << 8) | Peek<Byte>(pair + 1);
}

// Prefix for an address printed either relative to the exe or as is.
const char* ExePrefix(bool inExe) {
    return inExe ? "exe+" : "";
}

unsigned long long RelativeToExe(Addr value, bool inExe) {
    return static_cast<unsigned long long>(inExe ? value - GameBase() : value);
}

// ---------------------------------------------------------------------------------------------
// Printing script arguments
// ---------------------------------------------------------------------------------------------
int AddressArgText(Dword low, char* out, int cap) {
    const Addr target = ResolveHandle(low);
    if (target == 0) return std::snprintf(out, cap, "adr 0x%X", low);
    if (IsExeAddress(target))
        return std::snprintf(out, cap, "exe+0x%llX", static_cast<unsigned long long>(target - GameBase()));
    return std::snprintf(out, cap, "adr 0x%llX", static_cast<unsigned long long>(target));
}

// Writes one argument into out and returns the number of characters stored (never more than cap - 1).
int ArgText(Qword value, char* out, int cap) {
    if (cap <= 0) return 0;
    const Dword high = static_cast<Dword>(value >> 32);
    const Dword low = static_cast<Dword>(value);
    int written;
    if (high == tag::Int) {
        written = std::snprintf(out, cap, "%d", static_cast<int>(low));
    } else if (high == tag::Float) {
        written = std::snprintf(out, cap, "%.4g", static_cast<double>(std::bit_cast<float>(low)));
    } else if (high == tag::Address) {
        const Addr actor = ActorFromArg(value);
        if (!actor) {
            written = AddressArgText(low, out, cap);
        } else {
            char label[64];
            ActorLabel(actor, label, sizeof(label));
            written = std::snprintf(out, cap, "%s", label);
        }
    } else {
        written = std::snprintf(out, cap, "0x%llX", static_cast<unsigned long long>(value));
    }
    return std::clamp(written, 0, cap - 1);
}

// "a, b, c" for the first count arguments.
void ArgsToText(const Qword* args, int count, char* out, int cap) {
    int used = 0;
    out[0] = 0;
    int i = 0;
    while (i < count && used < cap - 2) {
        if (i != 0) {
            out[used] = ',';
            out[used + 1] = ' ';
            used += 2;
            out[used] = 0;
        }
        used += ArgText(args[i], out + used, cap - used);
        ++i;
    }
}

// ---------------------------------------------------------------------------------------------
// Classifying script calls
// ---------------------------------------------------------------------------------------------
int TrapSlot(int table, int index) {
    for (int slot = 0; slot < kTrapSlots; ++slot) {
        if (kTraps[slot].table == table && kTraps[slot].index == index) return slot;
    }
    return -1;
}

bool HasAnyPrefix(const char* text, const char* const* prefixes, std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) {
        if (std::strncmp(text, prefixes[i], std::strlen(prefixes[i])) == 0) return true;
    }
    return false;
}

// Calls too frequent or too uninteresting to log line by line (math and printing helpers).
bool IsNoisyCall(const char* name) {
    static const char* const prefixes[] = {
        "trap_vector", "trap_abs",   "trap_frametime", "trap_puti", "trap_putf", "trap_puts",
        "trap_stput",  "trap_sqrt",  "trap_sin",       "trap_cos",  "trap_atan",
    };
    return HasAnyPrefix(name, prefixes, std::size(prefixes));
}

// Calls that create something (an object, an effect, a thread).
bool IsCreatingCall(const char* name) {
    static const char* const parts[] = {"_start", "_appear", "_new", "_alloc", "_dup"};
    for (const char* part : parts) {
        if (std::strstr(name, part)) return true;
    }
    return false;
}

// True when the unsent-call log should ignore this call.
bool UnsentLogIgnores(int table, int index, const char* name, bool noisy, bool creating, bool returnsValue) {
    if (noisy) return true;
    if (returnsValue && !creating) return true;
    static const char* const prefixes[] = {
        "trap_act_",
        "trap_obj_act_",
        "trap_obj_set_act_table",
        "trap_attack_",
        "trap_target_",
        "trap_memory_",
        "method_vector_",
        "trap_vector",
        "trap_obj_wish_dir",
        "trap_obj_set_movement",
        "trap_obj_search",
        "trap_obj_set_pos",
        "trap_obj_move_request",
        "trap_sysobj_motion_",
        "trap_obj_motion_",
        "trap_magic_start_thread",
        "trap_teamwork_",
        "trap_obj_set_dir",
        "trap_obj_fly",
        "trap_obj_set_unit_arg",
        "trap_thread_",
        "trap_sysobj_appear",
        "trap_obj_dead",
        "trap_obj_leave",
    };
    if (HasAnyPrefix(name, prefixes, std::size(prefixes))) return true;
    if (MissionShareCovers(table, index)) return true;
    static const std::pair<int, int> ignoredPairs[] = {{1, 165}, {1, 237}, {1, 29}, {1, 112},
                                                       {1, 153}, {1, 164}, {1, 179}, {0, 31},  {0, 32}};
    for (const auto& pair : ignoredPairs) {
        if (table == pair.first && index == pair.second) return true;
    }
    return false;
}

// ---------------------------------------------------------------------------------------------
// Census
// ---------------------------------------------------------------------------------------------

// The newest creation record for this actor and object id, if still in the ring.
const MadeRecord* LatestMadeRecord(Addr actor, Dword objId) {
    const unsigned stored = std::min(g_madeCursor, kMadeCapacity);
    for (unsigned age = 0; age < stored; ++age) {
        const MadeRecord& rec = g_madeRing[(g_madeCursor - 1 - age) % kMadeCapacity];
        if (rec.actor != actor) continue;
        if ((rec.objId & 0xFFFF) == (objId & 0xFFFF)) return &rec;
    }
    return nullptr;
}

// Raw values read for one census line.
struct ActorSnapshot {
    Dword team;
    int hp;
    float pos[3];
    int motion;
    bool hasBank;
    Dword threads, f120, f9b8;
    float fade;
    Addr cls;
    int selfLinked;
};

bool ReadSnapshot(Addr actor, ActorSnapshot& s) {
    return RunGuarded([&] {
        s.team = Peek<Dword>(actor + off::Team);
        const Addr stats = Peek<Addr>(actor + off::Stats);
        s.hp = stats ? Peek<int>(stats) : -1;
        for (int axis = 0; axis < 3; ++axis) s.pos[axis] = Peek<float>(actor + off::Position + 4 * axis);
        s.motion = Peek<int>(actor + off::Motion);
        s.hasBank = Peek<Addr>(actor + off::MotionBank) != 0;
        s.threads = Peek<Dword>(actor + off::ThreadCount);
        s.f120 = Peek<Dword>(actor + off::Flags120);
        s.f9b8 = Peek<Dword>(actor + off::Flags9B8);
        s.fade = Peek<float>(actor + off::Fade);
        s.cls = ResolveHandle(Peek<Dword>(actor));
        s.selfLinked = (ResolveHandle(Peek<Dword>(actor + 4)) == actor) ? 1 : 0;
    });
}

// Adds " | spawn serial ..." or the creation story to a census line.
void AppendOrigin(char* dst, int room, Addr actor, const ActorFacts& facts) {
    if (facts.serial != 0) {
        std::snprintf(dst, room, " | spawn serial %u", static_cast<unsigned>(facts.serial));
        return;
    }
    const MadeRecord* rec = LatestMadeRecord(actor, facts.objId);
    if (!rec) {
        std::snprintf(dst, room, " | no spawn record");
    } else if (rec->trapIdx >= 0) {
        char ownerLabel[64];
        ActorLabel(rec->scriptOwner, ownerLabel, sizeof(ownerLabel));
        std::snprintf(dst, room, " | made by %s of %s", kTraps[rec->trapIdx].callName, ownerLabel);
    } else {
        std::snprintf(dst, room, " | made by %s", rec->chain);
    }
}

void DescribeActor(Addr actor, char* out, int cap) {
    ActorFacts facts;
    ReadActorFacts(actor, facts);
    int used = std::snprintf(out, cap, "%s#%llX obj 0x%X t%u", facts.modelName,
                             static_cast<unsigned long long>(actor & 0xFFFFFF), facts.objId,
                             static_cast<unsigned>(facts.type));
    if (used < 0 || used >= cap) return;
    ActorSnapshot snap;
    if (!ReadSnapshot(actor, snap)) {
        std::snprintf(out + used, cap - used, " (not readable)");
        return;
    }
    const bool clsInExe = IsExeAddress(snap.cls);
    const int extra = std::snprintf(
        out + used, cap - used,
        " team %u hp %d pos (%.0f %.0f %.0f) mot %d%s thr %u f120 0x%X 9b8 0x%X fade %.2f cls %s0x%llX self4 %d",
        snap.team, snap.hp, static_cast<double>(snap.pos[0]), static_cast<double>(snap.pos[1]),
        static_cast<double>(snap.pos[2]), snap.motion, snap.hasBank ? " (bank)" : "", snap.threads, snap.f120,
        snap.f9b8, static_cast<double>(snap.fade), ExePrefix(clsInExe), RelativeToExe(snap.cls, clsInExe),
        snap.selfLinked);
    if (extra < 0) return;
    used += extra;
    if (used >= cap - 8) return;
    AppendOrigin(out + used, cap - used, actor, facts);
}

// Copies the live actor list into out. False if reading it faulted part way.
bool CollectActors(Addr* out, int& count) {
    count = 0;
    return RunGuarded([&] {
        Addr node = Peek<Addr>(GameBase() + rva::kListHead);
        while (node && count < kListWalkLimit) {
            out[count] = node;
            ++count;
            node = ResolveHandle(Peek<Dword>(node + off::NextLink));
        }
    });
}

// Tracks room and field changes; called every frame a research log is on.
bool TrackRoomChange() {
    const Dword room = RoomFromGame();
    const bool inField = Peek<Byte>(GameBase() + rva::kInField) != 0;
    if (room != g_curRoom || (inField && !g_prevInField)) {
        g_curRoom = room;
        ++g_roomEpoch;
        g_seenTotal = 0;
        g_nextFullDump = g_tick + 60;
    }
    g_prevInField = inField;
    return inField;
}

int FindSeen(Addr actor, Dword objId) {
    for (int i = 0; i < g_seenTotal; ++i) {
        if (g_seenActors[i].actor == actor && g_seenActors[i].objId == objId) return i;
    }
    return -1;
}

void RememberSeen(Addr actor, const ActorFacts& facts) {
    SeenActor& entry = g_seenActors[g_seenTotal++];
    entry.actor = actor;
    entry.objId = facts.objId;
    entry.firstTick = entry.lastTick = g_tick;
    std::memset(entry.model, 0, sizeof(entry.model));
    std::memcpy(entry.model, facts.modelName, 15);
}

// Reports and drops every remembered actor that was not in this frame's list.
void ForgetMissing() {
    int i = 0;
    while (i < g_seenTotal) {
        const SeenActor& entry = g_seenActors[i];
        if (entry.lastTick == g_tick) {
            ++i;
            continue;
        }
        LogLine("census: - %s#%llX obj 0x%X (was there %.1f s)", entry.model,
            static_cast<unsigned long long>(entry.actor & 0xFFFFFF), entry.objId,
            static_cast<double>(g_tick - entry.firstTick) / 60.0);
        --g_seenTotal;
        g_seenActors[i] = g_seenActors[g_seenTotal];
    }
}

void CensusTick() {
    const bool inField = TrackRoomChange();
    if (!g_censusOn || !inField || g_tick % 15 != 0) return;

    const bool fullDump = g_tick >= g_nextFullDump;
    const bool firstPass = g_seenTotal == 0;
    if (fullDump) {
        g_nextFullDump = g_tick + 600;
        LogLine("census: room 0x%02X/0x%02X, frame %llu, the actor list:", g_curRoom >> 8, g_curRoom & 0xFF,
            static_cast<unsigned long long>(g_tick));
    }

    Addr actors[kListWalkLimit];
    int actorCount = 0;
    const bool walked = CollectActors(actors, actorCount);
    char lineText[400];
    for (int i = 0; i < actorCount; ++i) {
        const Addr actor = actors[i];
        ActorFacts facts;
        ReadActorFacts(actor, facts);
        const int known = FindSeen(actor, facts.objId);
        if (known >= 0) {
            g_seenActors[known].lastTick = g_tick;
        } else if (g_seenTotal < kSeenCapacity) {
            RememberSeen(actor, facts);
            if (!firstPass && !fullDump) {
                DescribeActor(actor, lineText, sizeof(lineText));
                LogLine("census: + %s", lineText);
            }
        }
        if (fullDump) {
            DescribeActor(actor, lineText, sizeof(lineText));
            LogLine("census:   %s", lineText);
        }
    }
    if (!walked) {
        LogLine("census: the actor list changed while read; next time");
        return;
    }
    ForgetMissing();
    if (fullDump) LogLine("census: %d actors", actorCount);
}

// Slot of the script call running right now, or -1.
int ActiveTrapSlot() {
    if (g_nesting >= 1 && g_nesting <= kMaxNesting) return g_active[g_nesting - 1].trapIdx;
    return -1;
}

// ---------------------------------------------------------------------------------------------
// Hooks: actor factory
// ---------------------------------------------------------------------------------------------

// Remembers that the running script created this actor (re-uses the slot if the actor is already known).
void RecordScriptOwner(Addr actor, Dword objId) {
    const Addr owner = RunningScriptActor();
    int slot = -1;
    const unsigned stored = std::min(g_ownerCursor, kOwnerCapacity);
    for (unsigned i = 0; i < stored; ++i) {
        if (g_ownerRing[i].actor == actor) slot = static_cast<int>(i);
    }
    if (slot < 0) {
        slot = static_cast<int>(g_ownerCursor % kOwnerCapacity);
        ++g_ownerCursor;
    }
    g_ownerRing[slot] = {actor, objId, owner};
    HostWorldScriptMade(actor, owner);
}

void LogMadeActor(Addr actor, Dword objId, int trapSlot, const float* pos, MadeRecord& rec) {
    float p[3] = {0, 0, 0};
    if (pos) TryCopy(p, pos, sizeof(p));
    char who[64], ownerLabel[64];
    ActorLabel(actor, who, sizeof(who));
    ActorLabel(rec.scriptOwner, ownerLabel, sizeof(ownerLabel));
    const bool fromScript = trapSlot >= 0;
    LogLine("census: made %s (object 0x%X) at (%.0f, %.0f, %.0f) %s%s%s%s, from %s, frame %llu", who, objId,
        static_cast<double>(p[0]), static_cast<double>(p[1]), static_cast<double>(p[2]),
        fromScript ? "by script call " : "by game code", fromScript ? kTraps[trapSlot].callName : "",
        fromScript ? " of " : "", fromScript ? ownerLabel : "", rec.chain, static_cast<unsigned long long>(g_tick));
}

Addr __fastcall OnObjectFactory(Dword objId, const float* pos, float yaw) {
    // The friend's own crowd spawners make nothing while the host's crowd comes over as copies (spawn_sync.cpp).
    if (SpawnShareHoldsCrowdMake(reinterpret_cast<Addr>(_ReturnAddress()) - GameBase())) return 0;
    const Addr actor = g_origFactory(objId, pos, yaw);
    const int trapSlot = ActiveTrapSlot();
    if (actor && trapSlot >= 0) RecordScriptOwner(actor, objId);
    if (!g_censusOn) return actor;

    MadeRecord& rec = g_madeRing[g_madeCursor % kMadeCapacity];
    ++g_madeCursor;
    rec.actor = actor;
    rec.objId = objId;
    rec.trapIdx = trapSlot;
    rec.scriptOwner = trapSlot >= 0 ? RunningScriptActor() : 0;
    CallStackText(rec.chain, sizeof(rec.chain), 0);
    LogMadeActor(actor, objId, trapSlot, pos, rec);
    return actor;
}

// ---------------------------------------------------------------------------------------------
// Script call thunks
// ---------------------------------------------------------------------------------------------

// For trap 1/29 (motion capture): true while both actors it names still exist.
bool CaptureEndsAlive(const Qword* args) {
    bool alive = true;
    Addr ends[2] = {0, 0};
    const bool ok = RunGuarded([&] {
        for (int i = 0; i < 2 && alive; ++i) {
            const Addr actor = ResolveHandle(static_cast<Dword>(args[i]));
            ends[i] = actor ? ResolveHandle(Peek<Dword>(actor + 4)) : 0;
            if (!ends[i]) alive = false;
        }
    });
    if (!(ok && alive)) return false;
    // A handle that resolves does not mean the actor is alive (handles have no generation): a freed victim holds the
    // 0xEFACCAFE fill, which faults the game's capture routine (exe+0x3C70DF). Check both actors.
    return CaptureActorLive(ends[0], "script grabber") && CaptureActorLive(ends[1], "script victim");
}

// Calls the game's function between two copies of the actor.
bool CallBetweenSnapshots(ScriptCallFn fn, Qword* args, Addr actor, Byte* before, Byte* after) {
    const bool readBefore = TryCopy(before, reinterpret_cast<const void*>(actor), kSnapshotBytes);
    fn(args);
    const bool readAfter = TryCopy(after, reinterpret_cast<const void*>(actor), kSnapshotBytes);
    return readBefore && readAfter;
}

// Where a changed region that starts at byte `from` ends: it keeps growing while another changed byte
// lies within four bytes of its end.
std::size_t ChangedRegionEnd(const Byte* before, const Byte* after, std::size_t from) {
    std::size_t end = from + 1;
    bool grew = true;
    while (grew) {
        grew = false;
        for (std::size_t p = end; p < end + 4 && p < kSnapshotBytes; ++p) {
            if (before[p] != after[p]) {
                end = p + 1;
                grew = true;
                break;
            }
        }
    }
    return end;
}

// Runs the call and writes a short list of the actor bytes it changed ("+0x10 AA BB -> CC DD, ...").
void CallAndDescribeChanges(ScriptCallFn fn, Qword* args, Addr actor, char* out, std::size_t cap) {
    Byte before[kSnapshotBytes], after[kSnapshotBytes];
    const bool readable = CallBetweenSnapshots(fn, args, actor, before, after);
    out[0] = 0;
    if (!readable) {
        std::snprintf(out, cap, "actor not readable");
        return;
    }
    std::size_t used = 0;
    int regions = 0, omitted = 0;
    std::size_t pos = 0;
    while (pos < kSnapshotBytes) {
        if (before[pos] == after[pos]) {
            ++pos;
            continue;
        }
        const std::size_t first = pos & ~static_cast<std::size_t>(3);
        std::size_t last = ChangedRegionEnd(before, after, pos);
        last = (last + 3) & ~static_cast<std::size_t>(3);
        if (last > kSnapshotBytes) last = kSnapshotBytes;
        pos = last;
        const int number = regions++;
        if (number >= 10 || cap - used < 64) {
            ++omitted;
            continue;
        }
        const char* separator = used ? ", " : "";
        if (last - first <= 8) {
            AppendF(out, cap, used, "%s+0x%zX", separator, first);
            for (std::size_t p = first; p < last; ++p) AppendF(out, cap, used, " %02X", before[p]);
            AppendF(out, cap, used, " ->");
            for (std::size_t p = first; p < last; ++p) AppendF(out, cap, used, " %02X", after[p]);
        } else {
            AppendF(out, cap, used, "%s+0x%zX..+0x%zX (%zu bytes)", separator, first, last, last - first);
        }
    }
    if (omitted > 0 && used < cap - 16) std::snprintf(out + used, cap - used, ", %d more", omitted);
    if (regions == 0) std::snprintf(out, cap, "no change");
}

// Research aid for trap 1/225 ("star"): says why a player actor passes or fails the game's check.
void ReportStarRead(Qword arg, Qword result) {
    static int emitted = 0;
    static Qword lastTick[2] = {0, 0};
    if (!g_starLogOn || emitted >= 60 || static_cast<Dword>(result) != 1) return;
    const Addr actor = ActorFromArg(arg);
    if (!actor || !ProxyIsFieldPlayer(actor)) return;
    const int slot = (actor == PlayerActor()) ? 0 : 1;
    if (lastTick[slot] && g_tick - lastTick[slot] < 60) return;
    lastTick[slot] = g_tick;
    ++emitted;
    const bool logged = RunGuarded([&] {
        const Addr base = GameBase();
        const Addr cls = ResolveHandle(Peek<Dword>(actor));
        const bool classCheck =
            cls != 0 && reinterpret_cast<bool(__fastcall*)(Addr, Addr)>(base + rva::kPlayerProtected)(cls, actor);
        const bool innerCheck = reinterpret_cast<bool(__fastcall*)(Addr)>(base + rva::kProtectedFlags)(actor);
        const char* label =
            actor == PlayerActor() ? "our Sora" : (actor == ProxyCloneActor() ? "the copy" : "another player actor");
        LogLine("star: %s reads 'star' (frame %llu): +0x6C8 %08X, class check %d (exe+0x3D3570 %d; +0x120 %08X, +0x18C %08X, +0x9B8 %08X, +0x126 %02X, +0xD70 %.1f, exe+0x2A11400 %08X), motion %d, HP slot %u",
            label, static_cast<unsigned long long>(g_tick), Peek<Dword>(actor + 0x6C8), classCheck ? 1 : 0,
            innerCheck ? 1 : 0, Peek<Dword>(actor + off::Flags120), Peek<Dword>(actor + 0x18C),
            Peek<Dword>(actor + off::Flags9B8), static_cast<unsigned>(Peek<Byte>(actor + 0x126)),
            static_cast<double>(Peek<float>(actor + 0xD70)), Peek<Dword>(base + rva::kWorldModeWord),
            Peek<int>(actor + off::Motion), Peek<Dword>(base + rva::StarWordB));
    });
    if (!logged) LogLine("star: exception reading the protection check");
}

// Reserves a slot in a small open-addressing set for (trap, object). False if it was already there
// or the set is full.
bool ClaimUnsentKey(Qword key) {
    constexpr unsigned kSlots = 8192;
    static Qword table[kSlots];
    unsigned slot = static_cast<Dword>((key * 0x9E3779B97F4A7C15ull) >> 51) % kSlots;
    for (unsigned step = 0; step < kSlots; ++step) {
        if (table[slot] == key) return false;
        if (table[slot] == 0) {
            table[slot] = key;
            return true;
        }
        slot = (slot + 1) % kSlots;
    }
    return false;
}

// Calls that the friend's game never hears about, one line per (call, object) pair.
void LogUnsentCall(int trapSlot, Addr owner, const Qword* args, int argc) {
    if (!owner) return;
    Dword team = 0;
    if (!RunGuarded([&] { team = Peek<Dword>(owner + off::Team); })) return;
    if (team != 2 && team != 3) return;
    ActorFacts facts;
    ReadActorFacts(owner, facts);
    const Qword key = ((static_cast<Qword>(trapSlot) << 32) | facts.objId) + 1;
    if (!ClaimUnsentKey(key)) return;
    char text[400];
    ArgsToText(args, argc, text, sizeof(text));
    ++g_unsentLineTotal;
    const Dword room = RoomFromGame();
    LogLine("unsent call %u/%u %s(%s) by %s (obj 0x%X, team %u) in 0x%02X/0x%02X: not sent to the friend's game%s",
        static_cast<unsigned>(kTraps[trapSlot].table), static_cast<unsigned>(kTraps[trapSlot].index),
        kTraps[trapSlot].callName, text, facts.modelName, facts.objId, team, room >> 8, room & 0xFF,
        g_unsentLineTotal == 2000 ? " (the last line of this log this session)" : "");
}

// Trap 1/29 with a dead actor would crash the game: skip it and report -1.
bool SwallowDeadCapture(Qword* args) {
    if (CaptureEndsAlive(args)) return false;
    ++g_deadCaptureTotal;
    if (g_deadCaptureTotal <= 20) {
        char who[64];
        ActorLabel(RunningScriptActor(), who, sizeof(who));
        LogLine("census: %s's trap_obj_motion_capture(motion %u) left out: its source or target actor isn't there (the game would fault)",
            who, static_cast<Dword>(args[2]));
    }
    args[0] = (static_cast<Qword>(tag::Int) << 32) | 0xFFFFFFFFull;
    return true;
}

// Script calls on something an earlier script step made. An enemy whose brain the host's game runs (one brain) never
// runs its own steps that make a light, an effect, a vacuum or an attached object: the host's game does, and those
// aren't mirrored. When its own script runs again to die (world_sync.cpp ApplyDeferredKill hands its brain back), or
// in a shared move's own-brain window, a later step can use the handle the skipped step would have stored, still 0
// (Barbossa's death: trap_light_fadeout(0) reads light+8 at exe+0x3F76AA). The game checks none of these: every call
// below dereferences what its handle resolves to (trap_effect_add_dead_block 0/79, trap_vacuum_destroy 2/78,
// trap_attack_set_effect 2/61 and trap_obj_set_detach_callback 1/103 don't, and the second handles of 1/169 and 10/53
// are only compared or checked), so such a call is left out. One that returns a value answers "no" (0);
// trap_effect_pos 0/53 and trap_effect_dir 0/54 answer the vector the game hands back for them, its static one set
// to (0, 0, 0, 1).
enum class HandleKind : Byte { Light, Effect, Vacuum, Object, Target, Picture, Sheet };

struct HandleCall {
    Byte table;
    Word index;
    HandleKind kind;
    Byte handleArgs;  // bit i: argument i is such a handle
    Dword vectorRva;  // for a call that answers a vector: the exe's static one it hands back (0: none)
};

constexpr HandleCall kHandleCalls[] = {
    {1, 182, HandleKind::Light, 1},  {1, 183, HandleKind::Light, 1},  {1, 184, HandleKind::Light, 1},
    {1, 251, HandleKind::Light, 1},  {1, 257, HandleKind::Light, 1},  {1, 258, HandleKind::Light, 1},
    {1, 259, HandleKind::Light, 1},  {1, 260, HandleKind::Light, 1},  {0, 38, HandleKind::Effect, 1},
    {0, 39, HandleKind::Effect, 1},  {0, 40, HandleKind::Effect, 1},  {0, 41, HandleKind::Effect, 1},
    {0, 44, HandleKind::Effect, 1},  {0, 49, HandleKind::Effect, 1},  {0, 50, HandleKind::Effect, 1},
    {0, 51, HandleKind::Effect, 1},  {0, 52, HandleKind::Effect, 1},  {0, 66, HandleKind::Effect, 1},
    {0, 67, HandleKind::Effect, 1},  {0, 85, HandleKind::Effect, 1},  {0, 86, HandleKind::Effect, 1},
    {2, 79, HandleKind::Vacuum, 1},  {2, 80, HandleKind::Vacuum, 1},  {2, 81, HandleKind::Vacuum, 1},
    {2, 82, HandleKind::Vacuum, 1},  {2, 83, HandleKind::Vacuum, 1},  {2, 84, HandleKind::Vacuum, 1},
    {7, 32, HandleKind::Vacuum, 1},  {1, 18, HandleKind::Object, 3},  {1, 161, HandleKind::Object, 1},
    {1, 169, HandleKind::Object, 1}, {1, 349, HandleKind::Object, 1}, {6, 35, HandleKind::Object, 1},
    {6, 36, HandleKind::Object, 1},  {6, 37, HandleKind::Object, 1},  {10, 53, HandleKind::Object, 1},
    {1, 102, HandleKind::Object, 1}, {10, 13, HandleKind::Object, 1}, {10, 16, HandleKind::Object, 1},
    {10, 54, HandleKind::Object, 1}, {7, 8, HandleKind::Target, 1},   {7, 31, HandleKind::Target, 1},
    {0, 53, HandleKind::Effect, 1, 0x2AEA810},                        {0, 54, HandleKind::Effect, 1, 0x2AEA840},
    // A boss's picture (Data Xigbar's crosshair: trap_obj_show_picture hands back a slot in the exe, exe+0x25C6410 or
    // 0x25C6500). The co-op Game Over (everyone down) can come during his shot, before the picture is made; his Game Over
    // step then calls trap_picture_change(0, 3) and the game writes to 0xE0 (exe+0x2EC56F). A lone player can't fall
    // there (control is off).
    {1, 290, HandleKind::Picture, 1}, {1, 315, HandleKind::Picture, 1},
    // A damage sheet (trap_obj_sheet's answer). trap_obj_sheet 1/84 decodes R([R(arg0)+4]) with no null test
    // (exe+0x42F7F4); the 14 sheet natives dereference their sheet unchecked (1/311: exe+0x3C2665 reads [sheet+0x270]),
    // so a 0 answered for a removed weapon would crash the next sheet call. Rows must match sheet_call_rules.hpp.
    {1, 84, HandleKind::Object, 1},
    {1, 228, HandleKind::Sheet, 1},  {1, 229, HandleKind::Sheet, 1},  {1, 230, HandleKind::Sheet, 1},
    {1, 231, HandleKind::Sheet, 1},  {1, 232, HandleKind::Sheet, 1},  {1, 233, HandleKind::Sheet, 1},
    {1, 311, HandleKind::Sheet, 1},  {1, 329, HandleKind::Sheet, 1},  {1, 348, HandleKind::Sheet, 1},
    {1, 357, HandleKind::Sheet, 1},  {1, 358, HandleKind::Sheet, 1},  {1, 361, HandleKind::Sheet, 1},
    {10, 45, HandleKind::Sheet, 1},  {10, 50, HandleKind::Sheet, 1},
    // A target: a 20-byte record of the game's target pool. trap_obj_lockon_target 1/191 hands back [actor+0xDC8]+4,
    // never null in the plain game, so no target native tests its handle; the freed-actor guard answers 1/191 with a null
    // handle when its actor was removed, and trap_target_is_exist(0) would read [0+8] (exe+0x3BDE30). trap_target_free
    // 1/132 with a null target would push a wild index onto the pool's free list. 1/120's vector is the exe's static one.
    {1, 120, HandleKind::Target, 1, 0x756B48},                        {1, 131, HandleKind::Target, 1},
    {1, 132, HandleKind::Target, 1}, {1, 140, HandleKind::Target, 1}, {1, 160, HandleKind::Target, 1},
    {1, 166, HandleKind::Target, 1}, {6, 16, HandleKind::Target, 1},  {6, 21, HandleKind::Target, 2},
    {6, 56, HandleKind::Target, 1},  {6, 57, HandleKind::Target, 1},
};

constexpr Addr kFnAddressHandle = 0x4AD240;  // (address) -> its 32-bit handle (the game's own encoder)

const char* HandleKindName(HandleKind kind) {
    switch (kind) {
        case HandleKind::Light: return "light";
        case HandleKind::Effect: return "effect";
        case HandleKind::Vacuum: return "vacuum";
        case HandleKind::Target: return "target";
        case HandleKind::Picture: return "picture";
        case HandleKind::Sheet: return "sheet";
        default: return "object";
    }
}

// What the game's own resolver (exe+0x4AD270 -> 0x4AD3F0) makes of a handle, or 0 when its result can only fault: the
// handle 0 (the game's only null), or a bank slot that is unused (~0) or not set up (0), where the game uses ~0 or the
// low bits alone as the pointer. It ignores bit 31, as the game does (ResolveHandle refuses such handles); a stale
// handle still resolves (the game checks nothing in the object), so this only catches what certainly faults.
Addr GameHandlePointer(Dword handle) {
    if (handle == 0) return 0;
    Qword base = 0;
    if (!RunGuarded([&] { base = Peek<Qword>(GameBase() + rva::HandleBaseTable + 8 * ((handle & 0x7FFFFFFFu) >> 25)); }))
        return 0;
    if (base == 0 || base == ~0ull) return 0;
    return static_cast<Addr>(base | (handle & 0x1FFFFFFu));
}

// Whether an effect is in the game's chain of live ones (head *(exe+0xB1D988), next handle at +0x40). Call it inside RunGuarded.
bool InLiveEffectChain(Addr effect) {
    return effect_kill_guard::InChain(Peek<Addr>(GameBase() + 0xB1D988), effect, 4096, [](Addr inst) -> Addr {
        const Dword next = Peek<Dword>(inst + 0x40);
        return next ? GameHandlePointer(next) : 0;
    });
}

// Whether the thing a handle argument names is there in the way the call uses it: a light is a slot in the exe; an
// object call reads the object's own handle at +4 and resolves that too.
bool HandleArgUsable(Qword arg, HandleKind kind, unsigned table, unsigned index) {
    const Addr target = GameHandlePointer(static_cast<Dword>(arg));
    if (!target) return false;
    if (kind == HandleKind::Light || kind == HandleKind::Picture) return IsExeAddress(target);
    if (kind == HandleKind::Object) {
        Dword self = 0;
        if (!RunGuarded([&] { self = Peek<Dword>(target + 4); })) return false;
        return GameHandlePointer(self) != 0;
    }
    if (kind == HandleKind::Effect && effect_kill_guard::UsesParticles(table, index)) {
        bool there = false;
        return RunGuarded([&] { there = effect_kill_guard::HasParticles(Peek<Qword>(target + 0x30)) && InLiveEffectChain(target); }) && there;
    }
    return true;
}

Dword g_sheetRingRefused = 0;  // sheet calls refused because the sheet's actor block was judged Freed (not the null-sheet ones)
freed_actor::Verdict JudgeNotedBlock(Addr block);  // defined next to StaleActorOfArg

// Whether a sheet argument is one a sheet native can use: it resolves, 1/311's link ([sheet+0x270]) resolves too, and
// the actor block it belongs to (sheet - 0x5C0) was not removed (freed-actor ring).
bool SheetArgUsable(Qword arg, unsigned table, unsigned index) {
    const Addr sheet = GameHandlePointer(static_cast<Dword>(arg));
    bool linkResolves = true;
    const bool needsLink = sheet_call_rules::NeedsSheetLink(table, index);
    if (sheet && needsLink) {
        Dword link = 0;
        linkResolves = RunGuarded([&] { link = Peek<Dword>(sheet + 0x270); }) && GameHandlePointer(link) != 0;
    }
    // The guard's own judgement of the actor block, not a bare ring test: a ring entry stays up to 5 min after a note even
    // when the block is listed live again. Only a Freed verdict counts as ringed.
    bool ringed = false;
    if (sheet >= sheet_call_rules::kSheetOffsetInActor) {
        ringed = sheet_call_rules::SheetBlockRinged(JudgeNotedBlock(sheet - sheet_call_rules::kSheetOffsetInActor));
        if (ringed) ++g_sheetRingRefused;
    }
    return sheet_call_rules::SheetUsable(needsLink, sheet, linkResolves, ringed);
}

Dword g_sheetRefused = 0;  // sheet calls left out (null / unlinked / removed actor's sheet)

// Whether an effect handle names a live instance an ending call (kill, fadeout, loop end) may stop: the resolved slot
// is a member of the game's live effect chain (head *(exe+0xB1D988), next handle at +0x40, as form_look's
// ForEachEffectInstance walks it) and still has its particle system (+0x30). Not "not ended": a kill on an effect the
// game already ended (+0xC = 0x10001) is normal. A walk that faults answers "no".
// The call's index decides a +0x30 == 0 effect: one the game ended by itself (+0xC bit 16, particles used up) still
// gets its script's kill / fadeout (the only thing that lets the game drop its record); *endedLetThrough says that
// happened.
bool EffectHandleEndable(Qword arg, unsigned index, bool* endedLetThrough) {
    const Addr target = GameHandlePointer(static_cast<Dword>(arg));
    if (!target) return false;
    bool member = false;
    Qword particleSystem = 0;
    Dword flags = 0;
    const bool ok = RunGuarded([&] {
        member = InLiveEffectChain(target);
        if (member) {
            particleSystem = Peek<Qword>(target + 0x30);
            flags = Peek<Dword>(target + 0xC);
        }
    });
    const bool allowed = ok && effect_kill_guard::EndingCallAllowed(index, member, particleSystem, flags);
    if (endedLetThrough) *endedLetThrough = allowed && particleSystem == 0;
    return allowed;
}

// What the slot of a refused effect handle holds, for the refusal line: whether it is a chain member, its +0x30 and
// +0xC (guarded reads; "?" when a read faults).
void DescribeEffectSlot(Qword arg, char* out, std::size_t cap) {
    const Addr target = GameHandlePointer(static_cast<Dword>(arg));
    if (!target) {
        std::snprintf(out, cap, "slot: handle resolves to nothing");
        return;
    }
    bool member = false;
    Qword particleSystem = 0;
    Dword flags = 0;
    const bool chainOk = RunGuarded([&] { member = InLiveEffectChain(target); });
    const bool slotOk = RunGuarded([&] {
        particleSystem = Peek<Qword>(target + 0x30);
        flags = Peek<Dword>(target + 0xC);
    });
    char chain[8], ps[24], fl[16];
    std::snprintf(chain, sizeof(chain), "%s", chainOk ? (member ? "yes" : "no") : "?");
    if (slotOk) {
        std::snprintf(ps, sizeof(ps), "%#llx", static_cast<unsigned long long>(particleSystem));
        std::snprintf(fl, sizeof(fl), "%#x", static_cast<unsigned>(flags));
    } else {
        std::snprintf(ps, sizeof(ps), "?");
        std::snprintf(fl, sizeof(fl), "?");
    }
    std::snprintf(out, cap, "slot exe%+lld: chain member %s, +0x30 = %s, +0xC = %s",
        static_cast<long long>(target) - static_cast<long long>(GameBase()), chain, ps, fl);
}

Dword g_deadEffectKills = 0;  // ending calls refused by the live-effect check
Dword g_liveEffectKills = 0;  // ... and ending calls it let through
Dword g_endedEffectKills = 0;  // ... of those, calls on an effect the game had already ended (+0x30 == 0)

// Per script owner (actor address): ending calls refused / let through on an ended effect, so a FRIEND STUCK / LIMBO
// line can say how many of Donald's own kills were refused or let through.
struct EffectKillTally {
    Addr actor;
    Dword refused;
    Dword endedLetThrough;
    Dword lastRefusedSlot;  // low 32 bits of the slot address of the newest refused call (exe offset)
};
constexpr int kEffectKillTallies = 24;
EffectKillTally g_effectKillTally[kEffectKillTallies] = {};
int g_effectKillTallyNext = 0;

EffectKillTally* TallyFor(Addr actor, bool create) {
    if (!actor) return nullptr;
    for (EffectKillTally& t : g_effectKillTally)
        if (t.actor == actor) return &t;
    if (!create) return nullptr;
    EffectKillTally& t = g_effectKillTally[g_effectKillTallyNext];
    g_effectKillTallyNext = (g_effectKillTallyNext + 1) % kEffectKillTallies;
    t = EffectKillTally{actor, 0, 0, 0};
    return &t;
}

// The kHandleCalls row of each call slot (-1: none); built by InstallCallThunks before any call comes through.
int g_handleCallOfSlot[kTrapSlots];
bool g_handleCallMapBuilt = false;

int HandleCallOf(int trapSlot) {
    if (!g_handleCallMapBuilt) {
        for (int slot = 0; slot < static_cast<int>(kTrapSlots); ++slot) {
            g_handleCallOfSlot[slot] = -1;
            for (int row = 0; row < static_cast<int>(sizeof(kHandleCalls) / sizeof(kHandleCalls[0])); ++row)
                if (kHandleCalls[row].table == kTraps[slot].table && kHandleCalls[row].index == kTraps[slot].index)
                    g_handleCallOfSlot[slot] = row;
        }
        g_handleCallMapBuilt = true;
    }
    return g_handleCallOfSlot[trapSlot];
}

Dword g_missingHandleTotal = 0;

// True when the call was left out (its handle names nothing the game could use); a call that returns a value then
// answers 0, a vector call the game's static vector set to (0, 0, 0, 1).
bool SwallowMissingHandle(int trapSlot, const TrapEntry& entry, Qword* args) {
    const int row = HandleCallOf(trapSlot);
    if (row < 0) return false;
    const HandleCall& call = kHandleCalls[row];
    if (call.kind == HandleKind::Picture) {
        // Testing only: KH2COOP_TEST_ZERO_PICTURE=1 hands every picture call the picture 0; KH2COOP_PICTURE_GUARD=0 lets
        // such a call through.
        static const bool zero = SettingInt("KH2COOP_DEBUG", 0) == 1 && SettingInt("KH2COOP_TEST_ZERO_PICTURE", 0) == 1;
        static const bool guard = SettingInt("KH2COOP_PICTURE_GUARD", 1) == 1;
        if (zero) args[0] = static_cast<Qword>(tag::Address) << 32;
        if (!guard) return false;
    }
    const bool isSheet = call.kind == HandleKind::Sheet;
    int missing = -1;
    for (int i = 0; i < 2 && missing < 0; ++i) {
        if (!(call.handleArgs & (1 << i))) continue;
        const bool usable = isSheet ? SheetArgUsable(args[i], entry.table, entry.index) : HandleArgUsable(args[i], call.kind, entry.table, entry.index);
        if (!usable) missing = i;
    }
    // An effect-ending call needs an instance of the live chain.
    bool deadEffect = false;
    bool endedLetThrough = false;
    if (missing < 0 && call.kind == HandleKind::Effect &&
        effect_kill_guard::IsEndingCall(entry.table, entry.index) && (call.handleArgs & 1) &&
        !EffectHandleEndable(args[0], entry.index, &endedLetThrough)) {
        missing = 0;
        deadEffect = true;
    }
    if (missing < 0) {
        if (call.kind == HandleKind::Effect && effect_kill_guard::IsEndingCall(entry.table, entry.index)) {
            ++g_liveEffectKills;
            if (endedLetThrough) {
                ++g_endedEffectKills;
                EffectKillTally* t = TallyFor(RunningScriptActor(), true);
                if (t) ++t->endedLetThrough;
                if (effect_kill_guard::ShouldLogRefusal(g_endedEffectKills)) {
                    char who[64], slot[160];
                    ActorLabel(RunningScriptActor(), who, sizeof(who));
                    DescribeEffectSlot(args[0], slot, sizeof(slot));
                    LogLine("census: %s's %s(effect %#llx) let through although its particles are gone: the game ended the effect itself, "
                        "so its script's kill is what lets the game drop its record; %s; %u such calls so far", who, entry.callName,
                        static_cast<unsigned long long>(args[0]), slot, g_endedEffectKills);
                }
            }
        }
        return false;
    }
    const Qword missingArg = args[missing];
    Qword answer = (entry.flags & kReturnsValueBit) != 0
        ? static_cast<Qword>(sheet_call_rules::ReturnsHandle(entry.table, entry.index) ? tag::Address : tag::Int) << 32
        : args[0];
    if (deadEffect) {
        // Its own line and budget (not the generic "the step that makes it never ran" one: this handle was a real instance
        // that is gone, or whose slot holds something else).
        ++g_deadEffectKills;
        {
            // Tally per script owner, with the refused slot's address (low bits) so a stuck record can be matched 1:1.
            EffectKillTally* t = TallyFor(RunningScriptActor(), true);
            const Addr slotAddr = GameHandlePointer(static_cast<Dword>(args[0]));
            if (t) {
                ++t->refused;
                t->lastRefusedSlot = static_cast<Dword>(slotAddr - GameBase());
            }
        }
        if (effect_kill_guard::ShouldLogRefusal(g_deadEffectKills)) {
            char who[64], slot[160];
            ActorLabel(RunningScriptActor(), who, sizeof(who));
            DescribeEffectSlot(args[0], slot, sizeof(slot));
            LogLine("census: %s's %s(effect %#llx) left out: the effect is no longer live (ended and removed, or its slot "
                "holds something else); %s; %u such calls so far, %u live ones let through", who,
                entry.callName, static_cast<unsigned long long>(args[0]), slot, g_deadEffectKills, g_liveEffectKills);
        }
        args[0] = answer;
        return true;
    }
    if (call.vectorRva != 0) {
        // Handed back the way the game does it: the static vector's handle, tagged as an address.
        const Addr vector = GameBase() + call.vectorRva;
        Dword handle = 0;
        const bool made = RunGuarded([&] {
            float* v = reinterpret_cast<float*>(vector);
            v[0] = v[1] = v[2] = 0.0f;
            v[3] = 1.0f;
            handle = reinterpret_cast<Dword(__fastcall*)(Addr)>(GameBase() + kFnAddressHandle)(vector);
        });
        if (!made || handle == 0) return false;  // no stand-in: the game's own call goes ahead
        answer = (static_cast<Qword>(tag::Address) << 32) | handle;
    }
    ++g_missingHandleTotal;
    if (isSheet) {
        ++g_sheetRefused;
        if (sheet_call_rules::ShouldLog(g_sheetRefused)) {
            char who[64];
            ActorLabel(RunningScriptActor(), who, sizeof(who));
            LogLine("census: %s's %s(sheet %#llx) left out: no usable damage sheet here (null, no link, or the actor it "
                "belongs to was removed; the game would fault at exe+0x3C2665); %u such calls so far, %u of them by the "
                "freed-actor ring", who, entry.callName, static_cast<unsigned long long>(missingArg), g_sheetRefused,
                g_sheetRingRefused);
        }
        args[0] = answer;
        return true;
    }
    if (g_missingHandleTotal <= 30) {
        char who[64];
        ActorLabel(RunningScriptActor(), who, sizeof(who));
        LogLine("census: %s's %s(%s %#llx) left out: there is no such %s here (the script step that makes it never ran "
            "in this game; the game would fault)%s", who, entry.callName, HandleKindName(call.kind),
            static_cast<unsigned long long>(missingArg), HandleKindName(call.kind),
            g_missingHandleTotal == 30 ? " (one line per 100 from here)" : "");
    } else if (g_missingHandleTotal % 100 == 0) {
        LogLine("census: %u calls on a missing light / effect / vacuum / object left out so far", g_missingHandleTotal);
    }
    args[0] = answer;
    return true;
}

// Writes the per-call log line (or counts it as a repeat of the previous identical one).
void LogScriptCall(TrapStats& stats, const TrapEntry& entry, Addr owner, int pc, const Qword* in, int argc,
                   bool returnsValue, const Qword* args, const char* diff) {
    Qword hash = 1469598103934665603ull ^ owner;
    for (int i = 0; i <= argc; ++i) {
        const Qword piece = i < argc ? in[i] : (returnsValue ? args[0] : 0);
        hash = (hash ^ piece) * 1099511628211ull;
    }
    if (hash == stats.lastHash && diff[0] == 0) {
        ++stats.repeatRun;
        return;
    }
    stats.lastHash = hash;
    ++stats.linesThisRoom;
    char again[48];
    again[0] = 0;
    if (stats.repeatRun > 0) std::snprintf(again, sizeof(again), " (the one before: %u more times)", stats.repeatRun);
    stats.repeatRun = 0;

    char argText[480];
    ArgsToText(in, argc, argText, sizeof(argText));
    char resultText[64];
    resultText[0] = 0;
    if (returnsValue) {
        std::snprintf(resultText, sizeof(resultText), " = ");
        ArgText(args[0], resultText + 3, sizeof(resultText) - 3);
    }
    char who[64];
    ActorLabel(owner, who, sizeof(who));
    LogLine("trap %u/%u %s(%s)%s by %s pc %d frame %llu%s%s%s%s", static_cast<unsigned>(entry.table),
        static_cast<unsigned>(entry.index), entry.callName, argText, resultText, who, pc,
        static_cast<unsigned long long>(g_tick), again, diff[0] ? " | changed: " : "", diff,
        g_nesting > 0 ? " (inside another call)" : "");
}

// A boss's script puts something on "the player" and takes it off "the player" again later; Xigbar's sniper phase does
// it with flag 8 (+0x120 bit 8, one of the game's "protected" bits) around his shot. With several players "the player"
// is whoever the boss is after (aggro.cpp), and that can change in between: the flag set on one copy is cleared on
// another. The first stays protected for good, and Xigbar's next phase waits for its target not to be protected
// (trap_obj_is_star): forever, off screen. A protected Sora also takes no damage, and a fade-out left on a player
// keeps it invisible. The script keeps "the player" in one handle that names whoever the game's player pointer
// (exe+0x2A105D0) points at, and the mod changes that pointer per boss, so the same handle names another Sora by the
// "off" call. With one player both calls name the same Sora, so the "off" call is also made, with that Sora's own
// handle, on every player the same script did the "on" call to.
struct PlayerPair {
    Word on, off;  // table 1 indices
    bool keyed;    // the second argument says which one (a flag, a pattern, a part)
};
constexpr PlayerPair kPlayerPairs[] = {
    {70, 71, true},     // trap_obj_set_flag / trap_obj_reset_flag (Xigbar: flag 8)
    {211, 212, true},   // trap_obj_pattern_enable / trap_obj_pattern_disable (Xigbar: pattern 9, at the fight's start)
    {19, 20, false},    // trap_sysobj_fadeout / trap_sysobj_fadein (Xigbar fades the player out and in again)
    {133, 134, false},  // trap_obj_hide / trap_obj_show
    {109, 108, true},   // trap_obj_hide_part / trap_obj_show_part
    {194, 195, false},  // trap_obj_set_stealth / trap_obj_reset_stealth
    {185, 186, false},  // trap_obj_set_parts_color / trap_obj_reset_parts_color
};

struct PlayerOn {
    Addr owner = 0;  // the script's actor
    Addr actor = 0;  // the player the "on" call went to
    Dword key = 0;
    Dword room = 0;
    Byte pair = 0;
};
PlayerOn g_playerOns[16];
Dword g_playerOffFixes = 0;

bool IsPlayerActor(Addr actor) {
    return actor && (actor == PlayerActor() || actor == ProxyCloneActor() || PartyPeerForActor(actor) >= 0);
}

// The kPlayerPairs row a call is part of (-1: none); `on` says which half it is.
int PlayerPairOf(int index, bool& on) {
    for (int row = 0; row < static_cast<int>(std::size(kPlayerPairs)); ++row) {
        if (kPlayerPairs[row].on == index || kPlayerPairs[row].off == index) {
            on = kPlayerPairs[row].on == index;
            return row;
        }
    }
    return -1;
}

// Testing only (KH2COOP_PAIR_TRACE=1): every on / off call on a player and what PairPlayerCall made of it.
void PairTrace(const char* what, const TrapEntry& entry, Dword key, Addr owner, Addr actor, Addr other) {
    static const bool on = SettingInt("KH2COOP_PAIR_TRACE", 0) == 1;
    static Dword lines = 0;
    if (!on || lines >= 400) return;
    ++lines;
    char who[64], named[64], earlier[64];
    ActorLabel(owner, who, sizeof(who));
    ActorLabel(actor, named, sizeof(named));
    if (other) ActorLabel(other, earlier, sizeof(earlier)); else earlier[0] = 0;
    LogLine("pair trace: %s(%u) by %s on %s: %s%s%s", entry.callName, key, who, named, what, other ? " " : "", earlier);
}

// One of kPlayerPairs on a player, before the game's own call.
void PairPlayerCall(const TrapEntry& entry, Qword* args, ScriptCallFn original) {
    const int index = entry.index;
    bool on = false;
    const int row = PlayerPairOf(index, on);
    if (row < 0) return;
    const Addr actor = ActorFromArg(args[0]);
    const Addr owner = RunningScriptActor();
    const Dword key = kPlayerPairs[row].keyed ? static_cast<Dword>(args[1]) : 0;
    if (!IsPlayerActor(actor)) {
        if (actor != owner) PairTrace("not a player", entry, key, owner, actor, 0);  // (a boss's flags on itself: quiet)
        return;
    }
    const Dword room = RoomFromGame();
    if (on) {
        PlayerOn* place = nullptr;
        for (PlayerOn& e : g_playerOns) {
            if (e.actor && e.room != room) e = PlayerOn{};  // another room: those actors are gone
            if (e.actor == actor && e.owner == owner && e.pair == row && e.key == key) {
                PairTrace("already listed", entry, key, owner, actor, 0);
                return;
            }
            if (!e.actor && !place) place = &e;
        }
        if (!place) {
            place = &g_playerOns[0];  // full (never seen): the first place goes
            PairTrace("listed, the list was FULL: the first entry went", entry, key, owner, actor, place->actor);
        } else {
            PairTrace("listed", entry, key, owner, actor, 0);
        }
        *place = PlayerOn{owner, actor, key, room, static_cast<Byte>(row)};
        ThreatTestFlip(owner);  // testing only (KH2COOP_TEST_FLIP_AFTER_FLAG=1): the boss changes players right now
        return;
    }
    // Testing only: KH2COOP_PAIR_PLAYER_CALLS=0 leaves the "off" call on the player named.
    const bool pairing = SessionSettingInt("KH2COOP_PAIR_PLAYER_CALLS", 1) == 1;
    if (!pairing) return;
    int matched = 0;
    for (PlayerOn& e : g_playerOns) {
        if (!e.actor || e.owner != owner || e.pair != row || e.key != key) continue;
        const PlayerOn was = e;
        e = PlayerOn{};
        ++matched;
        const char* why = was.actor == actor ? "the same player"
                          : was.room != room ? "its on was in another room"
                          : !IsLiveActor(was.actor) ? "the earlier player is gone"
                          : !IsPlayerActor(was.actor) ? "the earlier one is no player now" : nullptr;
        Dword handle = 0;
        if (!why && (!RunGuarded([&] {
                handle = reinterpret_cast<Dword(__fastcall*)(Addr)>(GameBase() + kFnAddressHandle)(was.actor);
            }) || handle == 0))
            why = "no handle for the earlier player";
        if (why) {
            PairTrace(why, entry, key, owner, actor, was.actor);
            continue;
        }
        PairTrace("done on the earlier player too:", entry, key, owner, actor, was.actor);
        Qword other[16] = {};
        const int argc = static_cast<int>(entry.flags & kArgCountMask);
        for (int i = 0; i < argc && i < 16; ++i) other[i] = args[i];
        other[0] = (static_cast<Qword>(tag::Address) << 32) | handle;  // the earlier Sora itself, as world_mirror.cpp does
        original(other);
        ++g_playerOffFixes;
        if (g_playerOffFixes <= 20) {
            char who[64], named[64], earlier[64];
            ActorLabel(owner, who, sizeof(who));
            ActorLabel(actor, named, sizeof(named));
            ActorLabel(was.actor, earlier, sizeof(earlier));
            LogLine("census: %s's %s(%u) names %s, but its earlier call went to %s (it changed players in between): "
                "done there too", who, entry.callName, key, named, earlier);
        }
    }
    if (matched == 0) PairTrace("no on listed for it", entry, key, owner, actor, 0);
}

// A script call that names an actor the game already removed. Handles carry no generation and a script tests "does it
// exist" once before a long action (B_AL110's friend_burning action: one trap_sysobj_is_exist, then ~10 s of moves
// and reads, then a release capture on the freed block). The removal itself is normal (our summon's both-leave); the
// holder is an enemy script. The rules, the ring of removed actors and the per-call answers are in
// freed_actor_rules.hpp.
Dword g_freedCallsTotal = 0;     // calls left out
Dword g_freedUnlistedTotal = 0;  // ... of those, on a block that looks like a new actor not listed yet (separate line)
Dword g_freedReadsRedirected = 0;
// Count and log only: the tag of the argument that matched a stale actor (0 Address, 1 Int, 2 Float, 3 other);
// and a vector read with no stand-in, so the game's own call runs on the freed block (by NoStandIn reason 1..3).
Dword g_freedStaleTagBuckets[4] = {};
Dword g_freedNoStandIn[4] = {};
Dword g_freedNotes = 0;
Dword g_freedObjStructSkips = 0;  // an obj struct on a noted address judged by the actor its +4 names
Dword g_freedListedLive = 0;  // calls on a ringed actor judged Live because it was still listed (shows whether removal is deferred)
Dword g_friendCaptureLines = 0;
// The hook on exe+0x3D6770 feeds the ring with every party-side body removal (the player class's removal slot, the
// friend class's, and puppet.cpp's RemovePlayerA/B all end in it by `jmp`; it never reaches the actor free
// exe+0x3B4E80). A listed actor with a dying bit counts as gone (the game's own is_exist). Count and log only: a
// detach (exe+0x3DA250) whose parent handle names a filled block.
Dword g_freedRemovalNotes = 0;   // removals fed by the 0x3D6770 hook
// The age of a ring note is read before Judge may drop the entry; read afterwards it is 0 and the log would print
// the machine uptime.
Dword g_freedExpired = 0;        // notes dropped at the kMaxAgeMs cap by a call's judgement
Dword g_freedAgeUnknown = 0;     // calls whose ring entry vanished between Contains and the age read (the AI thread races the main one)
std::atomic<std::uint64_t> g_freedStatsNextMs{0};

// One line a minute: the real note totals (the 'noted removed actor' lines stop at 40) next to the judged-live call count (calls, not
// distinct stale handles: one companion read by enemy scripts every frame is ~100 calls/s) and the expiry drops.
void MaybeLogFreedStats(std::uint64_t now) {
    std::uint64_t next = g_freedStatsNextMs.load(std::memory_order_relaxed);
    if (now < next || !g_freedStatsNextMs.compare_exchange_strong(next, now + 60000)) return;
    if (next == 0) return;  // the first call only arms the timer
    LogLine("census: freed-actor ring: %u notes made (%u of them by the party removal hook), %u calls on a noted actor judged live "
        "because it is still listed (calls, not distinct actors), %u notes expired at 300 s and were dropped, %u refused calls, "
        "%u age reads that found the entry gone",
        g_freedNotes, g_freedRemovalNotes, g_freedListedLive, g_freedExpired, g_freedCallsTotal, g_freedAgeUnknown);
}
Dword g_detachCalls = 0, g_detachStaleParents = 0;
bool g_freedCallSeen[kTrapSlots] = {};  // first stale call per script call gets its own log line

// The guard's verdict on one actor block (Live when never noted): the judgement StaleActorOfArg makes, without logging.
freed_actor::Verdict JudgeNotedBlock(Addr cand) {
    freed_actor::Ring& ring = freed_actor::SharedRing();
    if (!cand || !ring.Contains(cand)) return freed_actor::Verdict::Live;
    bool constructed = false;
    RunGuarded([&] { constructed = ResolveHandle(Peek<Dword>(cand + 4)) == cand; });
    const bool listed = IsLiveActor(cand);
    Dword f120 = 0;
    if (listed) RunGuarded([&] { f120 = Peek<Dword>(cand + off::Flags120); });
    return freed_actor::Judge(ring, cand, listed, constructed, GetTickCount64(), freed_actor::IsDying(f120));
}

// The removed actor an argument names (the actor itself, or the actor an object's +4 handle names), or 0. `verdict` is
// the ring's judgement; `ageMs` how long ago it was noted.
Addr StaleActorOfArg(Qword arg, freed_actor::Verdict* verdict, std::uint64_t* ageMs) {
    const Dword low = static_cast<Dword>(arg);
    if ((low & 0x80000000u) == 0) return 0;
    Addr direct = 0, viaLink = 0;
    RunGuarded([&] {
        direct = ResolveHandle(low);
        if (direct) viaLink = ResolveHandle(Peek<Dword>(direct + 4));
    });
    freed_actor::Ring& ring = freed_actor::SharedRing();
    // An obj struct in the script's data (its +4 names another, listed actor) is never the removed actor itself.
    const unsigned which = freed_actor::CandidatesToJudge(direct, viaLink, viaLink != 0 && viaLink != direct && IsLiveActor(viaLink));
    if (direct && !(which & freed_actor::kJudgeDirect) && ring.Contains(direct)) {
        ++g_freedObjStructSkips;
        if (freed_actor::ShouldLog(g_freedObjStructSkips)) {
            char who[64];
            ActorLabel(viaLink, who, sizeof(who));
            LogLine("census: a script's obj struct at exe+0x%llX sits where a removed actor was noted; its +4 names %s, which is listed: "
                "judged that actor, not the old note; %u such calls so far",
                static_cast<unsigned long long>(direct - GameBase()), who, g_freedObjStructSkips);
        }
    }
    for (const Addr cand : {direct, viaLink}) {
        if (!cand || !ring.Contains(cand)) continue;
        if (cand == direct && cand != viaLink && !(which & freed_actor::kJudgeDirect)) continue;
        bool constructed = false;
        RunGuarded([&] { constructed = ResolveHandle(Peek<Dword>(cand + 4)) == cand; });
        const std::uint64_t now = GetTickCount64();
        const bool listed = IsLiveActor(cand);
        Dword f120 = 0;
        if (listed) RunGuarded([&] { f120 = Peek<Dword>(cand + off::Flags120); });
        const bool dying = freed_actor::IsDying(f120);
        // The age is read inside JudgeAged, before an expired entry is dropped (verdicts are Judge's).
        const freed_actor::AgedVerdict aged = freed_actor::JudgeAged(ring, cand, listed, constructed, now, dying);
        const freed_actor::Verdict v = aged.verdict;
        if (!aged.known) ++g_freedAgeUnknown;
        if (aged.expired) {
            ++g_freedExpired;
            if (freed_actor::ShouldLog(g_freedExpired))
                LogLine("census: note on actor exe+0x%llX expired after %u s (it was %.1f s old) and was dropped; the actor is %s; "
                    "%u notes expired so far",
                    static_cast<unsigned long long>(cand - GameBase()), static_cast<unsigned>(freed_actor::kMaxAgeMs / 1000),
                    static_cast<double>(aged.ageMs) / 1000.0, listed ? "still listed" : "not listed", g_freedExpired);
        }
        if (listed && v == freed_actor::Verdict::Live) {
            ++g_freedListedLive;
            if (freed_actor::ShouldLog(g_freedListedLive)) {
                char ageText[96];
                if (aged.expired) {
                    std::snprintf(ageText, sizeof ageText, "its note expired (%.1f s old) and was dropped by this call",
                        static_cast<double>(aged.ageMs) / 1000.0);
                } else if (!aged.known) {
                    std::snprintf(ageText, sizeof ageText, "the age of its note is unknown (the entry was overwritten)");
                } else {
                    std::snprintf(ageText, sizeof ageText, "%.1f s after the note", static_cast<double>(aged.ageMs) / 1000.0);
                }
                LogLine("census: call on noted actor exe+0x%llX judged live because it is still listed, %s "
                    "(the game's removal is deferred); %u such calls so far",
                    static_cast<unsigned long long>(cand - GameBase()), ageText, g_freedListedLive);
            }
            MaybeLogFreedStats(now);
        }
        if (v == freed_actor::Verdict::Live) continue;
        *verdict = v;
        *ageMs = aged.ageMs;
        return cand;
    }
    return 0;
}

// True when the call was left out. A vector read is run on the grabber instead and goes on (false).
bool SwallowFreedActor(const TrapEntry& entry, Qword* args) {
    if (!freed_actor::SharedRing().EverNoted()) return false;  // nothing was ever removed: one load
    const freed_actor::Rule* rule = freed_actor::FindRule(entry.table, entry.index);
    if (!rule) return false;
    const int argc = static_cast<int>(entry.flags & kArgCountMask);
    freed_actor::Verdict verdict = freed_actor::Verdict::Live;
    std::uint64_t ageMs = 0;
    Addr stale = 0;
    int slot = -1;
    const unsigned scan = freed_actor::SlotsToScan(argc > 0 ? static_cast<unsigned>(argc) : 0u,
        freed_actor::ActorSlots(*rule, entry.table, entry.index));
    for (int i = 0; i < static_cast<int>(freed_actor::kMaxScanSlots) && stale == 0; ++i)
        if (scan & (1u << i)) {
            stale = StaleActorOfArg(args[i], &verdict, &ageMs);
            if (stale) slot = i;
        }
    if (!stale) return false;
    {
        const unsigned bucket = freed_actor::ArgTagBucket(args[slot]);
        if (++g_freedStaleTagBuckets[bucket] <= 4 && bucket != 0)
            LogLine("census: %s's stale-actor match came from a NON-Address argument (slot %d, tag 0x%08X: %s); the guard has no tag check, "
                "it matters here (buckets Address %u, Int %u, Float %u, other %u)",
                entry.callName, slot, static_cast<unsigned>(args[slot] >> 32), bucket == 1 ? "Int" : bucket == 2 ? "Float" : "other",
                g_freedStaleTagBuckets[0], g_freedStaleTagBuckets[1], g_freedStaleTagBuckets[2], g_freedStaleTagBuckets[3]);
    }
    const bool reused = verdict == freed_actor::Verdict::ReusedUnlisted;
    ++g_freedCallsTotal;
    if (reused) ++g_freedUnlistedTotal;
    {
        // Log only: the first stale hit of each script owner says where its stale handle came from: the raw 64-bit argument
        // and the owner's own handle field [owner+4] (is it the owner's own handle, or was the copy's first slice run before
        // +4 was written?).
        static Addr seenOwner[32] = {};
        static unsigned seenNext = 0;
        const Addr owner = RunningScriptActor();
        bool seen = false;
        for (const Addr o : seenOwner) seen = seen || (o == owner);
        if (owner && !seen && seenNext < 200) {
            seenOwner[seenNext++ % 32] = owner;
            Dword link = 0, ownHandle = 0;
            RunGuarded([&] {
                link = Peek<Dword>(owner + 4);
                ownHandle = reinterpret_cast<Dword(__fastcall*)(Addr)>(GameBase() + kFnAddressHandle)(owner);
            });
            char who[64];
            ActorLabel(owner, who, sizeof(who));
            LogLine("census: stale probe: %s first stale hit is %s slot %d raw arg %#llx, script pc %d, [owner+4] %#x, "
                "owner's own handle %#x (%s)", who, entry.callName, slot,
                static_cast<unsigned long long>(args[slot]), RunningScriptPc(), static_cast<unsigned>(link),
                static_cast<unsigned>(ownHandle), link == ownHandle ? "[owner+4] is its own handle" : "[owner+4] is NOT its own handle");
        }
    }
    const int trapIdx = static_cast<int>(&entry - kTraps);
    if (trapIdx >= 0 && trapIdx < kTrapSlots && !g_freedCallSeen[trapIdx]) {
        g_freedCallSeen[trapIdx] = true;  // one line per distinct call: shows which calls a stale handle reaches
        LogLine("census: first stale-actor call of %s (%u/%u, %s rule, %s) on actor exe+0x%llX, %.1f s after its removal"
            "",
            entry.callName, static_cast<unsigned>(entry.table), static_cast<unsigned>(entry.index),
            freed_actor::IsDefaultRule(rule) ? "default" : "explicit",
            rule->action == freed_actor::Action::Skip ? "left out"
                  : rule->action == freed_actor::Action::Answer ? "answered" : "read on the grabber",
            static_cast<unsigned long long>(stale - GameBase()), static_cast<double>(ageMs) / 1000.0);
    }
    if (freed_actor::ShouldLog(g_freedCallsTotal)) {
        char who[64];
        ActorLabel(RunningScriptActor(), who, sizeof(who));
        LogLine("census: %s's %s(actor exe+0x%llX) %s: the game removed that actor %.1f s ago and the script still holds its "
            "handle%s; %u such calls so far (%u on a block that looks like a new actor not listed yet)",
            who, entry.callName, static_cast<unsigned long long>(stale - GameBase()),
            rule->action == freed_actor::Action::ReadSelf ? "read on the script's own actor instead" : "left out",
            static_cast<double>(ageMs) / 1000.0, reused ? " (a reused block: a new actor not listed yet)" : "",
            g_freedCallsTotal, g_freedUnlistedTotal);
    }
    switch (rule->action) {
        case freed_actor::Action::Skip:
            return true;  // args[0] stays: the call returns nothing
        case freed_actor::Action::Answer:
            // A call that returns a handle answers the Address-tagged null the game itself returns for a block without one,
            // never a bare Int 0 (a later sheet native then recognises and refuses it).
            args[0] = (static_cast<Qword>(sheet_call_rules::ReturnsHandle(entry.table, entry.index) ? tag::Address : tag::Int) << 32) |
                      static_cast<Dword>(rule->answer);
            return true;
        case freed_actor::Action::ReadSelf: {
            const Addr self = RunningScriptActor();
            Dword handle = 0;
            const bool selfLive = self && IsLiveActor(self);
            const freed_actor::NoStandIn noStand = freed_actor::NoStandInReason(self, stale, selfLive);
            if (self && self != stale && selfLive)
                RunGuarded([&] {
                    handle = reinterpret_cast<Dword(__fastcall*)(Addr)>(GameBase() + kFnAddressHandle)(self);
                });
            if (handle == 0) {
                // No stand-in, so the game's own call goes ahead on the freed block (10 of 14 kind-3 wrappers resolve +4 of it).
                // Counted by reason (an encoder fault counts as reason 3 only when self was live: reported as 0 here).
                const unsigned reason = noStand == freed_actor::NoStandIn::HasStandIn ? 3u : static_cast<unsigned>(noStand);
                const Dword n = ++g_freedNoStandIn[reason];
                if (freed_actor::ShouldLog(n))
                    LogLine("census: %s read on stale actor exe+0x%llX has NO stand-in (reason %u: 1 no running actor, 2 it is the stale actor, "
                        "3 not listed / encoder fault); the game's own call runs on the freed block, script pc %d (counts %u/%u/%u)",
                        entry.callName, static_cast<unsigned long long>(stale - GameBase()), reason,
                        RunningScriptPc(), g_freedNoStandIn[1], g_freedNoStandIn[2], g_freedNoStandIn[3]);
                return false;  // the capture guard is the net
            }
            args[slot] = (static_cast<Qword>(tag::Address) << 32) | handle;
            ++g_freedReadsRedirected;
            return false;
        }
    }
    return false;
}

// The game's party-side body removal, exe+0x3D6770(actor). Reached only by `jmp` from the player class's removal
// slot (0x3A7120, puppet.cpp's RemovePlayerB; 0x3A8F30 RemovePlayerA) and the friend class's (0x3C2890, 0x3C3600);
// it runs 0x3D36D0 and then 0x3B4700 (+0x120 bit 28) and never the actor free exe+0x3B4E80, so a copy or a faded-out
// friend never reaches HookActorFree. The actor is noted before the removal runs; the function itself returns at once
// when bit 28 is already set, so the same check avoids noting it twice.
using PartyRemovalFn = void(__fastcall*)(std::uintptr_t);
PartyRemovalFn g_origPartyRemoval = nullptr;
constexpr Dword kRemovalDoneBit = 0x10000000;

void __fastcall OnPartyRemoval(std::uintptr_t actor) {
    if (actor) {
        Dword f120 = 0;
        if (RunGuarded([&] { f120 = Peek<Dword>(actor + off::Flags120); }) && (f120 & kRemovalDoneBit) == 0) {
            ++g_freedRemovalNotes;
            ScriptCensusNoteFreedActor(actor, "party removal", true);
            RideTwinForget(actor);
            HostWorldForgetPartyBody(actor);
        }
    }
    g_origPartyRemoval(actor);
}

// Count and log only: exe+0x3DA250(child) detaches a child from the parent its +0x6A0 handle names (24 call sites:
// scripts' trap_obj_detach and attach, the child's own removal, the finalizers, dead_parent.cpp, grab_sync.cpp). When
// that parent's block is a filled (freed) one the game reads [parent+0x8B8] and would fault at exe+0x3DA309. Nothing
// is refused here.
using DetachFn = void(__fastcall*)(std::uintptr_t);
DetachFn g_origDetach = nullptr;

void __fastcall OnDetachCount(std::uintptr_t child) {
    if (child) {
        ++g_detachCalls;
        Dword handle = 0, selfHandle = 0;
        Addr parent = 0, resolved = 0;
        std::uint64_t childHead = 0;
        const bool read = RunGuarded([&] {
            handle = Peek<Dword>(child + 0x6A0);
            if (handle == 0) return;
            parent = ResolveHandle(handle);
            if (!parent) return;
            selfHandle = Peek<Dword>(parent + 4);
            resolved = ResolveHandle(selfHandle);
            childHead = Peek<std::uint64_t>(parent + 0x230);
        });
        if (read && parent) {
            const capture_guard::Verdict v = capture_guard::ActorVerdict(parent, selfHandle, resolved, childHead);
            if (v != capture_guard::Verdict::Live) {
                ++g_detachStaleParents;
                if (freed_actor::ShouldLog(g_detachStaleParents)) {
                    char who[64];
                    ActorLabel(child, who, sizeof(who));
                    LogLine("census: detach of %s (exe+0x%llX) names a parent block that is not a live actor (exe+0x%llX, verdict %d): "
                        "the game's detach would read through it (exe+0x3DA309); count only, nothing refused; %u such detaches in %u"
                        "",
                        who, static_cast<unsigned long long>(child - GameBase()), static_cast<unsigned long long>(parent - GameBase()),
                        static_cast<int>(v), g_detachStaleParents, g_detachCalls);
                }
            }
        }
    }
    g_origDetach(child);
}

// Log only: a script captures one of the two friend-table actors (Donald's or Goofy's place). One line per
// (grabber, victim) pair.
void NoteFriendCapture(const Qword* args) {
    if (g_friendCaptureLines >= 60) return;
    Addr grabber = 0, victim = 0, cell0 = 0, cell1 = 0;
    RunGuarded([&] {
        grabber = ResolveHandle(static_cast<Dword>(args[0]));
        if (grabber) grabber = ResolveHandle(Peek<Dword>(grabber + 4));
        victim = ResolveHandle(static_cast<Dword>(args[1]));
        if (victim) victim = ResolveHandle(Peek<Dword>(victim + 4));
        cell0 = Peek<Addr>(GameBase() + 0x2A239B0);
        cell1 = Peek<Addr>(GameBase() + 0x2A239B8);
    });
    if (!victim || (victim != cell0 && victim != cell1)) return;
    static Addr seen[64][2];
    for (int i = 0; i < 64 && seen[i][0]; ++i)
        if (seen[i][0] == grabber && seen[i][1] == victim) return;
    for (int i = 0; i < 64; ++i)
        if (!seen[i][0]) {
            seen[i][0] = grabber;
            seen[i][1] = victim;
            break;
        }
    ++g_friendCaptureLines;
    char who[64], what[64];
    ActorLabel(grabber, who, sizeof(who));
    ActorLabel(victim, what, sizeof(what));
    LogLine("census: %s captures %s (friend cell %d, exe+0x%llX, motion %u)", who, what, victim == cell0 ? 0 : 1,
        static_cast<unsigned long long>(victim - GameBase()), static_cast<Dword>(args[2]));
}

// Every hooked script call lands here.
void OnScriptCall(int trapSlot, Qword* args) {
    TrapStats& stats = g_trapStats[trapSlot];
    const TrapEntry& entry = kTraps[trapSlot];
    if (!CoopOn()) {
        reinterpret_cast<ScriptCallFn>(stats.real)(args);
        return;
    }
    ++stats.count;
    if (stats.epoch != g_roomEpoch) {
        stats.epoch = g_roomEpoch;
        stats.linesThisRoom = stats.diffsThisRoom = stats.repeatRun = 0;
        stats.lastHash = 0;
    }
    const ScriptCallFn original = reinterpret_cast<ScriptCallFn>(stats.real);
    const int table = entry.table, index = entry.index;

    if (SwallowFreedActor(entry, args)) return;
    if (table == 1 && index == 29 && SwallowDeadCapture(args)) return;
    if (table == 1 && index == 29) NoteFriendCapture(args);
    if (CommandShareLateReceiver(table, index, args)) return;
    if (SwallowMissingHandle(trapSlot, entry, args)) return;
    if (table == 1) PairPlayerCall(entry, args, original);
    if (RikuHoldOnCall(table, index, args)) return;

    const bool returnsValue = (entry.flags & kReturnsValueBit) != 0;
    int argc = static_cast<int>(entry.flags & kArgCountMask);
    if (argc > 16) argc = 16;
    const Dword lineCap = (returnsValue && !stats.makes) ? 12u : 300u;
    const bool wantLine = g_trapLogOn && !stats.quiet && stats.linesThisRoom < lineCap;
    const bool wantMirror = EnemyReplayWants(table, index);
    BossMoveShareOnCall(table, index, args);
    if (GrabShareShotRuns(table, index) || GrabShareOnBody(table, index, args)) {
        original(args);
        reinterpret_cast<Dword*>(args)[0] = 1;
        return;
    }
    if (GrabShareHolds(table, index, args) || CommandShareHolds(table, index, args) ||
        MissionShareHolds(table, index, args))
        return;
    const bool wantUnsent =
        !wantMirror && !stats.unsentSkip && g_unsentLineTotal < 2000 && NetLinkIsHost();

    if (g_nesting < kMaxNesting) {
        g_active[g_nesting].trapIdx = trapSlot;
        g_active[g_nesting].args = args;
    }
    if (g_nesting == 0) g_activeThread = GetCurrentThreadId();
    ++g_nesting;

    const bool isStarRead = table == 1 && index == 225;
    if (!wantLine && !wantMirror && !wantUnsent) {
        const Qword firstArg = args[0];
        original(args);
        --g_nesting;
        GrabShareAfterStopAll(table, index, args);
        if (isStarRead) ReportStarRead(firstArg, args[0]);
        return;
    }

    Qword in[16];
    for (int i = 0; i < argc; ++i) in[i] = args[i];
    const Addr owner = (wantLine || wantUnsent) ? RunningScriptActor() : 0;
    const int pc = wantLine ? RunningScriptPc() : 0;
    const Addr firstActor = (wantLine && !returnsValue && argc > 0) ? ActorFromArg(in[0]) : 0;
    char diff[400];
    diff[0] = 0;
    if (firstActor && stats.diffsThisRoom < 6) {
        ++stats.diffsThisRoom;
        CallAndDescribeChanges(original, args, firstActor, diff, sizeof(diff));
    } else {
        original(args);
    }
    --g_nesting;
    GrabShareAfterStopAll(table, index, in);
    if (isStarRead) ReportStarRead(in[0], args[0]);
    if (wantMirror) EnemyReplayOnTrap(table, index, in, argc, returnsValue ? args[0] : 0);
    if (wantUnsent) LogUnsentCall(trapSlot, owner, in, argc);
    if (!wantLine) return;
    LogScriptCall(stats, entry, owner, pc, in, argc, returnsValue, args, diff);
}

template <std::size_t Slot>
void __fastcall CallThunk(Qword* args) {
    OnScriptCall(static_cast<int>(Slot), args);
}

template <std::size_t... Slots>
constexpr std::array<ScriptCallFn, sizeof...(Slots)> BuildThunks(std::index_sequence<Slots...>) {
    return {&CallThunk<Slots>...};
}

const auto kThunkTable = BuildThunks(std::make_index_sequence<kTrapSlots>());

// Says which module a redirected table entry now points into.
void LogForeignRedirect(const TrapEntry& entry, Qword fn) {
    HMODULE module = nullptr;
    char path[MAX_PATH] = {};
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(fn), &module) &&
        module)
        GetModuleFileNameA(module, path, MAX_PATH);
    const char* lastSlash = std::strrchr(path, '\\');
    const char* moduleName = path[0] ? (lastSlash ? lastSlash + 1 : path) : "?";
    LogLine("trap log: %u/%u %s already goes to %s+0x%llX (redirected before us); logged in front of it",
        static_cast<unsigned>(entry.table), static_cast<unsigned>(entry.index), entry.callName, moduleName,
        static_cast<unsigned long long>(module ? fn - reinterpret_cast<Addr>(module) : fn));
}

// Swaps a thunk into the game's call table entry.
bool PatchTableEntry(Addr entryAddress, Addr thunk) {
    DWORD oldProtect = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(entryAddress), 8, PAGE_READWRITE, &oldProtect)) return false;
    InterlockedExchange64(reinterpret_cast<volatile LONG64*>(entryAddress), static_cast<LONG64>(thunk));
    DWORD unused = 0;
    VirtualProtect(reinterpret_cast<void*>(entryAddress), 8, oldProtect, &unused);
    return true;
}

void InstallCallThunks() {
    const Addr base = GameBase();
    int patched = 0, skipped = 0;
    HandleCallOf(0);  // the missing-handle guard's map, before the first thunk is live
    for (int slot = 0; slot < kTrapSlots; ++slot) {
        const TrapEntry& entry = kTraps[slot];
        const Addr tableStart = static_cast<Addr>(Peek<Qword>(base + rva::TrapTableArray + 8 * entry.table));
        if (!IsExeAddress(tableStart)) {
            ++skipped;
            continue;
        }
        const Addr entryAddress = tableStart + 16 * entry.index;
        const Qword fn = Peek<Qword>(entryAddress);
        if (Peek<Dword>(entryAddress + 8) != entry.flags || fn == 0) {
            const bool mayReport = skipped < 5;
            ++skipped;
            if (mayReport)
                LogLine("trap log: %u/%u %s: entry differs (flags 0x%X, fn 0x%llX); not logged",
                    static_cast<unsigned>(entry.table), static_cast<unsigned>(entry.index), entry.callName,
                    Peek<Dword>(entryAddress + 8), static_cast<unsigned long long>(fn));
            continue;
        }
        if (fn <= base + 0x1000 || fn >= base + 0x579000) LogForeignRedirect(entry, fn);
        TrapStats& stats = g_trapStats[slot];
        stats.real = reinterpret_cast<void*>(fn);
        stats.quiet = IsNoisyCall(entry.callName);
        stats.makes = IsCreatingCall(entry.callName);
        stats.unsentSkip = UnsentLogIgnores(entry.table, entry.index, entry.callName, stats.quiet, stats.makes,
                                            (entry.flags & kReturnsValueBit) != 0);
        if (!PatchTableEntry(entryAddress, reinterpret_cast<Addr>(kThunkTable[slot]))) {
            ++skipped;
            continue;
        }
        ++patched;
    }
    LogLine("trap log: %d of %d script calls logged (%d skipped)", patched, kTrapSlots, skipped);
}

// Once every ten seconds: how many times each call ran since the last report, most used first.
void ReportCallCounts() {
    const ULONGLONG nowMs = GetTickCount64();
    if (nowMs - g_countsAt < 10000) return;
    g_countsAt = nowMs;
    unsigned long long sum = 0;
    int distinct = 0;
    for (const TrapStats& stats : g_trapStats) {
        if (!stats.count) continue;
        sum += stats.count;
        ++distinct;
    }
    if (sum == 0) return;
    const Dword room = RoomFromGame();
    LogLine("trap counts, last 10 s: %llu calls, %d different, room 0x%02X/0x%02X", sum, distinct, room >> 8,
        room & 0xFF);
    char line[400];
    std::size_t len = 0;
    line[0] = 0;
    for (;;) {
        int busiest = -1;
        for (int slot = 0; slot < kTrapSlots; ++slot) {
            if (!g_trapStats[slot].count) continue;
            if (busiest < 0 || g_trapStats[slot].count > g_trapStats[busiest].count) busiest = slot;
        }
        if (busiest < 0) break;
        const char* shown = kTraps[busiest].callName;
        if (std::strncmp(shown, "trap_", 5) == 0) shown += 5;
        len += std::snprintf(line + len, sizeof(line) - len, "%s%s %u", len == 0 ? "  " : ", ", shown,
                             g_trapStats[busiest].count);
        g_trapStats[busiest].count = 0;
        if (len > 300) {
            LogLine("%s", line);
            len = 0;
            line[0] = 0;
        }
    }
    if (len > 0) LogLine("%s", line);
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// Exported functions
// ---------------------------------------------------------------------------------------------
std::uint32_t ScriptCensusDeadEffectKills() { return g_deadEffectKills; }
std::uint32_t ScriptCensusLiveEffectKills() { return g_liveEffectKills; }
std::uint32_t ScriptCensusEndedEffectKills() { return g_endedEffectKills; }
void ScriptCensusEffectKillsOf(std::uintptr_t actor, std::uint32_t* refused, std::uint32_t* endedLetThrough, std::uint32_t* lastRefusedSlot) {
    const EffectKillTally* t = TallyFor(actor, false);
    *refused = t ? t->refused : 0;
    *endedLetThrough = t ? t->endedLetThrough : 0;
    *lastRefusedSlot = t ? t->lastRefusedSlot : 0;
}

// Called with an actor the game is about to free (the actor-free hook) or has cleared from a friend cell.
void ScriptCensusNoteFreedActor(std::uintptr_t actor, const char* how, bool anyTeam) {
    if (!actor) return;
    Dword team = 99;
    ActorFacts facts = {};
    const bool read = RunGuarded([&] { team = Peek<Dword>(actor + off::Team); });
    if (!anyTeam && !(read && team <= 1)) return;  // enemies and effects are freed all the time: the ring is for the party's side
    if (read) ReadActorFacts(actor, facts);
    const std::uint64_t noteTick = GetTickCount64();
    freed_actor::SharedRing().Note(actor, noteTick);
    ++g_freedNotes;
    MaybeLogFreedStats(noteTick);
    // The actor's controller file words and model pointer go on the line (and are remembered for the release guard)
    char files[220] = "";
    FormLookNoteEndingActor(actor, g_freedNotes <= 40 ? files : nullptr, sizeof files);  // the text only for the lines that are logged
    if (g_freedNotes <= 40)
        LogLine("census: noted removed actor exe+0x%llX (%s, team %u, %s object 0x%X, %u noted so far; %s)",
            static_cast<unsigned long long>(actor - GameBase()), how, read ? team : 99u, read ? facts.modelName : "?",
            facts.objId, g_freedNotes, files);
}

void ScriptCensusInit() {
    g_censusOn = SettingInt("KH2COOP_CENSUS", 0) == 1;
    g_trapLogOn = SettingInt("KH2COOP_TRAP_LOG", 0) == 1;
    g_starLogOn = SettingInt("KH2COOP_STAR_LOG", 0) == 1;

    LogLine("world census (research): census %s, script call log %s; the host logs calls not sent; script call thunks for the world mirror",
        g_censusOn ? "on" : "off", g_trapLogOn ? "on" : "off");

    InstallCallThunks();

    {
        static const Byte removalPrologue[18] = {0x40, 0x55, 0x48, 0x83, 0xEC, 0x20, 0x8B, 0x81, 0x20,
                                                 0x01, 0x00, 0x00, 0x48, 0x8B, 0xE9, 0xC1, 0xE8, 0x1C};
        InstallHook(0x3D6770, removalPrologue, sizeof(removalPrologue), reinterpret_cast<void*>(&OnPartyRemoval),
                     reinterpret_cast<void**>(&g_origPartyRemoval), "party body removal (freed-actor ring feed)");
    }
    {
        static const Byte detachPrologue[10] = {0x40, 0x57, 0x48, 0x83, 0xEC, 0x70, 0xF3, 0x0F, 0x10, 0x05};
        InstallHook(0x3DA250, detachPrologue, sizeof(detachPrologue), reinterpret_cast<void*>(&OnDetachCount),
                     reinterpret_cast<void**>(&g_origDetach), "child detach (stale-parent count)");
    }

    static const Byte factoryPrologue[10] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x40};
    InstallHook(rva::kFactory, factoryPrologue, sizeof(factoryPrologue), reinterpret_cast<void*>(&OnObjectFactory),
                 reinterpret_cast<void**>(&g_origFactory), "actor factory (census, objects' makers)");
}

void ScriptCensusFrame() {
    if (!g_censusOn && !g_trapLogOn) return;
    ++g_tick;
    CensusTick();
    if (g_trapLogOn) ReportCallCounts();
}

void* ScriptCensusTrapReal(int table, int index) {
    const int slot = TrapSlot(table, index);
    if (slot < 0) return nullptr;
    if (g_trapStats[slot].real) return g_trapStats[slot].real;
    const Addr tableStart = static_cast<Addr>(Peek<Qword>(GameBase() + rva::TrapTableArray + 8 * table));
    if (!IsExeAddress(tableStart)) return nullptr;
    return reinterpret_cast<void*>(static_cast<Addr>(Peek<Qword>(tableStart + 16 * index)));
}

const char* ScriptCensusTrapName(int table, int index) {
    const int slot = TrapSlot(table, index);
    return slot >= 0 ? kTraps[slot].callName : "?";
}

std::uintptr_t ScriptCensusScriptActor() {
    return RunningScriptActor();
}

namespace {

// Formats up to argc arguments of an active call; stops quietly if memory turns unreadable.
void ActiveCallArgsText(const Qword* args, int argc, char* text, int cap) {
    int used = 0;
    text[0] = 0;
    const bool readable = RunGuarded([&] {
        for (int i = 0; i < argc && used < cap - 64; ++i) {
            if (i) used += std::snprintf(text + used, cap - used, ", ");
            used += ArgText(args[i], text + used, cap - used);
        }
    });
    if (!readable) std::snprintf(text + used, cap - used, "(arguments not readable)");
}

}  // namespace

void ScriptCensusLogCrashCall() {
    if (g_nesting <= 0 || GetCurrentThreadId() != g_activeThread) return;
    const int depth = std::min(g_nesting, kMaxNesting);
    for (int level = depth - 1; level >= 0; --level) {
        const int slot = g_active[level].trapIdx;
        if (slot < 0 || slot >= kTrapSlots) continue;
        const TrapEntry& entry = kTraps[slot];
        const int argc = std::min(static_cast<int>(entry.flags & kArgCountMask), 8);
        char argText[400];
        ActiveCallArgsText(g_active[level].args, argc, argText, sizeof(argText));
        const bool innermost = level == depth - 1;
        char owner[64] = "?";
        if (innermost) ActorLabel(RunningScriptActor(), owner, sizeof(owner));
        LogLine("  in script call %d/%d %s(%s)%s%s, pc %d", static_cast<int>(entry.table),
            static_cast<int>(entry.index), entry.callName, argText, innermost ? " by " : " (an outer call)",
            innermost ? owner : "", innermost ? RunningScriptPc() : -1);
    }
}

std::uintptr_t ScriptCensusMadeBy(std::uintptr_t actor) {
    if (!actor) return 0;
    Dword objId = 0;
    bool inExe = false;
    const bool readable = RunGuarded([&] {
        const Addr row = Peek<Addr>(actor + off::ObjectRow);
        inExe = IsExeAddress(row);
        if (inExe) objId = Peek<Dword>(row);
    });
    if (!readable || !inExe) return 0;
    const unsigned stored = std::min(g_ownerCursor, kOwnerCapacity);
    for (unsigned i = 0; i < stored; ++i) {
        const OwnerRecord& rec = g_ownerRing[i];
        if (rec.actor == actor && (rec.objId & 0xFFFF) == (objId & 0xFFFF)) return rec.owner;
    }
    return 0;
}

}  // namespace kh2coop
