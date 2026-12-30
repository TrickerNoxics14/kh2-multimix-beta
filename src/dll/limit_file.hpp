// Pure rules (no game access) for showing another player's Limit on our copies.
//
// Two things keep a friend's Limit motions from playing on the copies:
//  1. The sender must send them. The game's file heap is moved into a 64 MB block of our own at exe+0x2C303C0, so
//     "a file in the game's memory" means more than exe .. exe+0x3000000: InGameImage / WireOffsetOf take the live
//     heap too.
//  2. The receiver must have the file: the game loads a Limit's files only for the rows of its own player. So each
//     game says rarely which Limit files its player has ("KH2k": their paths) and every other game preloads them when
//     it is idle and every gate passes. Only paths that NormalizeLimitPath accepts can be asked for.
#pragma once
#include <cstdint>
#include <cstring>

#include "heap_grow.hpp"

namespace kh2coop::limit_file {

constexpr int kMaxFiles = 8;

// ---- where a game file can be (the exe image, or the moved file heap) -----------------------------------------------

// p is inside the exe image (above its first byte) or inside [heapLo, heapHi) (0, 0 = no moved heap).
inline bool InGameImage(std::uintptr_t p, std::uintptr_t exe, std::uintptr_t imageBytes, std::uintptr_t heapLo,
                        std::uintptr_t heapHi) {
    return heap_grow::InGameMemory(p, exe, imageBytes, heapLo, heapHi);  // the one shared rule
}

// The 32-bit "offset from the exe" a wire event carries (a hint for the other game), 0 when outside or not 32-bit.
inline std::uint32_t WireOffsetOf(std::uintptr_t p, std::uintptr_t exe, std::uintptr_t imageBytes, std::uintptr_t heapLo,
                                  std::uintptr_t heapHi) {
    if (!InGameImage(p, exe, imageBytes, heapLo, heapHi) || p < exe) return 0;
    const std::uintptr_t d = p - exe;
    return d <= 0xFFFFFFFFull ? static_cast<std::uint32_t>(d) : 0;
}

// ---- the Limit files that may be preloaded ----------------------------------------------------------------------------

// What one preloaded file is thought to take of the Drive / Limit area (Session's riku.bar is 1280 KB): an estimate.
constexpr std::uint64_t kFileBytesEstimate = 1536ull << 10;

// ---- paths on the wire --------------------------------------------------------------------------------------

constexpr int kPathLen = 28;  // NUL-padded path field of the "KH2k" v2 packet: at most 27 characters

inline char LowerSlash(char c) {
    if (c >= 'A' && c <= 'Z') return static_cast<char>(c + 32);
    return c == '\\' ? '/' : c;
}

// A path that may be listed to the other games and asked for from the game's own loader: "limit/...", ends ".bar",
// only [a-z0-9_./], no "..", at most 27 characters, not Session's riku files (eternal_session.cpp has its own preload).
// Writes the lower-case, forward-slash form into out[kPathLen].
inline bool NormalizeLimitPath(const char* name, char* out) {
    if (!name || !out) return false;
    char t[kPathLen] = {};
    int n = 0;
    for (; name[n]; ++n) {
        if (n >= kPathLen - 1) return false;
        const char c = LowerSlash(name[n]);
        const bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_' || c == '/' || c == '.';
        if (!ok) return false;
        t[n] = c;
    }
    if (n < 11 || std::strncmp(t, "limit/", 6) != 0) return false;
    if (std::strcmp(t + n - 4, ".bar") != 0) return false;
    for (int i = 0; i + 1 < n; ++i) {
        if (t[i] == '.' && t[i + 1] == '.') return false;
    }
    const char* base = t;
    for (int i = 0; i < n; ++i) {
        if (t[i] == '/') base = t + i + 1;
    }
    if (std::strncmp(base, "riku", 4) == 0) return false;
    std::memcpy(out, t, sizeof(t));
    return true;
}

// Keeps the valid, distinct paths of in[0..n) (normalised), in order, at most kMaxFiles; returns how many went to out.
// in[i] need not be NUL-terminated within kPathLen (a packet field).
inline int CleanPathList(const char (*in)[kPathLen], int n, char (*out)[kPathLen]) {
    int kept = 0;
    for (int i = 0; i < n && i < 64 && kept < kMaxFiles; ++i) {
        char field[kPathLen] = {};
        std::memcpy(field, in[i], kPathLen - 1);  // last byte stays NUL
        char norm[kPathLen] = {};
        if (!NormalizeLimitPath(field, norm)) continue;
        bool dup = false;
        for (int k = 0; k < kept; ++k) dup = dup || std::strcmp(out[k], norm) == 0;
        if (!dup) std::memcpy(out[kept++], norm, sizeof(norm));
    }
    return kept;
}

// ---- when our file list goes out ------------------------------------------------------------------------------------

constexpr std::uint64_t kStateMinGapMs = 1000;    // a change or a new room is sent at most once a second
constexpr std::uint64_t kStateKeepaliveMs = 15000;  // otherwise every 15 s (a game that joined or lost the file asks again)
inline bool StateDue(bool changed, bool newRoom, std::uint64_t lastSentMs, std::uint64_t nowMs) {
    if (lastSentMs == 0 || nowMs < lastSentMs) return true;
    const std::uint64_t age = nowMs - lastSentMs;
    if (age >= kStateKeepaliveMs) return true;
    return (changed || newRoom) && age >= kStateMinGapMs;
}

// ---- the gates of a preload (the receiver; mirrors eternal_session.cpp's Session preload) ---------------------------

struct Gates {
    bool enabled = false;          // the preload is on
    bool modLoadGateOpen = false;  // form_look.hpp ModLoadGateOpen (loader quiet, 250 ms since the last mod load)
    bool areaFits = false;         // FormLookDriveAreaFits(estimate)
    bool heapReserveOk = false;    // FileHeapRoom >= estimate + FileHeapReserve
    bool formZero = false;         // no Drive Form worn
    bool noSummon = false;         // no summon out
    bool noOwnLimit = false;       // our own Limit is not running
    bool noMenu = false;           // not behind our menu
    bool roomStable = false;       // the room loaded a moment ago
    bool outstandingOk = false;    // no earlier ask still being read
    // A copy wears or is loading a form look. Our ask goes into group 5000, in FRONT of the
    // look files (5050+) inside area 4, so a new entry moves them (raw pointers into them go stale). Default false = clear.
    bool copyLookWorn = false;
};
enum class Refusal : unsigned { None = 0, Off, ModLoad, AreaFits, Heap, Form, Summon, OwnLimit, Menu, Room, Outstanding, CopyLook };

inline Refusal PreloadRefusal(const Gates& g) {
    if (!g.enabled) return Refusal::Off;
    if (!g.formZero) return Refusal::Form;
    if (g.copyLookWorn) return Refusal::CopyLook;
    if (!g.noSummon) return Refusal::Summon;
    if (!g.noOwnLimit) return Refusal::OwnLimit;
    if (!g.noMenu) return Refusal::Menu;
    if (!g.roomStable) return Refusal::Room;
    if (!g.outstandingOk) return Refusal::Outstanding;
    if (!g.modLoadGateOpen) return Refusal::ModLoad;
    if (!g.heapReserveOk) return Refusal::Heap;
    if (!g.areaFits) return Refusal::AreaFits;
    return Refusal::None;
}

inline const char* RefusalText(Refusal r) {
    switch (r) {
        case Refusal::None: return "none";
        case Refusal::Off: return "switched off";
        case Refusal::ModLoad: return "the loader is busy or a mod file went out a moment ago";
        case Refusal::AreaFits: return "the Drive / Limit area has no room for it";
        case Refusal::Heap: return "the file heap has no room for it and the game's top blocks";
        case Refusal::Form: return "a Drive Form is worn";
        case Refusal::CopyLook: return "a copy wears or loads a form look (its files would move)";
        case Refusal::Summon: return "our summon is out";
        case Refusal::OwnLimit: return "our own Limit is running";
        case Refusal::Menu: return "our menu is open";
        case Refusal::Room: return "the room has just loaded";
        case Refusal::Outstanding: return "an earlier ask is still being read";
    }
    return "?";
}

constexpr std::uint64_t kRoomSettleMs = 3000;   // after a room change the game is loading: nothing is asked for
constexpr std::uint64_t kAskGiveUpMs = 5000;    // an ask not listed after this long no longer counts as outstanding
constexpr std::uint64_t kAskAgainMs = 10000;    // one file is asked for at most once in this time
inline bool RoomStable(std::uint64_t roomSinceMs, std::uint64_t nowMs) {
    return roomSinceMs != 0 && nowMs >= roomSinceMs && nowMs - roomSinceMs >= kRoomSettleMs;
}
inline bool AskOutstanding(bool asked, bool listedNow, std::uint64_t askedAtMs, std::uint64_t nowMs) {
    return asked && !listedNow && nowMs >= askedAtMs && nowMs - askedAtMs < kAskGiveUpMs;
}
inline bool AskAgainDue(std::uint64_t lastAskMs, std::uint64_t nowMs) {
    return lastAskMs == 0 || nowMs < lastAskMs || nowMs - lastAskMs >= kAskAgainMs;
}

// ---- Which missing files are asked first, and what to do when the game drops one again -------------------------
// A receiver can want a Limit file in every scan, so this section is about not making the ask path worse than it
// must be.

constexpr int kMaxWanted = 24;             // limit_preload.cpp's slot count: most paths one scan can want
constexpr int kMaxAskedPerScan = 2;        // at most this many foreign files are ranked as "to ask for" at one time

// Donald's / Goofy's files only play with that companion beside Sora; every other Limit file is Sora's own.
inline bool IsPartnerFile(const char* path) {
    if (!path) return false;
    const char* base = path;
    for (const char* c = path; *c; ++c) {
        if (*c == '/') base = c + 1;
    }
    return std::strncmp(base, "donald", 6) == 0 || std::strncmp(base, "goofy", 5) == 0;
}

// The paths to ask for from announced[0..n): valid (NormalizeLimitPath), distinct, not already held[0..nh), Sora-alone files
// first, partner files after them and only when companionPresent; at most cap. Returns how many went to out.
inline int RankWanted(const char (*announced)[kPathLen], int n, const char (*held)[kPathLen], int nh, bool companionPresent,
                      char (*out)[kPathLen], int cap = kMaxAskedPerScan) {
    if (cap > kMaxWanted) cap = kMaxWanted;
    int kept = 0;
    for (int pass = 0; pass < 2; ++pass) {  // pass 0: Sora-alone files, pass 1: partner files
        for (int i = 0; i < n && i < 64 && kept < cap; ++i) {
            char field[kPathLen] = {};
            std::memcpy(field, announced[i], kPathLen - 1);
            char norm[kPathLen] = {};
            if (!NormalizeLimitPath(field, norm)) continue;
            const bool partner = IsPartnerFile(norm);
            if (partner != (pass == 1)) continue;
            if (partner && !companionPresent) continue;
            bool skip = false;
            for (int k = 0; k < nh && !skip; ++k) skip = held && std::strcmp(held[k], norm) == 0;
            for (int k = 0; k < kept && !skip; ++k) skip = std::strcmp(out[k], norm) == 0;
            if (!skip) std::memcpy(out[kept++], norm, sizeof(norm));
        }
    }
    return kept;
}

constexpr std::uint64_t kThrashWindowMs = 30000;  // drops are counted inside this window
constexpr int kThrashMaxDrops = 2;                // a file dropped this often inside it is left alone until the friend's list changes
constexpr std::uint64_t kReaskAfterDropMs = 1500; // the game's Limit manager reloads rows in bursts: let it settle first

// Counts a drop (a file we saw loaded is gone again). A drop after the window starts a new window. Returns the count in it.
inline int NoteDrop(int& dropsInWindow, std::uint64_t& windowStartMs, std::uint64_t nowMs) {
    if (dropsInWindow <= 0 || nowMs < windowStartMs || nowMs - windowStartMs > kThrashWindowMs) {
        dropsInWindow = 0;
        windowStartMs = nowMs;
    }
    return ++dropsInWindow;
}

// May a file that was dropped at lastDropMs be asked for again now, ahead of the slow kAskAgainMs rule? Not within
// kReaskAfterDropMs of the drop, and not once it was dropped kThrashMaxDrops times in the window unless the list changed.
inline bool DropReaskDue(int dropsInWindow, std::uint64_t lastDropMs, bool listChanged, std::uint64_t nowMs) {
    if (dropsInWindow <= 0 || lastDropMs == 0) return true;
    if (nowMs < lastDropMs) return false;
    if (nowMs - lastDropMs < kReaskAfterDropMs) return false;
    if (dropsInWindow >= kThrashMaxDrops && !listChanged && nowMs - lastDropMs < kThrashWindowMs) return false;
    return true;
}

// Review fix 1: can this slot NOT be asked right now? A pending, recently asked, or thrash-held file must not count against the
// ranking's cap, or two such files stop the receiver from asking a third. Mirrors the checks the ask loop makes.
inline bool AskBlockedNow(bool pending, bool rank, int dropsInWindow, std::uint64_t lastDropMs, std::uint64_t askedAt, bool listChanged,
                          std::uint64_t nowMs) {
    if (pending) return true;
    if (rank && dropsInWindow > 0 && lastDropMs > askedAt) return !DropReaskDue(dropsInWindow, lastDropMs, listChanged, nowMs);
    return !AskAgainDue(askedAt, nowMs);
}

}  // namespace kh2coop::limit_file
