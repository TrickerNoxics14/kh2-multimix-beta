#pragma once
#include <cstdint>
namespace kh2coop {
// The game's file heap (30 MB, exe+0xBF33C0-0x29F33C0): files are laid out upward from its start (exe+0x39D590), and
// the game takes short-lived blocks off its top (exe+0x39D300, given back by exe+0x39D400). A top block wipes every
// file of groups below 10000 that reaches into it (state 0, no data, its bytes zeroed) and the game never reads them
// back by itself until its next layout. With the mod's extra files (other players' looks) the heap gets full enough
// for a top block to wipe files that are still in use, such as the player's own Drive Form motions (a 0x1C0000 block
// zeroes the end of P_EX100_MAGF.mset in Wisdom Form).
// The guard keeps a copy of every loaded file such a block wipes and puts it back, byte for byte, at the same place
// the moment the block is given back (or on a later frame), unless the game has moved, re-read or dropped that file,
// or something else now lies there. Hooks always in (also with co-op off): it costs nothing until a block wipes a file.
void HeapGuardInit();
void HeapGuardFrame();
// The room left in the file heap for more files: the usable top (the top pointer, or the lowest placed from-the-end
// file when lower, less the from-the-end files not placed yet) minus the end of the highest placed file of groups
// 0-9999. Negative = over. false when the heap didn't read as expected (then nothing should be held back for it).
bool FileHeapRoom(long long& freeBytes, int& topBlocks);
// The room a top block may still need on top of the files (2048 KB: the dump's block
// was 1792 KB).
std::uint64_t FileHeapReserve();
// Debug command 38: a top block reaching `kb` KB into the loaded files, held `frames` frames (to test heap_guard.cpp).
void HeapGuardDebugBlock(int kb, int frames);
}  // namespace kh2coop
