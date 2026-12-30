#pragma once

#include <cstddef>
#include <cstdint>

namespace kh2coop {

// Envelope routing for the online party of three to six players (the host is the hub; a PC may run a second game that
// joins through its first). The two-player transport stays byte-for-byte raw unless this config is enabled by
// KH2COOP_PLAYERS=2 to 6. The most players in a party: per-player arrays are this big.
constexpr std::uint8_t kPartyPlayerCount = 6;
constexpr std::uint8_t kPartyMinPlayers = 2;
constexpr std::uint8_t kPartyBroadcast = 0xFF;
constexpr std::size_t kPartyEnvelopeSize = 14;
constexpr std::size_t kPartyMaxDatagram = 1400;

struct PartyLinkConfig {
    // The online party: the games are on different PCs and the host is the hub. Each friend talks to the host only and
    // the host passes envelopes between the friends; the avatar link binds each sender id to an address or a Steam
    // account when that friend joins.
    bool enabled = false;
    std::uint8_t playerId = 0;  // online: the host 0; a friend's comes from the host when it joins
    std::uint8_t wantId = 0;    // online, a friend: the player id it asks the host for (KH2COOP_PLAYER_ID; 0 = any)
    std::uint8_t count = 0;     // the places its tables have (3 to 6, session_cap::PartyRoom)
    std::uint8_t limit = 0;     // how many may be in it (2 to 6): the host's choice, a friend's comes with the welcome
    std::uint32_t session = 0;  // use the shared avatar-link build id
};

struct PartyLinkPacket {
    std::uint8_t senderId = 0;
    std::uint8_t recipientId = 0;
    const std::uint8_t* payload = nullptr;  // points into the received datagram
    std::size_t payloadSize = 0;
};

enum class PartyLinkConfigResult {
    Disabled,  // KH2COOP_PLAYERS is unset or not 2 to 6
    Enabled,
    Invalid,  // the party was asked for but KH2COOP_PLAYER_ID is not a player number of it
};

// Reads KH2COOP_PLAYERS and the optional KH2COOP_PLAYER_ID (a friend's wish, 1 to count - 1; the avatar link sets the
// player id). `session` must be the same build/session value used by all peers (normally NetLinkBuild).
PartyLinkConfigResult PartyLinkLoadConfig(PartyLinkConfig& out, std::uint32_t session);

// The most players one session may have. 6 in the normal build; 2 in the beta build
// (KH2COOP_BETA, a build-time switch: there is no setting for it).
unsigned SessionPlayerCap();
bool BetaBuild();  // this DLL was built with KH2COOP_BETA
// The edition this game plays and claims on the wire (crossplay phase 3). New conditions ask THIS, never BetaBuild(): a flavor override
// (a full DLL rehearsing the beta) extends it later. Today it is BetaBuild().
bool EditionIsBeta();

// Build one recipient-specific datagram. For a broadcast, call once per other
// player with that player's ID, so each receiver can validate its destination.
// Returns false for invalid routing, an oversized payload, or insufficient
// output capacity. Payload bytes are copied without changing the inner protocol.
bool PartyLinkBuildDatagram(const PartyLinkConfig& config, std::uint8_t recipientId, const void* payload,
                            std::size_t payloadSize, void* output, std::size_t outputCapacity,
                            std::size_t& outputSize);

// Decode and validate an envelope before handing its payload to the packet dispatcher. The recipient may be another
// player (the host passes such an envelope on). The caller binds the sender id to where the datagram came from.
bool PartyLinkDecodeOnline(const PartyLinkConfig& config, const void* datagram, std::size_t datagramSize,
                           PartyLinkPacket& out);

}  // namespace kh2coop
