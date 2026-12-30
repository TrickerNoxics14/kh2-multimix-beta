// The corner map and the enemy's HP bar (Scan) stand in the same place. The game leaves the map out only in a forced
// fight, so in a fight against roaming enemies the bar would lie on top of the map. The map goes whenever the bar is up and
// comes back a second after it. Each player's own screen: nothing goes over the link.

#include "corner_map.hpp"

#include <windows.h>

#include <cstdint>

#include "common.hpp"
#include "corner_map_rules.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

constexpr std::uintptr_t kFnMapDraw = 0x179FE0;  // dk::Radar, its draw method
constexpr std::uint8_t kSigMapDraw[] = {0x40, 0x55, 0x48, 0x81, 0xEC, 0x90, 0x00, 0x00, 0x00};
constexpr std::uintptr_t kBarOfTarget = 0x28;    // target record -> dk::GAUGE_ENEMY*, 0 while no bar is up

using DrawFn = void(__fastcall*)(void* map);
DrawFn g_drawMap = nullptr;
corner_map::Room g_room;

bool EnemyBarUp() {
    const auto record = *reinterpret_cast<const std::uintptr_t*>(GameBase() + offsets::kBarTarget);
    return record != 0 && *reinterpret_cast<const std::uintptr_t*>(record + kBarOfTarget) != 0;
}

void __fastcall OnMapDraw(void* map) {
    static bool gone = false;
    static int told = 0;
    const bool taken = g_room.Taken(EnemyBarUp(), GetTickCount64());
    if (taken != gone && told < 20) {
        ++told;
        LogLine("corner map: %s", taken ? "makes room for the enemy's HP bar" : "back");
    }
    gone = taken;
    if (!taken) g_drawMap(map);
}

}  // namespace

void CornerMapInit() {
    InstallHook(kFnMapDraw, kSigMapDraw, sizeof(kSigMapDraw), reinterpret_cast<void*>(&OnMapDraw),
        reinterpret_cast<void**>(&g_drawMap), "corner map (makes room for the enemy's HP bar)");
}

}  // namespace kh2coop
