// World sync: the host's game owns the world and the friend's game displays it.
//
// Allies: the host streams the party allies held in its friend slots (for example
// Goofy). On the friend's PC the local ally with the same object id stops running
// its own AI and follows the host's copy: position, facing and animation (blended
// like the Sora copy, with the same playback delay) and HP. Damage that the friend's
// game deals to a mirrored ally is blocked, because the host is the authority for
// ally HP.
//
// Enemy census: the host also streams its enemies (faction 2), each with a per-room
// net key, an object id and the spot where it first showed up. The friend tracks its
// own enemies the same way and logs how closely the two sets agree (object id plus
// spawn spot).
//
// Enemy mirror (friend side): every host enemy is bound to a local enemy with the
// same object id, nearest spawn spot first. A bound enemy copies the host's
// position, facing, animation and HP, and its own animation changes are blocked.
// Damage the friend deals to it is discarded locally and sent to the host as a
// claim ("KH2E"); the host applies it to its enemy through the game's own HP change
// and records the friend's copy as the attacker, so the enemy turns on that copy.
// When the host's enemy reaches 0 HP, the local one dies through the game's regular
// death path (animation, EXP, drops). When the host's enemy vanishes without dying
// (it sank, or a scripted event removed it), the local one is removed the way the
// game removes a faded-out enemy: no death, no EXP, no drops. Local enemies without
// a host match are parked far below the room and removed the same way once the host
// has none left.
// A bound enemy also copies the host's height scale (actor+0x34), so a Shadow
// squashes while it sinks and grows back as it rises, driven by its own code.
// Hits from local enemies on our own Sora are dropped: the host's enemies hit our
// copy in the host's game, and those hits are forwarded (see puppet.cpp).
//
// Packet "KH2W" (host -> friend, every frame): a header plus 32-byte entries, split
// into parts of at most kPartByteBudget bytes; all parts of one frame share a seq.
// Active unless WORLD_SYNC=0 (on both PCs).

#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "actor_heading.hpp"
#include "aggro.hpp"
#include "ally_mirror_rules.hpp"
#include "ally_leads.hpp"
#include "ally_moves.hpp"
#include "riku_hold.hpp"
#include "avatar_link.hpp"
#include "copy_clock.hpp"
#include "capability_rules.hpp"
#include "desync_log.hpp"
#include "fight_end_rules.hpp"
#include "claim_rules.hpp"
#include "hit_land.hpp"
#include "hit_land_rules.hpp"
#include "host_listing_rules.hpp"
#include "own_react_rules.hpp"
#include "world_packet_rules.hpp"
#include "grab_orphan_rules.hpp"
#include "common.hpp"
#include "link_watch.hpp"
#include "motion_mirror.hpp"
#include "motion_set_rules.hpp"
#include "part_pool_rules.hpp"
#include "peer_restart_rules.hpp"
#include "puppet.hpp"
#include "scene_guard.hpp"
#include "spawn_sync.hpp"
#include "grab_sync.hpp"
#include "chest_sync.hpp"
#include "stock_sync.hpp"
#include "limit_sync.hpp"
#include "lockon_sync.hpp"
#include "talk_vote.hpp"
#include "story_sync.hpp"
#include "enemy_scale.hpp"
#include "name_tags.hpp"
#include "companion_sync.hpp"
#include "mickey_sync.hpp"
#include "mission_sync.hpp"
#include "shared_move.hpp"
#include "reaction_sync.hpp"
#include "world_mirror.hpp"
#include "world_sync.hpp"
#include "board_ride.hpp"
#include "world_census.hpp"
#include "party_link.hpp"
#include "party_players.hpp"
#include "party_lineup.hpp"
#include "player_body_rules.hpp"
#include "reliable_link.hpp"
#include "ride_twin.hpp"
#include "story_helper_rules.hpp"
#include "summon_sync.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;   // u8 world, u8 room
constexpr std::uintptr_t kFriend1Actor = ::kh2coop::offsets::kFriend1Actor;  // u64[2]: the ally actors
constexpr std::uintptr_t kActorBodyPtr = 0x640;
constexpr std::uintptr_t kActorAction = 0xC;  // u32 handle: standing, jumping, falling ...; +0xC bit 0 of it: in the air
constexpr std::uintptr_t kBodyPos = 0x30, kBodyYaw = 0x4C;
constexpr std::uintptr_t kBodyAirborne = 0x104;
constexpr std::uintptr_t kActorWorldMtx = 0x40;  // 4x4 float world matrix: row 2 = facing, row 3 = position
constexpr std::uintptr_t kActorAnimId = 0x180;
constexpr std::uintptr_t kActorAnimSet = 0x2B8;    // nonzero: the animation id belongs to another file's set (avatar_link.cpp)
// The motion controller (+0x158) starts with the actor's motion set; +0x8 (actor +0x160) is an extra set the game looks a
// motion number up in first (exe+0x3C7C50, then the main set). A boss's AI points it into its own motion file for its
// special moves and clears it after (Data Saix: B_EX160.mset +0xCFC50 holds motions 206, 210 and 233). Only the host's
// AI does that, so without this the friend's copy looks those numbers up in its main set alone and shows no motion
// (T-pose). The host sends where the extra set lies inside the main set's file.
constexpr std::uintptr_t kActorMainSet = 0x158, kActorExtraSet = 0x160;
constexpr std::uintptr_t kActorClip = 0x170;  // the clip that plays now, inside one of the two sets
constexpr std::uintptr_t kFileListHead = 0x29F33C8;  // loaded files: +0x58 place, +0x50 size, next = handle at +0x70
constexpr std::uintptr_t kResolveHandleFn = 0x4AD270;
constexpr std::uintptr_t kActorStatSheet = 0x5C0;  // pointer to the stat channels; HP is the first int
constexpr std::uintptr_t kActorFaction = ::kh2coop::actor_field::kTeam;    // 1 = party, 2 = enemies
constexpr std::uintptr_t kActorObjDef = 0x918;     // pointer to the object table row (u32 id first, model at +8)
constexpr std::uintptr_t kActorCarryLink = 0x690, kActorAccelVec = 0xA48, kActorVelVec = 0xB98;
// Scale vector {x, y, z, 1}. On a Shadow, y runs from 0.1 (sunk) to 0.985 (risen); everything else stays at 1.
constexpr std::uintptr_t kActorHeightScale = 0x34;
// Animation clock: frames elapsed in the current animation, +1 per frame (what trap_obj_motion_get_time returns).
constexpr std::uintptr_t kActorAnimClock = 0x19C;
constexpr float kClockTolerance = 10.0f;  // friend: an enemy whose clock differs from the host's by more than this is set to it
constexpr std::uintptr_t kActorArg1 = 0x9F8;  // i32[2]: the numbers script calls 1/39 and 1/218 read and write as 1 and 2
constexpr std::uintptr_t kActorSpawnInfo = 0x9F0;  // pointer to a 0x40-byte spawn record; its u16 serial is at +0x1E
// Fade-out removal: a fade {f32 value, f32 per-step speed} lives at +0xA08 and is stepped by exe+0x3B77C0. Once the
// value reaches 0 and bit 4 of +0x9B8 is set, the actor update calls class slot +0x38 (for a Shadow that is
// exe+0x3B4700, which ends the AI script and sets bit 28 of +0x120); the removal check and disposal follow.
constexpr std::uintptr_t kActorFadeState = 0xA08, kActorFadeBits = 0x9B8;
constexpr std::uint32_t kFadeFinishedBit = 0x10;

constexpr std::uint32_t kWorldMagic = 0x5732484B;  // "KH2W"
constexpr std::uint16_t kWorldProtoRev = 9;  // 9: a made object's two script numbers; 8: entity identity v2 (spawn block: group entry + origin; claim and part HP name an EntityNetId); 7: an enemy's extra motion set; 6: sent in parts; 5: enemy animation clock; 4: enemy height scale; 3: enemy spawn serials; 2: room instance + paused flag
// A frame's packet is cut into parts of at most this many bytes. The receiver accepts 1,500 bytes at most, while a full
// frame could reach about 2,100 (a fight with 35 enemies and objects) and every packet was then lost; 1,200 also stays
// below a VPN's MTU, so nothing gets fragmented at the IP layer.
constexpr int kPartByteBudget = 1200;
int g_partByteBudget = kPartByteBudget;  // KH2COOP_WORLD_PART_BYTES overrides it (to force small parts in any room)
constexpr int kEntryCap = 64;  // everything we track (g_own) plus the two allies always fits
constexpr std::uint8_t kFinalPartFlag = 0x80;  // WorldHeader::partByte: part index in the low bits, this bit marks the frame's last part
enum : std::uint8_t { kKindAlly = 0, kKindFoe = 1 };
// kEntForeignAnim: the animation id comes from a different file's set (for example the partner part of a Limit) and
// carries a different meaning in the actor's own set.
// kEntAttached: attached to another actor (actor+0x6A0); xyz and yaw give where it is drawn (its world matrix).
// Bits 3-5 (kTargetFieldMask) hold who the enemy is after, as a number: player ID + 1 (0 = nobody, 1 to 5 = players
// 1 to 5; three bits cover 0 to 7). It does not depend on the host/friend role. Earlier one bit per player was used for
// IDs 0 to 2 only, which lost the 4th player.
enum : std::uint8_t {
    kEntAirborne = 1,
    kEntForeignAnim = 2,
    kEntAttached = 4,
};
constexpr int kTargetFieldShift = 3;
constexpr std::uint8_t kTargetFieldMask = 7u << kTargetFieldShift;

#pragma pack(push, 1)
struct WorldHeader {
    std::uint32_t tag;
    std::uint16_t proto;
    std::uint32_t buildNo;
    std::uint32_t seqNo;
    std::uint32_t sentAtMs;
    std::uint8_t worldId;
    std::uint8_t roomId;
    std::uint8_t entryTotal;
    std::uint8_t allyCount;  // the companions come first among the entries
    std::uint16_t roomInst;   // room instance: +1 per completed load (a same-room Continue reload too)
    std::uint8_t flagBits;       // kHdrPaused: the host's game ran no entity updates this frame (menu, Game Over, load)
    std::uint8_t partIdx;        // part index in the low bits, plus kFinalPartFlag on a frame's final part
};
enum : std::uint8_t { kHdrPaused = 1 };
struct WireEntry {
    std::uint32_t objectId;
    std::uint16_t netKey;
    std::uint8_t entryKind;
    std::uint8_t flagBits;
    float xyz[3];
    float yaw;
    std::uint32_t animId;
    std::int32_t health;
};
// Follows the entries, one per enemy entry and in the same order.
struct WireSpawnInfo {
    float xyz[3];          // where the enemy first appeared
    std::uint16_t spawnSerial;  // serial of its spawn record (equal on both PCs, same room file); 0 = none
    std::uint16_t heightQ;  // its height scale now (actor+0x34) times 4096; 0 = unknown
    // Its motion clock now. The two games ran separate clocks and a big boss's moving platform drifted
    // up to about a thousand units apart, so the receiver pulls its own clock to this one.
    float animTime;
    // Its extra motion set (kActorExtraSet) and the clip that plays now, as byte offsets from its main set, all in one file
    // (motion_set_rules.hpp: kNone, kElsewhere).
    std::int32_t extraSet;
    std::int32_t clip;
    // Entity identity v2: the group (low byte of its number) that holds its spawn record (entity_id::kGroupEntryUnknown = none
    // found; 0 with no record), and 0 = the entity came from a spawn record, 1 = the host's game or a script made it.
    std::uint8_t groupEntry;
    std::uint8_t origin;
};
#pragma pack(pop)
static_assert(sizeof(WireEntry) == 32, "entry layout");
static_assert(sizeof(WireSpawnInfo) == 30, "spawn layout");

bool g_enabled = false, g_isHost = false;
std::uint64_t g_frameNo = 0;
std::uint32_t g_packetSeq = 0;
std::uint16_t g_curRoomKey = 0xFFFF;  // (world << 8) | room that the tables below describe
std::uint16_t g_roomInstance = 0;     // our room instance counter: incremented after each finished load
std::uint32_t g_roomEpoch = 0;        // incremented whenever our room or the host's room instance changes (read by spawn_sync.cpp)
std::uint8_t g_prevInField = 0;
constexpr std::uintptr_t kInField = ::kh2coop::offsets::kInField;  // u8: 0 while a room is loading

// Every read of live game memory goes through a volatile access so the compiler cannot cache or drop it.
template <typename ValueT>
ValueT Read(std::uintptr_t address) {
    return *reinterpret_cast<const volatile ValueT*>(address);
}

std::uint16_t RoomKeyNow() {
    const std::uintptr_t where = GameBase() + kNow;
    const unsigned worldId = Read<std::uint8_t>(where);
    const unsigned roomId = Read<std::uint8_t>(where + 1);
    return static_cast<std::uint16_t>((worldId << 8) | roomId);
}

bool IsInsideExe(std::uintptr_t a) {
    const std::uintptr_t lo = GameBase();
    return a > lo && a < lo + 0x3000000;
}

// A pointer from the game's ally table that can be an actor (ally_mirror_rules.hpp): actors can lie outside the exe's
// first 48 MB (in the moved file heap), so IsInsideExe is only for the exe's own tables.
// Plausible is not enough: a garbage cell inside the 2 GB reach would fault on the first read of actor + kActorObjDef,
// every frame. Every actor read through this test is fault-safe: the pointer must also have been
// validated with VirtualQuery (committed, readable, not guarded, the whole actor span in one region). Validated pointers
// are cached, so VirtualQuery runs again only when a table cell holds a pointer not seen before (the value changed);
// refused pointers are not cached and are asked again. A room load empties the cache: it can free what was checked.
std::uintptr_t g_checkedActors[16];
bool IsGameActor(std::uintptr_t a) {
    if (!ally_mirror::ActorPointerPlausible(a, GameBase())) return false;
    static unsigned next = 0;
    for (const std::uintptr_t checked : g_checkedActors) {
        if (checked == a) return true;
    }
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<const void*>(a), &mbi, sizeof(mbi)) != sizeof(mbi)) return false;
    if (!ally_mirror::RegionReadable(mbi.State, mbi.Protect)) return false;
    if (!ally_mirror::SpanInRegion(a, reinterpret_cast<std::uintptr_t>(mbi.BaseAddress), mbi.RegionSize)) return false;
    g_checkedActors[next++ % 16] = a;
    return true;
}

// Object handle to object address; 0 when the handle is not live.
// Layout: bit 31 = valid, bits 25-30 = slot in the base table, bits 0-24 = offset inside that base.
std::uintptr_t UnpackEntityHandle(std::uint32_t h) {
    constexpr std::uint32_t kValidBit = 0x80000000u;
    if (!(h & kValidBit)) return 0;
    const std::uint32_t slot = (h >> 25) & 0x3F;
    const std::uintptr_t baseTable = GameBase() + 0x2B0D720;
    const std::uintptr_t base = Read<std::uintptr_t>(baseTable + 8 * slot);
    if (base == 0 || base == ~std::uintptr_t(0)) return 0;
    return base | (h & 0x1FFFFFF);
}

// The actor `a` is attached to, or 0. The game's attach routine (exe+0x3D9FE0) stores the parent handle at +0x6A0 and
// the bone at +0x6A4. An attached actor is drawn from its parent's bone, so its own position (entity+0x30) means
// nothing and is often (0, 0, 0).
std::uintptr_t AttachedParentOf(std::uintptr_t a) {
    std::uintptr_t parent = 0;
    __try {
        parent = UnpackEntityHandle(Read<std::uint32_t>(a + 0x6A0));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        parent = 0;
    }
    return parent;
}

std::uint32_t ObjectIdOfActor(std::uintptr_t actor) {
    const std::uintptr_t row = Read<std::uintptr_t>(actor + kActorObjDef);
    return IsInsideExe(row) ? Read<std::uint32_t>(row) : 0;
}

// ModelNameForObjectId name of an object id. The object table (exe+0x2A254D0) is {u32 version, u32 count} then 0x60-byte rows;
// a row starts with the id and holds the name from +8. "?" when the id is not listed.
const char* ModelNameForObjectId(std::uint32_t objectId) {
    const std::uintptr_t table = GameBase() + 0x2A254D0;
    const std::uint32_t listed = Read<std::uint32_t>(table + 4);
    const std::uint32_t rows = listed < 8192 ? listed : 8192;
    for (std::uint32_t i = 0; i < rows; ++i) {
        const std::uintptr_t row = table + 8 + 0x60 * static_cast<std::uintptr_t>(i);
        if (Read<std::uint32_t>(row) == objectId) return reinterpret_cast<const char*>(row + 8);
    }
    return "?";
}

// True when the 4 bytes at `address` can be read: the page is committed and readable, is not a guard or no-access
// page, and the bytes end inside the queried region. Guard pages are refused on purpose, since touching a thread's
// stack guard page breaks that stack's growth.
// One SEH-guarded read of a 4-byte value (no VirtualQuery system call; this runs per enemy per frame).
bool SafeReadI32(std::uintptr_t address, std::int32_t& out) {
    __try {
        out = *reinterpret_cast<const volatile std::int32_t*>(address);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool IsReadableDword(std::uintptr_t address) {
    MEMORY_BASIC_INFORMATION info;
    if (!VirtualQuery(reinterpret_cast<void*>(address), &info, sizeof(info))) return false;
    constexpr DWORD kReadableBits = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                                    PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    constexpr DWORD kRefusedBits = PAGE_GUARD | PAGE_NOACCESS;
    if (info.State != MEM_COMMIT) return false;
    if ((info.Protect & kReadableBits) == 0) return false;
    if ((info.Protect & kRefusedBits) != 0) return false;
    const std::uintptr_t end = reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize;
    return address + 4 <= end;
}

// SpawnSerialOf of the actor's spawn record (u16 at record+0x1E); 0 when there is no readable record.
std::uint16_t SpawnSerialOf(std::uintptr_t actor) {
    const std::uintptr_t record = Read<std::uintptr_t>(actor + kActorSpawnInfo);
    if (record == 0 || !IsReadableDword(record + 0x1C)) return 0;
    return Read<std::uint16_t>(record + 0x1E);
}

// True while a script holds a hook on the actor (the object-hook trap stores it at +0xD48).
bool IsHeldByScript(std::uintptr_t actor) {
    bool held = false;
    __try {
        held = Read<std::uintptr_t>(actor + 0xD48) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        held = false;
    }
    return held;
}

// Current HP, the first dword of the actor's stat sheet; -1 when the sheet is not readable.
int Hp(std::uintptr_t actor) {
    const std::uintptr_t sheet = Read<std::uintptr_t>(actor + kActorStatSheet);
    if (sheet == 0 || !IsReadableDword(sheet)) return -1;
    return Read<std::int32_t>(sheet);
}

// The enemy HP bar (dk::GAUGE_ENEMY) only hears about HP changes made by the game's own stat routine (exe+0x3D2EB0).
// Mirrored HP is written straight into memory, so we tell the bar ourselves. Both bar routines ignore an actor the
// bar is not showing.
constexpr std::uintptr_t kBarDropFn = 0x3DCC10;  // (actor, channel, hp): HP went down; the lost part is drawn in red
constexpr std::uintptr_t kBarJumpFn = 0x3DCBB0;  // (actor, channel, hp): HP jumped up (a heal)
constexpr std::uint8_t kBarFnSig[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48,
                                      0x89, 0x74, 0x24, 0x10, 0x57, 0x48,
                                      0x83, 0xEC, 0x20, 0x48, 0x8B, 0x05};
constexpr std::uintptr_t kBarTarget = ::kh2coop::offsets::kBarTarget;  // pointer to the bar's target: actor handle at +4, gauge at +0x28
using BarUpdateFn = void(__fastcall*)(std::uintptr_t, int, int);
int g_barState = -1;  // -1 = signature not checked yet
std::uint32_t g_barCalls = 0;

void ReportHpBarChange(std::uintptr_t actor, int before, int after, int channel = 0) {
    const std::uintptr_t exe = GameBase();
    if (g_barState < 0) {
        // Once per run: both bar routines must start with the bytes we expect.
        const auto looksRight = [exe](std::uintptr_t routine) {
            return kh2coop::ExeCodeIs(routine, kBarFnSig, sizeof(kBarFnSig));
        };
        g_barState = looksRight(kBarDropFn) && looksRight(kBarJumpFn);
        if (!g_barState) LogLine("world: the enemy HP bar's functions differ on this build; mirrored HP won't move the bar");
    }
    if (!g_barState) return;
    if (!Read<std::uintptr_t>(exe + kBarTarget)) return;
    // A drop goes through the "hit" routine (it shows the lost part in red); a rise through the "set" routine.
    const std::uintptr_t routine = (after < before) ? kBarDropFn : kBarJumpFn;
    __try {
        reinterpret_cast<BarUpdateFn>(exe + routine)(actor, channel, after);
        ++g_barCalls;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_barState = 0;
        LogLine("world: telling the enemy HP bar crashed; turned off");
    }
}

// The actor's height scale as packets carry it: scale times 4096, rounded, kept within 1..65535; 0 when unusable.
std::uint16_t ScaleBitsOf(std::uintptr_t actor) {
    const float height = Read<float>(actor + kActorHeightScale);
    if (!std::isfinite(height) || height <= 0.0f) return 0;
    const float fixedPoint = height * 4096.0f + 0.5f;
    return static_cast<std::uint16_t>(std::clamp(fixedPoint, 1.0f, 65535.0f));
}

// ---- Enemy tables (both roles): rebuilt for each room instance, in order of first sighting ----
struct OwnEnemy {
    std::uintptr_t bodyPtr;
    std::uint16_t netKey;
    std::uint32_t objectId;
    std::uint16_t spawnSerial;
    float spawnPos[3];
    std::uint64_t lastSeenFrame;
    std::uint64_t firstSeenFrame;
    std::uint16_t boundNet;    // friend: net key of the host enemy it copies (0 = none)
    std::uint8_t groupEntry;   // the group of its spawn record (0 = it has no record; entity_id::kGroupEntryUnknown = not found)
    entity_id::EntityNetId id;       // its identity as the host sends it (a friend's copy: what the host would call it)
    entity_id::EntityNetId boundId;  // friend: the identity of the host enemy it copies (set with boundNet, 0 = none)
    bool parkedAway, killDone;
    bool censusLater;          // host, KH2COOP_PART_CENSUS: the second pool look (some seconds on) was logged
    const char* killQueued;    // friend: kill to run in this enemy's next update (never from the frame hook)
    bool killAsDeath;          // the kill goes through the game's death (EXP, drops); otherwise it is removed like a faded-out enemy
    bool quietGone;            // removed without a death: hits on it are dropped until the game disposes of it
    std::uint64_t quietFrame;
    bool shutdownRan;          // the game's shutdown start has run on it (CompleteEnemyRemoval)
    std::uint64_t awayFrame;
    int lastAnim;
    int traceAnim, traceTries;  // ENEMY_TRACE: last animation / last refused AI animation that was logged
    std::uint8_t traceColl;
    WireEntry snap;             // host: state read right after the game's own update (the actor is known valid then)
    bool snapOk;
    std::uint16_t snapScale;    // host: height scale at that moment, as sent (WireSpawnInfo::heightQ)
    float snapClock;            // host: animation clock at that moment (WireSpawnInfo::animTime)
    std::int32_t snapExtra;     // host: its extra motion set at that moment (WireSpawnInfo::extraSet)
    std::int32_t snapClip;      // host: the clip it played at that moment (WireSpawnInfo::clip)
    motion_sets::SecondSet extra;  // friend: what we did to ours' extra motion set
    std::int32_t setBefore;        // friend: the last extra set ours had or was given, 0 = never one
    motion_sets::Clip clip;        // friend: the host plays another clip under the same motion number
    int missingAnim;            // friend: the host's motion ours has no entry for (logged once per motion)
    std::uint64_t attachedSince;  // friend: frame since ours has been attached while the host's (per our samples) is not; 0 = no
    std::uint8_t targetOfHost;    // friend: who the host's enemy is after (HostWorldHostTargetOf)
    std::int32_t partHp[5];       // host: HPs of a part boss's parts (kPartHpMagic), -1 = none
    bool partHpOk, partHpDirty;
    std::uint64_t partHpSentFrame;
    bool ownBrainLogged;          // friend: BrainRunsPlaceFollows logged for it
    // Friend: our own hit's reaction. The frame of our last hit that went to the host as a claim, whether
    // that hit's reaction motion was let through already, and the reaction playing ahead of the host's game.
    std::uint64_t ownHitFrame;
    bool ownHitReactLet;
    own_react::Ahead ownReact;
    std::uint8_t desyncOpen;      // friend: bits 1 hp, 2 position, 4 motion: a desync difference is open
};
OwnEnemy g_own[64];
unsigned g_ownBrainLogs = 0;
int g_ownCount = 0;
std::uint16_t g_nextNetKey = 1;
std::uint32_t g_updatesInFrame = 0;

// Closes the open desync keys of a copy (hp / position / motion) when it is rebound, unbound or dropped,
// so the Tracker does not keep a difference for a pairing that no longer exists.
void CloseEnemyDesync(OwnEnemy& le) {
    if (!le.desyncOpen) return;
    char key[40];
    std::snprintf(key, sizeof key, "%.20s#%u", ModelNameForObjectId(le.objectId), static_cast<unsigned>(le.boundNet));
    static const struct { desync::Domain domain; std::uint8_t bit; } kBits[3] = {
        {desync::Domain::EnemyHp, 1}, {desync::Domain::EnemyPos, 2}, {desync::Domain::EnemyMotion, 4}};
    for (const auto& b : kBits) {
        std::uint32_t age = 0;
        if (le.desyncOpen & b.bit) DesyncDiffers(b.domain, key, false, 0, age);
    }
    le.desyncOpen = 0;
}

// A host enemy that no copy of ours is bound to, for as long as it lasts (key <model>#<host net key>). One bit per slot
// of the host's table says which of them have an open difference to close, so a quiet room costs nothing; the key text
// of each open slot is kept so it can be closed when the room changes or another enemy takes the slot.
std::uint64_t g_enemySetOpen = 0;
char g_enemySetKey[64][40];
void CloseAllEnemySetDesync() {
    for (int slot = 0; slot < 64 && g_enemySetOpen; ++slot) {
        const std::uint64_t bit = std::uint64_t{1} << slot;
        if (!(g_enemySetOpen & bit)) continue;
        std::uint32_t age = 0;
        DesyncDiffers(desync::Domain::EnemySet, g_enemySetKey[slot], false, 0, age);
        g_enemySetOpen &= ~bit;
    }
}

constexpr int kEntityMadeCap = 64;
entity_id::EntityMadeMsg g_madeSent[kEntityMadeCap];  // host: this room instance's made-entity records, for a friend that binds later
int g_madeSentCount = 0;
bool g_madeEvicted = false;  // the made-entity table (either side) dropped a living entity's record in this room (logged once)

// Called when the table is full of living ones and the oldest record goes: one line per room.
void NoteMadeEviction() {
    if (g_madeEvicted) return;
    g_madeEvicted = true;
    const unsigned key = RoomKeyNow();
    LogLine("world: made-entity table full (%d), a living one's record dropped in %u/%u", kEntityMadeCap, key >> 8, key & 0xFFu);
}

// Starts the enemy tables over for a new room: a new epoch, nothing tracked, net ids from 1 again.
void ClearRoomState(std::uint16_t key) {
    HitLandClear();
    g_curRoomKey = key;
    g_roomEpoch += 1;
    std::memset(g_checkedActors, 0, sizeof g_checkedActors);
    for (int i = 0; i < g_ownCount; ++i) CloseEnemyDesync(g_own[i]);
    CloseAllEnemySetDesync();
    g_ownCount = 0;
    g_nextNetKey = 1;
    g_madeEvicted = false;
    g_madeSentCount = 0;  // host: the made-entity records belong to the room instance that ended
}

bool WriteEntrySnapshot(WireEntry& e, std::uintptr_t a, std::uint32_t objectId, std::uint16_t netKey, std::uint8_t entryKind);

// Research switch (ENEMY_TRACE=1, set on both PCs): logs every change of an enemy's motion or collision byte and,
// on the friend, the AI motions the mirror refused. Written for the Shadows that returned from underground
// unhittable on the friend's side (two-PC session 5).
bool g_traceOn = false;
bool g_partCensusOn = false;  // KH2COOP_PART_CENSUS=1: log the pools of every boss the host starts tracking
bool g_claimLogOn = false;  // set by KH2COOP_CLAIM_LOG=1 (see TraceClaimAttacker)

// Logs one line whenever this enemy's motion or collision byte differs from the last one logged.
void TraceEnemyState(OwnEnemy& le) {
    const int animId = Read<std::int32_t>(le.bodyPtr + kActorAnimId);
    const std::uint8_t collision = Read<std::uint8_t>(le.bodyPtr + 0x18C);
    if (animId == le.traceAnim && collision == le.traceColl) return;
    const float* where = reinterpret_cast<const float*>(le.bodyPtr + kActorBodyPtr + kBodyPos);
    const float animTime = Read<float>(le.bodyPtr + kActorAnimClock);
    const int health = Hp(le.bodyPtr);
    LogLine("trace: enemy #%u (obj 0x%X, serial %u%s) motion %d -> %d, collision 0x%02X -> 0x%02X, clock %.0f, pos (%.0f, "
        "%.0f, %.0f), hp %d", le.netKey, le.objectId, le.spawnSerial, le.boundNet ? ", bound" : "", le.traceAnim, animId,
        le.traceColl, collision, animTime, where[0], where[1], where[2], health);
    le.traceAnim = animId;
    le.traceColl = collision;
}

// A tracked entry stays attached to an address only while the address still holds the same enemy. The game gives a
// removed actor's memory to the next actor it creates, sometimes while our entry for the old one is still fresh (a dying
// enemy keeps updating until it is disposed of); a newcomer then went out under the old one's id and the friend copied
// the wrong enemy's motions onto it. "Same enemy" means: same object, same spawn serial, and not dead before and alive now.
bool MatchesEnemy(const OwnEnemy& le, std::uintptr_t actor, const WireEntry& now, bool nowOk) {
    if (ObjectIdOfActor(actor) != le.objectId || SpawnSerialOf(actor) != le.spawnSerial) return false;
    const bool cameBack = le.snapOk && nowOk && le.snap.health <= 0 && now.health > 0;
    return !cameBack;
}
std::uint32_t g_actorReuseLogs = 0;

// Each player's own, never shared: a skateboard (F_TT010, F_TT010_AL, ...). Whoever hops on one rides it in their own
// game (the skateboard minigames, Roxas's Mail Delivery; board_ride.cpp puts one under a riding copy). Shared, the friend's board was bound to the host's, so its
// tricks would run on the host's board and the friend's own score would stay 0.
// Decided by model on both sides, so the host never sends one and the friend never binds or copies one.
std::uint32_t g_ownEachLogs = 0;
bool OwnEach(std::uintptr_t actor) {
    std::uintptr_t row = Read<std::uintptr_t>(actor + kActorObjDef);  // object table row, model at +8 (see ModelNameForObjectId)
    if (!IsInsideExe(row)) return false;
    const char* model = reinterpret_cast<const char*>(row + 8);
    if (std::strncmp(model, "F_TT010", 7) != 0) return false;
    static std::uintptr_t logged = 0;
    if (actor != logged && g_ownEachLogs < 20) {
        logged = actor;
        ++g_ownEachLogs;
        LogLine("world: %s is each player's own (a skateboard): not shared", model);
    }
    return true;
}

// Host: the part HPs of a boss with parts (kPartHpMagic), read right after the game updated it. Only the bosses whose
// sheet entries 1-5 are known to be part pools: the ship fight's dragon. (Other bosses' entries 1-5 hold other things.)
bool PartBoss(std::uint32_t objectId) { return objectId == 0x88D; }  // B_EX330
void ReadParts(OwnEnemy& le) {
    le.partHpOk = false;
    if (!PartBoss(le.objectId)) return;
    std::uintptr_t stats = Read<std::uintptr_t>(le.bodyPtr + kActorStatSheet);
    if (!stats || !IsReadableDword(stats + 12 * 5 + 4)) return;
    for (int p = 1; p <= 5; ++p) {
        int max = Read<std::int32_t>(stats + 12 * p + 4);
        int health = max > 0 ? Read<std::int32_t>(stats + 12 * p) : -1;
        if (health != le.partHp[p - 1]) le.partHpDirty = true;
        le.partHp[p - 1] = health;
    }
    le.partHpOk = true;
}

// The loaded file that holds address p: its place and size; false when none does. Only a loaded entry (state +1 == 3)
// counts: a freed entry can stay linked with its fields filled with 0xEFACCAFE (form_look.cpp LiveResource).
bool FileHolding(std::uintptr_t p, std::uintptr_t& start, std::uint64_t& size) {
    const auto resolve = reinterpret_cast<std::uintptr_t(__fastcall*)(std::uint32_t)>(GameBase() + kResolveHandleFn);
    std::uintptr_t r = Read<std::uintptr_t>(GameBase() + kFileListHead);
    for (int n = 0; r && n < 4096; ++n) {
        start = Read<std::uintptr_t>(r + 0x58);
        size = Read<std::uint64_t>(r + 0x50);
        if (Read<std::uint8_t>(r + 1) == 3 && start && p >= start && p - start < size) return true;
        const std::uint32_t next = Read<std::uint32_t>(r + 0x70);
        r = next ? resolve(next) : 0;
    }
    return false;
}

// Host: an enemy's extra motion set as WireSpawnInfo::extraSet.
std::int32_t ExtraSetOffset(std::uintptr_t actor) {
    __try {
        const std::uintptr_t extra = Read<std::uintptr_t>(actor + kActorExtraSet);
        if (!extra) return 0;
        const std::uintptr_t main = Read<std::uintptr_t>(actor + kActorMainSet);
        std::uintptr_t start = 0;
        std::uint64_t size = 0;
        if (!main || !FileHolding(main, start, size) || extra < start || extra - start >= size) return motion_sets::kElsewhere;
        return static_cast<std::int32_t>(static_cast<std::intptr_t>(extra) - static_cast<std::intptr_t>(main));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return motion_sets::kElsewhere;
    }
}

// A place in our own motion file as an offset from the main set, without looking the file up: a guess that is only compared
// with the other game's, never followed.
std::int32_t OffsetFromMainSet(std::uintptr_t actor, std::uintptr_t at) {
    const std::uintptr_t main = Read<std::uintptr_t>(actor + kActorMainSet);
    if (!at) return motion_sets::kNone;
    const std::int64_t offset = static_cast<std::int64_t>(at) - static_cast<std::int64_t>(main);
    constexpr std::int64_t kFileMost = 64 << 20;
    return main && offset > -kFileMost && offset < kFileMost ? static_cast<std::int32_t>(offset) : motion_sets::kElsewhere;
}

// The clip that plays now; not known while the motion comes from another body's file.
std::int32_t ClipOffset(std::uintptr_t actor) {
    return Read<std::uintptr_t>(actor + kActorAnimSet) ? motion_sets::kElsewhere : OffsetFromMainSet(actor, Read<std::uintptr_t>(actor + kActorClip));
}

void LogPartCensus(const OwnEnemy& le, bool later);  // defined below (KH2COOP_PART_CENSUS)

// The enemy at a known address is still the same one: record this frame's reading.
void RefreshTracked(OwnEnemy& entry, const WireEntry& now, bool nowOk) {
    if (g_traceOn) TraceEnemyState(entry);
    entry.lastSeenFrame = g_frameNo;
    entry.snap = now;
    entry.snapOk = nowOk;
    entry.snapScale = ScaleBitsOf(entry.bodyPtr);
    entry.snapClock = Read<float>(entry.bodyPtr + kActorAnimClock);
    if (g_isHost) {
        entry.snapExtra = ExtraSetOffset(entry.bodyPtr);
        entry.snapClip = ClipOffset(entry.bodyPtr);
        ReadParts(entry);
        if (g_partCensusOn && !entry.censusLater && g_frameNo - entry.firstSeenFrame >= 600) {  // ~10 s on
            entry.censusLater = true;
            LogPartCensus(entry, true);
        }
    }
}

// KH2COOP_PART_CENSUS=1, host: the sheet entries 1..8 of an enemy the host starts tracking, once per object id
// (a few lines at most), to tell which bosses have real part pools. later = the second look, ~10 s into the
// fight ("pools later of"): a script may fill a pool after the enemy starts.
void LogPartCensus(const OwnEnemy& le, bool later) {
    static std::uint32_t seen[2][256];
    static int seenCount[2] = {0, 0};
    const int k = later ? 1 : 0;
    for (int i = 0; i < seenCount[k]; ++i)
        if (seen[k][i] == le.objectId) return;
    if (seenCount[k] >= 256) return;
    seen[k][seenCount[k]++] = le.objectId;
    char text[256] = "";
    int w = 0;
    __try {
        const std::uintptr_t stats = Read<std::uintptr_t>(le.bodyPtr + kActorStatSheet);
        for (int p = 1; p <= 8; ++p) {
            const bool ok = stats && IsReadableDword(stats + 12 * p + 4);
            int n = ok ? std::snprintf(text + w, sizeof(text) - w, "%sp%d %d/%d", p > 1 ? ", " : "", p,
                                       Read<std::int32_t>(stats + 12 * p), Read<std::int32_t>(stats + 12 * p + 4))
                       : std::snprintf(text + w, sizeof(text) - w, "%sp%d -", p > 1 ? ", " : "", p);
            if (n < 0 || w + n >= static_cast<int>(sizeof(text))) break;
            w += n;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        std::snprintf(text, sizeof(text), "unreadable (fault)");
    }
    LogLine("world: pools %sof %s obj 0x%X: %s", later ? "later " : "", ModelNameForObjectId(le.objectId), le.objectId, text);
}

// ---- Entity identity v2: the host's records of entities its factory or a script made (kRxEntityMade) ----
// An entity with no spawn record has no number the friend could look up in its own room files, so the host says what it
// made and where (reliably); the friend makes it from that record when nothing of its own binds (never from a guess).
constexpr std::uint32_t kEntityMadeMagic = entity_id::kEntityMadeTag;
std::uint32_t g_madeSentTotal = 0;

// Host: one record to one member (0 = the two-player peer; a party member's player id). Only a build that advertises the
// capability gets it; a member whose capability datagram has not arrived is served by EntityMadeResendFor when it does.
void SendEntityMadeTo(int memberId, const entity_id::EntityMadeMsg& made) {
    if (!NetLinkPeerHasCap(memberId, capability::kCapEntityIdV2)) return;
    ReliableSendNoted("entity-made", memberId, &made, static_cast<int>(sizeof(made)));
}

void SendEntityMadeToAll(const entity_id::EntityMadeMsg& made) {
    if (!NetLinkPartyOnline()) {
        SendEntityMadeTo(0, made);
        return;
    }
    const unsigned own = NetLinkPlayerId(), mask = NetLinkPartyMask();
    for (unsigned id = 0; id < 6; ++id)
        if (id != own && (mask & (1u << id))) SendEntityMadeTo(static_cast<int>(id), made);
}

// Registered with NetLinkRegisterCapsKnown: a member's capabilities just became known (its capability datagram arrived),
// so a friend that bound a slot after the entities were made still gets this room's records.
void EntityMadeResendFor(int memberId) {
    if (!g_enabled || !g_isHost) return;
    for (int i = 0; i < g_madeSentCount; ++i) {
        if (g_madeSent[i].id.roomInstance == g_roomInstance) SendEntityMadeTo(memberId, g_madeSent[i]);
    }
}

// The table is full: one record goes, an entity's that is gone if there is one.
template <class Lives>
void DropMadeRecord(entity_id::EntityMadeMsg (&table)[kEntityMadeCap], int& count, const Lives& lives) {
    const int at = entity_id::PlaceToGiveUp(count, [&](int i) { return lives(table[i].id); });
    if (lives(table[at].id)) NoteMadeEviction();
    std::memmove(&table[at], &table[at + 1], (count - 1 - at) * sizeof(table[0]));
    --count;
}

// Host: a tracked actor with no spawn record whose object is an ordinary one (not an event actor) was just made by the
// factory or a script: tell the friends. creator = the tracked enemy whose script made it (the census knows), if any.
void NoteEntityMade(const OwnEnemy& e) {
    if (e.spawnSerial != 0 || (e.objectId & 0xF0000000u) != 0) return;
    entity_id::EntityMadeMsg made{};
    made.tag = kEntityMadeMagic;
    made.version = kWorldProtoRev;
    made.build = NetLinkBuild();
    made.id = e.id;
    const std::uintptr_t maker = ScriptCensusMadeBy(e.bodyPtr);
    if (maker) {
        for (int k = 0; k < g_ownCount; ++k)
            if (g_own[k].bodyPtr == maker) made.creator = g_own[k].id;
    }
    made.objectId = e.objectId;
    std::memcpy(made.xyz, e.spawnPos, sizeof(made.xyz));
    made.yaw = e.snapOk ? e.snap.yaw : 0.0f;
    std::memcpy(made.arg, reinterpret_cast<const void*>(e.bodyPtr + kActorArg1), sizeof(made.arg));
    if (g_madeSentCount == kEntityMadeCap) {
        DropMadeRecord(g_madeSent, g_madeSentCount, [](const entity_id::EntityNetId& id) {
            for (int k = 0; k < g_ownCount; ++k)
                if (entity_id::Same(g_own[k].id, id)) return !g_own[k].killDone;
            return false;
        });
    }
    g_madeSent[g_madeSentCount++] = made;
    ++g_madeSentTotal;
    SendEntityMadeToAll(made);
}

// Adds a table entry for an enemy seen for the first time. Fields not set here start at zero.
void StartTracking(std::uintptr_t actor) {
    OwnEnemy& entry = g_own[g_ownCount++];
    entry = OwnEnemy{};
    entry.bodyPtr = actor;
    entry.netKey = g_nextNetKey++;
    entry.objectId = ObjectIdOfActor(actor);
    entry.spawnSerial = SpawnSerialOf(actor);
    entry.groupEntry = entry.spawnSerial ? SpawnShareGroupOfRecord(Read<std::uintptr_t>(actor + kActorSpawnInfo)) : 0;
    entry.id = {g_roomInstance, entry.spawnSerial ? entry.spawnSerial : entry.netKey, entry.groupEntry,
                static_cast<std::uint8_t>(entry.spawnSerial ? 0 : 1)};
    entry.lastSeenFrame = g_frameNo;
    entry.firstSeenFrame = g_frameNo;
    entry.lastAnim = -1;
    entry.traceAnim = -1;
    entry.traceTries = -1;
    entry.traceColl = 0xFF;
    std::memcpy(entry.spawnPos, reinterpret_cast<const void*>(actor + kActorBodyPtr + kBodyPos), sizeof(entry.spawnPos));
    entry.snapOk = WriteEntrySnapshot(entry.snap, actor, entry.objectId, entry.netKey, kKindFoe);
    entry.snapScale = ScaleBitsOf(actor);
    entry.snapClock = Read<float>(actor + kActorAnimClock);
    entry.missingAnim = -1;
    entry.ownReact = {};
    if (g_isHost) {
        entry.snapExtra = ExtraSetOffset(actor);
        entry.snapClip = ClipOffset(actor);
        ReadParts(entry);
        if (g_partCensusOn) LogPartCensus(entry, false);
        NoteEntityMade(entry);
    }
}

// How our Sora and a skateboard hang together while riding: who is attached to whom, and whether Sora's motion file or
// second set is the board's. Logged when it changes; showing a ride on the other games' copies needs these.
void LogRide(std::uintptr_t board) {
    static std::uint32_t lines = 0;
    static std::uint64_t last = 0;
    if (lines >= 40) return;
    __try {
        const std::uintptr_t sora = Read<std::uintptr_t>(GameBase() + offsets::kListHead);
        if (!sora || sora == board) return;
        const std::uintptr_t boardOn = AttachedParentOf(board), soraOn = AttachedParentOf(sora);
        if (boardOn != sora && soraOn != board) return;
        const std::uintptr_t boardSet = Read<std::uintptr_t>(board + kActorMainSet);
        std::uintptr_t boardFile = 0;
        std::uint64_t size = 0;
        if (!boardSet || !FileHolding(boardSet, boardFile, size)) boardFile = 0;
        const auto whose = [&](std::uintptr_t p) {
            if (!p) return "none";
            return boardFile && p >= boardFile && p - boardFile < size ? "the board's" : "another file's";
        };
        const std::int32_t motion = Read<std::int32_t>(sora + kActorAnimId);
        const char* file = whose(Read<std::uintptr_t>(sora + kActorAnimSet));
        const char* second = whose(Read<std::uintptr_t>(sora + kActorExtraSet));
        const std::uint64_t now = (std::uint64_t(static_cast<std::uint32_t>(motion)) << 8) | (soraOn == board ? 1u : 0u) |
                                  (boardOn == sora ? 2u : 0u) | (std::uint64_t(file[0]) << 40) | (std::uint64_t(second[0]) << 48);
        if (now == last) return;
        last = now;
        ++lines;
        LogLine("skateboard: riding: board on our Sora %d (bone %u), our Sora on board %d (bone %u), Sora motion %d, "
                "motion file %s, second set %s", boardOn == sora ? 1 : 0, Read<std::uint32_t>(board + 0x6A4),
                soraOn == board ? 1 : 0, Read<std::uint32_t>(sora + 0x6A4), motion, file, second);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Called for every enemy-team actor the game updates: refreshes its entry, or starts a new one.
void TrackEnemyActor(std::uintptr_t actor) {
    for (int i = 0; i < g_ownCount; ++i) {
        OwnEnemy& known = g_own[i];
        if (known.bodyPtr != actor) continue;
        WireEntry now;
        const bool nowOk = WriteEntrySnapshot(now, actor, known.objectId, known.netKey, kKindFoe);
        if (MatchesEnemy(known, actor, now, nowOk)) {
            RefreshTracked(known, now, nowOk);
            return;
        }
        // The memory was reused by another enemy: drop the stale entry (swap in the last) and register the newcomer.
        if (g_actorReuseLogs++ < 20)
            LogLine("world: a new enemy %s (serial %u) took the memory of #%u %s (serial %u, HP %d); tracked as "
                "a new one", ModelNameForObjectId(ObjectIdOfActor(actor)), SpawnSerialOf(actor), known.netKey, ModelNameForObjectId(known.objectId), known.spawnSerial,
                known.snapOk ? known.snap.health : -1);
        CloseEnemyDesync(g_own[i]);
        g_own[i] = g_own[--g_ownCount];
        break;
    }
    if (g_ownCount == 64) return;
    // a ride's carpet or bike (ride_twin.cpp makes the others'), the pot on Pooh's head
    if (player_body::IsEachPlayersOwn(ObjectIdOfActor(actor), Read<std::uint8_t>(GameBase() + kNow), Read<std::uint8_t>(GameBase() + kNow + 1))) return;
    if (OwnEach(actor)) {
        BoardRideNote(actor, ObjectIdOfActor(actor));
        LogRide(actor);
        return;
    }
    StartTracking(actor);
}

// Forgets enemies that were not updated for more than 30 frames, unless nothing at all was updated this frame.
void TickEnemyAges() {
    if (g_updatesInFrame == 0) return;  // menu or pause: nothing ran, so nothing is gone
    for (int i = 0; i < g_ownCount;) {
        if (g_frameNo - g_own[i].lastSeenFrame <= 30) {
            ++i;
            continue;
        }
        CloseEnemyDesync(g_own[i]);
        g_own[i] = g_own[--g_ownCount];  // swap the last one in and look at this index again
    }
}

// ---- Friend side: the host's data as received ----
struct HostSample {
    std::uint32_t sentAtMs;
    WireEntry e;
    std::uint16_t heightQ;  // enemies: WireSpawnInfo::heightQ (0 = unknown)
    float animTime;         // enemies: WireSpawnInfo::animTime
    std::int32_t extraSet;  // enemies: WireSpawnInfo::extraSet
    std::int32_t clip;      // enemies: WireSpawnInfo::clip
};
constexpr int kSamples = 32;  // one a frame: they cover the longest playback delay (150 ms) up to 200 frames a second
struct HostEntity {
    std::uint8_t entryKind;
    std::uint16_t netKey;
    std::uint32_t objectId;
    std::uint16_t spawnSerial;  // enemies: serial of the spawn record (0 = none)
    float spawnPos[3];          // enemies
    entity_id::EntityNetId id;  // enemies: the host's identity for it (StoreSample; serial = the net key for origin 1)
    bool noBindChecked;         // enemies: LinkEnemyPairs worked out once what to do when nothing of ours binds to it
    HostSample ring[kSamples];      // newest last
    int entryTotal;
    std::uint32_t lastSeqNo;
    std::uint64_t firstSeenFrame;  // our frame number when it first arrived
    std::int32_t partHp[5];        // part HPs of a part boss as sent by the host (kPartHpMagic), -1 = none
    bool partHpKnown;
};
HostEntity g_hostView[64];
int g_hostViewCount = 0;
std::uint16_t g_hostViewRoom = 0xFFFF;
std::uint16_t g_hostViewInstance = 0xFFFF;
bool g_hostViewPaused = false;
std::uint32_t g_lastPacketAtMs = 0;
std::uint32_t g_lastPacketSeqNo = 0;       // newest host packet applied (0 = none yet)
std::uint32_t g_lastPacketSentMs = 0;  // that packet's host clock time (parity sampler)
std::uint32_t g_outOfOrderPackets = 0;
host_listing::Frames g_hostFrames;     // which frames of the host's came in whole: what they leave out is gone
std::uint32_t g_rejectedSamples = 0;

// Accepts finite positions within +-1,000,000 and a finite, small angle. The limit is that wide because the ship fight
// of the last world runs past z 115,000; a 100,000 cap froze its enemies on the friend's screen.
bool IsPlausibleEntry(const WireEntry& e) {
    for (const float coord : e.xyz) {
        if (!std::isfinite(coord) || std::fabs(coord) > 1000000.0f) return false;
    }
    return std::isfinite(e.yaw) && std::fabs(e.yaw) < 100.0f;
}

// The remote entity of this kind and net id, or nullptr.
HostEntity* LookupRemoteEntity(std::uint8_t entryKind, std::uint16_t netKey) {
    HostEntity* const end = g_hostView + g_hostViewCount;
    for (HostEntity* r = g_hostView; r != end; ++r) {
        if (r->entryKind == entryKind && r->netKey == netKey) return r;
    }
    return nullptr;
}

// The remote enemy with this identity (claims and part HPs name it that way), or nullptr.
HostEntity* LookupRemoteById(const entity_id::EntityNetId& id) {
    HostEntity* const end = g_hostView + g_hostViewCount;
    for (HostEntity* r = g_hostView; r != end; ++r) {
        if (r->entryKind == kKindFoe && entity_id::Same(r->id, id)) return r;
    }
    return nullptr;
}

// Friend: the host's records of what its factory or scripts made (kRxEntityMade), the newest 64 of the host's current
// room instance. NoBindAction MakeFromHostRecord reads them; HostWorldHostUnmatched makes the entity from one.
entity_id::EntityMadeMsg g_madeRecv[kEntityMadeCap];
int g_madeRecvCount = 0;
std::uint32_t g_madeRecvLogs = 0;

const entity_id::EntityMadeMsg* FindEntityMade(const entity_id::EntityNetId& id) {
    for (int i = 0; i < g_madeRecvCount; ++i) {
        if (entity_id::Same(g_madeRecv[i].id, id)) return &g_madeRecv[i];
    }
    return nullptr;
}

// The host still lists this enemy, and alive.
bool HostListsAlive(const entity_id::EntityNetId& id) {
    const HostEntity* host = LookupRemoteById(id);
    return host && (host->entryTotal == 0 || host->ring[host->entryTotal - 1].e.health != 0);
}

// The host moved to another room instance: its records of the old one are of no use.
void PruneEntityMade() {
    int kept = 0;
    for (int i = 0; i < g_madeRecvCount; ++i) {
        if (g_madeRecv[i].id.roomInstance == g_hostViewInstance) g_madeRecv[kept++] = g_madeRecv[i];
    }
    g_madeRecvCount = kept;
}

// "Warped": an entry from another motion bank that sits exactly at (0, 0, 0), i.e. a hidden Limit partner.
// During a Limit the host plays the partner's part from the Limit's own motion set and parks him at the origin while
// he warps in and out. He is attached to Sora then and drawn where his world matrix says; both senders send that
// place (SnapToDrawnPlace), so this only catches a partner whose matrix is at the origin too.
// Other attached actors are deliberately not covered, since for them the origin can be the true place: holding a
// copy there left it 1076 units from where it belonged.
bool IsWarpedToOrigin(const WireEntry& e) {
    const bool atOrigin = e.xyz[0] == 0.0f && e.xyz[1] == 0.0f && e.xyz[2] == 0.0f;
    return (e.flagBits & kEntForeignAnim) && atOrigin;
}

// For a IsWarpedToOrigin entry, swaps in the place the actor is really drawn at, taken from its world matrix (translation = floats
// 12-14). The other game's companion is not attached, so it needs that place and facing. When the matrix is at the
// origin too, the partner counts as hidden and the receiver keeps it where it was.
void SnapToDrawnPlace(WireEntry& e, std::uintptr_t a) {
    if (!IsWarpedToOrigin(e)) return;
    const float* matrix = reinterpret_cast<const float*>(a + kActorWorldMtx);
    std::memcpy(e.xyz, matrix + 12, sizeof(e.xyz));
    const float* facing = matrix + 8;  // row 2 is (-sin, 0, -cos) of the facing angle
    e.yaw = std::atan2(-facing[0], -facing[2]);
}

// True when the sample is not later than the playback time (sender clock, wrap-safe).
bool SampleReached(const HostSample& s, std::uint32_t target) {
    return static_cast<std::int32_t>(target - s.sentAtMs) >= 0;
}

// Pose of a remote entity at playback time `target`; false when it holds no samples. Before the oldest sample the
// oldest is used, after the newest the newest. Between two samples the position and the shortest-way angle are
// blended linearly, except that a IsWarpedToOrigin sample is never blended toward the origin: the other sample is used as it is.
bool WirePoseAt(const HostEntity& r, std::uint32_t target, WireEntry& out) {
    if (r.entryTotal == 0) return false;
    int at = r.entryTotal - 1;  // the newest sample that is not later than the target
    while (at >= 0 && !SampleReached(r.ring[at], target)) --at;
    if (at < 0) {
        out = r.ring[0].e;  // the target is older than every sample held
        return true;
    }
    if (at == r.entryTotal - 1) {
        out = r.ring[at].e;
        return true;
    }
    const WireEntry& from = r.ring[at].e;
    const WireEntry& to = r.ring[at + 1].e;
    if (IsWarpedToOrigin(from) || IsWarpedToOrigin(to)) {
        out = IsWarpedToOrigin(from) ? to : from;
        return true;
    }
    const std::uint32_t fromMs = r.ring[at].sentAtMs;
    const std::int32_t span = static_cast<std::int32_t>(r.ring[at + 1].sentAtMs - fromMs);
    float t = 1.0f;
    if (span > 0) t = static_cast<float>(static_cast<std::int32_t>(target - fromMs)) / span;
    t = std::clamp(t, 0.0f, 1.0f);
    out = from;
    for (int k = 0; k < 3; ++k) out.xyz[k] = from.xyz[k] + (to.xyz[k] - from.xyz[k]) * t;
    constexpr float kHalfTurnRadWs = 3.14159265f;
    const float turn = std::fmod(to.yaw - from.yaw + 3 * kHalfTurnRadWs, 2 * kHalfTurnRadWs) - kHalfTurnRadWs;
    out.yaw = from.yaw + turn * t;
    return true;
}

// The sample on screen at playback time `target` (never blended; the host sends one every frame): the newest one not
// later than the target, else the oldest, else nullptr. Used for the height scale and the motion clock.
const HostSample* HostSampleAt(const HostEntity& r, std::uint32_t target) {
    for (int i = r.entryTotal - 1; i >= 0; --i) {
        if (SampleReached(r.ring[i], target)) return &r.ring[i];
    }
    return r.entryTotal == 0 ? nullptr : &r.ring[0];
}
// Height scale carried by the sample on screen at `target`; 0 when there is none.
std::uint16_t ScaleAtTime(const HostEntity& r, std::uint32_t target) {
    const HostSample* shown = HostSampleAt(r, target);
    return shown ? shown->heightQ : 0;
}
std::uint32_t g_clockCorrections = 0;
std::uint32_t g_spawnClocksNotTaken = 0;  // spawn blocks whose motion clock was out of range
std::uint32_t g_spawnPointsNotTaken = 0;  // spawn blocks whose spawn point was out of range
constexpr std::uint64_t kAttachedGraceFrames = 30;  // frames to wait (see ApplyRemoteEnemyState)
std::uint32_t g_attachedHoldFrames = 0;             // frames a copy's position was held because of that wait
// Friend: the reaction motion of our own hit on a bound enemy plays at once instead of waiting for the host's game
// to stream its own. The host's same reaction is then adopted without a restart; when the host's game plays none, its
// current motion is put back after kOwnReactMs (time, not frames: a slow game or a late link must not cut the wait
// short; the host's reaction comes 0.1-0.3 s after ours).
constexpr std::uint64_t kOwnReactMs = 700;
std::uint32_t g_ownReactsLet = 0, g_ownReactsKept = 0, g_ownReactsDropped = 0, g_bossReactsLeft = 0;
bool g_bossReacts = true;  // KH2COOP_BOSS_REACT=0: a boss flinches only when the host's does

// ---- Friend side: mirrored allies ----
struct AllyMirror {
    std::uintptr_t bodyPtr;
    std::uint16_t netKey;
    int lastAnim;
    copy_clock::ClockState clock;
    int hovering = 0;  // frames in a row: the host's stands, ours still falls
    int landings = 0, sinceLanding = 0;  // LandWithHost: how often in a row, and how long ago
};
AllyMirror g_allyMirrors[2];
bool g_logHostCompanions = false;
std::uint32_t g_allyMirrorWrites = 0, g_allyDamageBlocked = 0;

// The party companion actor in friend slot 0 or 1; 0 once the game has removed the body (the slot keeps it a while longer).
std::uintptr_t FriendSlotActor(int slot) {
    const std::uintptr_t actor = Read<std::uintptr_t>(GameBase() + kFriend1Actor + 8 * slot);
    return IsGameActor(actor) && ally_mirror::BodyRemoved(Read<std::uint32_t>(actor + 0x120)) ? 0 : actor;
}

// The host's companion entry with this object id, or nullptr.
const HostEntity* HostCompanion(std::uint32_t objectId) {
    for (int i = 0; i < g_hostViewCount; ++i) {
        if (g_hostView[i].entryKind == kKindAlly && g_hostView[i].objectId == objectId) return &g_hostView[i];
    }
    return nullptr;
}

AllyMirror* AllyMirrorFor(std::uintptr_t actor) {
    if (actor == 0) return nullptr;
    for (AllyMirror& m : g_allyMirrors) {
        if (m.bodyPtr == actor) return &m;
    }
    return nullptr;
}

// While the friend's own Limit runs, the allies in its game belong to that game: the Limit moves the world's ally
// (for example Auron) next to the friend's Sora, so mirroring, the AI skip and the animation block all stay off until
// the Limit is over. The friend's hits still reach the host's enemies as claims. Without this the mirror fought the
// Limit and the ally disappeared from the friend's screen.
bool g_ownLimitActive = false;
bool g_partnerLimitOn = false;  // KH2COOP_PARTNER_LIMIT (see SendPartnerFrame)
// Allies that our running Limit uses for its partners' parts, indexed by party slot: one for most Limits, two for
// Trinity (Donald and Goofy).
std::uintptr_t g_limitPartners[2] = {};
std::uint32_t g_partnerPoseSent = 0;

void RefreshAllyMirrors() {
    const bool ownLimit = ProxyOurLimitActive();
    if (ownLimit != g_ownLimitActive) {
        LogLine("world: our own Limit %s: companions %s", ownLimit ? "started" : "ended",
            ownLimit ? "run locally until it ends" : "follow the host's again");
        if (!ownLimit && (g_limitPartners[0] || g_limitPartners[1]))
            LogLine("world: our Limit partners' poses sent to the host so far: %u", g_partnerPoseSent);
        g_ownLimitActive = ownLimit;
        if (!ownLimit) {
            // The first partner motion can arrive before the start was ever noticed, so forget them here.
            g_limitPartners[0] = 0;
            g_limitPartners[1] = 0;
        }
    }
    if (g_logHostCompanions && g_hostViewCount > 0) {
        g_logHostCompanions = false;
        char list[160];
        int len = 0, n = 0;
        list[0] = 0;
        for (int i = 0; i < g_hostViewCount && len < 120; ++i) {
            if (g_hostView[i].entryKind != kKindAlly) continue;
            ++n;
            len += std::snprintf(list + len, sizeof(list) - len, "%s(obj %u net %u)", n > 1 ? ", " : "",
                static_cast<unsigned>(g_hostView[i].objectId), static_cast<unsigned>(g_hostView[i].netKey));
        }
        LogLine("world: host companions in the view: %d %s", n, list);
    }
    const std::uint32_t packetAge = NetLinkNowMs() - g_lastPacketAtMs;
    const bool sameRoom = g_hostViewRoom == RoomKeyNow();
    static const bool gateLog = SettingInt("KH2COOP_ALLY_GATE_LOG", 0) == 1;
    static std::uint32_t lastGateLogMs = 0;
    const std::uint32_t nowMs = NetLinkNowMs();
    const bool logGate = gateLog && g_lastPacketAtMs != 0 && nowMs - lastGateLogMs >= 1000;
    if (logGate) lastGateLogMs = nowMs;
    for (int slot = 0; slot < 2; ++slot) {
        const std::uintptr_t actor = FriendSlotActor(slot);
        std::uintptr_t wanted = 0;
        std::uint16_t wantedNet = 0;
        const bool actorOk = IsGameActor(actor);
        // The twin lookup only when the four earlier terms pass (WhyNot order unchanged).
        const bool earlierOk = packetAge < ally_mirror::kPacketFreshMs && sameRoom && !ownLimit && actorOk;
        const HostEntity* twin = earlierOk ? HostCompanion(ObjectIdOfActor(actor)) : nullptr;
        const ally_mirror::GateInputs gate{packetAge, sameRoom, ownLimit, actorOk, twin != nullptr};
        if (logGate) {
            int twins = 0;
            for (int i = 0; i < g_hostViewCount; ++i) twins += g_hostView[i].entryKind == kKindAlly;
            LogLine("world: ally gate slot %d actor=%llx obj=%u why=%s age=%u hostRoom=%x ourRoom=%x twins=%d writes=%u", slot,
                static_cast<unsigned long long>(actor), actorOk ? static_cast<unsigned>(ObjectIdOfActor(actor)) : 0u,
                ally_mirror::WhyNot(gate), packetAge, static_cast<unsigned>(g_hostViewRoom), static_cast<unsigned>(RoomKeyNow()),
                twins, g_allyMirrorWrites);
        }
        if (ally_mirror::Wanted(gate)) {
            wanted = actor;
            wantedNet = twin->netKey;
        }
        AllyMirror& cur = g_allyMirrors[slot];
        if (wanted == cur.bodyPtr) continue;
        if (wanted)
            LogLine("world: mirroring our companion %s (slot %d) from the host's", ModelNameForObjectId(ObjectIdOfActor(wanted)), slot);
        else if (cur.bodyPtr)
            LogLine("world: companion in slot %d released (%u writes so far)", slot, g_allyMirrorWrites);
        cur = {wanted, wantedNet, -1};
    }
}

// Puts a companion into the other game's pose: position, facing and motion, plus HP when writeHp is set.
void ApplyWirePose(std::uintptr_t a, const WireEntry& e, int& lastAnim, bool writeHp, copy_clock::ClockState* clock = nullptr) {
    const std::uintptr_t entity = a + kActorBodyPtr;
    const bool otherBank = (e.flagBits & kEntForeignAnim) != 0;
    // A warp to the origin (see IsWarpedToOrigin) would hide the companion under the map, so during one the last position is
    // kept and the companion idles until the warp is over.
    if (!IsWarpedToOrigin(e)) std::memcpy(reinterpret_cast<void*>(entity + kBodyPos), e.xyz, sizeof(e.xyz));
    WriteHeading(a, e.yaw);
    const auto zero = [a](std::uintptr_t field, std::size_t bytes) {
        std::memset(reinterpret_cast<void*>(a + field), 0, bytes);
    };
    zero(kActorVelVec, 3 * sizeof(float));
    zero(kActorCarryLink, 3 * sizeof(float));
    zero(kActorAccelVec, 0x18);
    // Limit motion ids are not in the companion's own set, so a pose from the other bank idles.
    const std::uint32_t animId = otherBank ? 0 : e.animId;
    if (MoveEchoKeeps(a, otherBank, static_cast<int>(e.animId))) {
        // The other game named the motion file itself (motion_mirror.cpp); once that stops, force a fresh set.
        lastAnim = -1;
    } else if (clock && AllyMovesOn() && animId != 0xFFFFFFFF) {
        const int motion = static_cast<int>(animId);
        const float time = AllyClipTime(e.objectId, motion, NetLinkPlaybackSenderMs());
        if (!AllyMovesKeepMotion(a, motion, time, lastAnim, *clock)) ProxyFollowMotion(a, motion, time, lastAnim, *clock);
    } else if (static_cast<int>(animId) != lastAnim && animId != 0xFFFFFFFF) {
        ProxySetMotion(a, static_cast<int>(animId));
        lastAnim = static_cast<int>(animId);
    }
    if (!writeHp) return;
    // Not for a KO'd companion: companion_sync.cpp KOs and revives it the game's way from the host's status, which
    // arrives before this pose (the pose plays about 110 ms late); a write here put HP above 0 on the KO'd copy.
    if (Read<std::uint32_t>(a + 0x9B8) & 4) return;
    const std::uintptr_t stats = Read<std::uintptr_t>(a + kActorStatSheet);
    if (stats && e.health > 0 && Read<std::int32_t>(stats) != e.health) *reinterpret_cast<std::int32_t*>(stats) = e.health;
}

// Is this body jumping, falling or flying, by the game's own state for it?
bool InAirAction(std::uintptr_t a) {
    const std::uintptr_t action =
        reinterpret_cast<std::uintptr_t(__fastcall*)(std::uint32_t)>(GameBase() + kResolveHandleFn)(Read<std::uint32_t>(a + kActorAction));
    return action && (Read<std::uint32_t>(action + 0xC) & 1);
}

// The game lands a falling body when it sinks onto the floor; ours is put at the host's height every frame and may hang in
// its fall for good. An ability waits for the ground (exe+0x3CA550), so Goofy on a ledge did none for 14 s.
// Simba and other bodies the game itself holds as "in the air" fall again at once: after LANDINGS in a row they are landed only
// when an ability waits.
void LandWithHost(AllyMirror& m, bool hostStands) {
    constexpr int LANDINGS = 3, AGAIN = 30;  // frames since the last landing that make this one a repeat
    if (m.sinceLanding < AGAIN) ++m.sinceLanding;
    if (!hostStands || !InAirAction(m.bodyPtr)) {
        m.hovering = 0;
        if (m.sinceLanding == AGAIN) m.landings = 0;
        return;
    }
    if (++m.hovering < 3) return;
    if (m.landings >= LANDINGS && !AllyMovesWaits(m.bodyPtr)) {
        m.sinceLanding = 0;
        return;
    }
    reinterpret_cast<void(__fastcall*)(std::uintptr_t, int)>(GameBase() + offsets::kSetAction)(m.bodyPtr, 0);
    static unsigned landed = 0;
    if (landed++ < 40) LogLine("ally moves: our %X landed, the host's stands", ObjectIdOfActor(m.bodyPtr));
    m.hovering = 0;
    m.sinceLanding = 0;
    if (m.landings < LANDINGS) ++m.landings;
}

void ApplyAllyMirrorState(AllyMirror& m) {
    const HostEntity* host = LookupRemoteEntity(kKindAlly, m.netKey);
    WireEntry pose;
    if (host == nullptr || !WirePoseAt(*host, NetLinkPlaybackSenderMs(), pose)) return;
    // The companion's body against the host's entry, read BEFORE our write (afterwards they agree by
    // construction). A slot whose mirror is not live (ally_mirror::Wanted false) cannot be compared here: that case is
    // counted by the "world: ally gate" line, not by a desync line.
    {
        const int slot = static_cast<int>(&m - g_allyMirrors);
        char key[16];
        std::snprintf(key, sizeof key, "slot%d", slot);
        bool differs = false;
        float seen[3] = {0.0f, 0.0f, 0.0f};
        if (slot >= 0 && slot < 2 && IsGameActor(m.bodyPtr) && !IsWarpedToOrigin(pose)) {
            std::memcpy(seen, reinterpret_cast<const void*>(m.bodyPtr + kActorBodyPtr + kBodyPos), sizeof seen);
            const double dx = seen[0] - pose.xyz[0], dy = seen[1] - pose.xyz[1], dz = seen[2] - pose.xyz[2];
            differs = desync::Beyond(desync::Domain::Ally, std::sqrt(dx * dx + dy * dy + dz * dz), 0.0);
        }
        differs = differs && DesyncGateOpen(false);
        std::uint32_t age = 0;
        if (DesyncDiffers(desync::Domain::Ally, key, differs, DesyncRoomInstance(), age)) {
            char o[48], h[48];
            std::snprintf(o, sizeof o, "%.0f,%.0f,%.0f", seen[0], seen[1], seen[2]);
            std::snprintf(h, sizeof h, "%.0f,%.0f,%.0f", pose.xyz[0], pose.xyz[1], pose.xyz[2]);
            DesyncNote(desync::Domain::Ally, key, o, h, 0, age);
        }
    }
    ApplyWirePose(m.bodyPtr, pose, m.lastAnim, true, &m.clock);
    if (AllyMovesOn()) LandWithHost(m, !(pose.flagBits & kEntAirborne));
    ++g_allyMirrorWrites;
}

// ---- The friend's Limit partner shown in the host's game ----
// While the friend's own Limit runs, its game drives its allies itself (RefreshAllyMirrors) and the Limit casts one of
// them as the partner (two for Trinity). Without extra handling the host's game would keep that ally trailing the
// host's Sora while the friend's copy performs the Limit alone. So during its Limit the friend's game sends every
// partner's pose each frame (a "KH2W" packet carrying one ally entry), and the host's ally with the matching object
// id stops following our Sora: its AI and own animations are held, it adopts the friend's positions and the Limit
// animations motion_mirror.cpp plays on it, and it takes no damage, until the friend's packets stop (its Limit is
// over) or our own Limit needs that ally. KH2COOP_PARTNER_LIMIT=0 turns this off.
struct LentAlly {                   // host: our ally playing the friend's partner
    std::uintptr_t bodyPtr;
    std::uint32_t objectId;
    std::uint8_t linkPeer = 0xFF;   // avatar-link sender whose Limit partner this pose came from
    HostSample ring[kSamples];        // newest last (in the friend's clock)
    int entryTotal;
    std::uint32_t lastSeqNo, lastRecvMs, poseWrites;
    int lastAnim;
};
LentAlly g_lent[2];  // one per partner (Trinity has two)

LentAlly* LentAllyFor(std::uintptr_t actor) {
    if (actor == 0) return nullptr;
    for (LentAlly& b : g_lent) {
        if (b.bodyPtr == actor) return &b;
    }
    return nullptr;
}
std::uint32_t g_partnerDmgDrops = 0, g_lendRefusedLogs = 0;
constexpr std::uint32_t kLendTimeoutMs = 400;  // no packet for this long means the friend's Limit is over

// The party companion (slot 0 or 1) with this object id, or 0.
std::uintptr_t FindCompanionByObjectId(std::uint32_t objectId) {
    for (int slot = 0; slot < 2; ++slot) {
        const std::uintptr_t actor = FriendSlotActor(slot);
        if (IsGameActor(actor) && ObjectIdOfActor(actor) == objectId) return actor;
    }
    return 0;
}

// The party slot (0 or 1) this companion stands in, or -1.
int CompanionSlotIndex(std::uintptr_t actor) {
    if (!IsGameActor(actor)) return -1;  // SendPartnerFrame reads the actor next
    for (int slot = 0; slot < 2; ++slot) {
        if (FriendSlotActor(slot) == actor) return slot;
    }
    return -1;
}

bool OwnLimitInProgress() {
    if (ProxyOurLimitActive()) return true;
    return ProxyLimitCommand();
}

// Friend: sends one partner's pose in a one-entry "KH2W" packet; called every frame while our own Limit runs.
void SendPartnerFrame(std::uintptr_t partner) {
    const int slot = CompanionSlotIndex(partner);
    if (slot < 0) return;
    WireEntry pose;
    if (!WriteEntrySnapshot(pose, partner, ObjectIdOfActor(partner), static_cast<std::uint16_t>(slot + 1), kKindAlly)) return;
    SnapToDrawnPlace(pose, partner);
    WorldHeader head;
    head.tag = kWorldMagic;
    head.proto = kWorldProtoRev;
    head.buildNo = NetLinkBuild();
    head.seqNo = ++g_packetSeq;
    head.sentAtMs = NetLinkNowMs();
    head.worldId = Read<std::uint8_t>(GameBase() + kNow);
    head.roomId = Read<std::uint8_t>(GameBase() + kNow + 1);
    head.entryTotal = 1;
    head.allyCount = 1;
    head.roomInst = g_roomInstance;
    head.flagBits = 0;
    head.partIdx = kFinalPartFlag;
    char packet[sizeof(WorldHeader) + sizeof(WireEntry)];
    std::memcpy(packet, &head, sizeof(head));
    std::memcpy(packet + sizeof(WorldHeader), &pose, sizeof(pose));
    NetLinkSendRaw(packet, static_cast<int>(sizeof(packet)));
    ++g_partnerPoseSent;
}

void ReturnLentAlly(LentAlly& b, const char* whyText) {
    if (!b.bodyPtr) return;
    LogLine("world: our companion %s is back with our Sora (%s; %u pose writes)", ModelNameForObjectId(b.objectId), whyText, b.poseWrites);
    b = LentAlly{};
}

void ReturnAllLentAllies(const char* whyText) {
    for (LentAlly& b : g_lent) ReturnLentAlly(b, whyText);
}

// Host: chooses the borrow that carries this peer's partner: the peer's own, else a free one. Returns nullptr when
// the pose must not be shown (another live peer owns that companion, or both borrows are taken).
LentAlly* PickBorrow(unsigned linkPeer, const WireEntry& e, std::uint32_t now) {
    LentAlly* chosen = nullptr;
    for (LentAlly& held : g_lent) {
        if (!held.bodyPtr || held.objectId != e.objectId) continue;
        if (held.linkPeer == linkPeer) {
            chosen = &held;
            break;
        }
        if (NetLinkPlayerCount() > 2 && now - held.lastRecvMs <= kLendTimeoutMs) {
            // A live borrow has exactly one visual owner; its companion is never taken over.
            if (g_lendRefusedLogs++ < 5)
                LogLine("world: player %u's Limit partner %s not shown: player %u currently owns that companion",
                    linkPeer, ModelNameForObjectId(e.objectId), held.linkPeer);
            return nullptr;
        }
        ReturnLentAlly(held, "the owner's Limit partner went stale");
    }
    if (!chosen) {
        for (LentAlly& spare : g_lent) {
            if (!spare.bodyPtr) {
                chosen = &spare;
                break;
            }
        }
    }
    if (!chosen && NetLinkPlayerCount() > 2) {
        if (g_lendRefusedLogs++ < 5)
            LogLine("world: player %u's Limit partner %s not shown: both host companion slots are already borrowed", linkPeer,
                ModelNameForObjectId(e.objectId));
        return nullptr;
    }
    return chosen ? chosen : &g_lent[0];  // with two players the first borrow is always the one
}

// Appends a pose to the borrow's history (newest last, at most 8 samples).
void StoreBorrowSample(LentAlly& b, const WorldHeader& h, const WireEntry& e) {
    if (b.entryTotal == kSamples) {
        std::memmove(&b.ring[0], &b.ring[1], (kSamples - 1) * sizeof(HostSample));
        --b.entryTotal;
    }
    HostSample sample{};
    sample.sentAtMs = h.sentAtMs;
    sample.e = e;
    b.ring[b.entryTotal++] = sample;
    b.lastSeqNo = h.seqNo;
}

// Host: handles a partner packet from the friend.
void OnPartnerDatagram(const WorldHeader& h, const WireEntry& e) {
    if (!g_partnerLimitOn || !IsPlausibleEntry(e)) return;
    const unsigned linkPeer = NetLinkReceivePlayerId();
    if (linkPeer >= NetLinkPlayerCount() || linkPeer == NetLinkPlayerId()) return;
    if (static_cast<std::uint16_t>(h.worldId << 8 | h.roomId) != RoomKeyNow()) return;
    if (OwnLimitInProgress()) {
        // Our own Limit has first claim on the companion.
        if (g_lendRefusedLogs++ < 5)
            LogLine("world: the friend's Limit partner %s not shown: our own Limit runs", ModelNameForObjectId(e.objectId));
        ReturnAllLentAllies("our own Limit started");
        return;
    }
    const std::uintptr_t companion = FindCompanionByObjectId(e.objectId);
    if (!companion) {
        if (g_lendRefusedLogs++ < 5)
            LogLine("world: the friend's Limit partner %s not shown: no companion with that id here", ModelNameForObjectId(e.objectId));
        return;
    }
    const std::uint32_t now = NetLinkNowMs();
    LentAlly* target = PickBorrow(linkPeer, e, now);
    if (!target) return;
    if (companion != target->bodyPtr) {
        ReturnLentAlly(*target, "another partner");
        target->bodyPtr = companion;
        target->objectId = e.objectId;
        target->linkPeer = static_cast<std::uint8_t>(linkPeer);
        target->lastAnim = -1;
        LogLine("world: our companion %s plays the friend's Limit partner (its own AI held until the friend's Limit ends)",
            ModelNameForObjectId(e.objectId));
    }
    target->lastRecvMs = now;
    if (target->entryTotal && h.seqNo <= target->lastSeqNo) return;  // arrived out of order
    StoreBorrowSample(*target, h, e);
}

// Why a borrow has to end now, or nullptr while it may go on.
const char* BorrowEndReason(const LentAlly& b) {
    if (NetLinkNowMs() - b.lastRecvMs > kLendTimeoutMs) return "the friend's Limit ended";
    if (OwnLimitInProgress()) return "our own Limit started";
    if (FindCompanionByObjectId(b.objectId) != b.bodyPtr) return "it left our party slots";
    return nullptr;
}

void RefreshLentAllies() {
    for (LentAlly& b : g_lent) {
        if (!b.bodyPtr) continue;
        if (const char* whyText = BorrowEndReason(b)) ReturnLentAlly(b, whyText);
    }
}

void ApplyLentAllyState(LentAlly& b) {
    // The borrow's samples go into a Remote so WirePoseAt can pick the pose for the playback clock.
    HostEntity shown{};
    shown.entryTotal = b.entryTotal;
    std::memcpy(shown.ring, b.ring, sizeof(shown.ring));
    WireEntry pose;
    if (!WirePoseAt(shown, NetLinkPlaybackSenderMsOf(b.linkPeer), pose)) return;
    ApplyWirePose(b.bodyPtr, pose, b.lastAnim, false);
    ++b.poseWrites;
}

// ---- Friend side: enemy mirroring ----
constexpr std::uint32_t kHitClaimMagic = 0x4532484B;  // "KH2E"
#pragma pack(push, 1)
struct HitClaim {
    std::uint32_t tag;
    std::uint16_t proto;
    std::uint32_t buildNo;
    std::uint32_t claimSerial;
    std::uint16_t roomPacked;
    entity_id::EntityNetId target;  // the host enemy hit: the friend's boundId (its roomInstance is the host's load the binding belongs to)
    std::int32_t dmg, reaction;
    std::int32_t statIdx;  // 0 = HP; 1..kPartSlotCount = a boss part (its sheet entry), see kPartHpMagic
    HitDetails details;    // the attack itself, so the host can make it land when the copy's swing misses (hit_land.cpp)
};
static_assert(sizeof(HitClaim) == 53, "the host refuses any other size");
// Boss parts. The ship-fight dragon B_EX330 (TWTNW eh22) keeps one HP pool per part in its stat sheet: entry 0 is the
// body (2000), entries 1 to 5 are the tail (600), the two cannons (1200 each) and the two wings (1000 each).
// trap_sheet_hp reads entry n at sheet + 12 * n (exe+0x431030), and the boss script breaks a part at 1 HP and carries
// on. The game damages a part through the stat change on that entry (exe+0x3D2EB0(actor, -damage, part, react)). The
// stat hook first handled entry 0 only, so hits on a part counted in the friend's own game and the host's parts never
// reached it. Now a friend's hit on a part of a bound enemy is claimed together with the part index, and the host
// sends its bosses' part HPs ("KH2h", below) so the friend's part bar follows.
constexpr int kPartSlotCount = 5;
constexpr std::uint32_t kPartHpMagic = 0x6832484B;  // "KH2h"
struct PartHpHeader {
    std::uint32_t tag;
    std::uint32_t buildNo;
    std::uint16_t roomPacked;
    std::uint16_t roomInst;
    std::uint8_t entryTotal;
    std::uint8_t pad[3];
};
struct PartHpItem {
    entity_id::EntityNetId id;
    std::int32_t health[kPartSlotCount];  // -1 = no such part (its max is 0)
};
#pragma pack(pop)
static_assert(sizeof(PartHpItem) == 28, "parts item layout");
std::uint32_t g_partHpClaimsApplied = 0, g_partHpClaimsSent = 0, g_partHpPacketsSent = 0, g_partHpWritten = 0;
// Friend: actors that spawn_sync.cpp created for a host object that had nothing of ours to bind to (see HostWorldMadeFor).
struct SpawnedFor {
    std::uintptr_t bodyPtr;
    entity_id::EntityNetId id;  // the host object (origin 1) it was made for
    std::uint32_t epochTag;
    bool toldLoose;  // OursStandsLoose has logged it
};
SpawnedFor g_spawnedFor[32] = {};
int g_spawnedForNext = 0;
entity_id::MadeKinds g_madeKinds;  // friend: for which kinds one of our own takes the place of the host's

// Friend: an object the host's game made was tied to one of ours. Did we build it, or did our own game make it?
void NoteOwnTied(const HostEntity& host, const OwnEnemy& ours) {
    if (host.spawnSerial || ours.spawnSerial || host.id.origin != 1) return;
    for (const SpawnedFor& made : g_spawnedFor)
        if (made.bodyPtr == ours.bodyPtr && made.epochTag == g_roomEpoch) return;
    if (g_madeKinds.OwnTied(ours.objectId))
        LogLine("world: our own game makes %s (object 0x%X) for the host's: they wait for ours first", ModelNameForObjectId(ours.objectId),
                ours.objectId);
}

// Whether this actor of ours was created for that host object, for as long as the object is alive in the host's game.
// Once it is gone the actor is free for the next host object of its kind; if it stayed tied to the dead one it
// would sit parked and, counted as taken, keep later objects of that kind from ever being created.
bool MadeForHost(std::uintptr_t actor, const HostEntity& host) {
    for (const SpawnedFor& made : g_spawnedFor) {
        if (made.bodyPtr != actor || made.epochTag != g_roomEpoch) continue;
        if (!entity_id::Same(made.id, host.id)) return false;
        return host.entryTotal != 0 && host.ring[host.entryTotal - 1].e.health != 0;
    }
    return false;
}

std::uint32_t g_nextClaimId = 0;
std::uint32_t g_claimTotalSent = 0, g_ownDmgDrops = 0, g_bindTotal = 0, g_killTotal = 0, g_parkTotal = 0, g_quietRemovals = 0;
std::uint64_t g_hostNoEnemiesSince = 0;

OwnEnemy* OwnEnemyFor(std::uintptr_t actor) {
    OwnEnemy* const end = g_own + g_ownCount;
    for (OwnEnemy* le = g_own; le != end; ++le) {
        if (le->bodyPtr == actor) return le;
    }
    return nullptr;
}
std::uint32_t g_hostTargetLogs = 0;

bool IsHostDataFresh() {
    if (NetLinkNowMs() - g_lastPacketAtMs >= 1000) return false;
    return g_hostViewRoom == RoomKeyNow();
}

// Friend: enemies and field objects that are copies of the host's from the moment they exist (one brain only). They
// come either from a script of one of our bound enemies (the Twin Lords' threads create their fire and ice objects in
// both games, and ours bind to the host's) or from spawn_sync.cpp creating one for a host object. Their brain is off
// from the start so they never run their own script: otherwise, in the single frame before the bind, each fire object
// of ours would start its own fire floor, hitbox and thread, and nothing would end those; they would also keep the
// game from ever removing the object (its removal test, exe+0x3DAC30, needs no script threads and no effect records).
// After the bind it behaves like any bound enemy; if nothing of the host's binds to it within 1 s, its brain turns on,
// as for our other enemies without a match.
struct SpawnedCopy {
    std::uintptr_t bodyPtr;
    std::uint32_t objectId;
    std::uint64_t bornFrame;
    const char* whyText;
};
SpawnedCopy g_spawnedCopies[32] = {};
int g_spawnedCopiesNext = 0;
std::uint32_t g_spawnedCopyTotal = 0, g_spawnedCopyLate = 0;
constexpr std::uint64_t kSpawnedCopyWait = 60;  // frames

// Records an actor as a copy born from the host's object. Kept in a ring of 32, one entry per actor.
void RegisterNewlyBorn(std::uintptr_t actor, const char* whyText) {
    const std::uint32_t objectId = ObjectIdOfActor(actor);
    if (!objectId) return;
    const SpawnedCopy made = {actor, objectId, g_frameNo, whyText};
    ++g_spawnedCopyTotal;
    for (SpawnedCopy& slot : g_spawnedCopies) {
        if (slot.bodyPtr == actor) {
            slot = made;  // the same memory was made again
            return;
        }
    }
    g_spawnedCopies[g_spawnedCopiesNext++ % 32] = made;
}

void KillOwnEnemy(OwnEnemy& le, const char* whyText, bool death);

// True while the actor's brain should wait: it was born as a copy (an enemy or a field object), nothing is bound to
// it yet, and the wait has not run out.
bool IsStillSpawning(std::uintptr_t actor) {
    if (!actor) return false;
    for (SpawnedCopy& entry : g_spawnedCopies) {
        if (entry.bodyPtr != actor) continue;
        const bool stillIt = ObjectIdOfActor(actor) == entry.objectId && HostWorldRuns(actor);
        if (!stillIt) {
            entry = {};  // the memory now holds something else
            return false;
        }
        if (g_frameNo - entry.bornFrame <= kSpawnedCopyWait) return true;
        // The Lingering Will's shot (B_EX430): our copy of him plays the move and fires one too, besides the one that stands for
        // the host's. Its brain flies it at our Sora from the place under the floor where it was put away.
        OwnEnemy* spare = entry.objectId == entity_id::kWillShot ? OwnEnemyFor(actor) : nullptr;
        if (spare && !spare->boundNet) {
            if (!spare->killDone && !spare->killQueued) KillOwnEnemy(*spare, "extra; the host's shot has a copy of its own", false);
            return true;
        }
        if (++g_spawnedCopyLate <= 20)
            LogLine("world: our %s (%s) has nothing of the host's bound to it after 1 s: its brain turns on",
                ModelNameForObjectId(entry.objectId), entry.whyText);
        entry = {};
        return false;
    }
    return false;
}

// Friend: true for a bound enemy that is running its own brain for the moment (shared_move.cpp for a boss move that
// both games play; reaction_sync.cpp for our own press of a field object's reaction command).
// Friend: bound enemies that are only drawn while their own brain runs, so it runs here, but where they are and how they
// face is still the host's (written after every update, ApplyRemoteEnemyState). The Bug-Out job's bees (F_PO090_TT,
// 02/07 program 101): with their brain off they stay invisible in a friend's game (their AI object and script thread
// never start there); with the brain on and nothing else they fly their own way. Their own motions play (the brain picks
// them); their HP, hits and kills stay the host's as for any bound enemy.
bool BrainRunsPlaceFollows(std::uintptr_t actor) {
    if (!g_enabled || g_isHost || !actor) return false;
    OwnEnemy* le = OwnEnemyFor(actor);
    if (!le || !le->boundNet || le->killDone || le->parkedAway || le->quietGone) return false;
    static const char* const kModels[] = {"F_PO090_TT"};
    const char* model = ModelNameForObjectId(le->objectId);
    for (const char* m : kModels)
        if (model && std::strcmp(model, m) == 0) {
            if (!le->ownBrainLogged) {
                le->ownBrainLogged = true;
                if (g_ownBrainLogs++ < 20)
                    LogLine("world: ours#%u %s runs its own brain (it is drawn by it); its place stays the host's", le->netKey,
                        model);
            }
            return true;
        }
    return false;
}

bool OwnsBrainOf(std::uintptr_t actor) {
    if (BossMoveShareOwnBrain(actor)) return true;
    return CommandShareOwnBrain(actor);
}

// An enemy the game is removing or has already freed. Bit 28 of +0x120 is set by the shutdown start (exe+0x3B4700)
// when the game begins to take an actor away; bit 6 of +0x9B8 is set by the actor free (exe+0x3B4E80) after it ran;
// freed memory holds the fill pattern 0xEFACCAFE. Its scripts are on their way out in that state: the script label lookup
// (exe+0x3CA700) walks a label table that no longer exists (the owner's script thread holds it at +0x110), and a friend's
// kill claim reaching an enemy in this state would crash there (exe+0x3CA743). So no HP change and no kill is applied to
// such an enemy.
constexpr std::uint32_t kShutdownFlagBits = kh2coop::grab_orphan::kShutdownFlagBits;  // +0x120: the game is taking it away
constexpr std::uint32_t kActorFreedBit = kh2coop::grab_orphan::kActorFreedBit;      // +0x9B8: the actor free ran
constexpr std::uint32_t kFreedFill = kh2coop::grab_orphan::kFreedFill;              // what freed memory is filled with
// (the bit tests live in grab_orphan_rules.hpp: ActorBeingRemoved)
bool BeingRemoved(std::uintptr_t actor) {
    __try {
        std::uint32_t f120 = Read<std::uint32_t>(actor + 0x120), f9b8 = Read<std::uint32_t>(actor + kActorFadeBits);
        return kh2coop::grab_orphan::ActorBeingRemoved(f120, f9b8);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true;  // unreadable: not something to hit
    }
}
std::uint32_t g_removedClaimLogs = 0, g_removedClaimsDropped = 0, g_removedKillLogs = 0;

// A kill is only queued here. It is carried out inside the enemy's own update (HostWorldAfterUpdate), which runs only
// while our game is live: a kill applied from the frame hook while the friend's game sat in the combat pause crashed the
// game's task list once the pause closed (freed node 0xEFACCAFE, exe+0x14F6B8).
// death = the host's enemy died, so ours dies as well (EXP, drops). Otherwise ours is merely removed the way the game
// removes a faded-out enemy; enemies that sank away on the host used to pay the friend EXP and drops every time.
void KillOwnEnemy(OwnEnemy& le, const char* whyText, bool death) {
    if (le.killDone || le.killQueued != nullptr) return;
    le.killQueued = whyText;
    le.killAsDeath = death;
}

// Marks an enemy as removed without a death: hits on it are dropped until the game disposes of it.
void MarkVanished(OwnEnemy& le) {
    le.quietGone = true;
    le.quietFrame = g_frameNo;
}

void ApplyDeferredKill(OwnEnemy& le) {
    const char* reason = le.killQueued;
    le.killQueued = nullptr;
    if (le.killDone) return;
    le.killDone = true;
    // If the game is already removing the actor (or has freed it), its scripts are going away, so neither the death
    // path (a label lookup in its script) nor the fade write may touch it. Only record it; a removed enemy keeps its
    // brain off.
    if (BeingRemoved(le.bodyPtr)) {
        if (!le.killAsDeath) MarkVanished(le);
        if (g_removedKillLogs++ < 20)
            LogLine("world: ours#%u %s is already being removed by the game: the kill (%s) is not applied", le.netKey,
                ModelNameForObjectId(le.objectId), reason);
        return;
    }
    if (le.killAsDeath) {
        const int health = Hp(le.bodyPtr);
        if (health > 0) ProxyApplyHp(le.bodyPtr, -health, 0);  // the game's own death: animation, EXP, drops
        ++g_killTotal;
        LogLine("world: ours#%u %s killed (%s)", le.netKey, ModelNameForObjectId(le.objectId), reason);
        return;
    }
    float* fade = reinterpret_cast<float*>(le.bodyPtr + kActorFadeState);
    fade[0] = 0.0f;  // fully faded out
    fade[1] = 0.0f;  // no fade in progress
    *reinterpret_cast<std::uint32_t*>(le.bodyPtr + kActorFadeBits) |= kFadeFinishedBit;
    MarkVanished(le);
    ++g_quietRemovals;
    LogLine("world: ours#%u %s removed without a death (%s): no EXP, no drops", le.netKey, ModelNameForObjectId(le.objectId), reason);
}

// Some removed enemies are never taken away by the game (the Land of Dragons swarm): their own script keeps running,
// so the game's shutdown start never comes and they keep their weight in the actor factory's budget, leaving the
// friend's game no room for the host's enemies.
// 1.5 s after the removal, if the enemy is still updated and the game has not started taking it away (+0x120 bit 28),
// we call that start ourselves: exe+0x3B4700 stops its scripts and motion, returns the weight and sets bit 28, and
// the game disposes of it afterwards.
constexpr std::uintptr_t kShutdownStart = ::kh2coop::offsets::kShutdownStart;
constexpr std::uint8_t kShutdownStartSig[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x8B, 0x81, 0x20, 0x01, 0x00, 0x00};
constexpr std::uint64_t kShutdownGraceFrames = 90;        // frames after our removal
constexpr std::uint64_t kShutdownGracePressed = 6;        // the same while the budget is nearly spent
constexpr std::uintptr_t kBudgetUsed = ::kh2coop::offsets::kBudgetUsed;  // float: how much of the actor factory's budget is in use
constexpr std::uintptr_t kBudgetLimitAddr = 0x2A0F7DC;  // float: the factory's budget (65 in the Land of Dragons swarm)

// The actor factory's budget is nearly spent: in a swarm the friend's game fails to make most of the host's
// enemies while removed copies keep their weight for 1.5 s and parked copies keep it until the host has no enemies
// at all, which never happens in a swarm. While at least 80% of it is used, removed copies are shut down after a few
// frames and parked copies with no host match go after a second.
bool BudgetUnderPressure() {
    float used = 0.0f, limit = 0.0f;
    __try {
        used = *reinterpret_cast<const volatile float*>(GameBase() + kBudgetUsed);
        limit = *reinterpret_cast<const volatile float*>(GameBase() + kBudgetLimitAddr);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return limit > 0.0f && used >= 0.8f * limit;
}
std::uint32_t g_shutdownCalls = 0;
std::uint32_t g_pressureRemovals = 0;  // parked copies removed early for the budget
bool g_shutdownReady = false;
bool g_shutdownWanted = false;  // FINISH_REMOVAL on and the game's bytes match (read in Init); g_shutdownReady = friend only

// Calls the game's own shutdown start on an enemy we removed but the game keeps updating after a grace period.
void CompleteEnemyRemoval(OwnEnemy& le) {
    if (!g_shutdownReady) return;
    if (!le.quietGone || le.shutdownRan) return;
    // A second start is harmless: exe+0x3B4700 only sets bit 28 again when it is already set.
    const bool graceOver =
        g_frameNo - le.quietFrame >= (BudgetUnderPressure() ? kShutdownGracePressed : kShutdownGraceFrames);
    if (!graceOver) return;
    le.shutdownRan = true;
    const std::uintptr_t actor = le.bodyPtr;
    if ((Read<std::uint32_t>(actor + 0x120) & kShutdownFlagBits) != 0) return;  // the game is already taking it away
    const float budgetBefore = Read<float>(GameBase() + kBudgetUsed);
    const std::uint32_t scriptThreads = Read<std::uint32_t>(actor + 0x5B8);
    __try {
        auto startShutdown = reinterpret_cast<void(__fastcall*)(std::uintptr_t)>(GameBase() + kShutdownStart);
        startShutdown(actor);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_shutdownReady = false;
        g_shutdownWanted = false;
        LogLine("world: the game's shutdown start on ours#%u %s failed (exception): off for this session", le.netKey,
            ModelNameForObjectId(le.objectId));
        return;
    }
    if (++g_shutdownCalls > 30) return;
    LogLine("world: ours#%u %s still here %llu frames after its removal (script threads %u): the game's shutdown start "
        "(exe+0x3B4700), budget used %.0f -> %.0f", le.netKey, ModelNameForObjectId(le.objectId),
        static_cast<unsigned long long>(g_frameNo - le.quietFrame), scriptThreads, budgetBefore,
        Read<float>(GameBase() + kBudgetUsed));
}

void FollowHostExtraSet(OwnEnemy& le, const HostSample* shown);

// Lets go of every binding to the host's enemies; each copy gets a fresh grace period.
void UnbindEveryEnemy(const char* whyText) {
    int dropped = 0;
    for (int i = 0; i < g_ownCount; ++i) {
        OwnEnemy& copy = g_own[i];
        if (copy.boundNet && !copy.killDone) ++dropped;
        CloseEnemyDesync(copy);
        // Our own AI runs it now: it must not look up motions in the set the host's gave it.
        if (!copy.killDone && IsGameActor(copy.bodyPtr) && !BeingRemoved(copy.bodyPtr)) FollowHostExtraSet(copy, nullptr);
        // A parked copy is held below the room: put it back, or it lives on down there where nobody can reach it.
        if (copy.parkedAway && !copy.killDone && IsGameActor(copy.bodyPtr) && !BeingRemoved(copy.bodyPtr))
            std::memcpy(reinterpret_cast<void*>(copy.bodyPtr + kActorBodyPtr + kBodyPos), copy.spawnPos, sizeof(copy.spawnPos));
        copy.boundNet = 0;
        copy.boundId = {};
        copy.parkedAway = false;
        copy.firstSeenFrame = g_frameNo;
    }
    CloseAllEnemySetDesync();
    if (dropped) LogLine("world: %d enemies unbound (%s)", dropped, whyText);
}

// A host enemy with no HP: copies made for it stay unbound (logged a few times).
void NoteDeadHostEnemy(const HostEntity& host, int hostHp) {
    static int noted = 0;
    for (int k = 0; k < g_ownCount && noted < 20; ++k) {
        const OwnEnemy& made = g_own[k];
        if (!MadeForHost(made.bodyPtr, host) || made.boundNet) continue;
        ++noted;
        LogLine("world: host#%u %s has HP %d: ours#%u made for it not bound", host.netKey, ModelNameForObjectId(host.objectId), hostHp,
            made.netKey);
    }
}

// Index of the live copy already bound to this host enemy, or -1.
int BoundCopyIndex(const HostEntity& host) {
    for (int k = 0; k < g_ownCount; ++k) {
        if (g_own[k].boundNet == host.netKey && !g_own[k].killDone) return k;
    }
    return -1;
}

// Other copies made for a host enemy that already has its owner stay unbound (logged a few times).
void NoteAlreadyBound(const HostEntity& host, int owner) {
    static int noted = 0;
    for (int k = 0; k < g_ownCount && noted < 20; ++k) {
        const OwnEnemy& made = g_own[k];
        if (!MadeForHost(made.bodyPtr, host) || made.boundNet || k == owner) continue;
        ++noted;
        LogLine("world: host#%u %s already bound to ours#%u (killed %d), so ours#%u made for it stays unbound",
            host.netKey, ModelNameForObjectId(host.objectId), g_own[owner].netKey, g_own[owner].killDone, made.netKey);
    }
}

// A copy the game is already removing (bit 28 of +0x120 ...) must not take a host enemy, or that enemy stays invisible
// on a dead copy. A host enemy left without a candidate falls to NoteUnboundMadeCopy / the factory, which makes a
// living copy.
// KH2COOP_BIND_SKIP_DYING: 1 (default) skip such copies, 0 off.
std::uint32_t g_dyingSkipLogs = 0, g_dyingSkips = 0;
bool ReadRemovalBits(std::uintptr_t body, std::uint32_t& f120, std::uint32_t& f9b8) {
    __try {
        f120 = Read<std::uint32_t>(body + 0x120);
        f9b8 = Read<std::uint32_t>(body + kActorFadeBits);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        f120 = kFreedFill;  // unreadable counts as being removed (as BeingRemoved does)
        return false;
    }
}
bool CopyIsBindable(const OwnEnemy& c) {
    const bool skipOn = SessionSettingInt("KH2COOP_BIND_SKIP_DYING", 1) != 0;
    if (!skipOn) return !c.killDone;
    std::uint32_t f120 = 0, f9b8 = 0;
    const bool readable = ReadRemovalBits(c.bodyPtr, f120, f9b8);
    if (kh2coop::grab_orphan::CopyCanBeBound(f120, f9b8, c.killDone)) return true;
    if (!c.killDone) {
        ++g_dyingSkips;
        static std::uint16_t loggedNet[24];
        bool seen = false;
        for (std::uint32_t k = 0; k < g_dyingSkipLogs && k < 24; ++k) seen = seen || loggedNet[k] == c.netKey;
        if (!seen && g_dyingSkipLogs < 24) {
            loggedNet[g_dyingSkipLogs++] = c.netKey;
            LogLine("world: ours#%u %s is being removed by the game (f120 %08X f9b8 %04X%s): not bound to a host enemy "
                "(skipped %u times)", c.netKey, ModelNameForObjectId(c.objectId), f120, f9b8,
                readable ? "" : ", unreadable", g_dyingSkips);
        }
    }
    return false;
}

// A rider (story_helper::RidesItsMaker) on a body of ours that is tied to the host's.
bool RidesBoundBody(const OwnEnemy& c) {
    if (!story_helper::RidesItsMaker(c.objectId)) return false;
    const std::uintptr_t under = AttachedParentOf(c.bodyPtr);
    for (int k = 0; under && k < g_ownCount; ++k)
        if (g_own[k].bodyPtr == under) return g_own[k].boundNet != 0;
    return false;
}

// The free local copy for a host enemy, or -1 (entity_id::PickCopy).
int PickCopyFor(const HostEntity& host) {
    return entity_id::PickCopy(
        host.id, host.objectId, g_ownCount,
        [&host](int k) {
            const OwnEnemy& c = g_own[k];
            return entity_id::Copy{c.objectId, c.spawnSerial, c.groupEntry, c.boundNet != 0 || c.killDone, MadeForHost(c.bodyPtr, host),
                                   RidesBoundBody(c)};
        },
        [](int k) { return CopyIsBindable(g_own[k]); });
}

// The host respawned this enemy and lists the old one still: only the newest listing may take a copy of ours.
bool HasNewerListing(const HostEntity& host) {
    for (int i = 0; i < g_hostViewCount; ++i) {
        const HostEntity& other = g_hostView[i];
        if (other.entryKind == kKindFoe && entity_id::Superseded(host.id, host.lastSeqNo, other.id, other.lastSeqNo)) return true;
    }
    return false;
}

// A host enemy nothing could be bound to although we made a copy for it: log it once per host enemy (32 at most).
void NoteUnboundMadeCopy(const HostEntity& host, int hostHp) {
    static std::uint16_t reportedIds[32];
    static int reportedTotal = 0;
    if (reportedTotal >= 32) return;
    for (int k = 0; k < reportedTotal; ++k) {
        if (reportedIds[k] == host.netKey) return;
    }
    bool anyMade = false;
    for (int k = 0; k < g_ownCount && !anyMade; ++k) anyMade = MadeForHost(g_own[k].bodyPtr, host);
    if (!anyMade) return;
    reportedIds[reportedTotal++] = host.netKey;
    for (int k = 0; k < g_ownCount; ++k) {
        const OwnEnemy& made = g_own[k];
        if (!MadeForHost(made.bodyPtr, host)) continue;
        LogLine("world: host#%u %s (HP %d) not bound to ours#%u made for it: bound %u, killed %d, object "
            "0x%X / 0x%X", host.netKey, ModelNameForObjectId(host.objectId), hostHp, made.netKey, made.boundNet, made.killDone, made.objectId,
            host.objectId);
    }
}

// A copy whose host enemy vanished or died goes with it.
void KillOrphanedCopies() {
    for (int k = 0; k < g_ownCount; ++k) {
        OwnEnemy& copy = g_own[k];
        if (!copy.boundNet || copy.killDone) continue;
        HostEntity* host = LookupRemoteEntity(kKindFoe, copy.boundNet);
        if (!host || host->entryTotal == 0) {
            KillOwnEnemy(copy, "the host's enemy is gone", false);
        } else if (host->ring[host->entryTotal - 1].e.health == 0) {
            KillOwnEnemy(copy, "the host's enemy died", true);
        }
    }
}

// Enemies with no host counterpart are hidden at once; they are only killed after the host has had none for a while.
void ParkLooseEnemies(int hostEnemies) {
    if (hostEnemies) {
        g_hostNoEnemiesSince = 0;
    } else if (!g_hostNoEnemiesSince) {
        g_hostNoEnemiesSince = g_frameNo;
    }
    for (int k = 0; k < g_ownCount; ++k) {
        OwnEnemy& loose = g_own[k];
        if (loose.boundNet || loose.killDone) continue;
        if (!loose.parkedAway) {  // hidden immediately so its spawn animation is never seen
            loose.parkedAway = true;
            loose.awayFrame = g_frameNo;
            ++g_parkTotal;
            LogLine("world: ours#%u %s has no host match; parked out of sight", loose.netKey, ModelNameForObjectId(loose.objectId));
        }
        // The host may simply not have reached this spot yet, so a parked copy waits 15 s and is killed only while
        // the host has no enemies at all; while the factory's budget is nearly spent it goes after a second, so the
        // host's enemies can be made here.
        const bool waitedLong = g_frameNo - loose.awayFrame > 900;
        if (loose.parkedAway && waitedLong && g_hostNoEnemiesSince && g_frameNo - g_hostNoEnemiesSince > 300)
            KillOwnEnemy(loose, "extra; the host never had it", false);
        else if (loose.parkedAway && !loose.killQueued && g_frameNo - loose.awayFrame > 60 &&
                 Read<std::uint32_t>(loose.bodyPtr + kActorFaction) == 2 && BudgetUnderPressure()) {
            // Enemies only (team 2): a field object of ours (team 3) may be one a script of ours waits for.
            ++g_pressureRemovals;
            KillOwnEnemy(loose, "extra; the budget is needed for the host's enemies", false);
        }
    }
}

// Host enemies are matched to free local copies; copies left over are hidden or removed.
// Both sides in the same room instance (the host's and ours, as the Tracker sees them).
std::uint32_t WorldDesyncInstance() { return (static_cast<std::uint32_t>(g_hostViewInstance) << 16) | g_roomInstance; }

void NoteEnemySetDesync(int slot, const HostEntity& host, bool missing) {
    if (slot < 0 || slot >= 64) return;
    const std::uint64_t bit = std::uint64_t{1} << slot;
    if (!missing && !(g_enemySetOpen & bit)) return;
    char key[40];
    std::snprintf(key, sizeof key, "%.20s#%u", ModelNameForObjectId(host.objectId), static_cast<unsigned>(host.netKey));
    std::uint32_t age = 0;
    if ((g_enemySetOpen & bit) && std::strcmp(g_enemySetKey[slot], key) != 0) {  // another enemy took the slot
        DesyncDiffers(desync::Domain::EnemySet, g_enemySetKey[slot], false, 0, age);
        g_enemySetOpen &= ~bit;
        if (!missing) return;
    }
    if (missing) {
        g_enemySetOpen |= bit;
        std::snprintf(g_enemySetKey[slot], sizeof g_enemySetKey[slot], "%s", key);
    } else {
        g_enemySetOpen &= ~bit;
    }
    if (DesyncDiffers(desync::Domain::EnemySet, key, missing, WorldDesyncInstance(), age))
        DesyncNote(desync::Domain::EnemySet, key, "none", "bound", 0, age);
}

// A host enemy nothing of ours binds to: what the identity rules say happens to it (entity_id::NoBindAction), worked out once
// per host enemy after it had a second to settle. The two Make results need nothing here (spawn_sync.cpp makes it on its
// next tick, FriendSpawnsHostEnemies from the record, CreateUnmatched from the host's EntityMade record); a Desync result is
// logged once, and the EnemySet line (NoteEnemySetDesync) already stands for it.
void NoteNoBind(HostEntity& host) {
    if (host.noBindChecked || g_frameNo - host.firstSeenFrame < 60) return;
    host.noBindChecked = true;
    const bool haveRecord = host.id.origin == 0 && SpawnShareHasRecord(host.id.serial, host.objectId, host.id.groupEntry);
    const bool haveMade = host.id.origin == 1 && FindEntityMade(host.id) != nullptr;
    if (entity_id::NoBindAction(host.id, haveRecord, haveMade) != entity_id::NoBind::Desync) return;
    static int logged = 0;
    if (logged++ < 40)
        LogLine("world: host#%u %s (serial %u, group %u, origin %u) binds to nothing of ours and there is no record to make it "
            "from%s: not guessed, reported as an EnemySet difference", host.netKey, ModelNameForObjectId(host.objectId),
            static_cast<unsigned>(host.id.serial), static_cast<unsigned>(host.id.groupEntry), static_cast<unsigned>(host.id.origin),
            g_madeEvicted ? " (table evicted)" : "");
}

void LinkEnemyPairs() {
    if (fight_end::HostWorldGone(g_lastPacketAtMs, NetLinkNowMs(), LinkGuardHostAtTitle(), SceneGuardPeerInMission())) {
        g_lastPacketAtMs = 0;
        g_hostViewCount = 0;  // bind again only to what the host sends from now on
        UnbindEveryEnemy("the host is not in the game");
    }
    if (!IsHostDataFresh()) return;
    // A paused host (a cutscene, a menu) still has the same enemies, so ties are made at once: a room we load during the
    // host's scene would otherwise run its enemies on their own until it ends. Nothing is removed or reported then.
    const bool paused = g_hostViewPaused;
    const bool desyncGate = DesyncGateOpen();
    int hostEnemies = 0;
    for (int ri = 0; ri < g_hostViewCount; ++ri) {
        const HostEntity& host = g_hostView[ri];
        if (host.entryKind != kKindFoe || host.entryTotal == 0) continue;
        ++hostEnemies;
        // HP -1 = an object without a stat block; those are bound too (one-brain rule).
        const int hostHp = host.ring[host.entryTotal - 1].e.health;
        if (hostHp == 0) {
            NoteDeadHostEnemy(host, hostHp);
            NoteEnemySetDesync(ri, host, false);
            continue;
        }
        const int owner = BoundCopyIndex(host);
        if (owner >= 0) {
            NoteAlreadyBound(host, owner);
            NoteEnemySetDesync(ri, host, false);
            continue;
        }
        if (HasNewerListing(host)) continue;
        const int pick = PickCopyFor(host);
        if (pick < 0) {
            if (paused) continue;
            NoteUnboundMadeCopy(host, hostHp);
            NoteEnemySetDesync(ri, host, desyncGate);
            NoteNoBind(g_hostView[ri]);
            continue;
        }
        NoteEnemySetDesync(ri, host, false);
        OwnEnemy& chosen = g_own[pick];
        CloseEnemyDesync(chosen);
        chosen.boundNet = host.netKey;
        chosen.boundId = host.id;
        chosen.parkedAway = false;
        chosen.lastAnim = -1;
        ++g_bindTotal;
        LogLine("world: host#%u %s bound to ours#%u (serial %u/%u, group %u/%u)", host.netKey, ModelNameForObjectId(host.objectId),
            chosen.netKey, host.spawnSerial, chosen.spawnSerial, static_cast<unsigned>(host.id.groupEntry),
            static_cast<unsigned>(chosen.groupEntry));
        NoteOwnTied(host, chosen);
    }
    if (paused) return;
    KillOrphanedCopies();
    ParkLooseEnemies(hostEnemies);
}

// Logs, a limited number of times, whom the host's enemy now chases.
void NoteHostTarget(OwnEnemy& le, std::uint8_t target) {
    if (target != le.targetOfHost && g_hostTargetLogs < 40) {
        ++g_hostTargetLogs;
        char whom[24];
        if (target == NetLinkPlayerId() + 1)
            std::snprintf(whom, sizeof whom, "our Sora");
        else if (target == 1)
            std::snprintf(whom, sizeof whom, "the host's copy");
        else if (target == 0)
            std::snprintf(whom, sizeof whom, "neither player");
        else
            std::snprintf(whom, sizeof whom, "player %u's copy", static_cast<unsigned>(target));
        LogLine("world: our copy of the host's enemy #%u now goes for %s (the host's pick)", le.boundNet, whom);
    }
    le.targetOfHost = target;
}

std::uint32_t g_tiesEnded = 0;
void LetGoOfParent(const OwnEnemy& le) {
    __try {
        reinterpret_cast<void(__fastcall*)(std::uintptr_t)>(GameBase() + offsets::kDetach)(le.bodyPtr);
        if (g_tiesEnded++ < 40) LogLine("world: our copy of the host's #%u was still attached to a body here: let go", le.boundNet);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// True when the host's place and facing must not be written this frame: attached in both games (our attachment
// already draws it), attached only here during the first half second (our samples lag the host's attach and the
// offset would be written as a world position), or hidden at the origin by the host (IsWarpedToOrigin).
// Attached only here for longer: the host's script let go again, which no packet says (Final Xemnas lets go of the player
// he holds). Ours goes too, or the host's place counts as an offset from the body it hangs on and it is drawn far away.
bool KeepOwnPlace(OwnEnemy& le, const WireEntry& e) {
    const bool hostAttached = (e.flagBits & kEntAttached) != 0;
    const bool oursAttached = AttachedParentOf(le.bodyPtr) != 0;
    bool holding = false;
    if (oursAttached && !hostAttached) {
        if (!le.attachedSince) le.attachedSince = g_frameNo;
        holding = g_frameNo - le.attachedSince < kAttachedGraceFrames;
        if (holding) ++g_attachedHoldFrames;
        else LetGoOfParent(le);
    } else {
        le.attachedSince = 0;
    }
    return (hostAttached && oursAttached) || holding || IsWarpedToOrigin(e);
}

// Friend: ours has the extra motion set the host's has (see kActorMainSet), at the same offset from its main set and only
// inside the file that holds ours; without a host's record it gets its own back (motion_set_rules.hpp). Kept as offsets, so
// it is still recognised after a layout moved the file (the game moves both pointers).
std::uint32_t g_extraSetsChanged = 0;
void FollowHostExtraSet(OwnEnemy& le, const HostSample* shown) {
    const std::uintptr_t actor = le.bodyPtr;
    __try {
        std::int32_t offset = 0;
        const std::int32_t ours = OffsetFromMainSet(actor, Read<std::uintptr_t>(actor + kActorExtraSet));
        const motion_sets::SecondSet before = le.extra;
        if (!motion_sets::FollowSecondSet(le.extra, ours, shown != nullptr, shown ? shown->extraSet : 0, offset)) return;
        std::uintptr_t want = 0;
        if (offset != motion_sets::kNone) {
            const std::uintptr_t main = Read<std::uintptr_t>(actor + kActorMainSet);
            std::uintptr_t start = 0;
            std::uint64_t size = 0;
            want = main + static_cast<std::intptr_t>(offset);
            if (!main || !FileHolding(main, start, size) || want < start || want - start >= size) {
                le.extra = before;
                return;
            }
        }
        le.setBefore = Read<std::uintptr_t>(actor + kActorExtraSet) ? ours : offset;
        *reinterpret_cast<std::uintptr_t*>(actor + kActorExtraSet) = want;
        if (g_extraSetsChanged++ < 40)
            LogLine("world: ours#%u %s: extra motion set %+d -> %+d from its main set (%s)", le.netKey,
                ModelNameForObjectId(le.objectId), ours, offset, shown ? "the host's" : "its own again");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static unsigned logged = 0;
        if (logged++ < 5)
            LogLine("world: ours#%u: its motion sets could not be read (the host's extra set not given)", le.netKey);
    }
}

// Friend: starts the host's motion on ours, from the set the host's took it from: its script may have switched sets right
// after the start (the Creeper's change, 211). False when none of ours gives the host's clip (it is started anyway).
bool StartHostMotion(OwnEnemy& le, int motion, const HostSample* shown) {
    const std::uintptr_t actor = le.bodyPtr;
    const bool known = shown && shown->e.animId == static_cast<std::uint32_t>(motion) && !(shown->e.flagBits & kEntForeignAnim) &&
                       shown->clip != motion_sets::kNone && shown->clip != motion_sets::kElsewhere;
    const auto gives = [&] { return OffsetFromMainSet(actor, ProxyClipOf(actor, motion)) == shown->clip; };
    if (!known || gives()) {
        ProxySetMotion(actor, motion);
        return known;
    }
    auto* const second = reinterpret_cast<std::uintptr_t*>(actor + kActorExtraSet);
    const std::uintptr_t now = *second, main = Read<std::uintptr_t>(actor + kActorMainSet);
    *second = now || !le.setBefore ? 0 : main + static_cast<std::intptr_t>(le.setBefore);
    const bool other = *second != now && gives();
    if (!other) *second = now;
    ProxySetMotion(actor, motion);
    *second = now;
    return other;
}

// Friend: the host's plays another clip under the motion number ours plays too (its script switched sets in between): the
// number is started again, if one of the sets gives the host's clip.
std::uint32_t g_clipRestarts = 0;
void FollowHostClip(OwnEnemy& le, const HostSample* shown, const WireEntry& e) {
    if (le.killDone || !shown || shown->e.animId != e.animId || e.animId == 0xFFFFFFFF || (e.flagBits & kEntForeignAnim)) return;
    const std::uintptr_t actor = le.bodyPtr;
    const int motion = static_cast<int>(e.animId);
    if (Read<std::int32_t>(actor + kActorAnimId) != motion) return;
    const std::int32_t ours = ClipOffset(actor);
    if (!motion_sets::RestartClip(le.clip, motion, shown->clip, ours, GetTickCount64()) || !ProxyHasMotion(actor, motion)) return;
    const bool given = StartHostMotion(le, motion, shown);
    if (g_clipRestarts++ < 40)
        LogLine("world: ours#%u %s plays another motion %d than the host's (%+d, the host's %+d): started again, now %+d%s", le.netKey,
            ModelNameForObjectId(le.objectId), motion, ours, shown->clip, ClipOffset(actor), given ? "" : ", none of its sets has the host's");
}

// Pulls our motion clock to the host's when both play the same motion of the same set and ours has drifted.
void FollowHostClock(const OwnEnemy& le, const HostSample* shown, const WireEntry& e) {
    const std::uintptr_t actor = le.bodyPtr;
    if (le.killDone || !shown || shown->e.animId != e.animId || (e.flagBits & kEntForeignAnim)) return;
    // No motion (0xFFFFFFFF, a prop like F_EX000): its clock field holds whatever float sits there, never a clock to
    // follow (a finite junk value passes the range check and would be written into our copy).
    if (e.animId == 0xFFFFFFFF) return;
    if (Read<std::int32_t>(actor + kActorAnimId) != static_cast<std::int32_t>(e.animId)) return;
    if (Read<std::uintptr_t>(actor + kActorAnimSet)) return;
    if (!std::isfinite(shown->animTime)) return;  // the host's clock was out of range: ours is left alone
    const float ours = Read<float>(actor + kActorAnimClock);
    if (!(std::fabs(ours - shown->animTime) > kClockTolerance)) return;
    *reinterpret_cast<float*>(actor + kActorAnimClock) = shown->animTime;
    if (g_clockCorrections++ < 30)
        LogLine("world: ours#%u %s motion %u clock %.0f -> the host's %.0f", le.netKey, ModelNameForObjectId(le.objectId), e.animId, ours,
            shown->animTime);
}

// Copies the host's part HPs into our part boss's stat sheet and shows the bar of the part that changed.
void FollowHostParts(const OwnEnemy& le, const HostEntity& host, std::uintptr_t stats) {
    if (!host.partHpKnown || le.killDone || !stats || !IsReadableDword(stats + 12 * kPartSlotCount + 4)) return;
    const std::uintptr_t actor = le.bodyPtr;
    for (int partIdx = 1; partIdx <= kPartSlotCount; ++partIdx) {
        const std::uintptr_t sheet = stats + 12 * partIdx;
        const int current = Read<std::int32_t>(sheet);
        // never past our own max (a host pool larger than ours), see part_pool_rules.hpp
        const int wanted = kh2coop::part_pool::WriteValue(host.partHp[partIdx - 1], current, Read<std::int32_t>(sheet + 4));
        if (wanted < 0) continue;
        *reinterpret_cast<std::int32_t*>(sheet) = wanted;
        ReportHpBarChange(actor, current, wanted, partIdx);
        if (g_partHpWritten++ < 20)
            LogLine("world: ours#%u %s part %d HP %d -> the host's %d", le.netKey, ModelNameForObjectId(le.objectId), partIdx, current, wanted);
    }
}

// Friend: keeps the reaction motion of our own hit (let through by HostWorldBlocksMotion) playing until the host's game
// shows what its enemy did (own_react_rules.hpp). True while ours stands for the host's: its clock is not pulled back then.
bool FollowOwnReaction(OwnEnemy& le, const WireEntry& e) {
    if (le.ownReact.motion < 0) return false;
    const int playing = Read<std::int32_t>(le.bodyPtr + kActorAnimId);
    const int host = static_cast<int>(e.animId);
    const std::uint64_t now = GetTickCount64(), waited = now - le.ownReact.ms;
    switch (own_react::Follow(le.ownReact, playing, host, host != le.lastAnim && e.animId != 0xFFFFFFFF, now, kOwnReactMs)) {
        case own_react::Step::None: return false;
        case own_react::Step::Keep: return true;
        case own_react::Step::Answered:
            le.lastAnim = host;
            if (g_ownReactsKept++ < 20 || g_traceOn)
                LogLine("world: ours#%u %s: the host's game plays our hit's reaction %u too (%llu ms after ours): ours goes "
                    "on, not restarted", le.netKey, ModelNameForObjectId(le.objectId), e.animId,
                    static_cast<unsigned long long>(waited));
            return true;
        case own_react::Step::PutBack: break;
    }
    le.lastAnim = -1;  // ApplyRemoteEnemyState puts the host's current motion back
    if (g_ownReactsDropped++ < 20 || g_traceOn)
        LogLine("world: ours#%u %s: the host's game played no reaction to our hit in %llu ms: its motion %u is put back",
            le.netKey, ModelNameForObjectId(le.objectId), static_cast<unsigned long long>(kOwnReactMs), e.animId);
    return false;
}

// Friend: makes our copy of a bound host enemy look like the host's (hidden when parked). An enemy whose own brain runs
// here (BrainRunsPlaceFollows) gets the host's place, facing, HP and target, not its motion.
// Desync log, friend: our bound copy against the host's entry (HP, place, motion), read before this frame's writes.
// Key <model>#<host net key>; the host owns all three. Place and motion are not compared while our brain moves it, while
// either side has it attached, or while the host hides it at the origin (those are written or kept on purpose).
void NoteEnemyDesync(OwnEnemy& le, const WireEntry& e, bool ownMotion) {
    if (le.killDone || le.parkedAway) {
        if (!le.desyncOpen) return;  // nothing open: no work
    }
    const std::uintptr_t actor = le.bodyPtr;
    // Raw numbers only here; the strings are formatted when a line is about to be written.
    struct Probe {
        desync::Domain domain;
        std::uint8_t bit;
        bool differs;
    } probes[3] = {{desync::Domain::EnemyHp, 1, false},
                   {desync::Domain::EnemyPos, 2, false},
                   {desync::Domain::EnemyMotion, 4, false}};
    std::int32_t hpMine = 0, animMine = 0;
    float posMine[3] = {0, 0, 0};
    bool anyDiffers = false;
    if (!le.killDone && !le.parkedAway) {  // cheap tests first (plain reads, no formatting, no gate calls)
        const std::uintptr_t stats = Read<std::uintptr_t>(actor + kActorStatSheet);
        if (e.health > 0 && stats && SafeReadI32(stats, hpMine)) {
            probes[0].differs = desync::Beyond(desync::Domain::EnemyHp, hpMine, e.health);
        }
        const bool placeOwn = ownMotion || (e.flagBits & kEntAttached) || AttachedParentOf(actor) != 0 || IsWarpedToOrigin(e);
        if (!placeOwn) {
            const float* xyz = reinterpret_cast<const float*>(actor + kActorBodyPtr + kBodyPos);
            posMine[0] = xyz[0]; posMine[1] = xyz[1]; posMine[2] = xyz[2];
            const double dx = xyz[0] - e.xyz[0], dy = xyz[1] - e.xyz[1], dz = xyz[2] - e.xyz[2];
            probes[1].differs = desync::Beyond(desync::Domain::EnemyPos, std::sqrt(dx * dx + dy * dy + dz * dz), 0.0);
        }
        if (!ownMotion && e.animId != 0xFFFFFFFF) {
            animMine = Read<std::int32_t>(actor + kActorAnimId);
            // ours, answered by the host's: 10 beside its 11 is the same flinch
            const bool answered = le.ownReact.motion == animMine && le.ownReact.unanswered == 0 &&
                                  own_react::Answers(static_cast<int>(e.animId), animMine);
            probes[2].differs = !answered && desync::EnemyMotionDiffers(animMine, static_cast<int>(e.animId), le.ownReact.motion,
                                                                        GetTickCount64() - le.ownReact.ms, kOwnReactMs);
        }
    }
    anyDiffers = probes[0].differs || probes[1].differs || probes[2].differs;
    if (!anyDiffers && !le.desyncOpen) return;  // nothing differs and nothing is open: no work
    if (anyDiffers) {
        // the gate (SEH reads, load gate, host data age) once per frame, not once per enemy
        static std::uint64_t s_gateFrame = ~0ull;
        static bool s_gate = false;
        const std::uint64_t frame = CoopFrameCount();
        if (frame != s_gateFrame) {
            s_gateFrame = frame;
            s_gate = IsHostDataFresh() && DesyncGateOpen();
        }
        if (!s_gate)
            for (Probe& p : probes) p.differs = false;
    }
    for (Probe& p : probes) {
        if (!p.differs && !(le.desyncOpen & p.bit)) continue;
        char key[40];
        std::snprintf(key, sizeof key, "%.20s#%u", ModelNameForObjectId(le.objectId), static_cast<unsigned>(le.boundNet));
        if (p.differs) le.desyncOpen |= p.bit;
        else le.desyncOpen &= static_cast<std::uint8_t>(~p.bit);
        std::uint32_t age = 0;
        if (!DesyncDiffers(p.domain, key, p.differs, WorldDesyncInstance(), age)) continue;
        char ours[24], theirs[24];
        if (p.domain == desync::Domain::EnemyHp) {
            std::snprintf(ours, sizeof ours, "%d", hpMine);
            std::snprintf(theirs, sizeof theirs, "%d", e.health);
        } else if (p.domain == desync::Domain::EnemyPos) {
            std::snprintf(ours, sizeof ours, "%.0f,%.0f,%.0f", posMine[0], posMine[1], posMine[2]);
            std::snprintf(theirs, sizeof theirs, "%.0f,%.0f,%.0f", e.xyz[0], e.xyz[1], e.xyz[2]);
        } else {
            std::snprintf(ours, sizeof ours, "%d", animMine);
            std::snprintf(theirs, sizeof theirs, "%u", e.animId);
        }
        DesyncNote(p.domain, key, ours, theirs, 0, age);
    }
}

void ApplyRemoteEnemyState(OwnEnemy& le) {
    const bool ownMotion = BrainRunsPlaceFollows(le.bodyPtr);
    const std::uintptr_t actor = le.bodyPtr;
    const std::uintptr_t entity = actor + kActorBodyPtr;
    float* const xyz = reinterpret_cast<float*>(entity + kBodyPos);
    if (le.parkedAway) {
        // Far below the room (y grows downward), straight under its spawn spot.
        xyz[0] = le.spawnPos[0];
        xyz[1] = le.spawnPos[1] + 5000.0f;
        xyz[2] = le.spawnPos[2];
        return;
    }
    HostEntity* host = LookupRemoteEntity(kKindFoe, le.boundNet);
    const std::uint32_t playback = NetLinkPlaybackSenderMs();
    WireEntry e;
    if (!host || !WirePoseAt(*host, playback, e)) return;
    const HostSample& newest = host->ring[host->entryTotal - 1];
    e.health = kh2coop::enemy_hp::Shown(e.health, newest.e.health);

    NoteEnemyDesync(le, e, ownMotion);

    // The flag bits hold the id + 1 of the player the host's enemy chases.
    NoteHostTarget(le, static_cast<std::uint8_t>((e.flagBits & kTargetFieldMask) >> kTargetFieldShift));

    const std::uint16_t heightScale = ScaleAtTime(*host, playback);
    if (heightScale) *reinterpret_cast<float*>(actor + kActorHeightScale) = heightScale / 4096.0f;

    // Only place and facing are written; the layout past that part may differ for enemies.
    if (!KeepOwnPlace(le, e)) {
        xyz[0] = e.xyz[0];
        xyz[1] = e.xyz[1];
        xyz[2] = e.xyz[2];
        WriteHeading(actor, e.yaw);
    }

    if (!ownMotion && !le.killDone) FollowHostExtraSet(le, HostSampleAt(*host, playback));
    const bool aheadOfHost = !ownMotion && !le.killDone && FollowOwnReaction(le, e);
    const bool motionChanged = static_cast<int>(e.animId) != le.lastAnim && e.animId != 0xFFFFFFFF;
    if (!ownMotion && !le.killDone && motionChanged) {
        // A motion ours has no entry for (its sets aren't the host's, e.g. one from another actor's set) would leave
        // it in a T-pose: it keeps its current one, and the number is tried again next frame.
        if (ProxyHasMotion(actor, static_cast<int>(e.animId))) {
            StartHostMotion(le, static_cast<int>(e.animId), HostSampleAt(*host, playback));
            le.lastAnim = static_cast<int>(e.animId);
        } else if (le.missingAnim != static_cast<int>(e.animId)) {
            le.missingAnim = static_cast<int>(e.animId);
            static unsigned logged = 0;
            if (logged++ < 20)
                LogLine("world: ours#%u %s has no motion %u (the host's%s): it keeps its current one", le.netKey,
                    ModelNameForObjectId(le.objectId), e.animId,
                    (e.flagBits & kEntForeignAnim) ? ", from another set" : "");
        }
    }

    if (!ownMotion && !aheadOfHost) {
        FollowHostClip(le, HostSampleAt(*host, playback), e);
        FollowHostClock(le, HostSampleAt(*host, playback), e);
    }

    const std::uintptr_t stats = Read<std::uintptr_t>(actor + kActorStatSheet);
    if (!le.killDone && stats && IsReadableDword(stats) && e.health > 0) {
        const int previous = Read<std::int32_t>(stats);
        if (previous != e.health) {
            *reinterpret_cast<std::int32_t*>(stats) = e.health;
            ReportHpBarChange(actor, previous, e.health);
            static std::uint32_t s_room = 0, s_lines = 0;  // a few lines per host room: how old the HP is when shown
            if (s_room != g_hostViewInstance) s_room = g_hostViewInstance, s_lines = 0;
            if (s_lines++ < 10)
                LogLine("world: ours#%u %s HP %d -> %d, sent %d ms ago beyond the link's best time", le.netKey,
                    ModelNameForObjectId(le.objectId), previous, e.health,
                    static_cast<int>(playback + NetLinkInterpMs() - newest.sentAtMs));
        }
    }

    FollowHostParts(le, *host, stats);
}

// Friend: tells the host about a hit we dealt to one of its enemies (three copies, the host drops repeats).
std::uint32_t g_claimsNoHostWorld = 0;  // friend: claims not sent because no host world is bound yet
void SendEnemyClaim(const entity_id::EntityNetId& target, int dmg, int reaction, int statIdx = 0, const HitDetails& details = {}) {
    if (!claim_rules::MaySendClaim(g_hostViewInstance)) {
        if (++g_claimsNoHostWorld <= 10) LogLine("world: a claim on #%u (damage %d) not sent: no host world is bound yet (%u so far)", static_cast<unsigned>(target.serial), dmg, g_claimsNoHostWorld);
        return;
    }
    const HitClaim msg{kHitClaimMagic, kWorldProtoRev, NetLinkBuild(), ++g_nextClaimId, RoomKeyNow(), target, dmg, reaction, statIdx, details};
    for (int attempt = 0; attempt < 3; ++attempt) NetLinkSendRaw(&msg, sizeof(msg));
    ++g_claimTotalSent;
}

// ---- Host side: claims received from the friend ----
struct QueuedClaim {
    std::uint8_t senderId;
    entity_id::EntityNetId target;
    std::int32_t dmg, reaction, statIdx;
    HitDetails details;
    std::uint64_t animTime;  // value of g_claimAgeClock when it arrived (see AgeClaims)
};
constexpr int kClaimQueueCap = 64;  // five friends hitting at once
QueuedClaim g_claimQueue[kClaimQueueCap];
int g_claimQueueLen = 0;
// A claim is applied during its enemy's next update, so one still pending after this many frames (half a second)
// belongs to an enemy that no longer updates (gone, held in a script, being removed). Left in the queue, such claims
// fill the table and every new claim is refused. Only frames in which some actor updated count: a pause (menu, combat
// pause) must not age a claim whose enemy had no update to apply it in, or the friend's hit would be lost after any
// pause longer than half a second.
constexpr std::uint64_t kClaimMaxAgeFrames = 30;
std::uint64_t g_claimAgeClock = 0;
std::uint32_t g_claimsExpired = 0;
using ClaimIdWindow = claim_rules::IdWindow;
ClaimIdWindow g_claimIdSeen[kPartyPlayerCount];
std::uint32_t g_claimsDone = 0;
// Host counters (logged in LogPeriodicWorldStats): what reached us, what we refused and why, what was accepted but never
// applied. "Received" counts claims that passed the sender/tag/build checks; the friend's own "claims sent" minus this
// is the transport loss.
std::uint32_t g_claimsRecv[kPartyPlayerCount] = {}, g_claimsDupRecv = 0, g_claimsRejectedInst = 0, g_claimsRejectedRoom = 0;
std::uint32_t g_claimsRejectedFull = 0, g_claimsAccepted = 0, g_claimsAppliedZero = 0, g_claimsQueueCleared = 0;
constexpr std::uintptr_t kRecordAttackerFn = 0x411300;  // (enemy, attacker); hooked in aggro.cpp
using RecordAttackerFn = void(__fastcall*)(std::uintptr_t, std::uintptr_t);

// The friend's damage reaches the host's enemies only through its claims (KH2COOP_OWN_HITS_ONLY=1, the default). Each
// hit's attacker is taken from the game's RecordAttacker call for that hit (hooked in aggro.cpp; it runs just before
// the HP change of the same hit). enemy+0xD38 alone can be stale: ApplyEnemyClaims records the copy there after every
// claim, and that call is excluded here.
bool g_claimsOnly = false;
bool g_inClaimRecord = false;
std::uintptr_t g_recdEnemy = 0, g_recdAttacker = 0;

// Who dealt this hit, from the game's RecordAttacker call for it. *known is false when no record exists for this
// enemy since its last HP loss. The record is cleared either way, so each record serves exactly one hit.
std::uintptr_t ResolveHitAttacker(std::uintptr_t enemy, bool* known) {
    *known = g_recdEnemy != 0 && g_recdEnemy == enemy;
    const std::uintptr_t who = *known ? g_recdAttacker : 0;
    g_recdEnemy = 0;
    return who;
}

bool ClaimIsNew(unsigned senderId, std::uint32_t id) {
    if (senderId >= NetLinkPlayerCount() || senderId >= sizeof(g_claimIdSeen) / sizeof(g_claimIdSeen[0])) return false;
    return claim_rules::ClaimIsNew(g_claimIdSeen[senderId], id);
}

// The game's own rule (hit step exe+0x3D3BA0, class check +0xA8, base exe+0x3D2A20): while bit 9 is set in
// (+0xD10 | +0xD14) & ~+0xD18 the enemy cannot die, and a hit that would take it to its minimum HP (stat +8) leaves
// minimum + 1. Final Xemnas's script uses it to hold him at 1 HP until his desperation move; the friend's claims skip
// the hit step. Returns the lowest HP a claim may leave, or 0 when the game would let the enemy die.
int HpKeptAlive(std::uintptr_t actor) {
    if (!IsReadableDword(actor + 0xD10) || !IsReadableDword(actor + 0xD18)) return 0;
    const std::uint32_t protectedBits = (Read<std::uint32_t>(actor + 0xD10) | Read<std::uint32_t>(actor + 0xD14)) &
                                        ~Read<std::uint32_t>(actor + 0xD18);
    if (((protectedBits >> 9) & 1u) == 0) return 0;
    const std::uintptr_t sheet = Read<std::uintptr_t>(actor + kActorStatSheet);
    if (!sheet || !IsReadableDword(sheet + 8)) return 0;
    return Read<std::int32_t>(sheet + 8) + 1;
}

// A boss part's HP: its sheet entry (see kPartHpMagic); -1 = not readable.
int PartHp(std::uintptr_t actor, int partIdx) {
    std::uintptr_t stats = Read<std::uintptr_t>(actor + kActorStatSheet);
    if (!stats || !IsReadableDword(stats + 12 * partIdx + 4)) return -1;
    return Read<std::int32_t>(stats + 12 * partIdx);
}

// Host: the friend's hit on a part of our boss. The game's stat change on that part's entry, as the hit made in the
// friend's game (the part's floor of 1 HP is the game's: its script breaks the part there).
void ApplyPartClaim(OwnEnemy& le, const QueuedClaim& c) {
    int before = PartHp(le.bodyPtr, c.statIdx);
    if (before <= 0) {
        ++g_claimsAppliedZero;
        return;
    }
    int after = ProxyApplyStat(le.bodyPtr, -c.dmg, c.statIdx, c.reaction);
    std::uintptr_t claimAttacker = NetLinkPlayerCount() > 2 ? PartyPlayerForPeer(c.senderId) : ProxyCloneActor();
    if (claimAttacker) {
        g_inClaimRecord = true;
        reinterpret_cast<RecordAttackerFn>(GameBase() + kRecordAttackerFn)(le.bodyPtr, claimAttacker);
        g_inClaimRecord = false;
    }
    ++g_claimsDone;
    if (g_partHpClaimsApplied++ < 40)
        LogLine("world: player %u hit part %d of our#%u %s for %d: part HP %d -> %d", c.senderId + 1u, c.statIdx, le.netKey,
            ModelNameForObjectId(le.objectId), c.dmg, before, after);
}

// Host (B3): drop the claims that waited too long. Not while the game is paused (no actor updated this frame).
void AgeClaims() {
    if (g_updatesInFrame == 0) return;
    ++g_claimAgeClock;
    for (int i = 0; i < g_claimQueueLen;) {
        if (g_claimAgeClock - g_claimQueue[i].animTime > kClaimMaxAgeFrames) {
            ++g_claimsExpired;
            if (g_claimsExpired <= 20)
                LogLine("world: a claim from player %u on our#%u (damage %d, stat %d) waited %llu frames: dropped (%u so far)",
                    g_claimQueue[i].senderId + 1u, static_cast<unsigned>(g_claimQueue[i].target.serial), g_claimQueue[i].dmg, g_claimQueue[i].statIdx,
                    static_cast<unsigned long long>(g_claimAgeClock - g_claimQueue[i].animTime), g_claimsExpired);
            g_claimQueue[i] = g_claimQueue[--g_claimQueueLen];
        } else {
            ++i;
        }
    }
}

// Host (B2): the claims on an enemy the game is removing are dropped, not applied (see BeingRemoved).
bool DropClaimsIfRemoved(const OwnEnemy& le) {
    if (!BeingRemoved(le.bodyPtr)) return false;
    for (int i = 0; i < g_claimQueueLen;) {
        if (!entity_id::Same(g_claimQueue[i].target, le.id)) {
            ++i;
            continue;
        }
        ++g_removedClaimsDropped;
        if (g_removedClaimLogs++ < 20)
            LogLine("world: a claim from player %u on our#%u %s (damage %d, stat %d) dropped: the game is removing it (%u so "
                "far)", g_claimQueue[i].senderId + 1u, le.netKey, ModelNameForObjectId(le.objectId), g_claimQueue[i].dmg, g_claimQueue[i].statIdx,
                g_removedClaimsDropped);
        g_claimQueue[i] = g_claimQueue[--g_claimQueueLen];
    }
    return true;
}

// Host: lowers a claimed hit so it cannot break a rule the game keeps for the enemy (a script holding a player, Mickey
// never finishing a boss, a protected minimum HP). Each rule that changes the damage logs it.
int LimitClaimedDamage(const OwnEnemy& le, const QueuedClaim& claim, int before) {
    int dmg = claim.dmg;
    // While a boss's script holds a player (a grab, Final Xemnas's laser barrage) the friend's hits count but may not
    // kill it; a kill in the barrage's first frame cut the move short and crashed our game in his laser call.
    const bool spared = dmg >= before && before > 0 && (GrabShareHoldsPlayer(le.bodyPtr) || CommandShareHeldBy(le.bodyPtr));
    if (spared) {
        dmg = before - 1;
        LogLine("world: friend hit our#%u %s for %d while it holds a player: %s", le.netKey, ModelNameForObjectId(le.objectId), claim.dmg,
            dmg > 0 ? "HP kept at 1" : "no damage (at 1 HP)");
    }
    // Mickey's hits leave a boss at 1 HP or more; the friend's Mickey hits arrive as claims, so while that Mickey is
    // out a claim leaves a boss (model B_...) at 1 HP at least.
    const char* model = ModelNameForObjectId(le.objectId);
    const bool bossModel = model && model[0] == 'B' && model[1] == '_';
    if (!spared && dmg >= before && before > 0 && bossModel && RescueTheirsOut()) {
        dmg = before - 1;
        LogLine("world: friend's Mickey hit our#%u %s for %d: %s (Mickey can't finish a boss)", le.netKey, model,
            claim.dmg, dmg > 0 ? "HP kept at 1" : "no damage (at 1 HP)");
    }
    const int minimumLeft = HpKeptAlive(le.bodyPtr);
    if (minimumLeft > 0 && before > 0 && before - dmg < minimumLeft) {
        dmg = before > minimumLeft ? before - minimumLeft : 0;
        LogLine("world: friend hit our#%u %s for %d while the game keeps it alive: %s", le.netKey, model, claim.dmg,
            dmg > 0 ? "HP kept at its floor" : "no damage (at its floor)");
    }
    return dmg;
}

// Host: applies one ordinary (non-part) claim to its enemy.
void ApplyHitClaim(OwnEnemy& le, const QueuedClaim& claim) {
    const int before = Hp(le.bodyPtr);
    if (claim.dmg == 0 && land_rules::TouchCounts(claim.details.attack, true, before)) {
        HitLandClaim(le.bodyPtr, claim.senderId, claim.details);
        ++g_claimsDone;
        return;
    }
    const int dmg = LimitClaimedDamage(le, claim, before);
    if (before <= 0 || dmg <= 0) {
        ++g_claimsAppliedZero;
        return;
    }
    const int after = ProxyApplyHit(le.bodyPtr, dmg, claim.reaction);
    const bool party = NetLinkPlayerCount() > 2;
    const std::uintptr_t hitter = party ? PartyPlayerForPeer(claim.senderId) : ProxyCloneActor();
    if (hitter) {
        g_inClaimRecord = true;
        reinterpret_cast<RecordAttackerFn>(GameBase() + kRecordAttackerFn)(le.bodyPtr, hitter);
        g_inClaimRecord = false;
    }
    ++g_claimsDone;
    if (after > 0) HitLandClaim(le.bodyPtr, claim.senderId, claim.details);
    if (party) {
        LogLine("world: player %u hit our#%u %s for %d: HP %d -> %d", claim.senderId + 1u, le.netKey, ModelNameForObjectId(le.objectId),
            claim.dmg, before, after);
    } else {
        LogLine("world: friend hit our#%u %s for %d: HP %d -> %d", le.netKey, ModelNameForObjectId(le.objectId), claim.dmg, before, after);
    }
}

// Host: applies every pending claim aimed at this enemy; each claim is consumed whatever happens to it.
void ApplyEnemyClaims(OwnEnemy& le) {
    if (DropClaimsIfRemoved(le)) return;
    for (int slot = 0; slot < g_claimQueueLen;) {
        const QueuedClaim claim = g_claimQueue[slot];
        if (!entity_id::Same(claim.target, le.id)) {
            ++slot;
            continue;
        }
        if (claim.statIdx > 0)
            ApplyPartClaim(le, claim);
        else
            ApplyHitClaim(le, claim);
        g_claimQueue[slot] = g_claimQueue[--g_claimQueueLen];  // the last claim moves into this slot
    }
}

// ---- Host side: assemble and send ----
// Reads the pose part of an entity (guarded as one scope); false when the memory could not be read.
bool ReadEntityPose(WireEntry& e, std::uintptr_t a, std::uint32_t objectId, std::uint16_t netKey, std::uint8_t entryKind) {
    __try {
        const std::uintptr_t entity = a + kActorBodyPtr;
        e.objectId = objectId;
        e.netKey = netKey;
        e.entryKind = entryKind;
        e.flagBits = 0;
        // Of an ally its action says it, not its body: that is what an ability waits for, and what LandWithHost compares.
        // Simba's body reads as in the air while he stands and casts, so the friend's never landed and cast nothing.
        if (entryKind == kKindAlly ? InAirAction(a) : (Read<std::uint32_t>(entity + kBodyAirborne) & 1) != 0) e.flagBits |= kEntAirborne;
        if (Read<std::uintptr_t>(a + kActorAnimSet)) e.flagBits |= kEntForeignAnim;
        if (entryKind == kKindFoe) {
            const int chased = ThreatTargetOf(a);  // 1..5 = player id + 1
            if (chased >= 1 && chased <= kPartyPlayerCount) e.flagBits |= static_cast<std::uint8_t>(chased << kTargetFieldShift);
        }
        std::memcpy(e.xyz, reinterpret_cast<const void*>(entity + kBodyPos), sizeof(e.xyz));
        e.yaw = Read<float>(entity + kBodyYaw);
        e.animId = Read<std::uint32_t>(a + kActorAnimId);
        // An attached actor (held, on a bone, grabbed, a Limit partner) reports where it is drawn, so a copy that is
        // not attached in the other game shows up at the right place.
        if (AttachedParentOf(a)) {
            const float* drawn = reinterpret_cast<const float*>(a + kActorWorldMtx);
            e.flagBits |= kEntAttached;
            std::memcpy(e.xyz, drawn + 12, sizeof(e.xyz));
            e.yaw = std::atan2(-drawn[8], -drawn[10]);  // matrix row 2 is (-sin, 0, -cos) of the facing
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

// HP of an actor, -1 when its stat record cannot be read (a dying enemy's may already be freed).
int GuardedHp(std::uintptr_t a) {
    __try {
        return Hp(a);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

// Fills one packet entry from a live actor. The pose and the HP are read in separate guarded scopes so that a freed
// stat record costs only the HP and not the whole entry.
bool WriteEntrySnapshot(WireEntry& e, std::uintptr_t a, std::uint32_t objectId, std::uint16_t netKey, std::uint8_t entryKind) {
    if (!ReadEntityPose(e, a, objectId, netKey, entryKind)) return false;
    e.health = GuardedHp(a);
    return true;
}

std::uint32_t g_partPacketsSent = 0, g_multiPartFrames = 0;  // g_multiPartFrames counts frames that needed more than one part
int g_partsInLastFrame = 0;

// Host: our part bosses' part HPs ("KH2h"), when one changed and twice a second anyway (a lost packet only delays them).
void SendParts() {
    char buf[sizeof(PartHpHeader) + 8 * sizeof(PartHpItem)];
    auto* items = reinterpret_cast<PartHpItem*>(buf + sizeof(PartHpHeader));
    int n = 0;
    for (int i = 0; i < g_ownCount && n < 8; ++i) {
        OwnEnemy& le = g_own[i];
        if (!le.partHpOk || !(le.partHpDirty || g_frameNo - le.partHpSentFrame >= 30)) continue;
        items[n] = {le.id, {}};
        std::memcpy(items[n].health, le.partHp, sizeof(items[n].health));
        ++n;
        le.partHpDirty = false;
        le.partHpSentFrame = g_frameNo;
    }
    if (!n) return;
    PartHpHeader h{kPartHpMagic, NetLinkBuild(), RoomKeyNow(), g_roomInstance, static_cast<std::uint8_t>(n), {}};
    std::memcpy(buf, &h, sizeof(h));
    NetLinkSendRaw(buf, static_cast<int>(sizeof(PartHpHeader) + n * sizeof(PartHpItem)));
    ++g_partHpPacketsSent;
}

// Reads our two companions live from the party slots; returns how many entries were filled.
int GatherCompanions(WireEntry (&entries)[2]) {
    int filled = 0;
    for (int slot = 0; slot < 2; ++slot) {
        const std::uintptr_t actor = Read<std::uintptr_t>(GameBase() + kFriend1Actor + 8 * slot);
        if (!IsGameActor(actor)) continue;
        WireEntry& entry = entries[filled];
        if (!WriteEntrySnapshot(entry, actor, ObjectIdOfActor(actor), static_cast<std::uint16_t>(slot + 1), kKindAlly)) continue;
        SnapToDrawnPlace(entry, actor);  // our Limit partner is shown like the friend's
        ++filled;
    }
    return filled;
}

// The enemies whose state was cached right after the game updated them, in table order.
int GatherOutgoing(const OwnEnemy** list) {
    int n = 0;
    for (int i = 0; i < g_ownCount && n < kEntryCap; ++i) {
        if (g_own[i].snapOk) list[n++] = &g_own[i];
    }
    return n;
}

// Host: sends the world as one or more parts. The companions ride in the first part; every part then takes as many
// enemies (entry plus spawn record) as it has room for.
void SendWorldFrame() {
    WireEntry allyCount[2];
    const int companionCount = GatherCompanions(allyCount);
    const OwnEnemy* outgoing[kEntryCap];
    const int enemyCount = GatherOutgoing(outgoing);
    constexpr int kEnemyEntryBytes = static_cast<int>(sizeof(WireEntry) + sizeof(WireSpawnInfo));
    const std::uint32_t seqNo = ++g_packetSeq;
    const std::uint32_t nowMs = NetLinkNowMs();
    const std::uint8_t worldId = Read<std::uint8_t>(GameBase() + kNow);
    const std::uint8_t roomId = Read<std::uint8_t>(GameBase() + kNow + 1);
    const std::uint8_t flagBits = static_cast<std::uint8_t>(g_updatesInFrame == 0 ? kHdrPaused : 0);
    if (g_frameNo % 600 == 0) {
        char slots[16];
        int len = 0;
        slots[0] = 0;
        for (int k = 0; k < companionCount; ++k) len += std::snprintf(slots + len, sizeof(slots) - len, "%s%u", k ? "," : "", static_cast<unsigned>(allyCount[k].netKey - 1));
        LogLine("world: sending %d companion entries (slots %s)", companionCount, slots);
    }
    int sent = 0;
    for (int partIdx = 0;; ++partIdx) {
        char buf[kPartByteBudget];
        const int ridingCompanions = partIdx == 0 ? companionCount : 0;
        const int roomForEnemies = (g_partByteBudget - static_cast<int>(sizeof(WorldHeader)) -
                                  ridingCompanions * static_cast<int>(sizeof(WireEntry))) / kEnemyEntryBytes;
        const int carried = (std::min)(enemyCount - sent, roomForEnemies);
        const int entryCount = ridingCompanions + carried;
        auto* header = reinterpret_cast<WorldHeader*>(buf);
        auto* entries = reinterpret_cast<WireEntry*>(buf + sizeof(WorldHeader));
        auto* spawns = reinterpret_cast<WireSpawnInfo*>(buf + sizeof(WorldHeader) + entryCount * sizeof(WireEntry));
        for (int k = 0; k < ridingCompanions; ++k) entries[k] = allyCount[k];
        for (int k = 0; k < carried; ++k) {
            const OwnEnemy& le = *outgoing[sent + k];
            entries[ridingCompanions + k] = le.snap;  // as read after the game's update, never re-read here
            std::memcpy(spawns[k].xyz, le.spawnPos, sizeof(spawns[k].xyz));
            spawns[k].spawnSerial = le.spawnSerial;
            spawns[k].heightQ = le.snapScale;
            spawns[k].animTime = le.snapClock;
            spawns[k].extraSet = le.snapExtra;
            spawns[k].clip = le.snapClip;
            spawns[k].groupEntry = le.groupEntry;
            spawns[k].origin = le.id.origin;
        }
        sent += carried;
        const bool finalPart = sent >= enemyCount;
        *header = {kWorldMagic, kWorldProtoRev, NetLinkBuild(), seqNo, nowMs, worldId, roomId, static_cast<std::uint8_t>(entryCount),
                   static_cast<std::uint8_t>(ridingCompanions), g_roomInstance, flagBits,
                   static_cast<std::uint8_t>((partIdx & 0x7F) | (finalPart ? kFinalPartFlag : 0))};
        NetLinkSendRaw(buf, static_cast<int>(sizeof(WorldHeader) + entryCount * sizeof(WireEntry) + carried * sizeof(WireSpawnInfo)));
        ++g_partPacketsSent;
        if (finalPart) {
            if (partIdx > 0) ++g_multiPartFrames;
            g_partsInLastFrame = partIdx + 1;
            break;
        }
    }
}

// ---- Friend side: census log (every 10 s) ----
// A host enemy whose latest entry reads HP 0: dead, though the host's game may list it a while longer (a Nobody's
// M_EX960 can stay 45 s); LinkEnemyPairs kills our copy of it at once.
bool HostEnemyDead(const HostEntity& host) {
    return host.entryTotal != 0 && host.ring[host.entryTotal - 1].e.health == 0;
}

// Friend, every 10 s: how many of the host's living enemies have a counterpart here, and which ones do not (the dead
// ones the host still lists are only counted: they used to read as enemies missing here).
void LogEnemyCensus() {
    int hostEnemies = 0, hostDead = 0;
    for (int i = 0; i < g_hostViewCount; ++i) {
        if (g_hostView[i].entryKind != kKindFoe) continue;
        if (HostEnemyDead(g_hostView[i]))
            ++hostDead;
        else
            ++hostEnemies;
    }
    int pairs = 0, used = 0;
    char leftover[512] = {};
    for (int i = 0; i < g_hostViewCount; ++i) {
        const HostEntity& host = g_hostView[i];
        if (host.entryKind != kKindFoe || HostEnemyDead(host)) continue;
        if (BoundCopyIndex(host) >= 0) {
            ++pairs;
        } else if (used < 400) {
            used += std::snprintf(leftover + used, sizeof(leftover) - used, " host#%u %s(serial %u/%u)", host.netKey,
                                  ModelNameForObjectId(host.objectId), static_cast<unsigned>(host.id.serial),
                                  static_cast<unsigned>(host.id.groupEntry));
        }
    }
    for (int k = 0; k < g_ownCount && used < 400; ++k) {
        const OwnEnemy& mine = g_own[k];
        if (mine.boundNet) continue;
        used += std::snprintf(leftover + used, sizeof(leftover) - used, " ours#%u %s(serial %u/%u)", mine.netKey,
                              ModelNameForObjectId(mine.objectId), static_cast<unsigned>(mine.spawnSerial),
                              static_cast<unsigned>(mine.groupEntry));
    }
    if (hostEnemies == 0 && g_ownCount == 0 && hostDead == 0) return;
    char dead[48] = {};
    if (hostDead) std::snprintf(dead, sizeof dead, "; the host still lists %d dead", hostDead);
    LogLine("world: enemies host %d, ours %d, matched %d (bound)%s%s%s%s", hostEnemies, g_ownCount, pairs, dead,
        g_hostViewPaused ? "; host paused" : "", used ? "; unmatched:" : "", leftover);
}

// How many of our living enemies copy the host's, and which ones still think for themselves and why.
void LogBrainSummary() {
    int living = 0, copying = 0, used = 0;
    char thinking[400] = {};
    for (int k = 0; k < g_ownCount; ++k) {
        const OwnEnemy& le = g_own[k];
        if (le.killDone || le.quietGone) continue;
        ++living;
        if (le.boundNet) {
            ++copying;
            continue;
        }
        if (used < 340)
            used += std::snprintf(thinking + used, sizeof(thinking) - used, " ours#%u %s (%s)", le.netKey,
                                  ModelNameForObjectId(le.objectId), le.parkedAway ? "no host match, parked" : "not bound yet");
    }
    if (living)
        LogLine("world mirror: one brain: %d of our %d enemies copy the host's (their brain off)%s%s", copying, living,
            used ? "; thinking on their own:" : "", thinking);
}

// What the game's removal test looks at for a removed copy that is still around.
struct LingerState {
    std::uint32_t threads, flags120, slotPlaying;
    std::uintptr_t root, fxFirst, fxNewest, slot;
};

bool ReadLingerStateAt(std::uintptr_t body, LingerState& s) {
    s = {};
    __try {
        s.threads = Read<std::uint32_t>(body + 0x5B8);
        s.root = Read<std::uintptr_t>(body + 0x5B0);
        s.fxFirst = Read<std::uintptr_t>(body + 0x80);
        s.fxNewest = Read<std::uintptr_t>(body + 0x98);
        s.flags120 = Read<std::uint32_t>(body + 0x120);
        s.slot = UnpackEntityHandle(Read<std::uint32_t>(body + 0xBB4));
        if (s.slot) s.slotPlaying = Read<std::uint32_t>(s.slot + 0x14);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

bool ReadLingerState(const OwnEnemy& le, LingerState& s) { return ReadLingerStateAt(le.bodyPtr, s); }

// Writes the effect records, newest first, into the text buffer. Record fields: +0x40 the effect, +0x48 its entry
// (effect id at +2), +0x58 age, +0x70 flags, +0x74 handle of the next record. Effect fields: flags +0xC (0x10000
// killed, 0xEFACCAFE freed), part +0x30. A read fault just ends the list.
void DescribeEffectRecords(std::uintptr_t newest, char (&text)[200]) {
    int len = 0;
    __try {
        std::uintptr_t rec = newest;
        for (int shown = 0; rec && shown < 4 && len < 160; ++shown) {
            const std::uintptr_t fx = Read<std::uintptr_t>(rec + 0x40);
            const std::uintptr_t entry = Read<std::uintptr_t>(rec + 0x48);
            len += std::snprintf(text + len, sizeof(text) - len, " [id %d age %.0f flags 0x%X fx 0x%X@%X part %s]",
                                 entry ? Read<std::uint16_t>(entry + 2) : -1, Read<float>(rec + 0x58),
                                 Read<std::uint32_t>(rec + 0x70), fx ? Read<std::uint32_t>(fx + 0xC) : 0,
                                 static_cast<unsigned>(fx ? fx - GameBase() : 0),
                                 fx && Read<std::uintptr_t>(fx + 0x30) ? "yes" : "no");
            rec = UnpackEntityHandle(Read<std::uint32_t>(rec + 0x74));
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Friend, part of the 10 s census: the one-brain summary, then why removed copies are not yet disposed of. The game's
// removal test for them (exe+0x3DAC30) needs no script threads (+0x5B8), no effect records (+0x80 / +0x98) and
// nothing playing in the slot at +0xBB4 (its +0x14).
void TraceOneBrain() {
    LogBrainSummary();
    static int lingerLogs = 0;
    for (int k = 0; k < g_ownCount && lingerLogs < 80; ++k) {
        const OwnEnemy& le = g_own[k];
        if (!le.quietGone || g_frameNo - le.lastSeenFrame > 2) continue;
        LingerState st;
        if (!ReadLingerState(le, st)) continue;
        char records[200] = {};
        DescribeEffectRecords(st.fxNewest, records);
        ++lingerLogs;
        LogLine("world: ours#%u %s removed but still here: script threads %u (root %s), effect records %s/%s, slot %s "
            "(playing 0x%X), +0x120 0x%X;%s", le.netKey, ModelNameForObjectId(le.objectId), st.threads, st.root ? "yes" : "no",
            st.fxFirst ? "yes" : "no", st.fxNewest ? "yes" : "no", st.slot ? "yes" : "no", st.slotPlaying,
            st.flags120, records);
    }
}

// ---- Parity sampler (KH2COOP_PARITY=1 on both PCs; the two PCs' logs are compared line by line) ----
// One log line every 250 ms (KH2COOP_PARITY_MS) of the host's clock, holding the state each tracked enemy's own update
// left behind. The host samples at that time; the friend samples when its playback shows that time
// (NetLinkPlaybackSenderMs), so a host line and a friend line with the same t describe the same moment of the
// host's game. On the friend the mirror writes position, motion and HP of a bound enemy, so those only prove the
// write happened; collision, flags, fade, attack patterns and script threads show what each game's own scripts left
// (under one brain, the replayed calls of the host's). Per-enemy fields: id = the host's enemy number (friend: the host
// enemy it copies, 0 = none), obj = model, ser = spawn serial, hp, pos, mot = motion (bank = from another file's set),
// col = +0x18C, cl = the 8 bytes at +0x5A8 (collision switch at +0x5AC), f120 = +0x120, f9b8 = +0x9B8, fade = +0xA08,
// pat = +0xD10, thr = script threads +0x5B8, f8c8 = +0x8C8 (bit 6: a Shadow's puddle form, trap_obj_shadow_move_start
// / end), sy = height scale +0x34 (mirrored). Friend only: ours = its own number, st = letters for
// b bound, p parked, k killed, v vanished, s brain skipped.
int g_paritySpacingMs = 0;    // sample spacing in ms; 0 = off
int g_parityDumpEvery = 0;  // KH2COOP_PARITY_DUMP=N (research): every N-th sample also logs each enemy's entire actor
std::uint32_t g_parityCounter = 0;
bool g_parityOn = false;
std::uint32_t g_parityHostTime = 0;  // friend: the host time that playback showed for this sample
char g_parityText[12288];
int g_parityUsed = 0, g_parityLines = 0, g_parityLost = 0;

// Friend only: the state letters of an enemy (b bound, p parked, k killed, v vanished, s brain skipped), "-" for none.
void ParityStateLetters(const OwnEnemy& le, char (&text)[8]) {
    text[0] = '-';
    text[1] = 0;
    if (g_isHost) return;
    const struct {
        bool on;
        char letter;
    } states[] = {{le.boundNet != 0, 'b'}, {le.parkedAway, 'p'}, {le.killDone, 'k'}, {le.quietGone, 'v'},
                  {HostWorldSkipsBrain(le.bodyPtr), 's'}};
    int n = 0;
    for (const auto& state : states) {
        if (state.on) text[n++] = state.letter;
    }
    if (n == 0) text[n++] = '-';
    text[n] = 0;
}

// Appends more text to a parity line when it still fits; w grows only then.
void ParityAppend(char* out, int space, int& w, const char* fmt, ...) {
    va_list args;
    va_start(args, fmt);
    const int extra = std::vsnprintf(out + w, space - w, fmt, args);
    va_end(args);
    if (extra > 0 && w + extra < space) w += extra;
}

// Writes the line for one enemy into the shared buffer, in one guarded scope; a fault drops the enemy.
void ParityWriteLine(const OwnEnemy& le, const char* st) {
    const std::uintptr_t a = le.bodyPtr;
    __try {
        const std::uintptr_t row = Read<std::uintptr_t>(a + kActorObjDef);
        const char* model = IsInsideExe(row) ? reinterpret_cast<const char*>(row + 8) : "?";
        const float* xyz = reinterpret_cast<const float*>(a + kActorBodyPtr + kBodyPos);
        char* out = g_parityText + g_parityUsed;
        const int space = static_cast<int>(sizeof(g_parityText)) - g_parityUsed;
        int w = std::snprintf(out, space,
                              " ; id=%u obj=%.15s ser=%u hp=%d pos=%.0f,%.0f,%.0f mot=%d bank=%d col=%02X cl=%016llX "
                              "f120=%X f9b8=%X fade=%.2f pat=%X thr=%u f8c8=%X sy=%.3f",
                              g_isHost ? le.netKey : le.boundNet, model, le.spawnSerial, Hp(a), xyz[0], xyz[1], xyz[2],
                              Read<std::int32_t>(a + kActorAnimId), Read<std::uintptr_t>(a + kActorAnimSet) ? 1 : 0,
                              Read<std::uint8_t>(a + 0x18C), static_cast<unsigned long long>(Read<std::uint64_t>(a + 0x5A8)),
                              Read<std::uint32_t>(a + 0x120), Read<std::uint32_t>(a + kActorFadeBits),
                              Read<float>(a + kActorFadeState), Read<std::uint32_t>(a + 0xD10), Read<std::uint32_t>(a + 0x5B8),
                              Read<std::uint32_t>(a + 0x8C8), Read<float>(a + kActorHeightScale));
        if (w > 0 && w < space) {  // where it is drawn (world matrix row 3) and what it hangs on (+0x6A0)
            const float* drawn = reinterpret_cast<const float*>(a + kActorWorldMtx);
            const std::uintptr_t parent = UnpackEntityHandle(Read<std::uint32_t>(a + 0x6A0));
            char hangsOn[40] = "-";
            if (parent) {
                const std::uintptr_t parentRow = Read<std::uintptr_t>(parent + kActorObjDef);
                std::snprintf(hangsOn, sizeof(hangsOn), "%.15s/%u/%X",
                              IsInsideExe(parentRow) ? reinterpret_cast<const char*>(parentRow + 8) : "?",
                              Read<std::uint16_t>(a + 0x6A4), Read<std::uint16_t>(a + 0x6A6));
            }
            ParityAppend(out, space, w, " drw=%.0f,%.0f,%.0f att=%s", drawn[12], drawn[13], drawn[14], hangsOn);
        }
        if (w > 0 && w < space) {  // the part pools (sheet entries 1..5) as cur/max, '-' = unreadable
            const std::uintptr_t stats = Read<std::uintptr_t>(a + kActorStatSheet);
            int cur[5] = {}, mx[5] = {};
            bool ok[5] = {};
            for (int p = 1; p <= 5; ++p) {
                ok[p - 1] = stats && IsReadableDword(stats + 12 * p + 4);
                if (ok[p - 1]) {
                    cur[p - 1] = Read<std::int32_t>(stats + 12 * p);
                    mx[p - 1] = Read<std::int32_t>(stats + 12 * p + 4);
                }
            }
            char field[96];
            const int n = kh2coop::part_pool::FormatField(field, sizeof(field), cur, mx, ok);
            if (n > 0 && n < static_cast<int>(sizeof(field))) ParityAppend(out, space, w, "%s", field);
        }
        if (w > 0 && w < space && !g_isHost) ParityAppend(out, space, w, " ours=%u st=%s", le.netKey, st);
        if (w > 0 && w < space) {
            g_parityUsed += w;
            ++g_parityLines;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_parityText[g_parityUsed] = 0;
        ++g_parityLost;
    }
}

// Research: logs the first 0xD50 bytes of the actor as hex (which field makes a friend's Shadow look flat).
void ParityDumpActor(const OwnEnemy& le) {
    static char hex[0xD50 * 2 + 1];
    const std::uintptr_t a = le.bodyPtr;
    __try {
        const auto* raw = reinterpret_cast<const std::uint8_t*>(a);
        for (int i = 0; i < 0xD50; ++i) std::snprintf(hex + 2 * i, 3, "%02X", raw[i]);
        LogLine("parity-dump: %c t=%u id=%u at=%llX %s", g_isHost ? 'H' : 'F', g_isHost ? NetLinkNowMs() : g_parityHostTime,
            g_isHost ? le.netKey : le.boundNet, static_cast<unsigned long long>(a - GameBase()), hex);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Adds one enemy's line to the open parity sample.
void ParityAccumulate(const OwnEnemy& le) {
    if (g_parityUsed > static_cast<int>(sizeof(g_parityText)) - 400) {  // the line buffer is full
        ++g_parityLost;
        return;
    }
    if (!g_isHost && g_parityLines == 0) g_parityHostTime = NetLinkPlaybackSenderMs();  // the pose applied just now
    char letters[8];
    ParityStateLetters(le, letters);
    ParityWriteLine(le, letters);
    if (g_parityDumpEvery && g_parityCounter % g_parityDumpEvery == 0) ParityDumpActor(le);
}

// Called after each actor's update while a sample is open: adds that actor to the sample if we track it.
void ParityRecordSample(std::uintptr_t actor) {
    if (!g_parityOn) return;
    const OwnEnemy* local = OwnEnemyFor(actor);
    if (local) ParityAccumulate(*local);
}

// Writes the finished sample's summary line (one per sample, host or friend flavour).
void ParityFlush() {
    float soraPos[3] = {};
    int soraMotion = -1;
    const std::uintptr_t sora = Read<std::uintptr_t>(GameBase() + 0x2A171C8);
    if (sora) {
        std::memcpy(soraPos, reinterpret_cast<const void*>(sora + kActorBodyPtr + kBodyPos), sizeof(soraPos));
        soraMotion = Read<std::int32_t>(sora + kActorAnimId);
    }
    if (g_isHost) {  // the stamp is this frame's packet time (seq + 1): that packet carries these states
        LogLine("parity: H t=%u room=%04X inst=%u seq=%u upd=%u sora=%.0f,%.0f,%.0f,%d n=%d drop=%d%s", NetLinkNowMs(),
            RoomKeyNow(), g_roomInstance, g_packetSeq + 1, g_updatesInFrame, soraPos[0], soraPos[1], soraPos[2], soraMotion,
            g_parityLines, g_parityLost, g_parityText);
        return;
    }
    const int lead = static_cast<int>(g_lastPacketSentMs - g_parityHostTime);
    LogLine("parity: F t=%u room=%04X hroom=%04X hinst=%u seq=%u lead=%d upd=%u sora=%.0f,%.0f,%.0f,%d n=%d drop=%d%s",
        g_parityHostTime, RoomKeyNow(), g_hostViewRoom, g_hostViewInstance, g_lastPacketSeqNo, lead, g_updatesInFrame, soraPos[0],
        soraPos[1], soraPos[2], soraMotion, g_parityLines, g_parityLost, g_parityText);
}

// Once per frame: a sample opened on the previous frame is complete (every actor updated since), so write it out;
// then open a new one when the clock has moved into the next step.
void ParityCheckTick() {
    if (g_parityOn) {
        g_parityOn = false;
        ParityFlush();
    }
    const std::uint32_t clockMs = g_isHost ? NetLinkNowMs() : NetLinkPlaybackSenderMs();
    if (clockMs == 0) return;
    const auto step = clockMs / g_paritySpacingMs;
    if (step == g_parityCounter) return;
    g_parityCounter = step;
    g_parityOn = true;
    g_parityHostTime = clockMs;
    g_parityUsed = 0;
    g_parityLines = 0;
    g_parityLost = 0;
    g_parityText[0] = 0;
}

// Debug (tools/debug_cmd.py bosshp, automated tests): for one second, every boss (model name B_...) is set to this HP
// the next time it updates, each boss once.
int g_bossHpOverride = -1;
std::uint64_t g_bossHpUntilFrame = 0;
std::uintptr_t g_bossHpDone[8];
int g_bossHpDoneCount = 0;

// Test hook (tools/debug_cmd.py bosshp): for about a second, each boss (model name starting B_) gets this HP the next
// time it updates, once per boss.
void LogBossHpDebug(std::uintptr_t actor) {
    if (g_frameNo > g_bossHpUntilFrame) {
        LogLine("world: debug boss HP %d: %d boss(es) set", g_bossHpOverride, g_bossHpDoneCount);
        g_bossHpOverride = -1;
        return;
    }
    if (Read<std::uint32_t>(actor + kActorFaction) != 2 || g_bossHpDoneCount == 8) return;
    std::uintptr_t* const doneEnd = g_bossHpDone + g_bossHpDoneCount;
    if (std::find(g_bossHpDone, doneEnd, actor) != doneEnd) return;  // this one was already set
    const char* model = ModelNameForObjectId(ObjectIdOfActor(actor));
    if (model[0] != 'B' || model[1] != '_') return;
    const std::uintptr_t statsPtr = Read<std::uintptr_t>(actor + kActorStatSheet);
    if (!statsPtr || !IsReadableDword(statsPtr + 4)) return;
    std::int32_t* const health = reinterpret_cast<std::int32_t*>(statsPtr);  // hp[0] current, hp[1] maximum
    const int before = health[0];
    health[0] = (std::min)(g_bossHpOverride, health[1]);
    g_bossHpDone[g_bossHpDoneCount++] = actor;
    LogLine("world: debug boss HP: %s (exe+0x%llX) %d -> %d of %d", model,
        static_cast<unsigned long long>(actor - GameBase()), before, health[0], health[1]);
}

// ---- The game's actor free ----
// exe+0x3B4E80(actor): if +0x9B8 bit 6 is clear, the actor's manager is told to take it (vtable +0x30) and the bit is
// set. From then on the memory can be handed to the next actor the game makes. Table entries that wait for the 30-frame
// ageing would keep the friend's copies of host enemies counted as live (the actor budget runs out in swarm fights), and
// an entry for a reused address could be taken for the new actor. The hook drops every entry that holds the address
// before the real free runs.
constexpr std::uintptr_t kActorFree = 0x3B4E80;
constexpr std::uint8_t kActorFreeBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x8B, 0x81,
                                            0xB8, 0x09, 0x00, 0x00, 0x48, 0x8B, 0xD9, 0xC1};
using PFN_ActorFree = void(__fastcall*)(std::uintptr_t);
PFN_ActorFree g_realActorFree = nullptr;
std::uint32_t g_freeDrops = 0, g_freeLogs = 0, g_freeCalls = 0;

void ForgetActor(std::uintptr_t actor) {
    if (!actor) return;
    int dropped = 0;
    char what[160] = {};
    int len = 0;
    auto note = [&](const char* entryKind) {
        ++dropped;
        if (len < static_cast<int>(sizeof(what)) - 24)
            len += std::snprintf(what + len, sizeof(what) - len, "%s%s", len ? ", " : "", entryKind);
    };
    std::uint16_t netKey = 0;
    entity_id::EntityNetId goneId{};
    std::uint32_t objectId = 0;
    for (int i = 0; i < g_ownCount;) {  // local enemies (host: what we send; friend: the copies and their bindings)
        if (g_own[i].bodyPtr != actor) {
            ++i;
            continue;
        }
        netKey = g_own[i].netKey;
        goneId = g_own[i].id;
        objectId = g_own[i].objectId;
        note(g_own[i].boundNet ? "enemy (bound)" : "enemy");
        CloseEnemyDesync(g_own[i]);
        g_own[i] = g_own[--g_ownCount];
    }
    if (netKey) {  // host: the friend's claims on it can't be applied any more
        for (int i = 0; i < g_claimQueueLen;) {
            if (g_isHost && entity_id::Same(g_claimQueue[i].target, goneId)) {
                g_claimQueue[i] = g_claimQueue[--g_claimQueueLen];
                note("claim");
            } else {
                ++i;
            }
        }
    }
    for (AllyMirror& m : g_allyMirrors)
        if (m.bodyPtr == actor) {
            m = {};
            note("mirror");
        }
    for (LentAlly& b : g_lent)
        if (b.bodyPtr == actor) {
            ReturnLentAlly(b, "the game freed the actor");
            note("borrow");
        }
    for (std::uintptr_t& p : g_limitPartners)
        if (p == actor) {
            p = 0;
            note("partner");
        }
    for (SpawnedFor& m : g_spawnedFor)
        if (m.bodyPtr == actor) {
            m = {};
            note("made-for");
        }
    for (SpawnedCopy& b : g_spawnedCopies)
        if (b.bodyPtr == actor) {
            b = {};
            note("born copy");
        }
    for (int i = 0; i < g_bossHpDoneCount;) {
        if (g_bossHpDone[i] == actor)
            g_bossHpDone[i] = g_bossHpDone[--g_bossHpDoneCount];
        else
            ++i;
    }
    if (g_recdEnemy == actor || g_recdAttacker == actor) g_recdEnemy = g_recdAttacker = 0;  // no recording for this hit
    if (!dropped) return;
    g_freeDrops += dropped;
    if (g_freeLogs++ < 40)
        LogLine("world: the game freed actor exe+0x%llX%s%s (object 0x%X, #%u): dropped %s (%u entries in all)",
            static_cast<unsigned long long>(actor - GameBase()), objectId ? " " : "", objectId ? ModelNameForObjectId(objectId) : "", objectId,
            netKey, what, g_freeDrops);
}

// The numbers of a party member (their stat sheet) outlive the body while the open menu shows them, and keep its handle: the
// game's next change of those numbers would call the freed body. The game itself never frees one while its menu is open; behind a
// live menu (live_menu.cpp) it does, when a friend's Drive Form takes the companion away.
void UnlinkStatSheet(std::uintptr_t actor) {
    constexpr std::uintptr_t kSheetOwner = 0x268;
    const auto resolve = reinterpret_cast<std::uintptr_t(__fastcall*)(std::uint32_t)>(GameBase() + kResolveHandleFn);
    const auto sheet = Read<std::uintptr_t>(actor + kActorStatSheet);
    if (sheet && resolve(Read<std::uint32_t>(sheet + kSheetOwner)) == actor) *reinterpret_cast<std::uint32_t*>(sheet + kSheetOwner) = 0;
}

void __fastcall HookActorFree(std::uintptr_t actor) {
    ++g_freeCalls;
    // The party's side (players, friends, summons) is noted so a script that still holds the handle is caught.
    ScriptCensusNoteFreedActor(actor, "actor free hook", false);
    __try {
        ForgetActor(actor);
        GrabShareForgetActor(actor);
        RideTwinForget(actor);
        BossMoveShareForgetActor(actor);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static int logged = 0;
        if (logged++ < 5) LogLine("world sync: exception while dropping the entries of a freed actor");
    }
    g_realActorFree(actor);  // marks it; the block itself is given back later
    __try {
        UnlinkStatSheet(actor);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static int logged = 0;
        if (logged++ < 5) LogLine("world sync: exception while unlinking a freed actor's stat sheet");
    }
}

}  // namespace

// The party's bodies (Donald, Goofy, guests, Sora copies) are removed by exe+0x3D6770 (world_census.cpp OnPartyRemoval) and never
// reach HookActorFree: without this their entries lived on until the next room, Game Over included.
void HostWorldForgetPartyBody(std::uintptr_t actor) {
    __try {
        ForgetActor(actor);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static int logged = 0;
        if (logged++ < 5) LogLine("world sync: exception while dropping the entries of a removed party body");
    }
}

// The inputs of the game's ready-to-free test (exe+0x3C28F0 -> 3DAC30) of a friend-table actor stuck LEAVING, for the
// FRIEND LIMBO probe in companion_sync.cpp. Reads only (the same readers as the 'removed but still here' census of enemies); false
// when a read faulted. parent = the actor it is attached to (+0x6A0), 0 when none.
bool HostWorldReadFreeTest(std::uintptr_t actor, friend_limbo::View& out, std::uintptr_t& parent, char (&records)[200]) {
    out = {};
    parent = 0;
    records[0] = 0;
    LingerState st;
    if (!ReadLingerStateAt(actor, st)) return false;
    __try {
        out.f120 = st.flags120;
        out.f9b8 = Read<std::uint32_t>(actor + 0x9B8);
        out.fadeBits = Read<std::uint32_t>(actor + 0xA08);
        out.scriptCount = static_cast<std::int32_t>(st.threads);
        out.scriptRoot = st.root;
        out.fxFirst = st.fxFirst;
        out.fxNewest = st.fxNewest;
        out.voiceId = st.slotPlaying;
        for (int k = 0; k < 2; ++k) {
            const std::uintptr_t w = Read<std::uintptr_t>(actor + 0xD60 + 8 * static_cast<std::uintptr_t>(k));
            if (!w) continue;
            out.weapon[k].present = true;
            out.weapon[k].classId = Read<std::uint32_t>(w);
            out.weapon[k].f120 = Read<std::uint32_t>(w + 0x120);
            out.weapon[k].f9b8 = Read<std::uint32_t>(w + 0x9B8);
        }
        parent = UnpackEntityHandle(Read<std::uint32_t>(actor + 0x6A0));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    char text[200] = {};
    DescribeEffectRecords(st.fxNewest, text);
    std::memcpy(records, text, sizeof text);
    return true;
}

void HostWorldDebugBossHp(int health) {
    const std::uint64_t deadline = g_frameNo + 60;
    g_bossHpOverride = health;
    g_bossHpUntilFrame = deadline;
    g_bossHpDoneCount = 0;
    LogLine("world: debug boss HP %d asked for", health);
}

// Reads the world-sync switches from the environment.
static void InitSettings() {
    g_enabled = SettingInt("KH2COOP_WORLD_SYNC", 1) == 1;
    g_traceOn = g_enabled && SettingInt("KH2COOP_ENEMY_TRACE", 0) == 1;
    g_partByteBudget = (std::max)(200, (std::min)(kPartByteBudget, SettingInt("KH2COOP_WORLD_PART_BYTES", kPartByteBudget)));
    g_claimLogOn = g_enabled && SettingInt("KH2COOP_CLAIM_LOG", 0) == 1;
    g_bossReacts = SettingInt("KH2COOP_BOSS_REACT", 1) != 0;
    g_partCensusOn = g_enabled && SettingInt("KH2COOP_PART_CENSUS", 0) == 1;
    g_claimsOnly = g_enabled && SettingInt("KH2COOP_OWN_HITS_ONLY", 1) == 1;
    // Finishing removals (friend only) needs the game's shutdown-start function to be the build we know.
    bool shutdownKnown = false;
    if (g_enabled && SettingInt("KH2COOP_FINISH_REMOVAL", 1) == 1) {
        shutdownKnown = kh2coop::ExeCodeIs(kShutdownStart, kShutdownStartSig, sizeof(kShutdownStartSig));
    }
    g_shutdownWanted = shutdownKnown;
    g_partnerLimitOn = g_enabled && SettingInt("KH2COOP_PARTNER_LIMIT", 1) == 1;
}

// Optional parity sampler (research).
static void InitParity() {
    if (!g_enabled || SettingInt("KH2COOP_PARITY", 0) != 1) return;
    g_paritySpacingMs = (std::max)(50, SettingInt("KH2COOP_PARITY_MS", 250));
    g_parityDumpEvery = (std::max)(0, SettingInt("KH2COOP_PARITY_DUMP", 0));
    LogLine("world sync: parity sampler on, every %d ms of the host's clock", g_paritySpacingMs);
}

// Hooks the game's actor free so a freed actor's table entries go at once. Done once per process.
static void InitFreeHook() {
    static bool hooked = false;
    if (!g_enabled || hooked || SettingInt("KH2COOP_FREE_HOOK", 1) != 1) return;
    hooked = InstallHook(kActorFree, kActorFreeBytes, sizeof(kActorFreeBytes),
                          reinterpret_cast<void*>(HookActorFree), reinterpret_cast<void**>(&g_realActorFree),
                          "actor free (world sync entries dropped)");
}

static void InitSyncModules(bool host) {
    SpawnShareInit(host);
    EnemyReplayInit(host);
    CommandShareInit(host);
    GrabShareInit(host);
    BossMoveShareInit(host);
    LimitShareInit(host);
    LockonSyncInit(host);
    TalkVoteInit(host);
    StorySyncInit(host);
    EnemyScaleInit(host);
    NameTagsInit();
    AllyPlaceInit(host);
    PartyLineupInit(host);
    MissionShareInit(host);
    ChestSyncInit(host);
    StockSyncInit(host);  // after chest sync: it may own the item get
}

void HostWorldInit(bool host) {
    InitSettings();
    InitParity();
    InitFreeHook();
    if (g_enabled) InitSyncModules(host);
    AllyMovesInit(host);
    AllyLeadsInit();
    RikuHoldInit(host);
    static bool madeResendRegistered = false;  // a friend that binds a slot after the entities were made gets this room's records
    if (g_enabled && !madeResendRegistered) {
        madeResendRegistered = true;
        NetLinkRegisterCapsKnown(&EntityMadeResendFor);
    }
    HostWorldSetRole(host);
}

void HostWorldSetRole(bool host) {
    if (!g_enabled) return;
    g_isHost = host;
    AllyMovesSetRole(host);
    RikuHoldSetRole(host);
    g_shutdownReady = g_shutdownWanted && !host;
    if (!host) {
        const char* state = g_shutdownReady                                  ? "on"
                            : SettingInt("KH2COOP_FINISH_REMOVAL", 1) == 1 ? "off (bytes differ)"
                                                                       : "off (FINISH_REMOVAL=0)";
        LogLine("world sync: removed enemies still here after %llu frames get the game's shutdown start: %s",
            static_cast<unsigned long long>(kShutdownGraceFrames), state);
    }
    if (g_claimsOnly)
        LogLine("world sync: the friend's damage counts only through its claims (%s)",
            host ? "hits by the friend's Sora copy take no HP here" : "only hits by our own Sora, summon and Limit are sent");
    {
        const char* partnerNote = !g_partnerLimitOn ? "not shown in the host's game (PARTNER_LIMIT=0)"
                                  : host          ? "played by our companion with its id while the friend's Limit runs"
                                                  : "sent to the host while our Limit runs";
        LogLine("world sync: the friend's Limit partner %s", partnerNote);
    }
    LogLine("world sync: on (%s)", host ? "host: sending companions and enemies"
                                    : "friend: mirroring companions, enemy census");

    // Back to the startup values: no room, no entities, no claims, no borrowed companions, nothing heard from a peer.
    // The epoch only ever counts up, so everything made for the old room or peer is stale.
    ReturnAllLentAllies("the role was set");
    UnbindEveryEnemy("the role was set");
    ++g_roomEpoch;
    g_packetSeq = 0;
    g_curRoomKey = 0xFFFF;
    g_roomInstance = 0;
    g_prevInField = 0;
    g_ownCount = 0;
    g_nextNetKey = 1;
    g_madeEvicted = false;
    g_madeSentCount = 0;
    g_madeRecvCount = 0;
    g_hostViewCount = 0;
    g_hostViewRoom = 0xFFFF;
    g_hostViewInstance = 0xFFFF;
    g_hostViewPaused = false;
    g_lastPacketAtMs = 0;
    g_lastPacketSeqNo = 0;
    g_lastPacketSentMs = 0;
    g_hostNoEnemiesSince = 0;
    g_claimQueueLen = 0;
    g_claimAgeClock = 0;
    std::memset(g_claimIdSeen, 0, sizeof(g_claimIdSeen));
    std::memset(g_spawnedFor, 0, sizeof(g_spawnedFor));
    g_spawnedForNext = 0;
    std::memset(g_spawnedCopies, 0, sizeof(g_spawnedCopies));
    g_spawnedCopiesNext = 0;
    g_ownLimitActive = false;
    g_limitPartners[0] = g_limitPartners[1] = 0;
    for (AllyMirror& m : g_allyMirrors) m = {};
    g_inClaimRecord = false;
    g_recdEnemy = g_recdAttacker = 0;
    g_bossHpOverride = -1;
    g_bossHpDoneCount = 0;
    g_parityOn = false;

    if (g_enabled) {
        SpawnShareSetRole(host);
        EnemyReplaySetRole(host);
        CommandShareSetRole(host);
        GrabShareSetRole(host);
        BossMoveShareSetRole(host);
        LimitShareSetRole(host);
        LockonSyncSetRole(host);
        TalkVoteSetRole(host);
        StorySyncSetRole(host);
        EnemyScaleSetRole(host);
        AllyPlaceSetRole(host);
        PartyLineupSetRole(host);
        MissionShareSetRole(host);
        ChestSyncSetRole(host);
        StockSyncSetRole(host);
    }
}

static bool HostEntityCovered(const HostEntity& host);

// Friend: a host-made object that was gone again within half a second. A crowd's script makes more than the room's actor
// limit takes and the game throws the rest away at once (the 1000 Heartless); building those would only fill our limit.
static void NoteShortLife(const HostEntity& host) {
    static std::uint32_t lines = 0;
    const std::uint64_t frames = g_frameNo - host.firstSeenFrame;
    if (host.entryKind != kKindFoe || host.id.origin != 1 || frames > 34 || lines >= 60) return;
    ++lines;
    LogLine("world: host#%u %s was gone again after %llu frames (HP %d, %s)", host.netKey, ModelNameForObjectId(host.objectId),
        static_cast<unsigned long long>(frames), host.entryTotal ? host.ring[host.entryTotal - 1].e.health : -1,
        HostEntityCovered(host) ? "built here" : "never built here");
}

// Friend: the host moved to another room (or reloaded this one): unbind and forget the old entities.
static void FollowHostRoom(const WorldHeader& h) {
    const std::uint16_t roomId = static_cast<std::uint16_t>(h.worldId << 8 | h.roomId);
    if (roomId == g_hostViewRoom && h.roomInst == g_hostViewInstance) return;
    if (g_hostViewInstance != 0xFFFF) UnbindEveryEnemy("the host's room was reloaded or changed");
    ++g_roomEpoch;
    g_hostViewRoom = roomId;
    g_hostViewInstance = h.roomInst;
    PruneEntityMade();
    g_hostViewCount = 0;
    g_hostFrames.Clear();
    g_logHostCompanions = true;  // listed once the room's first entries have arrived (RefreshAllyMirrors)
}

// Friend: the record of an entity that is known already, or null.
static HostEntity* KnownForEntry(const WireEntry& e) {
    HostEntity* found = LookupRemoteEntity(e.entryKind, e.netKey);
    return found && found->objectId == e.objectId ? found : nullptr;
}

// Friend: finds (or makes) the record for a host entity. Null when the table is full.
static HostEntity* RemoteForEntry(const WireEntry& e) {
    HostEntity* found = LookupRemoteEntity(e.entryKind, e.netKey);
    if (found && found->objectId != e.objectId) {  // the host reused this net id for a new object: only this record starts over
        *found = {};
        found->entryKind = e.entryKind;
        found->netKey = e.netKey;
        found->objectId = e.objectId;
        found->firstSeenFrame = g_frameNo;
        return found;
    }
    if (found) return found;
    if (g_hostViewCount == 64) return nullptr;
    HostEntity* fresh = &g_hostView[g_hostViewCount++];
    *fresh = {};
    fresh->entryKind = e.entryKind;
    fresh->netKey = e.netKey;
    fresh->objectId = e.objectId;
    fresh->firstSeenFrame = g_frameNo;
    return fresh;
}

// Friend: adds one sample to an entity's history (the newest 8 are kept). spawnPointOk false: the spawn block's
// point was out of range; the entity keeps the point it had, and one first seen that way takes its place now (the entry's
// position, checked by IsPlausibleEntry) as the best guess of where it appeared. Not the origin (a wrong bind near 0,0,0)
// and not NaN (with no spawn serial and no copy made for it, a NaN distance is never the nearest, so it would never bind
// and our own copy would stay parked).
static void StoreSample(HostEntity& remote, const WorldHeader& h, const WireEntry& e, const WireSpawnInfo* spawnPos,
    bool spawnPointOk) {
    if (spawnPos) {
        if (spawnPointOk) {
            std::memcpy(remote.spawnPos, spawnPos->xyz, sizeof(remote.spawnPos));
        } else if (remote.entryTotal == 0) {
            std::memcpy(remote.spawnPos, e.xyz, sizeof(remote.spawnPos));
        }
        remote.spawnSerial = spawnPos->spawnSerial;
        const std::uint8_t origin = spawnPos->origin ? 1 : 0;
        remote.id = {h.roomInst, origin ? e.netKey : spawnPos->spawnSerial, spawnPos->groupEntry, origin};
    }
    const bool older = remote.entryTotal && h.seqNo <= remote.lastSeqNo && h.seqNo + 600 > remote.lastSeqNo;
    if (older) return;  // a late sample: keep the newer one
    if (remote.entryTotal == kSamples) {
        std::memmove(&remote.ring[0], &remote.ring[1], (kSamples - 1) * sizeof(HostSample));
        --remote.entryTotal;
    }
    const std::uint16_t heightQ = spawnPos ? spawnPos->heightQ : 0;
    const float animTime = spawnPos ? spawnPos->animTime : 0.0f;
    const std::int32_t extraSet = spawnPos ? spawnPos->extraSet : 0;
    const std::int32_t clip = spawnPos ? spawnPos->clip : 0;
    remote.ring[remote.entryTotal++] = {h.sentAtMs, e, heightQ, animTime, extraSet, clip};
    remote.lastSeqNo = h.seqNo;
}

void HostWorldOnPacket(const char* buf, int n) {
    if (!g_enabled || n < static_cast<int>(sizeof(WorldHeader))) return;
    WorldHeader h;
    std::memcpy(&h, buf, sizeof(h));
    if (h.proto != kWorldProtoRev || h.buildNo != NetLinkBuild()) return;  // the link already warns about build mismatches
    if (g_isHost) {
        // The only thing a friend sends the host here is the pose of its Limit partner.
        const bool partnerOnly =
            h.entryTotal == 1 && h.allyCount == 1 && n == static_cast<int>(sizeof(WorldHeader) + sizeof(WireEntry));
        if (partnerOnly) {
            WireEntry partner;
            std::memcpy(&partner, buf + sizeof(WorldHeader), sizeof(partner));
            OnPartnerDatagram(h, partner);
        }
        return;
    }
    const int companionCount = h.allyCount;
    if (!world_packet_rules::PacketSizeOk(static_cast<std::size_t>(n), sizeof(WorldHeader), h.entryTotal, h.allyCount, sizeof(WireEntry),
            sizeof(WireSpawnInfo), kEntryCap))
        return;
    // Packets can arrive out of order. One older than what we already hold says nothing about the room any more, and brings
    // nothing new to life; but an entity it lists may well have nothing newer yet (the parts of a frame overtake each
    // other), and it may be the part that makes its frame whole. A big jump backwards means the host restarted instead.
    // The parts of one frame share a seq, so only a strictly older seq is late.
    const bool late = g_lastPacketSeqNo && h.seqNo < g_lastPacketSeqNo && h.seqNo + 600 > g_lastPacketSeqNo;
    if (late) {
        if (g_outOfOrderPackets++ < 5) LogLine("world: a late host packet (seq %u, newest %u)", h.seqNo, g_lastPacketSeqNo);
        if ((h.worldId << 8 | h.roomId) != g_hostViewRoom || h.roomInst != g_hostViewInstance) return;
    } else {
        if (h.seqNo < g_lastPacketSeqNo) {  // counted from the start again: nothing kept can be compared with it
            UnbindEveryEnemy("the host's packets count from the start again");
            g_hostViewCount = 0;
            g_hostFrames.Clear();
        }
        g_lastPacketSeqNo = h.seqNo;
        g_lastPacketSentMs = h.sentAtMs;
        NetLinkNoteWorldArrival(h.sentAtMs);  // measurement only (latency line every 30 s)
        FollowHostRoom(h);
        g_hostViewPaused = (h.flagBits & kHdrPaused) != 0;
        g_lastPacketAtMs = NetLinkNowMs();
    }
    if (h.flagBits & kHdrPaused) return;  // the host updated nothing: keep showing the last state
    const auto* entries = reinterpret_cast<const WireEntry*>(buf + sizeof(WorldHeader));
    const auto* spawns = reinterpret_cast<const WireSpawnInfo*>(buf + sizeof(WorldHeader) + h.entryTotal * sizeof(WireEntry));
    for (int i = 0; i < h.entryTotal; ++i) {
        WireEntry e;
        std::memcpy(&e, &entries[i], sizeof(e));
        if (!IsPlausibleEntry(e)) {
            if (g_rejectedSamples++ < 10) LogLine("world: ignored an impossible position from the host (netId %u)", e.netKey);
            HostEntity* known = KnownForEntry(e);
            if (known && h.seqNo > known->lastSeqNo) known->lastSeqNo = h.seqNo;  // no place to show it at, but it is there
            continue;
        }
        // Enemy entries after the companions are each followed by a spawn block. A number out of range there costs only
        // itself: the entry still goes through, or a motionless prop with no motion clock would never reach us.
        const bool carriesSpawn = e.entryKind == kKindFoe && i >= companionCount;
        WireSpawnInfo spawn;
        bool spawnPointOk = true;
        if (carriesSpawn) {
            std::memcpy(&spawn, &spawns[i - companionCount], sizeof(spawn));
            const world_packet_rules::SpawnBlockUse use = world_packet_rules::JudgeSpawnBlock(spawn.xyz, spawn.animTime);
            if (!use.clock) {
                if (g_spawnClocksNotTaken++ < 5)
                    LogLine("world: host#%u's motion clock %g is out of range: the entry is kept, its clock is not followed",
                        e.netKey, static_cast<double>(spawn.animTime));
                spawn.animTime = std::nanf("");  // unknown: FollowHostClock leaves ours alone
            }
            if (!use.spawnPoint) {
                spawnPointOk = false;
                if (g_spawnPointsNotTaken++ < 5)
                    LogLine("world: host#%u's spawn point (%g, %g, %g) is out of range: the entry is kept, the point is not taken "
                        "(its first place stands in for it)", e.netKey, static_cast<double>(spawn.xyz[0]), static_cast<double>(spawn.xyz[1]),
                        static_cast<double>(spawn.xyz[2]));
            }
        }
        HostEntity* remote = late ? KnownForEntry(e) : RemoteForEntry(e);
        if (!remote) continue;
        StoreSample(*remote, h, e, carriesSpawn ? &spawn : nullptr, spawnPointOk);
    }
    // Entities the host stopped reporting (dead, despawned) go once whole frames have left them out.
    g_hostFrames.Part(h.seqNo, h.partIdx & ~kFinalPartFlag, (h.partIdx & kFinalPartFlag) != 0);
    int i = 0;
    while (i < g_hostViewCount) {
        if (!g_hostFrames.Gone(g_hostView[i].lastSeqNo)) {
            ++i;
            continue;
        }
        NoteShortLife(g_hostView[i]);
        g_hostView[i] = g_hostView[--g_hostViewCount];
    }
}

void HostWorldOnEntityMade(const char* buf, int n) {
    if (!g_enabled || g_isHost || n != static_cast<int>(sizeof(entity_id::EntityMadeMsg))) return;
    entity_id::EntityMadeMsg m;
    std::memcpy(&m, buf, sizeof(m));
    if (m.tag != kEntityMadeMagic || m.version != kWorldProtoRev || m.build != NetLinkBuild()) return;
    if (m.id.origin != 1 || m.id.serial == 0) return;
    for (const float coord : m.xyz) {
        if (!std::isfinite(coord) || std::fabs(coord) > 1000000.0f) return;
    }
    if (!std::isfinite(m.yaw) || std::fabs(m.yaw) >= 100.0f) return;
    if (FindEntityMade(m.id)) return;  // a resend: already stored
    if (g_madeRecvCount == kEntityMadeCap) DropMadeRecord(g_madeRecv, g_madeRecvCount, HostListsAlive);
    g_madeRecv[g_madeRecvCount++] = m;
    if (g_madeRecvLogs++ < 200)
        LogLine("world: entity made by the host: %s#%u (object 0x%X) at (%.0f, %.0f, %.0f)", ModelNameForObjectId(m.objectId),
            static_cast<unsigned>(m.id.serial), m.objectId, static_cast<double>(m.xyz[0]), static_cast<double>(m.xyz[1]),
            static_cast<double>(m.xyz[2]));
}

void HostWorldOnParts(const char* buf, int n) {
    if (!g_enabled || g_isHost || n < static_cast<int>(sizeof(PartHpHeader))) return;
    PartHpHeader h;
    std::memcpy(&h, buf, sizeof(h));
    if (h.tag != kPartHpMagic || h.buildNo != NetLinkBuild() || h.entryTotal > 8 ||
        n != static_cast<int>(sizeof(PartHpHeader) + h.entryTotal * sizeof(PartHpItem)) || h.roomPacked != g_hostViewRoom ||
        h.roomInst != g_hostViewInstance)
        return;
    for (int i = 0; i < h.entryTotal; ++i) {
        PartHpItem it;
        std::memcpy(&it, buf + sizeof(PartHpHeader) + i * sizeof(PartHpItem), sizeof(it));
        if (HostEntity* r = LookupRemoteById(it.id)) {
            std::memcpy(r->partHp, it.health, sizeof(r->partHp));
            r->partHpKnown = true;
        }
    }
}

// Host: is this claim from a real friend, for this room, and well formed?
static bool ClaimAcceptable(const HitClaim& c, unsigned senderId) {
    if (senderId >= NetLinkPlayerCount() || senderId == NetLinkPlayerId() || senderId >= kPartyPlayerCount)
        return false;
    if (c.tag != kHitClaimMagic || c.proto != kWorldProtoRev || c.buildNo != NetLinkBuild()) return false;
    ++g_claimsRecv[senderId];
    if (c.roomPacked != RoomKeyNow()) {
        ++g_claimsRejectedRoom;
        return false;
    }
    if (!entity_id::ClaimTargetsRoom(c.target, g_roomInstance)) {
        if (++g_claimsRejectedInst <= 20)
            LogLine("world: a claim from player %u on #%u refused: made for load %u of this room, we are on load %u (%u so far)",
                senderId + 1, static_cast<unsigned>(c.target.serial), c.target.roomInstance, g_roomInstance, g_claimsRejectedInst);
        return false;
    }
    if (c.claimSerial == 0 || c.target.serial == 0) return false;
    if (!claim_rules::ClaimNumbersOk(c.dmg, c.reaction, c.statIdx, kPartSlotCount, c.details.attack != 0 && c.statIdx == 0)) return false;
    if (g_claimQueueLen == kClaimQueueCap) {
        ++g_claimsRejectedFull;
        return false;
    }
    return true;
}

void HostWorldOnClaim(const char* buf, int n) {
    if (!g_enabled || !g_isHost || n != static_cast<int>(sizeof(HitClaim))) return;
    HitClaim c;
    std::memcpy(&c, buf, sizeof(c));
    const unsigned senderId = NetLinkReceivePlayerId();
    if (!ClaimAcceptable(c, senderId)) return;
    // Only a fully valid claim may use up its sequence number, so a rejected copy never makes a later retry look like
    // a duplicate.
    if (!ClaimIsNew(senderId, c.claimSerial)) {
        ++g_claimsDupRecv;
        return;
    }
    ++g_claimsAccepted;
    g_claimQueue[g_claimQueueLen++] = {static_cast<std::uint8_t>(senderId), c.target, c.dmg, c.reaction, c.statIdx, c.details, g_claimAgeClock};
}

// Host side of the per-actor step: apply the friends' claims and drive a borrowed companion.
static void HostAfterUpdate(std::uintptr_t actor) {
    if (g_claimQueueLen) {
        OwnEnemy* enemy = OwnEnemyFor(actor);
        if (enemy) ApplyEnemyClaims(*enemy);
    }
    // not on one at 0 HP; -1 = it has none at all (a gift box)
    if (const OwnEnemy* enemy = OwnEnemyFor(actor); enemy && !BeingRemoved(actor) && Hp(actor) != 0) HitLandEnemyUpdated(actor);
    LentAlly* borrow = LentAllyFor(actor);
    if (borrow && HostWorldSkipAi(actor)) ApplyLentAllyState(*borrow);  // the friend's Limit partner
    ParityRecordSample(actor);
}

// Friend side of the per-actor step: write the host's state onto mirrored companions and bound enemies.
static void FriendAfterUpdate(std::uintptr_t actor) {
    AllyMirror* mirror = AllyMirrorFor(actor);
    if (mirror && HostWorldSkipAi(actor)) ApplyAllyMirrorState(*mirror);  // not while our own Limit runs
    if (OwnEnemy* enemy = OwnEnemyFor(actor)) {
        if (enemy->killQueued) ApplyDeferredKill(*enemy);
        CompleteEnemyRemoval(*enemy);
        const bool followsHost = enemy->boundNet || enemy->parkedAway;
        if (followsHost && !OwnsBrainOf(enemy->bodyPtr)) ApplyRemoteEnemyState(*enemy);
    }
    ParityRecordSample(actor);
}

void HostWorldAfterUpdate(std::uintptr_t actor) {
    if (g_bossHpOverride >= 0) LogBossHpDebug(actor);
    if (!g_enabled) return;
    ++g_updatesInFrame;
    const std::uint16_t roomKey = RoomKeyNow();
    if (roomKey != g_curRoomKey) ClearRoomState(roomKey);
    const std::uint32_t team = Read<std::uint32_t>(actor + kActorFaction);
    const bool trackable = HostWorldRuns(actor);
    // An actor the game freed during this very update is not tracked again: that would undo what the free hook dropped.
    if (trackable && !(Read<std::uint32_t>(actor + kActorFadeBits) & kActorFreedBit)) TrackEnemyActor(actor);
    if (team == 2) EnemyScaleSeen(actor);  // more HP with a bigger party (enemy_scale.cpp)
    if (g_isHost)
        HostAfterUpdate(actor);
    else
        FriendAfterUpdate(actor);
}

// Drops the claims a player had queued here.
static void DropClaimsOf(unsigned playerId) {
    int i = 0;
    while (i < g_claimQueueLen) {
        if (g_claimQueue[i].senderId != playerId) {
            ++i;
            continue;
        }
        g_claimQueue[i] = g_claimQueue[--g_claimQueueLen];
    }
}

void HostWorldOnPeerRestart(unsigned playerId) {
    if (!g_enabled) return;
    // Only a friend mirrors the host's world, so only the host's new game empties it. The host keeps its room epoch: its
    // made entities are sent to the new game under it.
    const bool worldRestarts = peer_restart::HostIsNew(playerId, g_isHost);
    if (worldRestarts) {
        g_hostViewCount = 0;
        g_hostViewRoom = 0xFFFF;
        g_hostViewInstance = 0xFFFF;
        g_madeRecvCount = 0;
        g_madeEvicted = false;
        g_lastPacketSeqNo = 0;
        ++g_roomEpoch;
        AllyMovesSetRole(false);
    }
    constexpr std::size_t seenSlots = sizeof(g_claimIdSeen) / sizeof(g_claimIdSeen[0]);
    if (playerId < seenSlots) {
        g_claimIdSeen[playerId] = {};
        DropClaimsOf(playerId);
        for (LentAlly& b : g_lent) {
            if (b.bodyPtr && b.linkPeer == playerId) ReturnLentAlly(b, "that player restarted");
        }
    }
    if (worldRestarts) UnbindEveryEnemy("the other game restarted");
}

bool HostWorldOn() { return g_enabled; }

bool HostWorldHostPresent() { return g_enabled && !g_isHost && IsHostDataFresh(); }

std::uint32_t HostWorldEpoch() { return g_roomEpoch; }

int HostWorldHostEnemies(HostEnemy* out, int max) {
    if (!HostWorldHostPresent() || g_hostViewPaused) return 0;
    int written = 0;
    for (int i = 0; i < g_hostViewCount && written < max; ++i) {
        const HostEntity& r = g_hostView[i];
        if (r.entryKind != kKindFoe || r.entryTotal == 0 || !r.spawnSerial) continue;
        const WireEntry& now = r.ring[r.entryTotal - 1].e;
        // Only dead ones (HP 0) are left out. Field objects report HP -1 and must still be made: Armored Xemnas II's
        // shield-break buildings (serials 22-26) were once skipped and never appeared in the friend's game.
        if (now.health == 0) continue;
        if (HasNewerListing(r)) continue;
        out[written++] = {r.spawnSerial, r.objectId, {now.xyz[0], now.xyz[1], now.xyz[2]}, 0.0f, r.id, r.netKey};
    }
    return written;
}

// True when one of our own enemies is already bound to this host entity, or is made for it and will bind.
static bool HostEntityCovered(const HostEntity& host) {
    for (int k = 0; k < g_ownCount; ++k) {
        const OwnEnemy& ours = g_own[k];
        if (ours.killDone) continue;
        if (ours.boundNet == host.netKey) return true;
        if (ours.boundNet || ours.objectId != host.objectId) continue;
        if (MadeForHost(ours.bodyPtr, host)) return true;
    }
    return false;
}

// One of ours was built for it and still stands, but isn't an enemy here (a neutral one never enters the table and
// can't be tied). Another one would only stand beside it, again and again.
static bool OursStandsLoose(const HostEntity& host) {
    for (SpawnedFor& made : g_spawnedFor) {
        if (!made.bodyPtr || made.epochTag != g_roomEpoch || !entity_id::Same(made.id, host.id) || OwnEnemyFor(made.bodyPtr)) continue;
        if (!made.toldLoose) {
            made.toldLoose = true;
            LogLine("world: ours for host#%u %s still stands untied (team %u): no second one", host.netKey,
                ModelNameForObjectId(host.objectId), Read<std::uint32_t>(made.bodyPtr + kActorFaction));
        }
        return true;
    }
    return false;
}

bool HostWorldListsMade(std::uint16_t serial) { return HostListsAlive({g_hostViewInstance, serial, 0, 1}); }

int HostWorldHostUnmatched(HostEnemy* out, int max) {
    if (!HostWorldHostPresent() || g_hostViewPaused) return 0;
    int written = 0;
    for (int i = 0; i < g_hostViewCount && written < max; ++i) {
        const HostEntity& host = g_hostView[i];
        if (host.entryKind != kKindFoe || host.entryTotal == 0 || host.spawnSerial || host.id.origin != 1) continue;  // serial ones go through spawn_sync
        if (host.objectId & 0xF0000000u) continue;                                   // event actors, special ids
        const WireEntry& now = host.ring[host.entryTotal - 1].e;
        if (now.health == 0) continue;                     // LinkEnemyPairs skips dead ones too
        if (g_frameNo - host.firstSeenFrame < g_madeKinds.WaitFrames(host.objectId)) continue;  // one of ours may appear and bind first
        if (HostEntityCovered(host) || OursStandsLoose(host)) continue;
        // Made only from the host's own record of it (entity_id::NoBind::MakeFromHostRecord); with none it is a reported difference.
        const entity_id::EntityMadeMsg* made = FindEntityMade(host.id);
        if (!made) continue;
        out[written++] = {0, made->objectId, {made->xyz[0], made->xyz[1], made->xyz[2]}, made->yaw, host.id, host.netKey,
                          {made->arg[0], made->arg[1]}};
    }
    return written;
}

void HostWorldMadeFor(std::uintptr_t actor, const entity_id::EntityNetId& id, const std::int32_t (&arg)[2]) {
    if (!actor) return;
    // Before its script runs for the first time: that is when it reads which helper it is.
    std::memcpy(reinterpret_cast<void*>(actor + kActorArg1), arg, sizeof(arg));
    // Ring of the last 32 records; the oldest is overwritten.
    const auto slot = g_spawnedForNext++ % 32;
    g_spawnedFor[slot] = {actor, id, g_roomEpoch};
    if (g_enabled && !g_isHost) {
        RegisterNewlyBorn(actor, "made for a host object");
        g_madeKinds.Built(ObjectIdOfActor(actor));
    }
}

void HostWorldScriptMade(std::uintptr_t actor, std::uintptr_t maker) {
    if (!g_enabled || g_isHost) return;
    if (!actor || !maker || !IsHostDataFresh()) return;
    __try {
        // Whatever one of our copies of a host enemy spawns is a copy too.
        if (HostWorldSkipsBrain(maker)) RegisterNewlyBorn(actor, "made by our copy of a host enemy");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

bool HostWorldSkipsBrain(std::uintptr_t actor) {
    if (!g_enabled || g_isHost) return false;
    OwnEnemy* le = OwnEnemyFor(actor);
    if (!le) return IsStillSpawning(actor);  // untracked: a copy since birth waits for its bind
    // Removed without dying: the brain stays off until the game frees the actor (giving it back at removal once let a
    // held script start twice and crash on freed memory).
    if (le->quietGone) return true;
    if (le->boundNet || le->killDone)
        return le->boundNet && !le->killDone && !OwnsBrainOf(actor) && !BrainRunsPlaceFollows(actor);
    return IsStillSpawning(actor);
}

int HostWorldHostTargetOf(std::uintptr_t actor) {
    if (!g_enabled || g_isHost || !IsHostDataFresh()) return 0;
    OwnEnemy* le = OwnEnemyFor(actor);
    if (!le) return 0;
    const bool followingHost = le->boundNet && !le->killDone && !le->parkedAway;
    return followingHost ? le->targetOfHost : 0;
}

bool HostWorldRuns(std::uintptr_t actor) {
    const std::uint32_t team = Read<std::uint32_t>(actor + kActorFaction);
    if (team != 1) return team == 2 || team == 3;
    return story_helper::HostRuns(team, ObjectIdOfActor(actor), SessionSettingInt("KH2COOP_SHARE_HELPERS", 1) != 0);
}

std::uint16_t HostWorldSpawnSerial(std::uintptr_t actor) {
    __try {
        return SpawnSerialOf(actor);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

std::uint32_t WorldRoomInstance() { return g_roomInstance; }

std::uint16_t HostWorldNetIdOf(std::uintptr_t actor, std::uint16_t* roomInst) {
    if (roomInst) *roomInst = g_roomInstance;
    if (!g_enabled || !g_isHost) return 0;
    const OwnEnemy* le = OwnEnemyFor(actor);
    if (!le) return 0;
    return le->netKey;
}

std::uint16_t HostWorldBoundTo(std::uintptr_t actor, std::uint16_t* hostInstance) {
    if (hostInstance) *hostInstance = g_hostViewInstance;
    if (!g_enabled || g_isHost) return 0;
    const OwnEnemy* le = OwnEnemyFor(actor);
    if (!le || le->killDone) return 0;
    return le->boundNet;
}

std::uintptr_t HostWorldHostActor(std::uint16_t netKey, std::uint16_t roomInst) {
    if (!g_enabled || !g_isHost || !netKey || roomInst != g_roomInstance) return 0;
    for (const OwnEnemy* it = g_own; it != g_own + g_ownCount; ++it) {
        if (it->netKey == netKey && !it->killDone) return it->bodyPtr;
    }
    return 0;
}

std::uintptr_t HostWorldBoundActor(std::uint16_t hostNetId, std::uint16_t hostInstance) {
    if (!g_enabled || g_isHost || !hostNetId || hostInstance != g_hostViewInstance) return 0;
    for (const OwnEnemy* it = g_own; it != g_own + g_ownCount; ++it) {
        if (it->boundNet == hostNetId && !it->killDone) return it->bodyPtr;
    }
    return 0;
}

bool HostWorldSkipAi(std::uintptr_t actor) {
    if (!g_enabled || !actor) return false;
    // Host: our companion standing in for the friend's Limit partner, unless our own Limit needs it right now.
    if (g_isHost) return LentAllyFor(actor) != nullptr && !OwnLimitInProgress();
    // Friend: a companion mirrored from the host is driven by the host, except during our own Limit (this includes
    // the frame the Limit starts, before RefreshAllyMirrors lets the companions go).
    return AllyMirrorFor(actor) != nullptr && !OwnLimitInProgress() && !IsHeldByScript(actor);
}

void HostWorldOurLimitPartner(std::uintptr_t actor) {
    const int slot = CompanionSlotIndex(actor);
    if (!g_enabled || g_isHost || !g_partnerLimitOn || slot < 0) return;
    if (actor == g_limitPartners[slot] || !OwnLimitInProgress()) return;
    g_limitPartners[slot] = actor;
    LogLine("world: our Limit plays its partner's part on %s: its pose goes to the host until the Limit ends",
        ModelNameForObjectId(ObjectIdOfActor(actor)));
}

std::uintptr_t HostWorldMirroredCompanion(std::uint32_t objectId, int forPeer) {
    if (!g_enabled) return 0;
    if (g_isHost) {
        for (const LentAlly& b : g_lent) {
            if (!b.bodyPtr || b.objectId != objectId) continue;
            if (forPeer >= 0 && b.linkPeer != forPeer) continue;  // another player's Limit owns this companion now
            if (HostWorldSkipAi(b.bodyPtr)) return b.bodyPtr;
        }
        return 0;
    }
    for (const AllyMirror& m : g_allyMirrors) {
        if (!m.bodyPtr || !HostWorldSkipAi(m.bodyPtr)) continue;
        if (ObjectIdOfActor(m.bodyPtr) == objectId) return m.bodyPtr;
    }
    return 0;
}

bool IsBossModel(std::uint32_t objectId) { return ModelNameForObjectId(objectId)[0] == 'B'; }

int NewestHostMotion(const OwnEnemy& le) {
    const HostEntity* host = LookupRemoteEntity(kKindFoe, le.boundNet);
    return host && host->entryTotal > 0 ? static_cast<int>(host->ring[host->entryTotal - 1].e.animId) : -1;
}

bool HostWorldBlocksMotion(std::uintptr_t actor, int animId) {
    if (HostWorldSkipAi(actor)) return !AllyMovesLetMotion(actor, animId);
    if (!g_enabled || g_isHost) return false;
    OwnEnemy* le = OwnEnemyFor(actor);
    if (!le || !(le->boundNet || le->parkedAway) || le->killDone || OwnsBrainOf(actor) || BrainRunsPlaceFollows(actor))
        return false;
    // The first new motion asked for in the step of our own hit is its reaction: it plays now (FollowOwnReaction). The
    // game's request for the motion an actor already plays (made every frame) is not one: a hit that causes no reaction
    // lets nothing through.
    const std::int32_t playingNow = Read<std::int32_t>(actor + kActorAnimId);
    if (le->boundNet && !le->parkedAway && le->ownHitFrame == g_frameNo && !le->ownHitReactLet && animId >= 0 &&
        animId != playingNow && ProxyHasMotion(actor, animId)) {
        le->ownHitReactLet = true;  // one per hit: what a boss asks for after a refused one is its script's guard or dodge
        if (IsBossModel(le->objectId) && !own_react::BossMayStart(animId, playingNow, NewestHostMotion(*le))) {
            ++g_bossReactsLeft;
            if (g_traceOn)
                LogLine("trace: enemy #%u: our own hit's reaction motion %d left to the host's game (a boss, it plays %d, the "
                    "host's %d)", le->netKey, animId, playingNow, NewestHostMotion(*le));
            return true;
        }
        own_react::Start(le->ownReact, animId, GetTickCount64());
        ++g_ownReactsLet;
        if (g_traceOn)
            LogLine("trace: enemy #%u: our own hit's reaction motion %d let through (it plays %d)", le->netKey, animId,
                playingNow);
        return false;
    }
    if (g_traceOn) {
        const std::int32_t playing = Read<std::int32_t>(actor + kActorAnimId);
        if (animId != playing && animId != le->traceTries) {
            LogLine("trace: enemy #%u: its own AI asked for motion %d (blocked; it plays %d)", le->netKey, animId, playing);
            le->traceTries = animId;
        }
    }
    return true;
}

// Who dealt a hit on a bound enemy. Friend side: the first kFirstForeignSrc kinds are ours and become claims. Hits by the
// host's Sora copy, by companions mirrored from the host (outside our own Limit), by enemies, by turrets (F_HB020,
// team 3) and by other allies also happen in the host's game, so those are dropped here.
enum HitSource { kSrcSora, kSrcSummon, kSrcLimit, kSrcUnknown, kSrcCopy, kSrcAlly, kSrcEnemy, kSrcTurret, kSrcOther,
               kSrcCount };
constexpr int kFirstForeignSrc = kSrcCopy;
const char* const kSrcLabel[kSrcCount] = {
    "our Sora", "our summon", "our Limit", "unknown", "the Sora copy",
    "a companion", "an enemy",
    "a turret", "another ally"};
std::uint32_t g_srcTally[kSrcCount] = {}, g_srcTallyLogged = 0;
std::uint32_t g_copyHitDrops = 0, g_copyHitDropLogs = 0, g_copyDmgDrops = 0;
// Hits by the copy while an enemy's script holds it (a grab, or a reaction command the friend pressed; for example Data
// Xigbar's sniper shots, made by his script and credited to the copy) only happen in our game, so they are counted here;
// the friend's game sends no claims meanwhile (GrabShareOurSoraHeld). Claims the friend held back are counted too.
std::uint32_t g_heldHitCount = 0, g_heldHitDmg = 0, g_heldClaimDrops = 0;
constexpr std::uintptr_t kSummonState = ::kh2coop::offsets::kSummonState;  // u32; 2 = a summon is out (puppet.cpp)

// The ship our Sora rides in the ship fight (TWTNW eh22): its Attack, Laser and Megalaser hits are the ship's, not
// our Sora's (each game has its own, steered by its own player). Treated as 'another ally' they would never be claimed.
constexpr std::uint32_t kObjOurShip = 0x841;  // B_EX270_SIDECAR

int SideOfHitter(std::uintptr_t who, bool known) {
    if (!known || !who) return kSrcUnknown;
    // The player's own Sora, in any form.
    if (who == Read<std::uintptr_t>(GameBase() + 0x2A171C8)) return kSrcSora;
    const std::uint32_t team = Read<std::uint32_t>(who + ::kh2coop::actor_field::kTeam);
    if (ObjectIdOfActor(who) == kObjOurShip && team == 1 && !RideTwinRiderOf(who)) return kSrcSora;
    if (RideTwinRiderOf(who) || who == ProxyCloneActor() || PartyPeerForActor(who) >= 0) return kSrcCopy;
    if (SummonSyncIsStandIn(who)) return kSrcCopy;  // another player's summon shown here: its game claims its hits
    const bool ourLimit = ProxyOurLimitActive() || ProxyLimitCommand();
    // A companion mirrored from the host: during our own Limit it is the partner, which runs locally.
    if (AllyMirrorFor(who)) return ourLimit ? kSrcLimit : kSrcAlly;
    if (team == 1 && OwnEnemyFor(who)) return kSrcAlly;  // a story helper the host's game runs (story_helper_rules.hpp)
    switch (team) {
        case 2: return kSrcEnemy;
        case 3: return kSrcTurret;
        case 1:
            if (Read<std::uint32_t>(GameBase() + kSummonState) == 2) return kSrcSummon;
            if (ourLimit) return kSrcLimit;
            break;
        default: break;
    }
    return kSrcOther;
}

// Optional research log (KH2COOP_CLAIM_LOG=1): who dealt each hit on an enemy. "stale" means no attacker was recorded
// for this hit, so the enemy's last attacker (enemy+0xD38) is shown instead.
std::uint32_t g_claimLogLines = 0;

std::uintptr_t LastAttackerOf(std::uintptr_t enemy) {
    const std::uint32_t handle = Read<std::uint32_t>(enemy + 0xD38);
    if (!(handle & 0x80000000u)) return 0;
    const std::uint32_t tableIndex = (handle >> 25) & 0x3F;
    const std::uintptr_t base = Read<std::uintptr_t>(GameBase() + 0x2B0D720 + 8 * tableIndex);
    return base | (handle & 0x1FFFFFF);
}

const char* AttackerKindLabel(std::uintptr_t who) {
    if (!who) return "none";
    if (who == Read<std::uintptr_t>(GameBase() + 0x2A171C8)) return "our Sora";
    if (who == ProxyCloneActor()) return "the Sora copy";
    if (PartyPeerForActor(who) >= 0) return "a remote player's Sora";
    return AllyMirrorFor(who) ? "a companion" : "other";
}

// Offset of an attacker's address from the exe base, 0 when there is none (for the research logs).
static unsigned long long AttackerOffset(std::uintptr_t who) {
    return static_cast<unsigned long long>(who ? who - GameBase() : 0);
}

// An attacker's team, -1 when there is none.
static int AttackerTeam(std::uintptr_t who) { return who ? static_cast<int>(Read<std::uint32_t>(who + ::kh2coop::actor_field::kTeam)) : -1; }

// Host side: log the HP our enemies lose in our own game, and who hit them here.
void TraceHostHit(std::uintptr_t enemy, int dmg, std::uintptr_t who, bool known, bool dropped) {
    if (g_claimLogLines >= 300 || Read<std::uint32_t>(enemy + ::kh2coop::actor_field::kTeam) != 2) return;
    ++g_claimLogLines;
    if (!known) who = LastAttackerOf(enemy);
    const char* attackerModel = who ? ModelNameForObjectId(ObjectIdOfActor(who)) : "-";
    LogLine("hit: %s exe+0x%llX -%d, attacker %s exe+0x%llX %s team %d%s%s", ModelNameForObjectId(ObjectIdOfActor(enemy)),
        static_cast<unsigned long long>(enemy - GameBase()), dmg, AttackerKindLabel(who), AttackerOffset(who),
        attackerModel, AttackerTeam(who), known ? "" : " (stale)",
        dropped ? " (dropped: the friend's claims carry it)" : "");
}

void TraceClaimAttacker(const OwnEnemy& le, int dmg, std::uintptr_t who, bool known, int side, bool sent) {
    if (g_claimLogLines >= 1000) return;
    ++g_claimLogLines;
    if (!known) who = LastAttackerOf(le.bodyPtr);
    const char* attackerModel = who ? ModelNameForObjectId(ObjectIdOfActor(who)) : "-";
    LogLine("claim: our#%u %s -%d, attacker %s exe+0x%llX %s team %d%s: %s (%s)", le.netKey, ModelNameForObjectId(le.objectId), dmg,
        AttackerKindLabel(who), AttackerOffset(who), attackerModel, AttackerTeam(who), known ? "" : " (stale)",
        sent ? "sent" : "dropped", kSrcLabel[side]);
}

// Host side of the damage gate: the friend's own Sora copy (and any other remote player) hits here are counted by the
// friend's game and arrive as claims, so they are dropped.
void LogHostCopyDrops() {
    const std::uint32_t tally = g_copyHitDrops + g_heldHitCount;
    if (tally == g_copyHitDropLogs) return;
    g_copyHitDropLogs = tally;
    LogLine("world: hits by the friend's Sora copy dropped here so far: %u (%u damage; its claims carry them); "
        "counted while a script held it: %u (%u damage)", g_copyHitDrops, g_copyDmgDrops, g_heldHitCount,
        g_heldHitDmg);
}

void LogFriendHitSides() {
    std::uint32_t sum = 0;
    for (std::uint32_t entryTotal : g_srcTally) sum += entryTotal;
    if (sum == g_srcTallyLogged) return;
    g_srcTallyLogged = sum;
    char text[400];
    int used = 0;
    for (int side = 0; side < kSrcCount && used < static_cast<int>(sizeof(text)) - 40; ++side) {
        if (g_srcTally[side] == 0) continue;
        const char* separator = used ? ", " : "";
        used += std::snprintf(text + used, sizeof(text) - used, "%s%s %u", separator, kSrcLabel[side],
                              g_srcTally[side]);
    }
    LogLine("world: hits on bound enemies so far by attacker (claimed: our Sora, summon, Limit, unknown%s): %s",
        g_claimsOnly ? "; the rest dropped" : "; all claimed, KH2COOP_OWN_HITS_ONLY=0", text);
}

void TraceHitSides() {
    if (g_isHost) {
        LogHostCopyDrops();
        HitLandStats();
    } else
        LogFriendHitSides();
}

void HostWorldAttackerRecorded(std::uintptr_t enemy, std::uintptr_t attacker) {
    if (g_inClaimRecord) return;  // a claim being applied by us must not replace the record
    g_recdEnemy = enemy;
    g_recdAttacker = attacker;
}

bool HostBlocksHit(std::uintptr_t actor, int dmg, std::uintptr_t who, bool known) {
    if (HostWorldSkipAi(actor)) {  // our companion plays a Limit in the friend's game: nothing hurts it here
        ++g_partnerDmgDrops;
        return true;
    }
    // The friend's Sora copy replays the friend's attacks on this machine, and the friend's game claims the hits it
    // saw (including its Limit partner's, which our companion replays).
    LentAlly* borrowed = known && who ? LentAllyFor(who) : nullptr;
    const bool morePlayers = NetLinkPlayerCount() > 2;
    const bool partyRemoteSora = morePlayers && known && who && PartyPeerForActor(who) >= 0;
    const bool partyBorrowedPartner = morePlayers && borrowed && borrowed->linkPeer < NetLinkPlayerCount() &&
                                      borrowed->linkPeer != NetLinkPlayerId();
    const bool remoteAttacker =
        g_claimsOnly && known && who &&
        (who == ProxyCloneActor() || PartyPeerForActor(who) >= 0 || RideTwinRiderOf(who) || borrowed);
    // Another player's summon shown here (summon_sync.cpp): it only moves as its player's game says, which claims the
    // real hits; a hit it lands here would count twice.
    const bool remoteSummon = known && who && SummonSyncIsStandIn(who);
    bool drop = remoteAttacker || partyRemoteSora || partyBorrowedPartner || remoteSummon;
    // A script holds the copy: only counted here (its player's game sends no claims meanwhile). Any player's copy, not
    // only the canonical one: a grabbed third player's hits would otherwise be dropped here and by his game.
    // A script's strike for the command that player pressed counts here as well: their game doesn't run that script.
    if (drop && who && (HitLandIsStrike() || GrabShareActorHeld(who))) {
        drop = false;
        ++g_heldHitCount;
        g_heldHitDmg += dmg;
        LogLine("world: player %d's Sora copy hit %s for %d while a script held it or struck for it: counted here (%u so far)",
            PartyPeerForActor(who) >= 0 ? PartyPeerForActor(who) + 1 : 2,  // two players: the friend is player 2
            ModelNameForObjectId(ObjectIdOfActor(actor)), dmg, g_heldHitCount);
    }
    if (drop) {
        ++g_copyHitDrops;
        g_copyDmgDrops += dmg;
    }
    if (g_claimLogOn) TraceHostHit(actor, dmg, who, known, drop);
    return drop;
}

// An enemy running its own brain for a shared move (Final Xemnas's desperation move) plays the move on our Sora, so
// our hits count locally and are not claimed. His script frees our Sora only after the last hit of the move lowers
// his HP (98 -> 1), so hits must not be blocked outright. A hit that would kill him leaves 1 HP: the death is the
// host's.
bool OwnBrainHit(const OwnEnemy& le, std::uintptr_t actor, int dmg, int reaction) {
    const int health = Hp(actor);
    if (health > 0 && dmg >= health) {
        ProxyApplyHp(actor, 1 - health, reaction);
        LogLine("world: our#%u %s runs its own brain: our hit for %d left it at 1 HP (its death is the host's)",
            le.netKey, ModelNameForObjectId(le.objectId), dmg);
        return true;
    }
    LogLine("world: our#%u %s runs its own brain: our hit for %d counts here (HP %d -> %d), not claimed",
        le.netKey, ModelNameForObjectId(le.objectId), dmg, health, health - dmg);
    return false;
}

bool ClaimBoundHit(const OwnEnemy& le, int dmg, int reaction, std::uintptr_t who, bool known) {
    const int side = SideOfHitter(who, known);
    // Another player's Sora or summon: their own game claims those hits.
    const bool fromRemotePlayer = known && who && (PartyPeerForActor(who) >= 0 || SummonSyncIsStandIn(who));
    bool send = !fromRemotePlayer && (!g_claimsOnly || side < kFirstForeignSrc);
    if (send && side == kSrcSora && GrabShareOurSoraHeld()) {  // the host's script holds us: its game counts the hit
        send = false;
        ++g_heldClaimDrops;
        LogLine("world: our Sora hit our#%u %s for %d while the host's script held it: not claimed, the host's "
            "game counts it (%u so far)", le.netKey, ModelNameForObjectId(le.objectId), dmg, g_heldClaimDrops);
    }
    ++g_srcTally[side];
    if (g_claimLogOn) TraceClaimAttacker(le, dmg, who, known, side, send);
    if (send) {
        HitDetails details{};  // of our Sora's own hits: a summon's or a partner's is not a swing of our copy there
        if (side == kSrcSora) HitLandCurrent(le.bodyPtr, details);
        SendEnemyClaim(le.boundId, dmg, reaction, 0, details);
    }
    return send;
}

// Friend: our own hit on a bound enemy (a claim went to the host): the reaction motion the game asks for next in this
// step may play here at once (HostWorldBlocksMotion). A boss only flinches, and not out of an attack or a duel
// (own_react::BossMayStart); one made of parts waits for the host's game.
void NoteOwnBoundHit(OwnEnemy& le) {
    if (IsBossModel(le.objectId) && (!g_bossReacts || PartBoss(le.objectId))) return;
    le.ownHitFrame = g_frameNo;
    le.ownHitReactLet = false;
}

// Our own Sora: while the host's world is live only the host's enemies hurt us. Their hits come through the forwarded-hit
// path, which sets HP directly and never passes through here. A move our copy of a boss plays itself (shared_move.cpp)
// hits only here.
bool HostHurtsOurSora(std::uintptr_t actor, std::uintptr_t who) {
    return actor == Read<std::uintptr_t>(GameBase() + 0x2A171C8) && IsHostDataFresh() && !BossMoveShareOwnBrain(who);
}

bool FriendBlocksHit(std::uintptr_t actor, int dmg, int reaction, std::uintptr_t who, bool known) {
    // An ally's health is the host's, also while a script holds the ally here (Riku among Final Xemnas's lasers).
    if (HostWorldSkipAi(actor) || AllyMirrorFor(actor)) {
        ++g_allyDamageBlocked;
        return true;
    }
    if (OwnEnemy* le = OwnEnemyFor(actor)) {
        if (le->quietGone) return true;  // being removed: a hit now must not kill it (EXP, drops)
        if (le->killDone) return false;
        if (le->boundNet && OwnsBrainOf(actor)) return OwnBrainHit(*le, actor, dmg, reaction);
        if (le->boundNet && ClaimBoundHit(*le, dmg, reaction, who, known)) NoteOwnBoundHit(*le);
        return le->boundNet || le->parkedAway;
    }
    if (HostHurtsOurSora(actor, who)) {
        ++g_ownDmgDrops;
        return true;
    }
    return false;
}

bool HostWorldSendsOurHits(std::uintptr_t actor) {
    return g_enabled && !g_isHost && actor && HostHurtsOurSora(actor, g_recdEnemy == actor ? g_recdAttacker : 0);
}

bool HostWorldBlocksDamage(std::uintptr_t actor, int dmg, int reaction) {
    bool known = false;
    const std::uintptr_t who = ResolveHitAttacker(actor, &known);
    if (!g_enabled) return false;
    return g_isHost ? HostBlocksHit(actor, dmg, who, known) : FriendBlocksHit(actor, dmg, reaction, who, known);
}

void HostWorldClaimTouch(std::uintptr_t enemy, const HitDetails& details, bool ownSwing) {
    if (!g_enabled || g_isHost || !land_rules::TouchCounts(details.attack, ownSwing, GuardedHp(enemy))) return;
    const OwnEnemy* le = OwnEnemyFor(enemy);
    if (le && le->boundNet && !le->quietGone && !le->killDone) SendEnemyClaim(le->boundId, 0, 0, 0, details);
}

// A hit on a boss part (see kPartHpMagic): like HostWorldBlocksDamage for HP. Friend: a part of a bound enemy is the
// host's; our hit on it is claimed with the part. Host: the friend's Sora copy's hits are the friend's game's claims.
bool HostWorldBlocksPartDamage(std::uintptr_t actor, int partIdx, int dmg, int reaction) {
    if (!g_enabled || partIdx < 1 || partIdx > kPartSlotCount) return false;
    bool known = false;
    std::uintptr_t who = ResolveHitAttacker(actor, &known);
    if (g_isHost) {
        if (known && who && SummonSyncIsStandIn(who)) return true;  // another player's summon: its game claims the hit
        return g_claimsOnly && known && who &&
               (who == ProxyCloneActor() || PartyPeerForActor(who) >= 0 || RideTwinRiderOf(who)) &&
               !HitLandIsStrike() && !GrabShareActorHeld(who);
    }
    OwnEnemy* le = OwnEnemyFor(actor);
    if (!le) return false;
    if (le->quietGone || le->parkedAway) return true;
    if (!le->boundNet || le->killDone || OwnsBrainOf(actor)) return false;
    // Other enemies' entries 1-5 aren't known to be parts: only a hit's change there (its attacker recorded) is the
    // host's; anything else of the game's stays ours, as before.
    if (!known && !PartBoss(le->objectId)) return false;
    int side = SideOfHitter(who, known);
    const bool remoteThing = known && who && (PartyPeerForActor(who) >= 0 || SummonSyncIsStandIn(who));
    bool send = !remoteThing && (!g_claimsOnly || side < kFirstForeignSrc);
    if (send && side == kSrcSora && GrabShareOurSoraHeld()) {  // as ClaimBoundHit: the host's game counts a held hit
        send = false;   // a part hit claimed here too would be counted twice by the host
        ++g_heldClaimDrops;
        LogLine("world: our Sora hit part %d of our#%u %s for %d while the host's script held it: not claimed, the "
            "host's game counts it (%u so far)", partIdx, le->netKey, ModelNameForObjectId(le->objectId), dmg,
            g_heldClaimDrops);
    }
    ++g_srcTally[side];
    if (send) {
        SendEnemyClaim(le->boundId, dmg, reaction, partIdx);
        if (g_partHpClaimsSent++ < 40)
            LogLine("world: our hit on part %d of our#%u %s for %d (by %s): claimed, the host's part counts", partIdx,
                le->netKey, ModelNameForObjectId(le->objectId), dmg, kSrcLabel[side]);
    }
    return true;
}

// A load just finished (the field flag rose): the room is a new instance and the old actors are gone.
void NoteRoomLoad() {
    const std::uint8_t inField = Read<std::uint8_t>(GameBase() + kInField);
    if (inField && !g_prevInField) {
        ++g_roomInstance;
        ClearRoomState(RoomKeyNow());
        // The enemy keys restart at 1 with the new load: a claim still queued from the old load would land on whichever
        // new enemy gets the same key (nothing ages the queue while the load runs, AgeClaims waits for an actor update).
        if (g_isHost && g_claimQueueLen) {
            g_claimsQueueCleared += static_cast<std::uint32_t>(g_claimQueueLen);
            LogLine("world: room load: %d queued claims dropped, they were made for the old load (%u so far)", g_claimQueueLen,
                g_claimsQueueCleared);
            g_claimQueueLen = 0;
        }
        if (!g_isHost) UnbindEveryEnemy("our room was loaded");
    }
    g_prevInField = inField;
}

void HostFrameStep() {
    if (Read<std::uint8_t>(GameBase() + kNow) != 0xFF) {
        SendWorldFrame();
        SendParts();
    }
    RefreshLentAllies();
}

void FriendFrameStep() {
    RefreshAllyMirrors();
    if (g_ownLimitActive && g_partnerLimitOn) {
        for (std::uintptr_t partner : g_limitPartners)
            if (partner) SendPartnerFrame(partner);
    }
    LinkEnemyPairs();
    if (g_frameNo % 600 != 0) return;
    LogEnemyCensus();
    TraceOneBrain();
    LogLine("world: companion writes %u, companion damage blocked %u | enemies bound %u, killed %u, removed %u, "
        "parked %u, claims sent %u, local hits on our Sora dropped %u, late host packets %u, "
        "HP bar calls %u, motion clocks set %u, copies from birth %u (brain on after the wait %u), "
        "frames a copy attached before the host's was held in place %u, our hits' reactions played at once %u (the "
        "host's same one went on %u, the host's motion put back %u), spawn clocks not taken %u, spawn points not taken %u",
        g_allyMirrorWrites, g_allyDamageBlocked, g_bindTotal, g_killTotal, g_quietRemovals, g_parkTotal, g_claimTotalSent,
        g_ownDmgDrops, g_outOfOrderPackets, g_barCalls, g_clockCorrections, g_spawnedCopyTotal, g_spawnedCopyLate,
        g_attachedHoldFrames, g_ownReactsLet, g_ownReactsKept, g_ownReactsDropped, g_spawnClocksNotTaken, g_spawnPointsNotTaken);
    if (g_pressureRemovals || g_shutdownCalls || BudgetUnderPressure()) {
        float used = 0.0f, limit = 0.0f;
        __try {
            used = *reinterpret_cast<const volatile float*>(GameBase() + kBudgetUsed);
            limit = *reinterpret_cast<const volatile float*>(GameBase() + kBudgetLimitAddr);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        LogLine("world: actor budget used %.0f of %.0f; shutdown starts on removed copies %u, parked copies removed for "
            "the budget %u", used, limit, g_shutdownCalls, g_pressureRemovals);
    }
}

void LogPeriodicWorldStats() {
    const bool tick = g_frameNo % 600 == 0;
    if (tick && (g_freeDrops || g_claimsExpired || g_removedClaimsDropped))
        LogLine("world: entries dropped when the game freed an actor %u (of %u frees), claims dropped for age %u, claims dropped "
            "on an enemy being removed %u", g_freeDrops, g_freeCalls, g_claimsExpired, g_removedClaimsDropped);
    if (!g_isHost) return;
    if (tick && g_claimsDone) LogLine("world: friend's hits applied so far: %u", g_claimsDone);
    if (tick) {
        std::uint32_t recvAll = 0;
        for (std::uint32_t n : g_claimsRecv) recvAll += n;
        if (recvAll || g_claimsRejectedInst || g_claimsRejectedRoom)
            LogLine("world: claims received %u (per sender: %u %u %u %u %u %u), repeats %u, accepted %u, refused: other load %u, "
                "other room %u, queue full %u; accepted but expired %u, dropped on a removed enemy %u, applied nothing %u, "
                "dropped by a room load %u", recvAll, g_claimsRecv[0], g_claimsRecv[1], g_claimsRecv[2], g_claimsRecv[3],
                g_claimsRecv[4], g_claimsRecv[5], g_claimsDupRecv, g_claimsAccepted, g_claimsRejectedInst, g_claimsRejectedRoom,
                g_claimsRejectedFull, g_claimsExpired, g_removedClaimsDropped, g_claimsAppliedZero, g_claimsQueueCleared);
    }
    if (tick && g_multiPartFrames)
        LogLine("world: frames sent in more than one part so far: %u (%u parts in all)", g_multiPartFrames, g_partPacketsSent);
    if (tick && g_partnerDmgDrops)
        LogLine("world: hits on our companion while it played the friend's Limit partner, dropped: %u", g_partnerDmgDrops);
}

// Once per room, 5 s after the first enemy: the enemies that came from a spawn record as `model:serial/groupEntry`, in serial
// order (up to 24), so the host's and the friend's logs of one room can be laid side by side.
std::uint32_t g_idsLoggedEpoch = 0xFFFFFFFFu, g_idsWaitEpoch = 0xFFFFFFFFu;
std::uint64_t g_idsWaitFrame = 0, g_idsTryFrame = 0;
void LogRoomIds() {
    if (g_ownCount == 0 || g_idsLoggedEpoch == g_roomEpoch) return;
    if (g_idsWaitEpoch != g_roomEpoch) {
        g_idsWaitEpoch = g_roomEpoch;
        g_idsWaitFrame = g_frameNo;
        g_idsTryFrame = 0;
        return;
    }
    if (g_frameNo - g_idsWaitFrame < 300) return;
    if (g_idsTryFrame != 0 && g_frameNo - g_idsTryFrame < 60) return;  // retried about once a second
    g_idsTryFrame = g_frameNo;
    const OwnEnemy* picked[24];
    int n = 0;
    for (int i = 0; i < g_ownCount && n < 24; ++i) {
        if (!g_own[i].spawnSerial) continue;
        int at = n++;
        while (at > 0 && picked[at - 1]->spawnSerial > g_own[i].spawnSerial) {
            picked[at] = picked[at - 1];
            --at;
        }
        picked[at] = &g_own[i];
    }
    if (n == 0) {
        if (g_frameNo - g_idsWaitFrame >= 1800) g_idsLoggedEpoch = g_roomEpoch;  // 30 s of no spawn-record enemy: give up
        return;
    }
    g_idsLoggedEpoch = g_roomEpoch;
    char text[600];
    int w = 0;
    for (int i = 0; i < n && w < static_cast<int>(sizeof(text)) - 40; ++i)
        w += std::snprintf(text + w, sizeof(text) - w, "%s%.14s:%u/%u", i ? " " : "", ModelNameForObjectId(picked[i]->objectId),
            static_cast<unsigned>(picked[i]->spawnSerial), static_cast<unsigned>(picked[i]->groupEntry));
    LogLine("world: ids %s", text);
}

void HostWorldFrame() {
    ++g_frameNo;  // counted even with world sync off (the debug boss HP window reads it)
    if (!g_enabled) return;
    __try {
        if (g_paritySpacingMs) ParityCheckTick();
        NoteRoomLoad();
        TickEnemyAges();
        if (g_isHost) AgeClaims();
        if (g_isHost)
            HostFrameStep();
        else
            FriendFrameStep();
        LogRoomIds();
        LogPeriodicWorldStats();
        if (g_frameNo % 1800 == 0) TraceHitSides();
        EnemyReplayFrame();
        CommandShareFrame();
        GrabShareFrame();
        BossMoveShareFrame();
        LimitShareFrame();
        LockonSyncFrame();
        TalkVoteFrame();
        StorySyncFrame();
        EnemyScaleFrame();
        NameTagsFrame();
        AllyPlaceFrame();
        MissionShareFrame();
        ChestSyncFrame();
        StockSyncFrame();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static int reported = 0;
        if (reported++ < 20) LogLine("world sync: exception in frame update");
    }
    g_updatesInFrame = 0;
}

void HostWorldDiag(WorldDiag& out) {
    int remoteEnemies = 0;
    for (int i = 0; i < g_hostViewCount; ++i)
        if (g_hostView[i].entryKind == kKindFoe) ++remoteEnemies;
    int boundCount = 0;
    for (int i = 0; i < g_ownCount; ++i)
        if (g_own[i].boundNet) ++boundCount;
    const int enemyTotal = g_isHost ? g_ownCount : remoteEnemies;
    out = WorldDiag {g_enabled, g_isHost, enemyTotal, g_ownCount, boundCount, g_partsInLastFrame,
                     g_lastPacketAtMs ? NetLinkNowMs() - g_lastPacketAtMs : 0xFFFFFFFFu};
}

std::uintptr_t ActorAttachedParent(std::uintptr_t actor) { return AttachedParentOf(actor); }

}  // namespace kh2coop
