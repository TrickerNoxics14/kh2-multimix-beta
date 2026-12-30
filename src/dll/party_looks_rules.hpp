#pragma once
// The characters of an open party as it announces them, for the pillars of the ONLINE lists: their ids of characters.inc
// ("roxas,sora"), the host's first. Ids, not numbers: another version can have the characters in another order. No game
// memory (tools/test_party_looks.cpp). What another game sends is only ever compared with ids we know.
#include <cstddef>
#include <cstring>

#include "character_catalog.hpp"
#include "party_link.hpp"

namespace kh2coop::party_looks {

constexpr std::size_t kTextBytes = 96;  // six of the longest id and their commas

inline void Write(const unsigned* looks, unsigned n, char (&out)[kTextBytes]) {
    std::size_t at = 0;
    for (unsigned i = 0; i < n && i < kPartyPlayerCount; ++i) {
        const char* id = kCharacters[looks[i] < kCharacterCount ? looks[i] : 0].id;
        const std::size_t length = std::strlen(id);
        if (at + (at ? 1 : 0) + length >= kTextBytes) break;
        if (at) out[at++] = ',';
        std::memcpy(out + at, id, length);
        at += length;
    }
    out[at] = 0;
}

// A look for every place: Sora's for one that isn't named, or that this version doesn't know.
inline void Read(const char* text, unsigned (&looks)[kPartyPlayerCount]) {
    for (unsigned& look : looks) {
        look = 0;
        const std::size_t length = std::strcspn(text, ",");
        for (unsigned c = 0; c < kCharacterCount; ++c)
            if (std::strlen(kCharacters[c].id) == length && !std::strncmp(kCharacters[c].id, text, length)) look = c;
        text += length;
        if (*text) ++text;
    }
}

}  // namespace kh2coop::party_looks
