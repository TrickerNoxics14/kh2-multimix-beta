#pragma once

// A bigger file heap for the game (heap_grow.hpp has the pure parts and the game's facts; heap_grow.cpp moves it). The
// game gets a 64 MB heap (its own has 30) in a block of our own, placed above the exe within 2 GB of it, before the game
// has used its heap at all. Every check of the mod that needs the heap's bounds reads them here (the moved start/end, else
// the exe's).
#include <cstdint>

#include "common.hpp"
#include "heap_grow.hpp"

namespace kh2coop {

void FileHeapGrowInit();         // from OnInit, after the settings are read and before the game's engine starts
void FileHeapFrame();            // every frame: logs the game's handle table use when it changes (64 slots of 32 MB)
std::uintptr_t FileHeapStart();  // absolute: the file heap's live start
std::uintptr_t FileHeapEnd();    // absolute: its end (the top's first value)
bool FileHeapMoved();

// The one check for "a pointer to a game file": the exe's image or the file heap's live bounds (heap_grow::InGameMemory).
// Use it for BAR / motion / model / effect / script data; NOT for vtables or code addresses (always in the image).
inline bool InGameFileMemory(std::uintptr_t p) {
    return heap_grow::InGameMemory(p, GameBase(), heap_grow::kExeImageBytes, FileHeapStart(), FileHeapEnd());
}

}  // namespace kh2coop
