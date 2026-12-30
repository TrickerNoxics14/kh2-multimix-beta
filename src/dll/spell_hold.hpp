#pragma once
// The pure rules of the copy-side spell hold (motion_mirror.cpp) and the small
// per-copy cast ledger. No game access here.
//
// The hold keeps a copy's cast motion from being overwritten by the peer's pose. Letting go on the sender's
// pose change alone (or when the copy's own motion id moves on) would cut the clip wherever the copy happens to be.
// So the rule uses the sender's clock plus the copy's own clip: let go once the sender is off the cast motion AND
// the copy's clip has reached the frame the sender was last seen at, with a hard cap after the sender's change.
#include <cstdint>

namespace kh2coop::spell_hold {

constexpr std::uint64_t kFreshMs = 500;          // a new hold is kept at least this long (the sender's pose may lag the event)
constexpr std::uint64_t kCapAfterPeerMs = 600;   // hard cap: at most this long after the sender's pose left the cast motion
constexpr std::uint64_t kMaxAgeMs = 8000;        // no hold lives longer than this, whatever the sender shows
constexpr std::uint64_t kLedgerAgeMs = 6000;     // a cast record older than this is not ours any more (pointers get reused)

enum class Verdict : unsigned { Keep, ReleaseRoom, ReleaseBank, ReleaseMaxAge, ReleaseClipDone, ReleaseCap };

struct HoldState {
    bool roomSame;                    // the hold was filed in the room we are in
    bool bankSame;                    // the copy's motion bank is still the one it was filed with
    std::uint64_t ageMs;              // since the hold started
    bool peerOnCast;                  // the sender's (playback) pose still shows the cast motion
    std::uint64_t sincePeerChangeMs;  // since the sender's pose left the cast motion (0 while it is on it)
    bool copyOnCast;                  // the copy's own motion id is still the cast motion (its clip time is then comparable)
    bool haveSenderTime;              // the sender's last frame on the cast motion is known
    float senderLast;                 // the sender's last seen frame on the cast motion
    float copyTime;                   // the copy's frame in its current motion
    // The copy's cast clip loops at its own end (73 -> 5), so it may never reach the sender's last frame (the clip's
    // own end value, e.g. 75.0); without this the hold runs to its 600 ms cap, replaying the first frames of the cast.
    float clipToleranceFrames;        // the copy counts as at the sender's frame this many frames short of it (0 = exact, the old rule)
    bool copyWrapped;                 // the copy's cast clock fell by kWrapDrop+ frames since the hold began: the clip ended and looped
};

constexpr float kWrapDrop = 8.0f;         // a fall of this many frames in the copy's cast clock is a loop wrap, not a jitter
constexpr float kClipToleranceFrames = 1.5f;

// Keeps the highest frame the copy's cast clip showed and notes the wrap. Call once per evaluation while the copy is on the cast.
inline void TrackWrap(float& maxSeen, bool& wrapped, float copyTime) {
    if (copyTime + kWrapDrop < maxSeen) wrapped = true;
    if (copyTime > maxSeen) maxSeen = copyTime;
}

inline Verdict Decide(const HoldState& s) {
    if (!s.roomSame) return Verdict::ReleaseRoom;
    if (!s.bankSame) return Verdict::ReleaseBank;
    if (s.ageMs < kFreshMs) return Verdict::Keep;
    if (s.ageMs >= kMaxAgeMs) return Verdict::ReleaseMaxAge;
    if (s.peerOnCast) return Verdict::Keep;
    if (s.copyOnCast && s.copyWrapped) return Verdict::ReleaseClipDone;
    if (s.copyOnCast && s.haveSenderTime && s.copyTime >= s.senderLast - s.clipToleranceFrames) return Verdict::ReleaseClipDone;
    if (s.sincePeerChangeMs >= kCapAfterPeerMs) return Verdict::ReleaseCap;
    return Verdict::Keep;
}

// "Released while the copy's clip was still before the sender's last-seen frame": the cut the old rule made.
inline bool ReleasedEarly(Verdict v, const HoldState& s) {
    if (v == Verdict::Keep || v == Verdict::ReleaseClipDone) return false;
    return s.copyOnCast && s.haveSenderTime && s.copyTime < s.senderLast;
}

inline const char* Name(Verdict v) {
    switch (v) {
        case Verdict::Keep: return "kept";
        case Verdict::ReleaseRoom: return "room changed";
        case Verdict::ReleaseBank: return "the copy's bank changed";
        case Verdict::ReleaseMaxAge: return "max age";
        case Verdict::ReleaseClipDone: return "clip reached the sender's frame";
        case Verdict::ReleaseCap: return "cap after the sender's change";
    }
    return "?";
}

// The first clip after a released hold cross-fades from the cast's end pose instead of cutting to it. Short: under the
// copy clock's smallest catch-up seek.
constexpr float kAfterHoldBlend = 6.0f;

// Which copies came out of a hold and have not been given their next motion yet.
template <int N>
struct AfterHold {
    struct Entry {
        std::uint64_t actor, at;
        std::uint16_t room;
    };
    Entry e[N] = {};

    void Released(std::uint64_t actor, Verdict v, std::uint64_t now, std::uint16_t room) {
        if (v != Verdict::ReleaseClipDone && v != Verdict::ReleaseCap && v != Verdict::ReleaseMaxAge) return;
        int pick = 0;
        for (int i = 0; i < N; ++i) {
            if (e[i].actor == actor || !e[i].actor) {
                pick = i;
                break;
            }
            if (e[i].at < e[pick].at) pick = i;
        }
        e[pick] = Entry{actor, now, room};
    }
    // The blend for the motion the copy is given now: once per release, 0 = none.
    float TakeBlend(std::uint64_t actor, std::uint64_t now, std::uint16_t room) {
        for (Entry& x : e) {
            if (!actor || x.actor != actor) continue;
            const bool live = x.room == room && now - x.at <= kLedgerAgeMs;
            x = Entry{};
            return live ? kAfterHoldBlend : 0.0f;
        }
        return 0.0f;
    }
    void Clear() {
        for (Entry& x : e) x = Entry{};
    }
};

// One entry per recast spell, keyed by (actor, record): the copy a peer's spell was cast on and the game's cast record.
template <int N>
struct CastLedger {
    struct Entry {
        std::uint64_t actor, record, startedAt;
        std::uint32_t spell;
        std::uint16_t room;
        bool let, used;
    };
    Entry e[N] = {};

    static bool Stale(const Entry& x, std::uint64_t now, std::uint16_t room) {
        return x.room != room || now - x.startedAt > kLedgerAgeMs;
    }
    void Put(std::uint64_t actor, std::uint64_t record, std::uint32_t spell, std::uint64_t now, std::uint16_t room) {
        int pick = -1;
        for (int i = 0; i < N && pick < 0; ++i)
            if (e[i].used && e[i].actor == actor && e[i].record == record) pick = i;  // the game reused the pointer
        for (int i = 0; i < N && pick < 0; ++i)
            if (!e[i].used || Stale(e[i], now, room)) pick = i;
        if (pick < 0) {
            pick = 0;
            for (int i = 1; i < N; ++i)
                if (e[i].startedAt < e[pick].startedAt) pick = i;
        }
        e[pick] = Entry{actor, record, now, spell, room, false, true};
    }
    Entry* Find(std::uint64_t actor, std::uint64_t record, std::uint64_t now, std::uint16_t room) {
        for (int i = 0; i < N; ++i) {
            if (!e[i].used || e[i].actor != actor || e[i].record != record) continue;
            if (Stale(e[i], now, room)) {
                e[i].used = false;
                return nullptr;
            }
            return &e[i];
        }
        return nullptr;
    }
    // True once per recast: the first trigger of a live entry.
    bool TakeLet(std::uint64_t actor, std::uint64_t record, std::uint64_t now, std::uint16_t room) {
        Entry* x = Find(actor, record, now, room);
        if (!x || x->let) return false;
        x->let = true;
        return true;
    }
    void Clear() {
        for (int i = 0; i < N; ++i) e[i] = Entry{};
    }
};

}  // namespace kh2coop::spell_hold
