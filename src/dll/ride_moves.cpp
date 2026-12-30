// Drain and Laser are commands the glider's own script carries out: the bubble round the ship, the shots and their target
// search. Every player's glider in our game is one of the room's own (ride_twin.cpp), so a friend's command is handed to its
// glider here as the game does for ours. What those shots hit doesn't count here: that player's game claims it (world_sync.cpp).
#include "ride_moves.hpp"

#include <windows.h>

#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "party_link.hpp"
#include "party_players.hpp"
#include "puppet.hpp"
#include "reaction_sync.hpp"
#include "reliable_link.hpp"
#include "ride_twin.hpp"

namespace kh2coop {
namespace {

constexpr std::uint32_t kTag = 0x3432484B;  // "KH24"

#pragma pack(push, 1)
struct Packet {
    std::uint32_t magic, build;
    std::uint16_t command, pad;
};
#pragma pack(pop)
static_assert(sizeof(Packet) == 12, "ride move packet layout");

// The glider's script answers 655 (the shot with Riku) too, but only by moving the two players, who show it already.
constexpr bool Shown(std::uint32_t command) { return command == 617 || command == 618; }

// Frames of ours that can still wait for the other glider: a room that is just starting.
constexpr int kPatience = 30;
struct Waiting {
    std::uint16_t command = 0;
    int frames = 0;
} g_waiting[kPartyPlayerCount];

std::uintptr_t CopyOf(unsigned player) {
    return PartyPlayersEnabled() && static_cast<int>(player) != PartyPlayersCanonicalPeer() ? PartyPlayerForPeer(player) : ProxyCloneActor();
}

}  // namespace

void RideMovesOurs(std::uintptr_t ride, std::uint32_t command) {
    if (!Shown(command) || !RideTwinIsOurs(ride)) return;
    const Packet pkt {kTag, NetLinkBuild(), static_cast<std::uint16_t>(command), 0};
    ReliableBroadcast("ride move", &pkt, sizeof(pkt));
}

void RideMovesOnPacket(const char* buf, int n) {
    Packet pkt;
    if (n != static_cast<int>(sizeof(pkt))) return;
    std::memcpy(&pkt, buf, sizeof(pkt));
    const unsigned sender = NetLinkReceivePlayerId();
    if (pkt.build != NetLinkBuild() || !Shown(pkt.command) || sender >= kPartyPlayerCount || sender == NetLinkPlayerId()) return;
    g_waiting[sender] = {pkt.command, kPatience};
}

void RideMovesFrame() {
    for (unsigned p = 0; p < kPartyPlayerCount; ++p) {
        Waiting& w = g_waiting[p];
        if (!w.command) continue;
        const std::uintptr_t copy = CopyOf(p), ride = copy ? RideTwinOf(copy) : 0;
        if (!ride && --w.frames > 0) continue;
        const bool done = ride && CommandShareRunOn(ride, copy, w.command);
        static unsigned told = 0;
        if (told++ < 40) LogLine("rides: player %u's command %u %s", p + 1, w.command, done ? "runs on its own glider" : "has no glider here");
        w = Waiting {};
    }
}

}  // namespace kh2coop
