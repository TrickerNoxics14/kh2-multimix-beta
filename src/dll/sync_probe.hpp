#pragma once

#include <cstdint>

namespace kh2coop {

// Sync checker (research only, KH2COOP_SYNC_PROBE=1; reads only, writes nothing to the game).
// Every 200 ms of the wall clock each game logs one "syncprobe:" line: what THIS game shows
// (room, menu and scene state, digests of the shared save parts, our player, every other player's copy as drawn here).
// The games' logs can be lined up by the wall clock and each player's own link clock to find differences.
void SyncProbeFrame();  // from NetworkCoopFrames (game thread, co-op on)

// The pure rules (digests, sample timing) are in sync_probe_rules.hpp (tools/test_sync_probe.cpp).

}  // namespace kh2coop
