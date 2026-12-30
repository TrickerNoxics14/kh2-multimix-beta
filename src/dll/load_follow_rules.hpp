#pragma once
// Room follow: what a friend does with a host load. No game memory.
//
// Room and programs alone don't tell a reload from "already there": the host can restart its mission with the same
// programs. And a friend's freeze flag can stay set with no scene and no menu. So a load number we have not followed is a
// reload even where we stand, and a freeze that is not the host's own scene is waited out for at most kMaxOwnFreezeWaitMs,
// then the reload goes ahead.
#include <cstdint>

namespace kh2coop::load_follow {

constexpr std::uint32_t kMaxOwnFreezeWaitMs = 4000;

// How long something has gone on without a break, looked at once a frame. Only time in which the game ran counts: after a
// hang of 9 s in a scene's first frames its wait was over at once, and the host's room was loaded on top of that start. A
// menu of ours (`stands`) holds the scene or the freeze up as well.
struct Lasting {
    static constexpr std::uint64_t kLongestFrameMs = 250;
    std::uint64_t seenAt = 0;
    std::uint32_t total = 0;
    std::uint32_t Ms(bool on, std::uint64_t nowMs, bool stands = false) {
        if (!on) {
            *this = Lasting();
            return 0;
        }
        const std::uint64_t step = seenAt != 0 && !stands ? nowMs - seenAt : 0;
        if (total < 0xFFFF0000u) total += static_cast<std::uint32_t>(step < kLongestFrameMs ? step : kLongestFrameMs);
        seenAt = nowMs;
        return total;
    }
};

// A finished mission's Retry / Quit menu opens a frame after FINISH lets go. A room change asked for just before it waits
// behind that menu and never loads once Quit is picked, so a follow waits this moment out. Only this moment: a game that
// holds its own story step (it asked for what comes next, no menu follows) stays frozen until it is moved on, and so does
// one whose freeze never ends.
constexpr std::uint64_t kResultMenuFrames = 10;
constexpr std::uint32_t kLongestFinishMs = 15000;
constexpr bool ResultMenuComing(bool missionFinished, bool stepHeld, bool frozen, std::uint32_t frozenMs, std::uint64_t framesSinceFrozen) {
    if (!missionFinished || stepHeld) return false;
    return frozen ? frozenMs < kLongestFinishMs : framesSinceFrozen < kResultMenuFrames;
}

// The game's scene state (exe+0xB65210): 1 its file loads, 2 loaded and waiting for the fade, 3 it plays, 4 it is over. A
// scene of ours that is only starting is not left for the host's room: a room load then leaves it half alive in the new
// room, frozen for good, and a skip of the host's ends it a moment later anyway. A start that never gets going holds us no
// longer than a freeze does.
constexpr bool SceneStarting(std::int32_t state) { return state == 1 || state == 2; }
constexpr bool SceneStartHolds(std::int32_t state, std::uint32_t startingMs) {
    return SceneStarting(state) && startingMs < kMaxOwnFreezeWaitMs;
}

// A room change that was asked for and whose load has not begun. The game takes it at once, or keeps it in its load task
// (exe+0x9BA928) for as long as a menu is up: the full menu after a boss's scene can stay open for minutes, and a second
// request in the frame it closes makes the game tear the room down twice (a crash at exe+0x39D406).
constexpr std::uint64_t kRequestLifeFrames = 120;
constexpr bool RequestUnderway(bool live, std::uint64_t ageFrames, bool gameStillHoldsIt) {
    return live && (gameStillHoldsIt || ageFrames <= kRequestLifeFrames);
}

// The Dive's Dream weapon pick: each player takes its own, so it can hold a follow (DivePickHold below).
enum class PickHold { Follow = 0, OurPickFirst = 1, HostAtItsPick = 2 };

struct LoadInputs {
    bool sameRoom;           // our world and room are the host's
    bool samePrograms;       // our map/battle/event programs are the host's
    bool hostLoadIsNew;      // this host load's number is not one we already followed
    bool weAreFrozen;        // the entity freeze flag is set in our game
    bool frozenByHostScene;  // the freeze is the host's scene playing here (a Talk scene waiting to start)
    std::uint32_t frozenMs;  // how long the freeze has been set
    PickHold pick = PickHold::Follow;  // DivePickHold for this load
};

// Would this load (programs map, battle, event) move our room's story past the host's? A scene's end jump may name no
// programs (all 0xFFFF): the save picks the next ones, so it is a step too. Unnamed outside a scene is not held, nor once
// the host has left our programs: it has made the step, and the jump takes us after it. weStepped: the programs differ
// because we are the ones ahead (the host is still on programs we left), so the jump would put us two steps ahead.
inline bool StepsAheadOfHost(const std::uint16_t (&want)[3], const std::uint16_t (&ours)[3],
                             const std::uint16_t (&host)[3], bool inScene, bool weStepped = false) {
    if (host[0] == 0xFFFF || host[1] == 0xFFFF || host[2] == 0xFFFF) return false;
    if (want[0] == 0xFFFF && want[1] == 0xFFFF && want[2] == 0xFFFF)
        return inScene && (weStepped || (host[0] == ours[0] && host[1] == ours[1] && host[2] == ours[2]));
    bool changes = false, isHosts = true;
    for (int k = 0; k < 3; ++k) {
        if (want[k] == 0xFFFF) return false;
        changes = changes || want[k] != ours[k];
        isHosts = isHosts && want[k] == host[k];
    }
    return changes && !isHosts;
}

// A held step is not replayed while the host is in the game. If the host has not stepped after this long, we load the
// host's own room and programs: never stuck, never ahead. A host that is away (fight_end_rules.hpp HostAway) holds
// nobody: our own step runs. A host in no world (0xFF) is never a room to load.
constexpr std::uint64_t kHeldStepWaitFrames = 45 * 60;
inline bool HeldStepGivesUp(std::uint64_t heldFrames) { return heldFrames >= kHeldStepWaitFrames; }

enum class HeldStep : std::uint8_t { Wait, RunOwn, LoadHost };
inline HeldStep JudgeHeldStep(bool hostAway, bool hostRoomKnown, std::uint64_t heldFrames) {
    if (hostAway) return HeldStep::RunOwn;
    return hostRoomKnown && HeldStepGivesUp(heldFrames) ? HeldStep::LoadHost : HeldStep::Wait;
}

// A game in a menu, a tutorial window or a story scene cannot make its next step yet.
constexpr bool CannotStep(std::uint8_t menuId, bool tutorialWindow, std::int32_t sceneKind) {
    return menuId != 0xFF || tutorialWindow || sceneKind == 3;
}

// A wait for the host's step counts only time in which the host could have made it: otherwise a paused host's friends load
// its old programs and play the scene again. A silent host's last word does not count, so one that is gone holds nobody.
constexpr std::uint64_t WaitStart(std::uint64_t start, std::uint64_t now, bool hostCannotStep, bool hostHeard) {
    return start != 0 && hostCannotStep && hostHeard ? now : start;
}

enum class Act : std::uint8_t { Reload, Wait, AlreadyThere, Held };

inline Act Decide(const LoadInputs& in) {
    const bool needsLoad = !in.sameRoom || !in.samePrograms || in.hostLoadIsNew;
    if (!needsLoad) return Act::AlreadyThere;
    // Before the freeze: the freeze may be our own pick scene, and Wait ends with that scene being skipped.
    if (in.pick != PickHold::Follow) return Act::Held;
    if (!in.weAreFrozen) return Act::Reload;
    if (in.frozenByHostScene) return Act::Wait;
    return in.frozenMs >= kMaxOwnFreezeWaitMs ? Act::Reload : Act::Wait;
}

// A new host load we could not start (our menu or window is up, we are down, a freeze) stays owed until our game loads a
// room: a Retry reloads the same room and programs, so nothing else shows it once we are free.
struct OwedLoad {
    bool owed = false;
    constexpr void Heard(Act act, bool hostLoadIsNew) {
        owed = owed || (hostLoadIsNew && (act == Act::Reload || act == Act::Wait));
    }
    constexpr void OurRoomLoads() { owed = false; }
};

// A load of the host's while we are still on our way to a room, the same one or the next. A load cannot be changed under way:
// when the host passed through (a skipped scene's next room, the prologue's days load a room twice within 50 ms) ours comes up
// in a story step the host has left, and its scene is nobody's but ours. Such a scene does not hold us from the host's programs. Over with
// our next room load.
struct OvertakenLoad {
    bool heard = false, loading = false, landed = false;
    constexpr void Heard() { *this = {true, false, false}; }
    constexpr void Frame(bool inField) {
        if (inField) landed = loading;  // heard before our own load had begun: that load is still to come
        else if (landed) *this = {};
        else loading = heard;
    }
};

// How long after a pose follow into the host's room a barrier message for that same room counts as the same load. The
// host sends its load message at load start and the pose only after the room is up, so a barrier message arriving later
// than this is a new reload of the room.
constexpr std::uint64_t kPoseFollowGraceMs = 1500;

// The record of what this game last followed: the barrier's load number, and the pose follow (which has no number).
struct FollowRecord {
    bool haveLoad = false;            // a barrier load number was followed
    std::uint16_t loadNumber = 0;     // ... this one
    bool havePose = false;            // a pose follow happened
    std::uint8_t poseWorld = 0, poseRoom = 0;
    std::uint64_t poseAtMs = 0;
};

// Is the host's load `hostLoad` (into world/room) one we have not followed yet? A repeat of the last followed number is
// not new; a barrier message for the room a pose follow just loaded is the same load (late barrier after pose follow).
inline bool HostLoadIsNew(const FollowRecord& rec, std::uint16_t hostLoad, std::uint8_t world, std::uint8_t room,
                          std::uint64_t nowMs) {
    if (rec.haveLoad && rec.loadNumber == hostLoad) return false;
    if (rec.havePose && rec.poseWorld == world && rec.poseRoom == room && nowMs - rec.poseAtMs < kPoseFollowGraceMs)
        return false;
    return true;
}

// A move of our own game that the door lock turned down, done later if the host goes there or skips. It is forgotten
// once it no longer fits what we are doing; a refused cutscene end keeps us frozen where we asked, so that one stays.
constexpr std::uint64_t kRefusedLifeFrames = 180;
inline bool RefusalStillFits(bool inHomeRoom, std::uint64_t ageFrames, bool frozen) {
    return inHomeRoom && (frozen || ageFrames <= kRefusedLifeFrames);
}

// The Dive to the Heart (world 2, rooms 0x20-0x22). Each player picks its own Dream weapon on 02/20's map program 1:
// the questions, the scene and the message there are that player's alone.
constexpr bool InDive(std::uint8_t world, std::uint8_t room) { return world == 2 && room >= 0x20 && room <= 0x22; }
constexpr bool AtWeaponChoice(std::uint8_t world, std::uint8_t room, std::uint16_t map) { return world == 2 && room == 0x20 && map == 1; }

struct PickSpot {
    std::uint8_t world, room;
    std::uint16_t map;
    bool picked;  // our own save has the pick
};
constexpr PickHold DivePickHold(const PickSpot& us, std::uint8_t hostWorld, std::uint8_t hostRoom, std::uint16_t hostMap) {
    const bool weHaveWeapons = AtWeaponChoice(us.world, us.room, us.map);
    // Wherever the host went: Skip the Prologue takes it out of the Dive the moment it has its own weapon.
    if (weHaveWeapons && !us.picked) return PickHold::OurPickFirst;
    if (!InDive(hostWorld, hostRoom) || !InDive(us.world, us.room)) return PickHold::Follow;
    const bool hostHasWeapons = AtWeaponChoice(hostWorld, hostRoom, hostMap);
    if (hostHasWeapons && !weHaveWeapons && us.picked) return PickHold::HostAtItsPick;
    return PickHold::Follow;
}

// The Dive's steps a friend's own game may take ahead of the host: its pick (at the weapons), and what follows while the
// host is still at its own. Every later step there is the host's like anywhere else.
constexpr bool OwnPickStep(const PickSpot& us, std::uint8_t hostWorld, std::uint8_t hostRoom, std::uint16_t hostMap) {
    return AtWeaponChoice(us.world, us.room, us.map) ||
           DivePickHold(us, hostWorld, hostRoom, hostMap) == PickHold::HostAtItsPick;
}

// A friend's hold on a silent host. Silence only ends a hold that has already run this long (so Ready went out many
// times): a host hitch during the load must not stop the friend from reporting Ready, or the host waits out its limit.
constexpr std::uint64_t kHostSilenceMs = 1500;
inline bool SilentHostEndsHold(bool holding, std::uint64_t silentMs, std::uint64_t waitedMs) {
    return holding && silentMs > kHostSilenceMs && waitedMs > kHostSilenceMs;
}

// Did another Sora come into our room? One late pose looks like leaving, so only a long absence counts
// (lastPresentMs 0 = not seen since our room loaded).
constexpr std::uint64_t kPartnerGoneMs = 5000;
inline bool PartnerCameIn(bool present, std::uint64_t lastPresentMs, std::uint64_t nowMs) {
    return present && (lastPresentMs == 0 || nowMs - lastPresentMs > kPartnerGoneMs);
}

}  // namespace kh2coop::load_follow
