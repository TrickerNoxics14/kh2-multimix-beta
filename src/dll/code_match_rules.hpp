#pragma once
// "Does this code start match the game's original bytes?" when the mod itself patched part of it.
// Our hook engine writes a 5-byte jump (E9 rel32) over the first bytes of every hooked function. A byte-signature check
// that runs after the hook is enabled would read our jump instead of the game's code and call a good build "different".
// The hook engine keeps the true original 5 bytes of every hook (enabled or not): lay those over the live bytes first.
// Pure rules, no game access.
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace kh2coop::code_match {

constexpr std::size_t kPatchLen = 5;

struct Patch {
    std::uintptr_t target;           // address of the hooked function (first byte of the 5-byte patch)
    std::uint8_t orig[kPatchLen];    // the game's bytes that the patch covers
};

// Puts the saved original bytes of every patch that overlaps [addr, addr + len) over `bytes` (the live bytes of that
// window). Returns how many bytes were replaced.
inline std::size_t OverlayOriginal(std::uintptr_t addr, std::uint8_t* bytes, std::size_t len, const Patch* patches,
                                   std::size_t count) {
    std::size_t replaced = 0;
    for (std::size_t i = 0; i < count; ++i) {
        const Patch& p = patches[i];
        for (std::size_t k = 0; k < kPatchLen; ++k) {
            const std::uintptr_t at = p.target + k;
            if (at < addr || at >= addr + len) continue;
            bytes[at - addr] = p.orig[k];
            ++replaced;
        }
    }
    return replaced;
}

// The check itself: live bytes with the patches taken out, compared with the expected signature.
// `len` is at most 64 (the caller's window); a longer window is never a match.
inline bool CodeMatches(std::uintptr_t addr, const std::uint8_t* live, const std::uint8_t* signature, std::size_t len,
                        const Patch* patches, std::size_t count) {
    if (len == 0) return true;
    std::uint8_t window[64];
    if (len > sizeof(window)) return false;
    std::memcpy(window, live, len);
    OverlayOriginal(addr, window, len, patches, count);
    return std::memcmp(window, signature, len) == 0;
}

}  // namespace kh2coop::code_match
