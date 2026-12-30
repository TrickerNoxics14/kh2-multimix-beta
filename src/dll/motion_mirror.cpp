// Motion mirror: forwards the animations that the regular pose stream cannot express to the other game ("KH2M").
//
// The pose stream only knows the motion table of the actor itself. Three situations start motions from somewhere
// else, and this module sends those as discrete events:
//
//   * Limit motions. The motion comes out of a separate BAR archive, together with an effect (PAX) block. The sender
//     names the archive, the motion number and the effect block; the receiver finds its own copy of that archive and
//     runs the game's "play motion from archive" routine on it.
//   * Captured motions (reaction commands). A script makes one actor play a motion that lives in another actor's
//     motion set. The sender names both actors, the archive, the motion and the blend time; the receiver runs the
//     game's capture routine.
//   * Spells. Only the spell number travels; the receiver casts that spell on its stand-in for the caster.
//
// Protective hooks that are active whenever they could be installed: no attack is filed for a motion we replayed;
// attacks of the stand-in's spells never connect; motion objects that were already destroyed are cut loose before
// the game steps, poses or replaces them; hit effects whose attacker no longer exists are dropped; effect flag writes
// on null or released effects are ignored; Limit attacks without a running Limit in this game never connect.
//
// Setting KH2COOP_MIRROR_MOTIONS=0 disables everything, including the hooks.

#include "motion_mirror.hpp"

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <intrin.h>

#include "avatar_link.hpp"
#include "body_motion.hpp"
#include "capture_guard.hpp"
#include "capture_route_rules.hpp"
#include "cast_motion_rules.hpp"
#include "common.hpp"
#include "eternal_session.hpp"
#include "follow.hpp"
#include "form_look.hpp"
#include "file_heap.hpp"
#include "held_reader_rules.hpp"
#include "hit_land.hpp"
#include "hit_land_rules.hpp"
#include "limit_file.hpp"
#include "limit_preload.hpp"
#include "limit_stage0.hpp"
#include "motion_life.hpp"
#include "party_link.hpp"
#include "party_players.hpp"
#include "peer_restart_rules.hpp"
#include "prize_guard.hpp"
#include "puppet.hpp"
#include "shared_move.hpp"
#include "spell_hold.hpp"
#include "world_sync.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

using U8 = std::uint8_t;
using U16 = std::uint16_t;
using U32 = std::uint32_t;
using U64 = std::uint64_t;
using I32 = std::int32_t;
using Addr = std::uintptr_t;

// ------------------------------------------------------------------ network format

constexpr U32 kPacketTag = 0x4D32484B;
constexpr U16 kProtocolRev = 3;
constexpr int kMaxEventsInPacket = 16;

enum : U8 { kEvFile = 1, kEvCapture = 2, kEvSpell = 3 };
enum : U8 { kWhoNone = 0, kWhoSora = 1, kWhoCompanion = 2, kWhoSameAddr = 3, kWhoYou = 4 };

#pragma pack(push, 1)
struct WireHead {
    U32 tag;
    U16 rev;
    U32 build;
    U8 count;
};
struct WireEvent {
    U32 seq;
    U32 stampMs;
    U16 roomId;
    U8 type;
    U8 dstRole;
    U8 srcRole;
    U8 spare;
    U32 dstObj;
    U32 srcWhere;
    U32 srcObj;
    I32 motionId;
    float blendTime;
    U32 barOff;
    U32 barEntries;
    U32 paxOff;
    U32 barHash;
    U32 nameHash;
    U16 srcNet;
    U16 srcInst;
};
#pragma pack(pop)
static_assert(sizeof(WireHead) == 11, "packet header is 11 bytes");
static_assert(sizeof(WireEvent) == 58, "event is 58 bytes");

// ------------------------------------------------------------------ game layout (offsets from the exe base)

constexpr Addr kNow = static_cast<Addr>(::kh2coop::offsets::kNow);
constexpr Addr kListHead = static_cast<Addr>(::kh2coop::offsets::kListHead);
constexpr Addr kFriend1Actor = static_cast<Addr>(::kh2coop::offsets::kFriend1Actor);
constexpr Addr kHandleTable = 0x2B0D720;
constexpr Addr kScriptThread = static_cast<Addr>(::kh2coop::offsets::kScriptThread);
constexpr Addr kSpellSlotTable = 0x2A23A80;
constexpr Addr kMagicList = static_cast<Addr>(::kh2coop::offsets::kMagicList);
constexpr Addr kEffects = static_cast<Addr>(::kh2coop::offsets::kEffects);
constexpr Addr kLoadedFileList = 0x29F33C8;
constexpr Addr kDecodeFn = 0x4AD270;
constexpr Addr kEffectZeroFn = 0x2C4050;
constexpr Addr kEffectFillFn = 0x2C6320;
constexpr Addr kEffectRemoveFn = 0x2C5730;
constexpr Addr kCastSpellFn = 0x3A9DD0;
constexpr Addr kScriptAttackRet = 0x4371D9;
constexpr Addr kImageBytes = 0x3000000;

// Fields of an actor object.
constexpr Addr kActorNext = 0xA90;
constexpr Addr kActorRow = 0x918;
constexpr Addr kOffActorMotionSetId = 0x158;
constexpr Addr kActorMotionId = 0x180;
constexpr Addr kActorTeam = 0x4DC;
constexpr Addr kActorMotionState = 0x18C;  // bit 1: the motion has ended (script call 1/14)
constexpr Addr kActorBank = 0x2B8;
constexpr Addr kActorScriptHook = 0xD48;
constexpr Addr kActorCastRecord = 0xDA0;
constexpr Addr kActorFlagWord = 0x124;

// ------------------------------------------------------------------ limits and timers

constexpr U64 kKeepWindowMs = 500;
constexpr U64 kLateAfterMs = 1000;
constexpr U64 kFxIdleMs = 1500;
constexpr U64 kStatsPeriodMs = 30000;
constexpr int kNetWaitFrames = 5;
constexpr int kOutRing = 32;
constexpr int kLooseRing = 8;
constexpr int kInboundCap = 32;  // five other players' bursts (a Limit's files and captures) at once
constexpr int kHeldCap = 8;  // up to five copies cast while Limit holds run (six players)
constexpr int kFxPool = 4;
constexpr int kBarMemoSize = 8;
constexpr int kQuietRing = 32;
constexpr int kGoodVtableCap = 16;
constexpr int kSpellSlotCount = 6;

// ------------------------------------------------------------------ local records

struct OutSlot {
    WireEvent ev;
    int sends;
    U64 firstAt;  // wall-clock ms of the first send (the resend schedule is time-based, not frame-based)
    bool skipHost;  // for the other friends only (a grab replay the host already played on our copy)
};
struct LooseCapture {  // a capture whose source has no world-sync number yet
    WireEvent ev;
    Addr target;
    Addr source;
    U8 role;
    U32 stamp;
    int waited;
    bool skipHost;
};
struct Inbound {
    WireEvent ev;
    U64 arrivedAt;
    unsigned from;  // sender index; its copy plays that player's Sora
    bool waited = false;  // counted once in g_cntLimWaited
};
struct Held {  // a motion we started on a copy and must not overwrite
    Addr actor;
    Addr bank;
    int motionNum;
    U64 startedAt;
    bool isSpell;
    U16 room;  // room it was filed in: the game reuses actor addresses after a room load
    // (spell holds) the sender's player index, when its pose left the cast motion, its last frame on it.
    unsigned from = 0;
    U64 peerChangedAt = 0;  // 0 while the sender's pose shows the cast motion
    bool haveSender = false;
    float senderLast = 0.0f;
    U64 lastLogAt = 0;
    float copyMax = 0.0f;       // highest frame the copy's cast clip showed during the hold
    bool copyWrapped = false;   // ... and whether it then fell back (the clip looped at its end)
    bool poseSeen = false;      // (not spells) their pose showed the motion too: when it stops, so does ours
};
struct OwnFx {
    alignas(16) U64 block[8];  // the game's effect instance occupies 0x30 bytes
    Addr actor;
    Addr pax;
    U16 room;
    unsigned from;  // whose Limit
    U64 lastActive;
    bool broken;
    U32 frames;
    U32 framesWithFx;
};
struct BarMemo {
    U32 barHash;
    U32 nameHash;
    Addr bar;
    U64 at;
    Addr dead = 0;       // a miss because the scan's hit had only dead motion objects: that bar
    Addr deadVptr = 0;   // and the vtable its motion object held
};
struct BarDigest {
    U32 all;
    U32 names;
};

// ------------------------------------------------------------------ module state

bool g_mirrorEnabled = false;
bool g_isHostRole = false;
bool g_replayInProgress = false;
bool g_outputSilenced = false;
bool g_captureToPeers = false;  // while silenced, a capture is still reported (to the non-host peers)
Addr g_replayFocusActor = 0;

OutSlot g_out[kOutRing];
int g_outHead = 0;
U32 g_nextSeq = 1;
LooseCapture g_loose[kLooseRing];

U32 g_newestSeq[kPartyPlayerCount] = {};  // newest event number seen from each player
unsigned g_partnerSkipLogs = 0;           // Limit partner parts of the 3rd / 4th player (not mirrored)
Inbound g_inbound[kInboundCap];
int g_inboundCount = 0;
Held g_held[kHeldCap];

U32 g_cntSent = 0, g_cntNotSentLogs = 0, g_cntNumberedLate = 0, g_cntNeverNumbered = 0;
U32 g_cntPlayed = 0, g_cntSkipped = 0, g_cntPlayLogs = 0, g_cntSkipLogs = 0, g_cntAttacksDropped = 0;
U32 g_cntPaired = 0, g_cntPairWaits = 0, g_cntSharedSkips = 0;
// A friend's Limit (kEvFile) events: received / played / waited for the sender's clock / skipped by reason.
U32 g_cntLimRecv = 0, g_cntLimPlayed = 0, g_cntLimWaited = 0, g_cntLimLastRecv = 0;
U32 g_cntLimSkip[static_cast<unsigned>(limit_stage0::SkipClass::Count)] = {};
// Cost of the exe-image scans LocateBar runs (game thread): all scans, those after an expired miss memo, total / worst ms.
U32 g_cntBarScans = 0, g_cntBarRescans = 0;
U64 g_barScanMsTotal = 0, g_barScanMsMax = 0;
U32 g_cntSpellsSent = 0, g_cntSpellsCast = 0, g_cntQuietMade = 0, g_cntQuietHits = 0, g_cntCastLets = 0;
// Probe (KH2COOP_REFLECT_PROBE=1, off by default): for 4 s after each of our own Sora's casts, log the spell, the
// attacks our Sora makes and every attack the game tests against our Sora (exe+0x3D2060's answer). This shows which
// spell is Reflect and how long its barrier keeps enemy attacks off us.
int g_reflectProbe = -1;  // -1 = setting not read yet
U64 g_probeCastMs = 0;
U32 g_probeSpell = 0;
U32 g_probeLines = 0;
constexpr U64 kProbeWindowMs = 4000;
constexpr U32 kProbeLineCap = 3000;
U32 g_cntFlagSkipped = 0, g_cntStepDropped = 0, g_cntHitFxSkipped = 0, g_cntFileAttackSkipped = 0,
    g_cntNoLimitHits = 0, g_cntDeadMotions = 0, g_cntNobodyToHit = 0;
U64 g_statsAt = 0;
U32 g_statsLastTotal = 0;

U64 g_emptyFx[8] = {};
OwnFx g_fxPool[kFxPool];
int g_fxEnabled = -1;
U32 g_fxMade = 0, g_fxEnded = 0, g_fxLogs = 0;

BarMemo g_barMemo[kBarMemoSize];
int g_barMemoNext = 0;

// One entry per recast spell, keyed by (copy, record). A single global would let a second copy casting inside one
// script window overwrite the first, whose trigger would then be answered "not ours".
spell_hold::CastLedger<8> g_castLedger;
// The spell hold's release (KH2COOP_SPELL_RELEASE_V2, default 1; 0 = the old rule: the sender's pose change, or the copy's
// own motion id moving on, ends it).
int g_spellReleaseV2 = -1;
// KH2COOP_SPELL_HOLD_WRAP (default 1; 0 = only the test "copy frame >= sender's last frame"): a cast clip that loops
// at its own end ends the hold (the wrap, or within 1.5 frames of the sender's last frame) instead of replaying its
// first frames until the 600 ms cap.
int g_spellHoldWrap = -1;
U32 g_cntSpellDoneByWrap = 0, g_cntSpellDoneByTolerance = 0;
U32 g_cntSpellHolds = 0, g_cntSpellReleased[6] = {}, g_cntSpellEarly = 0, g_cntSpellFaults = 0, g_cntSpellHoldLogs = 0;
constexpr U32 kSpellHoldLogCap = 600;
constexpr U64 kSpellHoldLogEveryMs = 100;
// What the last released spell hold of a copy was (the puppet must not set that cast motion again).
struct FinishedCast {
    Addr actor = 0;
    int motion = -1;
    U16 room = 0;
    U64 at = 0;
};
FinishedCast g_finishedCast;
spell_hold::AfterHold<8> g_afterHold;
constexpr U64 kFinishedKeepMs = 3000;
bool g_castInProgress = false;
Addr g_quietRing[kQuietRing];
int g_quietCursor = 0;
Addr g_strikeRing[kQuietRing];  // land_rules::CopyAttack::HostStrike
int g_strikeCursor = 0;
int g_debugSlot = -1;
// A cast that asks for a motion our body lacks leaves the player with no clip (bind pose, frame counter stopped) and a
// cast state that waits for a trigger which never comes. The guard sits in DetourCast; the debug cast refuses by
// default.
bool g_debugCastOrigin = false;   // set by RunDebugCast around the game's cast call
bool g_debugCastRefused = false;  // set by the guard when it refused that call
U32 g_cntCastGuardRefused = 0, g_cntCastGuardWould = 0, g_cntCastGuardNoRecord = 0, g_cntCastGuardOff = 0;

Addr g_purecallAddr = 0;
U64 g_liveVtables[kGoodVtableCap];
int g_liveVtableCount = 0;

// ------------------------------------------------------------------ game function signatures

using GameDecodeFn = Addr(__fastcall*)(U32);
using EffectZeroFn = void(__fastcall*)(void*);
using EffectFillFn = void(__fastcall*)(void*, Addr, int);
using EffectRemoveFn = void(__fastcall*)(void*);
using CastSpellFn = void(__fastcall*)(Addr, U32);

using FileMotionFn = int(__fastcall*)(void* owner, Addr bar, void* paxSlot, Addr target, int motion, float blend,
                                      int* users);  // the started motion's number (actor+0x184): the Limit's script waits for it
using CaptureFn = int(__fastcall*)(Addr* motionSet, Addr target, int motion, float blend);
using MotionAttackFn = void(__fastcall*)(U32* set, int a, int b, Addr c, int d);
using CastFn = Addr(__fastcall*)(Addr actor, U32 spell, U8 air);
using AttackNewFn = Addr(__fastcall*)(Addr self, Addr owner, Addr a3, U32 a4, U32 a5, I32 a6, U32 a7);
using CanHitFn = U64(__fastcall*)(Addr attack, Addr actor);
using EffectFlagFn = void(__fastcall*)(Addr effect);
using MotionStepFn = void(__fastcall*)(Addr controller, float dt);
using MotionFrameFn = void(__fastcall*)(Addr controller, float dt);
using MotionPoseFn = Addr(__fastcall*)(Addr controller, Addr out, float time);
using HitEffectFn = void(__fastcall*)(Addr p1, Addr p2, Addr p3, Addr p4, U64 p5);

FileMotionFn g_origFileMotion = nullptr;
CaptureFn g_origCapture = nullptr;
MotionAttackFn g_origMotionAttack = nullptr;
CastFn g_origCast = nullptr;
AttackNewFn g_origAttackNew = nullptr;
CanHitFn g_origCanHit = nullptr;
EffectFlagFn g_origEffectFlag = nullptr;
MotionStepFn g_origMotionStep = nullptr;
MotionFrameFn g_origMotionFrame = nullptr;
MotionPoseFn g_origMotionPose = nullptr;
HitEffectFn g_origHitEffect = nullptr;

// ------------------------------------------------------------------ raw memory access

Addr Base() { return GameBase(); }

// Copies a T from `where`, or returns a zeroed T when the address is low or unmapped.
template <class T>
T ReadAt(Addr where) {
    T out{};
    if (where >= 0x10000) {
        __try {
            std::memcpy(&out, reinterpret_cast<const void*>(where), sizeof(T));
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            out = T{};
        }
    }
    return out;
}

Addr ReadPtrAt(Addr where) { return ReadAt<Addr>(where); }

// Turns a game handle into an object pointer using the base table directly.
Addr HandleToPtr(U32 handle) {
    if ((handle & 0x80000000u) == 0) return 0;
    const Addr tableIndex = (handle >> 25) & 0x3F;
    const Addr base = ReadAt<Addr>(Base() + kHandleTable + 8 * tableIndex);
    if (base == 0 || base == ~Addr(0)) return 0;
    return base | (handle & 0x1FFFFFF);
}

// The game's own decoder, for the places where our answer must match the game's.
Addr GameHandleToPtr(U32 handle) { return reinterpret_cast<GameDecodeFn>(Base() + kDecodeFn)(handle); }

bool ReadQword(Addr where, U64& out) {
    if (where < 0x10000) return false;
    U64 value = 0;
    SIZE_T copied = 0;
    const BOOL okRead =
        ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(where), &value, sizeof(value), &copied);
    if (!okRead || copied != sizeof(value)) return false;
    out = value;
    return true;
}

// A game file's place as the "offset from the exe" the wire carries: inside the exe image or, with the file heap moved
// (64 MB of our own at exe+0x2C303C0), inside that heap. An image-only bound would read every Limit file past
// exe+0x3000000 as "not a BAR" (limit_file.hpp).
U32 ExeOffsetOf(Addr p) {
    return limit_file::WireOffsetOf(p, Base(), kImageBytes, FileHeapMoved() ? FileHeapStart() : 0,
                                    FileHeapMoved() ? FileHeapEnd() : 0);
}

U16 CurrentRoom() { return ReadAt<U16>(Base() + kNow); }

Addr LocalSora() { return ReadPtrAt(Base() + kListHead); }

bool ReflectProbeOn() {
    if (g_reflectProbe < 0) g_reflectProbe = SettingInt("KH2COOP_REFLECT_PROBE", 0) == 1 ? 1 : 0;
    return g_reflectProbe == 1;
}

// Milliseconds since our Sora's last cast while within the probe's window, else -1.
long long ProbeSinceCast() {
    if (!ReflectProbeOn() || g_probeCastMs == 0 || g_probeLines >= kProbeLineCap) return -1;
    const U64 since = GetTickCount64() - g_probeCastMs;
    return since <= kProbeWindowMs ? static_cast<long long>(since) : -1;
}

// Walks the game's actor chain looking for `actor`.
bool ActorListed(Addr actor) {
    if (!actor) return false;
    bool hit = false;
    __try {
        Addr cur = *reinterpret_cast<Addr*>(Base() + kListHead);
        int budget = 512;
        while (cur && budget-- > 0) {
            if (cur == actor) {
                hit = true;
                break;
            }
            cur = HandleToPtr(*reinterpret_cast<U32*>(cur + kActorNext));
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        hit = false;
    }
    return hit;
}

U32 ObjectIdOf(Addr actor) {
    if (!actor) return 0;
    const Addr row = ReadPtrAt(actor + kActorRow);
    return IsObjectEntry(row) ? ReadAt<U32>(row) : 0;
}

// Name of the actor's model for log lines; the text lives in a small rotating buffer.
const char* ModelName(Addr actor) {
    static char ring[4][32];
    static int turn = 0;
    char* dst = ring[turn++ & 3];
    std::memcpy(dst, "?", 2);
    if (!actor) return dst;
    const Addr row = ReadPtrAt(actor + kActorRow);
    if (!IsObjectEntry(row)) return dst;
    char tmp[32];
    int len = 0;
    __try {
        const char* text = reinterpret_cast<const char*>(row + 8);
        while (len < 31 && text[len]) {
            tmp[len] = text[len];
            ++len;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return dst;
    }
    if (len > 0) {
        std::memcpy(dst, tmp, len);
        dst[len] = 0;
    }
    return dst;
}

const char* PeerWord() { return g_isHostRole ? "friend" : "host"; }

// ------------------------------------------------------------------ BAR archives and PAX blocks

bool HasMagic(Addr p, const char* magic, int len) {
    if (!ExeOffsetOf(p)) return false;
    char head[4] = {};
    __try {
        std::memcpy(head, reinterpret_cast<const void*>(p), len);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return std::memcmp(head, magic, len) == 0;
}

bool LooksLikePax(Addr p) { return HasMagic(p, "PAX_", 4); }

U32 BarEntryCount(Addr p) { return HasMagic(p, "BAR", 3) ? ReadAt<U32>(p + 4) : 0; }

// FNV-1a over the archive's entry table. `all` covers each 16-byte row except bytes 8..11; `names` covers only the
// first 8 bytes of each row.
bool DigestBar(Addr bar, U32 count, BarDigest& out) {
    if (count == 0 || count > 4096) return false;
    __try {
        U32 all = 2166136261u ^ count;
        U32 names = all;
        for (U32 i = 0; i < count; ++i) {
            const U8* row = reinterpret_cast<const U8*>(bar + 0x10 + 0x10 * static_cast<Addr>(i));
            for (int k = 0; k < 8; ++k) {
                all = (all ^ row[k]) * 16777619u;
                names = (names ^ row[k]) * 16777619u;
            }
            for (int k = 12; k < 16; ++k) all = (all ^ row[k]) * 16777619u;
        }
        out.all = all;
        out.names = names;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void DescribeBar(const char* what, Addr bar, U32 count) {
    BarDigest dg{};
    DigestBar(bar, count, dg);
    char firstNames[48];
    firstNames[0] = 0;
    __try {
        int used = 0;
        const U32 limit = count < 4 ? count : 4;
        for (U32 i = 0; i < limit; ++i) {
            char label[5] = {};
            std::memcpy(label, reinterpret_cast<const void*>(bar + 0x10 + 0x10 * static_cast<Addr>(i) + 4), 4);
            used += std::snprintf(firstNames + used, sizeof(firstNames) - used, "%s%.4s", i ? " " : "", label);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    LogLine("motion mirror: %s exe+0x%X: %u entries, contents %08X, names %08X, first entries %s", what, ExeOffsetOf(bar),
        count, dg.all, dg.names, firstNames);
}

bool CanReadPages(DWORD protect) {
    if (protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
    constexpr DWORD kPlain = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY;
    constexpr DWORD kExec = PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    return (protect & (kPlain | kExec)) != 0;
}

motion_life::Life ProbeBarLife(Addr bar, I32 motionId, Addr* vtable);

// Looks through [lo, hi) on 16-byte boundaries for a BAR with `count` entries. A full-contents match whose motion
// objects are alive returns at once; a dead one (an old image) is remembered in deadHit / deadV and the scan goes on,
// so a live copy that lies after a dead image is still found. A names-only match is counted and the latest one
// remembered.
Addr ScanRangeForBar(Addr lo, Addr hi, U32 count, U32 barHash, U32 nameHash, I32 motionId, Addr& weakHit, int& weakCount,
                     Addr& deadHit, Addr& deadV) {
    __try {
        Addr q = (lo + 15) & ~static_cast<Addr>(15);
        for (; q + 16 <= hi; q += 16) {
            if ((*reinterpret_cast<const U32*>(q) & 0xFFFFFF) != 0x524142) continue;
            if (*reinterpret_cast<const U32*>(q + 4) != count) continue;
            BarDigest dg{};
            if (!DigestBar(q, count, dg)) continue;
            if (dg.all == barHash) {
                Addr v = 0;
                if (motion_life::MayMemoizeAsBar(true, ProbeBarLife(q, motionId, &v))) return q;
                if (!deadHit) {
                    deadHit = q;
                    deadV = v;
                }
                continue;
            }
            if (dg.names == nameHash) {
                weakHit = q;
                ++weakCount;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return 0;
}

// Invokes visit(lo, hi) on each readable stretch of [imageLo, imageHi) until one call returns nonzero.
template <class Visitor>
Addr VisitRegionsIn(Addr imageLo, Addr imageHi, Visitor visit) {
    Addr at = imageLo;
    while (at < imageHi) {
        MEMORY_BASIC_INFORMATION info{};
        if (!VirtualQuery(reinterpret_cast<LPCVOID>(at), &info, sizeof(info))) break;
        const Addr regionLo = reinterpret_cast<Addr>(info.BaseAddress);
        const Addr regionHi = regionLo + info.RegionSize;
        if (regionHi <= at) break;
        if (info.State == MEM_COMMIT && CanReadPages(info.Protect)) {
            const Addr from = regionLo < imageLo ? imageLo : regionLo;
            const Addr to = regionHi > imageHi ? imageHi : regionHi;
            if (const Addr hit = visit(from, to)) return hit;
        }
        at = regionHi;
    }
    return 0;
}

// The exe image, then the moved file heap (where the game's files are once that heap is on).
template <class Visitor>
Addr VisitExeRegions(Visitor visit) {
    if (const Addr hit = VisitRegionsIn(Base(), Base() + kImageBytes, visit)) return hit;
    if (FileHeapMoved()) {
        const Addr imageEnd = Base() + kImageBytes;  // the heap's first MB lie inside the image: scanned already
        const Addr lo = FileHeapStart() > imageEnd ? FileHeapStart() : imageEnd;
        if (FileHeapEnd() > lo) return VisitRegionsIn(lo, FileHeapEnd(), visit);
    }
    return 0;
}

void ListSimilarBarsIn(Addr lo, Addr hi, U32 count, int& shown) {
    __try {
        Addr q = (lo + 15) & ~static_cast<Addr>(15);
        while (q + 16 <= hi && shown < 16) {
            if ((*reinterpret_cast<const U32*>(q) & 0xFFFFFF) == 0x524142) {
                const U32 n = *reinterpret_cast<const U32*>(q + 4);
                if (n + 20 >= count && n <= count + 20) {
                    DescribeBar("  a BAR like it:", q, n);
                    ++shown;
                }
            }
            q += 16;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void ListSimilarBars(U32 count) {
    int shown = 0;
    VisitExeRegions([&](Addr lo, Addr hi) -> Addr {
        ListSimilarBarsIn(lo, hi, count, shown);
        return 0;
    });
    if (shown == 0) LogLine("motion mirror:   no BAR with %u +/- 20 entries in the exe's memory", count);
}

// Searches the game's loaded-file chain for the archive with this entry count and names hash.
Addr LoadedBarMatching(U32 count, U32 nameHash) {
    __try {
        Addr entry = *reinterpret_cast<Addr*>(Base() + kLoadedFileList);
        int budget = 4096;
        while (entry && budget-- > 0) {
            if (*reinterpret_cast<const U8*>(entry + 1) == 3) {
                const Addr payload = *reinterpret_cast<const Addr*>(entry + 0x58);
                BarDigest dg{};
                if (BarEntryCount(payload) == count && DigestBar(payload, count, dg) && dg.names == nameHash)
                    return payload;
            }
            const U32 link = *reinterpret_cast<const U32*>(entry + 0x70);
            entry = link ? GameHandleToPtr(link) : 0;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return 0;
}

// Is the motion object behind the Limit motion in this bar alive? Only "destroyed" counts as dead.
motion_life::Life ProbeBarLife(Addr bar, I32 motionId, Addr* vtable) {
    Addr v = 0;
    const motion_life::Life life = BodyMotionBarLife(bar, motionId, &v);
    if (vtable) *vtable = v;
    return life;
}

// Locates, in this game's memory, the archive that the sender used for a Limit; results are memoized. A hit (memoized
// or scanned) is played from only if its motion objects are alive: the digest sees only the entry table, which the
// game's file mover leaves in a file's old image after it destroyed the objects there. A dead hit is remembered as a
// miss and reported through deadBar / deadVptr.
Addr LocateBar(U32 count, U32 barHash, U32 nameHash, U32 theirOffset, I32 motionId, Addr* deadBar, Addr* deadVptr) {
    const U64 now = GetTickCount64();
    // How long a "no such file" answer holds (KH2COOP_LIMIT_MISS_MS, default 250; 5000 = the old behaviour).
    static const U64 missWindowMs = []() {
        const int v = SettingInt("KH2COOP_LIMIT_MISS_MS", static_cast<int>(limit_stage0::kMissRecheckMs));
        return static_cast<U64>(v < 0 ? 0 : v);
    }();
    bool afterMiss = false;  // this scan runs because a miss memo expired (not a first look)
    for (int i = 0; i < kBarMemoSize; ++i) {
        BarMemo& m = g_barMemo[i];
        if (m.at == 0 || m.barHash != barHash || m.nameHash != nameHash) continue;
        if (m.bar != 0) {
            BarDigest dg{};
            if (BarEntryCount(m.bar) == count && DigestBar(m.bar, count, dg) && dg.names == nameHash) {
                Addr v = 0;
                const motion_life::Life life = ProbeBarLife(m.bar, motionId, &v);  // re-probed at every use
                if (motion_life::AcceptBar(false, life)) return m.bar;
                if (deadBar) *deadBar = m.bar;
                if (deadVptr) *deadVptr = v;
            }
        } else if (limit_stage0::MissMemoValid(now, m.at, missWindowMs)) {
            if (m.dead != 0) {
                if (deadBar) *deadBar = m.dead;
                if (deadVptr) *deadVptr = m.deadVptr;
            }
            return 0;
        } else {
            afterMiss = true;
        }
        m = BarMemo{};
    }

    const U64 scanStart = GetTickCount64();
    Addr weakHit = 0;
    int weakCount = 0;
    Addr deadHit = 0, deadV = 0;
    Addr hit = VisitExeRegions([&](Addr lo, Addr hi) -> Addr {
        return ScanRangeForBar(lo, hi, count, barHash, nameHash, motionId, weakHit, weakCount, deadHit, deadV);
    });
    if (!hit && weakCount == 1) hit = weakHit;
    {
        const U64 scanMs = GetTickCount64() - scanStart;
        ++g_cntBarScans;
        if (afterMiss) ++g_cntBarRescans;
        g_barScanMsTotal += scanMs;
        if (scanMs > g_barScanMsMax) g_barScanMsMax = scanMs;
    }

    if (hit && hit == weakHit) {
        // A names-only hit was not probed by the scan: probe it here before it may be memoized.
        const motion_life::Life life = ProbeBarLife(hit, motionId, &deadV);
        if (!motion_life::MayMemoizeAsBar(true, life)) {
            deadHit = hit;
            hit = 0;
        } else {
            deadHit = 0;
            deadV = 0;
        }
    } else if (hit) {
        deadHit = 0;  // an exact hit that the scan already probed live
        deadV = 0;
    }
    g_barMemo[g_barMemoNext] = BarMemo{barHash, nameHash, hit, now, deadHit, deadV};
    g_barMemoNext = (g_barMemoNext + 1) % kBarMemoSize;

    if (deadHit) {
        if (deadBar) *deadBar = deadHit;
        if (deadVptr) *deadVptr = deadV;
        LogLine("motion mirror: the %s's Limit file (exe+0x%X there, %u entries) has a copy at exe+0x%X in our game, but its "
            "motion objects are destroyed (vtable %#llx): not used",
            PeerWord(), theirOffset, count, ExeOffsetOf(deadHit), static_cast<unsigned long long>(deadV));
    } else if (hit) {
        LogLine("motion mirror: the %s's Limit file (exe+0x%X there, %u entries) is at exe+0x%X in our game (found by its "
            "contents%s)",
            PeerWord(), theirOffset, count, ExeOffsetOf(hit), hit == weakHit ? ", names only" : "");
    } else {
        LogLine("motion mirror: the %s's Limit file (exe+0x%X there, %u entries, contents %08X, names %08X): no file with "
            "the same contents in our game%s",
            PeerWord(), theirOffset, count, barHash, nameHash, weakCount > 1 ? " (several with the same names)" : "");
        ListSimilarBars(count);
    }
    return hit;
}

// Finds the effect block belonging to the sender's Limit archive inside our copy of it.
Addr PaxInOurBar(U32 theirPax, U32 theirBar, Addr bar) {
    if (theirPax == 0) return 0;
    if (theirPax > theirBar) {
        const U32 delta = theirPax - theirBar;
        if (delta < 0x1000000 && LooksLikePax(bar + delta)) return bar + delta;
    }
    Addr onlyOne = 0;
    int found = 0;
    __try {
        U32 entries = BarEntryCount(bar);
        if (entries > 4096) entries = 4096;
        for (U32 i = 0; i < entries; ++i) {
            const Addr p = bar + *reinterpret_cast<const U32*>(bar + 0x10 + 0x10 * static_cast<Addr>(i) + 8);
            if (LooksLikePax(p)) {
                onlyOne = p;
                ++found;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
    return found == 1 ? onlyOne : 0;
}

// ------------------------------------------------------------------ who is who

// Events from the canonical peer are the classic two-player ones; players 3 and 4 act on copies of their own.
bool IsCanonical(unsigned from) {
    if (!PartyPlayersEnabled()) return true;
    return static_cast<int>(from) == PartyPlayersCanonicalPeer();
}

// Is `a` any remote player's Sora stand-in (main copy, its form body, or a 3rd / 4th player's copy)?
bool IsRemoteCopy(Addr a) {
    if (!a) return false;
    if (a == ProxyCloneActor() || a == ProxyDrivenActor()) return true;
    return PartyPlayersEnabled() && PartyPeerForActor(a) >= 0;
}

// The stand-in that plays `from`'s motions.
Addr CopyForMotions(unsigned from) {
    return IsCanonical(from) ? ProxyDrivenActor() : PartyPlayerForPeer(from);
}

// The stand-in that casts `from`'s spells.
Addr CopyForSpells(unsigned from) {
    return IsCanonical(from) ? ProxyCloneActor() : PartyPlayerForPeer(from);
}

// How to describe actor `a` to the other game. For kWhoSameAddr the exe-relative address goes to *where. A remote
// copy is never named by address (that address holds a different actor over there); it is either our Riku in his
// Session or nothing.
U8 RoleFor(Addr a, U32* where = nullptr) {
    if (where) *where = 0;
    if (!a) return kWhoNone;
    if (a == LocalSora()) return kWhoSora;
    if (IsRemoteCopy(a)) return EternalSessionLimitPartner(a) ? kWhoYou : kWhoNone;
    if (g_isHostRole || ProxyOurLimitActive() || ProxyLimitCommand()) {
        for (Addr slot = 0; slot < 2; ++slot) {
            if (a == ReadPtrAt(Base() + kFriend1Actor + 8 * slot)) return kWhoCompanion;
        }
    }
    if (!ActorListed(a)) return kWhoNone;
    if (where) *where = static_cast<U32>(a - Base());
    return kWhoSameAddr;
}

Addr ActorForRole(U8 role, U32 where, U32 obj, unsigned from) {
    if (role == kWhoSora) return CopyForMotions(from);
    // Any player's Limit partner: the host lends a companion to whichever player's Limit asked for it (world_sync
    // PickBorrow), and a friend's mirror of the host's companion plays it.
    if (role == kWhoCompanion) return HostWorldMirroredCompanion(obj, g_isHostRole ? static_cast<int>(from) : -1);
    if (role == kWhoYou) return EternalSessionMirroring() ? LocalSora() : 0;
    if (role == kWhoSameAddr) {
        const Addr a = Base() + where;
        return (ActorListed(a) && ObjectIdOf(a) == obj) ? a : 0;
    }
    return 0;
}

const char* RoleText(U8 role) {
    if (role == kWhoYou) return "own Riku (their Eternal Session)";
    if (role == kWhoSora) return "copy of their Sora";
    if (role == kWhoCompanion) return g_isHostRole ? "companion (the friend's Limit partner)" : "mirrored companion";
    return "actor";
}

// ------------------------------------------------------------------ outgoing side

void LogNotSent(const char* kind, Addr target, int motion, const char* why) {
    if (g_cntNotSentLogs++ < 20)
        LogLine("motion mirror: %s motion %d on %s not sent: %s", kind, motion, ModelName(target), why);
}

void Enqueue(WireEvent ev, Addr target, U8 role, U32 stamp = 0, bool skipHost = false) {
    ev.seq = g_nextSeq++;
    ev.stampMs = stamp ? stamp : NetLinkNowMs();
    ev.roomId = CurrentRoom();
    ev.dstRole = role;
    ev.dstObj = ObjectIdOf(target);
    g_out[g_outHead] = OutSlot{ev, 0, 0, skipHost};
    g_outHead = (g_outHead + 1) % kOutRing;
    ++g_cntSent;
}

Addr g_ownLimitPax = 0;  // the PAX of the Limit file our own Sora plays now (hit_fx_mirror.cpp sends its bursts)

// The first type-20 (LIMI) entry's target inside a loaded BAR: a loaded BAR's offsets are the game's handles.
void ReportFileMotion(Addr bar, void* paxSlot, Addr target, int motion, float blend) {
    const U8 role = RoleFor(target);
    if (role != kWhoSora && role != kWhoCompanion && role != kWhoYou) return;

    const Addr pax = paxSlot ? ReadPtrAt(reinterpret_cast<Addr>(paxSlot)) : 0;
    if (role == kWhoSora && LooksLikePax(pax)) g_ownLimitPax = pax;
    WireEvent ev{};
    ev.type = kEvFile;
    ev.motionId = motion;
    ev.blendTime = blend;
    ev.barOff = ExeOffsetOf(bar);
    ev.barEntries = BarEntryCount(bar);
    ev.paxOff = LooksLikePax(pax) ? ExeOffsetOf(pax) : 0;
    if (ev.barEntries == 0) {
        LogNotSent("Limit", target, motion, "its file isn't a BAR in the game's memory");
        return;
    }
    BarDigest dg{};
    if (!DigestBar(bar, ev.barEntries, dg)) {
        LogNotSent("Limit", target, motion, "its file's entries can't be read");
        return;
    }
    ev.barHash = dg.all;
    ev.nameHash = dg.names;

    static Addr announced[8];
    static int announceNext = 0;
    bool already = false;
    for (Addr b : announced) {
        if (b == bar) already = true;
    }
    if (!already) {
        announced[announceNext] = bar;
        announceNext = (announceNext + 1) % 8;
        DescribeBar("our Limit file", bar, ev.barEntries);
    }

    if (!g_isHostRole && role == kWhoCompanion) HostWorldOurLimitPartner(target);
    Enqueue(ev, target, role);
}

U16 NetNumberOf(Addr source, U16& instance) {
    if (g_isHostRole) return HostWorldNetIdOf(source, &instance);
    return HostWorldBoundTo(source, &instance);
}

void ReportCapture(Addr* motionSet, Addr target, int motion, float blend) {
    const U8 role = RoleFor(target);
    if (role != kWhoSora && role != kWhoCompanion) return;

    const Addr source = motionSet[2];
    WireEvent ev{};
    ev.type = kEvCapture;
    ev.motionId = motion;
    ev.blendTime = blend;
    U32 srcWhere = 0;
    ev.srcRole = RoleFor(source, &srcWhere);
    ev.srcWhere = srcWhere;
    ev.srcObj = ObjectIdOf(source);
    U16 instance = 0;
    ev.srcNet = NetNumberOf(source, instance);
    ev.srcInst = instance;
    ev.barOff = ExeOffsetOf(motionSet[0]);
    ev.barEntries = BarEntryCount(motionSet[0]);
    if (ev.barEntries == 0) {
        LogNotSent("captured", target, motion, "its source's file isn't a BAR");
        return;
    }
    const bool skipHost = g_outputSilenced && g_captureToPeers;
    if (ev.srcNet == 0) {
        for (int i = 0; i < kLooseRing; ++i) {
            if (g_loose[i].source != 0) continue;
            g_loose[i] = LooseCapture{ev, target, source, role, NetLinkNowMs(), 0, skipHost};
            return;
        }
    }
    if (ev.srcRole == kWhoNone && ev.srcNet == 0) {
        LogNotSent("captured", target, motion, "its source isn't an actor the peer has");
        return;
    }
    Enqueue(ev, target, role, 0, skipHost);
}

// Gives the captures that were waiting for a world-sync number another chance; sends or abandons them.
void ReleaseLooseCaptures() {
    for (int i = 0; i < kLooseRing; ++i) {
        LooseCapture& lc = g_loose[i];
        if (lc.source == 0) continue;
        U16 instance = lc.ev.srcInst;
        lc.ev.srcNet = NetNumberOf(lc.source, instance);
        lc.ev.srcInst = instance;
        if (lc.ev.srcNet == 0 && ++lc.waited < kNetWaitFrames) continue;
        if (lc.ev.srcNet != 0)
            ++g_cntNumberedLate;
        else
            ++g_cntNeverNumbered;
        if (lc.ev.srcRole == kWhoNone && lc.ev.srcNet == 0)
            LogNotSent("captured", lc.target, lc.ev.motionId, "its source isn't an actor the peer has");
        else
            Enqueue(lc.ev, lc.target, lc.role, lc.stamp, lc.skipHost);
        lc.source = 0;
    }
}

// Packs every event that still has sends left (oldest first, at most 16) into packets. The due set is worked out ONCE
// per flush (each event's send count and first-send time advance once, not per destination);
// capture_route_rules.hpp then says who gets which. Without an event marked skipHost (a grab replay the host already
// played) it is a single broadcast. With one, the host gets only the other events (NetLinkSendRawTo(0): a broadcast
// would hand every friend the events a second time) and each friend gets ONE packet with all of them, so its stream
// keeps the sender's number order (the receiver drops a number <= the newest as a repeat; a peers-only packet sent
// after a broadcast one would lose its lower number for good).
void FlushOutgoing() {
    char packet[sizeof(WireHead) + kMaxEventsInPacket * sizeof(WireEvent)];
    const U64 flushNow = GetTickCount64();
    capture_route::DueEvent due[kMaxEventsInPacket];
    WireEvent dueEv[kMaxEventsInPacket];
    int nDue = 0;
    for (int i = 0; i < kOutRing && nDue < kMaxEventsInPacket; ++i) {
        OutSlot& slot = g_out[(g_outHead + i) % kOutRing];
        if (slot.ev.seq == 0 || slot.sends >= limit_stage0::kMaxSends) continue;
        if (!limit_stage0::ResendDue(slot.sends, slot.sends ? flushNow - slot.firstAt : 0)) continue;
        if (slot.sends == 0) slot.firstAt = flushNow;
        ++slot.sends;
        due[nDue] = capture_route::DueEvent{slot.ev.seq, slot.skipHost};
        dueEv[nDue] = slot.ev;
        ++nDue;
    }
    capture_route::Packet routes[capture_route::kMaxPackets];
    const int nRoutes = capture_route::BuildPackets(due, nDue, NetLinkPlayerCount(), NetLinkPlayerId(), routes,
                                                    capture_route::kMaxPackets);
    for (int r = 0; r < nRoutes; ++r) {
        const capture_route::Packet& route = routes[r];
        for (int k = 0; k < route.count; ++k)
            std::memcpy(packet + sizeof(WireHead) + k * sizeof(WireEvent), &dueEv[route.idx[k]], sizeof(WireEvent));
        WireHead head{};
        head.tag = kPacketTag;
        head.rev = kProtocolRev;
        head.build = NetLinkBuild();
        head.count = static_cast<U8>(route.count);
        std::memcpy(packet, &head, sizeof(head));
        const int len = static_cast<int>(sizeof(WireHead) + route.count * sizeof(WireEvent));
        if (route.dest == capture_route::kBroadcast)
            NetLinkSendRaw(packet, len);
        else
            NetLinkSendRawTo(static_cast<unsigned>(route.dest), packet, len);
    }
}

// ------------------------------------------------------------------ spells

// The actor that the currently running script thread belongs to.
Addr RunningScriptActor() {
    __try {
        const Addr thread = *reinterpret_cast<Addr*>(Base() + kScriptThread);
        if (!thread) return 0;
        return *reinterpret_cast<Addr*>(thread + 0x60);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

bool CopyScriptRunning() { return IsRemoteCopy(RunningScriptActor()); }

// The team of the actor whose script runs now: 2 enemies, 3 the room's objects; 0 when no actor's script runs.
unsigned TeamOfRunningScript() {
    const Addr actor = RunningScriptActor();
    __try {
        return actor ? *reinterpret_cast<const volatile U32*>(actor + kActorTeam) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// Pointer to the spell record of menu slot `i` (callers wrap this in their own __try).
Addr SpellRecordOfSlot(int i) {
    return *reinterpret_cast<Addr*>(Base() + kSpellSlotTable + 0x50 * static_cast<Addr>(i) + 0x48);
}

int SlotOfSpell(U32 spell) {
    __try {
        for (int i = 0; i < kSpellSlotCount; ++i) {
            const Addr rec = SpellRecordOfSlot(i);
            if (rec && *reinterpret_cast<U16*>(rec + 0x26) == spell) return i;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return -1;
}

void TraceSpellSlotTable() {
    char line[160];
    line[0] = 0;
    __try {
        int used = 0;
        for (int i = 0; i < kSpellSlotCount; ++i) {
            const Addr rec = SpellRecordOfSlot(i);
            const unsigned spellId = rec ? *reinterpret_cast<U16*>(rec + 0x26) : 0;
            used += std::snprintf(line + used, sizeof(line) - used, " %d:0x%X", i, spellId);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    LogLine("motion mirror: our spell slots (slot:spell id, 0 = empty):%s", line[0] ? line : " unreadable");
}

// Does the spell thread list still contain `record`? Optionally logs what the walk saw.
bool MagicListHas(Addr record, bool verbose) {
    bool present = false;
    int steps = 0;
    U32 lastLink = 0;
    Addr head = 0, tail = 0;
    __try {
        head = *reinterpret_cast<Addr*>(Base() + kMagicList);
        tail = *reinterpret_cast<Addr*>(Base() + kMagicList + 8);
        Addr cur = head;
        while (cur && steps < 128) {
            if (cur == record) {
                present = true;
                break;
            }
            lastLink = *reinterpret_cast<U32*>(cur + 0xC);
            cur = HandleToPtr(lastLink);
            ++steps;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    if (verbose)
        LogLine("motion mirror: spells' thread list: %d entries before %s (last link 0x%08X), head exe+0x%X, tail exe+0x%X",
            steps, present ? "ours" : "its end", lastLink, ExeOffsetOf(head), ExeOffsetOf(tail));
    return present;
}

void ReportCast(Addr actor, U32 spell, U8 air) {
    if (actor != LocalSora()) return;
    WireEvent ev{};
    ev.type = kEvSpell;
    ev.motionId = static_cast<I32>(spell & 0xFFFF);
    ev.srcWhere = air;
    Enqueue(ev, actor, kWhoSora);
    ++g_cntSpellsSent;
}

// ------------------------------------------------------------------ incoming side

void LogSkip(const WireEvent& ev, const char* why) {
    ++g_cntSkipped;
    if (ev.type == kEvFile) ++g_cntLimSkip[static_cast<unsigned>(limit_stage0::ClassifySkip(why))];
    if (g_cntSkipLogs++ < 30) {
        const char* what = "spell";
        if (ev.type == kEvFile)
            what = "Limit motion";
        else if (ev.type == kEvCapture)
            what = "captured motion";
        LogLine("motion mirror: the %s's %s %d not played: %s", PeerWord(), what, ev.motionId, why);
    }
}

// Remembers a motion we started on `actor`, so later pose updates leave it alone while it plays.
void Hold(Addr actor, Addr bank, int motion, bool isSpell, unsigned from = 0) {
    int pick = -1;
    for (int i = 0; i < kHeldCap; ++i) {
        if (g_held[i].actor == actor) pick = i;
    }
    if (pick < 0) {
        for (int i = 0; i < kHeldCap; ++i) {
            if (g_held[i].actor == 0) {
                pick = i;
                break;
            }
        }
    }
    if (pick < 0) {
        pick = 0;
        for (int i = 1; i < kHeldCap; ++i) {
            if (g_held[i].startedAt < g_held[pick].startedAt) pick = i;
        }
    }
    g_held[pick] = Held{actor, bank, motion, GetTickCount64(), isSpell, CurrentRoom(), from};
    if (isSpell) {
        ++g_cntSpellHolds;
        if (g_finishedCast.actor == actor) g_finishedCast = FinishedCast{};  // a new cast: the old one's memo is void
    }
}

bool IsHeldMotionActive(Addr actor) {
    for (int i = 0; i < kHeldCap; ++i) {
        const Held& h = g_held[i];
        // An entry from another room belongs to an old actor at this address, not to this one.
        if (h.actor && h.actor == actor && h.room == CurrentRoom() && ReadPtrAt(actor + kActorBank) == h.bank) return true;
    }
    return false;
}

bool FxCopyingEnabled() {
    if (g_fxEnabled < 0) g_fxEnabled = (SettingInt("KH2COOP_COPY_LIMIT_FX", 1) != 0) ? 1 : 0;
    return g_fxEnabled != 0;
}

// Is our effect instance still linked into the game's effect list?
bool FxStillListed(const OwnFx& fx) {
    bool linked = false;
    __try {
        Addr cur = *reinterpret_cast<Addr*>(Base() + kEffects);
        int budget = 4096;
        while (cur && budget-- > 0) {
            if (cur == reinterpret_cast<Addr>(fx.block)) {
                linked = true;
                break;
            }
            cur = HandleToPtr(*reinterpret_cast<U32*>(cur + 0x28));
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        linked = false;
    }
    return linked;
}

// Effect instances are addressed through 32 MB handle blocks; is there a table entry that covers `p`?
bool HandleBlockAvailable(Addr p) {
    const U64 block = p & ~static_cast<U64>(0x1FFFFFF);
    for (Addr i = 0; i < 64; ++i) {
        const U64 base = ReadAt<U64>(Base() + kHandleTable + 8 * i);
        if (base == block || base == ~static_cast<U64>(0)) return true;
    }
    return false;
}

void ReleaseFx(OwnFx& fx, const char* why) {
    if (fx.actor == 0) return;
    const bool linked = FxStillListed(fx);
    __try {
        if (linked) reinterpret_cast<EffectRemoveFn>(Base() + kEffectRemoveFn)(fx.block);
        reinterpret_cast<EffectZeroFn>(Base() + kEffectZeroFn)(fx.block);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        fx.broken = true;
        why = "FAULT in the game's removal: this instance isn't used again";
    }
    ++g_fxEnded;
    if (g_fxLogs++ < 60)
        LogLine("motion mirror: the Limit's effects on our %s ended: %s%s; it had effects of its own in %u of its %u frames "
            "(%u made, %u ended)",
            ModelName(fx.actor), why, linked ? "" : " (it wasn't in the game's list: zeroed only)", fx.framesWithFx,
            fx.frames, g_fxMade, g_fxEnded);
    fx.actor = 0;
    fx.pax = 0;
}

// Picks (or builds) the effect block to pass to the game when a Limit plays on `actor`.
void* FxBlockFor(Addr actor, Addr pax, unsigned from) {
    void* const nothing = g_emptyFx;
    if (!FxCopyingEnabled() || pax == 0) return nothing;
    const U64 now = GetTickCount64();

    OwnFx* fx = nullptr;
    for (int i = 0; i < kFxPool; ++i) {
        if (g_fxPool[i].actor == actor) fx = &g_fxPool[i];
    }
    if (fx && fx->pax == pax && FxStillListed(*fx)) {
        fx->lastActive = now;
        fx->from = from;
        return fx->block;
    }
    if (fx) ReleaseFx(*fx, fx->pax != pax ? "it plays another Limit's file now" : "the game cleared its effect list");
    if (fx && fx->broken) fx = nullptr;
    if (!fx) {
        for (int i = 0; i < kFxPool; ++i) {
            if (g_fxPool[i].actor == 0 && !g_fxPool[i].broken) {
                fx = &g_fxPool[i];
                break;
            }
        }
    }
    if (!fx) {
        if (g_fxLogs++ < 60) LogLine("motion mirror: no free effect instance for the Limit on our %s", ModelName(actor));
        return nothing;
    }
    if (!HandleBlockAvailable(reinterpret_cast<Addr>(fx->block))) {
        if (g_fxLogs++ < 60)
            LogLine("motion mirror: the game's handle table is full: the Limit on our %s plays without its effects",
                ModelName(actor));
        return nothing;
    }
    __try {
        reinterpret_cast<EffectZeroFn>(Base() + kEffectZeroFn)(fx->block);
        reinterpret_cast<EffectFillFn>(Base() + kEffectFillFn)(fx->block, pax, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        fx->broken = true;
        LogLine("motion mirror: FAULT filling the Limit's effect instance for our %s: it plays without its effects",
            ModelName(actor));
        return nothing;
    }
    fx->actor = actor;
    fx->pax = pax;
    fx->from = from;
    fx->room = CurrentRoom();
    fx->lastActive = now;
    fx->frames = fx->framesWithFx = 0;
    ++g_fxMade;
    if (g_fxLogs++ < 60)
        LogLine("motion mirror: the Limit's effects on our %s: an instance of its own (PAX exe+0x%X, %u made)",
            ModelName(actor), ExeOffsetOf(pax), g_fxMade);
    return fx->block;
}

// Per-frame upkeep of our effect instances: retire the ones whose Limit is over or whose world changed.
void TendFxPool() {
    const U64 now = GetTickCount64();
    for (int i = 0; i < kFxPool; ++i) {
        OwnFx& fx = g_fxPool[i];
        if (fx.actor == 0) continue;
        if (!FxStillListed(fx)) {
            ReleaseFx(fx, "the game cleared its effect list");
            continue;
        }
        if (!ActorListed(fx.actor)) {
            ReleaseFx(fx, "the actor is gone");
            continue;
        }
        if (fx.room != CurrentRoom()) {
            ReleaseFx(fx, "another room");
            continue;
        }
        if (!LooksLikePax(fx.pax)) {
            ReleaseFx(fx, "the Limit's file is gone");
            continue;
        }
        ++fx.frames;
        if (fx.block[3] != 0) ++fx.framesWithFx;
        bool stillPlaying = false;
        for (int k = 0; k < kHeldCap; ++k) {
            const Held& h = g_held[k];
            if (h.actor == fx.actor && !h.isSpell && h.bank != 0 && h.room == CurrentRoom())
                stillPlaying = ReadPtrAt(fx.actor + kActorBank) == h.bank;
        }
        if (stillPlaying)
            fx.lastActive = now;
        else if (now - fx.lastActive > kFxIdleMs)
            ReleaseFx(fx, "the Limit is over");
    }
}

// Is `a` an actor that owns its own motion set and carries the object id `obj`?
bool IsCaptureSource(Addr a, U32 obj) {
    if (a == 0) return false;
    if (!ActorListed(a) || ObjectIdOf(a) != obj) return false;
    return ReadPtrAt(a + kOffActorMotionSetId + 0x10) == a;
}

// Finds the actor that plays the role of the capture's source in this game. `viaNet` reports that the world-sync
// number identified it.
Addr FindCaptureSource(const WireEvent& ev, unsigned from, bool& viaNet) {
    viaNet = false;
    __try {
        if (ev.srcNet != 0) {
            const Addr byNet = g_isHostRole ? HostWorldHostActor(ev.srcNet, ev.srcInst) : HostWorldBoundActor(ev.srcNet, ev.srcInst);
            if (IsCaptureSource(byNet, ev.srcObj)) {
                viaNet = true;
                return byNet;
            }
        }
        const Addr byRole = ActorForRole(ev.srcRole, ev.srcWhere, ev.srcObj, from);
        return IsCaptureSource(byRole, ev.srcObj) ? byRole : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        viaNet = false;
        return 0;
    }
}

bool CaptureAwaitsPairing(const WireEvent& ev, unsigned from) {
    if (ev.type != kEvCapture || ev.srcNet == 0 || ev.roomId != CurrentRoom()) return false;
    bool viaNet = false;
    return FindCaptureSource(ev, from, viaNet) == 0;
}

void BeginReplay(Addr target) {
    g_replayFocusActor = target;
    g_replayInProgress = true;
}

void EndReplay() {
    g_replayFocusActor = 0;
    g_replayInProgress = false;
}

// The game starts a motion from a file without testing the file or the clip (exe+0x3C63E0 -> 0x3A648A).
bool FileMotionLoaded(Addr bar, int motion) {
    bool loaded = false;
    __try {
        loaded = MotionClipLoaded(bar) &&
                 MotionClipLoaded(reinterpret_cast<Addr(__fastcall*)(Addr, int)>(Base() + ::kh2coop::offsets::kSetLookup)(bar, motion));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    static unsigned refused = 0;
    if (!loaded && (++refused <= 8 || refused % 100 == 0))
        LogLine("motion mirror: motion %d of the file at %p is left out: the file is not in memory or not laid out yet (%u so far)", motion,
            reinterpret_cast<void*>(bar), refused);
    return loaded;
}

// Runs the motion through the game's own routines with our send hooks suppressed.
bool InvokeGameMotion(const WireEvent& ev, Addr target, Addr bar, Addr source, void* fxBlock) {
    bool succeeded = true;
    BeginReplay(target);
    __try {
        if (bar) {
            g_origFileMotion(nullptr, EternalSessionBarFor(bar, target), fxBlock, target, ev.motionId, ev.blendTime,
                             nullptr);
        } else {
            // The same pre-check as the hooked address (this call goes to the original and skips the hook).
            if (CaptureActorLive(target, "replay target") && CaptureActorLive(source, "replay source"))
                g_origCapture(reinterpret_cast<Addr*>(source + kOffActorMotionSetId), target, ev.motionId, ev.blendTime);
            else
                succeeded = false;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        succeeded = false;
    }
    EndReplay();
    return succeeded;
}

void CastRemoteSpell(const WireEvent& ev, unsigned from) {
    const Addr copy = CopyForSpells(from);
    if (!copy) {
        LogSkip(ev, "no Sora copy in this room");
        return;
    }
    if (SlotOfSpell(static_cast<U32>(ev.motionId)) < 0) {
        TraceSpellSlotTable();
        LogSkip(ev, "that spell isn't loaded in our game");
        return;
    }
    bool noFault = true;
    Addr record = 0;
    BeginReplay(copy);
    g_castInProgress = true;
    __try {
        record = g_origCast(copy, static_cast<U32>(ev.motionId), ev.srcWhere ? 1 : 0);
        if (record) {
            *reinterpret_cast<Addr*>(copy + kActorCastRecord) = record;
            *reinterpret_cast<U32*>(copy + kActorFlagWord) |= 0x40000;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        noFault = false;
    }
    g_castInProgress = false;
    EndReplay();
    if (!noFault) {
        LogSkip(ev, "exception in the game's cast");
        return;
    }
    if (!record) {
        LogSkip(ev, "the game didn't start it");
        return;
    }
    g_castLedger.Put(copy, record, static_cast<U32>(ev.motionId), GetTickCount64(), CurrentRoom());
    ++g_cntSpellsCast;
    const int motionNow = ReadAt<I32>(copy + kActorMotionId);
    Hold(copy, 0, motionNow, true, from);
    if (g_cntPlayLogs++ < 40)
        LogLine("motion mirror: cast player %u's spell 0x%X on our copy of their Sora (exe+0x%llX)%s (motion now %d)",
            from + 1, static_cast<unsigned>(ev.motionId), static_cast<unsigned long long>(copy - Base()),
            ev.srcWhere ? " (in the air)" : "", motionNow);
}

void PlayEvent(const WireEvent& ev, unsigned from) {
    if (ev.roomId != CurrentRoom()) {
        LogSkip(ev, "another room");
        return;
    }
    // Behind our menu the world stands still and the copy with it: a Limit motion put on it there faults in the game's
    // call (exe+0x1A7B05). It is dropped; only a move its player is still in waits for the menu (WaitsBehindMenu).
    if (WorldBehindMenu()) {
        LogSkip(ev, "our menu is open (our world stands still)");
        return;
    }
    if (ev.type == kEvSpell) {
        CastRemoteSpell(ev, from);
        return;
    }
    const Addr target = ActorForRole(ev.dstRole, 0, ev.dstObj, from);
    if (!target) {
        if (ev.dstRole == kWhoCompanion && !IsCanonical(from)) {
            if (ev.type == kEvFile) ++g_cntLimSkip[static_cast<unsigned>(limit_stage0::SkipClass::NoActor)];
            if (g_partnerSkipLogs++ < 5)
                LogLine("motion mirror: player %u's Limit partner motion %d not played: %s", from + 1, ev.motionId,
                    g_isHostRole ? "none of our companions is lent to that player's Limit now"
                                 : "no companion of ours mirrors the host's for it");
            return;
        }
        const char* why = "no mirrored companion";
        if (ev.dstRole == kWhoSora)
            why = "no copy of their Sora with Sora's motions";
        else if (g_isHostRole)
            why = "none of our companions plays the friend's Limit partner now";
        LogSkip(ev, why);
        return;
    }

    Addr bar = 0, source = 0;
    bool viaNet = false;
    if (ev.type == kEvFile) {
        bar = Base() + ev.barOff;
        BarDigest dg{};
        const bool sameHere = BarEntryCount(bar) == ev.barEntries && DigestBar(bar, ev.barEntries, dg) &&
                              dg.names == ev.nameHash;
        // A bar is played from only when it came from the game's loaded-file chain or its motion objects are alive.
        // The probe runs before FxBlockFor / PaxInOurBar below, so no effect instance is filled from a stale image.
        Addr sameVptr = 0, deadBar = 0, deadVptr = 0;
        const Addr loaded = LoadedBarMatching(ev.barEntries, ev.nameHash);
        // The loaded-file chain is live by construction, so the probe runs only when it found nothing.
        const motion_life::Life sameLife =
            (sameHere && !loaded) ? ProbeBarLife(bar, ev.motionId, &sameVptr) : motion_life::Life::Unknown;
        if (loaded) {
            bar = loaded;
        } else if (motion_life::NeedScan(false, sameHere, sameLife)) {
            bar = LocateBar(ev.barEntries, ev.barHash, ev.nameHash, ev.barOff, ev.motionId, &deadBar, &deadVptr);
            if (!bar && deadBar == 0 && sameHere && sameLife == motion_life::Life::Dead) {
                deadBar = Base() + ev.barOff;
                deadVptr = sameVptr;
            }
        }
        if (!bar) {
            if (deadBar) {
                char text[200];
                std::snprintf(text, sizeof(text),
                              "only dead copies of the friend's Limit file (bar exe+0x%X, motion vtable %#llx, the loaded-file "
                              "list has the file: %s)",
                              ExeOffsetOf(deadBar), static_cast<unsigned long long>(deadVptr), loaded ? "yes" : "no");
                LogSkip(ev, text);
            } else {
                char why[260] = {};
                LimitPreloadNoteNoFile(why, static_cast<int>(sizeof(why)));
                char text[320];
                std::snprintf(text, sizeof(text), "no file with the same contents in our game%s", why);
                LogSkip(ev, text);
            }
            return;
        }
    } else {
        if (g_isHostRole && ev.dstRole == kWhoSora && ReadPtrAt(target + kActorScriptHook) != 0) {
            LogSkip(ev, "our game's script holds the copy (its grab runs here)");
            return;
        }
        source = FindCaptureSource(ev, from, viaNet);
        if (!source) {
            LogSkip(ev, "we don't have its source actor");
            return;
        }
        // A boss's move that every game plays itself (shared_move.cpp) moves our own Sora and our ally. The other player's
        // Sora is only a copy here: that move doesn't know it, so its poses still come from its owner.
        if (BossMoveShareOwnBrain(source) && ev.dstRole != kWhoSora) {
            ++g_cntSharedSkips;
            LogSkip(ev, "its source plays a shared move here");
            return;
        }
        if (BarEntryCount(ReadPtrAt(source + kOffActorMotionSetId)) != ev.barEntries) {
            LogSkip(ev, "our source actor's motion file differs");
            return;
        }
    }

    if (bar && !FileMotionLoaded(EternalSessionBarFor(bar, target), ev.motionId)) {
        LogSkip(ev, "its file has not finished loading here");
        return;
    }
    void* fxBlock = static_cast<void*>(g_emptyFx);
    if (bar) fxBlock = FxBlockFor(target, PaxInOurBar(ev.paxOff, ev.barOff, bar), from);
    if (!InvokeGameMotion(ev, target, bar, source, fxBlock)) {
        LogSkip(ev, "exception in the game's call");
        return;
    }
    const Addr bankNow = ReadPtrAt(target + kActorBank);
    if (ReadAt<I32>(target + kActorMotionId) != ev.motionId || bankNow == 0) {
        LogSkip(ev, "the game didn't take it");
        return;
    }
    ++g_cntPlayed;
    if (ev.type == kEvFile) ++g_cntLimPlayed;
    if (viaNet) ++g_cntPaired;
    Hold(target, bankNow, ev.motionId, false);
    if (g_cntPlayLogs++ < 40)
        LogLine("motion mirror: played player %u's %s motion %d (file exe+0x%X, ours exe+0x%X) on our %s%s%s%s", from + 1,
            ev.type == kEvFile ? "Limit" : "captured", ev.motionId, ev.barOff, bar ? ExeOffsetOf(bar) : ev.barOff,
            RoleText(ev.dstRole), source ? " from our " : "", source ? ModelName(source) : "",
            viaNet ? " (paired with the host's)" : "");
}

// ---- the cast-motion guard (rules: cast_motion_rules.hpp)
constexpr Addr kFnFindMotion = static_cast<Addr>(::kh2coop::offsets::kFindMotion), kFnClipOfSet = static_cast<Addr>(::kh2coop::offsets::kSetLookup), kFnReactionState = 0x3BA9A0, kCtrlOffset = 0x158;
constexpr U8 kSigFindMotion[8] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C};
constexpr U8 kSigClipOfSet[8] = {0x48, 0x83, 0xEC, 0x28, 0x44, 0x8B, 0xC2, 0xBA};
constexpr U8 kSigReactionState[8] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B};

// exe+0x40D7A0 is hooked by us (the set-lookup guard, puppet.cpp) and this check first runs at the first cast, long
// after that hook is on, so a plain compare would read our own jump and switch the guard off for the whole session.
// ExeCodeIs compares the game's saved original bytes instead. "on" and "off" are both logged, and "off" is counted.
bool CastGuardSigsOk() {
    static int ok = -1;
    if (ok < 0) {
        const bool find = ExeCodeIs(kFnFindMotion, kSigFindMotion, 8);
        const bool clip = ExeCodeIs(kFnClipOfSet, kSigClipOfSet, 8);
        const bool reaction = ExeCodeIs(kFnReactionState, kSigReactionState, 8);
        ok = find && clip && reaction ? 1 : 0;
        if (ok)
            LogLine("motion mirror: cast guard: on (the game's motion lookup bytes match this build; checked against the game's "
                    "original bytes, so our own hooks on them do not count)");
        else
            LogLine("motion mirror: cast guard: the game's motion lookup bytes do not match this build (exe+0x3C7C50 %s, exe+0x40D7A0 %s, "
                    "exe+0x3BA9A0 %s): the cast-motion guard is off", find ? "ok" : "DIFFERENT", clip ? "ok" : "DIFFERENT",
                    reaction ? "ok" : "DIFFERENT");
    }
    if (ok != 1) ++g_cntCastGuardOff;
    return ok == 1;
}

// Does the actor's motion controller hold a clip for `motion`? Asked the way exe+0x3C88C0 / 0x3C8CD0 ask: the mapped index of
// exe+0x3C7C50, then the weapon's set, then the body's set (exe+0x40D7A0); exe+0x3C7C50 hands the id back unchecked when a set
// is no motion set, so the clip lookup is the real test.
bool ActorHasMotionClip(Addr actor, int motion) {
    using FindFn = int(__fastcall*)(Addr, int);
    using ClipFn = Addr(__fastcall*)(Addr, int);
    // A held copy's sets are stale (its motion sets are dropped by the hold anyway): answer "available".
    if (FormSkinReadSkipped(actor, "the cast clip test", static_cast<std::uint32_t>(
            reinterpret_cast<Addr>(_ReturnAddress()) - Base())))
        return true;
    const Addr ctrl = actor + kCtrlOffset;
    const int idx = reinterpret_cast<FindFn>(Base() + kFnFindMotion)(ctrl, motion);
    if (idx < 0) return false;
    const Addr body = *reinterpret_cast<const Addr*>(ctrl);
    const Addr weapon = *reinterpret_cast<const Addr*>(ctrl + 8);
    const auto clipOf = reinterpret_cast<ClipFn>(Base() + kFnClipOfSet);
    return cast_motion::MotionAvailable(idx, weapon != 0 && clipOf(weapon, idx) != 0, body != 0 && clipOf(body, idx) != 0);
}

// Returns true when the cast must not run (the caller returns 0 instead of calling the game's cast).
bool CastMotionGuardRefuses(Addr actor, U32 spell, U8 air) {
    static int env = -2;
    if (env == -2) env = SettingInt("KH2COOP_CAST_MOTION_GUARD", -1);
    if (env == 0 || !actor || !CastGuardSigsOk()) return false;
    const bool own = actor == LocalSora();
    const bool debugOrigin = own && g_debugCastOrigin;
    int mode = cast_motion::EffectiveMode(env, debugOrigin);
    if (!own && mode > 1) mode = 1;  // copies' replayed casts: log only
    bool haveRecord = false;
    int chosen = -1;
    bool available = true;
    __try {
        Addr rec = 0;
        for (int i = 0; i < kSpellSlotCount && !rec; ++i) {
            const Addr r = SpellRecordOfSlot(i);
            if (r && *reinterpret_cast<const U16*>(r + 0x26) == spell) rec = r;
        }
        haveRecord = rec != 0;
        if (rec) {
            using ReactionFn = int(__fastcall*)(Addr);
            const bool reaction = reinterpret_cast<ReactionFn>(Base() + kFnReactionState)(actor) != 0;
            const cast_motion::SpellMotions m{*reinterpret_cast<const short*>(rec + 0x28), *reinterpret_cast<const short*>(rec + 0x2C),
                                              *reinterpret_cast<const short*>(rec + 0x30)};
            chosen = cast_motion::ChosenMotion(m, air != 0, reaction);
            available = chosen < 0 || ActorHasMotionClip(actor, chosen);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("motion mirror: cast guard: exception while checking spell 0x%X: letting the game cast", spell);
        return false;
    }
    const cast_motion::Verdict verdict = cast_motion::Decide(haveRecord, chosen, available);
    const cast_motion::Action action = cast_motion::ActionFor(verdict, mode);
    if (action == cast_motion::Action::Pass) return false;
    const bool refuse = action == cast_motion::Action::Refuse;
    U32& counter = verdict == cast_motion::Verdict::NoRecord ? g_cntCastGuardNoRecord
                   : refuse                                  ? g_cntCastGuardRefused
                                                             : g_cntCastGuardWould;
    if (counter++ < 10) {
        if (verdict == cast_motion::Verdict::NoRecord)
            LogLine("motion mirror: cast guard: spell 0x%X is in none of our spell slots (the game would read a null record): %s%s",
                spell, refuse ? "cast refused" : "would refuse (log only)", debugOrigin ? " [debug cast]" : "");
        else
            LogLine("motion mirror: cast guard: %s spell 0x%X (air %u) asks for motion %d, which the body %.32s (form %d) lacks: %s "
                "(a cast like that leaves the player with no clip)%s",
                own ? "our" : "a copy's", spell, static_cast<unsigned>(air), chosen, ModelName(actor), ProxyDriveForm(),
                refuse ? "cast refused" : "would refuse (log only)", debugOrigin ? " [debug cast]" : "");
    }
    if (refuse && debugOrigin) g_debugCastRefused = true;
    return refuse;
}

void RunDebugCast() {
    const int slot = g_debugSlot;
    g_debugSlot = -1;
    TraceSpellSlotTable();
    __try {
        const Addr sora = LocalSora();
        const Addr rec = SpellRecordOfSlot(slot);
        const U32 spell = rec ? *reinterpret_cast<U16*>(rec + 0x26) : 0;
        LogLine("motion mirror: debug cast: our Sora casts slot %d (spell 0x%X)", slot, spell);
        if (sora && spell) {
            // The cast function writes the record (+0xDA0) and the cast bit (+0x124 & 0x40000) even when the guard refuses the
            // spell inside it: put both back so a refused cast leaves no half-started state behind.
            const Addr oldRecord = *reinterpret_cast<const Addr*>(sora + 0xDA0);
            const U32 oldFlags = *reinterpret_cast<const U32*>(sora + 0x124);
            g_debugCastOrigin = true;
            g_debugCastRefused = false;
            __try {
                reinterpret_cast<CastSpellFn>(Base() + kCastSpellFn)(sora, spell);
            } __finally {
                g_debugCastOrigin = false;
            }
            if (g_debugCastRefused) {
                *reinterpret_cast<Addr*>(sora + 0xDA0) = oldRecord;
                *reinterpret_cast<U32*>(sora + 0x124) = (*reinterpret_cast<const U32*>(sora + 0x124) & ~0x40000u) | (oldFlags & 0x40000u);
                g_debugCastRefused = false;
                LogLine("motion mirror: debug cast: refused (spell 0x%X): our body lacks the cast motion, no cast started", spell);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("motion mirror: debug cast: exception");
    }
}

// ------------------------------------------------------------------ destroyed motion objects

// A destroyed C++ object has its vtable slot pointing at _purecall (possibly via a jump thunk).
bool PointsAtPurecall(U64 fn) {
    if (g_purecallAddr == 0 || fn == 0) return false;
    if (fn == g_purecallAddr) return true;
    U64 code = 0;
    if (!ReadQword(static_cast<Addr>(fn), code)) return false;
    if ((code & 0xFFFF) != 0x25FF) return false;  // FF 25 = jmp qword ptr [rip+disp32]
    const I32 disp = static_cast<I32>(code >> 16);
    U64 dest = 0;
    if (!ReadQword(static_cast<Addr>(fn) + 6 + disp, dest)) return false;
    return dest == g_purecallAddr;
}

// Does the vtable's per-frame entry (+0x28) lead to real code? Good vtables are cached.
bool VtableStepIsLive(U64 vtable) {
    for (int i = 0; i < g_liveVtableCount; ++i) {
        if (g_liveVtables[i] == vtable) return true;
    }
    U64 stepFn = 0;
    if (!ReadQword(static_cast<Addr>(vtable) + 0x28, stepFn)) return false;
    if (PointsAtPurecall(stepFn)) return false;
    if (g_liveVtableCount < kGoodVtableCap) g_liveVtables[g_liveVtableCount++] = vtable;
    return true;
}

void CutLooseDeadMotion(Addr controller, const char* where) {
    U64 motionObj = 0;
    if (!controller || !ReadQword(controller + 0x18, motionObj) || motionObj == 0) return;
    const Addr exe = Base();
    U64 vtable = 0;
    const bool vtableRead = ReadQword(static_cast<Addr>(motionObj), vtable);
    const bool letGo = !vtableRead || vtable < exe || vtable >= exe + kImageBytes;
    if (!letGo && VtableStepIsLive(vtable)) return;

    const bool report = letGo ? (g_cntStepDropped++ < 5) : (g_cntDeadMotions++ < 10);
    if (report) {
        const char* owner = "another actor's or a weapon's";
        const Addr sora = LocalSora();
        const Addr copy = ProxyCloneActor();
        if (sora && controller == sora + kOffActorMotionSetId)
            owner = "our Sora's";
        else if (copy && controller == copy + kOffActorMotionSetId)
            owner = "the copy's";
        LogLine("%s: controller %#llx (%s) pointed at a %s motion object %#llx (vtable %#llx): dropped it%s", where,
            static_cast<unsigned long long>(controller), owner, letGo ? "let-go" : "destroyed",
            static_cast<unsigned long long>(motionObj), static_cast<unsigned long long>(vtable),
            letGo ? "" : " instead of the game's abort");
    }
    *reinterpret_cast<U64*>(controller + 0x18) = 0;
}

// ------------------------------------------------------------------ capture guard

U32 g_cntCaptureRefused = 0;
U32 g_cntCaptureFaults = 0;

void CaptureRefused(const char* role, Addr actor, U32 selfHandle, U64 detail, int verdict) {
    ++g_cntCaptureRefused;
    if (!capture_guard::ShouldLogRefusal(g_cntCaptureRefused)) return;
    LogLine("capture: the capture's %s %p (exe+0x%llX) is not a live actor (verdict %d: +4 = %08X, +0x230/owner = %016llX): "
            "the call is left out, %u so far",
            role, reinterpret_cast<void*>(actor), static_cast<unsigned long long>(actor - Base()), verdict, selfHandle,
            static_cast<unsigned long long>(detail), g_cntCaptureRefused);
}
}  // namespace

bool MotionClipLoaded(std::uintptr_t clip) {
    return held_reader::IsLoadedBar(clip, prize_guard::Readable, [](std::uint64_t at) { return ReadAt<U32>(at); });
}

bool CaptureActorLive(std::uintptr_t actor, const char* role) {
    static const bool guardOn = SettingInt("KH2COOP_CAPTURE_GUARD", 1) != 0;
    if (!guardOn) return true;
    const U32 selfHandle = actor >= 0x10000 ? ReadAt<U32>(actor + 4) : 0;
    const Addr resolved = HandleToPtr(selfHandle);
    const U64 childHead = actor >= 0x10000 ? ReadAt<U64>(actor + 0x230) : 0;
    const capture_guard::Verdict v = capture_guard::ActorVerdict(actor, selfHandle, resolved, childHead);
    if (v == capture_guard::Verdict::Live) return true;
    CaptureRefused(role, actor, selfHandle, childHead, static_cast<int>(v));
    return false;
}

namespace {

// ------------------------------------------------------------------ detours

// The motion's file or clip is not in memory. With an empty file the game takes its own way for a body without a clip
// (exe+0x3C665F): the old motion comes off and a new motion number comes back. Only a running motion ever says "ended", and a
// Limit's script waits for that or for another number: without the mark here it would wait for ever.
int StartWithoutClip(void* owner, void* paxSlot, Addr target, int motion, float blend, int* users) {
    alignas(16) static const U8 emptyBar[0x10] = {'B', 'A', 'R', 1};
    __try {
        const int number = g_origFileMotion(owner, reinterpret_cast<Addr>(emptyBar), paxSlot, target, motion, blend, users);
        *reinterpret_cast<U32*>(target + kActorMotionState) |= 2;
        return number;
    } __except (EXCEPTION_EXECUTE_HANDLER) {  // KH2COOP_SET_LOOKUP_GUARD=0: the game reads the clip it did not find
        return 0;                             // no motion has this number: a wait for it is over at once
    }
}

int __fastcall DetourFileMotion(void* owner, Addr bar, void* paxSlot, Addr target, int motion, float blend,
                                int* users) {
    const Addr file = EternalSessionBarFor(bar, target);
    if (!FileMotionLoaded(file, motion)) return StartWithoutClip(owner, paxSlot, target, motion, blend, users);
    const int number = g_origFileMotion(owner, file, paxSlot, target, motion, blend, users);
    if (!g_mirrorEnabled || g_replayInProgress || g_outputSilenced) return number;
    __try {
        ReportFileMotion(bar, paxSlot, target, motion, blend);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return number;
}

int __fastcall DetourCapture(Addr* motionSet, Addr target, int motion, float blend) {
    if (reinterpret_cast<Addr>(motionSet) < 0x10000 || target == 0) return -1;
    // The game's routine stores into the victim (+0x1A8) and walks its child list (+0x230) before it checks anything; a
    // script-held handle of a freed actor (handles have no generation) faults there on the 0xEFACCAFE fill.
    if (!CaptureActorLive(target, "target")) return -1;
    {
        U64 owner = 0;
        if (ReadQword(reinterpret_cast<Addr>(motionSet), owner) && capture_guard::MotionSetFilled(owner)) {
            CaptureRefused("motion set owner", reinterpret_cast<Addr>(motionSet), 0, owner, 0);
            return -1;
        }
    }
    int result = -1;
    __try {
        result = g_origCapture(motionSet, target, motion, blend);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        // Counted and logged (never silent); the race with the main thread freeing the actor is the only way here.
        if (++g_cntCaptureFaults <= 8 || g_cntCaptureFaults % 100 == 0)
            LogLine("capture: the game's routine faulted on target %p (motion %d): swallowed, %u so far",
                    reinterpret_cast<void*>(target), motion, g_cntCaptureFaults);
        return -1;
    }
    if (g_mirrorEnabled && !g_replayInProgress && (!g_outputSilenced || g_captureToPeers)) {
        __try {
            ReportCapture(motionSet, target, motion, blend);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    return result;
}

// Single hook on the game's attack-filing routine; it also refuses owners that no longer exist.
void __fastcall DetourMotionAttack(U32* set, int a, int b, Addr c, int d) {
    U64 ownerHandle = 0;
    if (!set || !ReadQword(reinterpret_cast<Addr>(set), ownerHandle) ||
        GameHandleToPtr(static_cast<U32>(ownerHandle)) == 0) {
        if (g_cntFileAttackSkipped++ < 5)
            LogLine("motion mirror: an attack was filed on an owner that is gone: skipped");
        return;
    }
    const Addr owner = g_mirrorEnabled ? HandleToPtr(*set) : 0;
    if (owner && (owner == g_replayFocusActor || IsHeldMotionActive(owner))) {
        if (g_cntAttacksDropped++ < 10)
            LogLine("motion mirror: no attack for our %s's sent motion (the sender's game makes it)", ModelName(owner));
        return;
    }
    g_origMotionAttack(set, a, b, c, d);
}

Addr __fastcall DetourCast(Addr actor, U32 spell, U8 air) {
    if (CastMotionGuardRefuses(actor, spell, air)) return 0;
    const Addr record = g_origCast(actor, spell, air);
    if (ReflectProbeOn() && record && actor == LocalSora() && g_probeLines < kProbeLineCap) {
        g_probeCastMs = GetTickCount64();
        g_probeSpell = spell & 0xFFFF;
        ++g_probeLines;
        LogLine("reflect probe: our Sora casts spell 0x%X (air %u, motion %d)", g_probeSpell, static_cast<unsigned>(air),
            *reinterpret_cast<const volatile I32*>(actor + 0x180));
    }
    if (!g_mirrorEnabled || g_replayInProgress || g_outputSilenced || !record) return record;
    __try {
        ReportCast(actor, spell, air);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return record;
}

Addr __fastcall DetourAttackNew(Addr self, Addr owner, Addr a3, U32 a4, U32 a5, I32 a6, U32 a7) {
    const Addr callSite = reinterpret_cast<Addr>(_ReturnAddress());
    const Addr made = g_origAttackNew(self, owner, a3, a4, a5, a6, a7);
    const long long sinceCast = ProbeSinceCast();
    if (sinceCast >= 0 && owner && owner == LocalSora()) {
        ++g_probeLines;
        __try {
            const Addr data = self ? *reinterpret_cast<const volatile Addr*>(self + 0x30) : 0;
            LogLine("reflect probe: +%lld ms after spell 0x%X: our Sora made attack %p (data %p, data+0x12 %02X, call "
                "exe+0x%llX, a4 %X a5 %X a6 %d a7 %X)", sinceCast, g_probeSpell, reinterpret_cast<void*>(self),
                reinterpret_cast<void*>(data), data > 0x10000 ? *reinterpret_cast<const volatile U8*>(data + 0x12) : 0,
                static_cast<unsigned long long>(callSite - Base()), a4, a5, a6, a7);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    if (!g_mirrorEnabled) return made;
    for (int i = 0; i < kQuietRing; ++i) {
        if (g_quietRing[i] == self) g_quietRing[i] = 0;
        if (g_strikeRing[i] == self) g_strikeRing[i] = 0;
    }
    if (!self) return made;
    const land_rules::CopyAttack kind = land_rules::JudgeCopyAttack(CopyScriptRunning(), callSite == Base() + kScriptAttackRet,
        owner && IsRemoteCopy(owner), NetLinkIsHost(), TeamOfRunningScript());
    if (kind == land_rules::CopyAttack::Quiet) {
        g_quietRing[g_quietCursor] = self;
        g_quietCursor = (g_quietCursor + 1) % kQuietRing;
        ++g_cntQuietMade;
    } else if (kind == land_rules::CopyAttack::HostStrike) {
        g_strikeRing[g_strikeCursor] = self;
        g_strikeCursor = (g_strikeCursor + 1) % kQuietRing;
    }
    return made;
}

// A Limit attack (flag 2 in its data) whose owner handle is empty or dead has no Limit behind it in this game.
bool OrphanLimitAttack(Addr attack) {
    __try {
        const Addr data = *reinterpret_cast<Addr*>(attack + 0x30);
        if (data < 0x10000) return false;
        if ((*reinterpret_cast<U8*>(data + 0x12) & 2) == 0) return false;
        const U32 ownerHandle = *reinterpret_cast<U32*>(attack + 0x28);
        return ownerHandle == 0 || GameHandleToPtr(ownerHandle) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

U64 __fastcall CanHitBody(Addr attack, Addr actor);

U64 __fastcall DetourCanHit(Addr attack, Addr actor) {
    const U64 answer = CanHitBody(attack, actor);
    const long long sinceCast = ProbeSinceCast();
    if (sinceCast >= 0 && actor && actor == LocalSora() && attack) {
        ++g_probeLines;
        __try {
            const U32 ownerHandle = *reinterpret_cast<const volatile U32*>(attack + 0xC);
            const Addr owner = ownerHandle ? GameHandleToPtr(ownerHandle) : 0;
            LogLine("reflect probe: +%lld ms after spell 0x%X: %s's attack %p tested on our Sora: %s", sinceCast,
                g_probeSpell, owner ? ModelName(owner) : "?", reinterpret_cast<void*>(attack),
                answer ? "can hit" : "can't hit");
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    return answer;
}

U64 __fastcall CanHitBody(Addr attack, Addr actor) {
    // A script strikes whom it remembered without asking whether that one is still there (F_TR150, the MCP's charge plate,
    // strikes its carrier when it is hit). In the game alone the one never outlives the other; the game's own test reads
    // the victim's hit list at once.
    if (!attack || !actor) {
        if (g_cntNobodyToHit++ < 10) LogLine("motion mirror: a strike without %s: no hit", attack ? "its victim" : "an attack");
        return 0;
    }
    // A friend's Limit hit made to land (hit_land.cpp) skips the step that needs the Limit: without this the enemies took a
    // friend's Limit without a flinch.
    if (attack && OrphanLimitAttack(attack) && !HitLandMakes(attack)) {
        if (g_cntNoLimitHits++ < 10)
            LogLine("motion mirror: a Limit attack with no Limit running in this game would hit %s: no hit",
                ModelName(actor));
        return 0;
    }
    if (g_mirrorEnabled && attack) {
        for (int i = 0; i < kQuietRing; ++i) {
            if (g_quietRing[i] != attack) continue;
            if (g_origCanHit(attack, actor) && g_cntQuietHits++ < 10)
                LogLine("motion mirror: the copy's spell attack would hit %s: no hit (the caster's game deals it)",
                    ModelName(actor));
            return 0;
        }
        // The command's own user would never be hit by it: nor may the players and allies who stand around here.
        if (MoveEchoHostStrike(attack) && !HostWorldRuns(actor)) return 0;
    }
    return g_origCanHit(attack, actor);
}

void __fastcall DetourEffectFlag(Addr effect) {
    if (effect >= 0x10000 && effect < 0x800000000000ull) {
        g_origEffectFlag(effect);
        return;
    }
    if (g_cntFlagSkipped++ < 5)
        LogLine("motion mirror: a spell script flagged a missing effect (%#llx): skipped",
            static_cast<unsigned long long>(effect));
}

void __fastcall DetourMotionStep(Addr controller, float dt) {
    CutLooseDeadMotion(controller, "motion step");
    g_origMotionStep(controller, dt);
}

// The controller's frame (exe+0x3C6740) checks its motion in progress (+0x18) once, on entry, and after each step
// (exe+0x3C8520, above) reads it again with no check (exe+0x3C689E, 0x3C68B8, 0x3C68E0). If the step's guard clears a
// dead motion there, the rest of the frame calls through null (exe+0x3C68A7). A motion that is dead when the frame
// starts is cleared here, before that check, so the frame returns at it; its event table (+0x20, in the same file) and
// blend (+0x48) go too. The step's guard stays for a motion that dies during the frame.
void __fastcall DetourMotionFrame(Addr controller, float dt) {
    U64 before = 0, after = 0;
    if (ReadQword(controller + 0x18, before) && before) {
        CutLooseDeadMotion(controller, "motion frame");
        if (ReadQword(controller + 0x18, after) && after == 0) {
            *reinterpret_cast<U64*>(controller + 0x20) = 0;
            *reinterpret_cast<float*>(controller + 0x48) = 0.0f;
        }
    }
    g_origMotionFrame(controller, dt);
}

Addr __fastcall DetourMotionPose(Addr controller, Addr out, float time) {
    CutLooseDeadMotion(controller, "motion pose");
    return g_origMotionPose(controller, out, time);
}

// Reads the attack record, its owner handle and the hit actor's handle; true when both owners still exist.
bool HitEffectIsValid(Addr p1, Addr p3, U64& record, U64& attackerHandle) {
    U64 hitHandle = 0;
    return p1 != 0 && p3 != 0 && ReadQword(p1, record) && record != 0 &&
           ReadQword(static_cast<Addr>(record) + 0x28, attackerHandle) && ReadQword(p3 + 0x20, hitHandle) &&
           GameHandleToPtr(static_cast<U32>(attackerHandle)) != 0 && GameHandleToPtr(static_cast<U32>(hitHandle)) != 0;
}

void __fastcall DetourHitEffect(Addr p1, Addr p2, Addr p3, Addr p4, U64 p5) {
    U64 record = 0, attackerHandle = 0;
    if (HitEffectIsValid(p1, p3, record, attackerHandle)) {
        g_origHitEffect(p1, p2, p3, p4, p5);
        return;
    }
    if (g_cntHitFxSkipped++ < 5)
        LogLine("motion mirror: a hit effect whose attacker is gone: skipped and that attack ended (attack %#llx, "
            "owner handle %#llx)",
            static_cast<unsigned long long>(record), static_cast<unsigned long long>(attackerHandle));
    if (record == 0) return;
    // End the attack by setting bit 0x40 of its flag word, when that word is writable memory.
    const Addr flagWord = static_cast<Addr>(record) + 8;
    MEMORY_BASIC_INFORMATION info{};
    const bool queried = VirtualQuery(reinterpret_cast<LPCVOID>(flagWord), &info, sizeof(info)) == sizeof(info);
    const DWORD writable = PAGE_READWRITE | PAGE_EXECUTE_READWRITE | PAGE_WRITECOPY;
    if (queried && info.State == MEM_COMMIT && (info.Protect & writable) && !(info.Protect & PAGE_GUARD))
        *reinterpret_cast<volatile U32*>(flagWord) |= 0x40;
}

}  // namespace

// ------------------------------------------------------------------ public interface

void MoveEchoSetRole(bool host) {
    if (!g_mirrorEnabled) return;
    // Return all per-session state to its initial values.
    std::memset(g_out, 0, sizeof(g_out));
    g_outHead = 0;
    g_nextSeq = 1;
    std::memset(g_loose, 0, sizeof(g_loose));
    std::memset(g_newestSeq, 0, sizeof(g_newestSeq));
    g_partnerSkipLogs = 0;
    std::memset(g_inbound, 0, sizeof(g_inbound));
    g_inboundCount = 0;
    std::memset(g_held, 0, sizeof(g_held));
    g_replayInProgress = false;
    g_outputSilenced = false;
    g_captureToPeers = false;
    g_replayFocusActor = 0;
    g_castLedger.Clear();
    g_finishedCast = FinishedCast{};
    g_afterHold.Clear();
    g_castInProgress = false;
    std::memset(g_quietRing, 0, sizeof(g_quietRing));
    g_quietCursor = 0;
    std::memset(g_strikeRing, 0, sizeof(g_strikeRing));
    g_strikeCursor = 0;
    g_debugSlot = -1;
    g_debugCastOrigin = false;
    g_debugCastRefused = false;
    g_isHostRole = host;
}

void MoveEchoInit(bool host) {
    if (SettingInt("KH2COOP_MIRROR_MOTIONS", 1) != 1) {
        LogLine("motion mirror: off (MIRROR_MOTIONS=0): the other player's copy stands idle during Limits and reaction "
            "commands");
        return;
    }
    // Expected opening bytes of each function we detour.
    static const U8 bytesFileMotion[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48,
                                         0x89, 0x74, 0x24, 0x18, 0x48, 0x89, 0x7C, 0x24, 0x20, 0x41, 0x56,
                                         0x48, 0x83, 0xEC, 0x30, 0x33, 0xDB, 0x49, 0x8B, 0xF9};
    static const U8 bytesCapture[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10, 0x48,
                                      0x89, 0x74, 0x24, 0x18, 0x48, 0x89, 0x7C, 0x24, 0x20, 0x41, 0x56,
                                      0x48, 0x83, 0xEC, 0x40, 0x33, 0xED, 0x0F, 0x29, 0x74, 0x24};
    static const U8 bytesMotionAttack[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x18,
                                           0x48, 0x89, 0x74, 0x24, 0x20, 0x89, 0x54, 0x24, 0x10, 0x57};
    static const U8 bytesCast[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18, 0x56, 0x57};
    static const U8 bytesAttackNew[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C,
                                        0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57};
    static const U8 bytesCanHit[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xFA};
    static const U8 bytesEffectFlag[] = {0xC6, 0x81, 0x91, 0x00, 0x00, 0x00, 0x01, 0xC3};
    static const U8 bytesMotionStep[] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x08, 0x48,
                                         0x89, 0x78, 0x10, 0x55, 0x48, 0x8D, 0x68, 0xA1};
    static const U8 bytesMotionPose[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74,
                                         0x24, 0x10, 0x57, 0x48, 0x81, 0xEC, 0x80, 0x00};
    static const U8 bytesHitEffect[] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x08, 0x48,
                                        0x89, 0x70, 0x10, 0x48, 0x89, 0x78, 0x18};

    const bool hookedFile = InstallHook(0x3C63E0, bytesFileMotion, sizeof(bytesFileMotion),
                                         reinterpret_cast<void*>(&DetourFileMotion),
                                         reinterpret_cast<void**>(&g_origFileMotion), "Limit motion");
    const bool hookedCapture = InstallHook(0x3C6CC0, bytesCapture, sizeof(bytesCapture),
                                            reinterpret_cast<void*>(&DetourCapture),
                                            reinterpret_cast<void**>(&g_origCapture), "motion capture");
    const bool hookedAttack = InstallHook(0x3D25D0, bytesMotionAttack, sizeof(bytesMotionAttack),
                                           reinterpret_cast<void*>(&DetourMotionAttack),
                                           reinterpret_cast<void**>(&g_origMotionAttack), "motion attack");
    const bool hookedCast = InstallHook(0x3C5170, bytesCast, sizeof(bytesCast), reinterpret_cast<void*>(&DetourCast),
                                         reinterpret_cast<void**>(&g_origCast), "spell cast");
    const bool hookedAttackNew = InstallHook(0x3CF830, bytesAttackNew, sizeof(bytesAttackNew),
                                              reinterpret_cast<void*>(&DetourAttackNew),
                                              reinterpret_cast<void**>(&g_origAttackNew),
                                              "attack made (the copy's spells')");
    const bool hookedCanHit = InstallHook(0x3D2060, bytesCanHit, sizeof(bytesCanHit),
                                           reinterpret_cast<void*>(&DetourCanHit),
                                           reinterpret_cast<void**>(&g_origCanHit),
                                           "attack can hit (not the copy's spells')");
    InstallHook(0x2C2830, bytesEffectFlag, sizeof(bytesEffectFlag), reinterpret_cast<void*>(&DetourEffectFlag),
                 reinterpret_cast<void**>(&g_origEffectFlag), "effect flag (null guard)");

    if (HMODULE crt = GetModuleHandleW(L"VCRUNTIME140.dll"))
        g_purecallAddr = reinterpret_cast<Addr>(GetProcAddress(crt, "_purecall"));

    static const U8 bytesMotionFrame[] = {0x40, 0x57, 0x48, 0x83, 0xEC, 0x60, 0x48, 0x83, 0x79, 0x18, 0x00};
    InstallHook(0x3C6740, bytesMotionFrame, sizeof(bytesMotionFrame), reinterpret_cast<void*>(&DetourMotionFrame),
                 reinterpret_cast<void**>(&g_origMotionFrame), "motion frame (dead motion cleared before its check)");
    InstallHook(0x3C8520, bytesMotionStep, sizeof(bytesMotionStep), reinterpret_cast<void*>(&DetourMotionStep),
                 reinterpret_cast<void**>(&g_origMotionStep), "weapon motion step (let-go motion guard)");
    InstallHook(0x3C7B20, bytesMotionPose, sizeof(bytesMotionPose), reinterpret_cast<void*>(&DetourMotionPose),
                 reinterpret_cast<void**>(&g_origMotionPose), "motion pose (let-go motion guard)");
    if (g_purecallAddr == 0)
        LogLine("motion mirror: VCRUNTIME140's _purecall not found: the destroyed-motion check is off");
    InstallHook(0x3D1B40, bytesHitEffect, sizeof(bytesHitEffect), reinterpret_cast<void*>(&DetourHitEffect),
                 reinterpret_cast<void**>(&g_origHitEffect), "hit effect (gone-attacker guard)");

    g_mirrorEnabled = hookedFile && hookedCapture && hookedAttack && hookedCast && hookedAttackNew && hookedCanHit;
    LogLine("motion mirror: %s", g_mirrorEnabled ? "on: Limit and reaction-command motions and spells show on the other player's copy"
                                  : "OFF: a hook failed");
    MoveEchoSetRole(host);
}

// The party link says player `id`'s game restarted: its event numbers start again, and what it had queued here belongs to
// the game that is gone.
void MoveEchoOnPeerRestart(unsigned id) {
    if (id >= kPartyPlayerCount) return;
    peer_restart::PeerRestarted(g_newestSeq[id]);
    g_inboundCount = peer_restart::DropQueuedFrom(g_inbound, g_inboundCount, id);
}

void MoveEchoOnPacket(const char* buf, int n) {
    if (!g_mirrorEnabled) return;
    if (n < static_cast<int>(sizeof(WireHead))) return;
    WireHead head;
    std::memcpy(&head, buf, sizeof(head));
    if (head.rev != kProtocolRev || head.build != NetLinkBuild()) return;
    if (n != static_cast<int>(sizeof(WireHead) + head.count * sizeof(WireEvent))) return;

    // Each player's events are replayed on that player's own copy. The "you" role (our Riku inside their Eternal
    // Session) is only accepted from the Sora player whose Session it is.
    const unsigned from = NetLinkReceivePlayerId();
    if (from >= kPartyPlayerCount) return;
    U32& newest = g_newestSeq[from];

    for (int i = 0; i < head.count; ++i) {
        WireEvent ev;
        std::memcpy(&ev, buf + sizeof(WireHead) + i * sizeof(WireEvent), sizeof(ev));
        if (ev.dstRole == kWhoYou && !IsCanonical(from) && !EternalSessionFollows(from)) continue;
        // Repeat: already seen (every event goes out up to three times). A number far below the newest one: the sender
        // restarted (the party link also tells us: MoveEchoOnPeerRestart). Full: the queue has no room; the NEW event is
        // turned away (the waiting ones may include a Limit start about to play) and its repeat can still enter.
        const peer_restart::SeqVerdict verdict = peer_restart::JudgeSeq(newest, ev.seq, g_inboundCount == kInboundCap);
        if (verdict == peer_restart::SeqVerdict::Repeat) continue;
        if (verdict == peer_restart::SeqVerdict::Full) {
            LogSkip(ev, "too many waiting");
            continue;
        }
        if (ev.type == kEvFile) ++g_cntLimRecv;
        g_inbound[g_inboundCount++] = Inbound{ev, GetTickCount64(), from};
    }
}

bool WaitsBehindMenu(const Inbound& item) {
    PeerPose owner{};
    if (item.ev.type == kEvSpell || item.ev.dstRole != kWhoSora || !NetLinkPlayerNow(item.from, owner)) return false;
    return limit_stage0::WaitsForOurWorld(WorldBehindMenu(), item.ev.roomId == CurrentRoom(), item.ev.motionId, owner.otherBank,
                                          static_cast<int>(owner.motion));
}

void MoveEchoFrame() {
    if (!g_mirrorEnabled) return;
    if (g_debugSlot >= 0) RunDebugCast();
    ReleaseLooseCaptures();
    FlushOutgoing();
    TendFxPool();

    const U64 now = GetTickCount64();
    int remaining = 0;
    const int queuedNow = g_inboundCount;
    for (int i = 0; i < queuedNow; ++i) {
        Inbound item = g_inbound[i];
        // Compare against the sender's clock as their pose is being played here.
        const U32 clock = IsCanonical(item.from) ? NetLinkPlaybackSenderMs() : NetLinkPlaybackSenderMsOf(item.from);
        const bool overdue = now - item.arrivedAt > kLateAfterMs;
        bool ready = clock == 0 || static_cast<I32>(clock - item.ev.stampMs) >= 0 || overdue;
        if (ready && !overdue && CaptureAwaitsPairing(item.ev, item.from)) {
            ++g_cntPairWaits;
            ready = false;
        }
        if (ready && WaitsBehindMenu(item)) ready = false;
        if (ready) {
            PlayEvent(item.ev, item.from);
        } else {
            if (!item.waited && item.ev.type == kEvFile) {
                item.waited = true;
                ++g_cntLimWaited;
            }
            g_inbound[remaining++] = item;
        }
    }
    g_inboundCount = remaining;

    if (now - g_statsAt < kStatsPeriodMs) return;
    g_statsAt = now;
    if (g_cntLimRecv != g_cntLimLastRecv) {
        g_cntLimLastRecv = g_cntLimRecv;
        using limit_stage0::SkipClass;
        LogLine("motion mirror: friend Limit events received %u, played %u, waited for the sender's clock %u, not played: "
            "no file %u, no actor/companion %u, menu open %u, other room %u, queue full %u, other %u; file scans %u (after a "
            "miss %u), %llu ms total, worst %llu ms",
            g_cntLimRecv, g_cntLimPlayed, g_cntLimWaited, g_cntLimSkip[static_cast<unsigned>(SkipClass::NoFile)],
            g_cntLimSkip[static_cast<unsigned>(SkipClass::NoActor)], g_cntLimSkip[static_cast<unsigned>(SkipClass::Menu)],
            g_cntLimSkip[static_cast<unsigned>(SkipClass::Room)], g_cntLimSkip[static_cast<unsigned>(SkipClass::TooMany)],
            g_cntLimSkip[static_cast<unsigned>(SkipClass::Other)], g_cntBarScans, g_cntBarRescans,
            static_cast<unsigned long long>(g_barScanMsTotal), static_cast<unsigned long long>(g_barScanMsMax));
    }
    static U32 lastSpellHoldTotal = 0;
    U32 spellReleases = 0;
    for (U32 n : g_cntSpellReleased) spellReleases += n;
    if (spellReleases != lastSpellHoldTotal) {
        lastSpellHoldTotal = spellReleases;
        using spell_hold::Verdict;
        LogLine("spell hold stats: holds %u, released %u (clip reached the sender's frame %u, cap after the sender's change %u, "
            "room %u, bank %u, max age %u), released while the copy's clip was still before the sender's last-seen frame %u, "
            "unreadable copies %u, of the clip-reached releases by a wrap %u / by the tolerance %u",
            g_cntSpellHolds, spellReleases, g_cntSpellReleased[static_cast<unsigned>(Verdict::ReleaseClipDone)],
            g_cntSpellReleased[static_cast<unsigned>(Verdict::ReleaseCap)],
            g_cntSpellReleased[static_cast<unsigned>(Verdict::ReleaseRoom)],
            g_cntSpellReleased[static_cast<unsigned>(Verdict::ReleaseBank)],
            g_cntSpellReleased[static_cast<unsigned>(Verdict::ReleaseMaxAge)], g_cntSpellEarly, g_cntSpellFaults,
            g_cntSpellDoneByWrap, g_cntSpellDoneByTolerance);
    }
    {
        // The cast guard's own counters; "off" counts casts the guard let through unchecked.
        static U32 lastGuardTotal = 0;
        const U32 guardTotal = g_cntCastGuardRefused + g_cntCastGuardWould + g_cntCastGuardNoRecord + g_cntCastGuardOff;
        if (guardTotal != lastGuardTotal) {
            lastGuardTotal = guardTotal;
            LogLine("cast guard stats: refused %u, would refuse (log only) %u, spell in no slot %u, casts let through because the guard is OFF %u",
                    g_cntCastGuardRefused, g_cntCastGuardWould, g_cntCastGuardNoRecord, g_cntCastGuardOff);
        }
    }
    const U32 total = g_cntSent + g_cntPlayed + g_cntSkipped + g_cntAttacksDropped + g_cntSpellsCast +
                      g_cntQuietHits + g_cntNoLimitHits;
    if (total == g_statsLastTotal) return;
    g_statsLastTotal = total;
    LogLine("motion mirror: sent %u (spells %u; captures that waited for their source's number %u, sent without one %u), "
        "played %u (captures from our copy paired with the host's source %u, frames one waited for the pairing %u), "
        "spells cast on the copy %u (let go %u), not played %u (their source in a shared move %u), copies' attacks "
        "dropped %u, copy spell attacks %u (hits stopped %u), Limit attacks with no Limit running stopped %u",
        g_cntSent, g_cntSpellsSent, g_cntNumberedLate, g_cntNeverNumbered, g_cntPlayed, g_cntPaired, g_cntPairWaits,
        g_cntSpellsCast, g_cntCastLets, g_cntSkipped, g_cntSharedSkips, g_cntAttacksDropped, g_cntQuietMade,
        g_cntQuietHits, g_cntNoLimitHits);
}

namespace {

bool SpellHoldWrapOn() {
    if (g_spellHoldWrap < 0) {
        g_spellHoldWrap = SettingInt("KH2COOP_SPELL_HOLD_WRAP", 1) != 0 ? 1 : 0;
        LogLine("spell hold: cast clip wrap / tolerance release %s (KH2COOP_SPELL_HOLD_WRAP)", g_spellHoldWrap ? "on" : "off");
    }
    return g_spellHoldWrap != 0;
}

bool SpellReleaseV2On() {
    if (g_spellReleaseV2 < 0) g_spellReleaseV2 = SettingInt("KH2COOP_SPELL_RELEASE_V2", 1) != 0 ? 1 : 0;
    return g_spellReleaseV2 != 0;
}

// A spell hold on a copy, release rule in spell_hold.hpp: on the sender's clock plus the copy's own clip. Returns true
// to keep holding. Logs the clocks while it holds (rate-limited) and which condition ended it.
bool KeepSpellHoldV2(Held* h, Addr actor, int peerMotion) {
    const U64 now = GetTickCount64();
    spell_hold::HoldState st{};
    st.roomSame = h->room == CurrentRoom();
    st.bankSame = true;
    st.ageMs = now - h->startedAt;
    int copyId = -1;
    float copyTime = 0.0f;
    bool faulted = false;
    __try {
        copyId = *reinterpret_cast<I32*>(actor + kActorMotionId);
        copyTime = *reinterpret_cast<float*>(actor + 0x19C);  // kActorAnimTime: frames since that motion started
        st.bankSame = *reinterpret_cast<U64*>(actor + kActorBank) == h->bank;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        faulted = true;
        st.bankSame = false;  // an unreadable copy is let go, as the old rule did
        ++g_cntSpellFaults;
    }
    U32 senderMotion = 0;
    float senderTime = 0.0f;
    const bool senderKnown = NetLinkPlayerMotionTime(h->from, senderMotion, senderTime);
    if (senderKnown && senderMotion == static_cast<U32>(h->motionNum)) {
        h->haveSender = true;  // the sender's newest frame on the cast motion
        h->senderLast = senderTime;
    }
    st.peerOnCast = peerMotion == h->motionNum;
    if (st.peerOnCast)
        h->peerChangedAt = 0;
    else if (h->peerChangedAt == 0)
        h->peerChangedAt = now;
    st.sincePeerChangeMs = h->peerChangedAt ? now - h->peerChangedAt : 0;
    st.copyOnCast = copyId == h->motionNum;
    st.haveSenderTime = h->haveSender;
    st.senderLast = h->senderLast;
    st.copyTime = copyTime;
    if (SpellHoldWrapOn()) {
        if (st.copyOnCast && !faulted) spell_hold::TrackWrap(h->copyMax, h->copyWrapped, copyTime);
        st.copyWrapped = h->copyWrapped;
        st.clipToleranceFrames = spell_hold::kClipToleranceFrames;
    }
    const spell_hold::Verdict verdict = spell_hold::Decide(st);
    const bool release = verdict != spell_hold::Verdict::Keep;
    if ((release || now - h->lastLogAt >= kSpellHoldLogEveryMs) && g_cntSpellHoldLogs < kSpellHoldLogCap) {
        h->lastLogAt = now;
        ++g_cntSpellHoldLogs;
        LogLine("spell hold: copy exe+0x%llX cast motion %d, age %llu ms: copy motion %d t=%.1f%s; sender newest motion %u t=%.1f "
            "(last on cast t=%.1f%s), playback pose motion %d, off the cast %llu ms%s%s%s",
            static_cast<unsigned long long>(actor - Base()), h->motionNum, static_cast<unsigned long long>(st.ageMs), copyId,
            copyTime, faulted ? " (unreadable)" : "", senderKnown ? senderMotion : 0u, senderTime, h->senderLast,
            h->haveSender ? "" : " (never seen)", peerMotion, static_cast<unsigned long long>(st.sincePeerChangeMs),
            release ? ": RELEASED, " : "", release ? spell_hold::Name(verdict) : "",
            release && spell_hold::ReleasedEarly(verdict, st) ? " (EARLY: clip before the sender's frame)" : "");
        if (release && verdict == spell_hold::Verdict::ReleaseClipDone && (st.copyWrapped || st.copyTime < st.senderLast))
            LogLine("spell hold: cast motion %d released by the %s (copy t=%.1f, max seen %.1f, sender last t=%.1f): the clip looped at its end, "
                "no replay until the cap", h->motionNum, st.copyWrapped ? "wrap" : "tolerance", copyTime, h->copyMax, h->senderLast);
    }
    if (!release) return true;
    ++g_cntSpellReleased[static_cast<unsigned>(verdict)];
    if (spell_hold::ReleasedEarly(verdict, st)) ++g_cntSpellEarly;
    if (verdict == spell_hold::Verdict::ReleaseClipDone) {
        if (st.copyWrapped) ++g_cntSpellDoneByWrap;
        else if (st.copyTime < st.senderLast) ++g_cntSpellDoneByTolerance;
    }
    g_finishedCast = FinishedCast{actor, h->motionNum, h->room, now};
    g_afterHold.Released(actor, verdict, now, CurrentRoom());
    *h = Held{};
    return false;
}

}  // namespace

bool MoveEchoKeeps(std::uintptr_t actor, bool peerOtherBank, int peerMotion) {
    if (!g_mirrorEnabled || actor == 0) return false;
    Held* h = nullptr;
    for (int i = 0; i < kHeldCap; ++i) {
        if (g_held[i].actor == actor) {
            h = &g_held[i];
            break;
        }
    }
    if (!h) return false;
    if (h->isSpell && SpellReleaseV2On()) return KeepSpellHoldV2(h, actor, peerMotion);
    bool stillOurs = false;
    __try {
        const bool sameMotion = *reinterpret_cast<I32*>(actor + kActorMotionId) == h->motionNum;
        stillOurs = sameMotion && h->room == CurrentRoom() && *reinterpret_cast<U64*>(actor + kActorBank) == h->bank;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        stillOurs = false;
    }
    const bool fresh = GetTickCount64() - h->startedAt < kKeepWindowMs;
    if (stillOurs) {
        // The time is for a pose that comes after the motion's own message. Once it has shown the motion, it also says
        // when that ends: Shan-Yu's bird let the host go, and the copy hung in its claws up to half a second longer.
        if (peerOtherBank && peerMotion == h->motionNum) h->poseSeen = true;
        const bool hold = h->isSpell ? (peerMotion == h->motionNum || fresh) : (peerOtherBank || (fresh && !h->poseSeen));
        if (hold) return true;
    }
    *h = Held{};
    return false;
}

bool MoveEchoCastFinished(std::uintptr_t actor, int poseMotion) {
    if (!g_mirrorEnabled || !SpellReleaseV2On() || g_finishedCast.actor == 0 || g_finishedCast.actor != actor) return false;
    const FinishedCast& f = g_finishedCast;
    const U64 now = GetTickCount64();
    if (f.room != CurrentRoom() || now - f.at > kFinishedKeepMs || poseMotion != f.motion) {
        g_finishedCast = FinishedCast{};  // the sender went on (or the memo is old): nothing to hold back any more
        return false;
    }
    static unsigned logs = 0;
    if (logs++ < 20)
        LogLine("spell hold: the copy's finished cast motion %d is not set again (the sender's pose still shows it)", poseMotion);
    return true;
}

float MoveEchoBlendAfterHold(std::uintptr_t actor) { return g_afterHold.TakeBlend(actor, GetTickCount64(), CurrentRoom()); }

bool MoveEchoCopySpellRunning() { return g_mirrorEnabled && CopyScriptRunning(); }

bool MoveEchoHostStrike(std::uintptr_t attack) {
    if (!attack) return false;
    for (const Addr a : g_strikeRing)
        if (a == attack) return true;
    return false;
}

std::uintptr_t MoveEchoOwnLimitPax() { return g_ownLimitPax; }

std::uintptr_t MotionMirrorLimitEffects(std::uintptr_t copy, unsigned from) {
    Addr group = 0;
    for (OwnFx& fx : g_fxPool) {
        if (fx.actor == 0 || !FxStillListed(fx)) continue;
        if (fx.actor == copy) return reinterpret_cast<Addr>(fx.block);
        if (!group && fx.from == from) group = reinterpret_cast<Addr>(fx.block);
    }
    return group;
}

bool MotionSlotIsPurecall(std::uint64_t fn) { return PointsAtPurecall(fn); }

void MoveEchoDropDeadMotion(std::uintptr_t controller) {
    if (g_purecallAddr) CutLooseDeadMotion(controller, "motion set");
}

bool MoveEchoCastTrigger(std::uintptr_t actor, std::uintptr_t record) {
    static int reports = 0;
    if (!g_mirrorEnabled || actor == 0) return false;
    const U64 now = GetTickCount64();
    const spell_hold::CastLedger<8>::Entry* entry = g_castLedger.Find(actor, record, now, CurrentRoom());
    const bool onList = entry && MagicListHas(record, reports < 20);
    if (!entry || entry->let || !onList) {
        if (reports++ < 20)
            LogLine("motion mirror: the copy's cast trigger: not ours to let go (record %s, %s, %s)",
                entry ? "ours" : "another", entry && entry->let ? "already let go" : "not let go yet",
                onList ? "its script runs" : "its script ended");
        return false;
    }
    g_castLedger.TakeLet(actor, record, now, CurrentRoom());
    ++g_cntCastLets;
    return true;
}

bool MoveEchoCasting(std::uintptr_t actor) { return g_castInProgress && actor == g_replayFocusActor; }

void MoveEchoMute(bool on) { g_outputSilenced = on; }

void MoveEchoCaptureToPeers(bool on) { g_captureToPeers = on; }

void MoveEchoDebugCast(int slot) {
    if (slot >= 0 && slot < kSpellSlotCount) g_debugSlot = slot;
}

}  // namespace kh2coop
