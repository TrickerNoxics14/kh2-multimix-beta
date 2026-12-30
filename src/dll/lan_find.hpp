#pragma once
// Parties on your network (an automatic list of hosts, Radmin VPN / LAN): a game with no role asks every network it is on
// (each adapter's broadcast address, so Radmin VPN's 26.x network as well as the home network, plus this PC itself) "who
// hosts a party?"; a host at its title with a free place answers with its name, size and players (avatar_link.cpp, on its
// link socket). Nothing is typed: the list is what answered.

#include <cstddef>
#include <cstdint>

#include "party_looks_rules.hpp"

namespace kh2coop {

#pragma pack(push, 1)
struct LanQuery {  // "KH2?": who hosts a party here
    std::uint32_t magic;
    std::uint8_t version;
    std::uint32_t build;
};
struct LanAnswer {  // "KH2!": this game hosts one
    std::uint32_t magic;
    std::uint8_t version;
    std::uint32_t build;
    std::uint16_t port;     // the host's link port
    std::uint8_t players;   // in the party now
    std::uint8_t size;      // the party's size (2-5)
    std::uint8_t edition;   // the host's edition: 0 full, 1 beta (crossplay phase 3)
    std::uint32_t game;     // this host game's own number: one row however many networks it answered on
    char name[32];          // the host's name (NAME, else its Steam name)
    char looks[party_looks::kTextBytes];  // who is in the party (since Beta 3: an older game knows the answer without it)
};
#pragma pack(pop)
constexpr std::uint32_t kLanQueryMagic = 0x3F32484B;   // "KH2?"
constexpr std::uint32_t kLanAnswerMagic = 0x2132484B;  // "KH2!"
constexpr std::uint8_t kLanVersion = 2;
constexpr std::size_t kLanOldAnswer = offsetof(LanAnswer, looks);  // what a game of another version is told, and tells us
constexpr int kLanFirstPort = 27701, kLanPorts = 8;    // the ports asked (27701 is the default; further games on one PC use the next)

struct LanParty {
    std::uint32_t game = 0;
    char address[32] = {};  // ip:port, what the friend joins
    char name[32] = {};
    std::uint8_t players = 1, size = 2;
    bool sameBuild = false;
    bool beta = false;      // the host plays the beta build
    char looks[party_looks::kTextBytes] = {};
};

bool LanFindStart();                          // asks now and twice more; false when no socket could be opened
int LanFindResult(LanParty* out, int max);    // -1 while asking (about 2.5 s), then the parties that answered
void LanFindStop();                           // closes the search socket (also done by LanFindResult when it is over)

}  // namespace kh2coop
