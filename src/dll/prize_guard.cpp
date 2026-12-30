// A guard on the game's prize pool allocator (exe+0x413F00), and a diagnostic write watch that finds out who overwrites
// the prize managers' globals. The rules are in prize_guard.hpp.
#include "prize_guard.hpp"

#include <windows.h>
#include <intrin.h>
#include <tlhelp32.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "mission_sync.hpp"
#include "prize_sync_rules.hpp"
#include "world_mirror.hpp"

namespace kh2coop::prize_guard {
namespace {

using Addr = std::uintptr_t;
constexpr Addr kRvaAllocator = 0x413F00;
constexpr Addr kRvaRoomEnd = 0x3DC6D0;    // (): takes every live drop out of the pools of two managers
constexpr Addr kRvaTakeDrops = 0x411A70;  // (pool): the same for one pool
constexpr Addr kRvaManagerMain = 0x2A24E40;  // the manager world_mirror.cpp reads (kRvaDropManager)
constexpr Addr kWatchRvas[3] = {0x2AEA388, 0x2AEA3D0, 0x2AEA420};  // the three managers' globals (the scatter functions')

}  // namespace

// ---------------------------------------------------------------------------------------------------------------
// Memory tests that raise nothing
// ---------------------------------------------------------------------------------------------------------------
bool Readable(std::uint64_t address, std::uint64_t bytes) {
    constexpr DWORD kReadOk = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE |
                              PAGE_EXECUTE_WRITECOPY;
    if (address < 0x10000 || address + bytes < address) return false;
    std::uint64_t at = address;
    const std::uint64_t end = address + bytes;
    while (at < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(reinterpret_cast<const void*>(static_cast<Addr>(at)), &mbi, sizeof(mbi))) return false;
        if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) || !(mbi.Protect & kReadOk)) return false;
        const std::uint64_t regionEnd = reinterpret_cast<std::uint64_t>(mbi.BaseAddress) + mbi.RegionSize;
        if (regionEnd <= at) return false;
        at = regionEnd;
    }
    return true;
}

namespace {

std::uint64_t Read64(std::uint64_t a) { return *reinterpret_cast<const volatile std::uint64_t*>(static_cast<Addr>(a)); }
std::uint32_t Read32(std::uint64_t a) { return *reinterpret_cast<const volatile std::uint32_t*>(static_cast<Addr>(a)); }

// A qword of the exe's data as text, "?" when it cannot be read.
std::uint64_t PeekQword(Addr address, bool& ok) {
    ok = Readable(address, 8);
    return ok ? Read64(address) : 0;
}

// ---------------------------------------------------------------------------------------------------------------
// The guard
// ---------------------------------------------------------------------------------------------------------------
using AllocatorFn = std::uint64_t (*)(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t);
AllocatorFn g_origAllocator = nullptr;
volatile LONG g_refusals = 0;
volatile LONG g_frame = 0;  // frames seen by PrizeGuardFrame (the game's own frame number is not exported)

void DrainWatch();  // below

void LogRefusal(std::uint64_t manager, Verdict verdict, Addr caller, LONG n) {
    const Addr base = GameBase();
    char around[160] = "(unreadable)";
    const Addr center = base + kWatchRvas[0];
    if (Readable(center - 16, 32)) {
        const auto* b = reinterpret_cast<const unsigned char*>(center - 16);
        int used = 0;
        for (int i = 0; i < 32 && used + 3 < static_cast<int>(sizeof(around)); ++i)
            used += std::snprintf(around + used, sizeof(around) - used, "%02X%s", b[i], i == 15 ? " | " : " ");
    }
    bool ok[4];
    const std::uint64_t v0 = PeekQword(base + kRvaManagerMain, ok[0]);
    const std::uint64_t v1 = PeekQword(base + kWatchRvas[0], ok[1]);
    const std::uint64_t v2 = PeekQword(base + kWatchRvas[1], ok[2]);
    const std::uint64_t v3 = PeekQword(base + kWatchRvas[2], ok[3]);
    const long long callerRva = caller >= base && caller < base + 0x4000000 ? static_cast<long long>(caller - base) : -1;
    LogLine("prize guard: the prize allocator was given manager 0x%llX: %s; the drop is left out "
            "(refusal %ld, frame %ld, caller exe+0x%llX). Globals: 2A24E40=0x%llX 2AEA388=0x%llX 2AEA3D0=0x%llX "
            "2AEA420=0x%llX. 16 bytes either side of exe+0x2AEA388: %s",
        static_cast<unsigned long long>(manager), VerdictName(verdict), n, static_cast<long>(g_frame),
        static_cast<unsigned long long>(callerRva < 0 ? 0 : callerRva), static_cast<unsigned long long>(v0),
        static_cast<unsigned long long>(v1), static_cast<unsigned long long>(v2), static_cast<unsigned long long>(v3), around);
}

std::uint64_t DetourAllocator(std::uint64_t manager, std::uint64_t a, std::uint64_t b, std::uint64_t c) {
    const Verdict verdict = Check(manager, Readable, Read64, Read32);
    if (verdict != Verdict::Ok) {
        const LONG n = InterlockedIncrement(&g_refusals);
        if (ShouldLogRefusal(static_cast<unsigned>(n))) {
            DrainWatch();  // the watch (when on) may already know who wrote the value
            LogRefusal(manager, verdict, reinterpret_cast<Addr>(_ReturnAddress()), n);
        }
        return 0;  // every caller reads 0 as "no allocation"
    }
    return g_origAllocator(manager, a, b, c);
}

using RoomEndFn = void (*)();
RoomEndFn g_origRoomEnd = nullptr;

// Called at the end of a room: the allocator's guard keeps the game running past a bad manager, so the same bad value is
// still there now. Such a manager is left out; the other one still loses its drops, which must not outlive the room.
void DetourRoomEnd() {
    const Addr base = GameBase();
    std::uint64_t good[2]{};
    int goodCount = 0;
    bool allGood = true;
    constexpr Addr managers[] = {kRvaManagerMain, kWatchRvas[0]};
    for (const Addr rva : managers) {
        const std::uint64_t manager = Read64(base + rva);
        const Verdict verdict = CheckRoomEnd(manager, Readable, Read64, Read32);
        if (verdict == Verdict::Ok) {
            if (manager != 0) good[goodCount++] = manager;
            continue;
        }
        allGood = false;
        static unsigned refusals = 0;
        if (ShouldLogRefusal(++refusals))
            LogLine("prize guard: the room ends and the prize manager at exe+0x%llX is 0x%llX: %s; its drops are left "
                    "alone (%u so far)",
                static_cast<unsigned long long>(rva), static_cast<unsigned long long>(manager), VerdictName(verdict), refusals);
    }
    if (allGood) {
        g_origRoomEnd();
        return;
    }
    for (int i = 0; i < goodCount; ++i)
        reinterpret_cast<void (*)(std::uint64_t)>(base + kRvaTakeDrops)(Read64(good[i] + kPoolPtrOffset));
}

// ---------------------------------------------------------------------------------------------------------------
// The drop entry points: with KH2COOP_DROP_FRIEND_SKIP=1 (default off) a friend leaves out its own drop calls while the
// host's replay still runs. Rules: prize_sync_rules.hpp.
// ---------------------------------------------------------------------------------------------------------------
using DropFn = void (*)(std::uint64_t, std::uint64_t, std::uint64_t, std::uint64_t);
constexpr int kEntries = static_cast<int>(prize_sync::Entry::kCount);
DropFn g_origDrop[kEntries]{};
const char* RoleName() { return NetLinkIsHost() ? "host" : "friend"; }
bool g_skipOn = false;
prize_sync::Counters g_counts{};
prize_sync::Counters g_countsLogged{};
ULONGLONG g_lastSummaryMs = 0;
constexpr unsigned kSkipRets = 16;
Addr g_skipRets[kSkipRets]{};  // distinct return addresses (exe RVAs) of skipped calls, for the summary
LONG g_skipRetCount[kSkipRets]{};
unsigned g_skipRetUsed = 0;

void CountSkipReturn(Addr ret) {
    const Addr base = GameBase();
    const Addr rva = ret >= base && ret < base + 0x4000000 ? ret - base : 0;
    for (unsigned i = 0; i < g_skipRetUsed; ++i)
        if (g_skipRets[i] == rva) {
            ++g_skipRetCount[i];
            return;
        }
    if (g_skipRetUsed < kSkipRets) {
        g_skipRets[g_skipRetUsed] = rva;
        g_skipRetCount[g_skipRetUsed++] = 1;
    }
}

void MaybeLogSummary() {
    bool changed = false;
    for (int e = 0; e < kEntries && !changed; ++e)
        for (int k = 0; k < static_cast<int>(prize_sync::Kind::kCount); ++k)
            if (g_counts.n[e][k] != g_countsLogged.n[e][k]) changed = true;
    const ULONGLONG now = GetTickCount64();
    if (!prize_sync::ShouldLogSummary(g_lastSummaryMs, now, changed)) return;
    g_lastSummaryMs = now;
    g_countsLogged = g_counts;
    char rets[200] = "";
    int used = 0;
    for (unsigned i = 0; i < g_skipRetUsed && used + 24 < static_cast<int>(sizeof(rets)); ++i)
        used += std::snprintf(rets + used, sizeof(rets) - used, " 0x%llX x%ld", static_cast<unsigned long long>(g_skipRets[i]),
                              static_cast<long>(g_skipRetCount[i]));
    LogLine("drop skip: %s totals: native %u, replayed %u, skipped %u (%u calls); "
            "per entry native/replayed/skipped: 3DC170 %u/%u/%u, 42A980 %u/%u/%u, 3DC3D0 %u/%u/%u, 42AD40 %u/%u/%u; skipped from:%s",
        RoleName(), g_counts.Total(prize_sync::Kind::Native), g_counts.Total(prize_sync::Kind::Replayed),
        g_counts.Total(prize_sync::Kind::Skipped), g_counts.All(), g_counts.n[0][0], g_counts.n[0][1],
        g_counts.n[0][2], g_counts.n[1][0], g_counts.n[1][1], g_counts.n[1][2], g_counts.n[2][0], g_counts.n[2][1], g_counts.n[2][2],
        g_counts.n[3][0], g_counts.n[3][1], g_counts.n[3][2], used ? rets : " none");
}

template <int N>
void DetourDrop(std::uint64_t place, std::uint64_t a2, std::uint64_t a3, std::uint64_t a4) {
    const auto entry = static_cast<prize_sync::Entry>(N);
    const Addr ret = reinterpret_cast<Addr>(_ReturnAddress());
    prize_sync::SkipInputs in;
    in.switchOn = g_skipOn;
    in.friendRole = !NetLinkIsHost();
    in.hostHeard = in.friendRole && EnemyReplayFriendFollowsHost();
    in.missionHere = MissionShareRunningHere();
    in.replaying = ReplayActive();
    const bool skip = prize_sync::ShouldSkip(in);
    const prize_sync::Kind kind = prize_sync::KindOf(in.replaying, skip);
    g_counts.Add(entry, kind);
    if (skip) {
        CountSkipReturn(ret);
        MaybeLogSummary();
        return;
    }
    g_origDrop[N](place, a2, a3, a4);
}

bool HookDrop(prize_sync::Entry e, Addr rva, const std::uint8_t* prologue, std::size_t size, void* detour) {
    return InstallHook(rva, prologue, size, detour, reinterpret_cast<void**>(&g_origDrop[static_cast<int>(e)]),
                       "drop entry (friend skip)");
}

void InstallDropHooks() {
    g_skipOn = SettingInt("KH2COOP_DROP_FRIEND_SKIP", 0) == 1;
    if (!g_skipOn) return;
    // First whole instructions of each function (exe bytes, Steam build 15194255).
    static const std::uint8_t p3DC170[] = {0x40, 0x53, 0x41, 0x54, 0x41, 0x57};
    static const std::uint8_t p3DC3D0[] = {0x45, 0x85, 0xC0, 0x0F, 0x8E, 0x1D, 0x01, 0x00, 0x00};
    static const std::uint8_t p42A980[] = {0x40, 0x57, 0x48, 0x83, 0xEC, 0x20};
    static const std::uint8_t p42AD40[] = {0x40, 0x57, 0x48, 0x83, 0xEC, 0x20};
    using prize_sync::Entry;
    const bool a = HookDrop(Entry::DropById, 0x3DC170, p3DC170, sizeof p3DC170, reinterpret_cast<void*>(&DetourDrop<0>));
    const bool b = HookDrop(Entry::DropTr, 0x42A980, p42A980, sizeof p42A980, reinterpret_cast<void*>(&DetourDrop<1>));
    const bool c = HookDrop(Entry::DropCount, 0x3DC3D0, p3DC3D0, sizeof p3DC3D0, reinterpret_cast<void*>(&DetourDrop<2>));
    const bool d = HookDrop(Entry::DropXaldin, 0x42AD40, p42AD40, sizeof p42AD40, reinterpret_cast<void*>(&DetourDrop<3>));
    LogLine("drop skip: on; hooks 3DC170 %s, 42A980 %s, 3DC3D0 %s, 42AD40 %s",
        a ? "ok" : "FAILED", b ? "ok" : "FAILED", c ? "ok" : "FAILED", d ? "ok" : "FAILED");
}

// ---------------------------------------------------------------------------------------------------------------
// The write watch (KH2COOP_WATCH_PRIZE=1; diagnostics only)
// ---------------------------------------------------------------------------------------------------------------
struct Record {
    volatile LONG64 seq;  // index + 1, written last
    std::uint32_t slot;   // 0-2: which global
    std::uint32_t thread;
    std::uint64_t rip, oldValue, newValue;
    std::uint64_t stack[6];  // return addresses found on the stack (exe image)
};
constexpr unsigned kRing = 128;
Record g_ring[kRing]{};
volatile LONG64 g_write = 0;  // records written so far
LONG64 g_read = 0;            // records drained (frame thread / refusal path under g_drainBusy)
volatile LONG g_drainBusy = 0;
volatile bool g_watchOn = false;
Addr g_watchAddr[3]{};
volatile std::uint64_t g_lastValue[3]{};
Addr g_exeBase = 0, g_exeEnd = 0;
volatile LONG g_stopHelper = 0;
volatile LONG g_threadsArmed = 0;

// Runs on the thread that wrote, inside the vectored handler: no allocation, no locks, no log.
void RecordWrite(CONTEXT* c, unsigned slot) {
    Record rec{};
    rec.slot = slot;
    rec.thread = GetCurrentThreadId();
    rec.rip = c->Rip;
    rec.newValue = *reinterpret_cast<const volatile std::uint64_t*>(g_watchAddr[slot]);
    rec.oldValue = g_lastValue[slot];
    g_lastValue[slot] = rec.newValue;
    unsigned found = 0;
    __try {
        const auto* sp = reinterpret_cast<const Addr*>(c->Rsp);
        for (int i = 0; i < 64 && found < 6; ++i)
            if (sp[i] > g_exeBase && sp[i] < g_exeEnd) rec.stack[found++] = sp[i];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    const LONG64 index = InterlockedIncrement64(&g_write) - 1;
    Record& slotRec = g_ring[index % kRing];
    slotRec.slot = rec.slot;
    slotRec.thread = rec.thread;
    slotRec.rip = rec.rip;
    slotRec.oldValue = rec.oldValue;
    slotRec.newValue = rec.newValue;
    std::memcpy(slotRec.stack, rec.stack, sizeof(rec.stack));
    slotRec.seq = index + 1;
}

Addr DebugRegister(const CONTEXT& c, int n) {
    return n == 0 ? c.Dr0 : n == 1 ? c.Dr1 : n == 2 ? c.Dr2 : c.Dr3;
}

void Describe(Addr address, char* out, std::size_t cap) {
    HMODULE mod = nullptr;
    if (g_exeBase && address >= g_exeBase && address < g_exeEnd) {
        std::snprintf(out, cap, "exe+0x%llX", static_cast<unsigned long long>(address - g_exeBase));
        return;
    }
    if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCSTR>(address), &mod)) {
        std::snprintf(out, cap, "0x%llX (no module)", static_cast<unsigned long long>(address));
        return;
    }
    char file[MAX_PATH] = "?";
    GetModuleFileNameA(mod, file, sizeof(file));
    const char* leaf = std::strrchr(file, '\\');
    std::snprintf(out, cap, "%s+0x%llX", leaf ? leaf + 1 : file,
                  static_cast<unsigned long long>(address - reinterpret_cast<Addr>(mod)));
}

// Writes the handler's records into the log. Called from the frame thread and from the guard's refusal.
void DrainWatch() {
    if (!g_watchOn || InterlockedExchange(&g_drainBusy, 1) != 0) return;
    static unsigned s_expected = 0, s_unexpected = 0;
    LONG64 written = g_write;
    if (written - g_read > static_cast<LONG64>(kRing)) {
        LogLine("prize watch: %lld records were lost (the log fell behind)", written - g_read - static_cast<LONG64>(kRing));
        g_read = written - kRing;
    }
    for (; g_read < written; ++g_read) {
        const Record& rec = g_ring[g_read % kRing];
        if (rec.seq != g_read + 1) break;  // still being filled: the next drain gets it
        const std::uint32_t rva = rec.rip >= g_exeBase && rec.rip < g_exeEnd ? static_cast<std::uint32_t>(rec.rip - g_exeBase) : 0;
        const bool expected = IsExpectedWriter(rva);
        unsigned& count = expected ? s_expected : s_unexpected;
        ++count;
        if (!ShouldLogWrite(expected, count)) continue;
        char where[MAX_PATH + 32];
        Describe(static_cast<Addr>(rec.rip), where, sizeof(where));
        char chain[200] = "";
        int used = 0;
        for (unsigned i = 0; i < 6 && rec.stack[i]; ++i)
            used += std::snprintf(chain + used, sizeof(chain) - used, " exe+0x%llX",
                                  static_cast<unsigned long long>(rec.stack[i] - g_exeBase));
        const unsigned long long global = kWatchRvas[rec.slot < 3 ? rec.slot : 0];
        if (expected)
            LogLine("prize watch: the game's own constructor / destructor wrote exe+0x%llX (next instruction %s, thread %lu, frame %ld): "
                    "0x%llX -> 0x%llX [normal, %u so far]",
                global, where, rec.thread, static_cast<long>(g_frame), static_cast<unsigned long long>(rec.oldValue),
                static_cast<unsigned long long>(rec.newValue), count);
        else
            LogLine("prize watch: UNEXPECTED WRITER prize manager written by %s (the instruction before it stored; thread %lu, "
                    "frame %ld): exe+0x%llX 0x%llX -> 0x%llX; stack:%s [%u so far]",
                where, rec.thread, static_cast<long>(g_frame), global, static_cast<unsigned long long>(rec.oldValue),
                static_cast<unsigned long long>(rec.newValue), chain, count);
    }
    InterlockedExchange(&g_drainBusy, 0);
}

// Gives one thread our write watchpoints in whichever of DR0-DR3 are free. True when the thread now has all three
// (or already had them).
bool ArmThread(DWORD tid, unsigned& armedSlots) {
    HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, tid);
    if (!h) return false;
    bool done = false;
    armedSlots = 0;
    if (SuspendThread(h) != static_cast<DWORD>(-1)) {
        CONTEXT c;
        std::memset(&c, 0, sizeof(c));
        c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        if (GetThreadContext(h, &c)) {
            bool has[3] = {false, false, false};
            for (int n = 0; n < 4; ++n)
                for (int k = 0; k < 3; ++k)
                    if ((c.Dr7 & (3ull << (2 * n))) && DebugRegister(c, n) == g_watchAddr[k]) has[k] = true;
            for (int k = 0; k < 3; ++k) {
                if (has[k]) { ++armedSlots; continue; }
                int free = -1;
                for (int n = 0; n < 4 && free < 0; ++n)
                    if (!(c.Dr7 & (3ull << (2 * n)))) free = n;
                if (free < 0) continue;  // another watch owns every slot of this thread: ours does not clobber it
                (free == 0 ? c.Dr0 : free == 1 ? c.Dr1 : free == 2 ? c.Dr2 : c.Dr3) = g_watchAddr[k];
                c.Dr7 &= ~((3ull << (2 * free)) | (0xFull << (16 + 4 * free)));
                c.Dr7 |= (1ull << (2 * free)) | (1ull << (16 + 4 * free)) | (2ull << (18 + 4 * free));  // local, write, 8 bytes
                ++armedSlots;
            }
            c.Dr6 = 0;
            c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
            done = SetThreadContext(h, &c) != FALSE;
        }
        ResumeThread(h);
    }
    CloseHandle(h);
    return done && armedSlots == 3;
}

DWORD WINAPI ArmLoop(LPVOID) {
    constexpr unsigned kMaxThreads = 2048;
    static DWORD s_done[kMaxThreads];  // threads that carry all three watches already
    static unsigned s_doneCount = 0;
    unsigned lines = 0;
    while (!g_stopHelper) {
        DWORD ids[kMaxThreads];
        unsigned count = 0;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            THREADENTRY32 e{};
            e.dwSize = sizeof(e);
            const DWORD pid = GetCurrentProcessId(), me = GetCurrentThreadId();
            if (Thread32First(snap, &e)) {
                do {
                    if (e.th32OwnerProcessID == pid && e.th32ThreadID != me && count < kMaxThreads) ids[count++] = e.th32ThreadID;
                } while (Thread32Next(snap, &e));
            }
            CloseHandle(snap);
        }
        unsigned fresh = 0, partial = 0;
        for (unsigned i = 0; i < count; ++i) {
            bool known = false;
            for (unsigned k = 0; k < s_doneCount && !known; ++k) known = s_done[k] == ids[i];
            if (known) continue;
            unsigned slots = 0;
            if (ArmThread(ids[i], slots)) {
                if (s_doneCount < kMaxThreads) s_done[s_doneCount++] = ids[i];
                ++fresh;
            } else if (slots > 0) {
                ++partial;
            }
        }
        if (fresh || partial) {
            InterlockedAdd(&g_threadsArmed, static_cast<LONG>(fresh));
            if (++lines <= 12)
                LogLine("prize watch: armed %u new thread(s) (%ld in all)%s", fresh, static_cast<long>(g_threadsArmed),
                        partial ? " and some threads with fewer than 3 free debug registers" : "");
        }
        for (int i = 0; i < 30 && !g_stopHelper; ++i) Sleep(100);  // a new thread is armed within about 3 s
    }
    return 0;
}

void StartWatch() {
    const Addr base = GameBase();
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    g_exeBase = base;
    g_exeEnd = base + nt->OptionalHeader.SizeOfImage;
    for (int k = 0; k < 3; ++k) {
        g_watchAddr[k] = base + kWatchRvas[k];
        g_lastValue[k] = Readable(g_watchAddr[k], 8) ? Read64(g_watchAddr[k]) : 0;
    }
    g_watchOn = true;
    HANDLE helper = CreateThread(nullptr, 0, ArmLoop, nullptr, 0, nullptr);
    if (helper) CloseHandle(helper);
    LogLine("prize watch: hardware write watchpoints on exe+0x%llX, +0x%llX and +0x%llX (8 bytes each) for every thread "
            "(new threads within 3 s); now 0x%llX / 0x%llX / 0x%llX. The game's constructor (exe+0x4141E9) and destructor "
            "(exe+0x413F8D) are logged as normal, any other writer loudly%s",
        static_cast<unsigned long long>(kWatchRvas[0]), static_cast<unsigned long long>(kWatchRvas[1]),
        static_cast<unsigned long long>(kWatchRvas[2]), static_cast<unsigned long long>(g_lastValue[0]),
        static_cast<unsigned long long>(g_lastValue[1]), static_cast<unsigned long long>(g_lastValue[2]),
        helper ? "" : " (the arming thread could not start: OFF)");
}

}  // namespace

void PrizeGuardInit() {
    if (!GameBase()) return;
    if (SettingInt("KH2COOP_PRIZE_GUARD", 1) == 1) {
        static const std::uint8_t prologue[10] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10};
        if (InstallHook(kRvaAllocator, prologue, sizeof(prologue), reinterpret_cast<void*>(&DetourAllocator),
                        reinterpret_cast<void**>(&g_origAllocator), "prize allocator guard"))
            LogLine("prize guard: a prize manager that cannot be read makes the drop be left out instead of a crash "
                    "(KH2COOP_PRIZE_GUARD=0 = off)");
        static const std::uint8_t roomEnd[] = {0x48, 0x83, 0xEC, 0x28, 0x48, 0x8B, 0x0D, 0x65, 0x87, 0x64, 0x02};
        InstallHook(kRvaRoomEnd, roomEnd, sizeof(roomEnd), reinterpret_cast<void*>(&DetourRoomEnd),
                    reinterpret_cast<void**>(&g_origRoomEnd), "prize pools at a room's end");
    } else {
        LogLine("prize guard: OFF (KH2COOP_PRIZE_GUARD=0)");
    }
    InstallDropHooks();
    if (SettingInt("KH2COOP_WATCH_PRIZE", 0) == 1) {
        char text[16];
        if (SettingText("KH2COOP_WATCH", text, sizeof(text)) || SettingText("KH2COOP_READWATCH", text, sizeof(text)))
            LogLine("prize watch: NOT started (KH2COOP_WATCH / KH2COOP_READWATCH already use the debug registers)");
        else
            StartWatch();
    }
}

void PrizeGuardFrame() {
    InterlockedIncrement(&g_frame);
    if (g_watchOn && g_write != g_read) DrainWatch();
}

}  // namespace kh2coop::prize_guard

namespace kh2coop {

// The vectored handler's entry (crash_log.cpp calls it first for every single-step exception). Light: it may run on a
// thread with a small stack.
bool PrizeWatchOnSingleStep(void* exceptionPointers) {
    using namespace prize_guard;
    if (!g_watchOn) return false;
    CONTEXT* c = static_cast<EXCEPTION_POINTERS*>(exceptionPointers)->ContextRecord;
    bool handled = false;
    for (int n = 0; n < 4; ++n) {
        if (!(c->Dr6 & (1ull << n))) continue;
        const Addr address = DebugRegister(*c, n);
        for (unsigned k = 0; k < 3; ++k) {
            if (address != g_watchAddr[k]) continue;
            RecordWrite(c, k);
            c->Dr6 &= ~(1ull << n);
            handled = true;
        }
    }
    return handled;
}

}  // namespace kh2coop
