#pragma once
// What a party's lobby shows of its code: 16 bits of a hash. Everyone can read a lobby's data, and the whole hash could be
// turned back into the code: 31^6 codes with one salt per build are some hours of work for a graphics card, done once per
// release, for all the slowness of PBKDF2 (200000 rounds, about 40 ms per host or search). Some 13000 codes share each
// piece, and a host lets a player try three (party_door_rules.hpp). So a search may find another party too: the friend
// tries what it found in turn. The build id is in the salt, so only games of one version find each other.
#include <windows.h>
#include <bcrypt.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#pragma comment(lib, "bcrypt.lib")

namespace kh2coop {

constexpr int kCodePieceBytes = 2;
using CodePiece = char[kCodePieceBytes * 2 + 1];

inline bool PartyCodeHash(const char* code, std::uint32_t build, CodePiece& out) {
    out[0] = 0;
    char salt[48];
    const int saltLen = std::snprintf(salt, sizeof(salt), "KH2 Multimix party code %08X", build);
    BCRYPT_ALG_HANDLE sha = nullptr;
    if (BCryptOpenAlgorithmProvider(&sha, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0) return false;
    UCHAR key[16];
    const bool ok = BCryptDeriveKeyPBKDF2(sha, reinterpret_cast<PUCHAR>(const_cast<char*>(code)), static_cast<ULONG>(std::strlen(code)),
                        reinterpret_cast<PUCHAR>(salt), static_cast<ULONG>(saltLen), 200000, key, sizeof(key), 0) == 0;
    BCryptCloseAlgorithmProvider(sha, 0);
    for (int i = 0; ok && i < kCodePieceBytes; ++i) std::snprintf(out + i * 2, 3, "%02x", key[i]);
    return ok;
}

}  // namespace kh2coop
