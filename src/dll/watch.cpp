// Debugging aid built on the CPU debug registers. It does nothing at all
// unless one of two environment variables is present:
//
//  * KH2COOP_WATCH     - a list of up to four hex offsets inside an enemy
//                        actor. Each store into one of those 4-byte fields is
//                        tallied with its code address and a few callers.
//  * KH2COOP_READWATCH - a hex offset from the exe base of an 8-byte global.
//                        Every access to it is tallied, split by whether the
//                        copy-as-player swap is switched on at that moment.
//
// A short-lived helper thread writes the debug registers of the game thread
// while it is suspended; a vectored exception handler gathers the traps.

#include <windows.h>

#include <cstdint>
#include <cstdlib>
#include <cstring>

#include "common.hpp"
#include "watch.hpp"
#include "offsets.hpp"

namespace kh2coop {

volatile bool g_swapActive = false;

namespace {

// ---- fixed game facts (offsets from the exe base) --------------------------
constexpr std::uintptr_t kListHead    = ::kh2coop::offsets::kListHead;
constexpr std::uintptr_t kFriend1Actor   = ::kh2coop::offsets::kFriend1Actor;
constexpr std::uintptr_t kRvaHandleTable  = 0x2B0D720;
constexpr std::uintptr_t kInField   = ::kh2coop::offsets::kInField;
constexpr std::uintptr_t kImageLength     = 0x579000;

constexpr unsigned kActorObjRow = 0x918;   // actor field pointing at its object row
constexpr unsigned kActorTeam   = static_cast<unsigned>(::kh2coop::actor_field::kTeam);   // actor field holding the team number

// ---- tuning -------------------------------------------------------------------
constexpr int kFieldLimit      = 4;
constexpr int kWriteTableSize  = 32;
constexpr int kReadTableSize   = 96;
constexpr int kReadPrintLimit  = 60;
constexpr int kGoneAfter       = 60;
constexpr int kReportEvery     = 600;
constexpr int kReadSettleTicks = 300;

// What kind of value was stored by a watched write.
enum StoredKind { kKindZero = 0, kKindSora = 1, kKindFriend = 2, kKindOther = 3, kKindCopy = 4, kKindCount = 5 };

// Where a trap happened: instruction plus up to three return addresses.
struct TrapSite {
    unsigned rip;
    unsigned callers[3];
};

struct WriteRow {
    unsigned       field;
    unsigned       rip;
    unsigned       callers[3];
    unsigned       total;
    unsigned       perKind[kKindCount];
    std::uintptr_t lastOther;
};

struct ReadRow {
    unsigned rip;
    unsigned callers[3];
    unsigned notSwapped;
    unsigned swapped;
};

// Work order for the helper thread.
struct ArmRequest {
    HANDLE thread;
};

// ---- module state ----------------------------------------------------------------
unsigned           s_offsets[kFieldLimit] = {};
int                s_offsetCount = 0;

std::uintptr_t     s_readAddr  = 0;
bool               s_readOn    = false;

std::uintptr_t     s_target    = 0;   // enemy actor being followed
std::uintptr_t     s_armedOn   = 0;   // base that the debug registers were built from
unsigned long long s_tick      = 0;
unsigned long long s_lastSeen  = 0;

DWORD              s_ownerThread = 0;
unsigned long long s_dr7Echo     = 0;

void*              s_veh = nullptr;

WriteRow s_writeRows[kWriteTableSize];
int      s_writeUsed = 0;
ReadRow  s_readRows[kReadTableSize];
int      s_readUsed  = 0;

// ---- small helpers -----------------------------------------------------------------
// Offset of an address inside the exe image, or 0 when it lies outside.
unsigned ImageOffset(std::uintptr_t addr) {
    const std::uintptr_t base = GameBase();
    if (addr > base && addr < base + kImageLength) return static_cast<unsigned>(addr - base);
    return 0u;
}

// Turns a packed 32-bit handle into a full pointer.
std::uintptr_t Unpack(std::uint32_t handle) {
    if ((handle & 0x80000000u) == 0) return handle;
    const auto* bases = reinterpret_cast<const std::uintptr_t*>(GameBase() + kRvaHandleTable);
    const std::uintptr_t low = handle & 0x1FFFFFFu;
    return bases[(handle >> 25) & 0x3F] | low;
}

// An actor that is a player-type object but not Sora herself.
bool LooksLikeSoraCopy(std::uintptr_t actor, std::uintptr_t sora) {
    if (actor == sora) return false;
    bool verdict = false;
    __try {
        const std::uintptr_t objRow = *reinterpret_cast<const std::uintptr_t*>(actor + kActorObjRow);
        if (IsObjectEntry(objRow)) verdict = (*reinterpret_cast<const std::uint8_t*>(objRow + 4) == 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        verdict = false;
    }
    return verdict;
}

bool InsideObject(std::uintptr_t ptr, std::uintptr_t start) {
    return start != 0 && ptr >= start && ptr < start + 0x1000;
}

int ClassifyValue(std::uint32_t handle) {
    if (handle == 0) return kKindZero;
    if ((handle & 0x80000000u) == 0) return kKindOther;
    const std::uintptr_t ptr  = Unpack(handle);
    const std::uintptr_t base = GameBase();
    const std::uintptr_t sora = *reinterpret_cast<const std::uintptr_t*>(base + kListHead);
    if (InsideObject(ptr, sora)) return kKindSora;
    const auto* companions = reinterpret_cast<const std::uintptr_t*>(base + kFriend1Actor);
    for (int slot = 0; slot < 2; ++slot) {
        if (InsideObject(ptr, companions[slot])) return kKindFriend;
    }
    return LooksLikeSoraCopy(ptr, sora) ? kKindCopy : kKindOther;
}

void PrintOtherValue(std::uintptr_t ptr) {
    const std::uintptr_t base = GameBase();
    const std::uintptr_t sora = *reinterpret_cast<const std::uintptr_t*>(base + kListHead);
    char name[33] = "?";
    int  teamNo = -1;
    __try {
        const std::uintptr_t row = *reinterpret_cast<const std::uintptr_t*>(ptr + kActorObjRow);
        if (IsObjectEntry(row)) {
            std::memcpy(name, reinterpret_cast<const void*>(row + 8), 32);
            name[32] = 0;
        }
        teamNo = static_cast<int>(*reinterpret_cast<const std::uint32_t*>(ptr + kActorTeam));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    LogLine("      last other value 0x%llX (exe%+lld, Sora%+lld): model \"%s\", team %d",
        static_cast<unsigned long long>(ptr),
        static_cast<long long>(ptr) - static_cast<long long>(base),
        static_cast<long long>(ptr) - static_cast<long long>(sora),
        name, teamNo);
}

// Records the trapped instruction and scans the top 64 stack slots for up to
// three values that point into the exe.
TrapSite CaptureSite(const CONTEXT* ctx) {
    TrapSite site;
    site.rip = ImageOffset(static_cast<std::uintptr_t>(ctx->Rip));
    site.callers[0] = site.callers[1] = site.callers[2] = 0;
    const auto* stack = reinterpret_cast<const std::uintptr_t*>(ctx->Rsp);
    int filled = 0;
    for (int slot = 0; slot < 64 && filled < 3; ++slot) {
        const unsigned off = ImageOffset(stack[slot]);
        if (off != 0) site.callers[filled++] = off;
    }
    return site;
}

// ---- debug register programming -----------------------------------------------------
std::uintptr_t* DebugReg(CONTEXT& ctx, int n) {
    switch (n) {
        case 0:  return reinterpret_cast<std::uintptr_t*>(&ctx.Dr0);
        case 1:  return reinterpret_cast<std::uintptr_t*>(&ctx.Dr1);
        case 2:  return reinterpret_cast<std::uintptr_t*>(&ctx.Dr2);
        default: return reinterpret_cast<std::uintptr_t*>(&ctx.Dr3);
    }
}

const std::uintptr_t* DebugRegConst(const CONTEXT& ctx, int n) {
    switch (n) {
        case 0:  return reinterpret_cast<const std::uintptr_t*>(&ctx.Dr0);
        case 1:  return reinterpret_cast<const std::uintptr_t*>(&ctx.Dr1);
        case 2:  return reinterpret_cast<const std::uintptr_t*>(&ctx.Dr2);
        default: return reinterpret_cast<const std::uintptr_t*>(&ctx.Dr3);
    }
}

DWORD WINAPI HelperMain(LPVOID arg) {
    HANDLE victim = static_cast<ArmRequest*>(arg)->thread;
    if (SuspendThread(victim) == static_cast<DWORD>(-1)) return 0;

    CONTEXT cur;
    std::memset(&cur, 0, sizeof(cur));
    cur.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    if (GetThreadContext(victim, &cur)) {
        cur.Dr7 = 0;
        for (int n = 0; n < 4; ++n) {
            std::uintptr_t* reg = DebugReg(cur, n);
            const bool used = (s_armedOn != 0) && (n < s_offsetCount);
            *reg = used ? s_armedOn + s_offsets[n] : 0;
            if (*reg != 0) {
                cur.Dr7 |= (1ull << (2 * n));        // enable locally
                cur.Dr7 |= (1ull << (16 + 4 * n));   // trigger on writes
                cur.Dr7 |= (3ull << (18 + 4 * n));   // watch 4 bytes
            }
        }
        if (s_readAddr != 0 && s_readOn) {
            cur.Dr3 = s_readAddr;
            cur.Dr7 |= (1ull << 6) | (3ull << 28) | (2ull << 30);  // reads and writes, 8 bytes
        }
        cur.Dr6 = 0;
        SetThreadContext(victim, &cur);

        CONTEXT check;
        std::memset(&check, 0, sizeof(check));
        check.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        if (GetThreadContext(victim, &check)) s_dr7Echo = check.Dr7;
    }
    ResumeThread(victim);
    return 0;
}

// Call from the game thread only.
void ProgramRegisters(std::uintptr_t enemyBase) {
    s_armedOn = enemyBase;
    HANDLE me = nullptr;
    const DWORD rights = THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT;
    if (!DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &me, rights, FALSE, 0))
        return;
    ArmRequest req{me};
    HANDLE worker = CreateThread(nullptr, 0, HelperMain, &req, 0, nullptr);
    if (worker) {
        WaitForSingleObject(worker, 1000);
        CloseHandle(worker);
    }
    CloseHandle(me);
}

// ---- trap handling ---------------------------------------------------------------------
void TallyRead(CONTEXT* ctx) {
    // The watched address must stay untouched in here or it would trap again.
    ctx->Dr6 = 0;
    const TrapSite site = CaptureSite(ctx);
    const bool outsideSwap = !g_swapActive;
    for (int i = 0; i < s_readUsed; ++i) {
        ReadRow& row = s_readRows[i];
        if (row.rip == site.rip && row.callers[0] == site.callers[0] && row.callers[1] == site.callers[1]) {
            if (outsideSwap) row.notSwapped++; else row.swapped++;
            return;
        }
    }
    if (s_readUsed < kReadTableSize) {
        ReadRow& row = s_readRows[s_readUsed++];
        row.rip = site.rip;
        for (int i = 0; i < 3; ++i) row.callers[i] = site.callers[i];
        row.notSwapped = outsideSwap ? 1 : 0;
        row.swapped    = outsideSwap ? 0 : 1;
    }
}

void TallyWrite(CONTEXT* ctx, unsigned field) {
    const std::uintptr_t watched = *DebugRegConst(*ctx, static_cast<int>(field));
    ctx->Dr6 = 0;
    const TrapSite site = CaptureSite(ctx);
    const std::uint32_t stored = *reinterpret_cast<const std::uint32_t*>(watched);
    const int kind = ClassifyValue(stored);

    for (int i = 0; i < s_writeUsed; ++i) {
        WriteRow& row = s_writeRows[i];
        if (row.field == field && row.rip == site.rip && row.callers[0] == site.callers[0]) {
            ++row.total;
            ++row.perKind[kind];
            if (kind == kKindOther) row.lastOther = Unpack(stored);
            return;
        }
    }
    if (s_writeUsed < kWriteTableSize) {
        WriteRow& row = s_writeRows[s_writeUsed++];
        std::memset(&row, 0, sizeof(row));
        row.field = field;
        row.rip = site.rip;
        for (int i = 0; i < 3; ++i) row.callers[i] = site.callers[i];
        row.total = 1;
        row.perKind[kind] = 1;
        row.lastOther = (kind == kKindOther) ? Unpack(stored) : 0;
    }
}

LONG CALLBACK TrapHandler(EXCEPTION_POINTERS* info) {
    if (info->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT* ctx = info->ContextRecord;
    const unsigned long long status = ctx->Dr6;
    if ((status & 0xF) == 0) return EXCEPTION_CONTINUE_SEARCH;

    unsigned field = 0;
    while ((status & (1ull << field)) == 0) ++field;

    if (field == 3 && s_readAddr != 0) {
        TallyRead(ctx);
    } else {
        TallyWrite(ctx, field);
    }
    return EXCEPTION_CONTINUE_EXECUTION;
}

void InstallHandler() {
    if (s_veh == nullptr) s_veh = AddVectoredExceptionHandler(1, TrapHandler);
}

// ---- reports -------------------------------------------------------------------------------
void PrintReadTable() {
    LogLine("read watch: readers of exe+0x%llX so far (outside / inside a copy-as-player swap):",
        static_cast<unsigned long long>(s_readAddr - GameBase()));
    bool done[kReadTableSize] = {};
    int printedRows = 0;
    while (printedRows < kReadPrintLimit && printedRows < s_readUsed) {
        int top = -1;
        unsigned topSum = 0;
        for (int i = 0; i < s_readUsed; ++i) {
            if (done[i]) continue;
            const unsigned sum = s_readRows[i].notSwapped + s_readRows[i].swapped;
            if (top < 0 || sum > topSum) { top = i; topSum = sum; }
        }
        if (top < 0) break;
        done[top] = true;
        ++printedRows;
        const ReadRow& row = s_readRows[top];
        LogLine("  after exe+0x%X, from exe+0x%X <- 0x%X <- 0x%X: %u / %u",
            row.rip, row.callers[0], row.callers[1], row.callers[2], row.notSwapped, row.swapped);
    }
}

void PrintWriteTable() {
    LogLine("write watch: writers so far (value written: 0 / Sora / companion / other / Sora copy):");
    for (int i = 0; i < s_writeUsed; ++i) {
        const WriteRow& row = s_writeRows[i];
        LogLine("  enemy+0x%llX after exe+0x%X, called from exe+0x%X <- 0x%X <- 0x%X: x%u (%u / %u / %u / %u / %u)",
            static_cast<unsigned long long>(s_offsets[row.field]), row.rip, row.callers[0], row.callers[1],
            row.callers[2], row.total, row.perKind[0], row.perKind[1], row.perKind[2], row.perKind[3],
            row.perKind[4]);
        if (row.lastOther) PrintOtherValue(row.lastOther);
    }
}

// Reads the comma/space separated hex list from the environment text.
void ParseOffsetList(const char* text) {
    const char* cur = text;
    while (*cur != 0 && s_offsetCount < kFieldLimit) {
        while (*cur == ',' || *cur == ' ') ++cur;
        if (*cur == 0) break;
        char* stop = nullptr;
        const unsigned long long value = std::strtoull(cur, &stop, 16);
        if (stop == cur) { ++cur; continue; }
        cur = stop;
        if (value != 0) s_offsets[s_offsetCount++] = static_cast<unsigned>(value);
    }
}

}  // namespace

// ---- public entry points ---------------------------------------------------------------------
void DebugWatchInit() {
    char text[64];
    const bool haveRead = SettingText("KH2COOP_READWATCH", text, sizeof(text));
    if (haveRead) {
        const unsigned long long offset = std::strtoull(text, nullptr, 16);
        if (offset != 0) {
            s_readAddr = GameBase() + static_cast<std::uintptr_t>(offset);
            InstallHandler();
            LogLine("read watch: exe+0x%llX (8 bytes, DR3), armed on the first frame", offset);
        }
    }

    if (!SettingText("KH2COOP_WATCH", text, sizeof(text))) return;
    s_offsetCount = 0;
    ParseOffsetList(text);
    if (s_offsetCount == 0) return;
    InstallHandler();
    LogLine("write watch: %d enemy field(s) from +0x%llX (first enemy updated, then the next when it goes away)",
        s_offsetCount, static_cast<unsigned long long>(s_offsets[0]));
}

void DebugWatchOnEnemyUpdate(std::uintptr_t actor) {
    if (s_offsetCount == 0) return;
    if (s_ownerThread == 0) s_ownerThread = GetCurrentThreadId();
    if (GetCurrentThreadId() != s_ownerThread) return;

    if (actor == s_target) {
        s_lastSeen = s_tick;
        return;
    }
    const bool stillFollowing = s_target != 0 && (s_tick - s_lastSeen) < static_cast<unsigned long long>(kGoneAfter);
    if (stillFollowing) return;

    s_target = actor;
    s_lastSeen = s_tick;
    ProgramRegisters(actor);
    LogLine("write watch: armed on enemy exe+0x%llX (thread %lu, DR7 read back 0x%llX)",
        static_cast<unsigned long long>(actor - GameBase()), GetCurrentThreadId(), s_dr7Echo);
}

void DebugWatchFrame() {
    if (s_readAddr != 0) {
        if (s_ownerThread == 0) s_ownerThread = GetCurrentThreadId();
        static unsigned long long totalFrames = 0;
        static unsigned long long roomStreak = 0;
        ++totalFrames;
        const bool inRoom = *reinterpret_cast<const std::uint8_t*>(GameBase() + kInField) != 0;
        roomStreak = inRoom ? roomStreak + 1 : 0;
        // Programming the registers while a save loads shut the game down, so
        // hold off until the player has stood in a room for five seconds.
        const bool shouldArm = roomStreak >= static_cast<unsigned long long>(kReadSettleTicks);
        const bool changeNow = shouldArm != s_readOn && GetCurrentThreadId() == s_ownerThread && s_offsetCount == 0;
        if (changeNow) {
            s_readOn = shouldArm;
            ProgramRegisters(0);
            LogLine("read watch: %s (thread %lu, DR7 read back 0x%llX)",
                shouldArm ? "armed" : "disarmed for a load", GetCurrentThreadId(), s_dr7Echo);
        }
        if (totalFrames % kReportEvery == 0 && s_readUsed > 0) PrintReadTable();
    }

    if (s_offsetCount == 0) return;
    ++s_tick;
    const bool targetGone = s_target != 0 && (s_tick - s_lastSeen) >= static_cast<unsigned long long>(kGoneAfter);
    if (targetGone && GetCurrentThreadId() == s_ownerThread) {
        ProgramRegisters(0);
        LogLine("write watch: enemy exe+0x%llX gone, disarmed",
            static_cast<unsigned long long>(s_target - GameBase()));
        s_target = 0;
    }
    if (s_tick % kReportEvery == 0 && s_writeUsed > 0) PrintWriteTable();
}

}  // namespace kh2coop
