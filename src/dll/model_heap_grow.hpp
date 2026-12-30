#pragma once
// The one hook on exe+0x19C3A0 (the maker of the game's kn::MemoryAllocators) and the bigger model heap that goes with
// it (rules and facts: model_heap_grow_rules.hpp). Other makers of the same call (the menu's model pool, party_menu.cpp)
// register an adjuster instead of hooking the function a second time.
#include <cstdint>

namespace kh2coop {

// From OnInit, after the settings are read: installs the hook.
void ModelHeapGrowInit();

// May change the buffer and size the allocator is made with. callerRva = the call's return address, exe-relative.
using HeapMakerAdjuster = void (*)(void*& buffer, std::uintptr_t& size, std::uintptr_t callerRva);
// False when the hook could not be installed (the adjuster then never runs).
bool RegisterHeapMakerAdjuster(HeapMakerAdjuster adjuster);

}  // namespace kh2coop
