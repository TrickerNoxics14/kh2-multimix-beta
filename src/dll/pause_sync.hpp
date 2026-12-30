#pragma once
// Pause sharing between the games (implemented in pause_sync.cpp). Can be switched off with KH2COOP_PAUSE_SYNC=0.
// The rules below are plain code with no game memory in it.

#include <cstdint>

namespace kh2coop {

// The party pause: every player's Start in a fight, a mission or a minigame pauses everybody. It is over once more than
// half of the paused players want to go on (2: both, 3: two); the host's second press decides alone.
constexpr unsigned PauseVotesNeeded(unsigned voters) { return voters / 2 + 1; }
constexpr unsigned PauseCount(unsigned mask) {
    unsigned n = 0;
    for (; mask; mask &= mask - 1) ++n;
    return n;
}

// Story cutscenes: Start opens the small menu, for the host and for a guest, and the scene plays on behind it
// (live_menu.cpp): nobody is paused. Only where the scene can't play on (`plays`: LIVE_MENU=0 or PARTY_VOTE=0) a guest's
// Start does nothing while the host is there, and the host's pauses everyone.
constexpr bool SceneStartBlocked(bool isHost, bool hostHere, bool storyScene, bool plays) {
    return !isHost && hostHere && storyScene && !plays;
}

// Menu 8 is also the mission result list (ids of its items: 3 Retry, 4 Quit, 6 Resume). One without Resume is not a
// pause: sharing it would pause a friend whose own fight is still ending.
constexpr bool IsResultList(const std::uint16_t* ids, int count) {
    bool retryOrQuit = false;
    for (int i = 0; i < count; ++i) {
        if (ids[i] == 6) return false;
        retryOrQuit = retryOrQuit || ids[i] == 3 || ids[i] == 4;
    }
    return retryOrQuit;
}

// Whether a flip of our window comes from the Start the mod pressed: only the way that press asked for, and only once
// (LocalPauseFlipped forgets the press then). A player who closes the window the mod just opened ends the party pause.
constexpr bool FlipIsOurs(std::uint64_t frame, std::uint64_t ownedUntil, bool nowPaused, bool pressedToOpen) {
    return frame <= ownedUntil && nowPaused == pressedToOpen;
}

constexpr std::uint8_t kPauseNobody = 0xFF;    // no name to show
constexpr std::uint8_t kPauseByVote = 0xFE;    // the party voted to go on
constexpr unsigned kPauseAgainMs = 700;        // a press held or mashed is one: the host's second comes after this long
constexpr unsigned kPauseEmptyMs = 3000;       // a pause nobody's game is in any more (a room change took the windows) ends

// The host's decision, kept between frames. Bit n of a mask is player n.
class HostPauseModel {
public:
    enum Change { kNone, kOn, kOff };

    bool On() const { return on_; }
    std::uint8_t By() const { return by_; }          // whose Start began it
    std::uint8_t EndedBy() const { return endedBy_; }
    unsigned Votes() const { return on_ ? votes_ : 0; }
    unsigned Voters() const { return voters_; }

    // The host's Start or Resume while the pause holds: the first is a vote, the next one decides for everybody.
    void HostPress(std::uint64_t now) {
        if (!on_) return;
        if (hostVoted_ && now - hostAt_ >= kPauseAgainMs) forced_ = true;
        hostVoted_ = true;
        hostAt_ = now;
    }
    // The host's window went another way (Retry, Quit): its choice stands.
    void HostLeft() { forced_ = on_; }

    // Every frame. opened: the players in a window they opened themselves; held: the players whose game stands in the window,
    // whoever opened it (only they are asked, so a player away from the fight holds nobody up); wants: the guests who voted
    // to go on in this pause.
    Change Update(unsigned opened, unsigned held, unsigned wants, std::uint64_t now) {
        spent_ &= opened;  // a window of the last pause that is still closing starts no new one
        if (!on_) {
            const unsigned fresh = opened & ~spent_;
            if (!fresh) return kNone;
            on_ = true;
            by_ = Lowest(fresh);
            endedBy_ = kPauseNobody;
            votes_ = 0;
            voters_ = PauseCount(held);
            hostVoted_ = forced_ = false;
            heldAt_ = now;
            return kOn;
        }
        if (held) heldAt_ = now;
        voters_ = PauseCount(held);
        votes_ = (wants | (hostVoted_ ? 1u : 0u)) & held;
        const bool voted = voters_ && PauseCount(votes_) >= PauseVotesNeeded(voters_);
        if (!voted && !forced_ && now - heldAt_ < kPauseEmptyMs) return kNone;
        endedBy_ = voted ? (PauseCount(votes_) == 1 ? Lowest(votes_) : kPauseByVote) : forced_ ? std::uint8_t{0} : kPauseNobody;
        spent_ = opened;
        on_ = false;
        return kOff;
    }

private:
    static constexpr std::uint8_t Lowest(unsigned mask) {
        for (std::uint8_t i = 0; i < 32; ++i)
            if (mask >> i & 1u) return i;
        return kPauseNobody;
    }
    bool on_ = false, hostVoted_ = false, forced_ = false;
    std::uint8_t by_ = kPauseNobody, endedBy_ = kPauseNobody;
    unsigned votes_ = 0, voters_ = 0, spent_ = 0;
    std::uint64_t hostAt_ = 0, heldAt_ = 0;
};

// The player's Start while the pause holds: the game doesn't get it (its window would close), we read it as a vote. A button
// that was already down when we began to hold it back is no press.
class HeldButton {
public:
    bool Pressed(bool holding, bool down) {  // each frame; holding: the button is held back
        if (!holding) {
            frames_ = 0;
            up_ = false;
            return false;
        }
        if (frames_ < kSettle) {
            ++frames_;
            return false;
        }
        const bool press = down && up_;
        up_ = !down;
        return press;
    }

private:
    static constexpr int kSettle = 3;  // the first reads after it may still be the old ones
    int frames_ = 0;
    bool up_ = false;
};

// The host's enemies leave a player who stands in a menu or shop alone, as they leave a downed one (aggro.cpp), while
// another player is up and out of any menu. With nobody left to go for, the targets stay as they were.
inline void MarkLeftAlone(bool* down, const bool* inMenu, int count) {
    bool someoneFree = false;
    for (int i = 0; i < count; ++i) someoneFree = someoneFree || (!down[i] && !inMenu[i]);
    if (!someoneFree) return;
    for (int i = 0; i < count; ++i) down[i] = down[i] || inMenu[i];
}

// Resend timing in milliseconds, not game frames: a slow game's frames take longer than a vote or a decision lives (30
// frames at 8 fps is 3.75 s), and the party pause would flap. An unchanged state is announced every kPauseResendMs, a
// changing one every kPauseFastResendMs; whatever was heard is forgotten after kPauseSilenceMs.
constexpr unsigned kPauseResendMs = 500;
constexpr unsigned kPauseFastResendMs = 130;
constexpr unsigned kPauseSilenceMs = 3000;
static_assert(kPauseSilenceMs >= 4 * kPauseResendMs, "a lost packet or two must not end a vote or the party pause");
constexpr bool PauseAnnounceDue(unsigned long long nowMs, unsigned long long lastMs, bool fast) {
    return nowMs - lastMs >= (fast ? kPauseFastResendMs : kPauseResendMs);
}

// A guest in his own window with the party playing on: his Sora is protected. Besides hits (avatar_link.cpp's HandleHit)
// the reaction, grab and shared-boss-move channels would act on his frozen Sora. Reaction and shared-move packets are
// dropped on arrival (offers are repeated and short lived); grab_sync.cpp keeps what ends a hold. The tags are the ones
// of avatar_link.cpp (it static_asserts them).
constexpr std::uint32_t kTagReaction = 0x4332484B;   // "KH2C"
constexpr std::uint32_t kTagGrab = 0x4232484B;       // "KH2B"
constexpr std::uint32_t kTagSharedMove = 0x5832484B; // "KH2X"
constexpr bool OwnWindowDropsPacket(std::uint32_t magic) {
    return magic == kTagReaction || magic == kTagSharedMove;
}

void PauseShareInit();                          // called once from NetLinkInit
void PauseShareOnPacket(const char* buf, int n);  // handles a "KH2m" (a guest's window) or "KH2c" (the host's decision) packet
int PauseShareEvent(std::uintptr_t list, int event);  // the list input of every menu (native_config.cpp): Resume is a vote
void PauseShareFrame();                           // called every frame on the game thread
void PauseShareOnPeerRestart(unsigned playerId);  // forgets that player's state after their game restarts
void PauseShareSetRole();                         // another party, or none: its pause is not ours
void PauseShareDebugRestart();                    // debug: a new session, as after a restart of this game
bool PauseShareInOwnWindow();                     // a guest stands in his own pause window: he takes no hits
bool PauseSharePartyPaused();                     // the party's pause holds now (somebody paused the game for all)
bool PauseShareInMenu(unsigned playerId);         // host: that guest's game shows a menu or shop now

}  // namespace kh2coop
