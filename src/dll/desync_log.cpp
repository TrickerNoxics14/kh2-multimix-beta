// Desync log helper. See desync_log.hpp. Game thread only.
#include "desync_log.hpp"

#include <windows.h>

#include <cstdio>
#include <cstring>

#include "common.hpp"
#include "desync_rules.hpp"
#include "follow.hpp"
#include "game_over.hpp"
#include "live_menu.hpp"
#include "load_barrier.hpp"
#include "pause_sync.hpp"
#include "world_sync.hpp"
#include "offsets.hpp"

namespace kh2coop {

namespace {

constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;  // world, room, door bytes (exe+0x717008)
constexpr std::size_t kLineCap = 320;

desync::Tracker g_tracker;
desync::Limiter g_limiter;
unsigned g_total = 0;
char g_lastLine[kLineCap];
ULONGLONG g_lastMs = 0;

bool ReadRoom(std::uint8_t& world, std::uint8_t& room, std::uint8_t& door) {
    world = room = door = 0;
    const std::uintptr_t exe = GameBase();
    if (!exe) return false;
    __try {
        world = *reinterpret_cast<const std::uint8_t*>(exe + kNow);
        room = *reinterpret_cast<const std::uint8_t*>(exe + kNow + 1);
        door = *reinterpret_cast<const std::uint8_t*>(exe + kNow + 2);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        world = room = door = 0;
        return false;
    }
}

bool GateOpen(bool cutsceneCloses, bool eventCloses) {
    const std::uintptr_t exe = GameBase();
    if (!exe) return false;
    __try {
        if (*reinterpret_cast<const volatile std::uint8_t*>(exe + ::kh2coop::offsets::kInField) == 0) return false;
        // Story cutscenes read kSceneState 3; in-field events and talk windows leave it at 2 and set the event object pointer.
        if (cutsceneCloses && *reinterpret_cast<const volatile std::uint32_t*>(exe + ::kh2coop::offsets::kSceneState) == 3)
            return false;
        if (eventCloses && *reinterpret_cast<const volatile std::uintptr_t*>(exe + ::kh2coop::offsets::kEventObject) != 0)
            return false;
        // The small menu stops our game a moment before the pause reaches the others; in a scene it stops nothing.
        if (*reinterpret_cast<const volatile std::uint8_t*>(exe + ::kh2coop::offsets::kOpenMenu) == 8 && !LiveMenuInScene()) return false;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    // This game stands still, the others may play on: paused on our own, the Game Over screen, or our own weapon choice.
    return !LoadGateHeld() && !PauseShareInOwnWindow() && !GameOverScreenUp() && !RoomFollowAtWeaponChoice();
}

}  // namespace

bool DesyncGateOpen(bool duringScene) { return GateOpen(!duringScene, !duringScene); }

bool DesyncDataGateOpen() { return GateOpen(true, false); }

std::uint32_t DesyncRoomInstance() { return WorldRoomInstance(); }

void DesyncFrame() {
    const ULONGLONG now = GetTickCount64();
    // An event can switch the actor compares off for a long time (or for good, if it hangs): say so.
    static ULONGLONG offSince = 0, nextSaid = 0;
    if (DesyncGateOpen(false) || !DesyncDataGateOpen()) {
        offSince = 0;
    } else if (!offSince) {
        offSince = now;
        nextSaid = now + 5000;
    } else if (now >= nextSaid) {
        nextSaid = now + 30000;
        LogLine("desync: actor compares off for %llu s so far (in-field event or talk window)", (now - offSince) / 1000);
    }
    std::uint32_t dropped = 0;
    if (g_limiter.SummaryDue(now, dropped))
        LogLine("desync: %u lines held back in the last second (global cap 40/s)", static_cast<unsigned>(dropped));
}

bool DesyncDiffers(desync::Domain what, const char* key, bool differs, std::uint32_t roomInstance,
                   std::uint32_t& ageMsOut) {
    return g_tracker.Observe(desync::KeyOf(what, key), what, differs, GetTickCount64(), roomInstance, ageMsOut);
}

void DesyncNote(desync::Domain what, const char* key, const char* ours, const char* theirs, int ownerPlayer,
                std::uint32_t ageMs) {
    const ULONGLONG now = GetTickCount64();
    ++g_total;

    char k[96], o[64], t[64];
    desync::SanitizeToken(k, sizeof k, key);
    desync::SanitizeToken(o, sizeof o, ours);
    desync::SanitizeToken(t, sizeof t, theirs);

    std::uint32_t held = 0;
    if (g_limiter.Allow(desync::KeyOf(what, k), now, held)) {
        std::uint8_t world, room, door;
        ReadRoom(world, room, door);
        desync::Line ln{CoopFrameCount(), world, room, door, what, k, o, t, ownerPlayer, ageMs, held};
        desync::Format(g_lastLine, sizeof g_lastLine, ln);
        g_lastMs = now;
        LogLine("%s", g_lastLine);
    }
    std::uint32_t dropped = 0;
    if (g_limiter.SummaryDue(now, dropped))
        LogLine("desync: %u lines held back in the last second (global cap 40/s)", static_cast<unsigned>(dropped));
}

unsigned DesyncTotal() { return g_total; }

bool DesyncLastLine(char* out, std::size_t cap) {
    if (!out || cap == 0) return false;
    std::strncpy(out, g_lastLine, cap - 1);
    out[cap - 1] = 0;
    return g_lastLine[0] != 0;
}

std::uint32_t DesyncLastAgeMs() {
    if (g_lastLine[0] == 0) return 0xFFFFFFFFu;
    return static_cast<std::uint32_t>(GetTickCount64() - g_lastMs);
}

}  // namespace kh2coop
