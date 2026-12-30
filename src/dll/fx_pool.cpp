// Larger effect buffer for co-op, with an optional log of how full it gets in each room.
//
// Effects (particles and similar) are all carved out of a single 512 KB region. When two
// players are fighting that region runs dry, the allocator at exe+0x4AF240 hands back null,
// and the callers store into it without looking (faults at exe+0x4B00DA and exe+0x4D3A84).
// To avoid that, the function that initialises the region is intercepted and given a buffer
// we allocated ourselves (kPoolBytes).
#include "fx_pool.hpp"

#include <windows.h>
#include <intrin.h>

#include <algorithm>
#include <cstdint>

#include "common.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

using Addr = std::uintptr_t;

// Offsets from the exe base.
constexpr Addr kInitHookRva = 0x4AF380;      // initialiser: (pool object, buffer, byte count)
constexpr Addr kPoolObjRva = 0xB60808;       // pool object; see the PoolField offsets below
constexpr Addr kHandleTableRva = 0x2B0D720;  // 64 qwords, a slot holding all ones is unused
constexpr Addr kNow = static_cast<Addr>(::kh2coop::offsets::kNow);      // bytes: world, room, door, padding; then u16 ids at +4
constexpr Addr kInField = static_cast<Addr>(::kh2coop::offsets::kInField);     // byte, zero while a room is still loading
constexpr Addr kModeWordRva = 0xB63628;      // dword, only shown in the log

// Fields inside the pool object.
constexpr Addr kPoolBegin = 8;
constexpr Addr kPoolEndOffset = 0x10;
constexpr Addr kPoolUsed = 0x18;

constexpr std::uint32_t kStockBytes = 0x80000;  // the game's own 512 KB
constexpr std::uint32_t kPoolBytes = 4096u * 1024u;
constexpr unsigned kReportEvery = 600;  // frames between progress lines
constexpr int kTableEntries = 64;

// First bytes of the initialiser, checked before hooking.
const std::uint8_t kInitPrologue[14] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48,
                                        0x83, 0xEC, 0x20, 0x48, 0x89, 0x51, 0x08};

using InitFn = void(__fastcall*)(void* pool, void* buffer, std::uint32_t size);

struct Config {
    std::uint32_t bytes = 0;  // size of the replacement buffer, 0 = not replacing
};

struct ReplaceState {
    InitFn original = nullptr;
    void* block = nullptr;  // allocated on first use, kept for the process lifetime
    bool gaveUp = false;
    unsigned replaced = 0;
    unsigned untouched = 0;
};

// What we know about the room currently being watched.
struct RoomWatch {
    bool active = false;
    std::uint8_t world = 0;
    std::uint8_t room = 0;
    std::uint16_t ids[3] = {0, 0, 0};
    std::uint32_t highWater = 0;
    std::uint32_t reported = 0;
    std::uint32_t capacity = 0;
    bool exceededStock = false;
    unsigned framesSince = 0;
};

Config g_cfg;
ReplaceState g_rep;
RoomWatch g_watch;

template <typename T>
T ReadExe(Addr rva) {
    const volatile T* p = reinterpret_cast<const volatile T*>(GameBase() + rva);
    return *p;
}

int CountHandleSlots() {
    int count = 0;
    for (; count < kTableEntries; ++count) {
        const Addr at = kHandleTableRva + static_cast<Addr>(count) * 8;
        if (ReadExe<std::uint64_t>(at) == ~0ull) break;
    }
    return count;
}

void LogFirstCalls(void* pool, std::uint32_t size) {
    static int seen = 0;
    if (seen >= 60) return;
    ++seen;
    const Addr caller = reinterpret_cast<Addr>(_ReturnAddress());
    const unsigned world = ReadExe<std::uint8_t>(kNow);
    const unsigned room = ReadExe<std::uint8_t>(kNow + 1);
    (void)pool;
    LogLine("effect pool: setup asked from exe+0x%llX, effect mode %u, world %02X room %02X, size %u KB",
        static_cast<unsigned long long>(caller - GameBase()), ReadExe<std::uint32_t>(kModeWordRva), world,
        room, size / 1024);
}

// Returns true when the replacement buffer was used.
bool TryReplace(void* pool, std::uint32_t size) {
    if (g_rep.block == nullptr) {
        g_rep.block = VirtualAlloc(nullptr, g_cfg.bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (g_rep.block == nullptr) {
            g_rep.gaveUp = true;
            LogLine("effect pool: can't allocate %u KB (error %lu); the game keeps its own %u KB",
                g_cfg.bytes / 1024, GetLastError(), size / 1024);
            return false;
        }
    }
    g_rep.original(pool, g_rep.block, g_cfg.bytes);
    ++g_rep.replaced;
    if (g_rep.replaced <= 3 || g_rep.replaced % 100 == 0) {
        LogLine("effect pool: made with our %u KB in place of the game's %u KB (load %u; handle bases in use %d of %d)",
            g_cfg.bytes / 1024, size / 1024, g_rep.replaced, CountHandleSlots(), kTableEntries);
    }
    return true;
}

void __fastcall InitDetour(void* pool, void* buffer, std::uint32_t size) {
    LogFirstCalls(pool, size);

    const bool wanted = reinterpret_cast<Addr>(pool) == GameBase() + kPoolObjRva && size < g_cfg.bytes &&
                        !g_rep.gaveUp;
    if (wanted) {
        if (TryReplace(pool, size)) return;
    } else {
        ++g_rep.untouched;
        if (g_rep.untouched <= 3) {
            LogLine("effect pool: setup of exe+0x%llX with %u KB left as the game has it",
                static_cast<unsigned long long>(reinterpret_cast<Addr>(pool) - GameBase()), size / 1024);
        }
    }
    g_rep.original(pool, buffer, size);
}

void ReportRoom(const char* reason) {
    LogLine("effect pool: room 0x%02X/0x%02X programs %u/%u/%u: peak %u B (%u KB) of %u KB, %s",
        static_cast<unsigned>(g_watch.world), static_cast<unsigned>(g_watch.room),
        static_cast<unsigned>(g_watch.ids[0]), static_cast<unsigned>(g_watch.ids[1]),
        static_cast<unsigned>(g_watch.ids[2]), g_watch.highWater, (g_watch.highWater + 1023) / 1024,
        g_watch.capacity / 1024, reason);
    g_watch.reported = g_watch.highWater;
    g_watch.framesSince = 0;
}

std::uint32_t LiveCapacity() {
    const std::uint64_t lo = ReadExe<std::uint64_t>(kPoolObjRva + kPoolBegin);
    const std::uint64_t hi = ReadExe<std::uint64_t>(kPoolObjRva + kPoolEndOffset);
    const bool valid = lo != 0 && hi > lo;
    return valid ? static_cast<std::uint32_t>(hi - lo + 0x10) : 0u;
}

void BeginWatch(std::uint8_t world, std::uint8_t room, const std::uint16_t (&ids)[3]) {
    g_watch.active = true;
    g_watch.world = world;
    g_watch.room = room;
    std::copy(ids, ids + 3, g_watch.ids);
    g_watch.highWater = 0;
    g_watch.reported = 0;
    g_watch.capacity = 0;
    g_watch.exceededStock = false;
    g_watch.framesSince = 0;
}

}  // namespace

void EffectPoolInit() {
    g_cfg.bytes = kPoolBytes;
    void* detour = reinterpret_cast<void*>(&InitDetour);
    void** trampoline = reinterpret_cast<void**>(&g_rep.original);
    if (!InstallHook(kInitHookRva, kInitPrologue, sizeof(kInitPrologue), detour, trampoline,
                     "effect pool setup (bigger pool)")) {
        g_cfg.bytes = 0;
        LogLine("effect pool: the game's own 512 KB; each room's peak logged");
        return;
    }
    LogLine("effect pool: %u KB in place of the game's 512 KB from the next room load in co-op; each room's peak logged",
        g_cfg.bytes / 1024);
}

void EffectPoolFrame() {
    const std::uint8_t world = ReadExe<std::uint8_t>(kNow);
    const bool noRoom = ReadExe<std::uint8_t>(kInField) == 0 || world == 0xFF;
    if (noRoom) {
        if (g_watch.active && g_watch.highWater != 0) ReportRoom("room left");
        g_watch.active = false;
        return;
    }

    const std::uint8_t room = ReadExe<std::uint8_t>(kNow + 1);
    std::uint16_t ids[3];
    for (unsigned k = 0; k < 3; ++k) ids[k] = ReadExe<std::uint16_t>(kNow + 4 + k * 2);

    if (g_watch.active) {
        const bool same = world == g_watch.world && room == g_watch.room && ids[0] == g_watch.ids[0] &&
                          ids[1] == g_watch.ids[1] && ids[2] == g_watch.ids[2];
        if (!same) {
            if (g_watch.highWater != 0) ReportRoom("programs changed");
            g_watch.active = false;
        }
    }
    if (!g_watch.active) BeginWatch(world, room, ids);

    g_watch.capacity = std::max(g_watch.capacity, LiveCapacity());
    g_watch.highWater = std::max(g_watch.highWater, ReadExe<std::uint32_t>(kPoolObjRva + kPoolUsed));

    if (!g_watch.exceededStock && g_watch.highWater > kStockBytes) {
        g_watch.exceededStock = true;
        ReportRoom("past 512 KB, more than the game's own pool holds");
        return;
    }
    ++g_watch.framesSince;
    if (g_watch.framesSince >= kReportEvery && g_watch.highWater > g_watch.reported) ReportRoom("so far");
}

}  // namespace kh2coop
