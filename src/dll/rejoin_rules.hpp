#pragma once
// Rejoin Last Party: the one value a friend's game keeps in kh2coop_player.ini (ONLINE_LAST) to find that party again:
// "code:ABCDEF" (with ":<host id>" when known), "steam:<host id>" or "net:<ip>:<port>", then "@<when, in Unix seconds>"
// (tools/test_rejoin_rules.cpp). It names another player's account or address, so it is kept for a day only. No game memory.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace kh2coop::rejoin {

enum class Kind { None, Code, Steam, Net };
struct Last {
    Kind kind = Kind::None;
    char code[7] = {};
    std::uint64_t host = 0;
    char address[32] = {};
    std::uint64_t at = 0;  // when it was kept; 0: a value from before it was written down
};

constexpr std::uint64_t kKeptSeconds = 24 * 60 * 60;
constexpr bool Expired(std::uint64_t at, std::uint64_t now) { return !at || at > now + kKeptSeconds || now > at + kKeptSeconds; }

inline bool IsCode(const char* s) {
    int n = 0;
    for (; s && s[n]; ++n)
        if (n >= 6 || !((s[n] >= 'A' && s[n] <= 'Z') || (s[n] >= '0' && s[n] <= '9'))) return false;
    return n == 6;
}

// Digits only, at most `max`; moves s past them. False: no digit, or too large.
inline bool Number(const char*& s, std::uint64_t max, std::uint64_t& out) {
    if (*s < '0' || *s > '9') return false;
    out = 0;
    for (; *s >= '0' && *s <= '9'; ++s) {
        const unsigned digit = static_cast<unsigned>(*s - '0');
        if (out > (max - digit) / 10) return false;
        out = out * 10 + digit;
    }
    return true;
}

inline bool IsAddress(const char* s) {
    if (!s) return false;
    std::uint64_t v = 0;
    for (int i = 0; i < 4; ++i) {
        if (!Number(s, 255, v)) return false;
        if (*s++ != (i < 3 ? '.' : ':')) return false;
    }
    return Number(s, 65535, v) && v != 0 && !*s;
}

inline Last Parse(const char* whole) {
    Last out;
    if (!whole) return out;
    char text[64] = {};
    const char* when = std::strchr(whole, '@');
    const std::size_t n = when ? static_cast<std::size_t>(when - whole) : std::strlen(whole);
    if (n >= sizeof(text)) return out;
    std::memcpy(text, whole, n);
    std::uint64_t at = 0;
    if (when && (!Number(++when, ~0ull >> 1, at) || *when)) return out;
    if (!std::strncmp(text, "code:", 5)) {
        char code[8] = {};
        std::snprintf(code, sizeof(code), "%.6s", text + 5);
        if (!IsCode(code)) return out;
        const char* s = text + 5 + 6;
        std::uint64_t id = 0;
        if (*s && (*s++ != ':' || !Number(s, ~0ull, id) || !id || *s)) return out;
        out.kind = Kind::Code;
        std::memcpy(out.code, code, 6);
        out.host = id;
    } else if (!std::strncmp(text, "steam:", 6)) {
        const char* s = text + 6;
        std::uint64_t id = 0;
        if (Number(s, ~0ull, id) && id && !*s) {
            out.kind = Kind::Steam;
            out.host = id;
        }
    } else if (!std::strncmp(text, "net:", 4) && IsAddress(text + 4)) {
        out.kind = Kind::Net;
        std::snprintf(out.address, sizeof(out.address), "%s", text + 4);
    }
    out.at = at;
    return out;
}

inline bool Format(const Last& last, char* out, std::size_t size) {
    char when[24] = {};
    if (last.at) std::snprintf(when, sizeof(when), "@%llu", static_cast<unsigned long long>(last.at));
    switch (last.kind) {
        case Kind::Code:
            if (last.host) std::snprintf(out, size, "code:%s:%llu%s", last.code, static_cast<unsigned long long>(last.host), when);
            else std::snprintf(out, size, "code:%s%s", last.code, when);
            return true;
        case Kind::Steam: std::snprintf(out, size, "steam:%llu%s", static_cast<unsigned long long>(last.host), when); return true;
        case Kind::Net: std::snprintf(out, size, "net:%s%s", last.address, when); return true;
        default: return false;
    }
}

// What a friend's game keeps once it hears the leader. The code first (the host tells it to everyone it let in): a player
// who is no Steam friend of the host's is let in only with it. The second game on a PC keeps nothing: it joins through the first game.
inline Last Choose(bool secondGame, bool overSteam, const char* code, std::uint64_t host, const char* address) {
    Last out;
    if (secondGame) return out;
    if (overSteam && IsCode(code)) {
        out.kind = Kind::Code;
        std::memcpy(out.code, code, 6);
        out.host = host;
    } else if (overSteam && host) {
        out.kind = Kind::Steam;
        out.host = host;
    } else if (!overSteam && IsAddress(address)) {
        out.kind = Kind::Net;
        std::snprintf(out.address, sizeof(out.address), "%s", address);
    }
    return out;
}

// The code found no lobby twice: its host closed that party or started again with a new code. Then its host is called.
constexpr bool CallHost(std::uint64_t host, bool searchFailed, int misses) { return host != 0 && !searchFailed && misses >= 2; }

// A rejoin that has not heard the leader for this long says so. since 0: not a rejoin, or the leader was heard.
constexpr std::uint64_t kNotFoundMs = 20000;
constexpr bool NotFound(std::uint64_t since, std::uint64_t now) { return since != 0 && now - since >= kNotFoundMs; }

}  // namespace kh2coop::rejoin
