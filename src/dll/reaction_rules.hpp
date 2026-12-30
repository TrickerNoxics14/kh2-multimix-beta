// Reaction-command sharing rules that need no game. Used by reaction_sync.cpp and grab_sync.cpp.
#pragma once
#include <cmath>
#include <cstdint>

namespace kh2coop::rc_rules {

constexpr int kRcPlayers = 6;

struct RcPlayerFacts {
    bool present = false;      // a place in the party
    bool copyExists = false;   // the host has a copy for it (the host's own Sora counts as true)
    bool down = false;         // knocked down or getting up
    bool freshPose = false;    // its pose is fresh enough to measure
    float gap = -1.0f;         // distance to the boss, < 0 when unknown
};

struct RcFacts {
    bool heldByPlayer = false;     // the boss holds a player (grab, hook): that player only
    int holdPlayer = -1;
    bool isChainFollowUp = false;  // the offered command's table entry has flag 0x40
    int chainPlayer = -1;          // who pressed the chain's first command lately (-1 none)
    bool scriptSeesPlayer = false;
    int seenPlayer = -1;
    RcPlayerFacts p[kRcPlayers];
    float range = 1500.0f;
};

// A reaction command's script runs on a boss for one player (Axel's Overtaker). The other players' hits still count, but
// they may not stagger the boss out of it: alone, nobody else could hit it then.
constexpr bool RcHitKeepsStagger(std::uint64_t commandPlayer, std::uint64_t attacker, bool attackerIsPlayer) {
    return commandPlayer == 0 || !attackerIsPlayer || attacker == commandPlayer;
}

// Another player's hit on a boss that holds a player may take it to 1 HP but not kill it: a kill in the middle of the hold cut
// the boss's script short and crashed the game (Final Xemnas). The damage such a hit may do.
constexpr int RcSparedDamage(int hp, int damage) { return damage >= hp && hp > 0 ? hp - 1 : damage; }

// Commands that only save the player who presses them from an attack that can reach several players: Reversal and its
// kin. One player's press takes them from nobody: everybody in reach has their own prompt and their own dodge.
// 24, 69 Dusk, 345, 426, 432, 666, 667 the Twilight Thorn, 635 Final Xemnas, 675 Roxas, 680 a Mushroom: Reversal. 35 Guard
// (Large Body), 311 Dodge Roll (Minute Bomb), 435 Zone Guard (Sark), 612, 619 Stunt Dodge (the glider chase), 650, 651
// Reflect (Final Xemnas). Not 664, Sephiroth's Block: his script has one flag for it, so one press saves everybody, and a
// second press would clear it.
constexpr bool RcSavesItsPlayer(unsigned command) {
    constexpr unsigned kSaving[] = {24, 35, 69, 311, 345, 426, 432, 435, 612, 619, 635, 650, 651, 666, 667, 675, 680};
    for (const unsigned c : kSaving)
        if (c == command) return true;
    return false;
}

// Stunt Dodge: the press also starts the glider's own move, which hurts whoever does not dodge. Only the first press of a
// stunt starts it; the others' only take their own players out of the way.
constexpr bool RcStartsOneMove(unsigned command) { return command == 612 || command == 619; }
constexpr std::uint64_t kRcMoveLife = 240;  // frames: a stunt is over by then
// Does a press `age` frames after a stunt's first one belong to that stunt? `someoneIn`: the object still carries a player.
constexpr bool RcJoinsMove(std::uint64_t age, bool someoneIn) { return age <= 90 || (someoneIn && age <= kRcMoveLife); }

// Commands the script only counts while it offers them, one more with every press: Groundshaker's Fend needs fifteen
// in 3.5 s. Everybody near may press along and every press counts: nobody's press takes it from the others.
// 53 Push (the Wardrobe), 146 Get Up, 147 Charge (Beast), 464 Charge (the MCP), 503 Fend, 649 Learn (Xaldin's Jumps), 715
// Struggle (Zexion's book), 718 Struggle (Vexen's ice). Not 245 and 440, the first press of a charge: a second one would
// start it anew. Not 270, Shan-Yu's clash: a press there starts a half-second push first.
constexpr bool RcIsHammered(unsigned command) {
    constexpr unsigned kHammered[] = {53, 146, 147, 464, 503, 649, 715, 718};
    for (const unsigned c : kHammered)
        if (c == command) return true;
    return false;
}

// Commands of a player whom an enemy holds: every friend near may press too, and it counts as the held player's own press.
// 297 Key Counter, 298 Lunarsault, 299 Break Raid (the Twilight Thorn), 503 and 660 Fend (Groundshaker), 665 Block (Final
// Xemnas), 715, 718 Struggle. Not 716, 717, 719, 721: those move the player who presses.
constexpr bool RcFreesHeld(unsigned command) {
    constexpr unsigned kFreeing[] = {297, 298, 299, 503, 660, 665, 715, 718};
    for (const unsigned c : kFreeing)
        if (c == command) return true;
    return false;
}

// Commands only one player's game shows (his held motion offers it, or the boss's script to whom it holds): the host passes
// it on to the others. The rest of the hammered ones stand on the enemy's own list, in every game.
constexpr bool RcGoesRound(unsigned command) {
    return RcFreesHeld(command) || command == 146 || command == 147 || command == 464;
}

// One press is enough, whoever's it is: a second one would start the escape anew.
constexpr bool RcOnceForAll(unsigned command) { return RcFreesHeld(command) && !RcIsHammered(command); }

// One player's press of these keeps nobody else from a press: they are everybody's.
constexpr bool RcIsShared(unsigned command) {
    return RcSavesItsPlayer(command) || RcIsHammered(command) || RcFreesHeld(command);
}

// Does this command, while its script holds the player who pressed it, keep the others from another command on that boss? Not
// when the enemy held him anyway (he only hits back), nor when his press left no mark on the script.
constexpr bool RcLocksBoss(unsigned command) {
    return !RcSavesItsPlayer(command) && !RcFreesHeld(command) && command != 649;
}

// Final Xemnas' throw is over once the thrown player leaves this motion: his Block then only leaves a mark on that player that
// the boss's script takes off at the end of the throw, and never again.
constexpr unsigned kThrownMotion = 258;
constexpr bool RcTooLate(unsigned command, unsigned heldMotion) { return command == 665 && heldMotion != kThrownMotion; }

// Does somebody's earlier press of `earlier` keep another player's press of `command` away from the boss? `runs`: the script
// still holds the one who pressed it, and `command` starts something of its own.
constexpr bool RcKeepsAway(unsigned earlier, unsigned command, bool runs) {
    if (earlier == command) return !RcIsShared(command);
    if (RcSavesItsPlayer(command) || RcFreesHeld(command)) return false;
    return runs && RcLocksBoss(earlier);
}

// How near (to the boss or to the held player) a friend must be to press along. The Groundshaker carries the player it grabs
// 10,000 away in its first rush: there everybody on the plain may press.
constexpr float RcHelpRange(unsigned command, float usual) {
    const float wide = command == 660 || command == 503 ? 20000.0f
                       : command == 665                 ? 5000.0f
                       : RcFreesHeld(command)           ? 3000.0f
                                                        : usual;
    return usual > wide ? usual : wide;
}

// Host: the commands that go round now, one entry for each (boss, command).
struct HelpCall {
    std::uint16_t boss = 0, instance = 0, cmd = 0;
    std::uint16_t part = 0;       // part + 1, 0 = not told
    int holder = -1;              // the player whose game shows it by itself
    bool onAttack = false;        // it rides on an attack: a press needs that attack
    std::uint64_t tick = 0;       // when it was shown last
    std::uint64_t usedTick = 0;   // RcOnceForAll: when somebody pressed it
    int usedBy = -1;
};
class HelpCalls {
public:
    static constexpr int kSize = 4;
    static constexpr std::uint64_t kFresh = 15;  // frames without a word from the holder's game: it is no longer shown
    static constexpr std::uint64_t kLate = 45;   // ... in which a press that was on its way still counts
    static constexpr std::uint64_t kQuiet = 60;  // after its one press: what still arrives is about that same escape
    // The holder's game shows it. Another player who is held at the same time doesn't take it over while the first one's lasts.
    void Shown(std::uint16_t boss, std::uint16_t instance, std::uint16_t cmd, std::uint16_t part, bool onAttack, int holder,
               std::uint64_t now) {
        HelpCall* e = Entry(boss, cmd);
        if (!e) {
            e = &e_[0];
            for (HelpCall& c : e_)
                if (c.boss == 0 || c.tick < e->tick) e = &c;
            *e = HelpCall{};
        } else if (Quiet(*e, now) || (e->holder != holder && now - e->tick <= kFresh)) {
            return;
        }
        *e = HelpCall{boss, instance, cmd, part, holder, onAttack, now, 0, -1};
    }
    // The one a press answers: shown within the last `life` frames and not pressed yet. nullptr: none.
    const HelpCall* Find(std::uint16_t boss, std::uint16_t cmd, std::uint64_t now, std::uint64_t life = kLate) const {
        for (const HelpCall& c : e_)
            if (c.boss != 0 && c.boss == boss && c.cmd == cmd && now - c.tick <= life && !Quiet(c, now)) return &c;
        return nullptr;
    }
    void Used(std::uint16_t boss, std::uint16_t cmd, std::uint64_t now, int player) {
        if (boss == 0) return;  // an enemy no friend's game knows: nobody else has its prompt, and no entry would be found
        HelpCall* e = Entry(boss, cmd);
        if (!e) {
            Shown(boss, 0, cmd, 0, false, -1, now);
            e = Entry(boss, cmd);
        }
        e->usedTick = now;
        e->usedBy = player;
    }
    bool UsedLately(std::uint16_t boss, std::uint16_t cmd, std::uint64_t now) const {
        for (const HelpCall& c : e_)
            if (c.boss == boss && c.cmd == cmd && Quiet(c, now)) return true;
        return false;
    }
    bool UsedByAnother(std::uint16_t boss, std::uint16_t cmd, int player, std::uint64_t now) const {
        for (const HelpCall& c : e_)
            if (c.boss != 0 && c.boss == boss && c.cmd == cmd && c.usedBy != player && Quiet(c, now)) return true;
        return false;
    }
    bool AnyOf(std::uint16_t boss, std::uint64_t now) const {
        for (const HelpCall& c : e_)
            if (c.boss == boss && c.boss != 0 && now - c.tick <= kFresh && !Quiet(c, now)) return true;
        return false;
    }
    const HelpCall* begin() const { return e_; }
    const HelpCall* end() const { return e_ + kSize; }
    void Clear() {
        for (HelpCall& c : e_) c = HelpCall{};
    }

private:
    static bool Quiet(const HelpCall& c, std::uint64_t now) { return c.usedTick != 0 && now - c.usedTick <= kQuiet; }
    HelpCall* Entry(std::uint16_t boss, std::uint16_t cmd) {
        for (HelpCall& c : e_)
            if (c.boss != 0 && c.boss == boss && c.cmd == cmd) return &c;
        return nullptr;
    }
    HelpCall e_[kSize];
};

// Groundshaker: Leap (366) follows a won Fend, and it goes to a friend of the player who was held. If no friend takes it for a
// second and a half, he gets it himself. Each game asks only for its own prompt.
constexpr unsigned kLeap = 366, kLeapAfter = 503;
class LeapTurn {
public:
    static constexpr std::uint64_t kWait = 90, kAfterFend = 1200, kGone = 30;
    void Held(std::uint64_t now) {  // our own player is held and fends
        held_ = now;
        from_ = 0;
    }
    // Our prompt of Leap is about to be shown. true = not yet, it is a friend's turn.
    bool Waits(bool friendNear, std::uint64_t now) {
        if (held_ == 0 || now - held_ > kAfterFend) return false;
        if (from_ == 0) from_ = now;
        seen_ = now;
        return friendNear && now - from_ < kWait;
    }
    // Once every frame. The turn is over when the prompt was there and is gone (somebody leapt, or walked away).
    void Step(std::uint64_t now) {
        if (from_ != 0 && now - seen_ > kGone) held_ = from_ = 0;
    }
    void Clear() { held_ = from_ = seen_ = 0; }

private:
    std::uint64_t held_ = 0, from_ = 0, seen_ = 0;
};

// The same friend's same command on the same part again: their game still shows the prompt while the first press is on
// its way, so for a third of a second it is that press once more. A hammered command's next press is a new one: with this
// gap a friend's taps would count three times a second at most, and fifteen in 3.5 s would be out of reach.
constexpr std::uint64_t kRcRepressGap = 20;
constexpr bool RcIsRepeat(unsigned command, std::uint64_t sincePress) {
    return !RcIsHammered(command) && sincePress <= kRcRepressGap;
}

// A press on a boss whose script still runs ANOTHER command for another player waits for that script's end instead of
// being thrown away, while the boss stays in the same motion, at most kRcBusyWait frames.
constexpr std::uint64_t kRcBusyWait = 90;
constexpr bool RcPressWaits(bool otherCommandRuns, std::uint64_t waited, bool sameBossMotion) {
    return otherCommandRuns && sameBossMotion && waited < kRcBusyWait;
}

// A command that held its player (a ride, a grab) and let go is over: a new offer of it is anybody's. Without this the next
// player's press was thrown away for a second after the first one fell off. A few frames' gap between two grabs is no end.
constexpr std::uint64_t kRcHoldGap = 4;
constexpr bool RcHoldIsOver(bool everHeld, bool held, std::uint64_t sinceHeld) {
    return everHeld && !held && sinceHeld > kRcHoldGap;
}

// How near a player must be to share an offer of this command. Command 507 is the Seven Wonders bag's "jump on": 300, its
// script's own distance; from farther away the jump at the bag misses.
constexpr float RcOfferRange(unsigned command, float usual) { return command == 507 && usual > 300.0f ? 300.0f : usual; }

// Bit n = player n gets the prompt.
inline unsigned RcRecipients(const RcFacts& f) {
    if (f.heldByPlayer && f.holdPlayer >= 0 && f.holdPlayer < kRcPlayers) return 1u << f.holdPlayer;
    if (f.isChainFollowUp && f.chainPlayer >= 0 && f.chainPlayer < kRcPlayers) return 1u << f.chainPlayer;
    unsigned mask = 0;
    for (int i = 0; i < kRcPlayers; ++i) {
        const RcPlayerFacts& q = f.p[i];
        if (!q.present || !q.copyExists) continue;
        const bool inRange = !q.down && q.freshPose && q.gap >= 0.0f && q.gap <= f.range;
        const bool sees = f.scriptSeesPlayer && f.seenPlayer == i;
        if (inRange || sees) mask |= 1u << i;
    }
    return mask;
}

// The (boss, command) pairs another player took lately: a friend's own prompt for them is left out until `until`.
class RcTakenSet {
public:
    static constexpr int kSize = 8;
    void Add(std::uint16_t boss, std::uint16_t cmd, std::uint64_t until) {
        for (Entry& e : e_)
            if (e.boss == boss && e.cmd == cmd) {
                e.until = until;
                return;
            }
        int slot = 0;
        for (int i = 1; i < kSize; ++i)
            if (e_[i].until < e_[slot].until) slot = i;  // an empty or the oldest one
        e_[slot] = Entry{boss, cmd, until};
    }
    bool Has(std::uint16_t boss, std::uint16_t cmd, std::uint64_t now) const {
        for (const Entry& e : e_)
            if (e.boss == boss && e.cmd == cmd && e.until > now) return true;
        return false;
    }
    void Clear() {
        for (Entry& e : e_) e = Entry{};
    }

private:
    struct Entry {
        std::uint16_t boss = 0, cmd = 0;
        std::uint64_t until = 0;
    };
    Entry e_[kSize];
};

// The mushrooms of the Mushroom XIII games (M_EX350_*) stand neutral until somebody presses "Start" (668); that press starts
// the game for the whole party. A friend's own mushroom is started once the host's plays: a few frames after ours appeared
// (its script must have run), and once per visit of the room, so that it isn't started again when the game is over. The next
// visit can put the mushroom at the same address, with the same handle.
constexpr unsigned kMushroomStart = 668;
class MushroomStarts {
public:
    static constexpr int kSize = 8;
    static constexpr std::uint64_t kStands = 30;  // frames ours must have stood there
    // Called every frame that our still neutral mushroom `handle` has a playing one in the host's game. true = start it now.
    bool Now(std::uint32_t handle, std::uint32_t visit, std::uint64_t tick) {
        if (visit != visit_) Clear();
        visit_ = visit;
        for (Entry& e : e_)
            if (e.handle == handle) {
                if (e.started || tick - e.since < kStands) return false;
                return e.started = true;
            }
        e_[next_++ % kSize] = Entry{handle, tick, false};
        return false;
    }
    void Clear() {
        for (Entry& e : e_) e = Entry{};
        next_ = 0;
    }

private:
    struct Entry {
        std::uint32_t handle = 0;
        std::uint64_t since = 0;
        bool started = false;
    };
    Entry e_[kSize];
    unsigned next_ = 0;
    std::uint32_t visit_ = 0;
};

// A player's use sequence: the last few numbers seen. A number seen again (a second copy of a packet, a late one) is a
// duplicate. 0 = a sender without a sequence: never a duplicate.
class RcUseSeqRing {
public:
    static constexpr int kSize = 8;
    bool Seen(std::uint16_t seq) const {
        if (seq == 0) return false;
        for (std::uint16_t s : s_)
            if (s == seq) return true;
        return false;
    }
    void Add(std::uint16_t seq) {
        if (seq == 0) return;
        s_[next_++ % kSize] = seq;
    }
    void Clear() {
        for (std::uint16_t& s : s_) s = 0;
        next_ = 0;
    }

private:
    std::uint16_t s_[kSize] = {};
    unsigned next_ = 0;
};

// Sanity gate for the host's streamed place of a held copy: no NaN, no jump over kHeldPlaceMaxJump from the last good
// place. `haveLast` false = nothing to compare with yet (only the NaN test).
constexpr float kHeldPlaceMaxJump = 3000.0f;
inline bool HeldPlaceUsable(const float (&v)[3], const float (&last)[3], bool haveLast) {
    for (int k = 0; k < 3; ++k)
        if (!std::isfinite(v[k])) return false;
    if (!haveLast) return true;
    float sum = 0;
    for (int k = 0; k < 3; ++k) sum += (v[k] - last[k]) * (v[k] - last[k]);
    return sum <= kHeldPlaceMaxJump * kHeldPlaceMaxJump;
}

// A friend's first use number of a session. The host keeps each player's last numbers across a friend's reconnect or
// restart; starting at 1 again would collide with them. Derived from the clock (16 ms steps), never 0.
inline std::uint16_t RcSessionSeqStart(std::uint64_t tickMs) {
    std::uint16_t v = static_cast<std::uint16_t>((tickMs / 16) & 0xFFFF);
    if (v == 0) v = 1;
    return v;
}

// A held place stuck behind the gate: after kHeldPlaceStuckAfter rejects in a row it is reported once; after
// kHeldPlaceRecoverAfter rejects in a row of one consistent place (all within kHeldPlaceSame of the first) it becomes
// the new baseline (the host really warped the held copy). The first sample of a hold must also be near our own Sora.
constexpr int kHeldPlaceStuckAfter = 10;
constexpr int kHeldPlaceRecoverAfter = 60;
constexpr float kHeldPlaceSame = 100.0f;
class HeldPlaceGate {
public:
    void Reset() { have_ = false; rejects_ = 0; candCount_ = 0; stuckNow_ = false; }
    int Rejects() const { return rejects_; }
    bool StuckNow() const { return stuckNow_; }  // true only for the call that reached kHeldPlaceStuckAfter
    // own = our Sora's place (nullable via haveOwn=false).
    bool Allow(const float (&v)[3], bool haveOwn, const float (&own)[3]) {
        stuckNow_ = false;
        // The first sample of a hold is checked against our own Sora; a rejected one goes through the same count and
        // recovery as a rejected later one (a far friend the follow must pull in is accepted once it holds still).
        const bool usable = have_ ? HeldPlaceUsable(v, last_, true)
                                  : HeldPlaceUsable(v, v, false) && (!haveOwn || HeldPlaceUsable(v, own, true));
        if (usable) {
            Accept(v);
            return true;
        }
        ++rejects_;
        if (rejects_ == kHeldPlaceStuckAfter) stuckNow_ = true;
        bool finite = true;
        for (int k = 0; k < 3; ++k) finite = finite && std::isfinite(v[k]);
        if (!finite) {
            candCount_ = 0;
            return false;
        }
        if (candCount_ > 0 && HeldPlaceUsable(v, cand_, true) && Within(v, cand_)) {
            ++candCount_;
        } else {
            for (int k = 0; k < 3; ++k) cand_[k] = v[k];
            candCount_ = 1;
        }
        if (candCount_ >= kHeldPlaceRecoverAfter) {
            Accept(v);
            return true;
        }
        return false;
    }

private:
    static bool Within(const float (&a)[3], const float (&b)[3]) {
        float sum = 0;
        for (int k = 0; k < 3; ++k) sum += (a[k] - b[k]) * (a[k] - b[k]);
        return sum <= kHeldPlaceSame * kHeldPlaceSame;
    }
    void Accept(const float (&v)[3]) {
        for (int k = 0; k < 3; ++k) last_[k] = v[k];
        have_ = true;
        rejects_ = 0;
        candCount_ = 0;
    }
    float last_[3] = {}, cand_[3] = {};
    bool have_ = false, stuckNow_ = false;
    int rejects_ = 0, candCount_ = 0;
};

// Whether a menu slot the host names may be filled: call 165 writes at the menu + slot * 0x24, unchecked, and the menu has 4.
inline bool OfferSlotOk(unsigned callNo, std::uint32_t slot) { return callNo != 165 || slot < 4; }

// An offer (see Wire::words) of nothing but commands that save whoever presses them. Another player's command on that enemy
// takes the others' offers back, but not this one: the blow still comes for them.
inline bool OfferOnlySaves(unsigned callNo, const std::uint16_t* words) {
    if (callNo == 165) return RcSavesItsPlayer(words[1]);
    bool any = false;
    for (int i = 0; i < 4; ++i) {
        if (words[i] == 0) continue;
        if (!RcSavesItsPlayer(words[i])) return false;
        any = true;
    }
    return any;
}

// Host: an attack-carried command offered to a friend.
struct AttackOffer {
    std::uint16_t bossNet = 0, bossInst = 0, cmd = 0;
    std::uint32_t attack = 0, receiver = 0;
    std::uint64_t tick = 0;
    std::uint32_t receiverActor = 0;  // the actor the receiver named when the attack was offered; 0 = it names none
};

// The thing that waits for the press (a thread of the Twilight Thorn's cage) can be gone before a friend's press arrives. Its
// memory holds something else by then, and the boss's script goes on with that: the host's game crashed.
inline bool ReceiverGone(const AttackOffer& offer, std::uint32_t namesNow) {
    return offer.receiverActor != 0 && namesNow != offer.receiverActor;
}

// The latest ones of one friend. Two enemies can strike in the same moment, and the press may answer the first.
class AttackOffers {
public:
    // The note of this attack, or the oldest one to write it into.
    AttackOffer& For(std::uint32_t attack) {
        AttackOffer* oldest = &notes_[0];
        for (AttackOffer& n : notes_) {
            if (n.bossNet != 0 && n.attack == attack) return n;
            if (n.tick < oldest->tick) oldest = &n;
        }
        return *oldest;
    }
    // What a press of `cmd` on that enemy answers: its newest offer; an empty note when there was none.
    AttackOffer Newest(std::uint16_t bossNet, std::uint16_t cmd) const {
        AttackOffer best{};
        for (const AttackOffer& n : notes_)
            if (n.bossNet != 0 && n.bossNet == bossNet && n.cmd == cmd && n.tick >= best.tick) best = n;
        return best;
    }
    // Another player used a command on that enemy: what only one can use ends.
    void Taken(std::uint16_t bossNet) {
        for (AttackOffer& n : notes_)
            if (n.bossNet == bossNet && !RcSavesItsPlayer(n.cmd)) n = AttackOffer{};
    }

private:
    AttackOffer notes_[4];
};

// Friend: offers the host took back. Messages arrive for sure but not in order: an offer that was lost and sent again comes
// after the word that somebody took it, and its prompt was up once more for a quarter of a second.
class TakenBack {
public:
    static constexpr std::uint64_t kLife = 120;  // frames; the host sends a lost message again within half a second
    void Note(std::uint16_t boss, std::uint16_t instance, std::uint16_t cmd, std::uint32_t seq, std::uint64_t now) {
        notes_[next_++ % 8] = {boss, instance, cmd, seq, now};
    }
    // Was an offer of `cmd` with this number sent before one of those words? (cmd 0 in a note: every command of that enemy.)
    bool Outdates(std::uint16_t boss, std::uint16_t instance, std::uint16_t cmd, std::uint32_t seq, std::uint64_t now) const {
        for (const Word& w : notes_)
            if (w.boss != 0 && w.boss == boss && w.instance == instance && (w.cmd == 0 || w.cmd == cmd) && now - w.tick <= kLife &&
                static_cast<std::int32_t>(seq - w.seq) < 0)
                return true;
        return false;
    }

private:
    struct Word {
        std::uint16_t boss = 0, instance = 0, cmd = 0;
        std::uint32_t seq = 0;
        std::uint64_t tick = 0;
    };
    Word notes_[8];
    unsigned next_ = 0;
};

// Which enemies our own game's prompts of a command belong to. Another player's press flashes at our prompt only when it is
// the same enemy's: two Dancers offer the same command.
class PromptOwners {
public:
    void Seen(std::uint16_t cmd, std::uint16_t boss, std::uint64_t now) {
        Owner* pick = &o_[0];
        for (Owner& o : o_) {
            if (o.cmd == cmd && o.boss == boss) {
                o.tick = now;
                return;
            }
            if (o.tick < pick->tick) pick = &o;
        }
        *pick = {cmd, boss, now};
    }
    // False only when the prompt is known to be another enemy's.
    bool MayBe(std::uint16_t cmd, std::uint16_t boss, std::uint64_t now) const {
        bool others = false;
        for (const Owner& o : o_) {
            if (o.cmd != cmd || o.cmd == 0 || now - o.tick > 2) continue;
            if (o.boss == boss) return true;
            others = true;
        }
        return !others;
    }

private:
    struct Owner {
        std::uint16_t cmd = 0, boss = 0;
        std::uint64_t tick = 0;
    };
    Owner o_[8];
};

// Friend: attacks whose command another player took. Our copy of such an attack can go on for seconds after the "taken"
// note ran out, and its prompt came back although nobody could use it any more.
class SpentAttacks {
public:
    void Note(std::uint32_t attack, std::uint16_t cmd) {
        if (attack == 0 || Has(attack, cmd)) return;
        notes_[next_++ % 8] = {attack, cmd};
    }
    bool Has(std::uint32_t attack, std::uint16_t cmd) const {
        for (const Spent& s : notes_)
            if (attack != 0 && s.attack == attack && s.cmd == cmd) return true;
        return false;
    }
    // The host offers the command again: a new attack in the old one's place.
    void Forget(std::uint32_t attack, std::uint16_t cmd) {
        for (Spent& s : notes_)
            if (s.attack == attack && s.cmd == cmd) s = Spent{};
    }

private:
    struct Spent {
        std::uint32_t attack = 0;
        std::uint16_t cmd = 0;
    };
    Spent notes_[8];
    unsigned next_ = 0;
};

}  // namespace kh2coop::rc_rules
