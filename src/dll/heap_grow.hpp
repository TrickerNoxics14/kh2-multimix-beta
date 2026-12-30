// The game's file heap is a 30 MB static array in the exe's BSS (exe+0xBF33C0 .. exe+0x29F33C0), sized for one player:
// in a three-player game a room takes 7 MB of it for its whole stay and a friend's Drive look (2.2-3.7 MB) is refused
// for room almost every time. The heap's end exists only as the static first value of the top qword exe+0x749740
// (relocated; code only subtracts and adds: 0x39D300 / 0x39D400), its start only as two RIP-relative LEAs
// (exe+0x39D719 in the layout 0x39D590, exe+0x39DAC1 in 0x39DAB0). Moving it: a bigger block of our own, its start
// written into the qword at exe+0xBF33C0 (the old heap's first bytes, unused then), its end into exe+0x749740, and the
// two LEAs turned into MOVs from that qword (8D -> 8B, same length and displacement). Only before the game has used
// the heap at all. These are the pure parts; heap_grow.cpp does the move.
#pragma once

#include <cstdint>
#include <cstring>

namespace kh2coop {
namespace heap_grow {

constexpr std::uintptr_t kHeapStartRva = 0xBF33C0;   // the exe heap's first byte (and, moved, where the start is read)
constexpr std::uintptr_t kHeapEndRva = 0x29F33C0;    // the exe heap's end: the top's static first value
constexpr std::uintptr_t kHeapTopRva = 0x749740;     // u64 heap top
constexpr std::uintptr_t kDepthRva = 0x749750;       // i32: 5 minus the top blocks out
constexpr std::uintptr_t kListHeadRva = 0x29F33C8;   // the file list's first entry
constexpr std::uintptr_t kLayoutLimitRva = 0x29F33F0;  // written at the end of each layout (0 before the first)
constexpr std::uintptr_t kLeaLayoutRva = 0x39D719;   // LEA R14,[rip+d32] in the layout 0x39D590
constexpr std::uintptr_t kLeaFreeRva = 0x39DAC1;     // LEA RDI,[rip+d32] in 0x39DAB0 (free bytes under the top)
constexpr std::uintptr_t kFileCodeFirst = 0x39CC40;  // the file system's code: no game thread may be paused in it
constexpr std::uintptr_t kFileCodeEnd = 0x39E970;
constexpr std::uintptr_t kHandleTableRva = 0x2B0D720;  // 64 slots, one per 32 MB region a handle points into
constexpr unsigned kHandleSlots = 64;
constexpr std::uint64_t kStartPhase = 0x3C0;         // the exe heap's start is 0x3C0 into its page: kept

inline constexpr std::uint8_t kLeaLayout[7] = {0x4C, 0x8D, 0x35, 0xA0, 0x5C, 0x85, 0x00};
inline constexpr std::uint8_t kLeaFree[7] = {0x48, 0x8D, 0x3D, 0xF8, 0x58, 0x85, 0x00};
constexpr unsigned kOpcodeAt = 1;       // the byte that becomes MOV
constexpr std::uint8_t kMovOpcode = 0x8B;  // the LEA (0x8D) it replaces

struct HeapBlock {
    std::uintptr_t start = 0, end = 0;
};
inline std::uint64_t AllocBytesFor(std::uint64_t heapBytes) { return heapBytes + 0x1000; }
inline HeapBlock PlanHeapBlock(std::uintptr_t allocBase, std::uint64_t heapBytes) {
    HeapBlock b;
    b.start = allocBase + kStartPhase;
    b.end = b.start + heapBytes;
    return b;
}
inline std::uint64_t AlignUp(std::uint64_t value, std::uint64_t to) { return (value + to - 1) / to * to; }

struct HeapStateNow {
    int depth = 0;
    std::uintptr_t top = 0, staticEnd = 0, layoutLimit = 0, listHead = 0;
};
// Null when the game has not used its heap yet; else why the heap stays where it is.
inline const char* HeapMoveRefusal(const HeapStateNow& s) {
    if (s.depth != 5) return "a top block is out already";
    if (s.top != s.staticEnd) return "the heap top moved already";
    if (s.layoutLimit != 0) return "a file layout ran already";
    if (s.listHead != 0) return "files are listed already";
    return nullptr;
}

inline bool InFileCode(std::uintptr_t rip, std::uintptr_t base) {
    return rip >= base + kFileCodeFirst && rip < base + kFileCodeEnd;
}


// The moved heap's end is kept in the qword after the start's (exe+0xBF33C8, also in the old heap, unused once moved),
// so the DLL's checks and the outside tools (tools/heap_watch.py, heap_map.py) read the same live bounds.
constexpr std::uintptr_t kHeapEndQwordRva = kHeapStartRva + 8;
constexpr std::uintptr_t kLayoutOpcodeRva = kLeaLayoutRva + kOpcodeAt;  // 0x8D = the exe's heap, 0x8B = moved

// Candidate k for the new block: above the image end, 64 KB aligned, 16 MB apart; 0 when that block would end more than
// 2 GB past the exe's base (a heap address then still fits a signed 32-bit offset from the exe).
constexpr std::uint64_t kCandidateStep = 16ull << 20;
inline bool WithinTwoGb(std::uintptr_t base, std::uintptr_t end) { return end > base && end - base <= 0x80000000ull; }
inline std::uintptr_t NearExeCandidate(std::uintptr_t base, std::uintptr_t imageEnd, unsigned k, std::uint64_t heapBytes) {
    const std::uintptr_t first = static_cast<std::uintptr_t>(AlignUp(imageEnd, 0x10000));
    const std::uintptr_t at = first + static_cast<std::uintptr_t>(k) * kCandidateStep;
    return WithinTwoGb(base, at + AllocBytesFor(heapBytes)) ? at : 0;
}

struct HeapBounds {
    std::uintptr_t start = 0, end = 0;
    bool moved = false;
};
// opcode = the byte at exe+0x39D71A; q0 / q1 = the qwords at exe+0xBF33C0 / exe+0xBF33C8.
inline HeapBounds LiveBounds(std::uintptr_t base, std::uint8_t opcode, std::uint64_t q0, std::uint64_t q1) {
    HeapBounds b;
    if (opcode == kMovOpcode && q0 && q1 > q0) {
        b.start = static_cast<std::uintptr_t>(q0);
        b.end = static_cast<std::uintptr_t>(q1);
        b.moved = true;
        return b;
    }
    b.start = base + kHeapStartRva;
    b.end = base + kHeapEndRva;
    return b;
}

// Where a game FILE (a BAR, .mset, .mdlx, effect or script data) can be: inside the exe's image, or inside the file
// heap's live bounds. Moved, the heap lies past the image (run5: exe+0x2C303C0), so "inside exe .. exe+0x3000000" alone
// reads every file in it as "not game memory" (the Limit bug of batch 3). Only for values that CAN be a file address;
// vtables, code addresses and exe globals stay a plain image check. (heapLo, heapHi) = FileHeapStart() / FileHeapEnd().
constexpr std::uintptr_t kExeImageBytes = 0x3000000;
inline bool InGameMemory(std::uintptr_t p, std::uintptr_t exe, std::uintptr_t imageBytes, std::uintptr_t heapLo,
                         std::uintptr_t heapHi) {
    if (p == 0) return false;
    if (p > exe && p < exe + imageBytes) return true;
    return heapHi > heapLo && p >= heapLo && p < heapHi;
}

// A game-file pointer sent as a 32-bit offset from the exe (hit_fx_mirror's PAX): game memory (InGameMemory) whose
// distance above the exe fits in 32 bits. False = do not send.
inline bool WireOffset32(std::uintptr_t p, std::uintptr_t exe, std::uintptr_t imageBytes, std::uintptr_t heapLo,
                         std::uintptr_t heapHi, std::uint32_t& off) {
    if (!InGameMemory(p, exe, imageBytes, heapLo, heapHi) || p < exe) return false;
    if (static_cast<unsigned long long>(p - exe) > 0xFFFFFFFFull) return false;
    off = static_cast<std::uint32_t>(p - exe);
    return true;
}

}  // namespace heap_grow
}  // namespace kh2coop
