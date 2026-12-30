#pragma once
// The puzzle-piece merge rules (stock_sync.cpp carries them; plain code with no game memory in it, so
// tools/jigsaw_merge_test tests them offline).
//
// A Jiminy's Journal puzzle piece is one bit of the save: save+0x24A0 + 8 * puzzle + piece / 8, bit piece % 8 (6 puzzles x
// 8 bytes; puzzles 0-3 have 12 pieces, 4 and 5 have 48). The game sets it in exe+0x3E7570 (the golden crown lying in a
// room is a gimmick object, init exe+0x41AC80 / 0x41B1A0, update exe+0x41AD30 / 0x41B070: it checks the bit at its init,
// and a player touching it sets the bit and shows the "got" message in his own game only). Nothing else shares the bits,
// so a piece a friend took stayed in the friend's game. The bits are add-only: the party's pieces are the union.
#include <cstdint>
#include <cstring>

namespace kh2coop {

constexpr unsigned kJigsawBytes = 0x30;
constexpr std::uintptr_t kJigsawSaveOffset = 0x24A0;
constexpr unsigned kJigsawBits = kJigsawBytes * 8;

// The stock packet's version: 2 carried the counts and the key items, 3 adds the 48 puzzle bytes. A peer of another
// version drops the packet at its version check (an older peer never reads the new block), and so do we.
constexpr std::uint16_t kStockVersion = 3;
constexpr unsigned kStockSnapshotBytesV2 = 404;
// ... and the host's playthrough id (4 bytes, round 3: epoch and id arrive in the same packet, so a friend never sees one without the other).
constexpr unsigned kStockPlaythroughBytes = 4;
constexpr unsigned kStockSnapshotBytesV3 = kStockSnapshotBytesV2 + kJigsawBytes + kStockPlaythroughBytes;
constexpr bool StockPacketVersionOk(std::uint16_t version) { return version == kStockVersion; }

constexpr bool JigsawBitValid(unsigned bit) { return bit < kJigsawBits; }

// A change entry in the stock's transactions (cells are below 0x140; key items use 0x8000 | bit).
constexpr std::uint16_t kJigsawEntry = 0x4000;
constexpr bool IsJigsawEntry(std::uint16_t cell) { return (cell & 0xC000) == kJigsawEntry; }
constexpr unsigned JigsawEntryBit(std::uint16_t cell) { return cell & 0x3FFFu; }

// More new bits in one frame than a player can take: a load, not a pickup (the stock's rule for key items).
constexpr bool JigsawLooksLikeLoad(unsigned freshBits) { return freshBits > 16; }

// A real piece: puzzles 0-3 have 12, puzzles 4 and 5 have 48 (the other bits of a byte are unused).
constexpr bool JigsawPieceValid(unsigned bit) {
    return JigsawBitValid(bit) && ((bit >> 6) < 4 ? (bit & 63) < 12 : (bit & 63) < 48);
}

inline bool JigsawHas(const std::uint8_t* b, unsigned bit) { return b[bit >> 3] >> (bit & 7) & 1; }

// Add-only: sets a bit; true when it was new. A bit that is no real piece is never written.
inline bool JigsawSetBit(std::uint8_t* b, unsigned bit) {
    if (!JigsawPieceValid(bit) || JigsawHas(b, bit)) return false;
    b[bit >> 3] = static_cast<std::uint8_t>(b[bit >> 3] | (1u << (bit & 7)));
    return true;
}

// A friend's game: finds its own new bits by comparing the bytes every frame with the last it saw (the trap and
// exe+0x3E7570 both show up, whoever wrote them), and adds the host's at calm moments. Puzzle pieces and key items use
// the same rules (add-only bit sets that only the picker's game sets), so one class carries both; they differ in the
// entry's tag (0x4000 | bit for pieces, 0x8000 | bit for key items) and in which bits are real.
//
// Every bit the friend's own game set stays "ours to deliver" (mine_) for good while it is the same playthrough (only
// Forget and a playthrough change drop it); it is offered while the host's snapshot lacks it: queuing it in a
// transaction is not delivery (a host epoch change empties the queue, and a host reload lacks what it never saved, or
// saved and then lost). queued_ only stops one bit from going into every frame's transaction while the last one is
// still unacked.
//
// (a) Once the host's snapshot has shown a bit in the current host epoch (confirmed_), it is not offered again until
// the next epoch change (HostRestarted / Rebase / Forget clear confirmed_): a flag the game itself clears on the host
// is not given back for ever. (b) After an epoch change or a rebase nothing is offered until the first snapshot of the
// new epoch has arrived (held_); the snapshot carries the host's playthrough id, and the caller checks it
// (SetPlaythrough) before OnSnapshot, so a new-game clear always runs before any offer. Only the very first snapshot of
// a session may be missing (nothing was held yet: offered with no host block).
// A bit our own game sets anew (it was not set at the last poll) is a new pickup: it leaves confirmed_ and is offered.
//
// The playthrough rule: a bit a friend took is kept across the host's reloads of the SAME playthrough (a piece
// collected once is never lost to a reload) and CLEARED when the host's playthrough changes (a new game, a different
// save lineage): the old bits are not pushed into the new playthrough. The id is own_character.cpp's playthrough id.
template <unsigned N>
class OwnBitsFriend {
public:
    // A load of the host's stock (a save appeared, a join, the host started over): these bytes are the baseline, the old
    // snapshot is stale and the queue is gone. Our own undelivered bits are kept (see above): Forget() drops them.
    void Rebase(const std::uint8_t* own) {
        std::memcpy(seen_, own, N);
        HostRestarted();
    }
    // The host's stock started over (a new epoch, the same playthrough): the old snapshot is stale and the queue is gone,
    // but our own bytes are NOT a new baseline: a bit our game set since the last poll (maybe in this very frame) is still
    // new and joins mine_ at the next Poll (taking a new baseline here would swallow it and it would never be sent).
    void HostRestarted() {
        std::memset(queued_, 0, N);
        std::memset(confirmed_, 0, N);
        haveHost_ = false;
        held_ = everHost_;  // nothing is offered until the first snapshot of the new epoch (and its playthrough id) is in
    }
    // Our own game loaded a different save (or we joined): nothing of what we saw before is ours to deliver.
    void Forget(const std::uint8_t* own) {
        Rebase(own);
        std::memset(mine_, 0, N);
    }
    // The host's playthrough id (0 = unknown: never clears). The first id we see is recorded, no change; a different one
    // than the last known is a new playthrough: what we took in the old one is forgotten. Returns true when it was one.
    bool SetPlaythrough(std::uint32_t id, const std::uint8_t* own) {
        if (!id) return false;
        const bool changed = play_ && id != play_;
        play_ = id;
        if (changed) Forget(own);
        return changed;
    }
    // The host's block from its last snapshot.
    void OnSnapshot(const std::uint8_t* host) {
        std::memcpy(host_, host, N);
        for (unsigned i = 0; i < N; ++i) confirmed_[i] = static_cast<std::uint8_t>(confirmed_[i] | host[i]);
        haveHost_ = everHost_ = true;
        held_ = false;
    }
    // New bits in `own` since the last poll join mine_; the entries for the host are every bit of mine_ that `own` still
    // has, the host's last snapshot lacks and no unacked transaction carries (at most maxOut; the rest are offered next
    // time). pendingEmpty: every transaction we sent is acked, so what the snapshot lacks was lost (a host reload) and is
    // sent again. `fresh` counts every new bit (the load rule). Returns n, the entries written. tag: the entry's tag bits;
    // valid: false for a bit that is no real one (counted as fresh, never sent: the host would drop it and it would loop).
    unsigned Poll(const std::uint8_t* own, std::uint16_t* out, unsigned maxOut, unsigned& n, unsigned& fresh, bool pendingEmpty,
                  std::uint16_t tag, bool (*valid)(unsigned)) {
        n = fresh = 0;
        if (pendingEmpty && haveHost_) std::memset(queued_, 0, N);
        for (unsigned i = 0; i < N; ++i) {
            const unsigned f = own[i] & ~seen_[i] & 0xFFu;
            for (unsigned b = 0; b < 8 && f; ++b) fresh += f >> b & 1;
            mine_[i] = static_cast<std::uint8_t>(mine_[i] | f);
            confirmed_[i] = static_cast<std::uint8_t>(confirmed_[i] & ~f);  // a new pickup is a new event, whatever the host showed before
            seen_[i] = own[i];
            // mine_ is never trimmed by the host's snapshot: a piece the host showed and then lost (it reloaded its last save)
            // is ours to deliver again; only Forget() (our own load) or a playthrough change drops it.
            const unsigned send = held_ ? 0u : mine_[i] & own[i] & ~queued_[i] & ~confirmed_[i] &
                                  (haveHost_ ? ~static_cast<unsigned>(host_[i]) : ~0u) & 0xFFu;
            for (unsigned b = 0; b < 8 && send; ++b) {
                if (!(send >> b & 1)) continue;
                const unsigned bit = i * 8 + b;
                if (!valid(bit)) continue;
                if (n < maxOut) out[n++] = static_cast<std::uint16_t>(tag | bit);
            }
        }
        return n;
    }
    // The entries Poll returned went into a transaction: not offered again until it is acked or lost.
    void Commit(const std::uint16_t* sent, unsigned n) {
        for (unsigned i = 0; i < n; ++i) {
            const unsigned bit = sent[i] & 0x3FFFu;
            if (bit < N * 8) queued_[bit >> 3] = static_cast<std::uint8_t>(queued_[bit >> 3] | (1u << (bit & 7)));
        }
    }
    // The host's bits we lack, added to `own` (and seen: they are not ours to send). Returns how many.
    unsigned MergeHost(std::uint8_t* own) {
        if (!haveHost_) return 0;
        unsigned added = 0;
        for (unsigned i = 0; i < N; ++i) {
            const unsigned add = host_[i] & ~own[i] & 0xFFu;
            if (!add) continue;
            own[i] = static_cast<std::uint8_t>(own[i] | add);
            seen_[i] = static_cast<std::uint8_t>(seen_[i] | add);
            for (unsigned b = 0; b < 8; ++b) added += add >> b & 1;
        }
        return added;
    }
    bool HaveHost() const { return haveHost_; }
    bool Held() const { return held_; }

private:
    std::uint8_t seen_[N] = {};    // our bytes at the last poll
    std::uint8_t mine_[N] = {};    // bits our own game set (offered while the host's snapshot lacks them)
    std::uint8_t queued_[N] = {};  // of those, the ones an unacked transaction carries
    std::uint8_t host_[N] = {};
    std::uint8_t confirmed_[N] = {};  // bits the host's snapshots showed in this host epoch: not offered again until the next epoch
    std::uint32_t play_ = 0;       // the host's playthrough the bits above belong to (0: not known yet)
    bool haveHost_ = false;
    bool everHost_ = false;  // a snapshot was ever seen
    bool held_ = false;      // an epoch change / rebase happened and its first snapshot has not arrived: offer nothing
};

class JigsawFriend : public OwnBitsFriend<kJigsawBytes> {
public:
    unsigned Poll(const std::uint8_t* own, std::uint16_t* out, unsigned maxOut, unsigned& n, unsigned& fresh,
                  bool pendingEmpty = false) {
        return OwnBitsFriend<kJigsawBytes>::Poll(own, out, maxOut, n, fresh, pendingEmpty, kJigsawEntry, JigsawPieceValid);
    }
};

// Key items: the flags at save+kFlags, 0x20 bytes (stock_sync.cpp's kFlagBytes); entry 0x8000 | bit, delta +1.
constexpr unsigned kKeyItemBytes = 0x20;
constexpr std::uint16_t kKeyItemEntry = 0x8000;
constexpr bool KeyItemBitValid(unsigned bit) { return bit < kKeyItemBytes * 8; }

class KeyItemFriend : public OwnBitsFriend<kKeyItemBytes> {
public:
    unsigned Poll(const std::uint8_t* own, std::uint16_t* out, unsigned maxOut, unsigned& n, unsigned& fresh,
                  bool pendingEmpty = false) {
        return OwnBitsFriend<kKeyItemBytes>::Poll(own, out, maxOut, n, fresh, pendingEmpty, kKeyItemEntry, KeyItemBitValid);
    }
};

}  // namespace kh2coop
