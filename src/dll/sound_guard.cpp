#include "sound_guard.hpp"

#include <windows.h>
#include <intrin.h>

#include <cstdint>
#include <cstring>

#include "common.hpp"
#include "sound_msg_rules.hpp"

// exe+0x1DF7B0(id, data, size) = the sound fiber's type-0 message handler. For an "ORIGIN" wrapper with
// *(data+0x20) != 0 it deletes the old bank of that id and passes *(data+0x20) (a registry sub-entry buffer, a
// process-heap _aligned_malloc block written by the pack fixup exe+0x3A64F0) to exe+0x13B2E0, whose first act is
// strncmp(p, "SEDBSSCF", 8). That block can be freed and its pages returned to the OS before the message is handled:
// access violation in ucrtbase memcmp. Who frees it is not proven (candidates: the release of the previous top block
// exe+0x39D400, the SeBlock branch of this same function, a range destroy exe+0x12EF30/0x12E460, a stale registry range
// after a move). The guard drops only a message whose pointer is NOT READABLE (the game would fault on it); the probe
// rings name the freer when it happens again.
namespace kh2coop {
namespace {

constexpr std::uintptr_t kHandlerRva = 0x1DF7B0, kDestroyRva = 0x12E460, kOriginSigRva = 0x5B4B24;
constexpr std::uint8_t kHandlerBytes[] = {0x40, 0x53, 0x56, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x60};  // push rbx; push rsi; push r14; sub rsp,60h
constexpr std::uint8_t kDestroyBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18};
constexpr int kRing = 32;
constexpr LONG kLogCap = 40;  // lines of this module per game

struct Msg { std::uint32_t id; std::uint32_t size; std::uintptr_t data, origin20, caller; DWORD tick; std::uint8_t cls; std::uint8_t dropped; };
struct Destroy { std::uintptr_t object, range, caller; DWORD tick; };

Msg g_msgs[kRing];
Destroy g_destroys[kRing];
volatile LONG g_msgNext = 0, g_destroyNext = 0, g_logged = 0;
volatile LONG g_checked = 0, g_dropped = 0;

using HandlerFn = void(__fastcall*)(int id, std::uintptr_t data, int size);
using DestroyFn = std::uintptr_t(__fastcall*)(std::uintptr_t a, std::uintptr_t b, std::uintptr_t c, std::uintptr_t d);
HandlerFn g_realHandler = nullptr;
DestroyFn g_realDestroy = nullptr;

sound_msg::MemClass ClassOf(std::uintptr_t address) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<const void*>(address), &mbi, sizeof(mbi))) return sound_msg::MemClass::Free;
    return sound_msg::Classify(mbi.State, mbi.Protect);
}

bool Readable(std::uintptr_t address, std::size_t bytes) {
    return ClassOf(address) == sound_msg::MemClass::Committed && ClassOf(address + bytes - 1) == sound_msg::MemClass::Committed;
}

bool Log() { return InterlockedIncrement(&g_logged) <= kLogCap; }

void __fastcall HandlerDetour(int id, std::uintptr_t data, int size) {
    const auto base = GameBase();
    Msg m{};
    m.id = static_cast<std::uint32_t>(id);
    m.size = static_cast<std::uint32_t>(size);
    m.data = data;
    m.caller = reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - base;
    m.tick = GetTickCount();
    bool drop = false;
    // Only look at what the game itself would read: size != 0, 7 signature bytes, then the word at +0x20.
    if (size != 0 && data && Readable(data, 0x28) && sound_msg::IsOriginSignature(reinterpret_cast<const std::uint8_t*>(data)) &&
        std::memcmp(reinterpret_cast<const void*>(data), reinterpret_cast<const void*>(base + kOriginSigRva), 7) == 0) {
        std::uintptr_t p = 0;
        std::memcpy(&p, reinterpret_cast<const void*>(data + 0x20), sizeof(p));
        m.origin20 = p;
        if (p != 0) {
            InterlockedIncrement(&g_checked);
            const auto first = ClassOf(p), last = ClassOf(p + 7);
            m.cls = static_cast<std::uint8_t>(first) | static_cast<std::uint8_t>(static_cast<std::uint8_t>(last) << 4);
            if (!sound_msg::OriginDataUsable(p, first, last)) {
                drop = true;
                InterlockedIncrement(&g_dropped);
                // The first-class value 0..4 = Committed, Free, Reserved, NoAccess, Guard (low nibble first byte, high nibble last byte).
                if (Log())
                    LogLine("sound guard: dropped a sound message whose ORIGIN data pointer %p is not readable (class %u/%u; id %d, message %p, size %d, "
                        "queued from exe+0x%llX, dropped so far %ld): the game would have faulted in strncmp (exe+0x13B2E0). The old bank of "
                        "id %d stays (the game's delete exe+0x1363B0 is skipped too). Dump follows",
                        reinterpret_cast<void*>(p), static_cast<unsigned>(first), static_cast<unsigned>(last),
                        id, reinterpret_cast<void*>(data), size, static_cast<unsigned long long>(m.caller), g_dropped, id);
                m.dropped = 1;
            }
        }
    }
    const LONG at = (InterlockedIncrement(&g_msgNext) - 1) & (kRing - 1);
    g_msgs[at] = m;
    if (drop) {
        SoundGuardDump("a dropped sound message");
        return;
    }
    g_realHandler(id, data, size);
}

std::uintptr_t __fastcall DestroyDetour(std::uintptr_t a, std::uintptr_t b, std::uintptr_t c, std::uintptr_t d) {
    Destroy e{};
    e.object = a;
    e.caller = reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - GameBase();
    e.tick = GetTickCount();
    // The registry object's range (exe+0x12E100 compares +0x658 and size +0x640); read only when the object itself is readable.
    if (a && Readable(a + 0x640, 0x20)) {
        std::memcpy(&e.range, reinterpret_cast<const void*>(a + 0x658), sizeof(e.range));
    }
    const LONG at = (InterlockedIncrement(&g_destroyNext) - 1) & (kRing - 1);
    g_destroys[at] = e;
    return g_realDestroy(a, b, c, d);
}

}  // namespace

void SoundGuardInit() {
    const bool a = InstallHookAlways(kHandlerRva, kHandlerBytes, sizeof(kHandlerBytes), reinterpret_cast<void*>(&HandlerDetour),
        reinterpret_cast<void**>(&g_realHandler), "sound message handler guard (ORIGIN data pointer)");
    const bool b = InstallHookAlways(kDestroyRva, kDestroyBytes, sizeof(kDestroyBytes), reinterpret_cast<void*>(&DestroyDetour),
        reinterpret_cast<void**>(&g_realDestroy), "sound registry destroy ring");
    LogLine("sound guard: handler hook %s, destroy ring %s", a ? "on" : "NOT installed", b ? "on" : "NOT installed");
}

void SoundGuardDump(const char* why) {
    if (!g_realHandler) return;
    if (!Log()) return;
    const LONG mn = g_msgNext, dn = g_destroyNext;
    LogLine("sound guard dump (%s): %ld messages seen (%ld with an ORIGIN pointer, %ld dropped), %ld registry destroys; last of each, newest last", why,
        mn, g_checked, g_dropped, dn);
    const DWORD now = GetTickCount();
    const LONG mshow = mn < 12 ? mn : 12;
    for (LONG i = 0; i < mshow; ++i) {
        const Msg& m = g_msgs[(mn - mshow + i) & (kRing - 1)];
        LogLine("  msg id %u data %p size %u +0x20 %p class 0x%02X queued from exe+0x%llX %lu ms ago%s", m.id, reinterpret_cast<void*>(m.data), m.size,
            reinterpret_cast<void*>(m.origin20), m.cls, static_cast<unsigned long long>(m.caller), static_cast<unsigned long>(now - m.tick), m.dropped ? " DROPPED" : "");
    }
    const LONG dshow = dn < 12 ? dn : 12;
    for (LONG i = 0; i < dshow; ++i) {
        const Destroy& e = g_destroys[(dn - dshow + i) & (kRing - 1)];
        LogLine("  destroy object %p range %p caller exe+0x%llX %lu ms ago", reinterpret_cast<void*>(e.object), reinterpret_cast<void*>(e.range),
            static_cast<unsigned long long>(e.caller), static_cast<unsigned long>(now - e.tick));
    }
}

void SoundGuardCrashNote(std::uintptr_t rsp, std::uintptr_t faultAddress) {
    if (!g_realHandler || !rsp) return;
    const auto base = GameBase();
    bool handler = false, strncmpFrame = false;
    __try {
        const auto* w = reinterpret_cast<const std::uintptr_t*>(rsp);
        for (int i = 0; i < 256; ++i) {
            if (w[i] == base + 0x1DF835) handler = true;
            if (w[i] == base + 0x13B32F) strncmpFrame = true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("sound guard: the stack could not be read for the sound-fiber check");
        return;
    }
    if (!(handler && strncmpFrame)) return;
    MEMORY_BASIC_INFORMATION mbi{};
    VirtualQuery(reinterpret_cast<const void*>(faultAddress), &mbi, sizeof(mbi));
    LogLine("sound guard: this crash is the SOUND FIBER (exe+0x1DF835 and exe+0x13B32F on the stack): the fault address %p is state 0x%lX protect 0x%lX; "
        "the guard missed it", reinterpret_cast<void*>(faultAddress), static_cast<unsigned long>(mbi.State), static_cast<unsigned long>(mbi.Protect));
    g_logged = 0;
    SoundGuardDump("the crash");
}

}  // namespace kh2coop
