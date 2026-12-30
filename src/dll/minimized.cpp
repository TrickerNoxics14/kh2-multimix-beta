// The game stands still while its window is minimized: the window (a .NET form) calls the exported exe+0x127EB0, which sets
// a flag, and the frame pacer thread (exe+0x1287D0) sleeps for as long as it is set. In a party that would stop the host's
// world for everybody, so the flag is set to 0 there while a party is on. The game's own window procedure (exe+0x10EB40)
// has the same instruction.
#include "minimized.hpp"

#include <windows.h>

#include <cstdint>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"

namespace kh2coop {
namespace {

constexpr std::uintptr_t kSetFlag[] = {0x127EB9, 0x10EBBB};  // mov byte ptr [rax + 0x308], 1
constexpr std::uint8_t kSetFlagCode[6] = {0xC6, 0x80, 0x08, 0x03, 0x00, 0x00};  // its value is the byte after these
bool g_goesOn = false;
bool g_unknownCode = false;

bool CodeIsKnown(std::uintptr_t rva) {
    const auto* const code = reinterpret_cast<const std::uint8_t*>(GameBase() + rva);
    return std::memcmp(code, kSetFlagCode, sizeof(kSetFlagCode)) == 0 && code[sizeof(kSetFlagCode)] <= 1;
}

bool SetFlagValue(std::uintptr_t rva, std::uint8_t value) {
    auto* const at = reinterpret_cast<std::uint8_t*>(GameBase() + rva) + sizeof(kSetFlagCode);
    DWORD old = 0;
    if (!VirtualProtect(at, 1, PAGE_EXECUTE_READWRITE, &old)) return false;
    *at = value;
    DWORD ignored = 0;
    VirtualProtect(at, 1, old, &ignored);
    FlushInstructionCache(GetCurrentProcess(), at, 1);
    return true;
}

}  // namespace

void MinimizedFrame() {
    static const bool wanted = SettingInt("KH2COOP_RUN_MINIMIZED", 1) != 0;
    const bool goesOn = wanted && NetLinkPartyOnline();
    if (goesOn == g_goesOn || g_unknownCode) return;
    const std::uint8_t value = goesOn ? 0 : 1;
    if (!CodeIsKnown(kSetFlag[0]) || !CodeIsKnown(kSetFlag[1]) || !SetFlagValue(kSetFlag[0], value) || !SetFlagValue(kSetFlag[1], value)) {
        g_unknownCode = true;  // checked before the first change, so another game version keeps its code as it is
        LogLine("minimized: WARNING the game's code is not the known one: the game may stop while it is minimized");
        return;
    }
    g_goesOn = goesOn;
    LogLine("minimized: the game %s while its window is minimized", goesOn ? "goes on" : "stops");
}

}  // namespace kh2coop
