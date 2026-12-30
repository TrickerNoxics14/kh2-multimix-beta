// Every actor starts with a draw number. Each frame the game numbers what it will draw (exe+0x189470: an actor and what
// hangs on it) and looks the camera's test up by that number (exe+0x188096). Its constructor (exe+0x3B3200) sets everything
// about the draw record but the number: no matter for an actor that starts visible, as the game's all do, since it is numbered
// before it is drawn. One of ours that is hidden from birth is not; hung on somebody and shown, it is drawn once with what the
// memory held before (0xCAFE of the game's fill: 850 KB past the table; the host's game died of it at a friend's skateboard).
// 0 is the first number, always in the table.

#include "draw_number.hpp"

#include <windows.h>

#include <cstdint>

#include "common.hpp"
#include "offsets.hpp"
#include "summon_sync.hpp"

namespace kh2coop {
namespace {

constexpr unsigned kNumbers = 0x400;  // the table's entries
constexpr std::uint8_t kSigNewActor[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x18, 0x48, 0x89, 0x74, 0x24, 0x20};
using NewActorFn = std::uintptr_t(__fastcall*)(std::uintptr_t, std::uint32_t, void*, std::uint32_t, const float*, float);
NewActorFn g_newActor = nullptr;
unsigned g_logs = 0;
bool g_trace = false;  // KH2COOP_FX_CALLERS=1 (testing): what a Limit of ours makes, and from where

void TraceOfLimit(std::uint32_t object, std::uint32_t kind, const float* pos, float angle, std::uintptr_t made) {
    const std::uintptr_t exe = GameBase();
    const std::uintptr_t limit = *reinterpret_cast<const volatile std::uintptr_t*>(exe + static_cast<std::uintptr_t>(offsets::kRunningLimit));
    static unsigned told = 0;
    if (!limit || told >= 200) return;
    ++told;
    void* from[12] = {};
    const int n = CaptureStackBackTrace(2, 12, from, nullptr);
    char text[200] = {};
    int used = 0;
    for (int k = 0; k < n && used < 180; ++k) {
        const std::uintptr_t at = reinterpret_cast<std::uintptr_t>(from[k]) - exe;
        if (at < 0x3000000) used += wsprintfA(text + used, " %X", static_cast<unsigned>(at));
    }
    LogLine("new actor in a Limit: object %#x, kind %u, at (%.0f, %.0f, %.0f) turn %.2f, actor exe+0x%llX, from%s", object, kind, pos ? pos[0] : 0.0f,
        pos ? pos[1] : 0.0f, pos ? pos[2] : 0.0f, angle, static_cast<unsigned long long>(made - exe), text);
}

std::uintptr_t __fastcall OnNewActor(std::uintptr_t actor, std::uint32_t object, void* row, std::uint32_t kind, const float* pos,
    float angle) {
    const std::uintptr_t made = g_newActor(actor, object, row, kind, pos, angle);
    auto& number = *reinterpret_cast<volatile std::uint16_t*>(actor + kActorDrawNumber);
    if (number >= kNumbers && g_logs++ < 3) LogLine("draw number: object %#x was made with %#x in its number: set to 0", object, number);
    number = 0;
    LimitFigureMade(actor, object, kind);
    if (g_trace) TraceOfLimit(object, kind, pos, angle, made);
    return made;
}

}  // namespace

void DrawNumberInit() {
    if (SettingInt("KH2COOP_DRAW_NUMBER", 1) != 1) return;
    g_trace = SettingInt("KH2COOP_FX_CALLERS", 0) == 1;
    InstallHook(offsets::kNewActor, kSigNewActor, sizeof(kSigNewActor), reinterpret_cast<void*>(&OnNewActor),
        reinterpret_cast<void**>(&g_newActor), "a new actor's draw number");
}

}  // namespace kh2coop
