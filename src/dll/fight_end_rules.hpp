#pragma once
// Who may end a host-owned story fight (pure, no game; tools/test_fight_end_rules.cpp).
// The host owns the world, a fight's ending included. A friend's mission script can reach its ending first (it follows the
// host's counters), but it only asks; it ends on its own when the host has gone.
// The host answers EVERY ask, "no fight here" included, so a friend's hold can't last for ever.
#include <cstdint>

namespace kh2coop::fight_end {

// The link's own leave timeout (avatar_link.cpp kMemberSilentMs): the one rule for "the host is gone", not a guess about
// the host being slow. hostAgeMs = since the host's last packet, 0xFFFFFFFF = never heard.
constexpr std::uint32_t kHostGoneMs = 10000;

constexpr bool HostGone(std::uint32_t hostAgeMs) { return hostAgeMs >= kHostGoneMs; }

// The host is not in the game: gone, or back at its title (its link stays alive there). In a movie or a Gummi mission
// (inMission: its heartbeat) it is silent but still there.
constexpr bool HostAway(std::uint32_t hostAgeMs, bool atTitle, bool inMission) {
    return !inMission && (atTitle || HostGone(hostAgeMs));
}

// The friend's enemies are released to their own game. Timed on the world packets: a paused or loading host still sends
// them. 0 = none heard since the last release.
constexpr bool HostWorldGone(std::uint32_t lastPacketMs, std::uint32_t nowMs, bool atTitle, bool inMission) {
    return lastPacketMs != 0 && HostAway(nowMs - lastPacketMs, atTitle, inMission);
}

// ----- The host's answer to a friend's ENDASK -----
enum class Answer : std::uint8_t {
    EndIt,         // our mission runs here: the fight ends (the directive is queued)
    AlreadyQueued, // the ending is queued or announced already: nothing new to say (the END note keeps going out)
    NoFightHere,   // we stand in another room or program than the friend: "no fight here" reply
    NoMission,     // same spot, but no mission is running (it ended, or none started): "no fight here" reply
};

struct AskInputs {
    bool endNoteLiveHere;    // our END note for the friend's spot is still being announced
    bool directiveQueued;    // a friend's ending is queued already
    bool sameSpot;           // the friend's room and programs are ours
    bool missionActive;      // our mission object is present and running
};

inline Answer AnswerEndAsk(const AskInputs& in) {
    if (in.endNoteLiveHere) return Answer::AlreadyQueued;
    if (in.directiveQueued) return Answer::AlreadyQueued;
    if (!in.sameSpot) return Answer::NoFightHere;
    if (!in.missionActive) return Answer::NoMission;
    return Answer::EndIt;
}

// Reason carried in the reply (WirePacket extra).
constexpr std::uint32_t kReasonElsewhere = 1;
constexpr std::uint32_t kReasonNoMission = 2;

inline std::uint32_t ReasonOf(Answer a) { return a == Answer::NoMission ? kReasonNoMission : kReasonElsewhere; }
inline bool IsRefusal(Answer a) { return a == Answer::NoFightHere || a == Answer::NoMission; }

// ----- The host's own ending after it ended the fight for a friend -----
// Both games can reach the same ending within a frame or two (a song's last note, a scene both play). The host ends the
// fight when the friend's ask comes in; its own script may still be about to call the same ending, or call it once the
// result list is closed. A second one runs the whole ending again: the list came back after Quit, its way out gone.
// With the mission running once more (a new one, or an ending that did nothing) it is a new ending.
constexpr std::uint32_t kSameEndingFrames = 30;

constexpr bool OwnEndingIsSecond(bool endedForFriendHere, bool missionActive, std::uint64_t framesSince) {
    return endedForFriendHere && (!missionActive || framesSince <= kSameEndingFrames);
}

// ----- The friend's hold -----
enum class HoldVerdict : std::uint8_t {
    Keep,          // keep asking
    DropNoFight,   // the host said "no fight here" for our spot
    DropElsewhere, // the host's own last position is another spot than ours
    RunOwn,        // the host is not in the game: our own ending runs
};

struct HoldInputs {
    bool noFightReply;      // a "no fight here" for our held spot has arrived
    bool hostSpotKnown;     // the host's last pose is recent
    bool hostSpotMatches;   // its world, room and programs are ours
    bool hostAway;          // HostAway
};

inline HoldVerdict JudgeHold(const HoldInputs& in) {
    if (in.hostAway) return HoldVerdict::RunOwn;  // first: a host at its title answers "no fight here" from nowhere
    if (in.noFightReply) return HoldVerdict::DropNoFight;
    if (in.hostSpotKnown && !in.hostSpotMatches) return HoldVerdict::DropElsewhere;
    return HoldVerdict::Keep;
}

// ----- The tutorial window -----
// It pauses a game until its own player presses confirm. It is closed for them only while another player's ending waits.
constexpr std::uint32_t kHintPressEvery = 20;  // frames between two presses (each is held for 3)

inline bool HintWindowInTheWay(bool endingWaits, bool windowUp) { return endingWaits && windowUp; }

}  // namespace kh2coop::fight_end
