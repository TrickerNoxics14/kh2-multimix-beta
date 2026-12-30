// The game's own make of our Drive / Revert / Limit body (exe+0x3B3200 -> 0x1C21E0 -> 0x1A4570) takes two blocks from
// the model heap *(exe+0x9BA920) and does not check the answer (crash at exe+0x14228E). The heap is about 7 MB,
// first-fit, shared by every render instance in the game: with the copies' looks, old instances waiting for their
// release and the room's enemies in it there can be no hole for the Limit Form body and the game's make gets null.
// The mod cannot wrap the game's own make, so the heap itself is made bigger: exe+0x19C3A0 makes the allocator inside a
// buffer, and for the three calls that make the model heap (model_heap_grow_rules.hpp) the buffer is a bigger one of
// ours, the same allocator, the same code, only more room (the pattern of the menu's model pool, party_menu.cpp).
// The game gets the cache block it asked for (exe+0x39D300) and gives it back at the heap's end (exe+0x39D400, which
// only pops its size from the cache's stack): we leave both alone and only swap the buffer the allocator is made in.
// Two buffers take turns (the game makes the heap again at every mode change); an old one is never freed, so a pointer
// into an old heap (a render instance left from it) reads old memory and never the new heap's.
#include "model_heap_grow.hpp"

#include <windows.h>
#include <intrin.h>

#include "common.hpp"
#include "form_look.hpp"
#include "heap_grow.hpp"
#include "model_heap_grow_rules.hpp"

namespace kh2coop {
namespace {
namespace mhg = model_heap_grow;
using MakerFn = void*(__fastcall*)(void*, std::uintptr_t);
MakerFn g_original = nullptr;
bool g_hookTried = false, g_hooked = false;
constexpr std::uintptr_t kMakerRva = 0x19C3A0, kModelHeapGlobalRva = 0x9BA920;
constexpr int kMaxAdjusters = 4;
constexpr int kExtraKb = 8192;  // how much the model heap grows
HeapMakerAdjuster g_adjusters[kMaxAdjusters];
int g_adjusterCount = 0;

mhg::Slot g_slots[2];
int g_lastSlot = -1;
unsigned g_makes = 0;
// A slot that got a NEW, bigger block leaves the old block abandoned: readable, its stale nodes still linked.
// Its range is purged at the same make, once.
std::uintptr_t g_abandonedBase = 0, g_abandonedBytes = 0;

std::uintptr_t ImageEnd(std::uintptr_t base) {
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    return base + nt->OptionalHeader.SizeOfImage;
}

// A zeroed block of `bytes`, above the exe within 2 GB of it when that works (as the file heap), else anywhere. 0 = none.
std::uintptr_t AllocBuffer(std::uint64_t bytes) {
    const std::uintptr_t base = GameBase();
    const std::uintptr_t imageEnd = ImageEnd(base);
    for (unsigned k = 0; k < 60; ++k) {
        const std::uintptr_t at = heap_grow::NearExeCandidate(base, imageEnd, k, bytes);
        if (!at) break;
        void* p = VirtualAlloc(reinterpret_cast<void*>(at), static_cast<SIZE_T>(bytes), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (p) return reinterpret_cast<std::uintptr_t>(p);
    }
    return reinterpret_cast<std::uintptr_t>(VirtualAlloc(nullptr, static_cast<SIZE_T>(bytes), MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
}

std::uintptr_t LiveModelHeap() {
    std::uintptr_t live = 0;
    __try {
        live = *reinterpret_cast<const std::uintptr_t*>(GameBase() + kModelHeapGlobalRva);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        live = 0;  // the global is in the exe's data: it cannot fault; 0 = none registered
    }
    return live;
}

void GrowModelHeap(void*& buffer, std::uintptr_t& size, std::uintptr_t callerRva) {
    const unsigned n = ++g_makes;
    const std::uint64_t gameBytes = size;
    const std::uint64_t grown = mhg::GrownSize(gameBytes, kExtraKb);
    if (grown == gameBytes) {
        if (mhg::ShouldLogMake(n))
            LogLine("model heap: not made bigger (request %llu KB from exe+0x%llX is no model heap size): the game's own",
                static_cast<unsigned long long>(gameBytes / 1024), static_cast<unsigned long long>(callerRva));
        return;
    }
    const std::uintptr_t live = LiveModelHeap();
    const int slot = mhg::PickSlot(g_slots, live, g_lastSlot);
    if (!mhg::SlotFits(g_slots[slot], grown)) {
        // a first make, or a bigger one than before: a new block (an old one is never freed: a pointer into it stays readable)
        const std::uintptr_t block = AllocBuffer(grown);
        if (!block) {
            LogLine("model heap: no memory for %llu KB (error %lu): the game's own %llu KB is used",
                static_cast<unsigned long long>(grown / 1024), GetLastError(), static_cast<unsigned long long>(gameBytes / 1024));
            return;
        }
        if (g_slots[slot].base) {
            g_abandonedBase = g_slots[slot].base;
            g_abandonedBytes = static_cast<std::uintptr_t>(g_slots[slot].bytes);
        }
        g_slots[slot].base = block;
        g_slots[slot].bytes = grown;
    }
    g_lastSlot = slot;
    buffer = reinterpret_cast<void*>(g_slots[slot].base);
    size = static_cast<std::uintptr_t>(grown);
    if (mhg::ShouldLogMake(n))
        LogLine("model heap: made %llu KB in our buffer %p (slot %d) instead of the game's %llu KB, from exe+0x%llX; the game's own make of a body "
            "now has %llu KB more room (make %u)", static_cast<unsigned long long>(grown / 1024), buffer, slot,
            static_cast<unsigned long long>(gameBytes / 1024), static_cast<unsigned long long>(callerRva),
            static_cast<unsigned long long>((grown - gameBytes) / 1024), n);
}

void* __fastcall MakeAllocator(void* buffer, std::uintptr_t size) {
    const std::uintptr_t callerRva = reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - GameBase();
    const bool modelHeap = mhg::IsModelHeapMake(callerRva);
    if (modelHeap) GrowModelHeap(buffer, size, callerRva);
    for (int i = 0; i < g_adjusterCount; ++i) g_adjusters[i](buffer, size, callerRva);
    if (modelHeap) {
        // Whatever buffer the allocator is made in now (ours, the game's own when the grow is off or failed, or one an
        // adjuster changed) is about to be wiped: no render instance may stay linked in it. Not for the menu pool (no instance of it
        // is on the game's list as far as known).
        const std::uintptr_t lo = reinterpret_cast<std::uintptr_t>(buffer);
        FormLookPurgeInstanceRange(lo, lo + size, g_makes, "range of this make");
        if (g_abandonedBase) {
            FormLookPurgeInstanceRange(g_abandonedBase, g_abandonedBase + g_abandonedBytes, g_makes, "abandoned old block");
            g_abandonedBase = g_abandonedBytes = 0;
        }
    }
    return g_original(buffer, size);
}

bool EnsureHook() {
    if (g_hookTried) return g_hooked;
    g_hookTried = true;
    static constexpr std::uint8_t kPrologue[] = {0x48, 0x89, 0x5c, 0x24, 0x08, 0x57, 0x48, 0x83, 0xec, 0x20, 0x48, 0x8d, 0x59, 0x0f};
    g_hooked = InstallHookAlways(kMakerRva, kPrologue, sizeof(kPrologue), reinterpret_cast<void*>(MakeAllocator),
        reinterpret_cast<void**>(&g_original), "allocator maker (model heap, menu pool)");
    return g_hooked;
}
}  // namespace

void ModelHeapGrowInit() {
    if (!EnsureHook()) LogLine("model heap: the hook on the allocator's maker did not install: the game's own heaps");
}

bool RegisterHeapMakerAdjuster(HeapMakerAdjuster adjuster) {
    if (!EnsureHook() || g_adjusterCount >= kMaxAdjusters) return false;
    g_adjusters[g_adjusterCount++] = adjuster;
    return true;
}

}  // namespace kh2coop
