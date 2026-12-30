// Story progress sync: check and safe fix.
// The host's story is the truth. A party plays the leader's save and a late join copies the whole live
// save (party_save.cpp), so every game starts from the host's story; after that each game's own scripts keep it in
// step and nothing noticed a difference, e.g. a story scene the host played while a friend was elsewhere: the
// friend's game never played it and never set its flags. Here: every second the host sends a digest of its story
// flags (the working save +0x1C90, 0x20 bytes a world; flag = 0x400 * world + bit). A friend whose own digest differs
// asks, and the host sends it its flag bytes. Each flag the host has and the friend lacks gets a "missing since"
// time; one missing for 15 s or more is set in the friend's game through the game's own setter (exe+0x39AFC0, which
// also runs the flag's effects: room programs, journal, world state), at a calm moment (follow.cpp GameCalm, not in a
// cutscene), up to 8 a frame, and only while that flag's world script is loaded (the setter needs it, as
// prologue_skip.cpp checks). Nothing is ever removed: a friend's flags the host lacks are counted and left (the
// friend can be inside the scene that sets them). Items, munny, gear, stats, levels and chests (chest_sync.cpp) are
// never touched. Per player by design and left out: 0x848 (each player's own Dream weapon pick in the prologue).
// Also here: the host's door destination. A scene whose end jump is of type 3 (he_event_106, Olympus
// 06/06) leaves for the 10 bytes at exe+0x717028, which only the door-box triggers (exe+0x3FF2A0, exe+0x3FFD0B) write.
// A friend that came into the scene by our follow never fired the box, its bytes stayed all 0xFF and the scene's end
// asked the game for world 0xFF (a crash at exe+0x3AB272; follow.cpp now turns such a request down too). The host sends
// its 10 bytes when they change and every 2 s, the friend writes them into its own exe+0x717028 on the game thread
// (once per change, so its own box's value stands until the host's moves again).
// KH2COOP_STORY_SYNC: 1 (default) check + fix, 2 check only (log, write nothing), 0 off.
// Speed (rules in story_rules.hpp): the host sends its digest
// the moment its flags change (heartbeat every 1 s as before); a friend asks at most every 1 s and the host answers every
// 250 ms; a missing flag is added after 3 s instead of 15 s when ALL hold: the friend is in the host's room, no scene
// directive / permit / event object / running signal is live, it has been quiet 1.5 s since the last scene or load, and
// the game's setter leaves the live room programs alone (it writes only the save, see story_rules.hpp). Every
// other case keeps the 15 s. KH2COOP_STORY_FAST=0 turns all of this off (1 s digest, 3 s ask, 15 s settle).

#include "story_sync.hpp"

#include <windows.h>

#include <cstdint>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "desync_log.hpp"
#include "follow.hpp"
#include "reliable_link.hpp"
#include "scene_sync.hpp"
#include "story_rules.hpp"

namespace kh2coop {
namespace {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;

constexpr u32 kTag = 0x7732484B;  // "KH2w"
constexpr u16 kWireVersion = 1;
enum : u8 { kDigest = 1, kAsk = 2, kFlags = 3, kDoor = 4 };

constexpr std::uintptr_t kSave = 0x9A98B0;
constexpr std::uintptr_t kFlagsOff = 0x1C90;
constexpr unsigned kFlagBytes = 0x260;  // 19 worlds x 0x20
constexpr unsigned kFlagCount = kFlagBytes * 8;
constexpr std::uintptr_t kSceneState = 0xB65210;       // 3 during a story cutscene
constexpr std::uintptr_t kDoorDest = 0x717028;         // the door box's stored destination: world, room, door, pad, u16 map, btl, evt
constexpr unsigned kDoorBytes = 10;
constexpr std::uintptr_t kProgressScripts = 0xBF30B0;  // u64[world]: the world's 00progress stream (0 until loaded)
constexpr std::uintptr_t kSetProgressFlag = 0x39AFC0;  // (u32 flag 0x400 * world + bit)
constexpr u8 kSetProgressFlagSig[] = {0x41, 0x56, 0x48, 0x83, 0xEC, 0x40, 0x48, 0x89,
                                      0x5C, 0x24, 0x50, 0x44, 0x8B, 0xF1, 0x48, 0x89};
constexpr u32 kOwnFlags[] = {0x848};  // each player's own (the Dream weapon pick)

constexpr u32 kDigestMs = 1000, kOldAskGapMs = 3000, kOldAnswerGapMs = 1500, kStatsMs = 30000, kDoorBeatMs = 2000;
constexpr unsigned kSetsPerFrame = 8;

#pragma pack(push, 1)
struct Head {
    u32 tag;
    u16 version;
    u32 build;
    u8 type;
    u8 pad;
};
struct DigestPacket {
    Head head;
    u32 seq;
    u32 hash;
    u16 flagsSet;
};
struct FlagsPacket {
    Head head;
    u32 seq;
    u8 flags[kFlagBytes];
};
struct DoorPacket {
    Head head;
    u32 seq;
    u8 dest[kDoorBytes];
};
#pragma pack(pop)
static_assert(sizeof(FlagsPacket) <= kReliableMaxInner, "story flags packet rides the reliable channel");

int g_mode = -1;  // 0 off, 1 check + fix, 2 check only
bool g_fast = true;  // KH2COOP_STORY_FAST: digest on change, faster asks, 3 s settle in the quiet same-room case
u32 g_lastSentHash = 0;  // host: the hash of the last digest sent
bool g_haveSentHash = false;
u32 g_changeDigests = 0;  // host: digests sent because the flags changed
u32 g_lastBusyMs = 0;     // friend: the last moment a scene, a load or a menu was busy (0: none yet)
u32 g_setFast = 0;        // friend: flags added after the short settle
bool g_on = false, g_host = false, g_sigChecked = false, g_sigOk = false;
u32 g_seq = 0, g_lastDigestMs = 0, g_lastStatsMs = 0;
u32 g_lastAskMs[8] = {};  // host: the last flags sent to each player
// friend
u32 g_hostHash = 0, g_myAskMs = 0;
u32 g_fetchedHash = 0;  // the digest of the host's flags we last received: no new ask while the host's story is that
u32 g_lastHostDigest = 0;  // the host's latest digest: flags are added only while it is the one we fetched
unsigned g_loggedMissing = ~0u, g_loggedExtra = ~0u;
bool g_haveHostFlags = false;
u8 g_hostFlags[kFlagBytes]{};
u32 g_missingSince[kFlagCount]{};  // ms the flag was first seen missing (0: not missing)
// counts
u32 g_digests = 0, g_differ = 0, g_asks = 0, g_sent = 0, g_set = 0, g_setLogged = 0, g_extras = 0;
u32 g_lastReportedSet = 0, g_lastReportedDiffer = 0;
// the door destination (host: the last bytes sent; friend: the host's bytes, written once per change)
u8 g_doorSent[kDoorBytes]{};
bool g_doorSentValid = false;
u32 g_lastDoorMs = 0, g_doorsSent = 0;
u8 g_hostDoor[kDoorBytes]{};
bool g_haveHostDoor = false, g_hostDoorPending = false;
u32 g_doorsWritten = 0;

volatile u8* Flags() { return reinterpret_cast<volatile u8*>(GameBase() + kSave + kFlagsOff); }

bool OwnFlag(u32 flag) {
    for (const u32 f : kOwnFlags)
        if (f == flag) return true;
    return false;
}

void SnapshotFlags(u8 (&out)[kFlagBytes]) {
    volatile u8* f = Flags();
    for (unsigned i = 0; i < kFlagBytes; ++i) out[i] = f[i];
    for (const u32 own : kOwnFlags) {
        const u32 world = own / 0x400, bit = own % 0x400;
        out[world * 0x20 + bit / 8] = static_cast<u8>(out[world * 0x20 + bit / 8] & ~(1u << (bit % 8)));
    }
}

u32 Hash(const u8 (&bytes)[kFlagBytes], u16* set) {
    u32 h = 2166136261u;
    unsigned count = 0;
    for (unsigned i = 0; i < kFlagBytes; ++i) {
        h = (h ^ bytes[i]) * 16777619u;
        for (u8 b = bytes[i]; b; b &= static_cast<u8>(b - 1)) ++count;
    }
    if (set) *set = static_cast<u16>(count);
    return h;
}

bool FlagIn(const u8* bytes, u32 flag) {
    const u32 world = flag / 0x400, bit = flag % 0x400;
    return bit < 0x100 && (bytes[world * 0x20 + bit / 8] >> (bit % 8) & 1);
}

u32 FlagAt(unsigned index) { return 0x400 * (index / 0x100) + index % 0x100; }

void Send(Head& head, u8 type, const void* packet, int size, int to) {
    head.tag = kTag;
    head.version = kWireVersion;
    head.build = NetLinkBuild();
    head.type = type;
    head.pad = 0;
    if (to < 0) NetLinkSendRaw(packet, size);
    else NetLinkSendRawTo(static_cast<unsigned>(to), packet, size);
}

// The host's flag repair is must-arrive: one reliable packet to the asking friend (the heartbeats keep Send).
void SendReliableTo(Head& head, u8 type, const void* packet, int size, int to) {
    head.tag = kTag;
    head.version = kWireVersion;
    head.build = NetLinkBuild();
    head.type = type;
    head.pad = 0;
    ReliableSendNoted("story", to, packet, size);
}

bool SetterReady() {
    if (!g_sigChecked) {
        g_sigChecked = true;
        __try {
            g_sigOk = kh2coop::ExeCodeIs(kSetProgressFlag, kSetProgressFlagSig, sizeof(kSetProgressFlagSig));
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            g_sigOk = false;
        }
        if (!g_sigOk) LogLine("story sync: the game's flag setter isn't the one we know: missing flags are only logged");
    }
    return g_sigOk;
}

std::uintptr_t WorldScript(u32 world) {
    __try {
        return world < 19 ? *reinterpret_cast<const volatile std::uintptr_t*>(GameBase() + kProgressScripts + 8 * world) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// The setter sets the flag's bit, then reads the flag's entry in its world's script (u16 at script + 2 * bit: where the
// flag's own script starts) and runs that script (exe+0x39B05C on). The table comes before the scripts, so a real
// entry points past this flag's slot; a flag with no entry got a byte of the table as its "script" (e.g. bit
// 0xFF of Hollow Bastion: entry 0x1, and running those bytes sets another flag in a world whose script is not
// loaded). Such a flag is set as a bit only, which is all the setter did before its script.
bool EntryReadable(std::uintptr_t script, u32 bit, u16& entry) {
    __try {
        entry = *reinterpret_cast<const volatile u16*>(script + 2 * bit);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

std::uintptr_t g_faultRead = 0;
int SetterFaultFilter(EXCEPTION_POINTERS* e) {
    const EXCEPTION_RECORD& r = *e->ExceptionRecord;
    g_faultRead = r.NumberParameters >= 2 ? static_cast<std::uintptr_t>(r.ExceptionInformation[1]) : 0;
    return EXCEPTION_EXECUTE_HANDLER;
}

void SetBit(u32 flag) {
    volatile u8* f = Flags();
    const u32 world = flag / 0x400, bit = flag % 0x400;
    f[world * 0x20 + bit / 8] = static_cast<u8>(f[world * 0x20 + bit / 8] | (1u << (bit % 8)));
}

bool Calm() {
    const char* why = nullptr;
    if (!GameCalm(&why)) return false;
    return *reinterpret_cast<const volatile std::int32_t*>(GameBase() + kSceneState) != 3;
}

// ---- the door destination -------------------------------------------------------------------------------------------
void ReadDoor(u8 (&out)[kDoorBytes]) {
    const volatile u8* mem = reinterpret_cast<const volatile u8*>(GameBase() + kDoorDest);
    for (unsigned i = 0; i < kDoorBytes; ++i) out[i] = mem[i];
}

bool AllFF(const u8 (&bytes)[kDoorBytes]) {
    for (unsigned i = 0; i < kDoorBytes; ++i)
        if (bytes[i] != 0xFF) return false;
    return true;
}

void HostDoorFrame(u32 now) {
    u8 cur[kDoorBytes];
    ReadDoor(cur);
    if (AllFF(cur)) return;  // no door box has fired in this game yet
    const bool changed = !g_doorSentValid || std::memcmp(cur, g_doorSent, kDoorBytes) != 0;
    if (!changed && now - g_lastDoorMs < kDoorBeatMs) return;
    g_lastDoorMs = now;
    std::memcpy(g_doorSent, cur, kDoorBytes);
    g_doorSentValid = true;
    DoorPacket p{};
    p.seq = ++g_seq;
    std::memcpy(p.dest, cur, kDoorBytes);
    Send(p.head, kDoor, &p, static_cast<int>(sizeof(p)), -1);
    ++g_doorsSent;
    if (changed && g_doorsSent <= 40)
        LogLine("story sync: our door box's destination is world 0x%02X room 0x%02X door 0x%02X, programs %u/%u/%u: sent to "
            "the friends (a scene's end jump takes it)", cur[0], cur[1], cur[2], cur[4] | cur[5] << 8, cur[6] | cur[7] << 8,
            cur[8] | cur[9] << 8);
}

void FriendOnDoor(const DoorPacket& p) {
    if (g_haveHostDoor && std::memcmp(p.dest, g_hostDoor, kDoorBytes) == 0) return;  // the host's beat: nothing new
    std::memcpy(g_hostDoor, p.dest, kDoorBytes);
    g_haveHostDoor = true;
    g_hostDoorPending = true;
}

void FriendDoorFrame() {
    if (!g_hostDoorPending || g_mode != 1) return;
    // Only a friend in the host's room, or on its way there, takes the host's destination: a friend elsewhere may have
    // fired a door box of its own, and a scene's end jump here goes where ITS door led. The value stays pending (the
    // host's beat sends the same bytes again, which FriendOnDoor ignores) until we are with the host.
    if (!RoomFollowWithHost()) return;
    g_hostDoorPending = false;
    u8 cur[kDoorBytes];
    ReadDoor(cur);
    if (std::memcmp(cur, g_hostDoor, kDoorBytes) == 0) return;
    volatile u8* mem = reinterpret_cast<volatile u8*>(GameBase() + kDoorDest);
    for (unsigned i = 0; i < kDoorBytes; ++i) mem[i] = g_hostDoor[i];
    ++g_doorsWritten;
    if (g_doorsWritten <= 40)
        LogLine("story sync: the host's door box destination (world 0x%02X room 0x%02X door 0x%02X, programs %u/%u/%u) written "
            "to ours (was world 0x%02X room 0x%02X door 0x%02X)", g_hostDoor[0], g_hostDoor[1], g_hostDoor[2],
            g_hostDoor[4] | g_hostDoor[5] << 8, g_hostDoor[6] | g_hostDoor[7] << 8, g_hostDoor[8] | g_hostDoor[9] << 8,
            cur[0], cur[1], cur[2]);
}

// ---- host ----------------------------------------------------------------------------------------------------------
void HostFrame(u32 now) {
    HostDoorFrame(now);
    u8 mine[kFlagBytes];
    SnapshotFlags(mine);
    DigestPacket p{};
    p.hash = Hash(mine, &p.flagsSet);
    const bool changed = g_fast && g_haveSentHash && p.hash != g_lastSentHash;
    if (g_fast ? !story_rules::DigestDue(changed, now - g_lastDigestMs) : now - g_lastDigestMs < kDigestMs) return;
    g_lastDigestMs = now;
    g_lastSentHash = p.hash;
    g_haveSentHash = true;
    p.seq = ++g_seq;
    Send(p.head, kDigest, &p, static_cast<int>(sizeof(p)), -1);
    if (changed) {
        ++g_changeDigests;
        if (g_changeDigests <= 40)
            LogLine("story sync: our flags changed (%u set now): digest sent to the friends at once", p.flagsSet);
    }
}

void HostOnAsk(unsigned from, u32 now) {
    if (from >= 8 || now - g_lastAskMs[from] < (g_fast ? story_rules::kAnswerGapMs : kOldAnswerGapMs)) return;
    g_lastAskMs[from] = now;
    FlagsPacket p{};
    p.seq = ++g_seq;
    SnapshotFlags(p.flags);
    SendReliableTo(p.head, kFlags, &p, static_cast<int>(sizeof(p)), static_cast<int>(from));
    ++g_sent;
}

// ---- friend --------------------------------------------------------------------------------------------------------
void FriendOnDigest(const DigestPacket& p, u32 now) {
    ++g_digests;
    g_lastHostDigest = p.hash;
    u8 mine[kFlagBytes];
    SnapshotFlags(mine);
    if (Hash(mine, nullptr) == p.hash) {
        // Our story is the host's again (for example both games loaded an older save at a Game Over): nothing is
        // missing, and flags still waiting from before must not be added.
        g_hostHash = p.hash;
        if (g_haveHostFlags) {
            g_haveHostFlags = false;
            g_fetchedHash = 0;
            std::memset(g_missingSince, 0, sizeof(g_missingSince));
        }
        return;
    }
    ++g_differ;
    // A difference we already know (we are a step ahead, or our flags are waiting for their 15 s): nothing to fetch.
    if (g_haveHostFlags && p.hash == g_fetchedHash) return;
    if (now - g_myAskMs < (g_fast ? story_rules::kAskGapMs : kOldAskGapMs)) return;
    g_myAskMs = now;
    DigestPacket ask{};
    ask.seq = p.seq;
    Send(ask.head, kAsk, &ask, static_cast<int>(sizeof(ask)), -1);
    ++g_asks;
}

void FriendOnFlags(const FlagsPacket& p, u32 now) {
    std::memcpy(g_hostFlags, p.flags, kFlagBytes);
    g_haveHostFlags = true;
    g_fetchedHash = Hash(g_hostFlags, nullptr);
    u8 mine[kFlagBytes];
    SnapshotFlags(mine);
    unsigned missing = 0, extra = 0;
    for (unsigned i = 0; i < kFlagCount; ++i) {
        const u32 flag = FlagAt(i);
        const bool hostHas = FlagIn(g_hostFlags, flag), weHave = FlagIn(mine, flag);
        if (hostHas && !weHave) {
            if (!g_missingSince[i]) g_missingSince[i] = now ? now : 1;
            ++missing;
        } else {
            g_missingSince[i] = 0;
            if (weHave && !hostHas) ++extra;
        }
    }
    if (missing != g_loggedMissing || extra != g_loggedExtra) {
        g_loggedMissing = missing;
        g_loggedExtra = extra;
        static u32 lines = 0;
        if (lines++ < 40)
            LogLine("story sync: our story differs from the host's: %u flag(s) only the host has%s, %u only we have "
                "(left as they are)", missing, g_mode == 1 ? " (added after a wait at a calm moment)" : " (check only)",
                extra);
    }
    g_extras = extra;
}

// Friend, every frame: remembers the last moment a scene, a load or a menu was busy (the 1.5 s quiet window).
void FriendTrackQuiet(u32 now) {
    if (!Calm() || SceneSyncSceneBusy() || RoomFollowRoomChangeStarting()) g_lastBusyMs = now ? now : 1;
}

// Desync log: the first byte where the host's story (its flags, fetched for its current digest) has a bit ours lacks.
// Our own extras are not a difference (a friend a step ahead), and the flags only we own are left out. Every 250 ms.
void FriendDesyncCheck(u32 now) {
    static u32 lastMs = 0;
    static DesyncSlot slot;
    if (now - lastMs < 250) return;
    lastMs = now;
    char key[16] = "";
    u8 ours = 0, theirs = 0;
    bool differs = false;
    if (g_haveHostFlags && g_lastHostDigest == g_fetchedHash && Calm() && DesyncDataGateOpen()) {  // !Calm: held on purpose
        const volatile u8* mine = Flags();
        for (unsigned i = 0; i < kFlagBytes && !differs; ++i) {
            const u8 have = mine[i];
            u8 missing = static_cast<u8>(g_hostFlags[i] & ~have);
            for (unsigned b = 0; b < 8 && missing; ++b) {
                if (!(missing >> b & 1) || OwnFlag(FlagAt(i * 8 + b))) continue;
                differs = true;
                std::snprintf(key, sizeof key, "0x%X", static_cast<unsigned>(kFlagsOff + i));
                ours = have;
                theirs = g_hostFlags[i];
            }
        }
    }
    std::uint32_t age = 0;
    if (slot.Update(kh2coop::desync::Domain::Story, differs ? key : nullptr, DesyncRoomInstance(), age)) {
        char o[8], h[8];
        std::snprintf(o, sizeof o, "%u", static_cast<unsigned>(ours));
        std::snprintf(h, sizeof h, "%u", static_cast<unsigned>(theirs));
        DesyncNote(kh2coop::desync::Domain::Story, slot.Key(), o, h, 0, age);
    }
}

void FriendFrame(u32 now) {
    // Only from the host's current story: after its story changed, the flags we hold are old until the next fetch.
    if (g_mode != 1 || !g_haveHostFlags || g_lastHostDigest != g_fetchedHash || !SetterReady() || !Calm()) return;
    unsigned done = 0;
    const bool sceneBusy = SceneSyncSceneBusy();
    const u32 settle = g_fast ? story_rules::SettleMs(story_rules::SettleInput{
                                    RoomFollowWithHost(), sceneBusy, story_rules::QuietMs(now, g_lastBusyMs),
                                    story_rules::kSetterKeepsLiveRoom})
                              : story_rules::kSettleSlowMs;
    for (unsigned i = 0; i < kFlagCount && done < kSetsPerFrame; ++i) {
        const u32 since = g_missingSince[i];
        if (!story_rules::FlagDue(now, since, settle)) continue;
        const u32 flag = FlagAt(i);
        if (OwnFlag(flag)) {
            g_missingSince[i] = 0;
            continue;
        }
        if (FlagIn(const_cast<const u8*>(reinterpret_cast<volatile const u8*>(Flags())), flag)) {
            g_missingSince[i] = 0;  // our own game set it meanwhile
            continue;
        }
        const std::uintptr_t script = WorldScript(flag / 0x400);
        if (!script) continue;  // its world's script isn't loaded: it waits for that world
        u16 entry = 0;
        const bool bySetter = EntryReadable(script, flag % 0x400, entry) && entry >= 2 * (flag % 0x400 + 1);
        if (bySetter) {
            __try {
                reinterpret_cast<void(__fastcall*)(u32)>(GameBase() + kSetProgressFlag)(flag);
            } __except (SetterFaultFilter(GetExceptionInformation())) {
                static u32 faults = 0;
                LogLine("story sync: the game's setter faulted on flag %#x (its bit is set; script %p, entry %#x, read "
                    "%p)%s", flag, reinterpret_cast<void*>(script), entry, reinterpret_cast<void*>(g_faultRead),
                    ++faults >= 3 ? ": no more flags set this session" : "");
                if (faults >= 3) g_sigOk = false;
            }
        } else {
            SetBit(flag);
        }
        g_missingSince[i] = 0;
        ++g_set;
        if (settle < story_rules::kSettleSlowMs) ++g_setFast;
        ++done;
        if (g_setLogged++ < 40)
            LogLine("story sync: flag %#x (world %02X) set from the host's story (missing %u ms, settle %u ms), %s", flag,
                flag / 0x400, now - since, settle,
                bySetter ? "through the game's setter" : "as a bit (no script of its own in its world's table)");
    }
}

}  // namespace

void StorySyncInit(bool host) {
    if (g_mode < 0) {
        g_fast = SettingInt("KH2COOP_STORY_FAST", 1) != 0;
        g_mode = SettingInt("KH2COOP_STORY_SYNC", 1);
        if (g_mode < 0 || g_mode > 2) g_mode = 1;
        LogLine("story sync: %s", g_mode == 0 ? "off (KH2COOP_STORY_SYNC=0)"
                                  : g_mode == 2 ? "check only: differences from the host's story are logged"
                                                : "on: story flags the host has are added to ours at calm moments");
        LogLine("story sync: speed %s (KH2COOP_STORY_FAST)", g_fast ? "on: digest on change, 1 s asks, 3 s settle when quiet in the host's room"
                                                                   : "off: 1 s digest, 3 s asks, 15 s settle");
    }
    g_on = g_mode != 0;
    StorySyncSetRole(host);
}

void StorySyncSetRole(bool host) {
    g_host = host;
    g_haveHostFlags = false;
    g_haveSentHash = false;
    g_lastBusyMs = 0;
    g_fetchedHash = 0;
    g_lastHostDigest = 0;
    g_loggedMissing = g_loggedExtra = ~0u;
    g_doorSentValid = false;
    g_haveHostDoor = g_hostDoorPending = false;
    std::memset(g_missingSince, 0, sizeof(g_missingSince));
}

void StorySyncFrame() {
    if (!g_on) return;
    const u32 now = NetLinkNowMs();
    __try {
        if (g_host) HostFrame(now);
        else {
            FriendDoorFrame();
            FriendTrackQuiet(now);
            FriendDesyncCheck(now);
            FriendFrame(now);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    // When flags were added, or at most every 5 minutes while the stories differ (a friend a step ahead differs all
    // the time).
    const bool setMoved = g_set != g_lastReportedSet;
    const bool differMoved = g_differ != g_lastReportedDiffer && now - g_lastStatsMs >= 10 * kStatsMs;
    if (now - g_lastStatsMs >= kStatsMs && (setMoved || differMoved)) {
        g_lastStatsMs = now;
        g_lastReportedSet = g_set;
        g_lastReportedDiffer = g_differ;
        LogLine("story sync: so far digests %u (%u differed), asks %u, flag packets sent %u, flags set %u (%u after the "
            "short settle), digests on a change %u", g_digests, g_differ, g_asks, g_sent, g_set, g_setFast,
            g_changeDigests);
    }
}

void StorySyncOnPacket(const char* buf, int n) {
    if (!g_on || n < static_cast<int>(sizeof(Head))) return;
    Head head;
    std::memcpy(&head, buf, sizeof(head));
    if (head.version != kWireVersion || head.build != NetLinkBuild()) return;
    const unsigned from = NetLinkReceivePlayerId();
    if (from == NetLinkPlayerId()) return;
    const u32 now = NetLinkNowMs();
    __try {
        if (g_host) {
            if (head.type == kAsk && n == static_cast<int>(sizeof(DigestPacket))) HostOnAsk(from, now);
            return;
        }
        if (from != 0) return;  // only the host's story counts
        if (head.type == kDoor && n == static_cast<int>(sizeof(DoorPacket))) {
            DoorPacket p;
            std::memcpy(&p, buf, sizeof(p));
            FriendOnDoor(p);
        } else if (head.type == kDigest && n == static_cast<int>(sizeof(DigestPacket))) {
            DigestPacket p;
            std::memcpy(&p, buf, sizeof(p));
            FriendOnDigest(p, now);
        } else if (head.type == kFlags && n == static_cast<int>(sizeof(FlagsPacket))) {
            FlagsPacket p;
            std::memcpy(&p, buf, sizeof(p));
            FriendOnFlags(p, now);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

}  // namespace kh2coop
