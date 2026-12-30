#pragma once
// Story sync: the pure rules for when a flag the host has may be added to a friend's game, how fast the host
// announces a change, and how long the follow reload waits for a Talk scene. No game memory.
//
// The game's flag setter (exe+0x39AFC0) writes only the SAVE (the flag bitset exe+0x9AB540,
// the room programs into save +0x10 = exe+0x9A98C0, journal, state and notice tables 0x9A9xxx-0x9ADxxx). It never writes the
// live room programs (exe+0x717008) or the room's signal table (exe+0x2AE6ED0), so kSetterKeepsLiveRoom is true.
#include <cstdint>

namespace kh2coop::story_rules {

constexpr bool kSetterKeepsLiveRoom = true;  // see the header comment

constexpr std::uint32_t kSettleFastMs = 3000;   // same room, nothing running, quiet for kQuietGraceMs
constexpr std::uint32_t kSettleSlowMs = 15000;  // every other case
constexpr std::uint32_t kQuietGraceMs = 1500;   // since the last scene end or room load
constexpr std::uint32_t kHeartbeatMs = 1000;    // the host's digest while nothing changes
constexpr std::uint32_t kChangeGapMs = 50;      // the host's digest on a change: at most this often
constexpr std::uint32_t kAskGapMs = 1000;       // a friend asks for the flags at most this often
constexpr std::uint32_t kAnswerGapMs = 250;     // the host answers one friend's ask at most this often
constexpr std::uint32_t kTalkHoldCapMs = 5000;  // the follow reload waits for a pending Talk scene at most this long

struct SettleInput {
    bool inHostRoom;           // RoomFollowWithHost()
    bool sceneBusy;            // a directive, permit, event object or running signal is live
    std::uint32_t msSinceSceneEnd;  // since the last scene end, room load or other busy moment
    bool setterKeepsPrograms;  // see kSetterKeepsLiveRoom
};

constexpr std::uint32_t SettleMs(const SettleInput& in) {
    return in.inHostRoom && !in.sceneBusy && in.msSinceSceneEnd >= kQuietGraceMs && in.setterKeepsPrograms
               ? kSettleFastMs
               : kSettleSlowMs;
}

// A flag first seen missing at `since` (0 = not missing) is due once `settle` ms have passed (wrap-safe).
constexpr bool FlagDue(std::uint32_t now, std::uint32_t since, std::uint32_t settle) {
    return since != 0 && static_cast<std::uint32_t>(now - since) >= settle;
}

// Milliseconds since the last busy moment; 0 as lastBusy means there was none yet.
constexpr std::uint32_t QuietMs(std::uint32_t now, std::uint32_t lastBusy) {
    return lastBusy == 0 ? 0xFFFFFFFFu : static_cast<std::uint32_t>(now - lastBusy);
}

// The host sends its digest when its flags changed (after kChangeGapMs) and as a heartbeat every kHeartbeatMs.
constexpr bool DigestDue(bool changed, std::uint32_t sinceLastSendMs) {
    return changed ? sinceLastSendMs >= kChangeGapMs : sinceLastSendMs >= kHeartbeatMs;
}

// The follow reload (loading the host's programs) holds back while a Talk scene is pending, for at most kTalkHoldCapMs.
constexpr bool TalkHold(bool pending, std::uint32_t heldMs) { return pending && heldMs < kTalkHoldCapMs; }

// A friend's game takes no scene order from the host (FIRE, Talk, END) while its room loads: the load would drop it, so it
// waits for a later copy. A cancel ("the host's scene ended") never waits.
constexpr bool HostOrderWaits(bool roomLoading, bool cancel) { return roomLoading && !cancel; }

// An order stays marked as seen only if it was not dropped unused: else the host's next copy brings it back.
constexpr bool StillSeen(bool seen, bool droppedUnused) { return seen && !droppedUnused; }

// "A command was carried out" (signal 31, the command's id) comes from every player's frame, and all players of a game read
// one command menu: with friends' copies here, one press of ours says it two or three times in the same frame. The room's
// scripts were made for once (a second "show the score" draws the record over it).
class CommandWord {
public:
    static constexpr int kSignal = 31;
    // Every signal comes through here. true = this press was already told in this frame: leave it out.
    bool Again(int signal, int command, std::uint64_t frame) {
        if (signal != kSignal) return false;
        const bool again = told_ && command == command_ && frame == frame_;
        told_ = true;
        command_ = command;
        frame_ = frame;
        return again;
    }

private:
    bool told_ = false;
    int command_ = 0;
    std::uint64_t frame_ = 0;
};

// A note about a scene or ending holds for one run of the room: a Retry reloads the same room and programs, and can pass
// between two of our frames. roomChanges = RoomFollowRoomChanges() when the note was made.
constexpr bool SameRun(bool live, std::uint32_t roomChangesThen, std::uint32_t roomChangesNow) {
    return live && roomChangesThen == roomChangesNow;
}

// The clock of a granted or ordered scene: it stands while the tutorial window pauses the game, which then can't start it.
constexpr std::uint64_t PermitStamp(std::uint64_t stamp, std::uint64_t now, bool paused) { return paused ? now : stamp; }


// The host's answer when a friend asks for a walk-in box. ranHere: the host ran it in this run of the room; noted: it is
// still the box the host announces; stillPlays: a scene is playing in the host's game. Again: the friend plays it too (it
// is mid-scene or only just missed it). Behind: the host has it behind it, and the friend's box lets go.
enum class WalkInAsk : std::uint8_t { Run, Again, Behind };
constexpr WalkInAsk JudgeWalkInAsk(bool ranHere, bool noted, bool stillPlays, std::uint64_t framesSinceRan,
                                   std::uint64_t catchUpFrames) {
    if (!ranHere) return WalkInAsk::Run;
    return noted && (stillPlays || framesSinceRan <= catchUpFrames) ? WalkInAsk::Again : WalkInAsk::Behind;
}

}  // namespace kh2coop::story_rules
