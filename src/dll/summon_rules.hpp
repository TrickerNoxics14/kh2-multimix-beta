// Summons lane (B1, B2, B4): the pure rules of a friend's summon stand-in waiting for its files. No game access;
// tools/test_summon_rules.cpp runs them (tools/test_summon_rules.cpp).
#pragma once

#include <cstdint>

namespace kh2coop::summon {

// A friend's summon stand-in stays while WE wear a Drive Form (KH2COOP_SUMMON_KEEP_IN_DRIVE, on by default; =0 drops it).
constexpr int kKeepInDriveDefault = 1;

// A stand-in's file ask that ran out of its allowed wait (Late) is a wait, not a latch. The ask itself is never
// repeated as a fresh one (a second ObjectPreload on files the game is still reading crashes): the files are polled every
// frame and the stand-in is built the frame they are loaded. Every kLateRecheckMs the ordinary (not fresh) ask is looked
// at again, so a request that the game finished or dropped is asked for through the usual gates. The wait ends with the
// summon.
constexpr unsigned long long kLateRecheckMs = 3000;

struct LateWait {
    std::uint32_t obj = 0;               // the summon object whose files are late (0: nothing late)
    unsigned long long retryAt = 0;      // next not-fresh look at the ask, tick in ms
};

enum class LateAct { Idle, Hold, Recheck, Build, Clear };

inline void LateEnter(LateWait& w, std::uint32_t obj, unsigned long long now) {
    w.obj = obj;
    w.retryAt = now + kLateRecheckMs;
}

// One look per frame. want: the object the summon wants now (0: the summon ended). filesLoaded: the game's check for it.
inline LateAct LateStep(LateWait& w, std::uint32_t want, bool filesLoaded, unsigned long long now) {
    if (w.obj == 0) return LateAct::Idle;
    if (want != w.obj) {  // the summon ended or is another one: the wait belongs to the old one
        w = LateWait {};
        return LateAct::Clear;
    }
    if (filesLoaded) {
        w = LateWait {};
        return LateAct::Build;
    }
    if (now >= w.retryAt) {
        w.retryAt = now + kLateRecheckMs;
        return LateAct::Recheck;
    }
    return LateAct::Hold;
}

// Whether the next ask for `want` may be a fresh one (DropPendingLoads + a new preload): only for a new stand-in whose
// files were not asked for yet, never while they are loading or late.
inline bool AskFresh(const LateWait& w, std::uint32_t loadingObj, std::uint32_t want) {
    return loadingObj != want && w.obj != want;
}

// B1: which of FormLookFreeLimitAreaForStandIn's gates refuses (same order as that function).
enum class AreaGate { None = 0, LoaderBusy, ModGateClosed, LimitRunning, DriveForm, LimitEligible, NothingHeld };

// eligibleLimits < 0: the Limit table could not be read (counts as eligible: the function would refuse).
inline AreaGate RefusedGate(bool loaderBusy, bool modGateOpen, bool limitRunning, unsigned driveForm, int eligibleLimits,
    unsigned long long heldBytes) {
    if (loaderBusy) return AreaGate::LoaderBusy;
    if (!modGateOpen) return AreaGate::ModGateClosed;
    if (limitRunning) return AreaGate::LimitRunning;
    if (driveForm != 0) return AreaGate::DriveForm;
    if (eligibleLimits != 0) return AreaGate::LimitEligible;
    if (heldBytes == 0) return AreaGate::NothingHeld;
    return AreaGate::None;
}

inline const char* AreaGateName(AreaGate g) {
    switch (g) {
        case AreaGate::LoaderBusy: return "the loader is busy";
        case AreaGate::ModGateClosed: return "the mod load gate is closed";
        case AreaGate::LimitRunning: return "a Limit is running";
        case AreaGate::DriveForm: return "our Sora is in a Drive Form";
        case AreaGate::LimitEligible: return "a Limit record is eligible (the game's own reload would free the area)";
        case AreaGate::NothingHeld: return "the area holds nothing (nothing to free)";
        default: return "none: the area would be freed";
    }
}

// The one settle time after our own Drive Form, our summon or a drop of the Drive area: the layout and the reloads of
// the files settle first (summon_sync.cpp DriveAreaOurs / kAfterAreaDropMs, spawn_sync.cpp kOwnFormSettleMs).
constexpr unsigned long long kFormSettleMs = 1500;

// How long a stand-in was held back for our Drive Form (one episode: from the first held frame to the frame it is let
// through or its summon ended), so a log shows a miss as "held" and not as "no actor". Tick 0 is a valid time.
struct HoldTally {
    bool active = false;
    unsigned long long since = 0;
    unsigned long long totalMs = 0;
    unsigned episodes = 0;
};

inline void HoldBegin(HoldTally& t, unsigned long long now) {
    if (t.active) return;
    t.active = true;
    t.since = now;
    ++t.episodes;
}

// Ends the episode: the milliseconds it lasted (0 when none was open).
inline unsigned long long HoldEnd(HoldTally& t, unsigned long long now) {
    if (!t.active) return 0;
    t.active = false;
    const unsigned long long ms = now >= t.since ? now - t.since : 0;
    t.totalMs += ms;
    return ms;
}

// The game's file layout (exe+0x39D590) frees list entries past the 128th, and entries of group >= 10000 sit at the
// tail, so a stand-in's files are cut first. The margin is how many entries are left before that cut; a stand-in needs its
// 3 files (+0x920 / +0x928 / +0x930) below it, with a few entries to spare.
constexpr unsigned kListCut = 128;
constexpr unsigned kCutSpare = 8;  // 120 = 128 - 8: the 3 files of the stand-in and a margin for a Drive Form's reload

inline int CutMargin(unsigned entries) { return static_cast<int>(kListCut) - static_cast<int>(entries); }

inline bool CutGuardOk(unsigned entries, unsigned extra = 3) { return entries + extra <= kListCut - kCutSpare; }

// KH2COOP_SUMMON_KEEP_IN_DRIVE: a friend's summon stand-in is kept through our own Drive Form and held only through
// the form's transitions. Time since an event that never happened = kNeverMs.
constexpr unsigned long long kNeverMs = ~0ull;
constexpr unsigned long long kRiseHoldMs = 2500;  // from the form byte rising: the start's drop(5000) comes ~0.5 s later, then 1.5 s settle

enum class FormHold { None = 0, Transition, InForm };

// What the stand-in does about our Sora's Drive Form. keep off = today's rule (the whole form and kFormSettleMs after it is
// InForm: the stand-in is taken away and not built). keep on: only a transition holds (Transition: the same take-away and
// wait): kRiseHoldMs from the byte rising, kFormSettleMs after it falling to 0, kFormSettleMs after any drop of the
// Drive area (SummonSyncAreaDropping); otherwise None (the stand-in stands). A look ask is not here: LookAskAction.
inline FormHold HoldForForm(unsigned form, unsigned long long msSinceRise, unsigned long long msSinceEnd,
    unsigned long long msSinceAreaDrop, bool keep) {
    if (!keep) {
        if (form != 0) return FormHold::InForm;
        return msSinceEnd < kFormSettleMs ? FormHold::InForm : FormHold::None;
    }
    if (form != 0) {
        if (msSinceRise < kRiseHoldMs) return FormHold::Transition;
        if (msSinceAreaDrop < kFormSettleMs) return FormHold::Transition;
        return FormHold::None;
    }
    return msSinceEnd < kFormSettleMs ? FormHold::Transition : FormHold::None;
}

// A copy's Drive look (group 5050 / 5060) or its second Keyblade is asked for while our Sora is in a Drive Form. The game
// inserts a new file after the last entry whose group is <= its own (exe+0x39DD70), so a stand-in whose files sit at a
// group above the ask has them moved (the old crash exe+0x1A7B9A): it goes first. One at the type's own group (5000..5002)
// is not moved; new stand-ins wait the settle window only (no flicker of a stand-in nothing touches).
enum class LookAskAct { Nothing = 0, WaitBuild, TakeAwayFirst };

inline LookAskAct LookAskAction(bool keep, bool inForm, int standGroupMax, int askGroup) {
    if (!keep || !inForm) return LookAskAct::Nothing;
    return standGroupMax > askGroup ? LookAskAct::TakeAwayFirst : LookAskAct::WaitBuild;
}

// The group a stand-in's files are asked in, from the highest group of any file IN USE below 10000 (-1 = none). 5000 = the
// type's own group (the game's ask with group -1: stage A, always preferred). Above it only when a file in the Drive area is
// in use above 5000 (Final Form's 5001+): the next group with `kChildGroupMargin` to spare below 5100 (ObjectPreload's
// children recurse, so +3 is not a proven bound). 0 = refuse (a file in use above the area blocks every stand-in group
// anyway: spawn_sync.cpp BlockingFile). Stage B only: stage A asks with -1 and logs this number.
constexpr int kAreaFirstGroup = 5000;
constexpr int kAreaLastGroup = 5099;
constexpr int kChildGroupMargin = 8;
inline int StandInGroup(int maxInUseGroup) {
    if (maxInUseGroup <= kAreaFirstGroup) return kAreaFirstGroup;
    if (maxInUseGroup > kAreaLastGroup) return 0;
    const int first = maxInUseGroup + 1;
    return first + kChildGroupMargin > kAreaLastGroup ? 0 : first;
}

// The pure form of spawn_sync.cpp BlockingFile's per-file test. A load whose floor is `floor` moves every in-use file
// above it (group < 10000). A look group's file (lookGroup) is free to move (a look copy repairs itself) UNLESS one of our
// own actors holds it (ownHolds): our Drive body can wear a file the friend's look loaded there (the loader shares by
// name), and a move under it leaves the body's model pointer (+0xA88) stale (crash at exe+0x1A86C5).
inline bool LoadBlockedByFile(int floor, int group, unsigned users, bool lookGroup, bool ownHolds) {
    return users != 0 && group > floor && group < 10000 && (!lookGroup || ownHolds);
}

// The own-hold wait has no give-up (a give-up recreates the crash): one diag line after 30 s shows a stuck wait.
inline bool PinWaitDiagDue(unsigned long long waitedMs, bool alreadyLogged) { return !alreadyLogged && waitedMs >= 30000; }

// Which group a friend's stand-in is asked in. -1 = the game's own ask (the type's group, 5000; always when `on` is
// off, when our Sora is not in a Drive Form, or when KEEP_IN_DRIVE is off: then no stand-in is built in a form at all).
// With the stand-in kept in our Drive Form: the group above every file in use (StandInGroup), or 0 = refuse (a file in use
// sits above the area: its own block reason, logged).
inline int StandInAskGroup(bool on, bool keep, bool inForm, int maxInUseGroup) {
    if (!on || !keep || !inForm) return -1;
    return StandInGroup(maxInUseGroup);
}

// The floor BlockingFile tests a stand-in's load against: the explicit ask group, else the type's own floor.
inline int StandInFloor(int askGroup, int typeFloor) {
    return askGroup > 0 ? askGroup : typeFloor;
}

// B4: one player notice per summon and kind. `noticed` holds (object, kind) pairs as bits; it is zeroed at the summon end.
enum class NoticeKind : unsigned { FileSpace = 0, DriveForm = 1 };

inline bool NoticeDue(unsigned long long& noticed, std::uint32_t obj, NoticeKind kind) {
    const unsigned bit = static_cast<unsigned>(kind);
    const unsigned long long forObj = noticed >> 2;
    if (noticed != 0 && forObj != obj) noticed = 0;  // another summon object: its notices start afresh
    if (noticed & (1ull << bit)) return false;
    noticed = (static_cast<unsigned long long>(obj) << 2) | (noticed & 3ull) | (1ull << bit);
    return true;
}

// C1: the sender's reason a live summon sends no actor (count 0). Run5 16:06:54: player 3's summon was out for 85 s with
// no actor in any packet; both friends logged only "heard" and nothing else, so nothing said which gate it was.
enum class SendWhy { Sent = 0, SlotEmpty, NotOnChain, PoseFailed, NotSummonObject };

inline SendWhy SendReason(bool slotSet, bool onChain, bool poseOk, bool isSummonObject) {
    if (!slotSet) return SendWhy::SlotEmpty;
    if (!onChain) return SendWhy::NotOnChain;
    if (!poseOk) return SendWhy::PoseFailed;
    if (!isSummonObject) return SendWhy::NotSummonObject;
    return SendWhy::Sent;
}

inline const char* SendWhyName(SendWhy w) {
    switch (w) {
        case SendWhy::SlotEmpty: return "its slot holds no actor";
        case SendWhy::NotOnChain: return "its slot's actor is not on the game's actor chain";
        case SendWhy::PoseFailed: return "its pose could not be read";
        case SendWhy::NotSummonObject: return "its object is not listed as a summon (yet)";
        default: return "sent";
    }
}

constexpr unsigned long long kNoActorNoticeMs = 1500;  // a summon out this long with no actor to send is told once

inline bool NoActorNoticeDue(unsigned long long msWithoutActor, bool alreadyNoticed) {
    return !alreadyNoticed && msWithoutActor >= kNoActorNoticeMs;
}

// C2/C3: why a heard summon makes no stand-in right now. FrameBlock = before any file ask (per remote player); the rest are
// the waits inside the stand-in's own build path. Every one is logged once when it starts (BlockLogDue), so no path that
// leaves a heard summon without a stand-in is silent.
enum class Block {
    None = 0, Silent, Leaving, OtherRoom, BehindMenu, NoActor,           // frame level
    LatchedFailure, QueuedBuild, LateWait, NoModelWait, AreaWait, RoomWait, FilesNotSent, NoStandInGroup,  // stand-in level
    SpawnRoomNotReady, SpawnRoomChanged, SpawnDriveArea, SpawnFilesGone  // the spawn step drops a queued build
};

// A sender at 3-11 fps stalls 2-3 s between packets; a fixed 1 s silence rule would take its stand-in away every
// stall. The limit follows the sender's own recent packet gap: 3 x the gap, at least 1 s, at most 4 s.
constexpr unsigned long long kSilenceMinMs = 1000;
constexpr unsigned long long kSilenceMaxMs = 4000;
inline unsigned long long SilenceLimitMs(unsigned long long recentGapMs, bool adaptive) {
    if (!adaptive) return kSilenceMinMs;
    const unsigned long long want = recentGapMs * 3;
    return want < kSilenceMinMs ? kSilenceMinMs : (want > kSilenceMaxMs ? kSilenceMaxMs : want);
}
// The sender's recent gap after one more packet: widens at once, decays by a quarter of the difference; a gap longer than
// the cap is a real silence (the summon restarted), not a slow sender: reset.
inline unsigned long long NextGapMs(unsigned long long prev, unsigned long long gap) {
    if (gap > 2 * kSilenceMaxMs) return 0;
    if (gap >= prev) return gap;
    return prev - (prev - gap) / 4;
}

// (No menu parameter: SummonSyncFrame returns early behind a menu and logs Block::BehindMenu itself, before this runs.)
inline Block FrameBlock(bool heard, unsigned long long sinceHeardMs, unsigned phase, bool sameRoom, unsigned count,
    unsigned long long silenceLimitMs = kSilenceMinMs) {
    if (!heard || phase == 0) return Block::None;
    if (phase == 3) return Block::Leaving;  // (a leaving summon whose packets stopped is a normal end, not silence)
    if (sinceHeardMs >= silenceLimitMs) return Block::Silent;
    if (!sameRoom) return Block::OtherRoom;
    if (count == 0) return Block::NoActor;
    return Block::None;
}

inline const char* BlockName(Block b) {
    switch (b) {
        case Block::Silent: return "no packet from its player for a second";
        case Block::Leaving: return "the summon is leaving (one that stands here leaves with it)";
        case Block::OtherRoom: return "it is in another room than ours";
        case Block::BehindMenu: return "our menu is open";
        case Block::NoActor: return "its packets carry no actor yet (the summoner's game has not made one, or could not send it)";
        case Block::LatchedFailure: return "a failed build is latched for this summon (factory, model or loader)";
        case Block::QueuedBuild: return "its build is queued for the next spawn step";
        case Block::LateWait: return "its files are late: polled every frame";
        case Block::NoModelWait: return "it was built without a model a moment ago: made again soon";
        case Block::AreaWait: return "the Drive area was dropped a moment ago: made again soon";
        case Block::RoomWait: return "no room for its files under the file heap's floor";
        case Block::FilesNotSent: return "its files' ask went nowhere yet (the loader gate): asked again";
        case Block::NoStandInGroup: return "no file group is free above the Drive files in use: not asked for";
        case Block::SpawnRoomNotReady: return "the queued build was dropped: our room is not ready";
        case Block::SpawnRoomChanged: return "the queued build was dropped: our room changed since it was queued";
        case Block::SpawnDriveArea: return "the queued build was dropped: our Sora's Drive Form holds the Drive area";
        case Block::SpawnFilesGone: return "the queued build was dropped: its files are no longer in place";
        default: return "none";
    }
}

// The spawn step's check of a queued build, split into its four reasons (in this order).
inline Block SpawnDropReason(bool roomReady, bool sameRoomAsQueued, bool driveAreaOurs, bool filesMissing) {
    if (!roomReady) return Block::SpawnRoomNotReady;
    if (!sameRoomAsQueued) return Block::SpawnRoomChanged;
    if (driveAreaOurs) return Block::SpawnDriveArea;
    if (filesMissing) return Block::SpawnFilesGone;
    return Block::None;
}

// Our own summon in state 2/3 that has sent no actor for kStuckNoActorMs is reported every kStuckNoActorMs, at most
// kStuckNoActorReports times. Detection only: no safe sender-side repair is known (possibly the arrival drop(5000) took the
// summon's files).
constexpr unsigned long long kStuckNoActorMs = 10000;
constexpr unsigned kStuckNoActorReports = 12;
inline bool StuckNoActorDue(unsigned state, unsigned count, unsigned long long msWithoutActor,
    unsigned long long msSinceLastReport, unsigned reports) {
    if (state != 2 && state != 3) return false;
    if (count != 0 || reports >= kStuckNoActorReports) return false;
    if (reports == 0) return msWithoutActor >= kStuckNoActorMs;
    return msSinceLastReport >= kStuckNoActorMs;
}

// True when `now` is a new block to log. None clears the memory (so the same block after a clean spell logs again).
inline bool BlockLogDue(Block& last, Block now) {
    if (now == Block::None) {
        last = Block::None;
        return false;
    }
    if (now == last) return false;
    last = now;
    return true;
}

}  // namespace kh2coop::summon
