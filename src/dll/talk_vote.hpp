#pragma once
// A friend's story Talk goes to a party vote: see talk_vote.cpp.

#include <cstdint>

namespace kh2coop {

// What a friend's story Talk press becomes. No press may vanish with nothing on the screen.
enum class FriendPress {
    Game,   // no host: the game talks as usual
    Ask,    // held; the party is asked and our bar says so (a busy host never answers: the bar runs out)
    Quiet,  // held; our bar already explains
    Wait,   // held; too soon after the last ask and nothing on the bar: say so
    Elsewhere,  // held; the host is in another room and would drop the ask: say so
};
constexpr FriendPress FriendTalkPress(bool hostHere, bool voteOpen, bool cooling, bool barUp, bool hostInOurRoom = true) {
    if (!hostHere) return FriendPress::Game;
    if (!voteOpen && !cooling) return hostInOurRoom ? FriendPress::Ask : FriendPress::Elsewhere;
    return barUp ? FriendPress::Quiet : FriendPress::Wait;
}

// A friend's ask is good only from the host's own room: the host's game is the one that plays the talk.
constexpr bool TalkAskHere(std::uint8_t askWorld, std::uint8_t askRoom, std::uint8_t hostWorld, std::uint8_t hostRoom) {
    return askWorld == hostWorld && askRoom == hostRoom;
}

// An agreed talk waits for the host to be free, but not for ever: by then the person's next talk is another one.
constexpr std::uint32_t kAgreedTalkMs = 60000;
constexpr bool AgreedTalkStale(bool sameRoom, bool loadedSince, std::uint32_t waitedMs) {
    return !sameRoom || loadedSince || waitedMs > kAgreedTalkMs;
}

void TalkVoteInit(bool host);                       // the world sync init, once the role is known
void TalkVoteSetRole(bool host);                    // the role changed
void TalkVoteFrame();                               // each co-op frame (game thread)
void TalkVoteOnPacket(const char* buf, int n);      // a "KH2v" packet
// The reaction command hook (reaction_sync.cpp): true when the press was our vote's Agree (the press is used up).
bool TalkVoteOnReaction(std::uintptr_t target, std::uintptr_t user, std::uint32_t command);
// The game's message text (link_menu.cpp): our vote's texts, else nullptr.
const std::uint8_t* TalkVoteMessage(int id);

}  // namespace kh2coop
