// Cutscene doubles: in story scenes the other players' Sora appears next to the local one.
//
// Right before a scene starts (and only while the party link has recent data) the scene's command
// script is scanned and a longer replacement is built. Each command aimed at a Sora or Keyblade
// actor gets repeated for a fresh stand-in actor id that is shifted sideways. The game is handed the
// replacement instead of the original. This file never sends anything over the network; the link is
// only consulted for how recently the party was heard from.
//
// The puppet code must not treat a stand-in as one of its own avatars, so SceneDoubleIsTwin lets it
// ask whether a scene actor id belongs to us.
//
// Settings in kh2coop_player.ini: CUTSCENE_TWIN (default 1), SCENE_LOG (default 1) and TWIN_TRACE
// (default 0; debugging only: hardware write watches plus per-command logging).

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "avatar_link.hpp"
#include "common.hpp"
#include "cutscene_twin.hpp"
#include "party_link.hpp"
#include "reaction_sync.hpp"
#include "shared_move.hpp"
#include "world_census.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

using Byte = std::uint8_t;
using Word = std::uint16_t;
using Dword = std::uint32_t;
using Qword = std::uint64_t;
using Addr = std::uintptr_t;

// ---------------------------------------------------------------------------------------------
// Addresses and layouts taken from the game executable
// ---------------------------------------------------------------------------------------------
constexpr Addr kRvaSceneStart = 0x2CC4B0;      // starts a scene from its script
constexpr Addr kRvaAnimCommand = 0x2D2160;     // handler of the play-animation command; spawns the actor
constexpr Addr kFindSceneActor = static_cast<Addr>(::kh2coop::offsets::kFindSceneActor);     // actor id -> int[10] row (object, id, handle, ...) or null
constexpr Addr kRvaHandleToObject = 0x4AD270;  // handle -> live object, 0 when gone
constexpr Addr kObjTable = static_cast<Addr>(::kh2coop::offsets::kObjTable);    // u32 version, u32 count, then 0x60 byte rows
constexpr Addr kRvaCharacterSlots = 0x2A25300; // one u16 per character; slot 0 is the controlled body
constexpr Word kRoxasBodyId = 0x5A;
constexpr Addr kRvaPositionCommand = 0x2D0BD0; // handler of the actor-position command (debug trace only)
constexpr Addr kRvaSceneFrame = 0xB64F98;      // u32 frame counter of the running scene
constexpr Addr kNow = static_cast<Addr>(::kh2coop::offsets::kNow);       // small block summarised in the scene log

constexpr Word kCmdSetActor = 0x01;
constexpr Word kCmdActorPosition = 0x02;
constexpr Word kCmdSpline = 0x1F;
constexpr Word kCmdPosMove = 0x47;
constexpr Word kCmdIgnored = 0x03;  // the map command: neither handler we care about reacts to it

constexpr Dword kSceneActorLimit = 0x40;
constexpr Dword kScriptByteLimit = 1u << 20;
constexpr float kStepDistance = 90.0f;
constexpr Dword kLinkFreshMs = 5000;
constexpr int kOriginalsMax = 8;                       // Sora and Keyblade actors per scene that get doubles
constexpr int kDoublesPerOriginalMax = kPartyPlayerCount - 1;  // one double for each other player
constexpr int kDoubleTableSize = kOriginalsMax * kDoublesPerOriginalMax;
constexpr Dword kObjectRowBytes = 0x60;
constexpr Dword kObjectRowLimit = 8192;

const Byte kSigSceneStart[16] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C,
                                 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57};
const Byte kSigAnimCommand[13] = {0x40, 0x56, 0x48, 0x83, 0xEC, 0x30, 0x48,
                                  0x8B, 0xF1, 0x0F, 0xB7, 0x49, 0x04};
const Byte kSigPositionCommand[13] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x55, 0x48,
                                      0x8B, 0xEC, 0x48, 0x83, 0xEC, 0x50};

using SceneStartFn = Qword(__fastcall*)(Addr script, Qword p2, Qword p3, Qword p4, Qword p5, Dword p6, Dword p7);
using CommandFn = void(__fastcall*)(Addr cmd, Addr task);
using ActorLookupFn = int*(__fastcall*)(int id);
using HandleToObjectFn = Addr(__fastcall*)(Dword handle);

// ---------------------------------------------------------------------------------------------
// Module state
// ---------------------------------------------------------------------------------------------
SceneStartFn gOrigSceneStart = nullptr;
CommandFn gOrigAnimCommand = nullptr;
CommandFn gOrigPositionCommand = nullptr;

bool gLogScenes = false;
bool gActive = false;

std::vector<Byte> gScriptBuf[2];  // the two replacement buffers, alternated per scene
int gActiveBuf = 0;

struct DoubleLink {
    std::int16_t source;  // actor id of the original
    std::int16_t actor;   // actor id given to the double
};
static_assert(sizeof(DoubleLink) == 4, "DoubleLink must stay two shorts");
DoubleLink gDoubles[kDoubleTableSize];  // double k of original i lives at i * gPerOriginal + k
int gDoubleCount = 0;
int gPerOriginal = 1;  // doubles per original in the current scene
bool gDoublesDisabled = false;
bool gPlayerIsRoxas = false;

// Debug trace bookkeeping
struct WatchHit {
    int slot;
    Addr ip;
    Addr callers[3];
    Dword hits;
    Dword firstFrame;
    Dword lastFrame;
    Qword lastValue;
};
constexpr int kWatchHitMax = 64;
const char* const kWatchNames[4] = {"twin motion ptr", "twin pos x", "Sora motion ptr", "Sora pos x"};
const unsigned kWatchBytes[4] = {8, 4, 8, 4};

bool gTraceOn = false;
volatile bool gWatchLive = false;
Dword gTraceTick = 0;
Dword gWatchStartTick = 0;
Addr gWatchTarget[4] = {0, 0, 0, 0};
void* gVehHandle = nullptr;
WatchHit gWatchHits[kWatchHitMax];
volatile LONG gWatchHitCount = 0;
Dword gWatchReported[kWatchHitMax] = {};

// ---------------------------------------------------------------------------------------------
// Memory access
// ---------------------------------------------------------------------------------------------
template <typename T>
T ReadAt(Addr where) {
    T value;
    std::memcpy(&value, reinterpret_cast<const void*>(where), sizeof(T));
    return value;
}

template <typename T>
void WriteInto(Byte* buffer, size_t offset, T value) {
    std::memcpy(buffer + offset, &value, sizeof(T));
}

// ---------------------------------------------------------------------------------------------
// Which commands carry an actor id, and where
// ---------------------------------------------------------------------------------------------
struct ActorFieldEntry {
    Word type;
    int offset;
};

// Offsets count from the start of the command including its 4 byte header. The set-actor command
// is left out because it also carries an object id; it is handled separately by the callers.
const ActorFieldEntry kActorFields[] = {
    {0x02, 0x24}, {0x0B, 0x08}, {0x0D, 0x08}, {0x0E, 0x0C}, {0x19, 0x06},
    {0x1A, 0x06}, {0x1C, 0x08}, {0x1F, 0x04}, {0x28, 0x06}, {0x29, 0x06},
    {0x2C, 0x0E}, {0x36, 0x06}, {0x37, 0x06}, {0x3A, 0x06}, {0x47, 0x04},
};

int ActorIdOffset(Word type) {
    for (const ActorFieldEntry& e : kActorFields)
        if (e.type == type) return e.offset;
    return -1;
}

// ---------------------------------------------------------------------------------------------
// Recognising actors by object name
// ---------------------------------------------------------------------------------------------
bool NameIs(const char* name, const char* exact) { return std::strcmp(name, exact) == 0; }
bool NameStarts(const char* name, const char* prefix) {
    return std::strncmp(name, prefix, std::strlen(prefix)) == 0;
}

bool LooksLikeSora(const char* name) {
    static const char* const exact[] = {"P_EX120", "H_EX790", "P_EX100", "H_EX500"};
    if (NameStarts(name, "ACTOR_SORA")) return true;
    for (const char* e : exact)
        if (NameIs(name, e)) return true;
    return false;
}

// The pajama Roxas of the morning scenes in his room (P_EX110_NPC_PAJAMAS, H_EX510_PAJAMAS) counts too.
bool LooksLikeRoxas(const char* name) {
    return NameIs(name, "P_EX110") || NameIs(name, "H_EX510") || NameStarts(name, "ACTOR_ROXAS") ||
           NameIs(name, "P_EX110_NPC_PAJAMAS") || NameIs(name, "H_EX510_PAJAMAS");
}

bool LooksLikeControlledBody(const char* name) {
    return gPlayerIsRoxas ? LooksLikeRoxas(name) : LooksLikeSora(name);
}

// The Keyblade goes along with whichever character is controlled.
bool LooksLikeKeyblade(const char* name) {
    return NameStarts(name, "SORA_WEAPON") || NameStarts(name, "W_EX010");
}

// Looks an object id up in the game's object table; empty string when absent.
const char* ObjectNameFor(int objectId) {
    const Addr table = GameBase() + kObjTable;
    Dword rows = ReadAt<Dword>(table + 4);
    rows = rows < kObjectRowLimit ? rows : kObjectRowLimit;
    Addr rowAddr = table + 8;
    for (Dword n = 0; n < rows; ++n, rowAddr += kObjectRowBytes) {
        if (ReadAt<Dword>(rowAddr) == static_cast<Dword>(objectId)) return reinterpret_cast<const char*>(rowAddr + 8);
    }
    return "";
}

// ---------------------------------------------------------------------------------------------
// Double bookkeeping
// ---------------------------------------------------------------------------------------------
int DoubleFor(int sourceId) {
    int found = -1;
    for (int i = 0; i < gDoubleCount && found < 0; ++i)
        if (gDoubles[i].source == sourceId) found = gDoubles[i].actor;
    return found;
}

bool IsDoubleActor(int actorId) {
    for (int i = 0; i < gDoubleCount; ++i) {
        if (gDoubles[i].actor == actorId) return true;
    }
    return false;
}

// Sideways offset of double number k, counted in steps along the facing direction's right-hand side:
// 1 step right, 1 left, 2 right, 2 left, 3 right. Together with the original that makes a row of six.
float StepsForDouble(int k) {
    const float step = static_cast<float>(k / 2 + 1);
    return (k % 2) == 0 ? step : -step;
}

// Shifts a position stored at `offset` (x there, z eight bytes later, y untouched) across the
// facing direction by `steps` steps.
void ShiftPosition(Byte* command, size_t offset, float facingDegrees, float steps) {
    const Addr base = reinterpret_cast<Addr>(command);
    const float radians = facingDegrees * 3.14159265f / 180.0f;
    float px = ReadAt<float>(base + offset);
    float pz = ReadAt<float>(base + offset + 8);
    px += std::cos(radians) * kStepDistance * steps;
    pz -= std::sin(radians) * kStepDistance * steps;
    WriteInto<float>(command, offset, px);
    WriteInto<float>(command, offset + 8, pz);
}

// ---------------------------------------------------------------------------------------------
// Constructing the replacement script
// ---------------------------------------------------------------------------------------------
struct ScriptScan {
    Dword bytes = 0;     // script length without the terminator
    int highestId = -1;  // largest actor id declared
    Dword declared = 0;  // set-actor commands seen
    int originalCount = 0;
    std::int16_t originals[kOriginalsMax];
};

// First pass: measure the script, list the actors worth doubling. Returns false with `why` set
// when the scene must stay untouched.
bool ScanScript(Addr script, ScriptScan& scan, const char*& why) {
    static char seenNames[200];
    static char noPlayerText[260];
    seenNames[0] = 0;
    bool hasPlayer = false;

    for (;;) {
        if (scan.bytes + 4 > kScriptByteLimit) {
            why = "no end found";
            return false;
        }
        const Word cmdSize = ReadAt<Word>(script + scan.bytes);
        if (cmdSize == 0) break;
        if (cmdSize < 4 || (cmdSize & 1)) {
            why = "odd command size";
            return false;
        }
        if (ReadAt<Word>(script + scan.bytes + 2) == kCmdSetActor && cmdSize >= 8) {
            const int objectId = ReadAt<std::int16_t>(script + scan.bytes + 4);
            const int actorId = ReadAt<std::int16_t>(script + scan.bytes + 6);
            ++scan.declared;
            if (actorId > scan.highestId) scan.highestId = actorId;
            const char* modelName = ObjectNameFor(objectId);

            const size_t filled = std::strlen(seenNames);
            if (filled + 20 < sizeof(seenNames) && std::strstr(seenNames, modelName) == nullptr) {
                std::snprintf(seenNames + filled, sizeof(seenNames) - filled, "%s%.16s", filled ? " " : "", modelName);
            }

            const bool isBody = LooksLikeControlledBody(modelName);
            if (isBody || LooksLikeKeyblade(modelName)) {
                if (scan.originalCount == kOriginalsMax) {
                    why = "too many Sora actors";
                    return false;
                }
                if (isBody) hasPlayer = true;
                scan.originals[scan.originalCount++] = static_cast<std::int16_t>(actorId);
            }
        }
        scan.bytes += cmdSize;
    }

    if (!hasPlayer) {
        std::snprintf(noPlayerText, sizeof(noPlayerText), "no %s in this scene; its actors: %s",
                      gPlayerIsRoxas ? "Roxas" : "Sora", seenNames[0] ? seenNames : "none");
        why = noPlayerText;
        return false;
    }
    return true;
}

// Second pass: copy every command, and straight after each one aimed at an original add its doubles.
void EmitScript(Addr script, const ScriptScan& scan, std::vector<Byte>& out, Dword& added, Dword& splinesSkipped) {
    out.clear();
    out.reserve(static_cast<size_t>(scan.bytes) * 2 + 2);
    added = 0;
    splinesSkipped = 0;

    for (Dword pos = 0; pos < scan.bytes;) {
        const Word cmdSize = ReadAt<Word>(script + pos);
        const Word cmdType = ReadAt<Word>(script + pos + 2);
        const Byte* cmdStart = reinterpret_cast<const Byte*>(script + pos);
        out.insert(out.end(), cmdStart, cmdStart + cmdSize);

        const int idOffset = (cmdType == kCmdSetActor) ? 6 : ActorIdOffset(cmdType);
        int firstDouble = -1;
        if (idOffset >= 0 && idOffset + 2 <= cmdSize) {
            const int target = ReadAt<std::int16_t>(script + pos + idOffset);
            for (int i = 0; i < gDoubleCount; ++i) {
                if (gDoubles[i].source == target) {
                    firstDouble = i;
                    break;
                }
            }
        }

        if (firstDouble >= 0) {
            if (cmdType == kCmdSpline) {
                ++splinesSkipped;
            } else {
                for (int k = 0; k < gPerOriginal; ++k) {
                    const size_t copyAt = out.size();
                    out.insert(out.end(), cmdStart, cmdStart + cmdSize);
                    Byte* dup = out.data() + copyAt;
                    WriteInto<std::int16_t>(dup, static_cast<size_t>(idOffset), gDoubles[firstDouble + k].actor);
                    if (cmdType == kCmdActorPosition && cmdSize >= 0x28) {
                        ShiftPosition(dup, 0x08, ReadAt<float>(script + pos + 0x18), StepsForDouble(k));
                    } else if (cmdType == kCmdPosMove && cmdSize >= 0x2C) {
                        const float facing = ReadAt<float>(script + pos + 0x24);
                        ShiftPosition(dup, 0x08, facing, StepsForDouble(k));
                        ShiftPosition(dup, 0x14, facing, StepsForDouble(k));
                    }
                    ++added;
                }
            }
        }
        pos += cmdSize;
    }
    out.push_back(0);
    out.push_back(0);
}

// `copies` is the number of other players (1..4); it shrinks when the scene's actor table lacks room.
bool CompileTwinCutsceneScript(Addr src, std::vector<Byte>& out, const char*& why, int copies) {
    gDoubleCount = 0;
    ScriptScan scan;
    if (!ScanScript(src, scan, why)) return false;

    // Give every original as many doubles as the actor table can take; a crowded scene gets fewer
    // doubles rather than none.
    copies = copies > kDoublesPerOriginalMax ? kDoublesPerOriginalMax : copies;
    copies = copies < 1 ? 1 : copies;
    const int requested = copies;
    while (copies > 0 && scan.declared + static_cast<Dword>(scan.originalCount * copies) > kSceneActorLimit) --copies;
    if (copies == 0) {
        why = "the scene's actor table would be full";
        return false;
    }
    gPerOriginal = copies;
    for (int i = 0; i < scan.originalCount; ++i) {
        for (int k = 0; k < copies; ++k) {
            gDoubles[gDoubleCount].source = scan.originals[i];
            gDoubles[gDoubleCount].actor = static_cast<std::int16_t>(scan.highestId + 1 + gDoubleCount);
            ++gDoubleCount;
        }
    }
    if (copies < requested)
        LogLine("cutscene twin: scene '%.20s' has room for %d of the %d other players only (its actor table)",
            reinterpret_cast<const char*>(src + 10), copies, requested);

    Dword added = 0;
    Dword splines = 0;
    EmitScript(src, scan, out, added, splines);

    LogLine("cutscene twin: scene '%.20s': %d Sora/Keyblade actors twinned %d time%s each (ids %d..%d), %u commands added, "
        "%u spline moves not copied",
        reinterpret_cast<const char*>(src + 10), scan.originalCount, gPerOriginal, gPerOriginal == 1 ? "" : "s",
        static_cast<int>(gDoubles[0].actor), static_cast<int>(gDoubles[gDoubleCount - 1].actor), added, splines);
    return true;
}

// ---------------------------------------------------------------------------------------------
// Scene actor lookup
// ---------------------------------------------------------------------------------------------
int* LookupActorRow(int id) { return reinterpret_cast<ActorLookupFn>(GameBase() + kFindSceneActor)(id); }

Addr HandleObject(Dword handle) { return reinterpret_cast<HandleToObjectFn>(GameBase() + kRvaHandleToObject)(handle); }

Addr LiveActor(int id) {
    const int* row = LookupActorRow(id);
    return row ? HandleObject(static_cast<Dword>(row[2])) : 0;
}

// ---------------------------------------------------------------------------------------------
// Debug trace: hardware write watches on a double and its original
// ---------------------------------------------------------------------------------------------
LONG CALLBACK WatchExceptionHandler(EXCEPTION_POINTERS* info) {
    if (!gWatchLive) return EXCEPTION_CONTINUE_SEARCH;
    if (info->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT* regs = info->ContextRecord;
    if ((regs->Dr6 & 0xF) == 0) return EXCEPTION_CONTINUE_SEARCH;

    int slot = 0;
    for (; slot < 3; ++slot)
        if (regs->Dr6 & (1ull << slot)) break;
    regs->Dr6 = 0;

    const Addr exeStart = GameBase();
    const Addr exeEnd = exeStart + 0x579000;
    const Addr ipOffset = (regs->Rip > exeStart && regs->Rip < exeEnd) ? regs->Rip - exeStart : 0;

    Addr callers[3] = {0, 0, 0};
    int callerCount = 0;
    __try {
        const Addr* sp = reinterpret_cast<const Addr*>(regs->Rsp);
        for (int i = 0; i < 64 && callerCount < 3; ++i) {
            const Addr candidate = sp[i];
            if (candidate > exeStart && candidate < exeEnd) callers[callerCount++] = candidate - exeStart;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }

    Qword written = 0;
    __try {
        written = (kWatchBytes[slot] == 8) ? *reinterpret_cast<const Qword*>(gWatchTarget[slot])
                                           : *reinterpret_cast<const Dword*>(gWatchTarget[slot]);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }

    const LONG known = gWatchHitCount;
    for (LONG i = 0; i < known; ++i) {
        WatchHit& entry = gWatchHits[i];
        const bool same = entry.slot == slot && entry.ip == ipOffset && entry.callers[0] == callers[0] &&
                          entry.callers[1] == callers[1];
        if (!same) continue;
        ++entry.hits;
        entry.lastFrame = gTraceTick;
        entry.lastValue = written;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (known < kWatchHitMax) {
        WatchHit& entry = gWatchHits[known];
        entry.slot = slot;
        entry.ip = ipOffset;
        std::memcpy(entry.callers, callers, sizeof(callers));
        entry.hits = 1;
        entry.firstFrame = gTraceTick;
        entry.lastFrame = gTraceTick;
        entry.lastValue = written;
        gWatchHitCount = known + 1;
    }
    return EXCEPTION_CONTINUE_EXECUTION;
}

// Must sit first in the handler chain: a watch can fire inside a scene handler running on a fiber with
// a tiny stack, and any handler ahead of ours would overflow it.
void InstallWatchHandlerFirst() {
    if (gVehHandle) RemoveVectoredExceptionHandler(gVehHandle);
    gVehHandle = AddVectoredExceptionHandler(1, WatchExceptionHandler);
}

struct DebugRegJob {
    HANDLE target;
    bool enable;
};

DWORD WINAPI ProgramDebugRegisters(LPVOID arg) {
    const DebugRegJob* job = static_cast<const DebugRegJob*>(arg);
    if (SuspendThread(job->target) == static_cast<DWORD>(-1)) return 1;
    CONTEXT regs;
    std::memset(&regs, 0, sizeof(regs));
    regs.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (GetThreadContext(job->target, &regs)) {
        DWORD64 control = 0;
        DWORD64* addrRegs[4] = {&regs.Dr0, &regs.Dr1, &regs.Dr2, &regs.Dr3};
        for (int i = 0; i < 4; ++i) {
            *addrRegs[i] = job->enable ? gWatchTarget[i] : 0;
            if (!(job->enable && gWatchTarget[i])) continue;
            const DWORD64 sizeCode = (kWatchBytes[i] == 8) ? 2 : 3;
            control |= 1ull << (2 * i);             // enable this slot for the current thread
            control |= 1ull << (16 + 4 * i);        // trigger on writes
            control |= sizeCode << (18 + 4 * i);    // watched width
        }
        regs.Dr7 = job->enable ? control : 0;
        regs.Dr6 = 0;
        SetThreadContext(job->target, &regs);
    }
    ResumeThread(job->target);
    return 0;
}

void SetWatch(bool enable) {
    if (enable) InstallWatchHandlerFirst();
    gWatchLive = enable;

    HANDLE mainThread = nullptr;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &mainThread,
                         THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, 0))
        return;
    DebugRegJob job = {mainThread, enable};
    HANDLE helper = CreateThread(nullptr, 0, ProgramDebugRegisters, &job, 0, nullptr);
    if (helper) {
        WaitForSingleObject(helper, 1000);
        CloseHandle(helper);
    }
    CloseHandle(mainThread);
}

void ReportWatchHits(const char* phase) {
    bool titled = false;
    const LONG known = gWatchHitCount;
    for (LONG i = 0; i < known; ++i) {
        const WatchHit& entry = gWatchHits[i];
        if (entry.hits == gWatchReported[i]) continue;
        if (!titled) {
            LogLine("twin trace: writers (%s, frame %u):", phase, gTraceTick);
            titled = true;
        }
        LogLine("  %s after exe+0x%X, from exe+0x%X <- 0x%X <- 0x%X: x%u (frames %u-%u), last value 0x%llX",
            kWatchNames[entry.slot], static_cast<unsigned>(entry.ip), static_cast<unsigned>(entry.callers[0]),
            static_cast<unsigned>(entry.callers[1]), static_cast<unsigned>(entry.callers[2]), entry.hits,
            entry.firstFrame, entry.lastFrame, static_cast<unsigned long long>(entry.lastValue));
        gWatchReported[i] = entry.hits;
    }
}

void DescribeActor(char* dest, size_t capacity, Addr actor) {
    if (!actor) {
        std::snprintf(dest, capacity, "no actor");
        return;
    }
    __try {
        const float px = *reinterpret_cast<const float*>(actor + 0x670);
        const float py = *reinterpret_cast<const float*>(actor + 0x674);
        const float pz = *reinterpret_cast<const float*>(actor + 0x678);
        const Qword motionPtr = *reinterpret_cast<const Qword*>(actor + 0x170);
        const float animClock = *reinterpret_cast<const float*>(actor + 0x19C);
        std::snprintf(dest, capacity, "pos (%.0f, %.0f, %.0f) motion 0x%llX clock %.1f", px, py, pz,
                      static_cast<unsigned long long>(motionPtr), animClock);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        std::snprintf(dest, capacity, "unreadable");
    }
}

bool TraceWants(int id) { return gTraceOn && gDoubleCount && (DoubleFor(id) >= 0 || IsDoubleActor(id)); }

// Runs `handler` and logs the actor's state and the scene frame on both sides of the call.
void RunTraced(CommandFn handler, const char* label, Addr cmd, Addr task, int id, int frame) {
    char stateBefore[128];
    char stateAfter[128];
    const Dword frameBefore = ReadAt<Dword>(GameBase() + kRvaSceneFrame);
    const Addr actorBefore = LiveActor(id);
    DescribeActor(stateBefore, sizeof(stateBefore), actorBefore);
    handler(cmd, task);
    const Dword frameAfter = ReadAt<Dword>(GameBase() + kRvaSceneFrame);
    const Addr actorAfter = LiveActor(id);
    DescribeActor(stateAfter, sizeof(stateAfter), actorAfter);
    LogLine("twin trace: %s id %d frame %d (scene frame %u -> %u): actor 0x%llX %s -> actor 0x%llX %s", label, id,
        frame, frameBefore, frameAfter, static_cast<unsigned long long>(actorBefore), stateBefore,
        static_cast<unsigned long long>(actorAfter), stateAfter);
}

// ---------------------------------------------------------------------------------------------
// Turning the doubles off mid-scene
// ---------------------------------------------------------------------------------------------
// Neutralises every remaining command that names a double (from the command being run onwards, or
// the whole buffer when `from` is not inside it) so the scene finishes with the originals alone.
void DisableDoubles(Addr from, const char* reason) {
    if (gDoublesDisabled) return;
    gDoublesDisabled = true;

    Byte* buf = gScriptBuf[gActiveBuf].data();
    const size_t bufSize = gScriptBuf[gActiveBuf].size();
    const Addr bufStart = reinterpret_cast<Addr>(buf);
    size_t cursor = bufSize;
    if (buf && from >= bufStart && from < bufStart + bufSize) cursor = from - bufStart;

    Dword neutralised = 0;
    for (; cursor + 4 <= bufSize;) {
        const Word cmdSize = ReadAt<Word>(bufStart + cursor);
        if (cmdSize == 0) break;
        const Word cmdType = ReadAt<Word>(bufStart + cursor + 2);
        const int idOffset = ActorIdOffset(cmdType);
        const bool namesDouble =
            idOffset >= 0 && idOffset + 2 <= cmdSize && IsDoubleActor(ReadAt<std::int16_t>(bufStart + cursor + idOffset));
        if (namesDouble) {
            WriteInto<Word>(buf, cursor + 2, kCmdIgnored);
            ++neutralised;
        }
        cursor += cmdSize;
    }
    LogLine("cutscene twin: switched off for the rest of this scene (%s); %u commands skipped", reason, neutralised);
}

// ---------------------------------------------------------------------------------------------
// Hooks
// ---------------------------------------------------------------------------------------------

// Lets the other scene-aware modules know which scene is starting. Faults are swallowed.
void NotifySceneModules(Addr script) {
    __try {
        if (script) {
            const char* sceneName = reinterpret_cast<const char*>(script + 10);
            BossMoveShareOnScene(sceneName);
            CommandShareOnScene(sceneName);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Decides which script the game gets: the extended copy when the party link is fresh and the scene
// has a player actor, otherwise the untouched original.
Addr PickScript(Addr script) {
    Addr chosen = script;
    __try {
        const Dword silentMs = NetLinkPartyAgeMs();  // age of the party host's data, so a leaving P2 does not drop P3 / P4
        if (script && silentMs < kLinkFreshMs) {
            const int spare = gActiveBuf ^ 1;
            const char* reason = nullptr;
            const bool nowRoxas = *reinterpret_cast<volatile const Word*>(GameBase() + kRvaCharacterSlots) == kRoxasBodyId;
            if (nowRoxas != gPlayerIsRoxas) {
                LogLine("cutscene twin: the player is %s now: the twin goes to %s", nowRoxas ? "Roxas" : "Sora",
                    nowRoxas ? "the scene's Roxas (P_EX110 / H_EX510)" : "the scene's Sora");
                gPlayerIsRoxas = nowRoxas;
            }
            // One double per other player in the game: none for a friend who waits at the title.
            int otherPlayers = 0;
            for (unsigned mask = NetLinkPlayersInGame(); mask; mask &= mask - 1) ++otherPlayers;
            if (otherPlayers == 0) {
                gDoubleCount = 0;
                LogLine("cutscene twin: scene '%.20s' left as is (no other player is in the game)",
                    reinterpret_cast<const char*>(script + 10));
            } else if (CompileTwinCutsceneScript(script, gScriptBuf[spare], reason, otherPlayers)) {
                gActiveBuf = spare;
                gDoublesDisabled = false;
                chosen = reinterpret_cast<Addr>(gScriptBuf[spare].data());
            } else {
                gDoubleCount = 0;
                LogLine("cutscene twin: scene '%.20s' left as is (%s)", reinterpret_cast<const char*>(script + 10),
                    reason ? reason : "?");
            }
        } else {
            gDoubleCount = 0;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        gDoubleCount = 0;
        chosen = script;
        LogLine("cutscene twin: exception while reading the scene's script; left as is");
    }
    return chosen;
}

// Players in Cutscenes (CUTSCENE_TWIN in kh2coop_player.ini, default 1): read at every cutscene start, so the pause
// Config's row (and the title's Co-op Config) applies from the next cutscene; the saved value wins over the start's.
bool TwinWanted() {
    const int saved = SavedPlayerSettingInt("CUTSCENE_TWIN", -1);
    return (saved < 0 ? SettingInt("KH2COOP_CUTSCENE_TWIN", 1) : saved) == 1;
}
bool gTwinWanted = true;  // as last read (logged when it changes)

Qword __fastcall SceneStartHook(Addr script, Qword p2, Qword p3, Qword p4, Qword p5, Dword p6, Dword p7) {
    if (gWatchLive) {
        SetWatch(false);
        ReportWatchHits("next scene, watch off");
    }
    if (gLogScenes && script) {
        char callChain[200];
        CallStackText(callChain, sizeof(callChain), 0);
        const Addr info = GameBase() + kNow;
        LogLine("scene log: cutscene '%.20s' starts in 0x%02X/0x%02X programs %u/%u/%u; from %s",
            reinterpret_cast<const char*>(script + 10), static_cast<unsigned>(ReadAt<Byte>(info)),
            static_cast<unsigned>(ReadAt<Byte>(info + 1)), static_cast<unsigned>(ReadAt<Word>(info + 4)),
            static_cast<unsigned>(ReadAt<Word>(info + 6)), static_cast<unsigned>(ReadAt<Word>(info + 8)), callChain);
        if (std::strncmp(reinterpret_cast<const char*>(script + 10), "re_b_", 5) == 0)
            ScriptCensusLogCrashCall();  // the script call that starts a boss scene
    }
    NotifySceneModules(script);
    const bool wanted = TwinWanted();
    if (wanted != gTwinWanted)
        LogLine("cutscene twin: now %s (CUTSCENE_TWIN=%d in kh2coop_player.ini, from this cutscene on)", wanted ? "on" : "off",
            wanted ? 1 : 0);
    gTwinWanted = wanted;
    if (!wanted) gDoubleCount = 0;  // no twins in this scene: no actor id of it may pass for one
    const Addr toRun = wanted ? PickScript(script) : script;
    return gOrigSceneStart(toRun, p2, p3, p4, p5, p6, p7);
}

// Fetches a command's actor id and frame; the id comes back as -1 if the memory can't be read.
void FetchCommandFields(Addr cmd, int& actorId, int& frame, int idAt, int frameAt) {
    actorId = -1;
    frame = 0;
    __try {
        actorId = *reinterpret_cast<const std::int16_t*>(cmd + idAt);
        frame = *reinterpret_cast<const std::int16_t*>(cmd + frameAt);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        actorId = -1;
    }
}

// Calls the game's handler for a double's play command; false if it faulted.
bool InvokeDoublePlay(Addr cmd, Addr task, int id, int frame) {
    __try {
        if (gTraceOn) {
            RunTraced(gOrigAnimCommand, "play", cmd, task, id, frame);
        } else {
            gOrigAnimCommand(cmd, task);
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// After the handler ran: does the double have a live actor? On the first creation the trace watch is
// armed. This part deliberately has no fault guard of its own.
bool DoubleSpawned(int id, bool alreadyThere) {
    const int* row = LookupActorRow(id);
    if (!row) return false;
    if (!HandleObject(static_cast<Dword>(row[2]))) return false;
    if (gTraceOn && !alreadyThere && !gWatchLive) {
        int sourceId = -1;
        for (int i = 0; i < gDoubleCount; ++i)
            if (gDoubles[i].actor == id) sourceId = gDoubles[i].source;
        const Addr doubleActor = LiveActor(id);
        const Addr sourceActor = sourceId >= 0 ? LiveActor(sourceId) : 0;
        if (doubleActor && sourceActor) {
            gWatchTarget[0] = doubleActor + 0x170;
            gWatchTarget[1] = doubleActor + 0x670;
            gWatchTarget[2] = sourceActor + 0x170;
            gWatchTarget[3] = sourceActor + 0x670;
            gWatchStartTick = gTraceTick;
            SetWatch(true);
            LogLine("twin trace: write watch armed on twin id %d (actor 0x%llX) and its original id %d (actor 0x%llX)",
                id, static_cast<unsigned long long>(doubleActor), sourceId,
                static_cast<unsigned long long>(sourceActor));
        }
    }
    return true;
}

void __fastcall AnimCommandHook(Addr cmd, Addr task) {
    int actorId;
    int frame;
    FetchCommandFields(cmd, actorId, frame, 0x0E, 0x04);

    const bool isDouble = actorId >= 0 && IsDoubleActor(actorId);
    if (!isDouble) {
        if (actorId >= 0 && TraceWants(actorId)) {
            RunTraced(gOrigAnimCommand, "play", cmd, task, actorId, frame);
        } else {
            gOrigAnimCommand(cmd, task);
        }
        return;
    }

    if (gDoublesDisabled) return;
    if (!LookupActorRow(actorId)) {
        DisableDoubles(cmd, "the twin isn't in the scene's actor table");
        return;
    }
    const bool alreadyThere = LiveActor(actorId) != 0;
    if (!InvokeDoublePlay(cmd, task, actorId, frame)) {
        DisableDoubles(cmd, "creating the twin failed");
        return;
    }
    if (!DoubleSpawned(actorId, alreadyThere)) DisableDoubles(cmd, "the twin wasn't created");
}

void __fastcall PositionCommandHook(Addr cmd, Addr task) {
    const int actorId = ReadAt<std::int16_t>(cmd + 0x24);
    if (TraceWants(actorId)) {
        RunTraced(gOrigPositionCommand, "position", cmd, task, actorId, ReadAt<std::int16_t>(cmd + 0x26));
        return;
    }
    gOrigPositionCommand(cmd, task);
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// Public entry points
// ---------------------------------------------------------------------------------------------
void SceneDoubleInit() {
    gTwinWanted = TwinWanted();  // the hooks go in either way: the setting is read again at each cutscene start
    gActive = InstallHook(kRvaAnimCommand, kSigAnimCommand, sizeof(kSigAnimCommand),
                           reinterpret_cast<void*>(&AnimCommandHook),
                           reinterpret_cast<void**>(&gOrigAnimCommand), "CutscenePlayAnimation") &&
              InstallHook(kRvaSceneStart, kSigSceneStart, sizeof(kSigSceneStart),
                           reinterpret_cast<void*>(&SceneStartHook), reinterpret_cast<void**>(&gOrigSceneStart),
                           "StartCutscene");
    gLogScenes = gActive && SettingInt("KH2COOP_SCENE_LOG", 1) == 1;
    LogLine("cutscene twin: %s", !gActive ? "OFF (hooks failed)"
                                 : gTwinWanted ? "on (the other player's Sora shows in story cutscenes while connected)"
                                               : "off for now (CUTSCENE_TWIN=0 in kh2coop_player.ini; read at each cutscene start)");

    if (gActive && SettingInt("KH2COOP_TWIN_TRACE", 0) == 1) {
        gTraceOn = InstallHook(kRvaPositionCommand, kSigPositionCommand, sizeof(kSigPositionCommand),
                                reinterpret_cast<void*>(&PositionCommandHook),
                                reinterpret_cast<void**>(&gOrigPositionCommand), "CutsceneActorPosition");
        LogLine("twin trace: %s", gTraceOn ? "on (research logging, KH2COOP_TWIN_TRACE=1)" : "OFF (hook failed)");
    }
}

void SceneDoubleFrame() {
    if (!gTraceOn) return;
    ++gTraceTick;
    if (gWatchLive && gTraceTick - gWatchStartTick >= 60u * 90u) {
        SetWatch(false);
        ReportWatchHits("90 s, watch off");
        return;
    }
    if (gWatchLive && gTraceTick % 30 == 0) InstallWatchHandlerFirst();
    if (gTraceTick % 60 == 0) ReportWatchHits(gWatchLive ? "watch on" : "watch off");
}

bool SceneDoubleIsTwin(int actorId) { return IsDoubleActor(actorId); }

}  // namespace kh2coop
