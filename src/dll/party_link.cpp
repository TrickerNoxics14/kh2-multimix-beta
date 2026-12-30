#include "party_link.hpp"

#include <cstring>

#include "common.hpp"
#include "session_cap_rules.hpp"

namespace kh2coop {
namespace {

static_assert(session_cap::kMaxPlayers == kPartyPlayerCount, "session_cap_rules.hpp must agree with the party's arrays");
#ifdef KH2COOP_BETA
constexpr bool kBetaBuild = true;
#else
constexpr bool kBetaBuild = false;
#endif

constexpr std::uint8_t kMagic[4] = {'K', '2', 'P', 'L'};
constexpr std::uint8_t kVersion = 1;

bool ParseUnsigned(const char* text, unsigned long maxValue, unsigned long& out) {
    if (!text || !*text) return false;
    unsigned long value = 0;
    for (const char* p = text; *p; ++p) {
        if (*p < '0' || *p > '9') return false;
        const unsigned digit = static_cast<unsigned>(*p - '0');
        if (digit > maxValue || value > (maxValue - digit) / 10) return false;
        value = value * 10 + digit;
    }
    out = value;
    return true;
}

std::uint32_t ReadU32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
           (static_cast<std::uint32_t>(p[2]) << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

void WriteU32(std::uint8_t* p, std::uint32_t value) {
    p[0] = static_cast<std::uint8_t>(value);
    p[1] = static_cast<std::uint8_t>(value >> 8);
    p[2] = static_cast<std::uint8_t>(value >> 16);
    p[3] = static_cast<std::uint8_t>(value >> 24);
}

}  // namespace

bool BetaBuild() { return kBetaBuild; }
bool EditionIsBeta() { return BetaBuild(); }

unsigned SessionPlayerCap() {
    return session_cap::SessionPlayerCap(kBetaBuild, 0);
}

PartyLinkConfigResult PartyLinkLoadConfig(PartyLinkConfig& out, std::uint32_t session) {
    out = PartyLinkConfig{};
    char players[16]{};
    if (!SettingText("KH2COOP_PLAYERS", players, sizeof(players))) return PartyLinkConfigResult::Disabled;

    unsigned long asked = 0;
    if (!ParseUnsigned(players, 255, asked) || asked < kPartyMinPlayers || asked > kPartyPlayerCount)
        return PartyLinkConfigResult::Disabled;
    // A saved count above the cap is cut to it (refusing it as Invalid would kill ONLINE for an ini that asks for more).
    const unsigned cap = SessionPlayerCap();
    const unsigned effective = session_cap::EnvPlayersEffective(static_cast<unsigned>(asked), cap);
    if (session_cap::EnvPlayersCut(static_cast<unsigned>(asked), cap))
        LogLine("beta: This beta supports up to %u players: KH2COOP_PLAYERS=%lu is used as %u", cap, asked, effective);

    char idText[16]{};
    SettingText("KH2COOP_PLAYER_ID", idText, sizeof(idText));
    unsigned long want = 0;
    if (*idText) {
        // A PLAYER_ID that is not a number, or names a place the party does not have (a stale wish from a bigger party's ini), is
        // dropped with a log line: the host picks. Returning Invalid would kill ONLINE.
        if (!ParseUnsigned(idText, 255, want)) {
            LogLine("party link: KH2COOP_PLAYER_ID=%s is not a player number; the host picks", idText);
            want = 0;
        }
        const unsigned wish = session_cap::PlayerIdWishEffective(static_cast<unsigned>(want), effective);
        if (wish != want) LogLine("party link: KH2COOP_PLAYER_ID=%lu has no place in the party of %u; the host picks", want, effective);
        want = wish;
    }
    out.enabled = true;
    out.count = static_cast<std::uint8_t>(session_cap::PartyRoom(effective, 1, 0));
    out.limit = static_cast<std::uint8_t>(effective);
    out.wantId = static_cast<std::uint8_t>(want);
    out.session = session;
    return PartyLinkConfigResult::Enabled;
}

bool PartyLinkBuildDatagram(const PartyLinkConfig& config, std::uint8_t recipientId, const void* payload,
                            std::size_t payloadSize, void* output, std::size_t outputCapacity,
                            std::size_t& outputSize) {
    outputSize = 0;
    const bool routable = config.enabled && config.playerId < config.count && recipientId < config.count &&
                          recipientId != config.playerId;
    if (!routable || !output ||
        (payloadSize && !payload) || payloadSize > 0xFFFF || payloadSize + kPartyEnvelopeSize > kPartyMaxDatagram ||
        outputCapacity < payloadSize + kPartyEnvelopeSize)
        return false;

    auto* bytes = static_cast<std::uint8_t*>(output);
    std::memcpy(bytes, kMagic, sizeof(kMagic));
    bytes[4] = kVersion;
    bytes[5] = config.playerId;
    bytes[6] = recipientId;
    bytes[7] = 0;  // reserved; must remain zero for version 1
    WriteU32(bytes + 8, config.session);
    bytes[12] = static_cast<std::uint8_t>(payloadSize);
    bytes[13] = static_cast<std::uint8_t>(payloadSize >> 8);
    if (payloadSize) std::memcpy(bytes + kPartyEnvelopeSize, payload, payloadSize);
    outputSize = payloadSize + kPartyEnvelopeSize;
    return true;
}

bool PartyLinkDecodeOnline(const PartyLinkConfig& config, const void* datagram, std::size_t datagramSize,
                           PartyLinkPacket& out) {
    out = PartyLinkPacket{};
    if (!config.enabled || config.playerId >= config.count || !datagram ||
        datagramSize < kPartyEnvelopeSize || datagramSize > kPartyMaxDatagram)
        return false;

    const auto* bytes = static_cast<const std::uint8_t*>(datagram);
    if (std::memcmp(bytes, kMagic, sizeof(kMagic)) != 0 || bytes[4] != kVersion || bytes[7] != 0) return false;
    const std::uint8_t sender = bytes[5], recipient = bytes[6];
    const std::size_t payloadSize = static_cast<std::size_t>(bytes[12]) | (static_cast<std::size_t>(bytes[13]) << 8);
    if (sender >= config.count || recipient >= config.count || sender == recipient ||
        sender == config.playerId || ReadU32(bytes + 8) != config.session ||
        payloadSize != datagramSize - kPartyEnvelopeSize)
        return false;

    out.senderId = sender;
    out.recipientId = recipient;
    out.payload = bytes + kPartyEnvelopeSize;
    out.payloadSize = payloadSize;
    return true;
}

}  // namespace kh2coop
