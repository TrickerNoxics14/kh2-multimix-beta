// May our Sora's Limit start run now? (pure rules, no game).
// The game's Limit start (exe+0x3D8B40 -> 0x3D7FA0 -> 0x3D96D0 -> OpenLimitFile exe+0x39CC40) looks the Limit's file up
// (FindFile exe+0x39E1E0, name from exe+0x3E80E0, group -1) and copies from the entry with no null check: a file that is
// not in the file list (a room entry drops group 5000; the loader exe+0x3E7650 is idle while a cutscene runs) makes the
// copy read address 4. The game's menu never gets there: its Limit page greys a row whose file is not loaded
// (exe+0x3E7E10, row +5 = 5). Mod callers (the debug pick, the Riku player's Session request) skip the menu, so they ask
// these rules.
#pragma once

namespace kh2coop::limit_pick {

enum class Refusal { None, FileMissing, RowGreyed, PageGreyed };

struct PickFacts {
    bool rowFound;   // exe+0x3E7800(command) gave a row (the Limit is ready: partners present, ability learned)
    bool fileFound;  // FindFile(name, -1) != 0: the exact fault condition
    bool pageOpen;   // exe+0x3E75D0: the page does not grey every Limit (battle state, no Limit running, MP gate not included)
    bool rowReady;   // exe+0x3E7E10(row): the file is loaded and idle (state 2), the partners are alive
};

// A row that names no ability (row +0x2A = 0: Limit Form's Ragnarok, 0x2AB) is played from our Sora's own moves and effects.
// The game's start (exe+0x3D7FA0) asks exe+0x3E82B0 for that and then opens no file, its loader (exe+0x3E7650) skips such a
// row, and it is no row of the Limit page. So its file is never in the list, and that is no reason to refuse it.
inline bool OpensAFile(unsigned ability) { return ability != 0; }

// level 0 = off, 1 = the fault condition only, 2 (default) = plus the game's row gate, 3 = plus the page gate.
inline Refusal Decide(const PickFacts& f, int level) {
    if (level <= 0 || !f.rowFound) return Refusal::None;
    if (!f.fileFound) return Refusal::FileMissing;
    if (level >= 2 && !f.rowReady) return Refusal::RowGreyed;
    if (level >= 3 && !f.pageOpen) return Refusal::PageGreyed;
    return Refusal::None;
}

// The guard in front of the game's Limit start itself (HookLimitStart, the Session request): only the file test.
inline Refusal DecideStart(bool fileFound, bool rowFound, int level = 1) {
    if (level <= 0 || !rowFound) return Refusal::None;
    return fileFound ? Refusal::None : Refusal::FileMissing;
}

// May the debug pick use "our Sora" (exe+0x2A171C8) now? A boss-end story scene frees the field Sora; the global then
// points into freed memory, the pick's `!menu || !row` guard passes and the game's SetRequest writes through menu+8
// (fault exe+0x3D7F3A). ProxyIsFieldPlayer (puppet.cpp: class row in the exe's object table, type 0, not the cutscene
// class) is the standard test for "is this pointer a live field Sora" and also catches reused memory, so the pick asks it
// first. The event flag (exe+0x2A11478) is the second, cheap refusal: no pick inside a scene.
enum class ActorRefusal { None, NoSora, NotFieldPlayer, EventRunning };

struct ActorFacts {
    bool soraNonNull;   // *(exe+0x2A171C8) != 0
    bool fieldPlayer;   // ProxyIsFieldPlayer(sora): player class, not a cutscene actor, readable
    bool eventOn;       // *(exe+0x2A11478) != 0: a Talk / cutscene / story event runs
};

// level 0 = off (the old `!menu` test only), 1 = the live-Sora test, 2 (default) = plus the event flag.
inline ActorRefusal DecideActor(const ActorFacts& f, int level) {
    if (level <= 0) return ActorRefusal::None;
    if (!f.soraNonNull) return ActorRefusal::NoSora;
    if (!f.fieldPlayer) return ActorRefusal::NotFieldPlayer;
    if (level >= 2 && f.eventOn) return ActorRefusal::EventRunning;
    return ActorRefusal::None;
}

// Our own party Limit must not start while another player holds a companion place (Drive Form / summon, read from
// packets) or one of our companions is leaving. The companion sync removes the partner under the Limit, and the script's
// trap_attack_strike then uses the freed actor (exe+0x3C1352). Refused only while a held place's companion is still in its
// cell (its leave has not run or is deferred behind our menu) or a companion is leaving: once the held companion is gone,
// a Limit with the one who stays is safe (nobody sends away a companion whose place nobody holds, and a hold that comes
// while our Limit runs leaves its partner alone: SendMembersAway).
enum class PartnerRefusal { None, RemoteHold, LeaveInFlight };

struct PartnerFacts {
    unsigned remoteMask;  // RemotePlaces(): places 0x1 Donald / 0x2 Goofy held by another player in our room
    bool anyLeaving;      // a companion cell holds an actor with the leaving flag (+0x9B8 bit 0x10)
    bool ownLimitRunning; // our Limit already runs: its partner stays (companion_sync SendMembersAway rule)
    bool exempt;          // Eternal Session
    unsigned presentMask; // places (0x1 / 0x2) whose companion is still in its cell: a held place with nobody left in it
                          // takes nothing more from us (the game greys that partner's Limit itself)
};

// A cell whose actor has the leaving flag counts as a leave in flight only while it is not stuck (finished fade for kStuckMs).
inline bool CellLeaveInFlight(bool leavingFlag, bool stuck) { return leavingFlag && !stuck; }

// level 0 = off, 1 (default) = on (2 = log only is the caller's business).
inline PartnerRefusal DecidePartner(const PartnerFacts& f, int level = 1) {
    if (level <= 0 || f.exempt || f.ownLimitRunning) return PartnerRefusal::None;
    if ((f.remoteMask & f.presentMask) != 0) return PartnerRefusal::RemoteHold;
    if (f.anyLeaving) return PartnerRefusal::LeaveInFlight;
    return PartnerRefusal::None;
}

inline const char* PartnerText(PartnerRefusal r) {
    switch (r) {
        case PartnerRefusal::RemoteHold: return "another player's Drive Form or summon holds the place of a companion still in our party";
        case PartnerRefusal::LeaveInFlight: return "a companion is leaving";
        default: return "none";
    }
}

}  // namespace kh2coop::limit_pick
