// Title Screen Skip: the "Title Screen Skip.lua" LuaBackend mod (KSX) as a built-in code patch.
//
// The Lua script recognises the build by the string "epicuser" at a fixed address (Steam global: exe+0x585E59), then
// writes 12 bytes at exe+0x2B3732, inside the title menu function exe+0x2B35A0. Against the original bytes only two
// of them differ:
//   exe+0x2B3732  77 -> 76   (ja  -> jbe)  after "cmp eax, 1"
//   exe+0x2B373D  74 -> 72   (je  -> jb)   after "test rax, 0x404"
// This build has exactly that original code, so we apply the same two bytes, once, at start. Anything else at those
// addresses (another build, another patch) leaves the game alone: the hook helpers in common.hpp refuse in the same
// way. The patch is 0x192 bytes into the function and does not overlap the 14-byte entry hook title_menu.cpp puts on
// exe+0x2B35A0 (the LOAD (CO-OP) row).

#include "title_skip.hpp"

#include <windows.h>

#include <cstdint>
#include <cstring>

#include "common.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

constexpr std::uintptr_t kSteamCheck = 0x585E59;   // "epicuser" (the Lua's stmcheck): this is the Steam global build
constexpr char kSteamCheckText[8] = {'e', 'p', 'i', 'c', 'u', 's', 'e', 'r'};
constexpr std::uintptr_t kSkipPatch = 0x2B3732;         // the Lua's stmtitlescreenskip
constexpr std::uint8_t kOriginal[12] = {0x77, 0x6A, 0x8B, 0x47, 0x08, 0x48, 0xA9, 0x04, 0x04, 0x00, 0x00, 0x74};
constexpr std::uint8_t kPatched[12] = {0x76, 0x6A, 0x8B, 0x47, 0x08, 0x48, 0xA9, 0x04, 0x04, 0x00, 0x00, 0x72};

}  // namespace

void TitleSkipInit() {
    if (SettingInt("KH2COOP_TITLE_SKIP", 1) != 1) return;
    const std::uintptr_t base = GameBase();
    auto* check = reinterpret_cast<const char*>(base + kSteamCheck);
    auto* code = reinterpret_cast<std::uint8_t*>(base + kSkipPatch);
    if (IsBadReadPtr(check, sizeof(kSteamCheckText)) || IsBadReadPtr(code, sizeof(kOriginal))) {
        LogLine("title skip: the addresses are not readable: left alone");
        return;
    }
    if (std::memcmp(check, kSteamCheckText, sizeof(kSteamCheckText)) != 0) {
        LogLine("title skip: not the Steam global build (no \"epicuser\" at exe+0x%llX): left alone",
            static_cast<unsigned long long>(kSteamCheck));
        return;
    }
    if (std::memcmp(code, kPatched, sizeof(kPatched)) == 0) {
        LogLine("title skip: already patched");
        return;
    }
    if (std::memcmp(code, kOriginal, sizeof(kOriginal)) != 0) {
        LogLine("title skip: unexpected bytes at exe+0x%llX (%02X %02X ... %02X): left alone",
            static_cast<unsigned long long>(kSkipPatch), code[0], code[1], code[11]);
        return;
    }
    DWORD old = 0;
    if (!VirtualProtect(code, sizeof(kPatched), PAGE_EXECUTE_READWRITE, &old)) {
        LogLine("title skip: VirtualProtect failed (%lu): left alone", GetLastError());
        return;
    }
    std::memcpy(code, kPatched, sizeof(kPatched));
    DWORD ignored = 0;
    VirtualProtect(code, sizeof(kPatched), old, &ignored);
    FlushInstructionCache(GetCurrentProcess(), code, sizeof(kPatched));
    LogLine("title skip: installed (exe+0x%llX, 12 bytes as the Title Screen Skip mod writes them)",
        static_cast<unsigned long long>(kSkipPatch));
}

}  // namespace kh2coop
