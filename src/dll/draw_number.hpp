#pragma once
#include <cstdint>

namespace kh2coop {

constexpr std::uintptr_t kActorDrawNumber = 0x7B0 + 0x154;  // u16, in the actor's draw record

void DrawNumberInit();  // from OnInit: a new actor's draw number starts at 0, not at what the memory held

}  // namespace kh2coop
