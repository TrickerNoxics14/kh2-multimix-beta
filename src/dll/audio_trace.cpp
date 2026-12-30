#include "audio_trace.hpp"

#include <windows.h>

#include <cstdint>
#include <cstring>

#include "common.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

// Verified against the isolated KH2 executable (SHA-256 recorded in
// runtime/game/.kh2coop-isolated.json): ECX is copied to EBX as the BGM ID,
// then passed as the third argument to the path formatter. The function
// returns the address of its global path buffer in RAX.
constexpr std::uintptr_t kBgmPathRva = 0x1DF110;
constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;
constexpr std::uintptr_t kCurrentBgmValueRva = 0xAD93DC;
constexpr std::uint8_t kBgmPathPrologue[] = {
    0x40, 0x53,                         // push rbx
    0x48, 0x83, 0xEC, 0x20,             // sub rsp,20h
    0x80, 0x3D, 0xEB, 0x7E, 0x53, 0x00, 0x0D,  // cmp byte ptr [exe+717008],0Dh
    0x8B, 0xD9                          // mov ebx,ecx (BGM ID)
};

using BgmPathFn = const char*(__fastcall*)(int bgmId);
BgmPathFn g_originalBgmPath = nullptr;
volatile LONG g_traceCount = 0;
thread_local bool g_insideAudioTrace = false;

const char* __fastcall BgmPathTrace(int bgmId) {
    if (!g_originalBgmPath) return nullptr;

    const char* path = g_originalBgmPath(bgmId);
    const DWORD lastError = GetLastError();
    if (g_insideAudioTrace) {
        SetLastError(lastError);
        return path;
    }

    g_insideAudioTrace = true;
    const auto base = GameBase();
    const auto* now = reinterpret_cast<const std::uint8_t*>(base + kNow);
    std::uint16_t mapProgram = 0, battleProgram = 0, eventProgram = 0;
    std::memcpy(&mapProgram, now + 4, sizeof(mapProgram));
    std::memcpy(&battleProgram, now + 6, sizeof(battleProgram));
    std::memcpy(&eventProgram, now + 8, sizeof(eventProgram));

    const auto currentBgmValue = *reinterpret_cast<const volatile std::uint32_t*>(base + kCurrentBgmValueRva);
    char caller[160] = {};
    CallStackText(caller, sizeof(caller), 2);  // skip this detour and CallStackText
    const LONG sequence = InterlockedIncrement(&g_traceCount);
    LogLine("audio trace: BGM request #%ld id %d at 0x%02X/0x%02X programs %u/%u/%u; path %s; "
        "state+0xAD93DC=0x%08lX; caller %s",
        sequence, bgmId, now[0], now[1], mapProgram, battleProgram, eventProgram,
        path ? path : "<null>", currentBgmValue, caller[0] ? caller : "?");
    g_insideAudioTrace = false;
    SetLastError(lastError);
    return path;
}

}  // namespace

void AudioTraceInit() {
    if (SettingInt("KH2COOP_AUDIO_TRACE", 0) != 1) return;
    InstallHookAlways(kBgmPathRva, kBgmPathPrologue, sizeof(kBgmPathPrologue),
                       reinterpret_cast<void*>(&BgmPathTrace),
                       reinterpret_cast<void**>(&g_originalBgmPath), "audio BGM path trace");
}

}  // namespace kh2coop
