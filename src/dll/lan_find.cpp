// Parties on your network (see lan_find.hpp).
#include "lan_find.hpp"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <cstdio>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "party_door_rules.hpp"
#include "party_link.hpp"

namespace kh2coop {
namespace {

constexpr ULONGLONG kSearchMs = 2500;   // how long the answers are collected
constexpr ULONGLONG kResendMs = 800;    // the query goes out three times (UDP may drop one)
constexpr int kMaxFound = 50;
constexpr int kMaxReads = 64;           // answers read per frame: a flood must not stall the search page

SOCKET g_sock = INVALID_SOCKET;
ULONGLONG g_startAt = 0, g_nextSend = 0;
int g_sends = 0;
LanParty g_found[kMaxFound];
int g_count = 0;

// Every IPv4 network this PC is on: its broadcast address (address | ~mask), the limited broadcast, and this PC.
int Targets(std::uint32_t (&out)[20]) {
    int n = 0;
    out[n++] = htonl(INADDR_LOOPBACK);
    out[n++] = INADDR_BROADCAST;
    INTERFACE_INFO list[16];
    DWORD bytes = 0;
    if (WSAIoctl(g_sock, SIO_GET_INTERFACE_LIST, nullptr, 0, list, sizeof(list), &bytes, nullptr, nullptr) != 0) return n;
    const int count = static_cast<int>(bytes / sizeof(INTERFACE_INFO));
    for (int i = 0; i < count && n < 20; ++i) {
        if (!(list[i].iiFlags & IFF_UP) || (list[i].iiFlags & IFF_LOOPBACK)) continue;
        const std::uint32_t address = list[i].iiAddress.AddressIn.sin_addr.s_addr;
        const std::uint32_t mask = list[i].iiNetmask.AddressIn.sin_addr.s_addr;
        if (!address || !mask) continue;
        const std::uint32_t broadcast = address | ~mask;
        bool known = false;
        for (int k = 0; k < n; ++k) known = known || out[k] == broadcast;
        if (!known) out[n++] = broadcast;
    }
    return n;
}

void SendQueries() {
    const LanQuery query{kLanQueryMagic, kLanVersion, NetLinkBuild()};
    std::uint32_t targets[20];
    const int n = Targets(targets);
    sockaddr_in to{};
    to.sin_family = AF_INET;
    for (int t = 0; t < n; ++t) {
        to.sin_addr.s_addr = targets[t];
        for (int p = 0; p < kLanPorts; ++p) {
            to.sin_port = htons(static_cast<u_short>(kLanFirstPort + p));
            sendto(g_sock, reinterpret_cast<const char*>(&query), sizeof(query), 0, reinterpret_cast<const sockaddr*>(&to),
                   sizeof(to));
        }
    }
    if (g_sends == 0) LogLine("lan find: asking %d networks (this PC, the broadcast and every adapter's) who hosts a party", n);
    ++g_sends;
}

void Receive() {
    char buf[256];
    sockaddr_in from{};
    int fromLen = sizeof(from);
    for (int reads = 0; reads < kMaxReads; ++reads) {
        const int n = recvfrom(g_sock, buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from), &fromLen);
        if (n == SOCKET_ERROR) return;
        fromLen = sizeof(from);
        LanAnswer a{};
        if (n != static_cast<int>(sizeof(a)) && n != static_cast<int>(kLanOldAnswer)) continue;
        std::memcpy(&a, buf, static_cast<std::size_t>(n));
        if (a.magic != kLanAnswerMagic || a.version != kLanVersion || !party_door::LocalAddress(ntohl(from.sin_addr.s_addr))) continue;
        char ip[24] = {};
        inet_ntop(AF_INET, &from.sin_addr, ip, sizeof(ip));
        char address[32];
        std::snprintf(address, sizeof(address), "%s:%u", ip, static_cast<unsigned>(a.port));
        // One row per host: the same game answers on every network it is on. The first address stays, but this PC's own
        // (127.0.0.1) wins: a game on the same PC needs no network at all.
        int at = -1;
        for (int i = 0; i < g_count && at < 0; ++i)
            if (g_found[i].game == a.game) at = i;
        const bool fresh = at < 0;
        if (fresh && g_count < kMaxFound) at = g_count++;
        if (at < 0) continue;
        LanParty& p = g_found[at];
        p.game = a.game;
        if (fresh || std::strncmp(address, "127.", 4) == 0) std::snprintf(p.address, sizeof(p.address), "%s", address);
        a.name[sizeof(a.name) - 1] = 0;
        RememberName(-1, a.name);
        std::snprintf(p.name, sizeof(p.name), "%s", a.name);
        p.size = a.size < 2 || a.size > kPartyPlayerCount ? 2 : a.size;
        p.players = a.players < 1 || a.players > p.size ? 1 : a.players;
        p.sameBuild = a.build == NetLinkBuild();
        p.beta = a.edition == 1;
        a.looks[sizeof(a.looks) - 1] = 0;
        std::snprintf(p.looks, sizeof(p.looks), "%s", a.looks);
    }
}

}  // namespace

bool LanFindStart() {
    LanFindStop();
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return false;  // counted: LanFindStop's WSACleanup pairs with it
    g_sock = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (g_sock == INVALID_SOCKET) {
        LogLine("lan find: no socket (error %d)", WSAGetLastError());
        WSACleanup();
        return false;
    }
    u_long nonBlocking = 1;
    ioctlsocket(g_sock, FIONBIO, &nonBlocking);
    BOOL broadcast = TRUE;
    setsockopt(g_sock, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<const char*>(&broadcast), sizeof(broadcast));
    BOOL reportReset = FALSE;  // an ICMP "port unreachable" from a port nobody listens on must not stop recvfrom
    DWORD ignored = 0;
    constexpr DWORD kSioUdpConnReset = 0x9800000C;  // SIO_UDP_CONNRESET
    WSAIoctl(g_sock, kSioUdpConnReset, &reportReset, sizeof(reportReset), nullptr, 0, &ignored, nullptr, nullptr);
    sockaddr_in local{};
    local.sin_family = AF_INET;  // any port: the hosts answer to where the query came from
    if (bind(g_sock, reinterpret_cast<const sockaddr*>(&local), sizeof(local)) == SOCKET_ERROR) {
        LogLine("lan find: cannot bind (error %d)", WSAGetLastError());
        LanFindStop();
        return false;
    }
    g_count = 0;
    g_sends = 0;
    g_startAt = GetTickCount64();
    g_nextSend = 0;
    return true;
}

int LanFindResult(LanParty* out, int max) {
    if (g_sock == INVALID_SOCKET) return 0;
    const ULONGLONG now = GetTickCount64();
    if (now >= g_nextSend && g_sends < 3) {
        SendQueries();
        g_nextSend = now + kResendMs;
    }
    Receive();
    if (now - g_startAt < kSearchMs) return -1;
    const int n = g_count < max ? g_count : max;
    for (int i = 0; i < n; ++i) out[i] = g_found[i];
    LogLine("lan find: %d part%s answered", g_count, g_count == 1 ? "y" : "ies");
    LanFindStop();
    return n;
}

void LanFindStop() {
    if (g_sock == INVALID_SOCKET) return;
    closesocket(g_sock);
    g_sock = INVALID_SOCKET;
    WSACleanup();
}

}  // namespace kh2coop
