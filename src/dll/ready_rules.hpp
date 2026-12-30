#pragma once
// The ready system's rules (docs/READY_MENU.md, implemented by ready_menu.cpp): plain code with no game memory in it, so
// tools/test_ready_rules.cpp tests them offline.
//
// After some scenes the game opens the full menu by itself, before a fight or the next part. Every player presses Ready
// there; when all are ready a short countdown runs, then every menu closes together. The host decides: friends report
// their seat, the host answers with the table of all seats, the phase and the time left.

#include <cstdint>

namespace kh2coop::ready {

constexpr int kSeats = 6;

enum class Seat : std::uint8_t {
    kNone,      // not in the party, or silent (a report); does not count (a table)
    kFree,      // no such menu, in the field and in control
    kBusy,      // no such menu yet: a scene still runs, or the room loads
    kChoosing,  // in the menu
    kReady,     // in the menu, said Ready
};
constexpr bool InMenu(Seat s) { return s == Seat::kChoosing || s == Seat::kReady; }

enum class Phase : std::uint8_t { kIdle, kWaiting, kCountdown, kGo };

constexpr unsigned kCountdownMs = 3000;
constexpr unsigned kStartAnywayMs = 30000;  // the host is ready this long and somebody still is not
constexpr unsigned kArriveMs = 10000;       // a player with no scene and no menu (or silent) is waited for this long
constexpr unsigned kGoHoldMs = 8000;        // GO stays up for a friend whose menu opens late
constexpr unsigned kResendMs = 200;
constexpr unsigned kSilenceMs = 3000;       // a report or a table older than this is gone
constexpr unsigned kHostGoneMs = 5000;      // a friend whose host says nothing this long may go on alone
constexpr unsigned kHostMovedMs = 700;      // a friend whose host stands in another room this long goes after it
static_assert(kSilenceMs >= 10 * kResendMs, "a few lost packets must not drop a player");

struct Report {
    bool here = false;  // in the party now
    Seat seat = Seat::kNone;
    std::uint32_t key = 0;  // which menu (place and next room), for the two menu seats
};

struct Table {
    Phase phase = Phase::kIdle;
    std::uint32_t key = 0;
    Seat seats[kSeats] {};
    unsigned leftMs = 0;       // of the countdown
    bool startAnyway = false;  // the host's row starts without the others now
};

class HostModel {
public:
    const Table& Now() const { return t_; }

    // Every frame on the host; seat 0 is the host. startPressed: the host picked Start Anyway.
    const Table& Update(std::uint64_t now, const Report (&r)[kSeats], bool startPressed) {
        if (t_.phase == Phase::kGo) {
            hostLeft_ = hostLeft_ || !InMenu(r[0].seat);
            const bool newMenu = hostLeft_ && InMenu(r[0].seat);  // the same place again (a lost fight)
            if (now - goAt_ < kGoHoldMs && !newMenu) return t_;
            t_ = Table {};
        }
        std::uint32_t key = 0;
        if (!PickKey(r, key)) {
            t_ = Table {};
            return t_;
        }
        if (t_.phase == Phase::kIdle || key != t_.key) {
            t_ = Table {};
            t_.phase = Phase::kWaiting;
            t_.key = key;
            openedAt_ = now;
            hostReadyAt_ = 0;
        }
        bool all = true;
        int others = 0;
        for (int i = 0; i < kSeats; ++i) {
            t_.seats[i] = View(r[i], now);
            if (t_.seats[i] == Seat::kNone) continue;
            all = all && t_.seats[i] == Seat::kReady;
            if (i) ++others;
        }
        if (t_.seats[0] != Seat::kReady) hostReadyAt_ = 0;
        else if (!hostReadyAt_) hostReadyAt_ = now ? now : 1;
        t_.startAnyway = !all && hostReadyAt_ && now - hostReadyAt_ >= kStartAnywayMs;
        if (!all) {
            t_.phase = Phase::kWaiting;
            t_.leftMs = 0;
            if (startPressed && t_.startAnyway) Go(now);
            return t_;
        }
        if (t_.phase != Phase::kCountdown) {
            t_.phase = Phase::kCountdown;
            countAt_ = now;
        }
        const std::uint64_t ran = now - countAt_;
        t_.leftMs = ran < kCountdownMs ? kCountdownMs - static_cast<unsigned>(ran) : 0;
        if (!others || !t_.leftMs) Go(now);  // nobody to wait for: at once
        return t_;
    }

private:
    // The menu the table is about: the host's own, else the one it already was about, else the first friend's.
    bool PickKey(const Report (&r)[kSeats], std::uint32_t& key) const {
        bool any = false;
        for (const Report& p : r) {
            if (!p.here || !InMenu(p.seat)) continue;
            if (&p == &r[0]) {
                key = p.key;
                return true;
            }
            if (!any || (t_.phase != Phase::kIdle && p.key == t_.key)) key = p.key;
            any = true;
        }
        return any;
    }
    Seat View(const Report& p, std::uint64_t now) const {
        if (!p.here) return Seat::kNone;
        if (InMenu(p.seat)) return p.key == t_.key ? p.seat : Seat::kBusy;
        if (p.seat == Seat::kBusy) return Seat::kBusy;
        return now - openedAt_ < kArriveMs ? Seat::kBusy : Seat::kNone;
    }
    void Go(std::uint64_t now) {
        t_.phase = Phase::kGo;
        t_.leftMs = 0;
        t_.startAnyway = false;
        goAt_ = now;
        hostLeft_ = false;
    }

    Table t_;
    std::uint64_t openedAt_ = 0, hostReadyAt_ = 0, countAt_ = 0, goAt_ = 0;
    bool hostLeft_ = false;
};

// A friend's own menu: whether it closes now, and whether it is the plain menu again (the host is gone).
struct FriendView {
    std::uint64_t now = 0, openedAt = 0;  // when our menu opened
    std::uint64_t heardAt = 0;            // the host's last table (0: none)
    std::uint64_t hostAwaySince = 0;      // the host stands in another room since then (0: it does not)
    std::uint32_t key = 0;
    bool ready = false;
};
constexpr bool HostGone(const FriendView& v) {
    const std::uint64_t since = v.heardAt > v.openedAt ? v.heardAt : v.openedAt;
    return v.now - since >= kHostGoneMs;
}
constexpr bool FriendCloses(const FriendView& v, const Table& host) {
    if (v.heardAt >= v.openedAt && v.heardAt && host.phase == Phase::kGo && host.key == v.key) return true;
    if (v.hostAwaySince && v.now - v.hostAwaySince >= kHostMovedMs) return true;
    return v.ready && HostGone(v);
}

// What the Ready row does when it is picked, and what it reads.
enum class Row : std::uint8_t { kReady, kCancel, kStartAnyway, kContinue };
constexpr Row RowFor(bool ready, bool startAnyway, bool hostGone) {
    if (hostGone) return Row::kContinue;
    if (!ready) return Row::kReady;
    return startAnyway ? Row::kStartAnyway : Row::kCancel;
}

// 3, 2, 1 for the countdown's text (never 0: the menus close instead).
constexpr unsigned CountdownDigit(unsigned leftMs) { return leftMs ? (leftMs + 999) / 1000 : 1; }

}  // namespace kh2coop::ready
