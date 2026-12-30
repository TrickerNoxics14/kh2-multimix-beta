#pragma once

// Pure rules of the sync checker (sync_probe.cpp); no game memory. Tested by tools/test_sync_probe.cpp (no game).
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>

#include "copy_clock.hpp"

namespace kh2coop::sync_probe {

// obj=: an actor's object row is readable when it lies in the game's object table (exe image; 00objentry is exe data at
// exe+0x2A254D0) or is one of the mod's own character-skin rows (a copy wearing a look: its row is in the DLL's memory).
// Run5: the skin rows read as 0 on every copy wearing a look, 1/3 of all samples.
inline bool ObjectRowReadable(std::uintptr_t row, std::uintptr_t exe, bool skinRow) {
    return (row > exe && row < exe + 0x3000000) || (row != 0 && skinRow);
}

// FNV-1a over the bytes.
inline std::uint32_t Hash(const std::uint8_t* bytes, unsigned count) {
    std::uint32_t h = 0x811C9DC5u;
    for (unsigned i = 0; i < count; ++i) {
        h ^= bytes[i];
        h *= 0x01000193u;
    }
    return h;
}

// The story flag bytes (0x20 a world, flag = 0x400 * world + bit) with the per-player flags cleared (story_sync.cpp's
// kOwnFlags), then hashed: the digest every game of the party should share. A flag outside the bytes is ignored.
inline std::uint32_t StoryHash(const std::uint8_t* flags, unsigned count, const std::uint32_t* ownFlags, unsigned ownCount) {
    constexpr unsigned kMax = 0x400;
    std::uint8_t copy[kMax];
    const unsigned n = count < kMax ? count : kMax;
    for (unsigned i = 0; i < n; ++i) copy[i] = flags[i];
    for (unsigned k = 0; k < ownCount; ++k) {
        const std::uint32_t world = ownFlags[k] / 0x400, bit = ownFlags[k] % 0x400;
        const std::uint32_t at = world * 0x20 + bit / 8;
        if (at < n) copy[at] = static_cast<std::uint8_t>(copy[at] & ~(1u << (bit % 8)));
    }
    return Hash(copy, n);
}

// True when a new sample is due: the wall clock (ms) has moved into the next step of spacingMs (every game on one PC
// samples at the same wall-clock steps). lastStep is the caller's; a spacing under 1 means off.
inline bool Due(std::uint64_t wallMs, int spacingMs, std::uint64_t& lastStep) {
    if (spacingMs < 1) return false;
    const std::uint64_t step = wallMs / static_cast<std::uint64_t>(spacingMs);
    if (step == lastStep) return false;
    lastStep = step;
    return true;
}

// The probe's mt= is the raw actor+0x19C, which is a cross-fade COUNTER (2 -> blend) while SetMotion's blend (+0x1A0) runs
// and a clip frame after it: the raw value drops by about the blend length at the end of the cross-fade, so two samples
// 200 ms apart that straddle it cannot be interpolated. tl= = the continuous clip timeline the wire carries
// (copy_clock::ClipTimeline), printed ONLY when it differs from the raw clock (during a cross-fade): no field = tl equals
// mt.
inline bool TimelineDiffers(float clock, float blend, float parked, float& tl) {
    tl = copy_clock::ClipTimeline(clock, blend, parked);
    return std::isfinite(clock) && tl != clock;
}

// A motion clock as text, ONE decimal (%.0f would be +-0.5 frame on every sample). A non-finite value prints "nan"
// (the checker skips it). Returns the length written (0 on a bad buffer).
inline int ClockText(char* out, std::size_t cap, float clock) {
    if (!out || cap < 2) return 0;
    const int n = std::isfinite(clock) ? std::snprintf(out, cap, "%.1f", static_cast<double>(clock)) : std::snprintf(out, cap, "nan");
    if (n < 0 || static_cast<std::size_t>(n) >= cap) {
        out[0] = '\0';
        return 0;
    }
    return n;
}

}  // namespace kh2coop::sync_probe
