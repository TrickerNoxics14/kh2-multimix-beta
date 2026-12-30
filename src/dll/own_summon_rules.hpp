#pragma once
// Our own LIVE summon actor (slot exe+0x2A24EE8 / 0x2A24EF0, P_EX350) can still be alive when our own Drive start's task
// (exe+0x40D108) calls drop(5000). The drop demotes the summon's three files, the layout moves P_EX350.mdlx, and the
// per-move walk follows every whitelisted word of the actor but NOT its model pointer +0xA88 (= old place + 0x50), nor its
// render instance. Right after, the actor's render step (exe+0x3CBFE0) reads [old + 0x50] (the new body is being copied
// there, zero) and calls through it (crash at exe+0x3CC1E9). The game itself never lets the Drive and a summon coexist
// (the Drive needs gauge mode 1, a summon sets mode 3); a race in the summon's dismissal can break that.
// The safety net, kept apart from that prevention, is ONE change of three parts (an A88 follow alone does not stop the
// fault: the loader copies in the background, so the NEW place + 0x50 is unwritten for a few frames too):
//   1. the per-move walk follows +0xA88 of our own summon actors (slot_follow_rules.hpp MovePolicy::model);
//   2. the actor is HELD (its update skipped, hidden) from the first move of a file it holds until the loads are done;
//   3. its render instance is rebuilt from the new files when the loader is quiet (as for a peer's body).
// No wait in the Drive task: the summon never leaves by itself in that state (gauge mode 1 stops its timer), a wait would
// only freeze the player's own Drive up to its cap and then crash the same way. No game access.
#include <cstdint>

namespace kh2coop::own_summon {

// Does the per-move walk follow the model pointer of this actor? Only our own summon actors (a few compares, no other actor changes).
constexpr bool FollowsModel(bool switchOn, bool isOwnSummon) { return switchOn && isOwnSummon; }

// After the walk of one moved file: hold our summon actor when at least one of its words lay in that file (notedWords = the plan's
// count for this actor with the model follow on: model pointer, slots, controller words, effect pointers).
constexpr bool HoldForMove(bool switchOn, bool isOwnSummon, int notedWords) { return switchOn && isOwnSummon && notedWords > 0; }

// The model pointer to write after a move: the followed one when the model object is already in place at the new address (a moved
// file is copied by the game's call), else 0. The actor's bounds step (exe+0x3CBFE0) reads [+0xA88] first and, for 0, takes the branch
// that never touches the model (exe+0x3CC0B4: cmp [A88], 0 / jne), so 0 is the safe value while the file is read again from disc
// (state 1: the vtable is written by the load, the BART of a re-read file is held empty the same way). The repair puts the model back.
constexpr std::uint64_t ModelAfterMove(std::uint64_t followed, bool modelReady) { return modelReady ? followed : 0; }

// What the repair after the layout does for the pending actor.
enum class Repair { None, Wait, Rebuild, Forget };
constexpr Repair NextRepair(bool pending, bool loaderQuiet, bool sameLiveActor) {
    if (!pending) return Repair::None;
    if (!sameLiveActor) return Repair::Forget;  // it ended (or its slot was re-used): nothing to rebuild; the hold's own release lets go
    return loaderQuiet ? Repair::Rebuild : Repair::Wait;
}

constexpr int kMaxMoves = 16;
// The files that moved under the pending actor since its hold began (the DLL turns this into a MovedFiles for the instance hand-over).
struct Pending {
    std::uint64_t actor = 0;
    std::uint32_t handle = 0;
    std::uint64_t zeroedModel = 0;  // the followed model pointer parked as 0 until the file is in (put back when the rebuild cannot)
    std::uint64_t from[kMaxMoves]{}, size[kMaxMoves]{}, to[kMaxMoves]{};
    int count = 0, lost = 0;
    // The same actor keeps its moves (a layout is several files); another actor, or a new handle for the same address, starts over.
    void Begin(std::uint64_t a, std::uint32_t h) {
        if (actor == a && handle == h) return;
        actor = a;
        handle = h;
        count = lost = 0;
        zeroedModel = 0;
    }
    // True when the move is in the record (also when it already was); false = the record is full (counted in `lost`).
    bool Add(std::uint64_t oldPlace, std::uint64_t length, std::uint64_t newPlace) {
        for (int i = 0; i < count; ++i)
            if (from[i] == oldPlace && to[i] == newPlace) return true;
        if (count >= kMaxMoves) { ++lost; return false; }
        from[count] = oldPlace;
        size[count] = length;
        to[count] = newPlace;
        ++count;
        return true;
    }
    void Clear() { *this = Pending{}; }
};

}  // namespace kh2coop::own_summon
