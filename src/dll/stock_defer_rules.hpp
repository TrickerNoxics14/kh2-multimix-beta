// When the shared item stock waits for a calm moment (stock_sync.cpp Calm()), say WHY and how long, while it waits.
// The host can stay non-calm for many minutes (a reward screen), with friends' changes sitting in its queue, and a line
// printed only when a wait ENDS would show nothing. Calm() has six terms; the log names every one that is false.
// Pure rules, no game access.
#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>

namespace kh2coop::stock_defer {

enum : std::uint32_t {
    kNoSave = 1u << 0,      // the save is not loaded
    kNoRoom = 1u << 1,      // the room is not ready
    kNoPlayer = 1u << 2,    // our player pointer is null
    kMenuOpen = 1u << 3,    // the open-menu byte is not 0xFF
    kFrozen = 1u << 4,      // a frozen group is set (event / reward screen)
    kScene = 1u << 5,       // scene state 3 (cutscene)
};

// A friend's own chest open gives the item here before the host has it. It waits in the friend's queue under this flag, so the
// friend's table keeps it on top of the host's; the host skips the entry (no stock cell is that high) and only acks it, after its
// own chest give in the same calm frame.
constexpr std::uint16_t kShownEntry = 0x2000;
constexpr bool EntryOnCell(std::uint16_t entry, unsigned cell) { return entry == cell || entry == (kShownEntry | cell); }

// The spells' levels sit in the stock like items. A level only rises in play, and no use takes the last of two kinds at once:
// a lower level, or a stock of several kinds that is empty now, is another save's, however few counts an early save has.
constexpr std::uint16_t kSpellCells[] = {20, 21, 22, 23, 79, 80};  // Fire, Blizzard, Thunder, Cure, Magnet, Reflect
constexpr bool IsSpellCell(unsigned cell) {
    for (const std::uint16_t c : kSpellCells)
        if (c == cell) return true;
    return false;
}
inline bool AnotherSave(const std::uint8_t* before, const std::uint8_t* now, unsigned cells) {
    unsigned had = 0;
    bool has = false;
    for (unsigned c = 0; c < cells; ++c) {
        if (IsSpellCell(c) && now[c] < before[c]) return true;
        had += before[c] != 0;
        has |= now[c] != 0;
    }
    return had > 1 && !has;
}
// The save's play time runs 60 a second. Back, or ahead by more than a minute, from one frame to the next: another save's.
constexpr bool AnotherSavesTime(std::uint32_t before, std::uint32_t now) { return now - before > 60 * 60; }

// The terms of Calm() that are false (0 = calm).
inline std::uint32_t WaitMask(bool saveLoaded, bool roomReady, bool playerPresent, std::uint8_t menuByte, std::uint32_t frozenGroups,
                              std::uint32_t sceneState) {
    std::uint32_t m = 0;
    if (!saveLoaded) m |= kNoSave;
    if (!roomReady) m |= kNoRoom;
    if (!playerPresent) m |= kNoPlayer;
    if (menuByte != 0xFF) m |= kMenuOpen;
    if (frozenGroups != 0) m |= kFrozen;
    if (sceneState == 3) m |= kScene;
    return m;
}

inline void Describe(std::uint32_t mask, char* out, std::size_t size) {
    static const struct { std::uint32_t bit; const char* text; } names[] = {
        {kNoSave, "no save"}, {kNoRoom, "room not ready"}, {kNoPlayer, "no player"},
        {kMenuOpen, "menu open"}, {kFrozen, "frozen group"}, {kScene, "cutscene"}};
    std::size_t n = 0;
    if (size == 0) return;
    out[0] = 0;
    for (const auto& e : names) {
        if (!(mask & e.bit)) continue;
        const int w = std::snprintf(out + n, size - n, "%s%s", n ? ", " : "", e.text);
        if (w < 0 || static_cast<std::size_t>(w) >= size - n) return;
        n += static_cast<std::size_t>(w);
    }
    if (n == 0) std::snprintf(out, size, "none");
}

// How many "still waiting" lines a wait of this age should have printed by now: at 10 s, at 60 s, then every 5 min from 6 min.
inline unsigned Stage(std::uint64_t ageMs) {
    if (ageMs < 10000) return 0;
    if (ageMs < 60000) return 1;
    if (ageMs < 360000) return 2;
    return 3u + static_cast<unsigned>((ageMs - 360000) / 300000);
}
inline bool Due(std::uint64_t ageMs, unsigned reported) { return Stage(ageMs) > reported; }

}  // namespace kh2coop::stock_defer
