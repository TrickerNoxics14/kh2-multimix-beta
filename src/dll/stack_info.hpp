#pragma once
// How much stack the running thread or fiber has left (a room load can overflow it in kh2coop.dll's __chkstk). LogLine
// notes a new low under 128 KB with the game's call chain. Header only.

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <intrin.h>

namespace kh2coop {

// Bytes between the caller's stack pointer and the end of this stack's reserved range (the running fiber's own stack on
// a fiber: SwitchToFiber swaps the thread block's stack fields); *total = the whole reserved range. Never inlined: its
// return address sits just below the caller's frame (inlined, it gave the top of the caller's frame, and a caller with
// a big frame looked that much better off than it was).
__declspec(noinline) inline std::size_t StackHeadroom(std::size_t* total = nullptr) {
    const auto* teb = reinterpret_cast<const unsigned char*>(NtCurrentTeb());
    const auto base = reinterpret_cast<std::uintptr_t>(reinterpret_cast<const NT_TIB*>(teb)->StackBase);
    const auto low = *reinterpret_cast<const std::uintptr_t*>(teb + 0x1478);  // TEB DeallocationStack (x64)
    const auto sp = reinterpret_cast<std::uintptr_t>(_AddressOfReturnAddress());
    if (total) *total = base > low ? base - low : 0;
    return sp > low && sp < base ? sp - low : 0;
}

}  // namespace kh2coop
