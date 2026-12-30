// steam_link.cpp's lobby and invite decisions. Plain logic, tested by tools/test_small_fixes_rules.cpp without the game.
//
// A lobby call that is not finished must not be forgotten: SteamPartyLeave and the host's "not joinable now" branch of
// LobbyFrame both hand it to the orphan mechanism, which leaves the lobby as soon as Steam is done with it.
#pragma once
#include <cstdint>

#include "session_cap_rules.hpp"

namespace kh2coop::lobby_orphan {

// The host's search for its own lobby: how many times in a row it was missing. Steam's search leaves full lobbies out,
// so a miss counts only while ours has room (else a full party's lobby was made a second time).
constexpr int NextMisses(int missed, bool searchFailed, bool found, int members, int capacity) {
    if (searchFailed) return missed;
    return found || members >= capacity ? 0 : missed + 1;
}

// What an accepted invite (or Join Game) does; every answer but Connect and TakeNow needs a notice on screen.
enum class Invite { WaitForTitle, TakeNow, Hosting, OtherParty, Connect };
constexpr Invite OnInvite(bool noRole, bool atTitle, bool hosting, std::uint64_t boundHost, std::uint64_t inviter) {
    if (noRole) return atTitle ? Invite::TakeNow : Invite::WaitForTitle;
    if (hosting) return Invite::Hosting;
    return boundHost && boundHost != inviter ? Invite::OtherParty : Invite::Connect;
}

// A lobby Steam could not make (offline mode) is asked for again after a pause that doubles from 2 s to a minute,
// and at once when Steam is back online or the player asks for the party. Only the first failure and a changed
// result are logged.
struct MakeRetry {
    std::uint64_t at = 0;  // no new try before this
    unsigned tries = 0;    // failures since the pause last started short
    bool logged = false, offline = false;
    int result = 0;        // the result last logged
};

constexpr std::uint64_t RetryPauseMs(unsigned tries) {
    const std::uint64_t pause = 2000ull << (tries > 6 ? 5 : tries ? tries - 1 : 0);
    return pause < 60000 ? pause : 60000;
}

// The player pressed the host or an invite row.
constexpr void AskNow(MakeRetry& r) {
    r.at = 0;
    r.tries = 0;
}

constexpr bool MayMake(MakeRetry& r, std::uint64_t now, bool online) {
    if (online && r.offline) AskNow(r);
    r.offline = !online;
    return now >= r.at;
}

// True: log this failure.
constexpr bool MakeFailed(MakeRetry& r, std::uint64_t now, int result) {
    r.at = now + RetryPauseMs(++r.tries);
    const bool log = !r.logged || r.result != result;
    r.logged = true;
    r.result = result;
    return log;
}

// The host's lobby row says Steam made no lobby while the last try failed.
constexpr bool LobbyFailed(const MakeRetry& r, bool haveLobby) { return r.logged && !haveLobby; }

// The help of the lobby row while the host is alone (menu font; short enough for " Press here for options." after it).
constexpr const char* OnlyYouHelp(bool steam, bool failed, bool haveCode, bool isPublic) {
    if (!steam) return "Friends on your network or Radmin VPN see it. Allow KH2 in the Windows firewall.";
    if (failed) return "Steam could not open the lobby. Check that Steam is online. Trying again.";
    if (!haveCode) return "Invite a friend. They accept it in the Steam chat.";
    return isPublic ? "Public. Anyone can join from Public Parties. Or invite a friend or give them the code."
                    : "Private. Invite a friend. Or they enter this code in ONLINE.";
}

struct RowText {
    const char* label;
    const char* help;
};

// Where a friend's way into a Steam party stands, for its lobby's first row (the same font, the same room).
enum class Search { Looking, NoSuchCode, PartyGone, NotAFriend, Connecting, NoAnswer };
constexpr int kCodeMisses = 3;  // searches without the code before the player is told; Steam shows a new lobby late
constexpr std::uint64_t kNoAnswerMs = 15000;
constexpr Search SearchState(bool notAFriend, bool hostKnown, std::uint64_t knownForMs, int codeMisses, int lobbyFails) {
    if (hostKnown) return knownForMs < kNoAnswerMs ? Search::Connecting : Search::NoAnswer;
    if (notAFriend) return Search::NotAFriend;
    if (lobbyFails >= 3) return Search::PartyGone;
    return codeMisses >= kCodeMisses ? Search::NoSuchCode : Search::Looking;
}
constexpr RowText SearchText(Search s) {
    switch (s) {
        case Search::NoSuchCode:
            return {"No Party Has This Code", "Ask the host for the code again. Both of you need the same version of the mod."};
        case Search::PartyGone: return {"That Party Is Gone or Full", "Leave the party and pick another one."};
        case Search::NotAFriend:
            return {"Not From a Steam Friend", "Only Steam friends can invite you. Ask for the party code and pick Enter a Code."};
        case Search::Connecting: return {"Looking for the Host", "Party found. Waiting for the host to answer."};
        case Search::NoAnswer: return {"The Host Does Not Answer", "The host may have closed the party. Your game keeps trying."};
        default: return {"Looking for the Host", "Finding the party on Steam."};
    }
}

// The host said "full": its party's size (0: unknown).
constexpr RowText FullText(unsigned size, bool hostIsBeta) {
    if (size < session_cap::SessionPlayerCap(hostIsBeta, 0)) return {"The Party Is Full", "Your host can raise the party limit. You join as soon as there is a place."};
    if (hostIsBeta) return {"The Party Is Full", "A party hosted with the beta holds 3 players. You join when one leaves."};
    return {"The Party Is Full", "No place is free. You join when a player leaves."};
}

struct OrphanPlan {
    bool orphan = false;     // the pending call is handed to OrphanFrame
    bool created = false;    // it is a LobbyCreated_t call (else LobbyEnter_t)
    bool withLobby = false;  // the lobby id is already known (a join); a made lobby's id comes with Steam's answer
};

// call = the pending Steam call (0 = none); making / entering = the lobby step is Making / Entering.
constexpr OrphanPlan PlanOrphan(std::uint64_t call, bool making, bool entering) {
    if (!call || !(making || entering)) return {};
    return {true, making, !making && entering};
}

}  // namespace kh2coop::lobby_orphan
