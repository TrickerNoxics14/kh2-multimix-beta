#pragma once
// Who may enter a host's party, and who learns our IP address. Plain logic, tested by tools/test_party_door_rules.cpp.
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "rejoin_rules.hpp"

namespace kh2coop::party_door {

// Anyone can list Steam's lobbies and join one, so being in the party's lobby proves nothing: a private party also wants
// its code (the join packet carries it). The lobby is still asked for: it keeps out accounts that only know our Steam ID.
enum class Door { Shut, AskCode, Open };
constexpr int kWrongCodes = 3;  // tries one person has while this party is open
constexpr Door DoorFor(bool steamFriend, bool inLobby, bool publicParty, int wrongCodes) {
    if (steamFriend) return Door::Open;
    if (!inLobby) return Door::Shut;
    if (publicParty) return Door::Open;
    return wrongCodes < kWrongCodes ? Door::AskCode : Door::Shut;
}
inline bool CodeFits(const char* shown, const char* ours) { return ours[0] && !std::strcmp(shown, ours); }

// The wrong codes one person showed. Their game says the same hello every 2 s, so a code counts once, and a hello without
// a code (from Public Parties, when the host has just made the party private) is no try at all.
struct WrongCodes {
    char code[kWrongCodes][7] = {};
    int count = 0;
};
inline void NoteWrongCode(WrongCodes& w, const char* shown) {
    if (w.count >= kWrongCodes || !rejoin::IsCode(shown)) return;
    for (int i = 0; i < w.count; ++i)
        if (!std::strcmp(w.code[i], shown)) return;
    std::memcpy(w.code[w.count++], shown, sizeof(w.code[0]));
}

// A friend with a code tries the lobbies its search found in turn (party_code_hash.hpp says why it can be several). A host
// gives a wrong code no answer, but everybody else one, "full" too: a host that has said nothing for this long is left.
constexpr int kLobbiesTried = 4;
constexpr std::uint64_t kNoWordMs = 20000;  // a slow way in (Steam's relays, the host's view of its lobby) takes some 10 s
constexpr bool TryNextLobby(bool heard, std::uint64_t knownForMs) { return !heard && knownForMs >= kNoWordMs; }

// Our address is kept from everyone who is no Steam friend. A friend's game has one other side, its host. A host's rule
// has to stand before a stranger's connection starts, so it hides while one can come: a public party, or one with a
// stranger in it, in its lobby or asking.
constexpr bool HideAddress(bool hosting, bool publicParty, bool strangers, bool hostIsFriend) {
    return hosting ? publicParty || strangers : !hostIsFriend;
}

// The network list answers only a home network, this PC and the VPNs players use (host byte order): 10/8, 172.16/12,
// 192.168/16, 169.254/16, 127/8, Radmin VPN 26/8, Hamachi 25/8, Tailscale 100.64/10.
constexpr bool LocalAddress(std::uint32_t ip) {
    const std::uint32_t a = ip >> 24, b = ip >> 16 & 0xFF;
    return a == 10 || a == 127 || a == 25 || a == 26 || (a == 172 && b >= 16 && b < 32) || (a == 192 && b == 168) ||
           (a == 169 && b == 254) || (a == 100 && b >= 64 && b < 128);
}

// "Is this listed party on my own account?" without giving the account away: 16 bits, so many thousands share a number.
constexpr unsigned OwnerMark(std::uint64_t steamId) {
    return static_cast<unsigned>((steamId * 0x9E3779B97F4A7C15ull) >> 48);
}

// A code in a log line, which players post in public: enough to match two logs.
inline void CodeForLog(const char* code, bool whole, char (&out)[8]) {
    const std::size_t n = std::strlen(code);
    if (whole || n < 3) std::snprintf(out, sizeof(out), "%s", whole ? code : "**");
    else std::snprintf(out, sizeof(out), "****%s", code + n - 2);
}

}  // namespace kh2coop::party_door
