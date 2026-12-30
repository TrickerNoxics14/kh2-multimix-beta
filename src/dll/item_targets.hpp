#pragma once

#include <cstdint>

namespace kh2coop {
void ItemTargetsInit();  // from OnInit, after NetLinkInit (Mickey sync's hooks): the other players' Soras as item targets
// After each command menu build (exe+0x3F29E0): from mickey_sync.cpp's hook on it when that is in, else from ours.
void ItemTargetsMenuBuilt(std::uintptr_t menu);
}
