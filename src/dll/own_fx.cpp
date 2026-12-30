// The effects of our Sora and our summon that no move of theirs starts, shown in the other games.
//
// A friend's game shows our summon as a stand-in without a script (summon_sync.cpp). Its motions start their own
// effects there, but Peter Pan's flight and fairy dust, Stitch's shots, Genie's sparkles and Chicken Little's balls are
// started by their scripts, so without this no friend sees them. Nor the light of a Drive Form's end, and only
// sometimes that of its start: the copy puts the form on a moment later.
//
// Sender: every effect goes through exe+0x2C6B30(group, number, a, b, c, body). One that a script (or Stitch's own
// code) starts in our summon's group, or in the group of an object it made, is noted while it runs. The list goes out
// 30 times a second, and at once when one starts: its number in the effects file, the body it follows, or its place
// when it follows none.
// Receiver: the same effect in the stand-in's group (own_fx_rules.hpp says when), moved, and let go when it left the
// list. An object the summon made has no actor here: its effect runs in the stand-in's group from the object's own
// file, at the place the packet says.
//
// The light of an item goes the same way: the game looks for "Sora" and finds ours, so a Potion used on a friend would
// shine on our own Sora and nobody else would see one. A player who gets up again has the Potion's light round the
// whole body.
#include "own_fx.hpp"

#include <windows.h>

#include <intrin.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iterator>

#include "avatar_link.hpp"
#include "common.hpp"
#include "effect_gate.hpp"
#include "form_look.hpp"
#include "offsets.hpp"
#include "own_fx_rules.hpp"
#include "party_link.hpp"
#include "puppet.hpp"
#include "motion_mirror.hpp"
#include "summon_sync.hpp"

namespace kh2coop {
namespace {

using Addr = std::uintptr_t;
using own_fx::Item;
using own_fx::Packet;

constexpr Addr kStart = 0x2C6B30;
constexpr std::uint8_t kStartBytes[] = {0x40, 0x56, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x58, 0x48, 0x8B, 0x01, 0x48, 0x8B, 0xF1};
constexpr Addr kLetGo = 0x2BE8F0;  // (effect): no new particles, the old ones fade
constexpr Addr kEndNow = 0x2BE8A0;  // (effect): gone at once, its particles too
constexpr Addr kCommonEffects = 0x2AE7508;  // the group of the effects every room has (exe+0x3F6590)
constexpr Addr kItemsRunning = 0x2AE75B0, kItemNext = 0x18, kItemNumber = 4, kItemUser = 8;  // the items used now; +0 seconds left
constexpr Addr kCharacterOf = 0x3B5B20, kActorOfCharacter = 0x3D5C70;  // (actor) -> character, (character) -> party member
constexpr Addr kNow = static_cast<Addr>(::kh2coop::offsets::kNow);
constexpr Addr kDecode = static_cast<Addr>(::kh2coop::offsets::kDecodeHandle);

// An actor's effect group (+0x80): its effects file, the entries, the particle data, the followers (one per effect).
constexpr Addr kActorRow = 0x918;
constexpr Addr kActorMotion = 0x180;
constexpr Addr kActorWeapons = 0xD60;  // two weapon actors
constexpr Addr kLimitGroup = 0x18;  // of the running Limit's object (limit_sync.cpp reads its followers at +0x30)
constexpr Addr kActorGroup = 0x80, kGroupFile = 0, kGroupEntries = 8, kGroupData = 0x10, kGroupFollowers = 0x18;
constexpr Addr kFileCount = 8, kFileDataAt = 0xC, kFileEntries = 0x10, kEntrySize = 0x50, kEntryNumber = 2, kEntryFlags = 0x10;
constexpr std::uint32_t kEntryFollows = 1, kEntryFollowBits = 0x10021;  // follows a body; with its motion's clock; as a ribbon
constexpr Addr kFollowerEffect = 0x40, kFollowerNext = 0x74, kFollowerPlace = 0x30;  // the body's matrix lies at +0
constexpr Addr kEffectFlags = 0xC, kEffectPart = 0x30, kPartPos = 0, kPartRot = 0x10, kPartScale = 0x20;

using StartFn = Addr(__fastcall*)(Addr group, std::uint32_t number, std::uint64_t a, std::uint64_t b, std::uint32_t c, Addr body);
StartFn g_realStart = nullptr;
bool g_on = false;
bool g_ours = false;  // a start of our own (a friend's effect): never noted
bool g_callers = false;  // KH2COOP_FX_CALLERS=1 (testing): who starts which effect of our Sora and our summon, once each

struct Running {  // one of ours
    std::uint32_t serial;
    Addr effect, group;
    std::uint64_t since;
    std::uint16_t number, object, c;
    std::uint8_t from, to, a, b;
    bool placed, follows, motion, revive;
};
Running g_running[own_fx::kMaxItems] = {};
std::uint32_t g_serial = 0, g_counter = 0;
bool g_new = false;
int g_emptyLeft = 0;
unsigned g_frame = 0, g_noted = 0, g_full = 0, g_refused = 0, g_lost = 0;

struct Shown {  // one of a friend's
    std::uint32_t serial;
    Addr effect, group;
    bool letGo, helper;
};
struct Since {  // a body and when it was first here
    Addr actor;
    std::uint32_t object;
    std::uint64_t at;
    void See(Addr nowActor, std::uint32_t nowObject, std::uint64_t time) {
        if (nowActor != actor || nowObject != object) *this = {nowActor, nowObject, time};
    }
};
Since g_body[3] = {};  // our two summons, our Sora
struct Friend {
    Since body[3] = {};  // the same of theirs here
    Packet last {};
    std::uint64_t heardAt = 0;
    own_fx::Known known;
    own_fx::SelfStarted self;
    Shown shown[own_fx::kMaxItems] = {};
};
Friend g_friend[kPartyPlayerCount];
unsigned g_started = 0, g_missing = 0;
Addr g_boundBy = 0;  // OwnFxStartedBy
bool g_share = false;  // OwnFxShare
bool g_hideStage = true;  // KH2COOP_SUMMON_STAGE=1: a friend's summon brings its stage here too, as before
unsigned g_stages = 0;

template <class T>
T Get(Addr at) {
    return *reinterpret_cast<const volatile T*>(at);
}
template <class T>
void Put(Addr at, T v) {
    *reinterpret_cast<volatile T*>(at) = v;
}
Addr Decode(std::uint32_t handle) { return reinterpret_cast<Addr(__fastcall*)(std::uint32_t)>(GameBase() + kDecode)(handle); }
std::uint16_t RoomNow() { return Get<std::uint16_t>(GameBase() + kNow); }

Addr EntryOf(Addr file, std::uint16_t number) {
    const int count = Get<int>(file + kFileCount);
    for (int k = 0; k < count && k < 4096; ++k) {
        const Addr entry = file + kFileEntries + kEntrySize * static_cast<Addr>(k);
        if (Get<std::uint16_t>(entry + kEntryNumber) == number) return entry;
    }
    return 0;
}

Addr OwnSora() { return Get<Addr>(GameBase() + static_cast<Addr>(::kh2coop::offsets::kListHead)); }
std::uint32_t ObjectOf(Addr actor) {
    const Addr row = actor ? Get<Addr>(actor + kActorRow) : 0;
    return row ? Get<std::uint32_t>(row) : 0;
}
void Resize(Addr effect, float size) {
    const Addr part = Get<Addr>(effect + kEffectPart);
    for (int k = 0; part && k < 3; ++k) Put<float>(part + kPartScale + 4 * k, size);
}
int BodyOf(std::uint8_t from) { return from == own_fx::kSora ? 2 : from == own_fx::kSummon1 ? 1 : 0; }

// ---- our own

void Keep(Running r) {
    r.serial = ++g_serial;
    Running* slot = &g_running[0];
    for (Running& x : g_running) {
        if (!x.serial) {
            slot = &x;
            break;
        }
        if (x.motion != slot->motion ? x.motion : x.serial < slot->serial) slot = &x;  // one of a motion goes first
    }
    if (slot->serial && r.motion) return;
    if (slot->serial && !slot->motion && g_full++ < 4)
        LogLine("summon effects: more than %d run at once: number %u is no longer sent", own_fx::kMaxItems, slot->number);
    *slot = r;
    g_new = true;
}

void Note(Addr effect, Addr group, std::uint32_t number, std::uint64_t a, std::uint64_t b, std::uint32_t c, Addr body, Addr caller) {
    std::uint32_t object[2] = {};
    const Addr summon[2] = {SummonSyncOwnActor(0, object[0]), SummonSyncOwnActor(1, object[1])};
    const Addr sora = OwnSora();
    const Addr limit = Get<Addr>(GameBase() + static_cast<Addr>(::kh2coop::offsets::kRunningLimit));
    Running r {};
    if (sora && group == sora + kActorGroup) {
        r.from = own_fx::kSora;
        r.object = static_cast<std::uint16_t>(ObjectOf(sora));
        if (!r.object) return;
    } else if (limit && group == limit + kLimitGroup) r.from = own_fx::kLimit;
    else if (!summon[0] && !summon[1]) return;
    else if (summon[0] && group == summon[0] + kActorGroup) r.from = own_fx::kSummon0;
    else if (summon[1] && group == summon[1] + kActorGroup) r.from = own_fx::kSummon1;
    else {
        const std::uint32_t helper = own_fx::HelperOf(object[0]);
        if (!helper || SummonSyncObjectOf(group - kActorGroup) != helper) return;
        r.from = own_fx::kHelper;
        r.object = static_cast<std::uint16_t>(helper);
    }
    const std::uint64_t now = GetTickCount64();
    if (r.from != own_fx::kHelper && r.from != own_fx::kLimit && caller == own_fx::kMotionCaller) {
        const Since& was = g_body[BodyOf(r.from)];
        const Addr actor = r.from == own_fx::kSora ? sora : summon[r.from];
        r.motion = was.actor != actor || was.object != ObjectOf(actor) || now - was.at < own_fx::kNewBodyMs;
    }
    if (!r.motion && !g_share && !own_fx::SharedCaller(static_cast<own_fx::From>(r.from), caller, limit != 0)) {
        if (r.from == own_fx::kSora) return;
        static Addr told[24] = {};
        for (Addr& t : told) {
            if (t == caller) return;
            if (t) continue;
            t = caller;
            LogLine("summon effects: our %s's effect %u was started from exe+0x%llX, not by its script: not sent",
                r.from == own_fx::kLimit ? "Limit" : "summon", number,
                static_cast<unsigned long long>(caller));
            return;
        }
        return;
    }
    a &= 0xFFFFFFFFu;  // plain ints: the rest of the register is anything
    b &= 0xFFFFFFFFu;
    if (number > own_fx::kMaxEffect || a > own_fx::kMaxArg || b > own_fx::kMaxArg || c > own_fx::kMaxC) {
        if (g_full++ < 4) LogLine("summon effects: effect %u with (%llu, %llu, %u) not sent", number, a, b, c);
        return;
    }
    const Addr entry = EntryOf(Get<Addr>(group + kGroupFile), static_cast<std::uint16_t>(number));
    if (!entry) return;
    r.follows = (Get<std::uint32_t>(entry + kEntryFlags) & kEntryFollows) != 0;
    if (r.from != own_fx::kHelper && r.follows) {
        r.to = !body ? own_fx::kNoBody : body == summon[0] ? own_fx::kOnSummon0 : body == summon[1] ? own_fx::kOnSummon1
            : body == sora ? own_fx::kOnSora : own_fx::kNoBody;
    }
    r.placed = r.to == own_fx::kNoBody;
    r.effect = effect;
    r.group = group;
    r.since = now;
    r.number = static_cast<std::uint16_t>(number);
    r.a = static_cast<std::uint8_t>(a);
    r.b = static_cast<std::uint8_t>(b);
    r.c = static_cast<std::uint16_t>(c);
    Keep(r);
    if (g_noted++ < 24)
        LogLine("summon effects: our %s's %s started effect %u (object %#x, %s): the other games show it",
            r.from == own_fx::kSora ? "Sora" : r.from == own_fx::kLimit ? "Limit" : "summon", r.motion ? "motion" : r.from == own_fx::kSora ? "form" : "script",
            number, r.object ? r.object : r.from < 2 ? object[r.from] : 0, r.placed ? "at a place of its own" : "on a body");
}

// ---- items

unsigned CharacterOf(Addr actor) { return reinterpret_cast<unsigned(__fastcall*)(Addr)>(GameBase() + kCharacterOf)(actor); }

// The item whose light starts now: the first in the game's list whose time is over.
Addr LandingItem() {
    Addr use = Get<Addr>(GameBase() + kItemsRunning);
    for (int n = 0; use && n < 16; ++n) {
        if (Get<float>(use) <= 0.0f && Get<int>(use + kItemNumber) != 0) return use;
        use = Decode(Get<std::uint32_t>(use + kItemNext));
    }
    return 0;
}

struct ItemLight {
    Addr group;
    std::uint32_t number, c;
    std::uint64_t a, b;
    bool revive = false;
    Addr Start(Addr body, std::uint16_t usedOn, bool send) const {
        const Addr effect = g_realStart(group, number, a, b, c, body);
        if (effect && revive) Resize(effect, own_fx::kReviveSize);
        const std::uint32_t a32 = static_cast<std::uint32_t>(a), b32 = static_cast<std::uint32_t>(b);
        if (!send || !effect || !own_fx::ItemTargetOk(usedOn) || number > own_fx::kMaxEffect || a32 > own_fx::kMaxArg ||
            b32 > own_fx::kMaxArg || c > own_fx::kMaxC)
            return effect;
        Running r {};
        r.effect = effect;
        r.group = group;
        r.since = GetTickCount64();
        r.number = static_cast<std::uint16_t>(number);
        r.object = usedOn;
        r.c = static_cast<std::uint16_t>(c);
        r.from = own_fx::kItem;
        r.to = own_fx::kOnSora;
        r.a = static_cast<std::uint8_t>(a32);
        r.b = static_cast<std::uint8_t>(b32);
        r.follows = true;
        r.revive = revive;
        Keep(r);
        static unsigned told = 0;
        if (told++ < 24)
            LogLine("item light: %u on %s %u: the other games show it", number, usedOn <= own_fx::kMaxPlayers ? "player" : "character",
                usedOn <= own_fx::kMaxPlayers ? usedOn : usedOn - own_fx::kCompanionFrom);
        return effect;
    }
};

// `body` is whom the game found by the item's character: our own Sora also for a friend's copy.
Addr StartItem(const ItemLight& light, Addr body, bool party) {
    const Addr sora = OwnSora(), use = LandingItem(), user = use ? Get<Addr>(use + kItemUser) : 0;
    const unsigned me = NetLinkPlayerId();
    const bool ours = user == sora || NetLinkIsHost();  // the companions' own items are the host's
    if (body != sora) return light.Start(body, own_fx::ItemOnCompanion(CharacterOf(body)), ours);
    if (!party) {
        const int player = user ? ItemUsedOnPlayer(user) : -1;
        const Addr copy = player >= 0 && player < static_cast<int>(kPartyPlayerCount) ? SummonSyncCopyOfPlayer(static_cast<unsigned>(player)) : 0;
        return light.Start(copy ? copy : body, own_fx::ItemOnPlayer(copy ? static_cast<unsigned>(player) : me), ours);
    }
    static Addr s_use = 0;
    static std::uint64_t s_at = 0;
    const std::uint64_t now = GetTickCount64();
    if (use == s_use && now - s_at < 100) return 0;  // a friend's copy in an empty place of the party: Sora again
    s_use = use;
    s_at = now;
    for (unsigned p = 0; p < kPartyPlayerCount; ++p) {
        const Addr copy = p == me ? 0 : SummonSyncCopyOfPlayer(p);
        if (copy) light.Start(copy, own_fx::ItemOnPlayer(p), ours);
    }
    return light.Start(body, own_fx::ItemOnPlayer(me), ours);
}

// Whom a friend's item is used on, in this game.
Addr ItemBody(std::uint16_t usedOn) {
    if (usedOn <= own_fx::kMaxPlayers) return usedOn == own_fx::ItemOnPlayer(NetLinkPlayerId()) ? OwnSora() : SummonSyncCopyOfPlayer(usedOn - 1u);
    const unsigned character = usedOn - own_fx::kCompanionFrom;
    const Addr actor = reinterpret_cast<Addr(__fastcall*)(unsigned)>(GameBase() + kActorOfCharacter)(character);
    return actor && actor != OwnSora() && CharacterOf(actor) == character ? actor : 0;
}

// One that a friend's copy or stand-in here starts by itself.
void NoteTheirs(Addr group, std::uint32_t number) {
    for (unsigned p = 0; p < kPartyPlayerCount; ++p) {
        if (p == NetLinkPlayerId()) continue;
        for (const Addr body : {SummonSyncCopyOfPlayer(p), SummonSyncStandInActor(p, 0), SummonSyncStandInActor(p, 1)})  // as they are now: a new one's first motion comes before our frame
            if (body && group == body + kActorGroup)
                g_friend[p].self.Add(group, Get<Addr>(group + kGroupFile), static_cast<std::uint16_t>(number), GetTickCount64());
    }
}

// Testing: the place in the game that started an effect, once for each effect, owner and place.
void LogCaller(Addr effect, Addr group, std::uint32_t number, std::uint64_t a, std::uint64_t b, std::uint32_t c, Addr body, Addr caller) {
    const Addr sora = Get<Addr>(GameBase() + static_cast<Addr>(::kh2coop::offsets::kListHead));
    std::uint32_t object = 0;
    const Addr summon = SummonSyncOwnActor(0, object);
    const char* whose = sora && group == sora + kActorGroup ? "our Sora" : summon && group == summon + kActorGroup ? "our summon" : nullptr;
    static const char* const kCopy[] = {"P1's copy", "P2's copy", "P3's copy", "P4's copy", "P5's copy", "P6's copy"};
    for (unsigned p = 0; p < kPartyPlayerCount && !whose; ++p)
        if (p != NetLinkPlayerId() && group == SummonSyncCopyOfPlayer(p) + kActorGroup) whose = kCopy[p];
    const auto holds = [group](Addr actor) {
        return actor && ((Get<Addr>(actor + kActorWeapons) && group == Get<Addr>(actor + kActorWeapons) + kActorGroup) ||
                         (Get<Addr>(actor + kActorWeapons + 8) && group == Get<Addr>(actor + kActorWeapons + 8) + kActorGroup));
    };
    if (!whose && holds(sora)) whose = "our Keyblade";
    static const char* const kBlade[] = {"P1's Keyblade", "P2's Keyblade", "P3's Keyblade", "P4's Keyblade", "P5's Keyblade", "P6's Keyblade"};
    for (unsigned p = 0; p < kPartyPlayerCount && !whose; ++p)
        if (p != NetLinkPlayerId() && holds(SummonSyncCopyOfPlayer(p))) whose = kBlade[p];
    const Addr limit = Get<Addr>(GameBase() + static_cast<Addr>(::kh2coop::offsets::kRunningLimit));
    const bool ofLimit = !whose && limit && group == limit + kLimitGroup;
    if (ofLimit) whose = "our Limit";
    char object918[24] = {};
    if (!whose) {
        const Addr row = Get<Addr>(group - kActorGroup + 0x918);
        if (!IsObjectEntry(row)) return;
        wsprintfA(object918, "object 0x%X", Get<std::uint32_t>(row) & 0xFFFF);
        whose = object918;
    }
    const Addr data = Get<Addr>(effect + 0x20) - Get<Addr>(group + kGroupFile);
    static std::uint64_t told[4096] = {};
    static int count = 0;
    std::uint64_t key = 0;
    for (const char* w = whose; *w; ++w) key = key * 131 + static_cast<unsigned char>(*w);
    key = ((key * 0x100000001B3 ^ caller) * 0x100000001B3 ^ data) * 0x100000001B3 ^ number;
    static const bool every = SettingInt("KH2COOP_FX_CALLERS_ALL", 0) == 1;
    for (int k = 0; k < count && !every; ++k)
        if (told[k] == key) return;
    if (count >= 4096) return;
    told[count++] = key;
    LogLine("fx caller: exe+0x%llX starts effect %u (data +0x%llX of its effects) on %s, motion %d, args %u %u %u, body %s, at %p",
        static_cast<unsigned long long>(caller), number, static_cast<unsigned long long>(data), whose,
        ofLimit ? -1 : Get<int>(group - kActorGroup + 0x180), static_cast<unsigned>(a), static_cast<unsigned>(b), c,
        !body ? "none" : body == group - kActorGroup ? "itself" : body == sora ? "our Sora" : "another", reinterpret_cast<void*>(Get<Addr>(effect + 0x20)));
}

Addr __fastcall OnStart(Addr group, std::uint32_t number, std::uint64_t a, std::uint64_t b, std::uint32_t c, Addr body) {
    const Addr* stack = static_cast<const Addr*>(_AddressOfReturnAddress());
    const Addr from = stack[0] - GameBase();
    if (g_on && !g_ours && body && (from == own_fx::kItemOnOne || from == own_fx::kItemOnParty)) {
        __try {
            return StartItem({group, number, c, a, b}, body, from == own_fx::kItemOnParty);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            return 0;
        }
    }
    if (g_on && g_hideStage && !g_ours && group && from == own_fx::kMotionCaller) {
        __try {
            const Addr actor = group - kActorGroup;
            if (own_fx::IsStage(from, SummonSyncStandInMotion(actor), body == actor)) {
                if (g_stages++ < 24) LogLine("summon effects: a friend's summon (object %#x) comes: effect %u is its stage, only for the summoner", ObjectOf(actor), number);
                return 0;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    const Addr effect = g_realStart(group, number, a, b, c, body);
    if (!g_on || g_ours || !effect || !group) return effect;
    __try {
        const Addr exe = GameBase();
        Addr caller = stack[0] - exe;
        if (own_fx::IsStartWrapper(caller)) caller = (g_boundBy ? g_boundBy : stack[own_fx::kWrapperFrameWords]) - exe;
        Note(effect, group, number, a, b, c, body, caller);
        if (caller == own_fx::kMotionCaller) NoteTheirs(group, number);
        if (g_callers) LogCaller(effect, group, number, a, b, c, body, caller);
        if (g_callers && effect && group == GameBase() + kCommonEffects) {
            static unsigned told = 0;
            if (told++ < 200) LogLine("fx caller: exe+0x%llX starts common effect %u, args %llu %llu %u", static_cast<unsigned long long>(caller), number, a, b, c);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return effect;
}

// Where it is now. An effect on a body that the friend has no copy of: the place of that body's bone.
bool FillPlace(const Running& r, Item& out) {
    const Addr part = Get<Addr>(r.effect + kEffectPart);
    if (!part) return false;
    if (!r.placed) return true;  // the friend's stand-in has the same body
    for (int k = 0; k < 3; ++k) {
        out.pos[k] = Get<float>(part + kPartPos + 4 * k);
        out.rot[k] = Get<float>(part + kPartRot + 4 * k);
        out.scale[k] = Get<float>(part + kPartScale + 4 * k);
    }
    if (!r.follows) return true;
    Addr f = Get<Addr>(r.group + kGroupFollowers);
    for (int n = 0; f && n < 256; ++n) {
        if (Get<Addr>(f + kFollowerEffect) == r.effect) {
            for (int k = 0; k < 3; ++k) out.pos[k] = Get<float>(f + kFollowerPlace + 4 * k);
            return true;
        }
        f = Decode(Get<std::uint32_t>(f + kFollowerNext));
    }
    return false;
}

void SendOurs() {
    Packet pkt {};
    const std::uint64_t now = GetTickCount64();
    for (Running& r : g_running) {
        if (!r.serial) continue;
        if (g_hideStage && r.motion && r.from <= own_fx::kSummon1 && r.to == own_fx::kOnSummon0 + r.from &&
            Get<int>(r.group - kActorGroup + kActorMotion) == own_fx::kEntranceMotion) {
            r = Running {};
            continue;
        }
        Item& i = pkt.item[pkt.count];
        i = Item {};
        const bool live = FormLookEffectInstanceLive(r.effect, r.group);
        if (!live || !FillPlace(r, i)) {
            if (g_callers && g_lost++ < 60)
                LogLine("summon effects: number %u (%u) is no longer sent: %s %u ms after its start (state %#x, group %p of %p, part %p)", r.number, r.serial,
                    live ? "no place" : "gone", static_cast<unsigned>(now - r.since), Get<std::uint32_t>(r.effect + kEffectFlags),
                    reinterpret_cast<void*>(Get<Addr>(r.effect + 0x10)), reinterpret_cast<void*>(r.group), reinterpret_cast<void*>(Get<Addr>(r.effect + kEffectPart)));
            r = Running {};
            continue;
        }
        i.serial = r.serial;
        i.effect = r.number;
        i.object = r.object;
        i.from = r.from;
        i.to = r.to;
        i.a = r.a;
        i.b = r.b;
        i.c = r.c;
        i.flags = static_cast<std::uint8_t>((r.placed ? own_fx::kPlaced : 0) | (own_fx::LetGo(Get<std::uint32_t>(r.effect + kEffectFlags), r.a) ? own_fx::kFading : 0) |
                                            (r.motion ? own_fx::kMotion : 0) | (r.revive ? own_fx::kRevive : 0));
        const std::uint64_t age = (now - r.since) / 10;
        i.ageMs10 = static_cast<std::uint16_t>(age > 0xFFFF ? 0xFFFF : age);
        if (own_fx::ItemOk(i)) {
            ++pkt.count;
        } else if (g_refused++ < 8)
            LogLine("summon effects: number %u is not sent: at (%g, %g, %g), turned (%g, %g, %g), size (%g, %g, %g)", i.effect, i.pos[0],
                i.pos[1], i.pos[2], i.rot[0], i.rot[1], i.rot[2], i.scale[0], i.scale[1], i.scale[2]);
    }
    if (pkt.count) g_emptyLeft = 5;  // then a few empty lists, so that a lost one doesn't leave the last effect running
    else if (g_emptyLeft-- <= 0) {
        g_emptyLeft = 0;
        return;
    }
    if (!g_new && (g_frame & 1)) return;
    g_new = false;
    pkt.tag = own_fx::kTag;
    pkt.ver = own_fx::kVersion;
    pkt.build = NetLinkBuild();
    pkt.counter = ++g_counter;
    pkt.room = RoomNow();
    NetLinkSendRaw(&pkt, own_fx::PacketBytes(pkt.count));
}

// ---- a friend's

void LetGo(Shown& s) {
    if (s.letGo) return;
    s.letGo = true;
    if (s.effect && FormLookEffectInstanceLive(s.effect, s.group))
        reinterpret_cast<void(__fastcall*)(Addr)>(GameBase() + kLetGo)(s.effect);
}

// The game's own start, in `group` with the entries of `file`. A placed effect must not look for a body, so its entry says so
// for the moment of the call.
Addr StartHere(const Item& i, Addr group, Addr file, Addr entry, Addr body) {
    const bool placed = (i.flags & own_fx::kPlaced) != 0;
    const Addr had[3] = {Get<Addr>(group + kGroupFile), Get<Addr>(group + kGroupEntries), Get<Addr>(group + kGroupData)};
    const std::uint32_t flags = Get<std::uint32_t>(entry + kEntryFlags);
    const bool otherFile = had[0] != file;
    Addr effect = 0;
    g_ours = true;
    __try {
        if (otherFile) {
            Put<Addr>(group + kGroupFile, file);
            Put<Addr>(group + kGroupEntries, file + kFileEntries);
            Put<Addr>(group + kGroupData, file + Get<int>(file + kFileDataAt));
        }
        if (placed) Put<std::uint32_t>(entry + kEntryFlags, flags & ~kEntryFollowBits);
        effect = g_realStart(group, i.effect, i.a, i.b, i.c, placed ? 0 : body);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        effect = 0;
    }
    if (placed) Put<std::uint32_t>(entry + kEntryFlags, flags);
    if (otherFile) {
        Put<Addr>(group + kGroupFile, had[0]);
        Put<Addr>(group + kGroupEntries, had[1]);
        Put<Addr>(group + kGroupData, had[2]);
    }
    g_ours = false;
    return effect;
}

// The group of their copy or stand-in here: a helper's effects run in the stand-in's too.
Addr GroupFor(unsigned player, const Item& i) {
    if (i.from == own_fx::kLimit) return MotionMirrorLimitEffects(SummonSyncCopyOfPlayer(player), player);
    if (i.from == own_fx::kItem) return GameBase() + kCommonEffects;
    const Addr body = i.from == own_fx::kSora ? SummonSyncCopyOfPlayer(player) : SummonSyncStandInActor(player, BodyOf(i.from));
    return body ? body + kActorGroup : 0;
}

// False: it can't be shown yet (no stand-in, or its file isn't here); asked again with the next list.
bool Show(unsigned player, Friend& f, const Item& i) {
    const Addr group = GroupFor(player, i);
    if (!group) return false;
    if (i.from == own_fx::kSora && ObjectOf(group - kActorGroup) != i.object) return false;  // still in the other form
    const Addr file = i.from == own_fx::kHelper ? SummonSyncEffectsFile(i.object) : Get<Addr>(group + kGroupFile);
    if (!file) return false;
    Addr body = 0;
    if (i.from == own_fx::kItem) body = ItemBody(i.object);
    else if (i.to == own_fx::kOnSummon0 || i.to == own_fx::kOnSummon1) body = SummonSyncStandInActor(player, i.to - own_fx::kOnSummon0);
    else if (i.to == own_fx::kOnSora) body = SummonSyncCopyOfPlayer(player);
    if (!(i.flags & own_fx::kPlaced) && !body) return false;
    const Addr entry = EntryOf(file, i.effect);
    Shown* slot = nullptr;
    for (Shown& s : f.shown)
        if (!s.serial) slot = &s;
    if (!slot || !entry) {
        f.known.Add(i.serial);
        if (g_missing++ < 8)
            LogLine("summon effects: player %u's effect %u not shown: %s", player + 1, i.effect,
                entry ? "too many run at once" : "its summon's file here has none with that number");
        return true;
    }
    const Addr effect = StartHere(i, group, file, entry, body);
    f.known.Add(i.serial);
    if (effect && (i.flags & own_fx::kRevive)) Resize(effect, own_fx::kReviveSize);
    if (!effect) {
        if (g_missing++ < 8) LogLine("summon effects: player %u's effect %u not shown: the game's start gave none", player + 1, i.effect);
        return true;
    }
    *slot = {i.serial, effect, group, false, i.from == own_fx::kHelper};
    if (g_started++ < 24)
        LogLine("summon effects: player %u's %s effect %u shown here (%u ms after its start there)", player + 1,
            i.from == own_fx::kItem ? "item" : "summon", i.effect, static_cast<unsigned>(i.ageMs10) * 10);
    return true;
}

void Place(const Shown& s, const Item& i) {
    if (!FormLookEffectInstanceLive(s.effect, s.group)) return;
    const Addr part = Get<Addr>(s.effect + kEffectPart);
    for (int k = 0; k < 3; ++k) {
        Put<float>(part + kPartPos + 4 * k, i.pos[k]);
        Put<float>(part + kPartRot + 4 * k, i.rot[k]);
        Put<float>(part + kPartScale + 4 * k, i.scale[k]);
    }
}

void ShowFriend(unsigned player, Friend& f, std::uint64_t now) {
    const bool fresh = f.heardAt && now - f.heardAt <= own_fx::kQuietMs && f.last.room == RoomNow();
    const int count = fresh ? f.last.count : 0;
    for (Shown& s : f.shown) {
        if (!s.serial) continue;
        const Item* item = nullptr;
        for (int k = 0; k < count; ++k)
            if (f.last.item[k].serial == s.serial) item = &f.last.item[k];
        if (!item) {
            LetGo(s);
            if (!fresh) f.known.Forget(s.serial);  // a gap in the link: it may still run there
            s = Shown {};
            continue;
        }
        if (item->from != own_fx::kLimit && GroupFor(player, *item) != s.group) {  // its stand-in went and was made again: a long one starts there too
            f.known.Forget(s.serial);
            s = Shown {};
            continue;
        }
        if (item->flags & own_fx::kPlaced) Place(s, *item);
        if (item->flags & own_fx::kFading) LetGo(s);
    }
    if (!count || !FieldEffectCreateAllowed(ReadEffectMode(GameBase()))) return;
    const int waited = static_cast<int>(now - f.heardAt);
    for (int k = 0; k < count; ++k) {
        const Item& i = f.last.item[k];
        const int age = i.ageMs10 * 10 + waited;
        if (f.known.Has(i.serial) || !own_fx::StartNow(age, i.flags, i.from)) continue;
        if (std::any_of(std::begin(f.shown), std::end(f.shown), [&i](const Shown& s) { return s.serial == i.serial; })) continue;
        const Since& stand = f.body[BodyOf(i.from)];
        if (i.from == own_fx::kSora && stand.object != i.object) continue;  // their copy has yet to change: its old body tells nothing
        if ((i.flags & own_fx::kMotion) && stand.actor && now - stand.at < own_fx::kFirstStepsMs) continue;
        if ((i.flags & own_fx::kMotion) && stand.actor &&
            (!own_fx::StandInMissedIt(age, static_cast<int>(now - stand.at)) ||
             f.self.Has(stand.actor + kActorGroup, Get<Addr>(stand.actor + kActorGroup + kGroupFile), i.effect, now, age))) {
            f.known.Add(i.serial);  // its own motion started it
            continue;
        }
        if (!Show(player, f, i)) {
            static std::uint32_t told[own_fx::kMaxItems] = {};
            if (g_callers && told[k] != i.serial) {
                told[k] = i.serial;
                const Addr group = GroupFor(player, i);
                LogLine("summon effects: player %u's effect %u (%u) waits: from %u to %u flags %u object %#x, group %p, file %p", player + 1, i.effect, i.serial,
                    i.from, i.to, i.flags, i.object, reinterpret_cast<void*>(group), reinterpret_cast<void*>(group ? Get<Addr>(group + kGroupFile) : 0));
            }
            continue;
        }
        for (Shown& s : f.shown)
            if (s.serial == i.serial && (i.flags & own_fx::kPlaced)) Place(s, i);
    }
}

}  // namespace

void OwnFxInit() {
    g_on = SettingInt("KH2COOP_SUMMON_SCRIPT_FX", 1) != 0;
    g_callers = SettingInt("KH2COOP_FX_CALLERS", 0) == 1;
    g_hideStage = SettingInt("KH2COOP_SUMMON_STAGE", 0) != 1;
    if (!g_on) {
        LogLine("summon effects: off (KH2COOP_SUMMON_SCRIPT_FX=0): the other games don't see what our summon, Limit and Drive start apart from their motions");
        return;
    }
    g_on = InstallHookAlways(kStart, kStartBytes, sizeof(kStartBytes), reinterpret_cast<void*>(&OnStart),
        reinterpret_cast<void**>(&g_realStart), "summon effects: what our summon, Limit and Drive start, shown in the other games");
}

void OwnFxStartedBy(std::uintptr_t caller) { g_boundBy = caller; }
void OwnFxShare(bool on) { g_share = on; }

bool OwnFxStartOn(std::uintptr_t body, std::uint16_t number, bool once) {
    const Addr group = body + kActorGroup, file = Get<Addr>(group + kGroupFile);
    if (!g_realStart || !file || !EntryOf(file, number)) return false;
    g_ours = true;
    g_realStart(group, number, once ? 1 : 0, 1, 0, body);
    g_ours = false;
    return true;
}

void OwnFxRevived() {
    if (!g_on || !FieldEffectCreateAllowed(ReadEffectMode(GameBase()))) return;
    __try {
        const Addr sora = OwnSora();
        if (sora) ItemLight {GameBase() + kCommonEffects, own_fx::kPotionLight, 10002, 1, 1, true}.Start(sora, own_fx::ItemOnPlayer(NetLinkPlayerId()), true);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void OwnFxOnPacket(const char* buf, int n) {
    if (!g_on) return;
    Packet pkt;
    if (!own_fx::Read(buf, n, NetLinkBuild(), pkt)) return;
    const unsigned sender = NetLinkReceivePlayerId();
    if (sender >= kPartyPlayerCount || sender == NetLinkPlayerId()) return;
    Friend& f = g_friend[sender];
    const std::uint64_t now = GetTickCount64();
    if (!own_fx::TakePacket(pkt.counter, f.last.counter, now - f.heardAt)) return;
    if (pkt.counter <= f.last.counter) f.known = own_fx::Known {};  // their game started again
    if (g_callers && (pkt.count != f.last.count || pkt.item[0].serial != f.last.item[0].serial)) {
        static unsigned told = 0;
        if (told++ < 60) LogLine("summon effects: player %u runs %u, the first %u (number %u, from %u to %u flags %u)", sender + 1, pkt.count, pkt.item[0].serial,
            pkt.item[0].effect, pkt.item[0].from, pkt.item[0].to, pkt.item[0].flags);
    }
    f.last = pkt;
    f.heardAt = now;
}

void OwnFxFilesGoing(const char* fileName) {
    if (!g_on) return;
    for (Friend& f : g_friend) {
        for (Shown& s : f.shown) {
            if (!s.serial || !s.helper) continue;  // the others lie in the stand-in's own file: they go with it
            char model[32];
            bool its = fileName == nullptr;
            for (const own_fx::Helper& h : own_fx::kHelpers)
                its = its || (SummonSyncModelOf(h.object, model, sizeof(model)) && std::strncmp(fileName, model, std::strlen(model)) == 0 &&
                              fileName[std::strlen(model)] == '.');
            if (!its) continue;
            __try {
                if (FormLookEffectInstanceLive(s.effect, s.group)) reinterpret_cast<void(__fastcall*)(Addr)>(GameBase() + kEndNow)(s.effect);
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
            s = Shown {};
        }
    }
}

void OwnFxFrame(bool roomTransition) {
    if (!g_on || !GameBase()) return;
    ++g_frame;
    if (roomTransition) {
        for (Running& r : g_running) r = Running {};
        for (Friend& f : g_friend)
            for (Shown& s : f.shown) s = Shown {};
        return;
    }
    __try {
        const std::uint64_t now = GetTickCount64();
        for (int slot = 0; slot < 2; ++slot) {
            std::uint32_t object = 0;
            const Addr actor = SummonSyncOwnActor(slot, object);
            g_body[slot].See(actor, ObjectOf(actor), now);
        }
        g_body[2].See(OwnSora(), ObjectOf(OwnSora()), now);
        for (unsigned p = 0; p < kPartyPlayerCount; ++p) {
            if (p == NetLinkPlayerId()) continue;
            for (int slot = 0; slot < 3; ++slot) {
                const Addr actor = slot == 2 ? SummonSyncCopyOfPlayer(p) : SummonSyncStandInActor(p, slot);
                g_friend[p].body[slot].See(actor, ObjectOf(actor), now);
            }
        }
        SendOurs();
        for (unsigned p = 0; p < kPartyPlayerCount; ++p)
            if (p != NetLinkPlayerId()) ShowFriend(p, g_friend[p], now);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_ours = false;
        static unsigned faults = 0;
        if (faults++ < 4) LogLine("summon effects: a frame faulted: every noted effect is forgotten (%u)", faults);
        for (Running& r : g_running) r = Running {};
        for (Friend& f : g_friend)
            for (Shown& s : f.shown) s = Shown {};
    }
}

}  // namespace kh2coop
