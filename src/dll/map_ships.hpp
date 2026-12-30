#pragma once
// The other players' ships on the World Map (see map_ships.cpp).

#include <cstdint>

namespace kh2coop {

constexpr unsigned kMapShipObject = 0x3A1;  // WM_CURSOR: the ship you fly on the World Map (worldmap::Player)
constexpr unsigned kMapShipRow = 0x44A1;    // our object row for the others' ships (character_skin.cpp serves it)

// From the spawn hook (solo_copy.cpp): the map spawns our ship; the others' ships are spawned right after it.
using MapShipsSpawnFn = std::uintptr_t(__fastcall*)(std::uint32_t*, std::uintptr_t);
std::uintptr_t MapShipsSpawn(std::uint32_t* record, std::uintptr_t group, MapShipsSpawnFn spawn);
void MapShipsFrame();  // from SceneGuardFrame (every frame): the others' ships keep their places around ours

}  // namespace kh2coop
