// The file heap guard: see heap_guard.hpp.
//
// The game's top blocks (all addresses exe+):
//   0x39D300(size): rounds the size up to 0x80, takes one off the depth index (0x749750, starts at 5), stores the size
//     in the block stack (u64[5] at 0x29FB400), lowers the heap top (0x749740) by it, then walks the file list (head
//     0x29F33C8, next = 0x4AD270(+0x70)) and for every file with data + size above the new top: a group below 10000
//     (signed: +0x48 < 0x2710) gets state 0 (+1) and data 0 (+0x60), place (+0x58) kept, nothing torn down; a group of
//     10000 and up is torn down and unlinked. Then it zeroes [new top, new top + size) and returns the new top.
//   0x39D400(block): hands the block back: adds the stack's size to the top and the depth index goes up by one. It puts
//     nothing back. The game reads a wiped file again only at its next layout (0x39D460 -> 0x39D590), and then only if
//     it fits under that layout's limit: until then the file's actors (motion controllers, models) point at zeroes.
// The guard copies each loaded file (state 3, groups 0-9999) the block is about to wipe, before the game's code runs,
// and puts the copy back when the block is given back, or on a later frame once the heap's top is back above it, when
// the file is still the same entry, still unloaded with the same place and size, not marked for deletion, and no other
// file holds data in its range. The copy is the file as it was, fixed up for that very address, so the actors'
// pointers are right again and nothing is read or set up twice (a read-back would run the file's set-up a second
// time).
#include "heap_guard.hpp"

#include <windows.h>

#include <cstdint>
#include <cstring>

#include "common.hpp"
#include "file_heap.hpp"

namespace kh2coop {
namespace {

using uptr = std::uintptr_t;
using u64 = std::uint64_t;
using u32 = std::uint32_t;
using u8 = std::uint8_t;

constexpr uptr kTopAlloc = 0x39D300;
constexpr uptr kTopRelease = 0x39D400;
const u8 kTopAllocBytes[] = {0x40, 0x56, 0x48, 0x83, 0xEC, 0x20};    // push rsi; sub rsp, 0x20
const u8 kTopReleaseBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20};  // push rbx; sub rsp, 0x20
// further in (after the hooks' own bytes, so a common prologue alone doesn't pass): the allocator's size rounding
// (+0xC lea rsi, [rcx + 0x7F]; dec eax) and the release's "BAR" test (+6 cmp byte ptr [rcx], 0x42)
const u8 kTopAllocMore[] = {0x48, 0x8D, 0x71, 0x7F, 0xFF, 0xC8};
const u8 kTopReleaseMore[] = {0x80, 0x39, 0x42};
constexpr uptr kHeapTop = 0x749740;      // u64: the heap's top (absolute)
constexpr uptr kTopDepth = 0x749750;     // i32: 5 minus the blocks out
constexpr uptr kFileListHead = 0x29F33C8;
constexpr uptr kResolveHandle = 0x4AD270;
constexpr uptr kReaderActive = 0x2A0D628;  // non-zero while the file reader works
// file entry fields
constexpr uptr kState = 0x1, kName = 0x4, kFlags = 0x44, kGroup = 0x48, kSize = 0x50, kPlace = 0x58, kData = 0x60,
               kLink = 0x70;
constexpr u32 kFlagDeleting = 2;

constexpr int kMaxShadows = 64;
constexpr u64 kMaxShadowBytes = 32ull << 20;  // the game's own blocks go up to 15 MB (exe+0x151D5D)
constexpr u64 kShadowLifeMs = 180000;         // a block still out after 3 minutes: the copy goes, the game reads it later

struct Shadow {
    bool used = false;
    uptr entry = 0;
    char name[48] = {};
    int group = 0;
    u64 size = 0;
    uptr place = 0;
    uptr data = 0;
    uptr block = 0;  // the new top the block's call returned (0 until it returned): the wiped part starts there
    void* copy = nullptr;
    u64 since = 0;
    u64 hash = 0;  // of the bytes as they were (the log says whether they are the same after the put back)
};

using AllocFn = uptr(__fastcall*)(u64 size);
using ReleaseFn = u64(__fastcall*)(uptr block);
AllocFn g_origAlloc = nullptr;
ReleaseFn g_origRelease = nullptr;
SRWLOCK g_lock = SRWLOCK_INIT;
Shadow g_shadows[kMaxShadows];
u64 g_shadowBytes = 0;
int g_shadowCount = 0;
bool g_on = false;
constexpr u64 kReserve = 2048ull << 10;
// counts
u32 cBlocks = 0, cWiping = 0, cKept = 0, cRestored = 0, cDropped = 0, cNoRoom = 0, cLogs = 0, cBlockLogs = 0;
u64 cLargestBlock = 0, cLargestWiping = 0;

template <typename T>
T Get(uptr address) {
    return *reinterpret_cast<const volatile T*>(address);
}
template <typename T>
void Put(uptr address, T value) {
    *reinterpret_cast<volatile T*>(address) = value;
}

uptr NextFile(uptr entry) {
    return reinterpret_cast<uptr(__fastcall*)(u32)>(GameBase() + kResolveHandle)(Get<u32>(entry + kLink));
}

bool SameName(uptr entry, const char* name) {
    return std::strncmp(reinterpret_cast<const char*>(entry + kName), name, sizeof(Shadow::name) - 1) == 0;
}

bool Listed(uptr entry) {
    int hops = 0;
    for (uptr r = Get<uptr>(GameBase() + kFileListHead); r && hops < 20000; r = NextFile(r), ++hops)
        if (r == entry) return true;
    return false;
}

// Another listed file holds data in [from, from + size).
bool OtherDataIn(uptr self, uptr from, u64 size) {
    int hops = 0;
    for (uptr r = Get<uptr>(GameBase() + kFileListHead); r && hops < 20000; r = NextFile(r), ++hops) {
        if (r == self || (Get<u32>(r + kFlags) & kFlagDeleting)) continue;
        const uptr data = Get<uptr>(r + kData);
        if (!data) continue;
        if (data < from + size && from < data + Get<u64>(r + kSize)) return true;
    }
    return false;
}

u64 HashBytes(const void* from, u64 size) {
    const u8* b = static_cast<const u8*>(from);
    u64 h = 1469598103934665603ull;
    for (u64 i = 0; i < size; ++i) h = (h ^ b[i]) * 1099511628211ull;
    return h;
}

void FreeShadow(Shadow& s) {
    if (s.copy) VirtualFree(s.copy, 0, MEM_RELEASE);
    g_shadowBytes -= s.size;
    --g_shadowCount;
    s = Shadow{};
}

// Before a top block of `size`: copies the loaded files it is going to wipe.
void KeepWhatTheBlockWipes(u64 size) {
    const uptr base = GameBase();
    const u64 rounded = (size + 0x7F) & ~static_cast<u64>(0x7F);
    const uptr top = Get<uptr>(base + kHeapTop);
    if (top < FileHeapStart() || top > FileHeapEnd() || rounded > top) return;  // live bounds
    const uptr newTop = top - rounded;
    ++cBlocks;
    if (rounded > cLargestBlock) cLargestBlock = rounded;
    int hops = 0;
    unsigned wiped = 0;
    for (uptr r = Get<uptr>(base + kFileListHead); r && hops < 20000; r = NextFile(r), ++hops) {
        const int group = Get<int>(r + kGroup);
        const uptr data = Get<uptr>(r + kData);
        const u64 fileSize = Get<u64>(r + kSize);
        // From-the-end files (negative groups) are left to the game: it lays them out just under the top, where its
        // blocks are taken from, so wiping them is its own design (they are short-lived and asked for again).
        if (group < 0 || group >= 10000 || !data || data + fileSize <= newTop) continue;
        if (Get<u8>(r + kState) != 3 || (Get<u32>(r + kFlags) & kFlagDeleting) || fileSize == 0) continue;
        ++wiped;
        const char* name = reinterpret_cast<const char*>(r + kName);
        int slot = -1;
        for (int i = 0; i < kMaxShadows && slot < 0; ++i)
            if (!g_shadows[i].used) slot = i;
        void* copy = nullptr;
        if (slot >= 0 && g_shadowBytes + fileSize <= kMaxShadowBytes)
            copy = VirtualAlloc(nullptr, static_cast<SIZE_T>(fileSize), MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!copy) {
            ++cNoRoom;
            if (cLogs++ < 60)
                LogLine("heap guard: a top block of %llu KB wipes %.40s (group %d, %llu KB, loaded) and there is no room "
                    "to keep a copy (%d kept, %llu KB): the game reads it again at its next layout",
                    static_cast<unsigned long long>(rounded >> 10), name, group,
                    static_cast<unsigned long long>(fileSize >> 10), g_shadowCount,
                    static_cast<unsigned long long>(g_shadowBytes >> 10));
            continue;
        }
        bool copied = true;
        __try {
            std::memcpy(copy, reinterpret_cast<const void*>(data), static_cast<std::size_t>(fileSize));
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            copied = false;
        }
        if (!copied) {
            VirtualFree(copy, 0, MEM_RELEASE);
            if (cLogs++ < 60) LogLine("heap guard: %.40s could not be read to keep a copy: left to the game", name);
            continue;
        }
        Shadow& s = g_shadows[slot];
        s.used = true;
        s.entry = r;
        strncpy_s(s.name, name, _TRUNCATE);
        s.group = group;
        s.size = fileSize;
        s.place = Get<uptr>(r + kPlace);
        s.data = data;
        s.block = 0;
        s.copy = copy;
        s.since = GetTickCount64();
        s.hash = HashBytes(copy, fileSize);
        g_shadowBytes += fileSize;
        ++g_shadowCount;
        ++cKept;
        if (cLogs++ < 60)
            LogLine("heap guard: a top block of %llu KB (heap top %p -> %p, %d out) wipes %.40s (group %d, %llu KB at %p, "
                "loaded): a copy is kept to put back when the block is given back",
                static_cast<unsigned long long>(rounded >> 10), reinterpret_cast<void*>(top),
                reinterpret_cast<void*>(newTop), 5 - Get<int>(base + kTopDepth) + 1, s.name, group,
                static_cast<unsigned long long>(fileSize >> 10), reinterpret_cast<void*>(data));
    }
    if (wiped) {
        ++cWiping;
        if (rounded > cLargestWiping) cLargestWiping = rounded;
    } else if (rounded >= (1ull << 20) && cBlockLogs < 30) {
        ++cBlockLogs;
        LogLine("heap guard: a top block of %llu KB (heap top %p -> %p) wipes no loaded file",
            static_cast<unsigned long long>(rounded >> 10), reinterpret_cast<void*>(top), reinterpret_cast<void*>(newTop));
    }
}

enum class Restore { Done, Wait, Drop };

// Puts a kept file back when nothing stands against it. `why` names what dropped it.
Restore TryRestore(Shadow& s, const char*& why) {
    const uptr base = GameBase();
    if (s.data + s.size > Get<uptr>(base + kHeapTop)) return Restore::Wait;  // a block still covers it (cheap: first)
    if (!Listed(s.entry) || !SameName(s.entry, s.name) || Get<int>(s.entry + kGroup) != s.group) {
        why = "the game dropped the file";
        return Restore::Drop;
    }
    if (Get<u8>(s.entry + kState) != 0 || Get<uptr>(s.entry + kData) != 0) {
        why = "the game read it again itself";
        return Restore::Drop;
    }
    if (Get<uptr>(s.entry + kPlace) != s.place || Get<u64>(s.entry + kSize) != s.size) {
        why = "a layout gave it another place";
        return Restore::Drop;
    }
    if (Get<u32>(s.entry + kFlags) & kFlagDeleting) {
        why = "the game is deleting it";
        return Restore::Drop;
    }
    if (OtherDataIn(s.entry, s.data, s.size)) {
        why = "another file holds data there now";
        return Restore::Drop;
    }
    // Only the part the block took (from its start up): the head below it was never touched, and the game may
    // have changed it since.
    const uptr from = (s.block > s.data && s.block < s.data + s.size) ? s.block : s.data;
    std::memcpy(reinterpret_cast<void*>(from), static_cast<const u8*>(s.copy) + (from - s.data),
        static_cast<std::size_t>(s.data + s.size - from));
    MemoryBarrier();
    Put<uptr>(s.entry + kData, s.data);
    Put<u8>(s.entry + kState, 3);
    return Restore::Done;
}

// Tries every kept copy; `released` is the block just given back (0 from the frame).
void RestoreKept(uptr released) {
    const u64 now = GetTickCount64();
    for (Shadow& s : g_shadows) {
        if (!s.used) continue;
        const char* why = "";
        Restore result = Restore::Wait;
        __try {
            result = TryRestore(s, why);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            result = Restore::Drop;
            why = "an exception reading the file list";
        }
        if (result == Restore::Wait && now - s.since > kShadowLifeMs) {
            result = Restore::Drop;
            why = "its block is still out after 3 minutes";
        }
        if (result == Restore::Done) {
            ++cRestored;
            const bool same = HashBytes(reinterpret_cast<const void*>(s.data), s.size) == s.hash;
            if (cLogs++ < 60)
                LogLine("heap guard: %.40s (group %d, %llu KB) put back at %p %llu ms after it was wiped (%s): %s", s.name,
                    s.group, static_cast<unsigned long long>(s.size >> 10), reinterpret_cast<void*>(s.data),
                    static_cast<unsigned long long>(now - s.since),
                    released ? (released == s.block ? "its block given back" : "a block given back") : "on a frame",
                    same ? "the same bytes as before the block" : "its head changed while the block was out (kept as it is)");
            FreeShadow(s);
        } else if (result == Restore::Drop) {
            ++cDropped;
            if (cLogs++ < 60)
                LogLine("heap guard: %.40s (group %d) not put back: %s", s.name, s.group, why);
            FreeShadow(s);
        }
    }
}

// The lock is never held across the game's own code (its teardown calls could come back here: an SRW lock taken twice
// on one thread hangs it).
uptr __fastcall OnTopAlloc(u64 size) {
    AcquireSRWLockExclusive(&g_lock);
    __try {
        KeepWhatTheBlockWipes(size);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (cLogs++ < 60) LogLine("heap guard: exception copying the files a top block wipes: the block goes on as it is");
    }
    ReleaseSRWLockExclusive(&g_lock);
    const uptr block = g_origAlloc(size);
    AcquireSRWLockExclusive(&g_lock);
    for (Shadow& s : g_shadows)
        if (s.used && s.block == 0) s.block = block;
    ReleaseSRWLockExclusive(&g_lock);
    return block;
}

u64 __fastcall OnTopRelease(uptr block) {
    const u64 result = g_origRelease(block);
    // With a read in flight a wiped file may be the one being read again: the frame puts it back once the reader is
    // idle (or finds it read and lets the copy go).
    if (Get<uptr>(GameBase() + kReaderActive) == 0) {
        AcquireSRWLockExclusive(&g_lock);
        if (g_shadowCount) RestoreKept(block);
        ReleaseSRWLockExclusive(&g_lock);
    }
    return result;
}

// Debug command 38 (heapblock): a top block that reaches `kb` KB into the loaded files, held for `frames` frames, then
// given back: the guard keeps them and puts them back (a check of the guard). Only in the field with the reader idle
// and no from-the-end file in its way (those the guard leaves to the game).
struct DebugBlock {
    bool pending = false;
    u64 kb = 0;
    int frames = 0;
    uptr block = 0;
    u64 size = 0;
};
DebugBlock g_dbg;

void DebugBlockFrame() {
    const uptr base = GameBase();
    if (g_dbg.block) {
        if (--g_dbg.frames > 0) return;
        LogLine("heap guard: debug block of %llu KB given back", static_cast<unsigned long long>(g_dbg.size >> 10));
        reinterpret_cast<u64(__fastcall*)(uptr)>(base + kTopRelease)(g_dbg.block);
        g_dbg = DebugBlock{};
        return;
    }
    if (!g_dbg.pending || Get<uptr>(base + kReaderActive) != 0) return;
    g_dbg.pending = false;
    const uptr top = Get<uptr>(base + kHeapTop);
    uptr filesEnd = 0;
    int hops = 0, fromEnd = 0;
    for (uptr r = Get<uptr>(base + kFileListHead); r && hops < 20000; r = NextFile(r), ++hops) {
        const int group = Get<int>(r + kGroup);
        const uptr data = Get<uptr>(r + kData);
        if (!data) continue;
        if (group < 0) {
            ++fromEnd;
            continue;
        }
        if (group < 10000 && data + Get<u64>(r + kSize) > filesEnd) filesEnd = data + Get<u64>(r + kSize);
    }
    if (fromEnd || !filesEnd || filesEnd > top) {
        LogLine("heap guard: debug block not taken (%d from-the-end files hold data, files end %p, top %p)", fromEnd,
            reinterpret_cast<void*>(filesEnd), reinterpret_cast<void*>(top));
        return;
    }
    g_dbg.size = ((top - filesEnd) + (g_dbg.kb << 10) + 0x7F) & ~static_cast<u64>(0x7F);
    LogLine("heap guard: debug block of %llu KB (%llu KB into the files) for %d frames", 
        static_cast<unsigned long long>(g_dbg.size >> 10), static_cast<unsigned long long>(g_dbg.kb), g_dbg.frames);
    g_dbg.block = reinterpret_cast<uptr(__fastcall*)(u64)>(base + kTopAlloc)(g_dbg.size);
    if (g_dbg.frames < 1) g_dbg.frames = 1;
}

}  // namespace

void HeapGuardDebugBlock(int kb, int frames) {
    if (!g_on || g_dbg.block || kb <= 0) return;
    g_dbg.pending = true;
    g_dbg.kb = static_cast<u64>(kb);
    g_dbg.frames = frames;
}

void HeapGuardInit() {
    const auto same = [](uptr rva, const u8* bytes, std::size_t n) {
        return kh2coop::ExeCodeIs(rva, bytes, n);
    };
    if (!same(kTopAlloc + 0xC, kTopAllocMore, sizeof kTopAllocMore) ||
        !same(kTopRelease + 6, kTopReleaseMore, sizeof kTopReleaseMore)) {
        LogLine("heap guard: off: the top block functions differ on this build");
        return;
    }
    const bool alloc = InstallHookAlways(kTopAlloc, kTopAllocBytes, sizeof kTopAllocBytes,
        reinterpret_cast<void*>(&OnTopAlloc), reinterpret_cast<void**>(&g_origAlloc),
        "file heap top block (keeps a copy of the loaded files it wipes)");
    if (!alloc) {
        LogLine("heap guard: off: the top block function differs on this build");
        return;
    }
    const bool release = InstallHookAlways(kTopRelease, kTopReleaseBytes, sizeof kTopReleaseBytes,
        reinterpret_cast<void*>(&OnTopRelease), reinterpret_cast<void**>(&g_origRelease),
        "file heap top block given back (puts the kept files back)");
    if (!release) {
        // The copies would never go back at the release; the frame still puts them back once the top is above them.
        LogLine("heap guard: the release function differs on this build: kept files go back on a frame instead");
    }
    g_on = true;
    LogLine("heap guard: on (a loaded file a top block wipes is kept and put back; room reserve for blocks %llu KB)",
        static_cast<unsigned long long>(kReserve >> 10));
}

void HeapGuardFrame() {
    if (!g_on) return;
    __try {
        if (g_dbg.pending || g_dbg.block) DebugBlockFrame();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("heap guard: exception in the debug block");
        g_dbg = DebugBlock{};
    }
    static u64 reportAt = 0;
    const u64 now = GetTickCount64();
    if (g_shadowCount && Get<uptr>(GameBase() + kReaderActive) == 0 && TryAcquireSRWLockExclusive(&g_lock)) {
        if (g_shadowCount) RestoreKept(0);
        ReleaseSRWLockExclusive(&g_lock);
    }
    if (cWiping && now - reportAt > 60000) {
        reportAt = now;
        LogLine("heap guard: top blocks %u (largest %llu KB), %u wiped loaded files (largest such block %llu KB): kept %u, "
            "put back %u, not put back %u, no room for a copy %u; %d copies held (%llu KB)",
            cBlocks, static_cast<unsigned long long>(cLargestBlock >> 10), cWiping,
            static_cast<unsigned long long>(cLargestWiping >> 10), cKept, cRestored, cDropped, cNoRoom, g_shadowCount,
            static_cast<unsigned long long>(g_shadowBytes >> 10));
    }
}

bool FileHeapRoom(long long& freeBytes, int& topBlocks) {
    __try {
        const uptr base = GameBase();
        const uptr top = Get<uptr>(base + kHeapTop);
        if (top <= FileHeapStart() || top > FileHeapEnd()) return false;  // live bounds
        uptr lowestFromEnd = top;  // from-the-end files (negative groups) stay where the last layout put them
        u64 fromEndUnplaced = 0, unplaced = 0;
        uptr filesEnd = FileHeapStart();
        int hops = 0;
        for (uptr r = Get<uptr>(base + kFileListHead); r && hops < 20000; r = NextFile(r), ++hops) {
            const int group = Get<int>(r + kGroup);
            const u64 size = Get<u64>(r + kSize);
            const uptr place = Get<uptr>(r + kPlace);
            if (group < 0) {
                if (!place) fromEndUnplaced += size;
                else if (place < lowestFromEnd) lowestFromEnd = place;
                continue;
            }
            if (group >= 10000) continue;  // cached files: a block takes them down properly, a layout frees them
            if (!place) {
                unplaced += size;  // asked for, placed at the next layout
                continue;
            }
            if (place + size > filesEnd) filesEnd = place + size;
        }
        const long long usable = static_cast<long long>(lowestFromEnd < top ? lowestFromEnd : top) -
                                 static_cast<long long>(fromEndUnplaced);
        freeBytes = usable - static_cast<long long>(filesEnd) - static_cast<long long>(unplaced);
        topBlocks = 5 - Get<int>(base + kTopDepth);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::uint64_t FileHeapReserve() { return kReserve; }

}  // namespace kh2coop
