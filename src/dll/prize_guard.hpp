// The rules for the game's prize pool allocator (pure, no game).
// The game keeps prize-pool managers in globals (exe+0x2A24E40, +0x2AEA388, +0x2AEA3D0, +0x2AEA420). Every prize drop
// goes through FUN_140413f00(manager, a, b, c) (exe+0x413F00), the only place that reads the manager's +0xBF8:
//     pool = [manager + 0xBF8]; if ([pool + 0x30] == 0) return 0; slot = [[pool + 0x20] + 8](pool + 0x20, 0xE8, 0); ...
// The global at exe+0x2AEA388 has been seen holding 0x100000001, so the read of [0x100000001 + 0xBF8] faults
// (exe+0x413F1A); what writes that value is unknown.
// Every caller treats a 0 result as "no allocation" (3DC950 tests it, 3DC3D0 tests it), so a manager that cannot be read
// is answered with 0 instead of letting the game fault: one drop is lost, nothing else.
// The check must not raise an exception (it would be logged as a first-chance crash), so the memory test is a callback
// (the DLL passes a VirtualQuery test).
#pragma once
#include <cstdint>

namespace kh2coop::prize_guard {

constexpr std::uint64_t kPoolPtrOffset = 0xBF8;   // manager -> pool
constexpr std::uint64_t kPoolLiveOffset = 0x10;   // pool -> its first live drop (0 = none), 0x28 bytes read of each
constexpr std::uint64_t kPoolVtableOffset = 0x20; // pool -> vtable pointer (the pool's allocator sub-object)
constexpr std::uint64_t kPoolCountOffset = 0x30;  // pool -> int: free entries (0 = nothing to give)
constexpr std::uint64_t kVtableSlotOffset = 8;    // the allocator function pointer, called when the count is non-zero

enum class Verdict : std::uint8_t { Ok, ManagerUnreadable, PoolUnreadable, VtableUnreadable, DropsUnreadable };

constexpr const char* VerdictName(Verdict v) {
    return v == Verdict::Ok                  ? "ok"
           : v == Verdict::ManagerUnreadable ? "the manager's pool pointer (+0xBF8) cannot be read"
           : v == Verdict::PoolUnreadable    ? "the pool's vtable pointer (+0x20) or free count (+0x30) cannot be read"
           : v == Verdict::VtableUnreadable  ? "the pool's vtable (+8) cannot be read"
                                             : "the pool's first live drop (+0x10) cannot be read";
}

// Whether FUN_140413f00(manager, ...) can run without faulting on a bad manager. readable(address, bytes) tests the
// memory without raising; read64 / read32 read 8 / 4 bytes (only called on an address readable() accepted).
// A pool whose free count is 0 makes the game return 0 before it reads the vtable, so the vtable is checked only when
// the count is non-zero (the checks match the real reads).
template <typename Readable, typename Read64, typename Read32>
Verdict Check(std::uint64_t manager, Readable&& readable, Read64&& read64, Read32&& read32) {
    if (manager == 0 || !readable(manager + kPoolPtrOffset, 8)) return Verdict::ManagerUnreadable;
    const std::uint64_t pool = read64(manager + kPoolPtrOffset);
    if (pool == 0 || !readable(pool + kPoolVtableOffset, 8) || !readable(pool + kPoolCountOffset, 4))
        return Verdict::PoolUnreadable;
    if (read32(pool + kPoolCountOffset) == 0) return Verdict::Ok;  // the game returns 0 itself
    const std::uint64_t vtable = read64(pool + kPoolVtableOffset);
    if (vtable == 0 || !readable(vtable + kVtableSlotOffset, 8)) return Verdict::VtableUnreadable;
    return Verdict::Ok;
}

// The same for the room's end (exe+0x3DC6D0), which takes the live drops out of two managers' pools and skips a manager
// that is 0.
template <typename Readable, typename Read64, typename Read32>
Verdict CheckRoomEnd(std::uint64_t manager, Readable&& readable, Read64&& read64, Read32&& read32) {
    if (manager == 0) return Verdict::Ok;
    const Verdict verdict = Check(manager, readable, read64, read32);
    if (verdict != Verdict::Ok) return verdict;
    const std::uint64_t live = read64(manager + kPoolPtrOffset) + kPoolLiveOffset;
    if (!readable(live, 8)) return Verdict::DropsUnreadable;
    const std::uint64_t first = read64(live);
    return first == 0 || readable(first, 0x28) ? Verdict::Ok : Verdict::DropsUnreadable;
}

// Whether the n-th (1-based) refusal gets a full log line: the first 3, then one per 100.
constexpr bool ShouldLogRefusal(unsigned n) { return n >= 1 && (n <= 3 || n % 100 == 0); }

// ---- The write watch ----------------------------------------------------------------------------------------------
// A write breakpoint traps AFTER the writing instruction, so the trapped RIP is the next instruction. The only writers the
// exe has for the watched globals: the constructor (exe+0x4141E9: 48 89 1D rel32, 7 bytes) and the destructor
// (exe+0x413F8D: 48 C7 05 rel32 imm32, 11 bytes).
constexpr std::uint32_t kCtorStoreRva = 0x4141E9, kDtorStoreRva = 0x413F8D;
constexpr std::uint32_t kCtorResumeRva = kCtorStoreRva + 7, kDtorResumeRva = kDtorStoreRva + 11;

// rva = the trapped RIP as an exe RVA (0 when it is outside the exe).
constexpr bool IsExpectedWriter(std::uint32_t rva) { return rva == kCtorResumeRva || rva == kDtorResumeRva; }

// Whether the n-th (1-based) trap of a kind gets a log line: expected writers (normal) only the first 6; any other
// writer is loud, the first 40, then one per 50.
constexpr bool ShouldLogWrite(bool expected, unsigned n) {
    return n >= 1 && (expected ? n <= 6 : (n <= 40 || n % 50 == 0));
}

// ---- lane drops (batch 2): the friend's drop entry points -------------------------------------------------------
// Between ReplayEnter(true) and ReplayLeave(true) on the calling thread, the drop functions exe+0x3DC170 / 0x3DC3D0 / 0x42A980 / 0x42AD40
// count as the HOST's replayed call (world_mirror.cpp's DropAtPlace and script replay), never as the friend's own.
// (No RAII object: the caller uses __try, which cannot live in a function with objects that unwind.)
inline int& ReplayDepth() { static thread_local int depth = 0; return depth; }
inline void ReplayEnter(bool active) { if (active) ++ReplayDepth(); }
inline void ReplayLeave(bool active) { if (active && ReplayDepth() > 0) --ReplayDepth(); }
inline bool ReplayActive() { return ReplayDepth() > 0; }

// ---- the DLL side (prize_guard.cpp) ----------------------------------------------------------------------------------
void PrizeGuardInit();   // from OnInit: the hooks on exe+0x413F00 and exe+0x3DC6D0 and, with KH2COOP_WATCH_PRIZE=1, the write watch
void PrizeGuardFrame();  // from the always-on frame work: drains the watch's records into the log
bool Readable(std::uint64_t address, std::uint64_t bytes);  // committed, readable memory; raises nothing

}  // namespace kh2coop::prize_guard

namespace kh2coop {
// The vectored handler's entry (crash_log.cpp calls it first for a single-step): true = a prize watchpoint, handled.
bool PrizeWatchOnSingleStep(void* exceptionPointers);
}
