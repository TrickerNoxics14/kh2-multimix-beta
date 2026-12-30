// The last of an item, put on in two games at once (stock_sync.cpp). The host's bag decides: the first change to reach it
// wins. A friend's change says, per slot it filled or emptied, which cell the new item came from and which cell the old one
// went back to; when the new one is gone the host leaves that trade out (the old item is not added, nothing is taken) and
// tells the friend, whose game puts the old item back in the slot and confirms it. Until then the host owes that item: if
// the player leaves, or another game comes in under its number, it goes to the bag.
// Pure rules, no game access: built and run by tools/test_stock_swap.cpp.
#pragma once

#include <cstdint>

namespace kh2coop::stock_swap {

// A change entry: cell = kEntry | new cell, delta = slot << 9 | old cell. Stock cells are below 0x140.
constexpr std::uint16_t kEntry = 0x1000;
constexpr unsigned kNoCell = 0x1FF;  // the slot was or is empty, or that side moved nothing in the stock
constexpr unsigned kSlots = 30;      // own_rules.hpp's 22 worn slots, then the 8 battle item slots
constexpr unsigned kCellCount = 0x140;

constexpr bool IsSwap(std::uint16_t cell) { return (cell & 0xF000) == kEntry; }
constexpr unsigned NewCell(std::uint16_t cell) { return cell & 0x1FFu; }
constexpr unsigned OldCell(std::int16_t delta) { return static_cast<std::uint16_t>(delta) & 0x1FFu; }
constexpr unsigned SlotOf(std::int16_t delta) { return static_cast<std::uint16_t>(delta) >> 9; }
constexpr std::uint16_t Cell(unsigned newCell) { return static_cast<std::uint16_t>(kEntry | newCell); }
constexpr std::int16_t Delta(unsigned slot, unsigned oldCell) { return static_cast<std::int16_t>(slot << 9 | oldCell); }

// What the host remembers of a player's slot after refusing its trade: the friend's next change may still hand back the
// item it never got (`cell`); what it really gives back is the one it wore before (`back`).
struct Held {
    std::uint16_t cell = kNoCell, back = kNoCell;
};

struct Refused {
    std::uint8_t slot = 0;
    std::uint16_t cell = kNoCell, back = kNoCell;
};

// Settles the trades of one friend change against the host's counts, before the change is added: e[0..n) is rewritten in
// place (entries may be added, up to `cap`). held: that player's kSlots. Returns how many trades were refused (in out).
// gone: the sender has left, nobody is there to put an old item back, so nothing is refused and the counts apply as sent.
template <typename Entry>
unsigned Settle(const std::uint8_t* counts, Entry* e, unsigned& n, unsigned cap, Held* held, Refused (&out)[kSlots],
                bool gone = false) {
    const auto add = [&](unsigned cell, int d) {
        if (cell >= kCellCount) return;
        for (unsigned i = 0; i < n; ++i)
            if (e[i].cell == cell) {
                e[i].delta = static_cast<std::int16_t>(e[i].delta + d);
                return;
            }
        if (n < cap) e[n++] = {static_cast<std::uint16_t>(cell), static_cast<std::int16_t>(d)};
    };
    unsigned refused = 0;
    const unsigned total = n;
    for (unsigned i = 0; i < total; ++i) {
        if (!IsSwap(e[i].cell)) continue;
        const unsigned slot = SlotOf(e[i].delta), cell = NewCell(e[i].cell);
        unsigned old = OldCell(e[i].delta);
        if (slot >= kSlots) continue;
        if (held[slot].cell != kNoCell && held[slot].cell == old) {  // handing back what it never had
            add(old, -1);
            old = held[slot].back;
            add(old, 1);
        }
        held[slot] = {};
        if (cell >= kCellCount || gone) continue;
        int want = counts[cell];
        for (unsigned k = 0; k < n; ++k)
            if (e[k].cell == cell) want += e[k].delta;
        if (want >= 0) continue;
        add(cell, 1);
        add(old, -1);
        held[slot] = {static_cast<std::uint16_t>(cell), static_cast<std::uint16_t>(old)};
        out[refused++] = {static_cast<std::uint8_t>(slot), static_cast<std::uint16_t>(cell), static_cast<std::uint16_t>(old)};
    }
    return refused;
}

// The old items the host still owes this player go to the bag, and nothing is remembered of its slots.
inline unsigned Return(std::uint8_t* counts, Held* held) {
    unsigned returned = 0;
    for (unsigned s = 0; s < kSlots; ++s) {
        if (held[s].cell != kNoCell && held[s].back < kCellCount && counts[held[s].back] < 99) {
            ++counts[held[s].back];
            ++returned;
        }
        held[s] = {};
    }
    return returned;
}

// Each join or load of a friend's game has its own stamp, sent with its changes: under a new one the slots were written
// without any trade, so what was remembered of them is over.
inline void NewStamp(std::uint8_t* counts, Held* held, std::uint16_t& seen, std::uint16_t stamp) {
    if (seen == stamp) return;
    Return(counts, held);
    seen = stamp;
}

// A friend: one trade of its own, kept until it can no longer be refused.
struct Trade {
    std::uint32_t seq = 0;  // the change it went out in (0: a free place)
    std::uint8_t slot = 0;
    std::uint16_t before = 0, after = 0;  // item ids in the slot
    bool loan = false;                    // `before` was a copy of the host's (stock_sync.cpp's loans)
    bool refused = false;                 // the slot still has to get `before` back
};

// A new trade into the ring. One made before the slot got its old item back really started from that item.
inline void Keep(Trade* t, unsigned count, unsigned& at, Trade add) {
    for (unsigned i = 0; i < count; ++i)
        if (t[i].seq && t[i].refused && t[i].slot == add.slot && t[i].after == add.before) {
            add.before = t[i].before;
            add.loan = t[i].loan;
            t[i] = {};
        }
    t[at++ % count] = add;
}

// The host refused (seq, slot). A later trade that took the slot on from the refused item really started from the one
// before. Returns false when there is no such trade (already handled).
inline bool Refuse(Trade* t, unsigned count, std::uint32_t seq, unsigned slot) {
    for (unsigned i = 0; i < count; ++i) {
        if (t[i].seq != seq || t[i].slot != slot || t[i].refused) continue;
        t[i].refused = true;
        for (unsigned k = 0; k < count; ++k)
            if (t[k].seq > seq && t[k].slot == slot && t[k].before == t[i].after) {
                t[k].before = t[i].before;
                t[k].loan = t[i].loan;
            }
        return true;
    }
    return false;
}

enum class Back : std::uint8_t {
    Leave,  // nothing to do: a later trade of the slot settles it at the host
    Slot,   // the slot gets `before` again
    Bag,    // the slot moved on by itself: `before` goes to the bag
};

// Where a refused trade's old item goes. now: what the slot holds. A battle item slot can empty without a trade (the item
// used up with none in stock), so an empty one takes the old item back too.
inline Back PutBack(const Trade* t, unsigned count, const Trade& refused, std::uint16_t now) {
    constexpr unsigned kBattleSlot = kSlots - 8;
    const Trade* next = nullptr;
    for (unsigned k = 0; k < count; ++k)
        if (t[k].seq > refused.seq && t[k].slot == refused.slot && (!next || t[k].seq < next->seq)) next = &t[k];
    if (next)  // Refuse() and Keep() made a trade that went on from the refused item start from `before`
        return next->before == refused.before || !refused.before || refused.loan ? Back::Leave : Back::Bag;
    if (now == refused.after || (refused.slot >= kBattleSlot && !now)) return Back::Slot;
    return Back::Leave;
}

}  // namespace kh2coop::stock_swap
