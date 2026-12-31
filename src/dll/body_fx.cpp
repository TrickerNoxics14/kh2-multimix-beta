// The effects on a player's Sora and Keyblades, the same on his copy in every game.
//
// A copy starts its effects by itself, from the motions it plays, and other modules end some of them by their own clocks.
// So a copy could lose what goes on in its player's game: the glow on a Drive Form's hands and feet lasts as long as the
// form, and was ended here 1.5 s after the Drive with the white shine of the change. Now his game says what runs on him
// (every follower of his Sora's and his Keyblades' effect groups, by its number in their files), and the copy here follows
// that list (body_fx_rules.hpp). A burst that stands at a place of its own comes with own_fx.cpp and hit_fx_mirror.cpp.
#include "body_fx.hpp"

#include <windows.h>

#include "ally_moves.hpp"
#include "avatar_link.hpp"
#include "body_fx_rules.hpp"
#include "common.hpp"
#include "effect_gate.hpp"
#include "form_look.hpp"
#include "limit_figure_rules.hpp"
#include "limit_sync.hpp"
#include "offsets.hpp"
#include "own_fx.hpp"
#include "party_link.hpp"
#include "puppet.hpp"
#include "summon_sync.hpp"

namespace kh2coop {
namespace {

using Addr = std::uintptr_t;
using body_fx::Entry;
using body_fx::Packet;
using body_fx::Track;

constexpr Addr kDecode = static_cast<Addr>(::kh2coop::offsets::kDecodeHandle);
constexpr Addr kNow = static_cast<Addr>(::kh2coop::offsets::kNow);
constexpr Addr kFade = 0x2BE8E0;  // (effect): no new particles, the old ones fade
constexpr Addr kEndAtOnce = 0x2BE8A0;
constexpr Addr kActorRow = 0x918, kActorWeapons = 0xD60, kActorGroup = 0x80;
constexpr Addr kGroupFile = 0, kGroupFollowers = 0x18;
constexpr Addr kFollowerEffect = 0x40, kFollowerEntry = 0x48, kFollowerNext = 0x74;
constexpr Addr kFileCount = 8, kFileEntries = 0x10, kEntrySize = 0x50, kEntryNumber = 2;
constexpr Addr kEffectFlags = 0xC, kEffectPart = 0x30;
constexpr std::uint32_t kEnded = 0x100000, kPlaysOut = body_fx::kOverFlag;
constexpr int kTracks = 96;
constexpr const char* kWhose[] = {"player 1's", "player 2's", "player 3's", "player 4's", "player 5's", "player 6's"};
static_assert(sizeof(kWhose) / sizeof(kWhose[0]) == kPartyPlayerCount);

bool g_on = false;
struct Friend {
    Packet last {};
    Addr ours[kTracks] = {};  // effects started or faded here: nobody else ends them
    std::uint64_t heardAt = 0;
    Track track[kTracks] = {};
    Addr copy = 0;
    std::uint32_t object = 0;
    bool follows = false;
};
Friend g_friend[kPartyPlayerCount];
Friend g_ally[body_fx::kAllies];  // Donald and Goofy, or a story partner
unsigned g_allyFrom[body_fx::kAllies] = {};  // whose game said so last
Friend g_figure[kPartyPlayerCount][body_fx::kLimitFigures];
Packet g_sent[body_fx::kBodies] = {};
std::uint64_t g_sentAt[body_fx::kBodies] = {};
std::uint32_t g_counter = 0;
static_assert(body_fx::kAllies == kAllyPlaces && body_fx::kLimitFigures == limit_figure::kFigures);
unsigned g_started = 0, g_ended = 0, g_full = 0;

template <class T>
T Get(Addr at) {
    return *reinterpret_cast<const volatile T*>(at);
}

std::uint32_t ObjectOf(Addr actor) {
    const Addr row = actor ? Get<Addr>(actor + kActorRow) : 0;
    return row ? Get<std::uint32_t>(row) : 0;
}

// 0 while another actor heads the game's list: with no Sora in the room (after a Game Over, before a fight picked from a menu)
// that is a small placeholder, and its memory ends before the place of a Sora's Keyblades.
Addr OwnSora() {
    const Addr first = Get<Addr>(GameBase() + static_cast<Addr>(::kh2coop::offsets::kListHead));
    return first && ProxyIsFieldPlayer(first) ? first : 0;
}

// A Limit's figure is a plain actor: no Keyblades, and its memory ends before their place.
int PartsOf(int who) { return who >= body_fx::kFirstFigure ? 1 : body_fx::kParts; }

Addr PartOf(Addr sora, int part) { return part == 0 ? sora : Get<Addr>(sora + kActorWeapons + 8 * static_cast<Addr>(part - 1)); }

// visit(number, effect) for every living effect that follows `actor` and comes from its present effects file.
template <class Visit>
void EachOn(Addr actor, Visit&& visit) {
    if (!actor) return;
    const Addr group = actor + kActorGroup, file = Get<Addr>(group + kGroupFile);
    const int count = file ? Get<int>(file + kFileCount) : 0;
    if (count <= 0 || count > 4096) return;
    const Addr first = file + kFileEntries, end = first + kEntrySize * static_cast<Addr>(count);
    Addr f = Get<Addr>(group + kGroupFollowers);
    for (int n = 0; f && n < 256; ++n) {
        const Addr effect = Get<Addr>(f + kFollowerEffect), entry = Get<Addr>(f + kFollowerEntry);
        const std::uint32_t next = Get<std::uint32_t>(f + kFollowerNext);
        if (effect && entry >= first && entry < end && !(Get<std::uint32_t>(effect + kEffectFlags) & kEnded) && Get<Addr>(effect + kEffectPart))
            visit(Get<std::uint16_t>(entry + kEntryNumber), effect);
        f = next ? reinterpret_cast<Addr(__fastcall*)(std::uint32_t)>(GameBase() + kDecode)(next) : 0;
    }
}

// An effect whose particles are all gone waits for whoever started it to end it, and an actor that still has one is never
// taken away by the game: Donald left for a summon and stayed "leaving" for good. So what is started or faded here is ended here.
template <class Mine>
int EndOver(Addr actor, Mine&& mine) {
    if (!actor) return 0;
    int ended = 0;
    Addr f = Get<Addr>(actor + kActorGroup + kGroupFollowers);
    for (int n = 0; f && n < 256; ++n) {
        const Addr effect = Get<Addr>(f + kFollowerEffect);
        const std::uint32_t next = Get<std::uint32_t>(f + kFollowerNext);
        if (effect && body_fx::Over(Get<std::uint32_t>(effect + kEffectFlags), Get<Addr>(effect + kEffectPart) != 0) && mine(effect)) {
            reinterpret_cast<void(__fastcall*)(Addr)>(GameBase() + kEndAtOnce)(effect);
            ++ended;
        }
        f = next ? reinterpret_cast<Addr(__fastcall*)(std::uint32_t)>(GameBase() + kDecode)(next) : 0;
    }
    return ended;
}

void SendOurs(int who, Addr body, std::uint64_t now) {
    Packet& last = g_sent[who];
    if (!body && (who < body_fx::kFirstFigure || !last.count)) return;  // a figure that went: one empty list, or the next one gets its effects
    Packet pkt {};
    pkt.who = static_cast<std::uint8_t>(who);
    pkt.object = body ? static_cast<std::uint16_t>(ObjectOf(body)) : last.object;
    pkt.room = Get<std::uint16_t>(GameBase() + kNow);
    for (int part = 0; body && part < PartsOf(who); ++part)
        EachOn(PartOf(body, part), [&](std::uint16_t number, Addr effect) {
            for (int k = 0; k < pkt.count; ++k)
                if (pkt.entry[k].number == number && pkt.entry[k].part == part) return;
            if (pkt.count >= body_fx::kMaxEntries || number > body_fx::kMaxNumber) {
                if (g_full++ < 4) LogLine("body effects: more than %d run on one body: number %u is not sent", body_fx::kMaxEntries, number);
                return;
            }
            pkt.entry[pkt.count++] = {number, static_cast<std::uint8_t>(part), static_cast<std::uint8_t>(Get<std::uint32_t>(effect + kEffectFlags) & kPlaysOut)};
        });
    if (!pkt.object) return;
    const bool changed = pkt.count != last.count || pkt.object != last.object || pkt.room != last.room ||
                         std::memcmp(pkt.entry, last.entry, pkt.count * sizeof(Entry)) != 0;
    if (now - g_sentAt[who] < (changed ? 30 : pkt.count ? body_fx::kSendMs : body_fx::kSendEmptyMs)) return;
    pkt.tag = body_fx::kTag;
    pkt.ver = body_fx::kVersion;
    pkt.build = NetLinkBuild();
    pkt.counter = ++g_counter;
    g_sentAt[who] = now;
    last = pkt;
    NetLinkSendRaw(&pkt, body_fx::PacketBytes(pkt.count));
}

Track* TrackOf(Friend& f, std::uint16_t number, int part, std::uint64_t now) {
    Track* free = nullptr;
    for (Track& t : f.track) {
        if (t.used && t.number == number && t.part == part) return &t;
        if (!free && (!t.used || body_fx::Forget(t, now))) free = &t;
    }
    if (free) *free = Track {true, number, static_cast<std::uint8_t>(part)};
    return free;
}

// `whose`: for the log.
void Follow(const char* whose, Addr copy, Friend& f, std::uint64_t now, int who = 0) {
    const int parts = PartsOf(who);
    const std::uint32_t object = ObjectOf(copy);
    if (copy != f.copy || object != f.object) {
        for (Track& t : f.track) t = Track {};
        for (Addr& effect : f.ours) effect = 0;
        f.copy = copy;
        f.object = object;
    }
    f.follows = copy && f.heardAt && now - f.heardAt <= body_fx::kFreshMs && f.last.room == Get<std::uint16_t>(GameBase() + kNow) &&
                f.last.object == object && !FormSkinActorPending(copy);
    for (int part = 0; copy && part < parts; ++part)
        EndOver(PartOf(copy, part), [&](Addr effect) {
            for (Addr& ours : f.ours)
                if (ours == effect) return ours = 0, true;
            return false;
        });
    if (!f.follows || !FieldEffectCreateAllowed(ReadEffectMode(GameBase()))) return;
    Addr running[kTracks] = {};
    for (int part = 0; part < parts; ++part)
        EachOn(PartOf(copy, part), [&](std::uint16_t number, Addr effect) {
            if (Track* t = TrackOf(f, number, part, now)) {
                body_fx::Here(*t, now);
                running[t - f.track] = effect;
                if (t->tries || t->faded) f.ours[t - f.track] = effect;
            }
        });
    bool listed[kTracks] = {};
    bool once[kTracks] = {};
    for (int k = 0; k < f.last.count; ++k)
        if (Track* t = TrackOf(f, f.last.entry[k].number, f.last.entry[k].part, now)) {
            body_fx::Listed(*t, now);
            listed[t - f.track] = true;
            once[t - f.track] = f.last.entry[k].once != 0;
        }
    for (int k = 0; k < kTracks; ++k) {
        Track& t = f.track[k];
        if (!t.used) continue;
        if (body_fx::StartNow(t, listed[k], running[k] != 0, now, who >= body_fx::kFirstFigure ? 0 : body_fx::kWaitMs)) {
            ++t.tries;
            t.triedAt = now;
            const Addr body = PartOf(copy, t.part);
            const bool made = body && OwnFxStartOn(body, t.number, once[k]);
            if (g_started++ < 40)
                LogLine("body effects: %s effect %u (part %d) ran there and not here: %s", whose, t.number, t.part,
                    made ? "started" : "the copy has none with that number");
            if (!made) t.tries = body_fx::kMaxTries;
        } else if (body_fx::EndNow(t, listed[k], running[k] != 0, now)) {
            if (g_ended++ < 40) LogLine("body effects: %s effect %u (part %d) is over there: %s", whose, t.number, t.part, body_fx::EndHard(t) ? "still here, ended" : "it fades here");
            const Addr effect = running[k];
            reinterpret_cast<void(__fastcall*)(Addr)>(GameBase() + (body_fx::EndHard(t) ? kEndAtOnce : kFade))(effect);
            ++t.faded;
            f.ours[k] = effect;
            t.hereSince = now;  // its particles fade: no second time at once
        }
    }
}

void Forget(Friend& f) {
    for (Track& t : f.track) t = Track {};
    for (Addr& effect : f.ours) effect = 0;
    f.copy = 0;
    f.follows = false;
}

// The allies: the game that drives one says what runs on him, the others show it. That is the host's, or for as long as a
// friend's Limit runs, that friend's for his partner.
void AlliesFrame(std::uint64_t now) {
    __try {
        for (int i = 0; i < kAllyPlaces; ++i) {
            if (NetLinkIsHost() || LimitShareOwnLimitPlaying()) SendOurs(1 + i, AllyMovesOursAt(i), now);
            Follow(i ? "the second ally's" : "the first ally's", AllyMovesShown(g_ally[i].last.object), g_ally[i], now);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static unsigned faults = 0;
        if (faults++ < 4) LogLine("body effects: a frame of the allies faulted (%u)", faults);
        for (Friend& f : g_ally) Forget(f);
    }
}

void FiguresFrame(std::uint64_t now) {
    __try {
        for (int i = 0; i < body_fx::kLimitFigures; ++i) {
            const int who = body_fx::kFirstFigure + i;
            SendOurs(who, LimitFigureOwn(i), now);
            for (unsigned p = 0; p < kPartyPlayerCount; ++p)
                if (p != NetLinkPlayerId()) Follow("a Limit figure's", LimitFigureStandIn(p, i), g_figure[p][i], now, who);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static unsigned faults = 0;
        if (faults++ < 4) LogLine("body effects: a frame of the Limits' figures faulted (%u)", faults);
        for (auto& figures : g_figure)
            for (Friend& f : figures) Forget(f);
    }
}

}  // namespace

void BodyFxInit() {
    g_on = SettingInt("KH2COOP_BODY_FX", 1) != 0;
    if (!g_on) LogLine("body effects: off (KH2COOP_BODY_FX=0): a copy keeps only what its own motions start");
}

void BodyFxOnPacket(const char* buf, int n) {
    if (!g_on) return;
    Packet pkt;
    if (!body_fx::Read(buf, n, NetLinkBuild(), pkt)) return;
    const unsigned sender = NetLinkReceivePlayerId();
    if (sender >= kPartyPlayerCount || sender == NetLinkPlayerId()) return;
    const bool figure = pkt.who >= body_fx::kFirstFigure;
    int ally = pkt.who && !figure ? pkt.who - 1 : -1;
    for (int k = 0; ally >= 0 && k < body_fx::kAllies; ++k)
        if (g_ally[k].last.object == pkt.object) ally = k;  // each game has its own order of them
    Friend& f = figure ? g_figure[sender][pkt.who - body_fx::kFirstFigure] : ally >= 0 ? g_ally[ally] : g_friend[sender];
    const std::uint64_t now = GetTickCount64();
    const bool other = ally >= 0 && f.heardAt && g_allyFrom[ally] != sender;
    if (other && !body_fx::TakeAlly(sender, g_allyFrom[ally], now - f.heardAt)) return;
    if (ally >= 0) g_allyFrom[ally] = sender;
    if (f.heardAt && !other && pkt.counter <= f.last.counter && pkt.counter + 64 >= f.last.counter && now - f.heardAt <= body_fx::kFreshMs) return;  // an older one
    f.last = pkt;
    f.heardAt = now;
}

int BodyFxFreeLeaving(std::uintptr_t actor) {
    if (!g_on) return 0;
    __try {
        return EndOver(actor, [](Addr) { return true; });
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

bool BodyFxFollows(std::uintptr_t copy) {
    if (!g_on || !copy) return false;
    for (const Friend& f : g_friend)
        if (f.copy == copy) return f.follows;
    return false;
}

void BodyFxFrame(bool roomTransition) {
    if (!g_on || !GameBase()) return;
    if (roomTransition) {
        for (Friend& f : g_friend) Forget(f);
        for (Friend& f : g_ally) Forget(f);
        for (auto& figures : g_figure)
            for (Friend& f : figures) Forget(f);
        return;
    }
    const std::uint64_t now = GetTickCount64();
    __try {
        SendOurs(0, OwnSora(), now);
        for (unsigned p = 0; p < kPartyPlayerCount; ++p)
            if (p != NetLinkPlayerId()) Follow(kWhose[p], SummonSyncCopyOfPlayer(p), g_friend[p], now);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static unsigned faults = 0;
        if (faults++ < 4) LogLine("body effects: a frame faulted (%u)", faults);
        for (Friend& f : g_friend) Forget(f);
    }
    AlliesFrame(now);
    FiguresFrame(now);
}

}  // namespace kh2coop
