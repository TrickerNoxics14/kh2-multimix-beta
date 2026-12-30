// Gives the game a bigger file heap (file_heap.hpp; the facts and pure parts are in heap_grow.hpp).
// In a three-player game a room keeps a 7 MB top block of the game's 30 MB file heap for its whole stay, and without more
// room a friend's Drive look (2.2-3.7 MB) is refused most of the time: their copy stays plain Sora.
// The move: a zeroed block of our own (start 0x3C0 into its page, as the exe's), its start written into the qword at
// exe+0xBF33C0 and its end into exe+0xBF33C8 (both in the old heap, unused from then on), the top qword exe+0x749740 set
// to the end, and the two LEAs that know the start (exe+0x39D719, exe+0x39DAC1) turned into MOVs from that qword. Only
// when the game has not used its heap at all (heap_grow::HeapMoveRefusal) and no other thread is paused in the file code.
// The game's 64-slot handle table (exe+0x2B0D720, filled on demand by exe+0x4AD390, one slot per 32 MB region) takes the
// new block's regions like any other address: a 64 MB block needs 2-3 of the 64 slots.
#include "file_heap.hpp"

#include <windows.h>
#include <tlhelp32.h>

#include <cstdint>

#include "common.hpp"
#include "heap_grow.hpp"
#include "held_run_rules.hpp"

namespace kh2coop {
namespace {
namespace hg = heap_grow;
using uptr = std::uintptr_t;

hg::HeapBounds g_bounds;
bool g_boundsSet = false;
unsigned g_slotsLogged = 0;
std::uint64_t g_frames = 0;

uptr Base() { return GameBase(); }

template <typename T>
T At(uptr address) {
    return *reinterpret_cast<const volatile T*>(address);
}

uptr ImageEnd(uptr base) {
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    return base + nt->OptionalHeader.SizeOfImage;
}

void* AllocNearExe(uptr base, std::uint64_t heapBytes, uptr& placed) {
    const uptr imageEnd = ImageEnd(base);
    for (unsigned k = 0; k < 120; ++k) {
        const uptr at = hg::NearExeCandidate(base, imageEnd, k, heapBytes);
        if (!at) break;
        void* p = VirtualAlloc(reinterpret_cast<void*>(at), static_cast<SIZE_T>(hg::AllocBytesFor(heapBytes)),
                               MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (p) {
            placed = reinterpret_cast<uptr>(p);
            return p;
        }
    }
    return nullptr;
}

// Pauses every other thread of the game; false (and none paused) when one of them stands in the file code.
// No logging or C runtime calls between pause and resume: a paused thread may hold their locks.
struct Paused {
    HANDLE threads[256];
    unsigned count = 0;
};
bool PauseOthers(Paused& paused, uptr base, DWORD& busyThread) {
    busyThread = 0;
    const DWORD self = GetCurrentThreadId(), pid = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    THREADENTRY32 te{};
    te.dwSize = sizeof(te);
    bool ok = true;
    for (BOOL more = Thread32First(snap, &te); more && ok; more = Thread32Next(snap, &te)) {
        if (te.th32OwnerProcessID != pid || te.th32ThreadID == self) continue;
        HANDLE h = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, te.th32ThreadID);
        if (!h) continue;
        if (SuspendThread(h) == static_cast<DWORD>(-1)) {
            CloseHandle(h);
            continue;
        }
        CONTEXT ctx{};
        ctx.ContextFlags = CONTEXT_CONTROL;
        if (GetThreadContext(h, &ctx) && hg::InFileCode(static_cast<uptr>(ctx.Rip), base)) {
            busyThread = te.th32ThreadID;
            ok = false;
        }
        if (paused.count < 256) {
            paused.threads[paused.count++] = h;
        } else {
            ResumeThread(h);
            CloseHandle(h);
            ok = false;  // too many threads to hold safely
        }
    }
    CloseHandle(snap);
    return ok;
}
void ResumeAll(Paused& paused) {
    for (unsigned i = 0; i < paused.count; ++i) {
        ResumeThread(paused.threads[i]);
        CloseHandle(paused.threads[i]);
    }
    paused.count = 0;
}

bool PatchOpcode(uptr at) {
    DWORD old = 0;
    if (!VirtualProtect(reinterpret_cast<void*>(at), 1, PAGE_EXECUTE_READWRITE, &old)) return false;
    *reinterpret_cast<volatile std::uint8_t*>(at) = hg::kMovOpcode;
    DWORD unused = 0;
    VirtualProtect(reinterpret_cast<void*>(at), 1, old, &unused);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(at), 1);
    return true;
}

void ReadBounds() {
    const uptr base = Base();
    g_bounds = hg::LiveBounds(base, At<std::uint8_t>(base + hg::kLayoutOpcodeRva), At<std::uint64_t>(base + hg::kHeapStartRva),
                              At<std::uint64_t>(base + hg::kHeapEndQwordRva));
    g_boundsSet = true;
}

// What the held section needs and leaves behind (held_run::RunHeld passes it to its three steps).
struct MoveJob {
    uptr base;
    hg::HeapBlock block;
    hg::HeapStateNow state;
    Paused paused;
    DWORD busyThread;
    bool pausedOk;
    const char* late;
    bool patched;
};
bool JobPause(void* ctx) {
    auto* j = static_cast<MoveJob*>(ctx);
    j->pausedOk = PauseOthers(j->paused, j->base, j->busyThread);
    return j->pausedOk;
}
void JobWork(void* ctx) {
    auto* j = static_cast<MoveJob*>(ctx);
    const uptr base = j->base;
    const hg::HeapBlock& b = j->block;
    hg::HeapStateNow& s = j->state;
    // Same checks again with everyone held: nothing may have used the heap in between.
    s.depth = At<std::int32_t>(base + hg::kDepthRva);
    s.top = At<uptr>(base + hg::kHeapTopRva);
    s.layoutLimit = At<uptr>(base + hg::kLayoutLimitRva);
    s.listHead = At<uptr>(base + hg::kListHeadRva);
    j->late = hg::HeapMoveRefusal(s);
    if (j->late) return;
    *reinterpret_cast<volatile std::uint64_t*>(base + hg::kHeapStartRva) = b.start;
    *reinterpret_cast<volatile std::uint64_t*>(base + hg::kHeapEndQwordRva) = b.end;
    *reinterpret_cast<volatile std::uint64_t*>(base + hg::kHeapTopRva) = b.end;
    j->patched = PatchOpcode(base + hg::kLeaLayoutRva + hg::kOpcodeAt) && PatchOpcode(base + hg::kLeaFreeRva + hg::kOpcodeAt);
    if (!j->patched) {  // put the game's own heap back (the first patch may have failed too: it is the same write)
        *reinterpret_cast<volatile std::uint64_t*>(base + hg::kHeapTopRva) = base + hg::kHeapEndRva;
        *reinterpret_cast<volatile std::uint64_t*>(base + hg::kHeapStartRva) = 0;
        *reinterpret_cast<volatile std::uint64_t*>(base + hg::kHeapEndQwordRva) = 0;
    }
}
void JobResume(void* ctx) { ResumeAll(static_cast<MoveJob*>(ctx)->paused); }

const char* TryMove(std::uint64_t heapBytes, uptr& start, uptr& end, DWORD& busyThread) {
    const uptr base = Base();
    if (!kh2coop::ExeCodeIs(hg::kLeaLayoutRva, hg::kLeaLayout, 7))
        return "the layout's LEA is not the bytes we know (another build, or patched)";
    if (!kh2coop::ExeCodeIs(hg::kLeaFreeRva, hg::kLeaFree, 7))
        return "the free-bytes LEA is not the bytes we know (another build, or patched)";
    hg::HeapStateNow s;
    s.depth = At<std::int32_t>(base + hg::kDepthRva);
    s.top = At<uptr>(base + hg::kHeapTopRva);
    s.staticEnd = base + hg::kHeapEndRva;
    s.layoutLimit = At<uptr>(base + hg::kLayoutLimitRva);
    s.listHead = At<uptr>(base + hg::kListHeadRva);
    if (const char* why = hg::HeapMoveRefusal(s)) return why;
    uptr placed = 0;
    if (!AllocNearExe(base, heapBytes, placed)) return "no free address range within 2 GB above the exe";
    const hg::HeapBlock b = hg::PlanHeapBlock(placed, heapBytes);
    // rr/small-fixes (6): the pause, the work and the resume run through RunHeld, whose __finally resumes every held thread on
    // every path (a fault between them used to leave all other game threads suspended for good).
    MoveJob job{};
    job.base = base;
    job.block = b;
    job.state = s;
    held_run::RunHeld({JobPause, JobWork, JobResume, &job});
    busyThread = job.busyThread;
    if (!job.pausedOk) {
        VirtualFree(reinterpret_cast<void*>(placed), 0, MEM_RELEASE);
        return busyThread ? "a game thread was inside the file code" : "the other threads could not be held";
    }
    const char* late = job.late;
    const bool patched = job.patched;
    if (late) {
        VirtualFree(reinterpret_cast<void*>(placed), 0, MEM_RELEASE);
        return late;
    }
    if (!patched) {
        VirtualFree(reinterpret_cast<void*>(placed), 0, MEM_RELEASE);
        return "the code could not be patched (VirtualProtect)";
    }
    start = b.start;
    end = b.end;
    return nullptr;
}

unsigned HandleSlotsUsed() {
    const uptr table = Base() + hg::kHandleTableRva;
    unsigned used = 0;
    for (unsigned i = 0; i < hg::kHandleSlots; ++i)
        if (At<std::uint64_t>(table + 8u * i) != ~0ull && At<std::uint64_t>(table + 8u * i) != 0) ++used;
    return used;
}
constexpr std::uint64_t kFileHeapBytes = 64ull << 20;  // the game's own file heap is 30 MB
}  // namespace

void FileHeapGrowInit() {
    uptr start = 0, end = 0;
    DWORD busy = 0;
    const char* why = nullptr;
    __try {
        why = TryMove(kFileHeapBytes, start, end, busy);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        why = "a fault while moving (the game's heap is left as it was)";
    }
    ReadBounds();
    if (why) {
        LogLine("file heap: NOT moved (%s%s%lu); the game keeps its own 30 MB", why, busy ? ", thread " : "", busy);
        return;
    }
    LogLine("file heap: moved to 0x%llX..0x%llX (%llu MB, the game's own was 30 MB; exe+0x%llX from the exe's base)",
        static_cast<unsigned long long>(start), static_cast<unsigned long long>(end),
        static_cast<unsigned long long>((end - start) >> 20), static_cast<unsigned long long>(start - Base()));
}

void FileHeapFrame() {
    if (++g_frames % 120 != 0) return;
    __try {
        const unsigned used = HandleSlotsUsed();
        if (used != g_slotsLogged) {
            g_slotsLogged = used;
            LogLine("file heap: the game's handle table uses %u of %u slots (32 MB each)%s", used, hg::kHandleSlots,
                used >= 56 ? ": NEAR FULL" : "");
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

std::uintptr_t FileHeapStart() {
    if (!g_boundsSet) ReadBounds();
    return g_bounds.start;
}
std::uintptr_t FileHeapEnd() {
    if (!g_boundsSet) ReadBounds();
    return g_bounds.end;
}
bool FileHeapMoved() {
    if (!g_boundsSet) ReadBounds();
    return g_bounds.moved;
}

}  // namespace kh2coop
