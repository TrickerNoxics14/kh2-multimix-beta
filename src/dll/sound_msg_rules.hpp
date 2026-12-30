#pragma once

// Pure rules of the sound-message guard (sound_guard.cpp); no game memory.
// The game's sound fiber (exe+0x1E0140) hands every type-0 message to exe+0x1DF7B0(id, data, size). When data is an
// "ORIGIN" wrapper whose word +0x20 is not 0, the game reads 8 bytes there (strncmp against "SEDBSSCF", exe+0x13B2E0)
// with no check: a freed process-heap pointer in that word ends the game in memcmp.
#include <cstdint>

namespace kh2coop::sound_msg {

enum class MemClass { Committed, Free, Reserved, NoAccess, Guard };

// VirtualQuery's State / Protect words (winnt.h values; kept numeric so the test needs no windows.h).
constexpr std::uint32_t kStateCommit = 0x1000, kStateReserve = 0x2000, kStateFree = 0x10000;
constexpr std::uint32_t kProtectNoAccess = 0x01, kProtectGuard = 0x100;

inline MemClass Classify(std::uint32_t state, std::uint32_t protect) {
    if (state == kStateFree) return MemClass::Free;
    if (state == kStateReserve) return MemClass::Reserved;
    if (state != kStateCommit) return MemClass::NoAccess;
    if (protect & kProtectGuard) return MemClass::Guard;
    if (protect == 0 || (protect & 0xFF) == kProtectNoAccess) return MemClass::NoAccess;
    return MemClass::Committed;
}

// The ORIGIN wrapper's pointer may be handed to the game when both its first byte and its eighth byte (the game compares 8 bytes
// of the magic) lie in committed, readable memory. A null or tiny value never reaches the game's read (the game skips 0 itself).
inline bool OriginDataUsable(std::uint64_t pointer, MemClass first, MemClass last) {
    if (pointer < 0x10000) return false;
    return first == MemClass::Committed && last == MemClass::Committed;
}

// True when the 7 signature bytes of a message are "ORIGIN\0" (exe+0x5B4B24).
inline bool IsOriginSignature(const std::uint8_t* b) {
    static const std::uint8_t sig[7] = {'O', 'R', 'I', 'G', 'I', 'N', 0};
    for (int i = 0; i < 7; ++i) if (b[i] != sig[i]) return false;
    return true;
}

}  // namespace kh2coop::sound_msg
