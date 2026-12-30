// What a log line never keeps: players post their logs in public. A user folder's name, players' names, Steam IDs and
// public IP addresses are taken out of every line before it is written, and the game, mod and Documents folders are
// written as <game>, <mod>, <docs> (KH2COOP_LOG_PRIVATE=0, environment only: whole lines, for tests that read paths
// back). Allocation-free and without a lock: it also runs inside the crash report.
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <mutex>

namespace kh2coop::log_private {

// Stands at the start of a log that went through this filter. SendLogs packs no other log: an earlier version wrote the
// players' names (tools/installer/collect_logs.ps1 looks for these words).
inline constexpr char kNoNames[] = "log format 2: no names";

inline bool Digit(char c) { return c >= '0' && c <= '9'; }
inline bool Slash(char c) { return c == '\\' || c == '/'; }
inline char Lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

inline bool Letter(char c) { return Digit(c) || (Lower(c) >= 'a' && Lower(c) <= 'z') || c == '_' || (c & 0x80); }

// The system code page's first bytes of a two-byte letter, whose second byte may look like a backslash (Japanese, Chinese
// and Korean Windows). Set at start, before the first line; empty on any other system.
inline bool g_leadByte[256] = {};

// `s` starts with `path` ('/' for a slash, lower case; any slashes, doubled ones too): the length there, else 0.
inline std::size_t PathAt(const char* s, std::size_t n, const char* path) {
    std::size_t i = 0;
    for (; *path; ++path) {
        if (*path == '/') {
            if (i >= n || !Slash(s[i])) return 0;
            while (i < n && Slash(s[i])) ++i;
        } else if (i >= n || Lower(s[i++]) != *path) {
            return 0;
        }
    }
    return i;
}

// `s` at a slash: the length of the part before a user's name there, else 0. "/media/" only where a path starts: the
// game's own folders may have that name too.
inline std::size_t HomePrefix(const char* s, std::size_t n, char before) {
    for (const char* head : {"/users/", "/home/", "/run/media/"})
        if (const std::size_t len = PathAt(s, n, head)) return len;
    return !before || std::strchr(" \"'(:=", before) ? PathAt(s, n, "/media/") : 0;
}

// The known folders. Filled at start, before a second thread logs.
struct Root {
    const char* label;
    char path[520];
};
inline Root g_roots[8] = {};
inline int g_rootCount = 0;

// A folder's path as log lines may hold it (UTF-8, or the system code page). Too short a one (a drive) names nobody.
inline void AddRoot(const char* label, const char* path) {
    if (g_rootCount == static_cast<int>(sizeof(g_roots) / sizeof(g_roots[0]))) return;
    Root& r = g_roots[g_rootCount];
    std::size_t len = 0;
    for (; *path && len + 1 < sizeof(r.path); ++path) {
        const char c = Slash(*path) ? '/' : Lower(*path);
        if (c != '/' || !len || r.path[len - 1] != '/') r.path[len++] = c;
    }
    while (len && r.path[len - 1] == '/') --len;
    r.path[len] = 0;
    if (*path || len < 8) return;
    r.label = label;
    ++g_rootCount;
}

// `s` where a full path may start: the longest known folder there (its length in `len`), else null.
inline const Root* RootAt(const char* s, std::size_t n, std::size_t& len) {
    const Root* found = nullptr;
    len = 0;
    for (int k = 0; k < g_rootCount; ++k) {
        const std::size_t here = PathAt(s, n, g_roots[k].path);
        if (here > len && (here == n || !Letter(s[here]))) {
            len = here;
            found = &g_roots[k];
        }
    }
    return found;
}

// The players' names seen so far, a safety net under the lines that should not print one. Entries are only added, and
// published by the count, so a reader needs no lock.
struct Name {
    char text[128];
    std::size_t length;
    std::atomic<int> player;  // id 0 = P1; -1 = not known
};
inline Name g_names[64] = {};
inline std::atomic<int> g_nameCount{0};
inline std::atomic<std::uint64_t> g_nameStart[4] = {};  // a bit for every byte a known name starts with
inline std::mutex g_nameLock;                          // writers only

// So many names whose player is not known (a list of found parties) at most: the rest of the table is for the party.
inline constexpr int kUnknownNames = 40;

// A name that tells nobody who the player is: what a game without a Steam name sends, and the game's own characters, alone
// or with a number ("Player 2"). The mod's lines are full of these words, and each of them would become "P2".
inline bool OrdinaryName(const char* text, std::size_t length) {
    if (length > 2 && text[length - 2] == ' ' && Digit(text[length - 1])) length -= 2;
    for (const char* word :
         {"host", "leader", "friend", "player", "guest", "member", "sora", "riku", "roxas", "kairi", "mickey", "donald", "goofy",
          "namine", "xion", "ansem", "xemnas", "xigbar", "xaldin", "vexen", "lexaeus", "zexion", "saix", "axel", "demyx", "luxord",
          "marluxia", "larxene", "maleficent", "sephiroth", "genie", "stitch", "simba", "chicken little", "peter pan",
          // words of nearly every line: a stranger's party in the public list can have any name
          "party", "link", "steam", "game", "room", "world", "save", "the", "and"}) {
        std::size_t i = 0;
        while (i < length && word[i] && Lower(text[i]) == word[i]) ++i;
        if (i == length && !word[i]) return true;
    }
    return false;
}

inline Name* FindName(const char* text, std::size_t length) {
    const int count = g_nameCount.load(std::memory_order_acquire);
    for (int k = 0; k < count; ++k)
        if (g_names[k].length == length && std::memcmp(g_names[k].text, text, length) == 0) return &g_names[k];
    return nullptr;
}

// Cheap for a name it knows: callers may pass the name of every packet. Under 3 bytes it would hit ordinary words.
inline void RememberName(int player, const char* utf8) {
    if (!utf8) return;
    while (*utf8 == ' ') ++utf8;
    std::size_t length = std::strlen(utf8);
    while (length && utf8[length - 1] == ' ') --length;
    if (length < 3 || length > sizeof(Name::text) || OrdinaryName(utf8, length)) return;
    Name* name = FindName(utf8, length);
    if (!name) {
        std::lock_guard<std::mutex> lock(g_nameLock);
        name = FindName(utf8, length);
        const int count = g_nameCount.load(std::memory_order_relaxed);
        if (!name) {
            if (count >= (player < 0 ? kUnknownNames : static_cast<int>(sizeof(g_names) / sizeof(g_names[0])))) return;
            name = &g_names[count];
            std::memcpy(name->text, utf8, length);
            name->length = length;
            name->player.store(player, std::memory_order_relaxed);
            g_nameCount.store(count + 1, std::memory_order_release);
            const auto first = static_cast<unsigned char>(utf8[0]);
            g_nameStart[first >> 6].fetch_or(1ull << (first & 63), std::memory_order_release);
            return;
        }
    }
    if (player >= 0) name->player.store(player, std::memory_order_relaxed);
}

// `s` where a word may start: the longest known name there as a whole word, else null.
inline const Name* NameAt(const char* s, std::size_t n) {
    const Name* found = nullptr;
    const int count = g_nameCount.load(std::memory_order_acquire);
    for (int k = 0; k < count; ++k) {
        const Name& name = g_names[k];
        if (name.length > n || (found && name.length <= found->length) || std::memcmp(name.text, s, name.length) != 0) continue;
        if (name.length < n && Letter(s[name.length - 1]) && Letter(s[name.length])) continue;
        found = &name;
    }
    return found;
}

// `s` at a digit: the length of an address a.b.c.d there, else 0; `last` = where its last number starts.
inline std::size_t AddressAt(const char* s, std::size_t n, int (&part)[4], std::size_t& last) {
    std::size_t i = 0;
    for (int p = 0; p < 4; ++p) {
        if (p && (i >= n || s[i++] != '.')) return 0;
        const std::size_t from = i;
        int v = 0;
        while (i < n && Digit(s[i]) && i - from < 4) v = v * 10 + (s[i++] - '0');
        if (i == from || i - from > 3 || v > 255) return 0;
        part[p] = v;
        last = from;
    }
    return i < n && s[i] == '.' && i + 1 < n && Digit(s[i + 1]) ? 0 : i;
}

// This PC, a home network: they tell nobody anything.
inline bool HarmlessAddress(const int (&p)[4]) {
    return p[0] == 0 || p[0] == 127 || p[0] == 255 || p[0] == 10 || (p[0] == 192 && p[1] == 168) || (p[0] == 172 && p[1] >= 16 && p[1] < 32) ||
           (p[0] == 169 && p[1] == 254);
}

// Rewrites `s` (`n` characters) in place and returns its new length, never longer: C:\Users\Name\x -> C:\Users\~\x,
// 7656119xxxxxx1234 -> *1234 (still tells two players apart), 203.0.113.77 -> x.x.x.77, a player's name -> P2 or (player).
inline std::size_t Scrub(char* s, std::size_t n) {
    std::size_t out = 0;
    char before = 0;  // the character in front, as it was
    std::uint64_t nameStart[4];
    for (int k = 0; k < 4; ++k) nameStart[k] = g_nameStart[k].load(std::memory_order_acquire);
    const auto put = [&](const char* text) {
        while (*text) s[out++] = *text++;
    };
    for (std::size_t i = 0; i < n;) {
        const auto byte = static_cast<unsigned char>(s[i]);
        if ((nameStart[byte >> 6] >> (byte & 63) & 1) && !(Letter(before) && Letter(s[i]))) {
            if (const Name* name = NameAt(s + i, n - i)) {
                const int player = name->player.load(std::memory_order_relaxed);
                const char number[] = {'P', static_cast<char>('1' + player), 0};
                put(player >= 0 && player < 9 ? number : name->length < 8 ? "P?" : "(player)");
                i += name->length;
                before = '0';
                continue;
            }
        }
        if (i + 1 < n && (s[i + 1] == ':' || (Slash(s[i]) && Slash(s[i + 1])))) {
            std::size_t len = 0;
            if (const Root* root = RootAt(s + i, n - i, len)) {
                put(root->label);
                i += len;
                before = '>';
                continue;
            }
        }
        if (Slash(s[i])) {
            if (const std::size_t head = HomePrefix(s + i, n - i, before)) {
                std::memmove(s + out, s + i, head);
                out += head;
                i += head;
                const std::size_t name = i;
                while (i < n && !Slash(s[i]) && s[i] != '"' && s[i] != '\n')
                    i += g_leadByte[static_cast<unsigned char>(s[i])] && i + 1 < n ? 2 : 1;
                if (i > name) s[out++] = '~';
                before = '~';
                continue;
            }
        } else if (Digit(s[i]) && !Digit(before) && before != '.') {
            std::size_t run = 0, last = 0;
            while (i + run < n && Digit(s[i + run])) ++run;
            int part[4];
            if (run == 17 && std::memcmp(s + i, "7656119", 7) == 0) {
                s[out++] = '*';
                std::memmove(s + out, s + i + 13, 4);
                out += 4;
                i += run;
                before = '0';
                continue;
            }
            if (const std::size_t len = AddressAt(s + i, n - i, part, last); len && !HarmlessAddress(part)) {
                std::memcpy(s + out, "x.x.x.", 6);  // never past what was read: an address is at least "1.1.1." long before its last number
                std::memmove(s + out + 6, s + i + last, len - last);
                out += 6 + len - last;
                i += len;
                before = '0';
                continue;
            }
        }
        before = s[i];
        s[out++] = s[i++];
    }
    return out;
}

}  // namespace kh2coop::log_private
