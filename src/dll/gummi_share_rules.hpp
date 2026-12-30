// One set of enemies for the whole party in a Gummi Ship mission (gummi_share.cpp). Pure rules, tested by
// tools/test_gummi_share_rules.cpp.
//
// Every game flies the same mission and makes the same enemies from the mission's own list, at the same places of the
// rail. So an enemy has the same name in every game: its row in that list, which of the row's groups, the how-manyth of
// that group, and which part of it. Each game counts the damage its own ship does to each enemy and sends the totals; an
// enemy's HP is what it started with less everybody's damage. Totals only grow, so a lost or repeated packet does no harm.
// There is no "shot down" message: the last HP go the same way in every game. No enemy ever gets HP back (a boss has one
// HP for all its phases). One that died in another enemy's blast has no such hit: the points it gave there say that it
// fell, and it falls here too (FellElsewhere).
#pragma once
#include <cstdint>

namespace kh2coop::gummi_share {

constexpr unsigned kPlayers = 6;
constexpr std::uint32_t kNoKey = 0xFFFFFFFFu;
constexpr std::int32_t kMost = 0x3FFFFFFF;  // a total goes no higher

// An enemy of the mission's list: row 0-1023, the row's group 0-31, the group's spawn 0-255, the part 0-127 (0 the body).
inline std::uint32_t GroupKey(unsigned row, unsigned group, unsigned spawn, unsigned part) {
    if (row > 1023 || group > 31 || spawn > 255 || part > 127) return kNoKey;
    return row << 20 | group << 15 | spawn << 7 | part;
}

// An enemy a script made (a boss's helpers): its kind 0-65535, the how-manyth of that kind 0-127, the part.
inline std::uint32_t ScriptKey(unsigned kind, unsigned count, unsigned part) {
    if (kind > 65535 || count > 127 || part > 127) return kNoKey;
    return 0x80000000u | kind << 14 | count << 7 | part;
}

// How many of each kind the scripts of this flight have made.
struct ScriptCounts {
    static constexpr unsigned kKinds = 64;
    struct Kind {
        unsigned kind, count;
    } k[kKinds] = {};
    unsigned used = 0;

    unsigned Next(unsigned kind) {
        for (unsigned i = 0; i < used; ++i)
            if (k[i].kind == kind) return k[i].count++;
        if (used == kKinds) return 255;  // no name
        k[used++] = {kind, 1};
        return 0;
    }
};

// The random numbers of one spawn: the same in every game, another for every enemy.
inline std::uint32_t SpawnSeed(std::uint32_t key, std::uint32_t route, std::uint32_t level) {
    std::uint32_t x = key * 2654435761u ^ (route * 97u + level + 1u) * 40503u;
    x ^= x >> 15;
    x *= 2246822519u;
    return x ^ x >> 13;
}

// Which of its row's groups a group object is: numbered in the order the row makes them.
struct GroupNames {
    static constexpr unsigned kRows = 1024, kLive = 128;
    std::uint8_t made[kRows] = {};
    struct Live {
        std::uintptr_t at;
        std::uint8_t number;
    } live[kLive] = {};
    unsigned next = 0;

    // spawned: how many this group has made before this one (0: a new group, also at a used address).
    unsigned Number(std::uintptr_t group, unsigned row, unsigned spawned) {
        if (row >= kRows) return 255;
        for (Live& l : live) {
            if (l.at != group) continue;
            if (spawned) return l.number;
            l.number = made[row]++;
            return l.number;
        }
        Live& l = live[next++ % kLive];
        l.at = group;
        l.number = made[row]++;
        return l.number;
    }
};

struct Report {
    std::uint32_t key;
    std::int32_t total;    // the damage the sender's ship did to it
    std::uint32_t points;  // what it gave in the sender's game when it was destroyed there
};
constexpr std::uint32_t kMostPoints = 10000000;  // of one enemy. A boss gives 100000 and more: points over this would count twice
constexpr std::uint32_t kMostRest = 10000000;  // of all else a player's game gave

struct Enemy {
    std::uint32_t key;
    std::uintptr_t obj;            // 0: not in our mission (not made yet, or gone)
    std::int32_t total[kPlayers];  // each player's damage to it
    std::int32_t taken[kPlayers];  // how much of that we have taken from ours, for each of the others
    std::uint32_t points[kPlayers];  // what it gave in each player's game when it was destroyed there
    std::uint8_t fell;             // a bit for each other player in whose flight with ours it was destroyed
    std::uint64_t changedAt;       // our total or points grew then (0: they never did)
};

struct Ledger {
    static constexpr unsigned kSize = 2048;       // a mission has a few hundred enemies
    static constexpr std::uint64_t kFreshMs = 700;  // a changed total goes into every packet for this long, then in turns
    Enemy e[kSize] = {};
    unsigned count = 0, turn = 0;
    unsigned me = 0;

    void Reset(unsigned self) {
        for (unsigned i = 0; i < count; ++i) e[i] = Enemy{};
        count = turn = 0;
        me = self < kPlayers ? self : 0;
    }

    Enemy* Find(std::uint32_t key) {
        for (unsigned i = 0; i < count; ++i)
            if (e[i].key == key) return &e[i];
        return nullptr;
    }

    Enemy* ByObj(std::uintptr_t obj) {
        if (!obj) return nullptr;
        for (unsigned i = count; i-- > 0;)
            if (e[i].obj == obj) return &e[i];
        return nullptr;
    }

    Enemy* Entry(std::uint32_t key) {
        if (key == kNoKey) return nullptr;
        if (Enemy* x = Find(key)) return x;
        if (count == kSize) return nullptr;
        e[count].key = key;
        return &e[count++];
    }

    // Our mission made it. What the others did to theirs before that is taken from it next.
    Enemy* Made(std::uint32_t key, std::uintptr_t obj) {
        if (Enemy* old = ByObj(obj)) old->obj = 0;  // a used address
        Enemy* x = Entry(key);
        if (!x) return nullptr;
        x->obj = obj;
        for (std::int32_t& t : x->taken) t = 0;
        return x;
    }

    void Gone(std::uintptr_t obj) {
        if (Enemy* x = ByObj(obj)) x->obj = 0;
    }

    // Our own ship hit it.
    Enemy* Ours(std::uintptr_t obj, std::int32_t damage, std::uint64_t now) {
        Enemy* x = ByObj(obj);
        if (!x || damage <= 0) return nullptr;
        x->total[me] = damage >= kMost - x->total[me] ? kMost : x->total[me] + damage;
        x->changedAt = now ? now : 1;
        return x;
    }

    // It is destroyed in our game, which gave these points for it.
    Enemy* Paid(std::uintptr_t obj, std::uint32_t points, std::uint64_t now) {
        Enemy* x = ByObj(obj);
        if (!x || !points || points > kMostPoints - x->points[me]) return nullptr;
        x->points[me] += points;
        x->changedAt = now ? now : 1;
        return x;
    }

    // Another player's total and points. False: nothing new.
    bool Heard(unsigned player, std::uint32_t key, std::int32_t total, std::uint32_t points) {
        if (player >= kPlayers || player == me || total < 0 || total > kMost || points > kMostPoints || !(total || points)) return false;
        Enemy* x = Entry(key);
        if (!x) return false;
        if (points) x->fell |= static_cast<std::uint8_t>(1u << player);
        if (total <= x->total[player] && points <= x->points[player]) return false;
        if (total > x->total[player]) x->total[player] = total;
        if (points > x->points[player]) x->points[player] = points;
        return true;
    }

    // The enemies' part of the party's score. Every game sees nearly all of them die and gives the points; each counts once,
    // with the best medal level of the players. So it is the same in every game, whoever shot it, whoever's game had it no more.
    struct Points {
        std::uint64_t party, ours;  // ours: what our own game gave of it
    };
    Points Score() const {
        Points s {};
        for (unsigned i = 0; i < count; ++i) {
            std::uint32_t most = 0;
            for (std::uint32_t p : e[i].points) most = p > most ? p : most;
            s.party += most;
            s.ours += e[i].points[me];
        }
        return s;
    }

    // That player's game started the mission again: the damage it did before counts no more. (Its points stay: the enemy died.)
    void Forget(unsigned player) {
        if (player >= kPlayers || player == me) return;
        for (unsigned i = 0; i < count; ++i) {
            e[i].total[player] = e[i].taken[player] = 0;
            e[i].fell &= static_cast<std::uint8_t>(~(1u << player));
        }
    }

    // It was destroyed in another player's game and never in ours (a boss gives points for each of its phases).
    bool FellElsewhere(const Enemy& x) const { return x.fell && !x.points[me]; }

    // The damage by the others not taken from our enemy yet.
    std::int32_t Owed(const Enemy& x) const {
        std::int64_t sum = 0;
        for (unsigned p = 0; p < kPlayers; ++p)
            if (p != me && x.total[p] > x.taken[p]) sum += x.total[p] - x.taken[p];
        return sum >= kMost ? kMost : static_cast<std::int32_t>(sum);
    }
    void Took(Enemy& x) {
        for (unsigned p = 0; p < kPlayers; ++p) x.taken[p] = p == me ? 0 : x.total[p];
    }

    // What to send now: every total of ours that grew lately, then the older ones in turns.
    unsigned Reports(Report* out, unsigned room, std::uint64_t now) {
        unsigned n = 0;
        for (unsigned i = 0; i < count && n < room; ++i)
            if (e[i].changedAt && now - e[i].changedAt < kFreshMs) out[n++] = {e[i].key, e[i].total[me], e[i].points[me]};
        for (unsigned k = 0, older = 0; k < count && n < room && older < 6; ++k) {
            const Enemy& x = e[turn++ % count];
            if (!x.changedAt || now - x.changedAt < kFreshMs) continue;
            out[n++] = {x.key, x.total[me], x.points[me]};
            ++older;
        }
        return n;
    }
};

// An enemy's HP after damage: 0 or less means shot down, which the game writes as -1 (its next step destroys it).
inline std::int32_t HpAfter(std::int32_t hp, std::int32_t damage) {
    if (hp <= 0) return hp;
    return damage >= hp ? -1 : hp - damage;
}
// What a hit of ours took from it, by its HP before and after (shot down: all it had left).
inline std::int32_t Taken(std::int32_t before, std::int32_t after) {
    if (before <= 0 || after >= before) return 0;
    return before - (after > 0 ? after : 0);
}

// ---- The start. Every game flies its start event, then waits here until everybody's is over: the rail starts together.
enum Phase : std::uint8_t { kAway = 0, kLoading = 1, kWaiting = 2, kFlying = 3, kOver = 4 };
struct Mate {
    bool expected;  // flies this mission with us
    std::uint8_t phase;
    bool flies;     // flies already, one with our flight: the others didn't wait any longer, nor do we
};
constexpr std::uint32_t kStartWaitMs = 20000;  // then we fly without them

inline bool MayStart(const Mate* m, unsigned n, std::uint32_t waitedMs) {
    if (waitedMs >= kStartWaitMs) return true;
    for (unsigned i = 0; i < n; ++i)
        if (m[i].expected && m[i].flies) return true;
    for (unsigned i = 0; i < n; ++i)
        if (m[i].expected && m[i].phase != kWaiting && m[i].phase != kFlying) return false;
    return true;
}

// ---- The clock. A friend's place on the rail eases to the host's. behind: the host's place less ours, in frames (1/60 s).
// Returns what to add to our place in a frame of frameTime (1 = 1/60 s, what the rail itself moves): never so much that the
// rail stands or runs backwards.
inline float ClockStep(float behind, float frameTime) {
    const float a = behind < 0 ? -behind : behind;
    if (!(a > 1.0f) || !(frameTime > 0.0f && frameTime <= 6.0f)) return 0.0f;
    const float cap = a > 90.0f ? 0.5f : 0.15f;
    float s = behind * 0.04f;
    if (s > cap) s = cap;
    if (s < -cap) s = -cap;
    return s * frameTime;
}

// ---- A slow PC. A frame longer than 1/30 s counts as 1/30 s in the game: all of it runs in slow motion, and falls
// behind the other players' (at 8 to 20 frames a second, hundreds of frames within a minute). In a party the time that is
// not counted is added to the frame time, for everything in the mission: the rail, the waves, the enemies' own flight,
// the ships and the shots.
struct LostTime {
    static constexpr float kPay = 1.5f;      // less is only two clocks that tick apart
    static constexpr float kLongest = 6.0f;  // the longest step the game itself takes
    float debt = 0.0f;

    // How long this frame was and what the game counted for it (1 = 1/60 s). Returns what to add to it.
    float Frame(float real, float counted) {
        if (!(real >= 0.0f) || !(counted > 0.0f && counted <= kLongest)) return 0.0f;
        debt += real - counted;
        if (debt > 2 * kLongest) debt = 2 * kLongest;  // a long halt: the clock below brings us back gently
        if (debt < -2.0f) debt = -2.0f;
        if (debt < kPay) return 0.0f;
        const float most = kLongest - counted, pay = debt < most ? debt : most;
        debt -= pay;
        return pay;
    }
};

// Some things of the mission take such a long frame in short steps: timers that start again from their full time drop what
// a long step went past (the waves' enemies, the guns' next shot), a shot hits only where its step ends, a medal is caught
// only near the ship. extra: for the waves, what our place on the rail got besides the frame time (ClockStep).
struct ShortSteps {
    unsigned count;
    float each;  // the frame time of each
};
inline ShortSteps InShortSteps(float frameTime, float extra) {
    const float all = frameTime + extra;
    if (!(all > 0.0f) || !(all < 16.0f)) return {1, frameTime};
    const unsigned n = all < 1.5f ? 1u : static_cast<unsigned>(all + 0.5f);
    return {n, all / static_cast<float>(n)};
}

// Two flights become one when both fly at about the same place of the rail (they do after the start they waited for), and
// stay one until one of them starts the mission again: a boss or a pause may hold one of the rails for long.
constexpr float kNear = 900.0f;
inline bool SamePlace(float ours, float theirs) {
    const float d = ours - theirs;
    return d < kNear && d > -kNear;
}

// gb::ENEMY +0x470. While one of kProtected is set the game takes no HP from it (hit without damage; no damage; not hit
// at all), and the others' damage waits. But no enemy ever gets HP back: once the others took all it has, it is shot down
// in their games, and it only gets kShieldMs more in ours, so a shield up here cannot let it fly away.
constexpr std::uint32_t kDying = 0x1, kProtected = 0x4 | 0x8 | 0x10;
constexpr std::uint32_t kShieldMs = 500;
inline bool TakeNow(std::uint32_t flags, std::int32_t hp, std::int32_t owed, std::uint64_t waitedMs) {
    if (hp <= 0 || owed <= 0 || (flags & kDying)) return false;
    return !(flags & kProtected) || (owed >= hp && waitedMs >= kShieldMs);
}
// One that fell elsewhere without a player's last hit (another enemy's blast, its script) mostly falls here by itself in
// the same moment. When it doesn't, it falls after kShieldMs: the next group may wait until all of this one are gone.
inline bool FallsNow(bool fellElsewhere, std::uint32_t flags, std::int32_t hp, std::uint64_t waitedMs) {
    return fellElsewhere && hp > 0 && !(flags & kDying) && waitedMs >= kShieldMs;
}

}  // namespace kh2coop::gummi_share
