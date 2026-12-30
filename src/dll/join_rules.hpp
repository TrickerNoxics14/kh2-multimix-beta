#pragma once
// A friend joining a host that already plays: what its game does with the copy it was sent (tools/test_join_rules.cpp).
// No game memory.
#include <cstdint>

namespace kh2coop::join {

// A live copy loads the friend into the host's room, so never while the host is busy. It is not held on to either: that
// ran into the load's time limit and left the friend a stale copy to load by hand. AskAgain gets a fresh one when calm.
enum class CopyStep { Load, WaitForWord, AskAgain };
constexpr std::uint64_t kHostWordMs = 3000;  // a host that sends no status does not hold the load

constexpr CopyStep OnCopyReady(bool late, bool hostBusy, bool wordSinceCopy, std::uint64_t waitedMs) {
    if (!late) return CopyStep::Load;
    if (hostBusy) return CopyStep::AskAgain;
    return wordSinceCopy || waitedMs >= kHostWordMs ? CopyStep::Load : CopyStep::WaitForWord;
}

// A save read of the host's that is a load: a slot picked in the list (the list also reads every save for its previews),
// at the title or in the Load list of its Game Over.
constexpr bool ReadIsHostLoad(bool onTitle, bool gameOverLoadList, bool slotPicked) {
    return (onTitle || gameOverLoadList) && slotPicked;
}

// The host loaded a save or started a new game (the load number of own_rules.hpp) while we still play the one before:
// our game goes to its title and joins again. 0: unknown (our game is our own), never acted on. It has to hold a while,
// as our own number is taken over while the new load comes up.
constexpr std::uint64_t kOldGameMs = 3000;
constexpr bool OldGame(std::uint32_t hostLoad, std::uint32_t ourLoad, bool hostInGame, bool weInGame) {
    return hostInGame && weInGame && hostLoad && ourLoad && hostLoad != ourLoad;
}

// The host took the game's own NEW GAME or LOAD and left its title: it plays without the party until it is back there.
// Its packets still arrive, but a friend's link no longer counts them, so it ends as with a host who left.
constexpr bool HostPlaysAlone(bool tookOwnRow, bool onTitle) { return tookOwnRow && !onTitle; }

// The host's game can read a slot twice for one load: the number stays until the host has played it. 0 (a new game) is
// always new.
constexpr bool SameHostLoad(std::uint32_t save, std::uint32_t loadedSave, bool played) {
    return save && save == loadedSave && !played;
}

// A late copy of ours that did not load (filing, checksum, the load itself) is asked for again: this many copies at
// most, and only from the title. A copy given up because the host was busy does not count.
constexpr int kLateTries = 3;
enum class LateStep { AskAgain, GiveUp };
// declined: the player closed the lobby while the copy was on its way: no second one.
constexpr LateStep AfterLateFailure(int triesSoFar, bool onTitle, bool declined) {
    return onTitle && !declined && triesSoFar + 1 < kLateTries ? LateStep::AskAgain : LateStep::GiveUp;
}

// The automatic load closes the party lobby; when it fails at the title the lobby comes back once, so the player sees
// what is waited for. A copy that failed under an open lobby closed nothing, and one that loads owes nothing.
struct LobbyReturn {
    bool closed = false, due = false;
    void OnLoadStarts(bool lobbyUp) { closed = lobbyUp || due; due = false; }
    void OnLoadFails(bool onTitle) { due = due || (closed && onTitle); closed = false; }
    void Clear() { closed = due = false; }
    bool Take() { const bool now = due; due = false; return now; }
};

// A press on Join the Leader is kept while the host is there but not ready: loading or flying. Its title has no game.
constexpr bool KeepAsk(bool leaderHeardLately, bool leaderAlone, bool leaderAtTitle) {
    return leaderHeardLately && !leaderAlone && !leaderAtTitle;
}

// A friend who has just connected asks to join by itself once the leader plays (not alone, not at its title). Not one
// who closed the lobby, or has been in a game since it took its role and so left on purpose: that one presses Join the
// Leader. gaveUp: its copies kept failing, and asking again would loop.
struct AutoAsk {
    bool lobbyWasOpened, declined, beenInFieldThisRole, saveUsable, loadRunning, leaderHeard, leaderPlaying, gaveUp;
};
constexpr bool ShouldAutoAsk(const AutoAsk& a) {
    return a.lobbyWasOpened && a.leaderHeard && a.leaderPlaying && !a.declined && !a.beenInFieldThisRole &&
           !a.saveUsable && !a.loadRunning && !a.gaveUp;
}
// NEW GAME on a friend's title. The leader at its title starts the party's game; one that plays (loading and flying too)
// is joined, as with Join the Leader. Our own new game only when the leader plays alone or is gone.
enum class FriendNewGame { Own, WaitForLeader, Join };
constexpr FriendNewGame OnFriendNewGame(bool leaderHeardLately, bool leaderAlone, bool leaderAtTitle) {
    if (!leaderHeardLately || leaderAlone) return FriendNewGame::Own;
    return leaderAtTitle ? FriendNewGame::WaitForLeader : FriendNewGame::Join;
}
// A confirm on a friend's title while the leader's save is on its way or loads by itself (busy): it would open another
// screen over that load. Only the walk's own confirm goes through, on the row it went to (walkRow, -1: it presses none).
constexpr bool HoldTitleConfirm(bool busy, int walkRow, int row) { return busy && row != walkRow; }

// The party's save list can stay open after its copy was given up (the title walk). Confirming that entry would load the
// old room with the host's character and gear, so confirm is held back while it shows; backing out stays possible. Only
// at the title: in the field the save point's menus use the same list. A copy that was picked and loads is not dropped.
constexpr bool StaleList(bool onTitle, bool loadPicked, bool partyListOpen, bool copyUsable) {
    return onTitle && !loadPicked && partyListOpen && !copyUsable;
}

// What the host tells a friend that waits while the host is neither at its title nor in the field (the join status
// codes of party_save.cpp): 1 loading, 8 World Map or Gummi flight. 0: nothing to say here.
constexpr std::uint8_t AwayStatus(bool onTitle, bool loading, bool inGame, bool alone) {
    if (onTitle || inGame || alone) return 0;
    return loading ? 1 : 8;
}

// The players to say "left" about (a bit per player id): gone from the mask, not us, never the host (the lost link has
// its own screen). Nobody when we are out of the party ourselves.
constexpr std::uint8_t LeftMask(std::uint8_t oldMask, std::uint8_t newMask, unsigned selfId) {
    if (!((newMask >> selfId) & 1u)) return 0;
    return static_cast<std::uint8_t>(oldMask & ~newMask & ~(1u << selfId) & ~1u);
}

// A friend this quiet has left (avatar_link.cpp's kMemberSilentMs). One that comes back after it outside a game starts
// anew: what we held for its old game (a transfer, a wait) goes. One that was only busy loading comes back playing.
constexpr std::uint64_t kMemberGoneMs = 10000;
constexpr bool ReturnedAfterSilence(bool heardBefore, std::uint64_t silentMs, bool nowPlaying) {
    return heardBefore && silentMs > kMemberGoneMs && !nowPlaying;
}

// The clock of the fight wait (0: not running). Our own notice window reads as a menu and leaves it running.
constexpr std::uint64_t FightClock(std::uint64_t since, std::uint64_t now, bool inFight, bool ourNoticeUp) {
    if (inFight) return since ? since : now;
    return ourNoticeUp ? since : 0;
}

}  // namespace kh2coop::join
