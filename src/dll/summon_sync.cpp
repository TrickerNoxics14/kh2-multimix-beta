// Summon sync: a summon is the summoner's game's alone (its brain, its hits, its end); the other games only show it.
// KH2COOP_SUMMON_SYNC=0 turns it off.
//
//  * Sender (every frame while our summon is out): "KH2U" with the summon state (exe+0x2A24EDC), the summon table row
//    (exe+0x9ACDD5) and, for each summon slot (exe+0x2A24EE8, 0x2A24EF0: the second is Peter Pan's Tinker Bell) holding
//    a summon object (type 0x13), its object id, place, facing and motion. Once it is gone, a few packets with phase 0.
//  * Receiver: a stand-in per slot for another player's summon in our room. Its files are loaded as spawn sharing loads
//    them (spawn_sync.cpp NeedFiles, which waits for files in use). The factory (exe+0x3DF930) is called with bit 30 set in
//    the id: for a summon object that makes a plain cutscene actor (exe+0x419230, mode 6), not the summon class
//    (exe+0x3DDD00). So it has no AI script, takes no summon slot, never touches the summon state and has no summon
//    destructor. It is hidden and taken away when the summon ends, and the game frees it with the room.
//  * Its hits never count here (world_sync.cpp, SummonSyncIsStandIn): the summoner's game claims the real ones.
//  * Genie wears one of the summoner's Drive Forms: the summon start puts the form slot in exe+0x9ACDD7 (1 Valor,
//    2 Wisdom, 4 Master, 5 Final; exe+0x3DE551) and his module (exe+0x1CF370, party build class 0xC9) shows that form's
//    model part and hides the others (table exe+0x727E80, parts 2..6). The stand-in has no module, so the summoner sends
//    the slot (packet field form) and the parts are set with exe+0x3CC9B0 (hide) and exe+0x3CD810 (show), which only use
//    the actor's model (+0x7B0). Never go through the module: it reads this game's own exe+0x9ACDD7.
//  * Effects: the stand-in's effect group takes its object's PAX (FormLookPointActorEffects) so its motions start them,
//    and the summoner's copy gets the call's light orb. KH2COOP_SUMMON_FX=0 turns both off.

#include <windows.h>

#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "actor_heading.hpp"
#include "avatar_link.hpp"
#include "common.hpp"
#include "copy_clock.hpp"
#include "limit_figure_rules.hpp"
#include "effect_gate.hpp"
#include "form_look.hpp"
#include "freed_actor_rules.hpp"
#include "heap_guard.hpp"
#include "follow.hpp"
#include "party_link.hpp"
#include "party_players.hpp"
#include "puppet.hpp"
#include "spawn_sync.hpp"
#include "diag_hud.hpp"
#include "packet_checks.hpp"
#include "own_fx.hpp"
#include "own_fx_rules.hpp"
#include "stand_in.hpp"
#include "summon_rest_rules.hpp"
#include "summon_rules.hpp"
#include "summon_sync.hpp"
#include "offsets.hpp"
#include "tips.hpp"

namespace kh2coop {
namespace {

using Byte = std::uint8_t;
using Word = std::uint16_t;
using Dword = std::uint32_t;
using Addr = std::uintptr_t;

// Offsets from the exe image base.
constexpr Addr kSummonState = static_cast<Addr>(::kh2coop::offsets::kSummonState);            // u32: 0 none, 1 appear scene, 2 out, 3 leaving
constexpr Addr kSummonSlots = kSummonState + 0xC;   // u64[2] summon actors (exe+0x2A24EE8)
constexpr Addr kForm = static_cast<Addr>(::kh2coop::offsets::kForm);                // u8 our Drive Form; the summon row is the next byte
constexpr Addr kSummonRow = kForm + 1;          // u8 (exe+0x9ACDD5): 1-based row of the summon table, 0 none
constexpr Addr kNow = static_cast<Addr>(::kh2coop::offsets::kNow);                // u8 world, u8 room
constexpr Addr kInField = static_cast<Addr>(::kh2coop::offsets::kInField);               // u8, 0 while a room loads (puppet.cpp)
constexpr Addr kObjTable = static_cast<Addr>(::kh2coop::offsets::kObjTable);            // {u32 version, u32 count} then 0x60-byte rows: u32 id, u8 type
constexpr Addr kFactory = static_cast<Addr>(::kh2coop::offsets::kFactory);            // (id, const float* pos, float yaw) -> actor
constexpr Addr kHandleToActor = 0x4AD270;           // (handle) -> actor
constexpr Addr kListHead = static_cast<Addr>(::kh2coop::offsets::kListHead);             // our Sora, the head of the actor chain
constexpr Addr kFindMotion = static_cast<Addr>(::kh2coop::offsets::kFindMotion);              // (motion controller, motion) -> index, < 0 = not in the set
constexpr Addr kFileList = 0x29F33C8;               // the game's loaded-file list head
// The real summon's build (exe+0x3DE610): allocate, party member constructor, the summon class, its register.
constexpr Addr kAlloc = static_cast<Addr>(::kh2coop::offsets::kAlloc);                   // (size) -> actor memory
constexpr Addr kObjectEntry = static_cast<Addr>(::kh2coop::offsets::kObjectEntry);             // (object id) -> its object table row
constexpr Addr kPartyCtor = 0x1B06E0;               // (actor, row, const float* pos, 0): party member constructor
constexpr Addr kActorToHandle = 0x4AD240;           // (class or actor) -> handle
constexpr Addr kSummonClass = 0x74CB48;             // the summon class (vtable exe+0x5C8200)
constexpr std::uint64_t kSummonActorSize = 0xFA8;
constexpr Dword kCutsceneBit = 0x40000000;          // factory id bit 30: a plain cutscene actor (see above)
// The game's shutdown start: stops the actor's scripts and motion, returns its weight, sets +0x120 bit 28; the game
// disposes of the actor afterwards.
constexpr Addr kShutdownStart = static_cast<Addr>(::kh2coop::offsets::kShutdownStart);
constexpr Byte kShutdownStartSig[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x8B, 0x81, 0x20, 0x01, 0x00, 0x00};
// The game's dismissal of our summon (command 0x13C): state 2 -> 3, then the end task.
constexpr Addr kDismiss = 0x3DE010;
constexpr Byte kDismissSig[] = {0x48, 0x83, 0xEC, 0x48, 0x83, 0x3D};
constexpr Byte kTypeSummon = 0x13;                  // object row type of a summon (the factory's summon case)
// Genie's Drive Form (see the top).
constexpr Addr kGenieForm = kForm + 3;          // u8 (exe+0x9ACDD7): the form slot Genie wears
constexpr Dword kGenieObject = 0x7F5;               // P_AL010
constexpr Addr kPartHide = 0x3CC9B0;                // (actor, part): mov rcx, [rcx+0x7B0]; jmp ...
constexpr Addr kPartShow = 0x3CD810;
constexpr Byte kPartCallSig[] = {0x48, 0x8B, 0x89, 0xB0, 0x07, 0x00, 0x00, 0xE9};
constexpr Addr kActorModel = 0x7B0;
constexpr Addr kActorModelObject = 0xA88;           // the model object the render instance +0x7B0 was made from

// Actor fields.
constexpr Addr kActorMotionCtrl = 0x158;
constexpr Addr kActorAnimId = 0x180;
constexpr Addr kActorAnimTime = 0x19C;
constexpr Addr kActorAnimBlend = 0x1A0;   // length of a SetMotion cross-fade while it runs (the clock is then a counter)
constexpr Addr kActorAnimParked = 0x1A4;  // the clip frame the cross-fade ends on
constexpr Addr kActorAnimBank = 0x2B8;
constexpr Addr kActorBody = 0x640;      // transform record: pos +0x30, sin +0x40, cos +0x48, yaw +0x4C
constexpr Addr kActorObjRow = 0x918;    // object table row, u32 id first
constexpr Addr kActorChainNext = 0xA90; // handle of the next actor

constexpr Dword kTag = 0x5532484B;      // "KH2U"
constexpr Word kVersion = 1;
constexpr int kGoneRepeats = 5;
constexpr unsigned kFileGraceFrames = 600;
constexpr int kChainStepLimit = 512;
constexpr unsigned kLogCap = 300;
constexpr unsigned kMotionRetryFrames = 30;
constexpr int kParkedCap = 8;

#pragma pack(push, 1)
struct SummonActorPose {
    Dword obj;
    float pos[3];
    float yaw;
    Word motion;
    Byte otherBank;
    Byte slot;  // the summoner's summon slot (0, or 1 for Peter Pan's Tinker Bell)
    float motionTime;
};
struct SummonPacket {
    Dword tag;
    Word ver;
    Dword buildId;
    Dword counter;
    Word room;
    Byte phase;  // the summoner's state (0 none, 1 appear, 2 out, 3 leaving)
    Byte row;    // its row in the summon table
    Byte count;  // actors below (0..2)
    Byte form;  // exe+0x9ACDD7 of the summoner: Genie's Drive Form slot (the other summons: not used)
    Byte timeBars;  // the summoner's time bar (summon_gauge_rules.hpp Bar); 0 = it doesn't run
    Word timeLeft;
    SummonActorPose actor[2];
};
#pragma pack(pop)
static_assert(sizeof(SummonActorPose) == 28, "wire layout");
static_assert(sizeof(SummonPacket) == 79, "wire layout");

struct StandIn {
    Addr actor = 0;
    Dword obj = 0;
    Dword builtId = 0;          // what the actor's object row said when it was made: another value = another actor
    bool shown = false;
    int lastMotion = -1;
    float lastTime = 0;
    unsigned motionRetryAt = 0;
    bool motionChecked = false;
    unsigned motionRefusals = 0;  // motions its set didn't have (logged once: it repeats twice a second)
    Dword queuedObj = 0;
    Word queuedRoom = 0;
    float queuedPos[4] = {0, 0, 0, 1};
    float queuedYaw = 0;
    Dword failedObj = 0;
    Dword loadingObj = 0;
    char model[32] = {};        // its object's model name ("P_EX350"): its files are "obj/<model>.*"
    bool doomed = false;        // one of its files is moving (form_look.cpp): removed, then made again from the new place
    Addr fileEntry[3] = {};     // the file list entries behind its resource set's +0x920 / +0x928 / +0x930 when made
    int formShown = -1;         // Genie: the form slot its parts show (-1: not set yet)
    std::uint64_t noModelRetryAt = 0;  // built without a model (+0x7B0 0): made again from this tick on (kept by Forget)
    unsigned noModelTries = 0;         // such builds of this summon so far (the wait grows after three)
    Dword noModelObj = 0;              // the summon object those builds were of (another summon starts afresh)
    kh2coop::summon::HoldTally hold;   // how long it was held back for our Drive Form
    bool heldForForm = false;          // not shown while our own Drive Form holds the Drive area (DriveAreaOurs)
    std::uint64_t areaRetryAt = 0;     // taken away at a drop of the Drive area: made again from this tick on
                                       // (kept by Forget; SummonSyncAreaDropping)
    Dword roomHeldObj = 0;             // its files are not asked for: no room under the file heap's floor
    std::uint64_t roomRetryAt = 0;     // ... looked at again from this tick on (both kept by Forget)
    kh2coop::summon::LateWait late;    // its files' wait ran out: polled, built when they arrive (kept by Forget)
    unsigned long long noticed = 0;    // player notices given for this summon (kept by Forget)
    std::uint64_t helperAskedAt = 0;   // the files of the objects it makes were asked for then (HelperFilesWait)
    kh2coop::summon::Block lastBlock = kh2coop::summon::Block::None;  // the last wait logged for it (reset by Forget)
    Byte serial = 0;  // a Limit's figure: which of his it stands for
};
constexpr int kSummonStands = 2, kStands = kSummonStands + limit_figure::kFigures;
struct Remote {
    SummonPacket last {};
    Dword heardMs = 0;
    bool announced = false;
    kh2coop::summon::Block frameBlock = kh2coop::summon::Block::None;  // why nothing is made for this player
    std::uint64_t heardAtMs = 0;       // tick of the first packet of this summon (0: none out)
    std::uint64_t firstActorMs = 0;    // tick of its first packet with an actor (0: none yet)
    std::uint64_t gapMs = 0;           // the sender's recent packet gap (a slow sender gets a longer silence limit)
    unsigned gapLogs = 0;
    StandIn stand[kStands];
    limit_figure::Packet figures {};  // his Limit's extra figures, in the places after the summon's two
    Dword figuresMs = 0;
};

bool g_on = false;
bool g_figuresOn = false;  // KH2COOP_LIMIT_FIGURES
bool g_partsOk = false;     // the game's part calls are the build we know (Genie's form on the stand-in)
bool g_shutdownOk = false;  // the game's shutdown start is the build we know (as world_sync.cpp checks it)
// KH2COOP_SUMMON_STANDIN: 0 (default) a cutscene actor given its object's motion set (BindMotionSet); 1 built like
// the real summon (experimental: its script runs at once, and a layout right after crashed at exe+0x4B0FFF);
// 2 the same, left frozen (+0x120 bit 0).
int g_buildMode = 0;
unsigned g_brainSkips = 0;
// One summon at a time across players: our Summon is greyed while another's is out (SummonSyncOtherSummonOut). Two
// started within a packet's time: the lower player number keeps it, the other is dismissed the game's way.
bool g_dismissOk = false;
bool g_adaptiveSilence = true;  // KH2COOP_SUMMON_SILENCE_ADAPT=0: the fixed 1 s silence rule
unsigned g_silenceWidened = 0;
bool g_greyOn = true;  // KH2COOP_SUMMON_GREY=0: no greying (tests only: forces the tie-break)
Dword g_ownState = 0;
summon_rest::Rest g_rest;
bool g_ownFullyOut = false;  // our summon's actor is in its slot and the start task is done (not only state 2)
bool g_ownDismissAsked = false;
unsigned g_greyLogs = 0;
Dword g_counter = 0;
Byte g_lastRow = 0;
int g_goneLeft = 0;
bool g_wasOut = false;
SummonPacket g_lastOwn{};  // the last packet of our own summon
unsigned g_logs = 0;
unsigned g_built = 0;
unsigned g_frame = 0;
unsigned g_selfId = 0xFFFFFFFFu;
Remote g_remote[kPartyPlayerCount];
Addr g_parked[kParkedCap] = {};  // stand-ins we stopped driving but couldn't hide: still ours (hits, motions)
// Each parked stand-in's handle (+8): the game reuses actor addresses, so an unrelated actor made later at a parked
// address must not count as our stand-in (brain skipped, motions refused).
Dword g_parkedHandle[kParkedCap] = {};

// The summoner's call: a light orb wraps Sora while he plays motion 0x8A (exe+0x405440 case 0x48 makes effect 0x13 on
// the common effect group exe+0x2AE7508; exe+0x3DE610 ends it with exe+0x2BE8F0). That is over before the first packet
// with a state arrives, so the copy's own motion is the cue.
constexpr Addr kCommonFxGroup = 0x2AE7508;
constexpr Addr kCreateEffect = 0x2C6B30;  // (group, id, a, b, c, owner) -> effect instance
constexpr Addr kEffectEnd = 0x2BE8F0;     // (instance): marks it ended, its particles fade
constexpr Dword kCallOrbEffect = 0x13;
constexpr int kCallMotion = 0x8A;
constexpr Addr kActorMotionNow = 0x180;
constexpr Dword kCallOrbMaxMs = 4000;
struct CallOrb {
    Addr copy = 0;
    Addr fx = 0;
    Dword madeMs = 0;
    bool done = false;  // made (or tried) for this call: one orb per call motion
    bool heldLogged = false;  // the "waits for the field's effect mode" line was written for this call
};
CallOrb g_orb[kPartyPlayerCount];
bool g_fxOn = true;  // KH2COOP_SUMMON_FX
bool g_lateWaitOn = true;  // KH2COOP_SUMMON_LATE_WAIT: 0 = the old latch (a late ask is given up for the summon)
unsigned g_lateWaits = 0;  // late asks that became a wait (this run)
unsigned g_lateBuilt = 0;  // stand-ins made after such a wait
bool g_holdLogOn = true;   // the held-back milliseconds of a summon
unsigned long long g_holdMsTotal = 0;  // milliseconds a friend's summon was held back for our Drive Form this run
unsigned g_holdEpisodes = 0;
bool g_noticeOn = true;    // the player notices (NoticeOnce)
// KH2COOP_SUMMON_KEEP_IN_DRIVE: a friend's stand-in stays through our Drive Form, held only through the form's
// transitions (summon_rules.hpp HoldForForm). KH2COOP_SUMMON_DROP_ALL: SummonSyncAreaDropping takes stand-ins away
// before every drop of the game's file groups, not only drop(>= 5000).
bool g_keepInDrive = false;
bool g_standInGroupOn = true;   // KH2COOP_SUMMON_STANDIN_GROUP: only acts with KEEP_IN_DRIVE while in our Drive Form
unsigned g_standInGroupAsks = 0;      // stand-in file asks sent in an explicit group
unsigned g_standInGroupRefusals = 0;  // asks not sent: no group free above the files in use
bool g_dropAll = true;
unsigned g_keepMade = 0;        // stand-ins made while our Sora wore a Drive Form (keep on)
unsigned g_keepTakeAways = 0;   // stand-ins taken away at a transition of our form, a drop or a look ask (keep on)
std::uint64_t g_lastAreaDropAt = 0;  // the tick of the last drop(from <= 5099) the hook heard (0 = none)
std::uint8_t g_formSeen = 0;         // our form byte at the last look
std::uint64_t g_formRiseAt = 0;      // the tick the byte last rose to a non-zero value (a new form, too)
std::uint64_t g_formEndAt = 0;       // the tick the byte last fell to 0
std::uint64_t g_censusAt = 0;        // the tick the form-group census is due (0 = none)
unsigned g_censusLogs = 0;
bool g_whyOn = true;       // one log line for every reason a heard summon has no stand-in
unsigned g_whyLogs = 0;    // such lines this run
std::uint64_t g_noActorSince = 0;   // sender: tick since which our summon is out with no actor to send (0: it has one)
bool g_noActorNoticed = false;      // sender: that was told for this summon
unsigned g_stuckReports = 0;        // sender: stuck reports made for this summon
std::uint64_t g_stuckLastAt = 0;    // sender: tick of the last one
bool g_actorEverSent = false;       // sender: this summon has sent an actor at least once
kh2coop::summon::SendWhy g_slot0Why = kh2coop::summon::SendWhy::Sent;
unsigned g_orbsMade = 0;

template <class T>
T Get(Addr where) {
    return *reinterpret_cast<const volatile T*>(where);
}

template <class T>
void Put(Addr where, T value) {
    *reinterpret_cast<volatile T*>(where) = value;
}

bool CanLog() { return g_logs++ < kLogCap; }

Dword ObjectIdOf(Addr actor) {
    const Addr row = Get<Addr>(actor + kActorObjRow);
    return IsObjectEntry(row) ? Get<Dword>(row) : 0;
}

// The object table row type of an id; -1 when the id isn't listed or the table can't be read. A few answers are kept.
int ObjectType(Dword id) {
    static Dword cacheId[8] = {};
    static int cacheType[8] = {};
    static unsigned cacheNext = 0;
    for (int i = 0; i < 8; ++i)
        if (cacheId[i] == id && id != 0) return cacheType[i];
    int type = -1;
    __try {
        const Addr table = GameBase() + kObjTable;
        const Dword listed = Get<Dword>(table + 4);
        const Dword rows = listed < 8192 ? listed : 8192;
        for (Dword i = 0; i < rows; ++i) {
            const Addr row = table + 8 + 0x60 * static_cast<Addr>(i);
            if (Get<Dword>(row) == id) {
                type = Get<Byte>(row + 4);
                break;
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
    if (type < 0) return type;  // not listed (yet): asked again next time
    cacheId[cacheNext] = id;
    cacheType[cacheNext] = type;
    cacheNext = (cacheNext + 1) % 8;
    return type;
}

bool IsSummonObject(Dword id) { return id != 0 && ObjectType(id) == kTypeSummon; }

// The data of a loaded file of the list ("obj/P_EX350.mset"), 0 when it isn't in (state 3) or can't be read.
Addr LoadedFileData(const char* name) {
    __try {
        using HandleToActor = Addr(__fastcall*)(Dword);
        const auto decode = reinterpret_cast<HandleToActor>(GameBase() + kHandleToActor);
        Addr entry = Get<Addr>(GameBase() + kFileList);
        for (unsigned i = 0; entry && i < 4096; ++i) {
            if (std::strcmp(reinterpret_cast<const char*>(entry + 4), name) == 0)
                return Get<Byte>(entry + 1) == 3 ? Get<Addr>(entry + 0x58) : 0;
            entry = decode(Get<Dword>(entry + 0x70));
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return 0;
}

// A bit-30 (cutscene) actor gets no motion set: the game leaves the .mset out of its files (exe+0x3E6120, 0x3E0160)
// because an event gives it motions. The lookup exe+0x3C7C50 finds nothing while +0x158 is 0 (the stand-in is never
// drawn), so the object's loaded .mset is put there. False: the set isn't loaded.
bool BindMotionSet(Addr actor, const char* model, Addr& boundTo) {
    char name[48];
    std::snprintf(name, sizeof(name), "obj/%s.mset", model);
    const Addr set = LoadedFileData(name);
    boundTo = set;
    if (set == 0) return false;
    __try {
        if (Get<Addr>(actor + kActorMotionCtrl) == 0) Put<Addr>(actor + kActorMotionCtrl, set);
        return Get<Addr>(actor + kActorMotionCtrl) == set;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Logs where the files "obj/<model>.*" sit (file list exe+0x29F33C8: entry +4 name, +0x48 group, +0x58 place).
// Groups from 5000 up are re-laid by Drive Forms and party changes.
void LogModelFiles(const char* model) {
    if (model[0] == 0) return;
    char line[400];
    int n = std::snprintf(line, sizeof(line), "summon sync: %s's files:", model);
    __try {
        using HandleToActor = Addr(__fastcall*)(Dword);
        const auto decode = reinterpret_cast<HandleToActor>(GameBase() + kHandleToActor);
        Addr entry = Get<Addr>(GameBase() + kFileList);
        const std::size_t len = std::strlen(model);
        for (unsigned i = 0; entry && i < 4096 && n > 0 && n < 360; ++i) {
            const char* name = reinterpret_cast<const char*>(entry + 4);
            if (std::strncmp(name, "obj/", 4) == 0 && std::strncmp(name + 4, model, len) == 0 && name[4 + len] == '.')
                n += std::snprintf(line + n, sizeof(line) - n, " %.24s group %d at %p;", name, Get<int>(entry + 0x48),
                    reinterpret_cast<void*>(Get<Addr>(entry + 0x58)));
            entry = decode(Get<Dword>(entry + 0x70));
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    LogLine("%s", line);
}

// The object's model name (object table row +8, e.g. "P_EX350"); empty when it can't be read.
void CopyModelName(Dword id, char* out, std::size_t size) {
    out[0] = 0;
    __try {
        const Addr table = GameBase() + kObjTable;
        const Dword listed = Get<Dword>(table + 4);
        const Dword rows = listed < 8192 ? listed : 8192;
        for (Dword i = 0; i < rows; ++i) {
            const Addr row = table + 8 + 0x60 * static_cast<Addr>(i);
            if (Get<Dword>(row) != id) continue;
            const char* name = reinterpret_cast<const char*>(row + 8);
            std::size_t n = 0;
            for (; n + 1 < size && n < 32 && name[n] != 0; ++n) out[n] = name[n];
            out[n] = 0;
            return;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
    }
}

// The actor is still on the game's actor chain (a room change or a cutscene can free it at any time).
bool IsLive(Addr actor) {
    if (actor == 0) return false;
    bool found = false;
    __try {
        using HandleToActor = Addr(__fastcall*)(Dword);
        const auto toActor = reinterpret_cast<HandleToActor>(GameBase() + kHandleToActor);
        Addr node = Get<Addr>(GameBase() + kListHead);
        for (int steps = 0; steps < kChainStepLimit && node != 0; ++steps) {
            if (node == actor) {
                found = true;
                break;
            }
            node = toActor(Get<Dword>(node + kActorChainNext));
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        found = false;
    }
    return found;
}

Dword SafeObjectIdOf(Addr actor) {
    __try {
        return ObjectIdOf(actor);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0xFFFFFFFFu;
    }
}

// Still our stand-in: on the actor chain and the same actor we made (not another one built at that address).
bool StillOurs(const StandIn& s) { return IsLive(s.actor) && SafeObjectIdOf(s.actor) == s.builtId; }

// ---- Sender ----------------------------------------------------------------------------------------------------

bool BlendWireOn() {
    static const bool on = SettingInt("KH2COOP_COPY_BLEND", 1) != 0;
    return on;
}

bool CapturePose(Addr actor, SummonActorPose& out) {
    __try {
        out.obj = ObjectIdOf(actor);
        const Addr body = actor + kActorBody;
        for (int i = 0; i < 3; ++i) out.pos[i] = Get<float>(body + 0x30 + 4 * i);
        out.yaw = Get<float>(body + 0x4C);
        out.motion = static_cast<Word>(Get<Dword>(actor + kActorAnimId));
        out.otherBank = Get<Addr>(actor + kActorAnimBank) ? 1 : 0;
        out.motionTime = Get<float>(actor + kActorAnimTime);
        // Send the clip timeline, which is continuous across a cross-fade, so SteerMotion's restart test (a clock drop) does
        // not fire at the blend end. KH2COOP_COPY_BLEND=0 sends the raw clock.
        if (BlendWireOn())
            out.motionTime = copy_clock::ClipTimeline(out.motionTime, Get<float>(actor + kActorAnimBlend), Get<float>(actor + kActorAnimParked));
        // A summon that has not played a motion yet has no clock: the friend would drop the whole packet, partner and all.
        return packet_checks::CleanOwnPose(out.pos, out.yaw, out.motionTime) && out.obj != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool ReadOwnSummon(Dword& state, Byte& row, Addr slots[2], Addr& task) {
    __try {
        const Addr exe = GameBase();
        state = Get<Dword>(exe + kSummonState);
        row = Get<Byte>(exe + kSummonRow);
        slots[0] = Get<Addr>(exe + kSummonSlots);
        slots[1] = Get<Addr>(exe + kSummonSlots + 8);
        task = Get<Addr>(exe + kSummonSlots + 0x10);  // the start or end task (exe+0x2A24EF8)
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Our own summon's time bar, from our Sora's stat block (what our gauge draws).
summon_gauge::Bar OwnTime() {
    const Addr sora = Get<Addr>(GameBase() + kListHead);
    const Addr stats = sora != 0 ? Get<Addr>(sora + 0x5C0) : 0;
    if (stats == 0) return {};
    return summon_gauge::Pack(Get<Byte>(stats + 0x1AF), Get<Byte>(stats + 0x1B3), Get<float>(stats + 0x1B4), Get<float>(stats + 0x1B8));
}

void SendOwn() {
    Dword state = 0;
    Byte row = 0;
    Addr slots[2] = {0, 0};
    Addr task = 0;
    if (!ReadOwnSummon(state, row, slots, task)) return;
    g_ownState = state;
    // State 2 is set at the command, about a second before the actor exists: the summon is fully out only with the actor
    // in its slot and the start task gone.
    g_ownFullyOut = state == 2 && slots[0] != 0 && task == 0;
    if (row != 0) g_lastRow = row;
    const bool out = state != 0;  // the slots may still name a freed actor for a moment after the state went 0

    SummonPacket pkt;
    std::memset(&pkt, 0, sizeof(pkt));
    pkt.tag = kTag;
    pkt.ver = kVersion;
    pkt.buildId = NetLinkBuild();
    pkt.room = Get<Word>(GameBase() + kNow);
    if (out) {
        if (!g_wasOut && CanLog())
            LogLine("summon sync: our summon (row %u) is out: the other games show it", static_cast<unsigned>(g_lastRow));
        g_wasOut = true;
        g_goneLeft = kGoneRepeats;
        pkt.phase = static_cast<Byte>(state > 3 ? 3 : state);
        pkt.row = g_lastRow;
        pkt.form = Get<Byte>(GameBase() + kGenieForm);
        const summon_gauge::Bar time = OwnTime();
        pkt.timeBars = time.bars;
        pkt.timeLeft = time.left;
        for (Byte slot = 0; slot < 2; ++slot) {
            const Addr a = slots[slot];
            const bool live = a != 0 && IsLive(a);
            SummonActorPose& pose = pkt.actor[pkt.count];
            const bool poseOk = live && CapturePose(a, pose);
            const kh2coop::summon::SendWhy why =
                kh2coop::summon::SendReason(a != 0, live, poseOk, poseOk && IsSummonObject(pose.obj));
            if (slot == 0) g_slot0Why = why;
            if (why != kh2coop::summon::SendWhy::Sent) continue;
            pose.slot = slot;
            ++pkt.count;
        }
        // A summon out without an actor says why in the log.
        if (g_whyOn) {
            const std::uint64_t tick = GetTickCount64();
            if (pkt.count == 0) {
                if (g_noActorSince == 0) g_noActorSince = tick;
                if (kh2coop::summon::NoActorNoticeDue(tick - g_noActorSince, g_noActorNoticed)) {
                    g_noActorNoticed = true;
                    ++g_whyLogs;
                    LogLine("summon sync: our summon (row %u, state %u) has sent no actor for %llu ms: slot 0 %p: %s%s",
                        static_cast<unsigned>(g_lastRow), static_cast<unsigned>(state), static_cast<unsigned long long>(tick - g_noActorSince),
                        reinterpret_cast<void*>(slots[0]), kh2coop::summon::SendWhyName(g_slot0Why),
                        g_actorEverSent ? " (it had one before)" : "");
                }
                if (kh2coop::summon::StuckNoActorDue(state, pkt.count, tick - g_noActorSince, tick - g_stuckLastAt, g_stuckReports)) {
                    ++g_stuckReports;
                    g_stuckLastAt = tick;
                    ++g_whyLogs;
                    LogLine("summon sync: our summon (row %u, state %u) is STUCK without an actor for %llu ms (report %u): %s; "
                        "the game's start task (exe+0x3DE610) waits for both friend-table cells to empty; see the 'FRIEND STUCK' lines of companion "
                        "sync (a LEAVING Donald whose removal ran but whose ready-to-free test never turns true, not a file drop; the 'FRIEND LIMBO' line names the clause)", static_cast<unsigned>(g_lastRow),
                        static_cast<unsigned>(state), static_cast<unsigned long long>(tick - g_noActorSince), g_stuckReports,
                        kh2coop::summon::SendWhyName(g_slot0Why));
                }
            } else {
                g_stuckReports = 0;
                if (g_noActorNoticed)
                    LogLine("summon sync: our summon sends an actor now (after %llu ms without one)",
                        static_cast<unsigned long long>(tick - g_noActorSince));
                g_noActorSince = 0;
                g_noActorNoticed = false;
                g_actorEverSent = true;
            }
        }
    } else {
        if (g_wasOut && CanLog())
            LogLine("summon sync: our summon is gone: the other games hide it%s",
                g_actorEverSent || !g_whyOn ? "" : " (it never sent an actor: they had nothing to show)");
        if (g_wasOut) {
            g_noActorSince = 0;
            g_noActorNoticed = false;
            g_actorEverSent = false;
            g_stuckReports = 0;
        }
        g_wasOut = false;
        if (g_goneLeft <= 0) {
            g_lastRow = 0;
            return;
        }
        --g_goneLeft;
        pkt.row = g_lastRow;
    }
    pkt.counter = ++g_counter;
    g_lastOwn = pkt;
    NetLinkSendRaw(&pkt, static_cast<int>(sizeof(pkt)));
}

// The extra figures of our own Limit (limit_figure_rules.hpp), noted when the game makes them.
struct OwnFigure {
    Addr actor = 0;
    Dword handle = 0;
    Dword object = 0;
    Byte serial = 0;
};
OwnFigure g_figure[limit_figure::kFigures];
Byte g_figureSerial = 0;
int g_figuresGoneLeft = 0;
Dword g_figureCounter = 0;
constexpr Addr kActorMatrix = 0x40, kActorFade = 0xA08;

bool CaptureFigure(const OwnFigure& own, limit_figure::Pose& out) {
    SummonActorPose pose;
    if (!IsLive(own.actor) || !CapturePose(own.actor, pose) || pose.obj != own.object) return false;
    __try {
        if (Get<Dword>(own.actor + 8) != own.handle || freed_actor::IsDying(Get<Dword>(own.actor + 0x120))) return false;
        const Addr m = own.actor + kActorMatrix;
        out.object = own.object;
        for (int i = 0; i < 3; ++i) out.pos[i] = Get<float>(m + 0x30 + 4 * static_cast<Addr>(i));
        out.yaw = limit_figure::YawOf(Get<float>(m + 0x20), Get<float>(m + 0x28));
        out.motion = pose.motion;
        out.motionTime = pose.motionTime;
        out.serial = own.serial;
        out.fade = limit_figure::FadeOut(Get<float>(own.actor + kActorFade));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

void SendOwnFigures() {
    if (!g_figuresOn) return;
    limit_figure::Packet pkt {};
    bool any = false;
    for (int i = 0; i < limit_figure::kFigures; ++i) {
        OwnFigure& own = g_figure[i];
        if (own.actor == 0) continue;
        limit_figure::Pose pose {};
        if (CaptureFigure(own, pose)) pkt.figure[i] = pose, any = true;
        else own = {};
    }
    if (any) g_figuresGoneLeft = limit_figure::kGoneRepeats;
    else if (g_figuresGoneLeft-- <= 0) {
        g_figuresGoneLeft = 0;
        return;
    }
    pkt.tag = limit_figure::kTag;
    pkt.ver = limit_figure::kVersion;
    pkt.build = NetLinkBuild();
    pkt.counter = ++g_figureCounter;
    pkt.room = Get<Word>(GameBase() + kNow);
    NetLinkSendRaw(&pkt, static_cast<int>(sizeof(pkt)));
}

// While our room changes its actors are not read, but the summon goes on: the others keep its time and stay without Drive.
// At our title it is over: nothing reads the field there, so its end is told from here.
void SendOwnBetweenRooms() {
    if (g_wasOut && GameAtTitle()) {
        LogLine("summon sync: our game is at its title: our summon is gone for the others");
        g_wasOut = false;
        g_lastOwn.phase = 0;
        g_noActorSince = 0;
        g_noActorNoticed = false;
        g_actorEverSent = false;
        g_stuckReports = 0;
    }
    if (!g_wasOut && g_goneLeft-- <= 0) {
        g_goneLeft = 0;
        return;
    }
    g_lastOwn.count = 0;
    g_lastOwn.counter = ++g_counter;
    NetLinkSendRaw(&g_lastOwn, static_cast<int>(sizeof(g_lastOwn)));
}

// ---- Receiver --------------------------------------------------------------------------------------------------

Dword HandleOf(Addr actor) {
    __try {
        return Get<Dword>(actor + 8);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// Parked entry i still names the actor we parked there (same address and the same handle).
bool ParkedStill(int i) { return g_parked[i] != 0 && HandleOf(g_parked[i]) == g_parkedHandle[i]; }

void Park(Addr actor) {
    if (actor == 0) return;
    for (int i = 0; i < kParkedCap; ++i) {
        if (g_parked[i] == 0 || g_parked[i] == actor || !ParkedStill(i)) {
            g_parked[i] = actor;
            g_parkedHandle[i] = HandleOf(actor);
            return;
        }
    }
}

void Forget(StandIn& s) {
    const Dword failed = s.failedObj;
    const std::uint64_t retryAt = s.noModelRetryAt;
    const unsigned tries = s.noModelTries;
    const Dword noModelObj = s.noModelObj;
    const std::uint64_t areaRetryAt = s.areaRetryAt;
    const Dword roomHeldObj = s.roomHeldObj;
    const std::uint64_t roomRetryAt = s.roomRetryAt;
    const kh2coop::summon::LateWait late = s.late;
    const unsigned long long noticed = s.noticed;
    s = StandIn {};
    s.late = late;
    s.noticed = noticed;
    s.failedObj = failed;
    s.noModelRetryAt = retryAt;
    s.noModelTries = tries;
    s.noModelObj = noModelObj;
    s.areaRetryAt = areaRetryAt;
    s.roomHeldObj = roomHeldObj;
    s.roomRetryAt = roomRetryAt;
}

// The actor's render instance (+0x7B0), 0 when unreadable. Its constructor (exe+0x3B3200) writes 0 when its file set
// gives no model. Such an actor is still updated, and its effects' first bone read crashes at exe+0x1A7B05, so it must
// be taken away.
Addr InstanceOf(Addr actor) {
    __try {
        return Get<Addr>(actor + kActorModel);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

Addr ModelObjectOf(Addr actor) {
    __try {
        return Get<Addr>(actor + kActorModelObject);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// The Drive / Limit area (file groups 5000-5099) holds our Drive Form's files or a summon's, never both (the game
// greys Summon in a Form and Drive during a summon); only a friend's stand-in puts both there. Then our drop(5000)
// (exe+0x40D108) or the revert (exe+0x3E772E) moves files under it, or it is built without a model: crashes at
// exe+0x1A7B05 and exe+0x39CC89. So a friend's stand-in is taken away, and its files not asked for, through our form's
// start and end (summon_rules.hpp HoldForForm), or for the whole form with KEEP_IN_DRIVE off. The form byte is read
// every frame, so the moment after a form counts even when no summon was out during it. A stand-in kept through the
// form asks its files in group 5000 or above the files in use.
std::uint64_t Since(std::uint64_t at, std::uint64_t now) { return at == 0 ? kh2coop::summon::kNeverMs : now - at; }

kh2coop::summon::FormHold FormHoldNow() {
    const std::uint64_t now = GetTickCount64();
    const std::uint8_t form = Get<Byte>(GameBase() + kForm);
    if (form != g_formSeen) {  // (the first look at a form we start the session in counts as a rise)
        if (form != 0) {
            g_formRiseAt = now;
            g_censusAt = now + 3000;  // the groups our form's files took, once its start has settled (FormCensus)
        } else {
            g_formEndAt = now;
            g_censusAt = 0;
        }
        g_formSeen = form;
    }
    return kh2coop::summon::HoldForForm(form, Since(g_formRiseAt, now), Since(g_formEndAt, now), Since(g_lastAreaDropAt, now),
        g_keepInDrive);
}

bool DriveAreaOurs() { return FormHoldNow() != kh2coop::summon::FormHold::None; }

void LetGo(StandIn& s);

// One short message per summon and kind, so a stand-in kept back on purpose doesn't look like a bug.
void NoticeOnce(unsigned player, StandIn& s, Dword obj, kh2coop::summon::NoticeKind kind) {
    if (!g_noticeOn || obj == 0 || !kh2coop::summon::NoticeDue(s.noticed, obj, kind)) return;
    wchar_t text[96];
    _snwprintf_s(text, _TRUNCATE, kind == kh2coop::summon::NoticeKind::FileSpace ? L"Player %u's summon: waiting for file space"
                                                                                  : L"Player %u's summon: not shown in your Drive Form",
        player + 1);
    InfoPanelNotice(text, 3000);
}

// One line when a heard summon's stand-in starts waiting for a new reason (not again while the reason stays).
void NoteBlock(unsigned player, int index, StandIn& s, Dword want, kh2coop::summon::Block why) {
    if (!g_whyOn || !kh2coop::summon::BlockLogDue(s.lastBlock, why)) return;
    ++g_whyLogs;
    LogLine("summon sync: player %u's summon %d (object %#x): no stand-in yet: %s", player + 1, index, want,
        kh2coop::summon::BlockName(why));
}

void HoldForOwnForm(unsigned player, int index, StandIn& s, Dword want, kh2coop::summon::FormHold why) {
    const bool transition = why == kh2coop::summon::FormHold::Transition;
    if (!transition) NoticeOnce(player, s, want, kh2coop::summon::NoticeKind::DriveForm);  // (a transition is not worth a notice)
    if (transition) {  // KEEP_IN_DRIVE: one line per taken-away stand-in / per held episode
        if (s.actor != 0) {
            ++g_keepTakeAways;
            if (CanLog())
                LogLine("summon sync: player %u's summon %d (object %#x): our Drive Form changes (form %u): its stand-in is "
                    "taken away for the transition and made again after it (KEEP_IN_DRIVE; %u such so far)", player + 1, index,
                    s.obj, static_cast<unsigned>(Get<Byte>(GameBase() + kForm)), g_keepTakeAways);
            LetGo(s);
        } else if (!s.heldForForm && CanLog()) {
            LogLine("summon sync: player %u's summon %d: not made while our Drive Form changes (form %u; KEEP_IN_DRIVE): made "
                "when the transition has settled", player + 1, index,
                static_cast<unsigned>(Get<Byte>(GameBase() + kForm)));
        }
    } else if (s.actor != 0) {
        if (CanLog())
            LogLine("summon sync: player %u's summon %d (object %#x): our Sora is in a Drive Form (form %u): its stand-in is "
                "taken away until the form is over (the Drive area holds the form's files)", player + 1, index, s.obj,
                static_cast<unsigned>(Get<Byte>(GameBase() + kForm)));
        LetGo(s);
    } else if (!s.heldForForm && CanLog()) {
        LogLine("summon sync: player %u's summon %d: not shown while our Sora is in a Drive Form or just left one (form %u)",
            player + 1,
            index, static_cast<unsigned>(Get<Byte>(GameBase() + kForm)));
    }
    s.queuedObj = 0;
    s.loadingObj = 0;  // its files are asked for afresh once the form is over
    kh2coop::summon::HoldBegin(s.hold, GetTickCount64());
    s.heldForForm = true;
}

// A stand-in without a model is made again a moment later: 250 ms the first three times, then every 2 s (no give-up:
// the summon stays shown once its files can give a model). The wait belongs to that summon object only.
void NoteNoModel(StandIn& s, Dword obj) {
    if (s.noModelObj != obj) s.noModelTries = 0;
    s.noModelObj = obj;
    ++s.noModelTries;
    s.noModelRetryAt = GetTickCount64() + (s.noModelTries <= 3 ? 250u : 2000u);
}

// Hides or shows; true when the actor is in that state now.
bool ShowStandIn(StandIn& s, bool show) {
    if (s.actor == 0) return !show;
    if (s.shown == show) return true;
    if (StandInShowActor(s.actor, show)) s.shown = show;
    return s.shown == show;
}

// The actor's resource set (+0x910: +0x920 model, +0x928, +0x930 motions) holds each file by its data place, and the game's
// release (exe+0x39DA10) finds the file by that place. After a layout moved a file the release finds none and writes
// through a null entry (exe+0x39DA55). So note each entry when the stand-in is made (entries stay put, only the data
// moves) and give moved files' uses back through them before the game takes it away.
constexpr Addr kSetFiles[3] = {0x920, 0x928, 0x930};

// The model file's data place in the actor's resource set (+0x920), 0 when unreadable (the 'built without a model' line).
Addr ModelFilePlaceOf(Addr actor) {
    __try {
        return Get<Addr>(actor + kSetFiles[0]);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

void NoteFileEntries(StandIn& s) {
    __try {
        using HandleToActor = Addr(__fastcall*)(Dword);
        const auto decode = reinterpret_cast<HandleToActor>(GameBase() + kHandleToActor);
        for (int k = 0; k < 3; ++k) {
            s.fileEntry[k] = 0;
            const Addr place = Get<Addr>(s.actor + kSetFiles[k]);
            if (place == 0) continue;
            Addr entry = Get<Addr>(GameBase() + kFileList);
            for (unsigned i = 0; entry && i < 4096; ++i) {
                if (Get<Addr>(entry + 0x58) == place) {
                    s.fileEntry[k] = entry;
                    break;
                }
                entry = decode(Get<Dword>(entry + 0x70));
            }
        }
        // A layout frees a file of group >= 10000 when it is past the 128th list entry or past the heap top (exe+0x39D590),
        // and exe+0x39CCA0 ages it by 50 per drop. Log where this stand-in's files stand, to see how far from that cut they are.
        if (g_whyOn && CanLog()) {
            unsigned total = 0;
            Addr entry = Get<Addr>(GameBase() + kFileList);
            for (; entry && total < 4096; ++total) entry = decode(Get<Dword>(entry + 0x70));
            char text[256] = {};
            int used = 0;
            for (int k = 0; k < 3 && used < 190; ++k) {
                if (s.fileEntry[k] == 0) continue;
                unsigned at = 0;
                Addr e = Get<Addr>(GameBase() + kFileList);
                for (; e && e != s.fileEntry[k] && at < 4096; ++at) e = decode(Get<Dword>(e + 0x70));
                const int n = _snprintf_s(text + used, sizeof(text) - used, _TRUNCATE, " file %d group %d at list index %u;", k,
                    static_cast<int>(Get<Dword>(s.fileEntry[k] + 0x48)), at);
                if (n > 0) used += n;  // -1 = truncated (the buffer is still terminated): keep what fits
            }
            // the margin to the 128-entry cut (a group >= 10000 file sits at the tail and is cut first)
            const int margin = kh2coop::summon::CutMargin(total);
            LogLine("summon sync: file list census for object %#x: %u entries (%d before the layout's cut of 128%s);%s", s.obj,
                total, margin, kh2coop::summon::CutGuardOk(total) ? "" : "; TOO NEAR: a stand-in's files would be cut first",
                used ? text : " none noted");
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Logs which groups the files in use stand in while we wear a Drive Form, and whether a stand-in asked at group 5000
// would pass spawn_sync.cpp BlockingFile or wait behind files in use above it. At most 60 lines.
void FormCensus(const char* what, Dword obj) {
    if (!g_whyOn || g_censusLogs >= 60) return;
    int groups[16] = {};
    unsigned counts[16] = {};
    unsigned kinds = 0, entries = 0, inUseTotal = 0;
    int top = -1;
    bool faulted = false;
    __try {
        using HandleToActor = Addr(__fastcall*)(Dword);
        const auto decode = reinterpret_cast<HandleToActor>(GameBase() + kHandleToActor);
        Addr entry = Get<Addr>(GameBase() + kFileList);
        for (; entry && entries < 4096; ++entries, entry = decode(Get<Dword>(entry + 0x70))) {
            if (Get<Byte>(entry + 2) == 0) continue;
            const int group = Get<int>(entry + 0x48);
            if (group < 5000 || group >= 10000) continue;
            ++inUseTotal;
            if (group > top) top = group;
            unsigned k = 0;
            while (k < kinds && groups[k] != group) ++k;
            if (k == kinds && kinds < 16) groups[kinds++] = group;
            if (k < kinds) ++counts[k];
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        faulted = true;
    }
    char text[200] = {};
    int used = 0;
    for (unsigned k = 0; k < kinds && used < 180; ++k) {
        const int n = _snprintf_s(text + used, sizeof(text) - used, _TRUNCATE, " %d x%u;", groups[k], counts[k]);
        if (n > 0) used += n;
    }
    ++g_censusLogs;
    const int ask = kh2coop::summon::StandInGroup(top);
    LogLine("summon sync: Drive area census (%s%s%#x): form %u, %u list entries (%d before the cut of 128), %u files in use in groups "
        "5000-9999:%s highest %d: a stand-in is asked in group %d%s%s", what, obj ? ", object " : "", obj, static_cast<unsigned>(g_formSeen),
        entries, kh2coop::summon::CutMargin(entries), inUseTotal, used ? text : " none;", top,
        ask != 0 ? ask : 5000, ask == 5000 ? " (its own: nothing in use is above it)" : ask != 0 ? " (above the in-use files: stage B)"
                                                                                          : " (REFUSED: files in use sit above the area)",
        faulted ? "; the list read faulted" : "");
}

// Gives back the uses of files that moved (their place no longer matches) and clears those places; `all` does it for
// every file (before a drop, while they are still in place). True when every use went back.
bool GiveBackMovedFiles(StandIn& s, bool all = false) {
    bool ok = true;
    __try {
        const std::size_t n = std::strlen(s.model);
        for (int k = 0; k < 3; ++k) {
            const Addr field = s.actor + kSetFiles[k];
            const Addr place = Get<Addr>(field);
            const Addr entry = s.fileEntry[k];
            if (place == 0) continue;
            if (!all && entry != 0 && Get<Addr>(entry + 0x58) == place) continue;  // still there: the release finds it
            // Moved: the use goes back through the noted entry, if that is still this object's file.
            const char* name = entry ? reinterpret_cast<const char*>(entry + 4) : "";
            const bool ours = entry && n && std::strncmp(name, "obj/", 4) == 0 && std::strncmp(name + 4, s.model, n) == 0 &&
                              name[4 + n] == '.';
            const std::int16_t uses = ours ? Get<std::int16_t>(entry + 2) : 0;
            if (uses > 0) Put<std::int16_t>(entry + 2, static_cast<std::int16_t>(uses - 1));
            else ok = false;  // a use we can't give back stays with the file (only kept loaded a little longer)
            Put<Addr>(field, 0);
        }
        Put<Addr>(s.actor + kActorMotionCtrl, 0);  // the motion set BindMotionSet gave it may be at an old place too
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return ok;
}

// The game's shutdown start on the actor (it is then taken away). False: not available or it faulted.
bool ShutDown(Addr actor) {
    if (!g_shutdownOk) return false;
    __try {
        if (freed_actor::IsDying(Get<Dword>(actor + 0x120))) return true;  // already being taken away
        reinterpret_cast<void(__fastcall*)(Addr)>(GameBase() + kShutdownStart)(actor);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_shutdownOk = false;
        LogLine("summon sync: the game's shutdown start faulted: stand-ins are only hidden from now on");
        return false;
    }
}

// Ends the stand-in: hidden and taken away by the game. Kept hidden it would still update through its model, and a
// layout moving that file (companions returning, exe+0x3E772E) crashes it at exe+0x1A7B9A. One the game can't take
// away stays ours (parked) until the room goes.
void LetGo(StandIn& s) {
    if (s.actor != 0) {
        ShowStandIn(s, false);
        if (s.doomed && IsLive(s.actor) && !GiveBackMovedFiles(s) && CanLog())
            LogLine("summon sync: a stand-in's moved files couldn't all be given back (object %#x): kept loaded", s.obj);
        if (!IsLive(s.actor) || !ShutDown(s.actor)) Park(s.actor);
    }
    Forget(s);
}

bool WriteTransform(Addr actor, const SummonActorPose& pose) {
    __try {
        const Addr body = actor + kActorBody;
        for (int i = 0; i < 3; ++i) Put<float>(body + 0x30 + 4 * i, pose.pos[i]);
        WriteHeading(actor, pose.yaw);
        if (g_buildMode != 0) {  // a party member class actor only (puppet.cpp WritePoseTransform's fields)
            // Movement left in these would pull it off the place we write before the next frame.
            std::memset(reinterpret_cast<void*>(actor + 0xB98), 0, 3 * sizeof(float));  // velocity
            std::memset(reinterpret_cast<void*>(actor + 0x690), 0, 3 * sizeof(float));  // carry
            std::memset(reinterpret_cast<void*>(actor + 0xA48), 0, 0x18);               // acceleration terms
            Put<Byte>(actor + 0x18C, static_cast<Byte>(Get<Byte>(actor + 0x18C) | 0x40));  // no actor/terrain collision
        }
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// -1: fault, 0: the motion isn't in this actor's set, 1: it is.
int HasMotion(Addr actor, int motion) {
    __try {
        using FindMotionFn = int(__fastcall*)(Addr, int);
        const auto find = reinterpret_cast<FindMotionFn>(GameBase() + kFindMotion);
        return find(actor + kActorMotionCtrl, motion) >= 0 ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

int ShownMotion(Addr actor) {
    __try {
        return static_cast<int>(Get<Dword>(actor + kActorAnimId));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

// The game's own test that an object's files are all in (exe+0x3E6100, spawn_sync.cpp's ObjectLoaded).
bool ObjectFilesLoaded(Dword obj) {
    __try {
        return reinterpret_cast<bool (*)(std::uint32_t, std::uintptr_t)>(GameBase() + 0x3E6100)(obj, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The highest group of a file in use in 5000-9999; -1 when none, -2 when the list could not be read (the caller refuses).
int MaxGroupInUse() {
    int top = -1;
    __try {
        using HandleToActor = Addr(__fastcall*)(Dword);
        const auto decode = reinterpret_cast<HandleToActor>(GameBase() + kHandleToActor);
        Addr entry = Get<Addr>(GameBase() + kFileList);
        for (unsigned n = 0; entry && n < 4096; ++n, entry = decode(Get<Dword>(entry + 0x70))) {
            if (Get<Byte>(entry + 2) == 0) continue;
            const int group = Get<int>(entry + 0x48);
            if (group >= 5000 && group < 10000 && group > top) top = group;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -2;
    }
    return top;
}

// With KEEP_IN_DRIVE in a Drive Form, the stand-in's files are asked in the group above every file in use, since a file
// in use above group 5000 blocks an ask at the type's own group. -1 = the game's own ask; 0 = no group free (logged).
int StandInAskGroupNow(unsigned player, int index, Dword want) {
    const bool inForm = Get<Byte>(GameBase() + kForm) != 0;
    if (!g_standInGroupOn || !g_keepInDrive || !inForm) return -1;
    const int top = MaxGroupInUse();
    const int group = top == -2 ? 0 : kh2coop::summon::StandInAskGroup(true, true, true, top);
    if (group == 0) {
        ++g_standInGroupRefusals;
        if (CanLog() && g_standInGroupRefusals <= 20)
            LogLine("summon sync: player %u's summon %d (object %#x): no file group is free above the Drive files in use (highest %d, "
                "form %u): not asked for, no stand-in (%u such so far)", player + 1, index, want, top,
                static_cast<unsigned>(Get<Byte>(GameBase() + kForm)), g_standInGroupRefusals);
        return 0;
    }
    ++g_standInGroupAsks;
    if (CanLog() && g_standInGroupAsks <= 30)
        LogLine("summon sync: player %u's summon %d (object %#x): our Sora is in a Drive Form (form %u): its files are asked in "
            "group %d, above the files in use (highest %d; %u such asks so far; KH2COOP_SUMMON_STANDIN_GROUP)",
            player + 1, index, want, static_cast<unsigned>(Get<Byte>(GameBase() + kForm)), group, top, g_standInGroupAsks);
    return group;
}

int NeedFilesGuarded(Dword obj, bool fresh, int askGroup = -1) {
    __try {
        return SpawnShareNeedFiles(obj, kFileGraceFrames, fresh, askGroup);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 2;
    }
}

Addr g_settingOn = 0;  // the stand-in whose motion is being set now, and that motion
int g_settingMotion = -1;

// False: the stand-in can't be used any more (the game faulted in its motion call).
bool SteerMotion(unsigned player, int index, StandIn& s, const SummonActorPose& pose) {
    if (pose.otherBank) return true;
    const int motion = static_cast<int>(pose.motion);
    const bool restarted = motion == s.lastMotion && pose.motionTime + 1.0f < s.lastTime;  // the same clip again
    s.lastTime = pose.motionTime;
    if (motion == s.lastMotion && !restarted) return true;
    if (g_frame < s.motionRetryAt) return true;
    const int has = HasMotion(s.actor, motion);
    if (has != 1) {
        s.motionRetryAt = g_frame + kMotionRetryFrames;  // the set may still be attaching: ask again later
        if ((has < 0 || s.motionRefusals++ == 0) && CanLog())
            LogLine("summon sync: player %u's summon %d motion %d %s", player + 1, index,
                motion, has < 0 ? "faulted in the motion lookup"
                                : "isn't in the stand-in's set: not played (logged once for this stand-in)");
        return has >= 0;
    }
    g_settingOn = s.actor;
    g_settingMotion = motion;
    const bool set = ProxySetMotionGuarded(s.actor, motion);
    g_settingOn = 0;
    if (!set) {
        if (CanLog()) LogLine("summon sync: player %u's summon %d: the game faulted setting motion %d: stand-in let go",
            player + 1, index, motion);
        return false;
    }
    s.lastMotion = motion;
    if (!s.motionChecked) {
        s.motionChecked = true;
        const int now = ShownMotion(s.actor);
        LogLine("summon sync: player %u's summon %d: first motion %d set, the stand-in plays %d%s", player + 1, index,
            motion, now, now == motion ? "" : " (it didn't take)");
    }
    return true;
}

// Genie's stand-in wears the summoner's Drive Form as his module does it (exe+0x1CF370): every form part hidden, then
// the slot's part shown; a slot with no part of its own (none owned) leaves them all hidden, as the game does.
void WearGenieForm(unsigned player, StandIn& s, Byte slot) {
    if (!g_partsOk || s.obj != kGenieObject || s.formShown == slot) return;
    static const int kFormParts[] = {2, 3, 4, 5, 6};
    const int show = slot == 1 ? 2 : slot == 2 ? 3 : slot == 4 ? 4 : slot == 5 ? 5 : 0;
    __try {
        if (Get<Addr>(s.actor + kActorModel) == 0) return;  // its model isn't there yet: tried again next frame
        using PartFn = void(__fastcall*)(Addr, Dword);
        const auto hide = reinterpret_cast<PartFn>(GameBase() + kPartHide);
        const auto showPart = reinterpret_cast<PartFn>(GameBase() + kPartShow);
        for (const int part : kFormParts) hide(s.actor, static_cast<Dword>(part));
        if (show) showPart(s.actor, static_cast<Dword>(show));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_partsOk = false;
        LogLine("summon sync: setting Genie's form parts faulted: his stand-in keeps its look (off from now on)");
        return;
    }
    s.formShown = slot;
    if (CanLog())
        LogLine("summon sync: player %u's Genie wears form slot %u: part %d shown, the other form parts hidden", player + 1,
            static_cast<unsigned>(slot), show);
}

// The bytes each summon's files take in the Drive / Limit area, measured in game. A summon not listed counts as the
// biggest.
struct SummonFiles {
    Dword obj;
    std::uint64_t bytes;
};
constexpr SummonFiles kSummonFiles[] = {
    {0x6c8, 0x156800},  // command 0x1BF: obj/P_EX350 + obj/P_EX360
    {0x30a, 0x2B4800},  // command 0x58: obj/N_HB040_BTL
    {0x45b, 0x1BE800},  // command 0x132: obj/P_EX330
    {0x7f5, 0x270000},  // command 0x59, Genie: obj/P_AL010
};
constexpr std::uint64_t kSummonFilesAtMost = 0x2C0000;
constexpr std::uint64_t kRoomRetryMs = 2000;

std::uint64_t SummonFileBytes(Dword obj) {
    for (const SummonFiles& f : kSummonFiles)
        if (f.obj == obj) return f.bytes;
    return kSummonFilesAtMost;
}

// A stand-in's files are asked for only when they fit under the file heap's floor where the Drive / Limit area stands
// now (FormLookDriveAreaFits); else it waits and is looked at again every 2 s. Asking anyway (on top of Limit files
// still there) pushed files past the floor onto the actor heap and crashed the allocator (exe+0x19C366).
bool StandInFilesFit(unsigned player, int index, StandIn& s, Dword want) {
    long long spare = 0;
    const std::uint64_t bytes = SummonFileBytes(want);
    if (FormLookDriveAreaFits(bytes, spare)) {
        if (s.roomHeldObj == want)
            LogLine("summon sync: player %u's summon %d: object %#x's files fit now (%lld KB left under the file heap's "
                "floor with them): asked for", player + 1, index, want, spare >> 10);
        s.roomHeldObj = 0;
        s.roomRetryAt = 0;
        return true;
    }
    s.roomRetryAt = GetTickCount64() + kRoomRetryMs;
    if (s.roomHeldObj != want) {
        s.roomHeldObj = want;
        FormLookReportStandInRoom(want, bytes, spare);  // what fills the area and which gate won't free it
        NoticeOnce(player, s, want, kh2coop::summon::NoticeKind::FileSpace);
        LogLine("summon sync: player %u's summon %d: object %#x's files NOT asked for: with them (about %llu KB) the file "
            "heap would have %lld KB left under its floor where the Drive / Limit area stands now, %llu KB are kept for "
            "the game's top blocks: its stand-in waits (looked at again every 2 s)", player + 1, index, want,
            static_cast<unsigned long long>(bytes >> 10), spare >> 10,
            static_cast<unsigned long long>(FileHeapReserve() >> 10));
    }
    return false;
}

// The objects a summon's script makes (Chicken Little's balls) show here by their effects (own_fx.cpp). Their files come in
// before the stand-in is made: once it stands, its own files are in use and nothing may be loaded in front of them. True while
// they are on their way, at most kHelperWaitMs: then it is made without them.
constexpr std::uint64_t kHelperWaitMs = 1500;
bool HelperFilesWait(unsigned player, int index, StandIn& s, Dword want, int askGroup) {
    const Dword helper = own_fx::HelperOf(want);
    if (helper == 0 || !g_fxOn || g_buildMode != 0 || ObjectFilesLoaded(helper)) return false;
    const std::uint64_t now = GetTickCount64();
    const bool first = s.helperAskedAt == 0;
    if (first) s.helperAskedAt = now;
    if (now - s.helperAskedAt > kHelperWaitMs) {
        if (CanLog())
            LogLine("summon sync: player %u's summon %d: the files of object %#x, which it makes, didn't come in %llu ms: shown without",
                player + 1, index, helper, static_cast<unsigned long long>(kHelperWaitMs));
        return false;
    }
    return NeedFilesGuarded(helper, first, askGroup) != 0;
}

// Another stand-in is here or on its way: the Drive area holds its files. Peter Pan and Tinker Bell are two of them, and
// freeing the area for the one would take the other away, back and forth, for as long as she flies with him.
bool AreaHasAnotherStandIn(const StandIn& self) {
    for (const Remote& r : g_remote)
        for (const StandIn& s : r.stand)
            if (&s != &self && (s.actor != 0 || s.loadingObj != 0 || s.queuedObj != 0)) return true;
    return false;
}

void DriveStandIn(unsigned player, int index, StandIn& s, Dword want, const SummonActorPose& pose, Word room, Byte form) {
    if (s.actor != 0 && !StillOurs(s)) {
        if (CanLog())
            LogLine("summon sync: player %u's summon %d stand-in (object %#x) left the actor list: forgotten", player + 1,
                index, s.obj);
        Forget(s);
    }
    if (want != 0) {
        const kh2coop::summon::FormHold hold = FormHoldNow();
        if (hold != kh2coop::summon::FormHold::None) {
            HoldForOwnForm(player, index, s, want, hold);
            return;
        }
    }
    if (s.heldForForm) {
        s.heldForForm = false;
        // How long it was held back, so that a summon never shown reads as "held" in the log and not as a missing actor. Once
        // per episode. KH2COOP_SUMMON_HOLD_LOG=0 leaves out the numbers.
        const unsigned long long heldMs = kh2coop::summon::HoldEnd(s.hold, GetTickCount64());
        if (g_holdLogOn) {
            g_holdMsTotal += heldMs;
            ++g_holdEpisodes;
            if (CanLog())
                LogLine("summon sync: player %u's summon %d: held back for our Drive Form for %llu ms (%s; %llu ms over %u "
                    "episodes this run)", player + 1, index, heldMs,
                    want != 0 ? "the summon was still out: its stand-in is made again" : "the summon ended first: never shown",
                    g_holdMsTotal, g_holdEpisodes);
        } else if (want != 0 && CanLog()) {  // (a summon that ended during our form is not made again)
            LogLine("summon sync: player %u's summon %d: our Drive Form is over: its stand-in is made again", player + 1,
                index);
        }
    }
    if (s.actor != 0 && s.doomed) {  // its files moved under it: taken away, made again from where they are now
        if (CanLog())
            LogLine("summon sync: player %u's summon %d (object %#x): its files moved: taken away, made again", player + 1,
                index, s.obj);
        LetGo(s);
    }
    if (want == 0) {
        s.lastBlock = kh2coop::summon::Block::None;
        if (s.actor != 0 && CanLog())
            LogLine("summon sync: player %u's summon %d (object %#x) ended: its stand-in is taken away", player + 1, index,
                s.obj);
        LetGo(s);
        s.failedObj = 0;  // the next summon may load where this one couldn't
        s.late = kh2coop::summon::LateWait {};  // the wait ends with the summon
        s.noticed = 0;
        s.noModelTries = 0;
        s.noModelRetryAt = 0;
        s.noModelObj = 0;
        s.areaRetryAt = 0;
        s.roomHeldObj = 0;
        s.roomRetryAt = 0;
        s.helperAskedAt = 0;
        return;
    }
    if (s.actor != 0 && s.obj != want) LetGo(s);  // another summon
    if (s.actor == 0) {
        if (MenuIsOpen()) {  // one that is here moves on behind a live menu; a new one needs files where the menu's models lie
            NoteBlock(player, index, s, want, kh2coop::summon::Block::BehindMenu);
            return;
        }
        if (want == s.failedObj) {
            NoteBlock(player, index, s, want, kh2coop::summon::Block::LatchedFailure);
            return;
        }
        if (s.queuedObj != 0) {
            NoteBlock(player, index, s, want, kh2coop::summon::Block::QueuedBuild);
            return;
        }
        // Files that ran out of their wait are polled every frame, never asked for afresh (a second preload of files the game
        // is still reading crashes), and built the frame they are loaded.
        if (s.late.obj != 0) {
            switch (kh2coop::summon::LateStep(s.late, want, ObjectFilesLoaded(want), GetTickCount64())) {
                case kh2coop::summon::LateAct::Hold:
                    NoteBlock(player, index, s, want, kh2coop::summon::Block::LateWait);
                    return;
                case kh2coop::summon::LateAct::Build:
                    ++g_lateBuilt;
                    if (CanLog())
                        LogLine("summon sync: player %u's summon %d: object %#x's files arrived late: its stand-in is made now",
                            player + 1, index, want);
                    s.loadingObj = want;
                    break;
                case kh2coop::summon::LateAct::Recheck:
                    s.loadingObj = want;  // (the ask went out before: not a fresh one, no room check)
                    break;
                default: break;
            }
        }
        if (s.noModelRetryAt != 0 && s.noModelObj == want && GetTickCount64() < s.noModelRetryAt) {
            NoteBlock(player, index, s, want, kh2coop::summon::Block::NoModelWait);  // built without a model a moment ago
            return;
        }
        if (s.areaRetryAt != 0 && GetTickCount64() < s.areaRetryAt) {
            // taken away at a drop of the Drive area a moment ago: the game lays the area out again first
            NoteBlock(player, index, s, want, kh2coop::summon::Block::AreaWait);
            return;
        }
        // A new stand-in whose files aren't here needs room first, when the game's own Limit reload won't make it
        // (FormLookFreeLimitAreaForStandIn).
        if (s.loadingObj != want && s.late.obj != want && !ObjectFilesLoaded(want)) {
            if (s.roomHeldObj == want && GetTickCount64() < s.roomRetryAt) {  // no room a moment ago
                NoteBlock(player, index, s, want, kh2coop::summon::Block::RoomWait);
                return;
            }
            if (!AreaHasAnotherStandIn(s)) FormLookFreeLimitAreaForStandIn(want);
            if (!StandInFilesFit(player, index, s, want)) {
                NoteBlock(player, index, s, want, kh2coop::summon::Block::RoomWait);
                return;
            }
        }
        const int askGroup = StandInAskGroupNow(player, index, want);
        if (askGroup == 0) {  // no group free above the files in use: not asked for (logged), looked at again next frame
            NoteBlock(player, index, s, want, kh2coop::summon::Block::NoStandInGroup);
            return;
        }
        const int files = NeedFilesGuarded(want, kh2coop::summon::AskFresh(s.late, s.loadingObj, want), askGroup);  // the first ask of this stand-in is a new one
        if (files == 3) {  // nothing sent yet: the room is looked at again when it does go out
            s.loadingObj = 0;
            s.late = kh2coop::summon::LateWait {};
            NoteBlock(player, index, s, want, kh2coop::summon::Block::FilesNotSent);
            return;
        }
        if (files == 1) {
            s.late = kh2coop::summon::LateWait {};  // the game has a fresh ask in flight (a dropped one was asked again)
            if (s.loadingObj != want && CanLog())
                LogLine("summon sync: player %u's summon %d: loading object %#x's files", player + 1, index, want);
            s.loadingObj = want;
            return;
        }
        if (files != 0) {
            const bool first = s.late.obj != want;
            if (g_lateWaitOn) {
                kh2coop::summon::LateEnter(s.late, want, GetTickCount64());
                s.loadingObj = want;
                if (!first) return;  // a recheck that is still late: nothing new to say
                ++g_lateWaits;
            } else {
                s.failedObj = want;
            }
            if (CanLog())
                LogLine("summon sync: player %u's summon %d: object %#x's files can't be loaded here (late or no loader): "
                    "%s", player + 1, index, want,
                    g_lateWaitOn ? "waiting for them, polled every frame, built when they arrive (looked at again every 3 s)"
                                 : "not shown for now");
            // what holds the Drive / Limit area (groups 5000-5099), so a jam explains itself; FormLookFreeLimitAreaForStandIn
            // only frees it when no Limit record is eligible
            FormLookDebugLimitReload();
            return;
        }
        if (HelperFilesWait(player, index, s, want, askGroup)) return;
        s.queuedObj = want;
        s.queuedRoom = room;
        for (int i = 0; i < 3; ++i) s.queuedPos[i] = pose.pos[i];
        s.queuedPos[3] = 1.0f;
        s.queuedYaw = pose.yaw;
        return;  // SummonSyncSpawnStep builds it; it is driven from the next frame on
    }
    if (InstanceOf(s.actor) == 0) {  // its model went after it was made (the build's check saw one): never driven so
        if (CanLog())
            LogLine("summon sync: player %u's summon %d (object %#x) at exe+0x%llX lost its model (+0x7B0 0): taken away, "
                "made again", player + 1, index, s.obj, static_cast<unsigned long long>(s.actor - GameBase()));
        const Dword obj = s.obj;
        const bool canTakeAway = g_shutdownOk;
        LetGo(s);
        NoteNoModel(s, obj);
        if (!canTakeAway) s.failedObj = obj;  // parked, not taken away: no more of them for this summon
        return;
    }
    ShowStandIn(s, true);
    WearGenieForm(player, s, form);
    if (!WriteTransform(s.actor, pose)) {
        if (CanLog()) LogLine("summon sync: player %u's summon %d: its transform faulted: let go", player + 1, index);
        LetGo(s);
        return;
    }
    if (!SteerMotion(player, index, s, pose)) LetGo(s);
}

// A stand-in for one of his Limit's figures. Its files are never asked for: they are here with our own Limits' files, or it is
// not shown. So it waits for nothing and frees nothing.
void DriveFigure(unsigned player, int index, StandIn& s, const limit_figure::Pose& pose, bool fresh, Word room) {
    if (s.actor != 0 && !StillOurs(s)) Forget(s);
    const Dword want = fresh && FormHoldNow() == kh2coop::summon::FormHold::None ? pose.object : 0;
    if (s.actor != 0 && (s.doomed || want != s.obj || pose.serial != s.serial)) LetGo(s);
    if (want == 0) {
        s = StandIn {};
        return;
    }
    if (s.actor == 0) {
        const std::uint64_t now = GetTickCount64();
        if (s.queuedObj != 0 || s.failedObj == want || MenuIsOpen() || now < s.areaRetryAt || (s.noModelObj == want && now < s.noModelRetryAt) ||
            !ObjectFilesLoaded(want))
            return;
        s.queuedObj = want;
        s.queuedRoom = room;
        for (int i = 0; i < 3; ++i) s.queuedPos[i] = pose.pos[i];
        s.queuedPos[3] = 1.0f;
        s.queuedYaw = pose.yaw;
        s.serial = pose.serial;
        return;
    }
    SummonActorPose as {};
    as.obj = want;
    for (int i = 0; i < 3; ++i) as.pos[i] = pose.pos[i];
    as.yaw = pose.yaw;
    as.motion = pose.motion;
    as.motionTime = pose.motionTime;
    if (InstanceOf(s.actor) == 0 || !WriteTransform(s.actor, as) || !SteerMotion(player, index, s, as)) {
        LetGo(s);
        s.failedObj = want;
        return;
    }
    __try {
        Put<float>(s.actor + kActorFade, pose.fade / 255.0f);
        Put<float>(s.actor + kActorFade + 4, 0.0f);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// How long this sender may stay quiet before its summon counts as gone (pure rule: summon_rules.hpp SilenceLimitMs).
Dword SilenceFor(const Remote& r) {
    return static_cast<Dword>(kh2coop::summon::SilenceLimitMs(r.gapMs, g_adaptiveSilence));
}

bool Fresh(const Remote& r, Word ourRoom, Dword now) {
    return r.heardMs != 0 && now - r.heardMs < SilenceFor(r) && r.last.phase != 0 && r.last.room == ourRoom;
}

// Another player's summon is out, in any room (one summon at a time across the party). The first such player, or -1.
int OtherSummoner(unsigned self, Dword now) {
    for (unsigned p = 0; p < kPartyPlayerCount; ++p) {
        if (p == self) continue;
        const Remote& r = g_remote[p];
        if (r.heardMs != 0 && now - r.heardMs < SilenceFor(r) && r.last.phase != 0) return static_cast<int>(p);
    }
    return -1;
}

void StepRest(unsigned self) {
    bool shared = false;
    for (unsigned p = 0; p < kPartyPlayerCount && !shared; ++p) shared = p != self && NetLinkPlayerPlays(p);
    const bool before = g_rest.on;
    summon_rest::Step(g_rest, g_ownState != 0 || OtherSummoner(self, NetLinkNowMs()) >= 0, shared, NetLinkNowMs(),
                      SessionSettingInt("KH2COOP_SUMMON_REST_S", summon_rest::kSeconds));
    if (g_rest.on != before) LogLine("summon sync: %s", g_rest.on ? "a summon left: nobody calls the next one yet" : "the wait after the summon is over");
}

// Two summons started within a packet's time: the lower player number keeps its own, ours is dismissed (exe+0x3DE010).
// Only once fully out: a dismissal while the start task still built the actor crashed in the world draw (exe+0x1D065B).
void KeepOneSummon(unsigned self) {
    if (g_ownState == 0) {
        g_ownDismissAsked = false;
        return;
    }
    if (!g_ownFullyOut || g_ownDismissAsked) return;
    const Dword now = NetLinkNowMs();
    for (unsigned p = 0; p < self && p < kPartyPlayerCount; ++p) {
        const Remote& r = g_remote[p];
        if (r.heardMs == 0 || now - r.heardMs >= SilenceFor(r) || r.last.phase == 0 || r.last.phase == 3) continue;
        g_ownDismissAsked = true;
        if (!g_dismissOk) {
            LogLine("summon sync: player %u's summon is out too, but the game's dismissal isn't the build we know: ours "
                "stays", p + 1);
            return;
        }
        __try {
            reinterpret_cast<void(__fastcall*)()>(GameBase() + kDismiss)();
            LogLine("summon sync: player %u's summon came out at the same time as ours: one at a time, the lower player "
                "number keeps it; ours is dismissed", p + 1);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            g_dismissOk = false;
            LogLine("summon sync: the game's dismissal faulted: ours stays (off from now on)");
        }
        return;
    }
}

Addr BuildCutsceneActor(Dword obj, const float* pos, float yaw) {
    __try {
        using Factory = Addr(__fastcall*)(Dword, const float*, float);
        return reinterpret_cast<Factory>(GameBase() + kFactory)(obj | kCutsceneBit, pos, yaw);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// The real summon's build (start task exe+0x3DE610) without what makes it the game's: no slot, state, row, player
// flags or appear script. The party member constructor gives the object's motion set. Its brain stays off, the game's
// motion requests on it are refused and its hits never count.
Addr BuildSummonActor(Dword obj, const float* pos, bool keepFrozen) {
    __try {
        const Addr exe = GameBase();
        const Addr row = reinterpret_cast<Addr(__fastcall*)(Dword)>(exe + kObjectEntry)(obj);
        if (row == 0) return 0;
        const Addr actor = reinterpret_cast<Addr(__fastcall*)(std::uint64_t)>(exe + kAlloc)(kSummonActorSize);
        if (actor == 0) return 0;
        reinterpret_cast<void(__fastcall*)(Addr, Addr, const float*, int)>(exe + kPartyCtor)(actor, row, pos, 0);
        Put<Dword>(actor, reinterpret_cast<Dword(__fastcall*)(Addr)>(exe + kActorToHandle)(exe + kSummonClass));
        Put<Dword>(actor + 0x6C8, Get<Dword>(actor + 0x6C8) | 0x400000u);  // as the game's build: not a target
        Put<Dword>(actor + 0x8C8, Get<Dword>(actor + 0x8C8) & ~0x10u);
        Put<Dword>(actor + 0xAC, 1);
        const Addr cls = reinterpret_cast<Addr(__fastcall*)(Dword)>(exe + kHandleToActor)(Get<Dword>(actor));
        const Addr registerFn = Get<Addr>(Get<Addr>(cls) + 8);  // the class's +8: into the actor list
        reinterpret_cast<void(__fastcall*)(Addr, Addr)>(registerFn)(cls, actor);
        if (!keepFrozen) Put<Dword>(actor + 0x120, Get<Dword>(actor + 0x120) & ~1u);  // the task's last step: released
        return actor;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// The copy of player p in our game: the party's registered copy, or with two players the puppet's.
Addr CopyOfPlayer(unsigned p, unsigned self) {
    if (PartyPlayersEnabled()) return PartyPlayerForPeer(p);
    return self <= 1 && p == 1 - self ? ProxyCloneActor() : 0;
}

void EndCallOrb(unsigned p, CallOrb& o, const char* why) {
    if (o.fx != 0 && FormLookEffectInstanceLive(o.fx, GameBase() + kCommonFxGroup)) {
        __try {
            reinterpret_cast<void(__fastcall*)(Addr)>(GameBase() + kEffectEnd)(o.fx);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    if (o.fx != 0 && CanLog()) LogLine("summon sync: player %u's call light on its copy ended (%s)", p + 1, why);
    o.fx = 0;
    o.copy = 0;
}

// The copy playing the call motion gets the orb, ended when it leaves the motion, after 4 s or when the copy goes.
// The orb is only created in the field's effect mode (1): behind a menu (mode 3) a field actor is read as a menu model
// and its first bone fetch faults at exe+0x1A7B05. Until then `done` stays false.
void CallOrbStep(unsigned self, Dword now) {
    if (!g_fxOn) return;
    for (unsigned p = 0; p < kPartyPlayerCount; ++p) {
        if (p == self) continue;
        CallOrb& o = g_orb[p];
        const Addr copy = CopyOfPlayer(p, self);
        int motion = -1;
        __try {
            if (copy != 0) motion = Get<int>(copy + kActorMotionNow);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            motion = -1;
        }
        if (o.fx != 0) {
            // A copy out of reach for a moment (the puppet's copy reads as none while a layout moves files) keeps its orb; one
            // off the actor chain, or another actor, ends it.
            if (copy != 0 && copy != o.copy) {
                EndCallOrb(p, o, "its copy changed");
                o.done = false;  // the new copy gets its own orb if it is in the call too
            }
            else if (copy == 0 && !IsLive(o.copy)) EndCallOrb(p, o, "its copy is gone");
            else if (copy != 0 && motion != kCallMotion) EndCallOrb(p, o, "the call is over");
            else if (now - o.madeMs > kCallOrbMaxMs) EndCallOrb(p, o, "4 s");
            continue;
        }
        if (copy == 0) continue;  // out of reach this frame: nothing is decided
        if (motion != kCallMotion) {
            o.done = false;
            o.heldLogged = false;
            continue;
        }
        const Dword mode = ReadEffectMode(GameBase());
        const CallOrbAct act = CallOrbDecision(true, o.done, static_cast<unsigned>(mode));
        if (act == CallOrbAct::Skip) continue;
        if (act == CallOrbAct::Wait) {
            if (!o.heldLogged && CanLog())
                LogLine("summon sync: player %u's copy calls a summon (motion 0x8A) while our effects are in mode %u (a menu is up): "
                        "the call light waits", p + 1, static_cast<unsigned>(mode));
            o.heldLogged = true;
            continue;
        }
        o.heldLogged = false;
        o.done = true;
        Addr fx = 0;
        __try {
            using Create = Addr(__fastcall*)(Addr, Dword, std::uint64_t, std::uint64_t, Dword, Addr);
            fx = reinterpret_cast<Create>(GameBase() + kCreateEffect)(GameBase() + kCommonFxGroup, kCallOrbEffect, 0, 1, 0,
                                                                      copy);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            fx = 0;
        }
        if (fx != 0) {
            o.fx = fx;
            o.copy = copy;
            o.madeMs = now;
            ++g_orbsMade;
        }
        if (CanLog())
            LogLine("summon sync: player %u's copy calls a summon (motion 0x8A): %s (%u so far)", p + 1,
                fx ? "its call light shown" : "the call light was NOT made", g_orbsMade);
    }
}

// The stand-in's effect group takes the PAX of its object's effects file (obj/<model>.a.us), so its motions' triggers
// start the summon's effects. The cutscene actor's build leaves it without one.
void GiveStandInEffects(unsigned player, int index, const StandIn& s) {
    if (!g_fxOn || s.actor == 0 || s.model[0] == 0) return;
    char name[48];
    std::snprintf(name, sizeof(name), "obj/%s.a.us", s.model);
    const Addr file = LoadedFileData(name);
    const Addr pax = file != 0 ? FormLookPointActorEffects(s.actor, file) : 0;
    if (CanLog())
        LogLine("summon sync: player %u's summon %d: %s", player + 1, index,
            pax != 0 ? "its effects come from its own file's PAX (its moves show them)"
            : file != 0 ? "its effects file gave no PAX: no effects shown" : "its effects file isn't loaded: no effects shown");
}

// The highest group among the stand-in's noted files; -1 when none was noted; a large number when a read faulted (so a
// caller that moves files takes the stand-in away rather than trusting it).
int StandFilesMaxGroup(const StandIn& s) {
    int top = -1;
    __try {
        for (int k = 0; k < 3; ++k) {
            const Addr entry = s.fileEntry[k];
            if (entry == 0) continue;
            const int group = Get<int>(entry + 0x48);
            if (group > top) top = group;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 1 << 20;
    }
    return top;
}

// Takes the stand-in away while its files are still where it took them: every use is given back first, since a release
// after a layout looks a moved file up by its old place and writes through a null entry (exe+0x39DA55). Used before a
// drop and before a look's ask.
void TakeStandInAwayWithFiles(StandIn& s) {
    ShowStandIn(s, false);
    if (IsLive(s.actor) && !GiveBackMovedFiles(s, true) && CanLog())
        LogLine("summon sync: a stand-in's files couldn't all be given back at the drop (object %#x): kept loaded", s.obj);
    s.doomed = false;  // its uses are back and its places clear: LetGo has nothing more to give back
    LetGo(s);
}

// True when one of the stand-in's noted files is in groups [from, 10000), which the game's drop(from) takes; true too
// when none was noted (it goes: a blink rather than a model drawn from freed files).
bool FilesInDrop(const StandIn& s, int from) {
    bool noted = false;
    __try {
        for (int k = 0; k < 3; ++k) {
            const Addr entry = s.fileEntry[k];
            if (entry == 0) continue;
            noted = true;
            const int group = Get<int>(entry + 0x48);
            if (group >= from && group < 10000) return true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return true;
    }
    return !noted;
}

constexpr std::uint64_t kAfterAreaDropMs = kh2coop::summon::kFormSettleMs;  // the area's layout and reloads settle first

void LetGoAll(const char* why) {
    bool any = false;
    for (Remote& r : g_remote) {
        for (StandIn& s : r.stand) {
            any = any || s.actor != 0;
            LetGo(s);
        }
        r = Remote {};
    }
    if (any && CanLog()) LogLine("summon sync: every stand-in let go (%s)", why);
}

}  // namespace

void SummonSyncInit() {
    g_on = SettingInt("KH2COOP_SUMMON_SYNC", 1) != 0;
    g_figuresOn = g_on && SettingInt("KH2COOP_LIMIT_FIGURES", 1) != 0;
    if (!g_figuresOn) LogLine("summon sync: the extra figures of a friend's Limit are not shown");
    g_buildMode = SettingInt("KH2COOP_SUMMON_STANDIN", 0);
    g_greyOn = SettingInt("KH2COOP_SUMMON_GREY", 1) != 0;
    g_adaptiveSilence = SettingInt("KH2COOP_SUMMON_SILENCE_ADAPT", 1) != 0;
    g_fxOn = SettingInt("KH2COOP_SUMMON_FX", 1) != 0;
    g_lateWaitOn = SettingInt("KH2COOP_SUMMON_LATE_WAIT", 1) != 0;
    g_noticeOn = SettingInt("KH2COOP_SUMMON_NOTICE", 1) != 0;
    g_holdLogOn = SettingInt("KH2COOP_SUMMON_HOLD_LOG", 1) != 0;
    g_whyOn = SettingInt("KH2COOP_SUMMON_WHY", 1) != 0;
    g_keepInDrive = SettingInt("KH2COOP_SUMMON_KEEP_IN_DRIVE", summon::kKeepInDriveDefault) != 0;
    g_dropAll = SettingInt("KH2COOP_SUMMON_DROP_ALL", 1) != 0;
    g_standInGroupOn = SettingInt("KH2COOP_SUMMON_STANDIN_GROUP", 1) != 0;  // inert unless KEEP_IN_DRIVE is on
    if (g_buildMode < 0 || g_buildMode > 2) g_buildMode = 0;
    if (g_on && GameBase())
        g_shutdownOk = kh2coop::ExeCodeIs(kShutdownStart, kShutdownStartSig, sizeof(kShutdownStartSig));
    if (g_on && GameBase())
        g_dismissOk = kh2coop::ExeCodeIs(kDismiss, kDismissSig, sizeof(kDismissSig));
    if (g_on && GameBase())
        g_partsOk = kh2coop::ExeCodeIs(kPartHide, kPartCallSig, sizeof(kPartCallSig)) && kh2coop::ExeCodeIs(kPartShow, kPartCallSig, sizeof(kPartCallSig));
    LogLine("summon sync: %s%s", g_on ? "on (every player's summon shows in the other games as a stand-in)"
                                      : "off (SUMMON_SYNC=0: the other games show no summon)",
        g_on && !g_shutdownOk ? "; the game's shutdown start isn't the build we know: stand-ins are only hidden" : "");
    if (g_on)
        LogLine("summon sync: a friend's stand-in %s our Drive Form (KH2COOP_SUMMON_KEEP_IN_DRIVE=%d); every drop of the game's file "
            "groups takes it away first: %s (KH2COOP_SUMMON_DROP_ALL=%d)",
            g_keepInDrive ? "stays through, held only at the form's start and end and at a drop or look ask," : "is held back for the whole of",
            g_keepInDrive ? 1 : 0, g_dropAll ? "yes" : "only drop(>= 5000)", g_dropAll ? 1 : 0);
    if (g_on)
        LogLine("summon sync: a stand-in kept in our Drive Form asks its files in the group above the files in use: %s "
            "(KH2COOP_SUMMON_STANDIN_GROUP=%d; only with KEEP_IN_DRIVE)",
            g_standInGroupOn && g_keepInDrive ? "yes" : "no", g_standInGroupOn ? 1 : 0);
}

// form_look.cpp's drop hook, before the game's drop(from). The Drive / Limit area is dropped by the Limit reload
// (exe+0x3E772E), a Drive start (exe+0x40D108), a summon start (exe+0x3DE715) and our FormLookFreeLimitAreaForStandIn.
// A stand-in keeps raw pointers into its files and SummonSyncFileMoving hears only of moved files, not freed ones (crash
// exe+0x1D0814), so each with a file in the dropped groups is taken away now and asks still pending are redone. Both
// wait for the area to be laid out again.
void SummonSyncAreaDropping(int from) {
    if (!g_on) return;
    // drop(2000) / drop(0) demote groups 5000 up too.
    if (from < 5000 && !g_dropAll) return;
    OwnFxFilesGoing(nullptr);
    if (from <= kh2coop::summon::kAreaLastGroup) {  // the Drive area's groups are (maybe) demoted: a transition for a kept stand-in
        g_lastAreaDropAt = GetTickCount64();
        if (g_lastAreaDropAt == 0) g_lastAreaDropAt = 1;
    }
    const std::uint64_t retryAt = GetTickCount64() + kAfterAreaDropMs;
    for (unsigned p = 0; p < kPartyPlayerCount; ++p) {
        for (int i = 0; i < kStands; ++i) {
            StandIn& s = g_remote[p].stand[i];
            if (s.actor == 0) {
                if (s.queuedObj == 0 && s.loadingObj == 0) continue;
                if (CanLog())
                    LogLine("summon sync: player %u's summon %d: the Drive area is dropped (drop(%d)) while its files were "
                        "asked for: asked again once the area has settled", p + 1, i, from);
                s.queuedObj = 0;
                s.loadingObj = 0;
                s.areaRetryAt = retryAt;
                continue;
            }
            if (!StillOurs(s)) {  // freed by the game, maybe another actor at its address now: nothing of it is touched
                if (CanLog())
                    LogLine("summon sync: player %u's summon %d stand-in (object %#x) left the actor list before the Drive "
                        "area's drop (drop(%d)): forgotten", p + 1, i, s.obj, from);
                Forget(s);
                s.areaRetryAt = retryAt;
                continue;
            }
            if (!FilesInDrop(s, from)) continue;
            if (CanLog())
                LogLine("summon sync: player %u's summon %d (object %#x): the Drive area is dropped (drop(%d)): its "
                    "stand-in is taken away before its files go, made again once they are loaded", p + 1, i, s.obj, from);
            TakeStandInAwayWithFiles(s);
            if (g_keepInDrive) ++g_keepTakeAways;
            s.areaRetryAt = retryAt;
        }
    }
}

// A copy's Drive look (group 5050 / 5060) or second Keyblade is about to be asked for. With KEEP_IN_DRIVE in our form, a
// stand-in whose files sit above the ask's group would be moved by the insertion (exe+0x39DD70) under a live actor: it
// goes first. Stand-ins not yet made wait, so none is built while the look loads.
void SummonSyncLookAsking(int askGroup) {
    if (!g_on || !g_keepInDrive) return;
    const bool inForm = Get<Byte>(GameBase() + kForm) != 0;
    const std::uint64_t retryAt = GetTickCount64() + kAfterAreaDropMs;
    for (unsigned p = 0; p < kPartyPlayerCount; ++p) {
        for (int i = 0; i < kStands; ++i) {
            StandIn& s = g_remote[p].stand[i];
            const int standMax = s.actor != 0 && StillOurs(s) ? StandFilesMaxGroup(s) : -1;
            const auto act = kh2coop::summon::LookAskAction(g_keepInDrive, inForm, standMax, askGroup);
            if (act == kh2coop::summon::LookAskAct::Nothing) return;
            if (act == kh2coop::summon::LookAskAct::TakeAwayFirst) {
                ++g_keepTakeAways;
                if (CanLog())
                    LogLine("summon sync: player %u's summon %d (object %#x): a look asks for files in group %d, behind this "
                        "stand-in's (group %d): it is taken away first and made again once they are loaded (KEEP_IN_DRIVE)",
                        p + 1, i, s.obj, askGroup, standMax);
                TakeStandInAwayWithFiles(s);
                s.areaRetryAt = retryAt;
            } else if (s.actor == 0 && s.queuedObj == 0 && s.loadingObj == 0) {
                if (s.areaRetryAt < retryAt) s.areaRetryAt = retryAt;  // not made while the look's load goes out
            }
        }
    }
}

bool SummonSyncFileMoving(const char* fileName) {
    if (!g_on || fileName == nullptr || std::strncmp(fileName, "obj/", 4) != 0) return false;
    OwnFxFilesGoing(fileName + 4);
    bool ours = false;
    for (Remote& r : g_remote) {
        for (StandIn& s : r.stand) {
            if (s.actor == 0 || s.model[0] == 0) continue;
            const std::size_t n = std::strlen(s.model);
            if (std::strncmp(fileName + 4, s.model, n) == 0 && fileName[4 + n] == '.') {
                s.doomed = true;
                ours = true;
            }
        }
    }
    return ours;
}

unsigned SummonSyncStandInActors(std::uintptr_t* out, unsigned cap) {
    unsigned n = 0;
    if (!g_on) return 0;
    for (const Remote& r : g_remote)
        for (const StandIn& s : r.stand)
            if (s.actor != 0 && n < cap) out[n++] = s.actor;
    for (int i = 0; i < kParkedCap; ++i)
        if (ParkedStill(i) && n < cap) out[n++] = g_parked[i];
    return n;
}

void SummonSyncOnPacket(const char* buf, int n) {
    if (!g_on || n < static_cast<int>(sizeof(SummonPacket))) return;
    SummonPacket pkt;
    std::memcpy(&pkt, buf, sizeof(pkt));
    if (pkt.ver != kVersion || pkt.buildId != NetLinkBuild() || pkt.count > 2) return;
    for (int i = 0; i < pkt.count; ++i) {  // only summon objects, in a slot the game has: never build anything else
        if (pkt.actor[i].slot > 1 || !IsSummonObject(pkt.actor[i].obj)) return;
        // These go into the stand-in's transform and motion call as they come: a NaN or a 1e30 would put the actor outside the
        // world (packet_checks.hpp).
        const SummonActorPose& a = pkt.actor[i];
        if (!packet_checks::PositionOk(a.pos) || !packet_checks::YawOk(a.yaw) || !packet_checks::ClipTimeOk(a.motionTime)) {
            // Counted and logged, so a dropped packet is not silent.
            static unsigned dropped = 0;
            if (++dropped <= 5 || dropped % 500 == 0)
                LogLine("summon sync: a summon packet dropped: actor %d (object %#x) has place (%g, %g, %g), facing %g or clip time %g "
                    "out of range (%u so far)", i, a.obj, static_cast<double>(a.pos[0]), static_cast<double>(a.pos[1]),
                    static_cast<double>(a.pos[2]), static_cast<double>(a.yaw), static_cast<double>(a.motionTime), dropped);
            return;
        }
    }
    const unsigned sender = NetLinkReceivePlayerId();
    if (sender >= kPartyPlayerCount || sender == NetLinkPlayerId()) return;
    Remote& r = g_remote[sender];
    const Dword now = NetLinkNowMs();
    const bool restarted = r.heardMs == 0 || now - r.heardMs > SilenceFor(r) || pkt.counter + 64 < r.last.counter;
    if (!restarted && pkt.counter <= r.last.counter) return;
    // A first stall restarts above, so its gap is learned too when it is the same summon.
    const bool sameSummon = r.heardMs != 0 && r.last.phase != 0 && pkt.counter + 64 >= r.last.counter;
    if (!sameSummon) r.gapMs = 0;
    else {  // learn the sender's packet gap (a stalled sender must not lose its stand-in every stall)
        const std::uint64_t before = kh2coop::summon::SilenceLimitMs(r.gapMs, g_adaptiveSilence);
        r.gapMs = kh2coop::summon::NextGapMs(r.gapMs, now - r.heardMs);
        const std::uint64_t after = kh2coop::summon::SilenceLimitMs(r.gapMs, g_adaptiveSilence);
        if (after > before) {
            ++g_silenceWidened;
            if (r.gapLogs < 6 && CanLog()) {
                ++r.gapLogs;
                LogLine("summon sync: player %u's packets come %llu ms apart: its silence limit is now %llu ms (was %llu)",
                    sender + 1, static_cast<unsigned long long>(r.gapMs), static_cast<unsigned long long>(after),
                    static_cast<unsigned long long>(before));
            }
        }
    }
    if (pkt.phase != 0 && !r.announced && CanLog())
        LogLine("summon sync: player %u's summon (row %u, %u actor%s, object %#x) heard", sender + 1,
            static_cast<unsigned>(pkt.row), static_cast<unsigned>(pkt.count), pkt.count == 1 ? "" : "s",
            pkt.count ? pkt.actor[0].obj : 0u);
    if (g_whyOn && pkt.phase != 0 && (!r.announced || restarted)) r.heardAtMs = GetTickCount64(), r.firstActorMs = 0;
    if (g_whyOn && pkt.phase != 0 && pkt.count > 0 && r.firstActorMs == 0) {
        r.firstActorMs = GetTickCount64();
        if (r.heardAtMs != 0 && CanLog())
            LogLine("summon sync: player %u's summon: its first packet with an actor (object %#x) came %llu ms after the first "
                "packet", sender + 1, pkt.actor[0].obj, static_cast<unsigned long long>(r.firstActorMs - r.heardAtMs));
    }
    if (pkt.phase == 0) r.heardAtMs = r.firstActorMs = 0;
    r.announced = pkt.phase != 0;
    r.last = pkt;
    r.heardMs = now != 0 ? now : 1;
}

void LimitFigureMade(std::uintptr_t actor, std::uint32_t object, std::uint32_t kind) {
    if (!g_figuresOn || kind != limit_figure::kMadeByScript || !limit_figure::Shown(object)) return;
    OwnFigure* place = nullptr;
    for (OwnFigure& own : g_figure)
        if (own.actor == actor || (!place && own.actor == 0)) place = &own;
    if (!place) return;
    if (++g_figureSerial == 0) g_figureSerial = 1;
    *place = OwnFigure {actor, HandleOf(actor), object, g_figureSerial};
}

std::uintptr_t LimitFigureOwn(int place) {
    const OwnFigure& own = g_figure[place];
    return own.actor != 0 && IsLive(own.actor) && HandleOf(own.actor) == own.handle ? own.actor : 0;
}

std::uintptr_t LimitFigureStandIn(unsigned player, int place) {
    const StandIn& s = g_remote[player].stand[kSummonStands + place];
    return s.actor != 0 && !s.doomed && StillOurs(s) ? s.actor : 0;
}

void LimitFiguresOnPacket(const char* buf, int n) {
    limit_figure::Packet pkt;
    if (!g_figuresOn || !limit_figure::Read(buf, n, NetLinkBuild(), pkt)) return;
    const unsigned sender = NetLinkReceivePlayerId();
    if (sender >= kPartyPlayerCount || sender == NetLinkPlayerId()) return;
    Remote& r = g_remote[sender];
    const Dword now = NetLinkNowMs();
    if (r.figuresMs != 0 && now - r.figuresMs < limit_figure::kFreshMs && pkt.counter <= r.figures.counter && pkt.counter + 64 >= r.figures.counter) return;  // an older one
    r.figures = pkt;
    r.figuresMs = now != 0 ? now : 1;
}

void SummonSyncFrame(bool roomTransition) {
    if (!g_on || !GameBase()) return;
    ++g_frame;
    (void)DriveAreaOurs();  // notes our Drive Form every frame: the moment after it counts even with no summon out
    if (g_censusAt != 0 && GetTickCount64() >= g_censusAt) {  // 3 s into a form: the groups its files took
        g_censusAt = 0;
        FormCensus("3 s into our Drive Form", 0);
    }
    const unsigned self = NetLinkPlayerId();
    if (self != g_selfId) {  // a new place in the party: what we drove belongs to the old numbering
        if (g_selfId != 0xFFFFFFFFu) LetGoAll("our player number changed");
        g_selfId = self;
    }
    if (roomTransition) {
        for (unsigned p = 0; p < kPartyPlayerCount; ++p) EndCallOrb(p, g_orb[p], "room change");
        for (Remote& r : g_remote) {
            for (StandIn& s : r.stand) {
                if (s.actor != 0 && CanLog()) LogLine("summon sync: room change: a stand-in (object %#x) goes with the room", s.obj);
                s = StandIn {};
            }
        }
        for (Addr& p : g_parked) p = 0;
        for (OwnFigure& own : g_figure) own = {};
        SendOwnBetweenRooms();
        g_rest = {};  // a fight tried again starts without a wait
        return;  // nothing is read while the room changes: the slots may name freed actors
    }
    SendOwn();
    SendOwnFigures();
    StepRest(self);
    CallOrbStep(self, NetLinkNowMs());
    if (WorldBehindMenu()) {  // our world stands still behind a menu: nothing is built or moved
        if (g_whyOn)
            for (unsigned p = 0; p < kPartyPlayerCount; ++p) {
                Remote& r = g_remote[p];
                if (p == self || r.last.phase == 0 || r.heardMs == 0) continue;
                if (kh2coop::summon::BlockLogDue(r.frameBlock, kh2coop::summon::Block::BehindMenu)) {
                    ++g_whyLogs;
                    LogLine("summon sync: player %u's summon (row %u): no stand-in: %s", p + 1,
                        static_cast<unsigned>(r.last.row), kh2coop::summon::BlockName(kh2coop::summon::Block::BehindMenu));
                }
            }
        return;
    }
    KeepOneSummon(self);

    const Word ourRoom = Get<Word>(GameBase() + kNow);
    const Dword now = NetLinkNowMs();
    for (unsigned p = 0; p < kPartyPlayerCount; ++p) {
        if (p == self) continue;
        Remote& r = g_remote[p];
        // Phase 3 is the summon leaving, for about two seconds: its stand-in leaves with it (the farewell and its light), but
        // none is made any more.
        const bool fresh = Fresh(r, ourRoom, now);
        if (g_whyOn) {  // a heard summon with nothing made for it says why, once per change
            const kh2coop::summon::Block fb = kh2coop::summon::FrameBlock(r.heardMs != 0, now - r.heardMs, r.last.phase,
                r.last.room == ourRoom, r.last.count, SilenceFor(r));
            if (kh2coop::summon::BlockLogDue(r.frameBlock, fb)) {
                ++g_whyLogs;
                LogLine("summon sync: player %u's summon (row %u, state %u): no stand-in: %s (its room %#x, ours %#x)", p + 1,
                    static_cast<unsigned>(r.last.row), static_cast<unsigned>(r.last.phase), kh2coop::summon::BlockName(fb),
                    static_cast<unsigned>(r.last.room), static_cast<unsigned>(ourRoom));
            }
        }
        Dword want[2] = {0, 0};
        const SummonActorPose* pose[2] = {&r.last.actor[0], &r.last.actor[1]};
        for (int i = 0; fresh && i < r.last.count; ++i) {
            const SummonActorPose& a = r.last.actor[i];
            if (r.last.phase == 3 && r.stand[a.slot].actor == 0) continue;
            want[a.slot] = a.obj;
            pose[a.slot] = &a;
        }
        for (int slot = 0; slot < 2; ++slot)
            DriveStandIn(p, slot, r.stand[slot], want[slot], *pose[slot], ourRoom, r.last.form);
        const bool heard = r.figuresMs != 0 && now - r.figuresMs < limit_figure::kFreshMs && r.figures.room == ourRoom;
        for (int i = 0; i < limit_figure::kFigures; ++i)
            DriveFigure(p, kSummonStands + i, r.stand[kSummonStands + i], r.figures.figure[i], heard, ourRoom);
    }
}

void SummonSyncSpawnStep() {
    if (!g_on) return;
    const Word ourRoom = Get<Word>(GameBase() + kNow);
    const bool roomReady = Get<Byte>(GameBase() + kInField) != 0;
    for (unsigned p = 0; p < kPartyPlayerCount; ++p) {
        for (int i = 0; i < kStands; ++i) {
            StandIn& s = g_remote[p].stand[i];
            if (s.queuedObj == 0) continue;
            const Dword obj = s.queuedObj;
            const bool figure = i >= kSummonStands;
            s.queuedObj = 0;
            // Checked again: since the frame that queued it the room may have changed, the files gone, or our Sora driven.
            {   // one reason per drop, logged once per change
                const bool driveOurs = DriveAreaOurs();
                const bool checkFiles = roomReady && s.queuedRoom == ourRoom && !driveOurs;
                const int askGroup = checkFiles && !figure ? StandInAskGroupNow(p, i, obj) : -1;  // the same group as the ask (0 = none free)
                const bool filesMissing = checkFiles && (figure ? !ObjectFilesLoaded(obj) : askGroup == 0 || NeedFilesGuarded(obj, false, askGroup) != 0);
                const kh2coop::summon::Block why =
                    kh2coop::summon::SpawnDropReason(roomReady, s.queuedRoom == ourRoom, driveOurs, filesMissing);
                if (why != kh2coop::summon::Block::None) {
                    NoteBlock(p, i, s, obj, why);
                    continue;
                }
            }
            if (!SpawnShareFactoryOk()) {
                s.failedObj = obj;
                if (CanLog()) LogLine("summon sync: the actor factory didn't match at start: no stand-in for object %#x", obj);
                continue;
            }
            const Addr built = figure || g_buildMode == 0 ? BuildCutsceneActor(obj, s.queuedPos, s.queuedYaw)
                                                : BuildSummonActor(obj, s.queuedPos, g_buildMode == 2);
            if (built == 0) {
                s.failedObj = obj;
                if (CanLog())
                    LogLine("summon sync: the factory made nothing for player %u's summon %d (object %#x)", p + 1, i, obj);
                continue;
            }
            // Its model first, before any motion or effect: one the constructor left without (+0x7B0 0) is taken away at once and
            // made again a moment later.
            const Addr instance = InstanceOf(built);
            if (instance == 0) {
                const Addr modelObj = ModelObjectOf(built);
                const Addr modelFile = ModelFilePlaceOf(built);
                const bool takenAway = IsLive(built) && ShutDown(built);
                NoteNoModel(s, obj);
                if (!takenAway) {  // a live model-less actor the game can't take away: no more of them for this summon
                    Park(built);
                    s.failedObj = obj;
                }
                if (CanLog())
                    LogLine("summon sync: player %u's summon %d (object %#x) at exe+0x%llX built without a model (+0x7B0 0, "
                        "+0xA88 %p, model file place %p): %s (try %u)", p + 1, i, obj,
                        static_cast<unsigned long long>(built - GameBase()), reinterpret_cast<void*>(modelObj),
                        reinterpret_cast<void*>(modelFile), takenAway ? "taken away, made again in a moment"
                                                                      : "parked, not made again for this summon",
                        s.noModelTries);
                continue;
            }
            s.actor = built;  // kept even if not on the chain yet: it is ours (hits, motions), the next frame decides
            s.obj = obj;
            s.builtId = SafeObjectIdOf(built);
            s.doomed = false;
            CopyModelName(obj, s.model, sizeof(s.model));
            LogModelFiles(s.model);
            NoteFileEntries(s);
            Addr set = 0;
            const bool bound = (!figure && g_buildMode != 0) || BindMotionSet(built, s.model, set);
            if (figure || g_buildMode == 0) GiveStandInEffects(p, i, s);
            s.shown = true;   // a new actor starts out visible
            s.lastMotion = -1;
            s.motionRetryAt = 0;
            s.motionChecked = false;
            ++g_built;
            if (Get<Byte>(GameBase() + kForm) != 0) {  // made inside our form (only possible with KEEP_IN_DRIVE)
                ++g_keepMade;
                if (g_keepMade <= 40)
                    LogLine("summon sync: player %u's summon %d (object %#x): made INSIDE our Drive Form (form %u; KEEP_IN_DRIVE, %u "
                        "such so far)", p + 1, i, obj, static_cast<unsigned>(Get<Byte>(GameBase() + kForm)), g_keepMade);
                if (g_keepMade <= 6) FormCensus("a stand-in made inside our form", obj);
            }
            LogLine("summon sync: made player %u's summon %d (object %#x) as %s at exe+0x%llX (%u made; "
                "on the actor chain: %s; its object row says %#x; motion set %s %p; model instance %p)", p + 1, i, obj,
                g_buildMode == 0 ? "a cutscene actor" : g_buildMode == 2 ? "a summon actor, frozen" : "a summon actor",
                static_cast<unsigned long long>(built - GameBase()), g_built, IsLive(built) ? "yes" : "NO", s.builtId,
                g_buildMode != 0 ? "its own" : bound ? "given" : "NOT given (its .mset isn't in)",
                reinterpret_cast<void*>(set), reinterpret_cast<void*>(instance));
        }
    }
}

std::uintptr_t SummonSyncOwnActor(int slot, std::uint32_t& object) {
    object = 0;
    Dword state = 0;
    Byte row = 0;
    Addr slots[2] = {0, 0};
    Addr task = 0;
    if (!g_on || !g_fxOn || !ReadOwnSummon(state, row, slots, task) || state == 0 || !IsLive(slots[slot])) return 0;
    object = SafeObjectIdOf(slots[slot]);
    return slots[slot];
}

std::uint32_t SummonSyncObjectOf(std::uintptr_t actor) { return IsLive(actor) ? SafeObjectIdOf(actor) : 0xFFFFFFFFu; }

std::uintptr_t SummonSyncStandInActor(unsigned player, int slot) {
    if (!g_on || !g_fxOn || g_buildMode != 0 || player >= kPartyPlayerCount) return 0;
    const StandIn& s = g_remote[player].stand[slot];
    return s.actor != 0 && !s.doomed && StillOurs(s) ? s.actor : 0;
}

int SummonSyncStandInMotion(std::uintptr_t actor) {
    if (!SummonSyncIsStandIn(actor)) return -1;
    return actor == g_settingOn ? g_settingMotion : Get<int>(actor + kActorMotionNow);
}

std::uintptr_t SummonSyncCopyOfPlayer(unsigned player) {
    const Addr copy = CopyOfPlayer(player, NetLinkPlayerId());
    return copy != 0 && IsLive(copy) ? copy : 0;
}

bool SummonSyncModelOf(std::uint32_t object, char* out, std::size_t size) {
    CopyModelName(object, out, size);
    return out[0] != 0;
}

std::uintptr_t SummonSyncEffectsFile(std::uint32_t object) {
    char model[32], name[48];
    if (!SummonSyncModelOf(object, model, sizeof(model))) return 0;
    std::snprintf(name, sizeof(name), "obj/%s.a.us", model);
    const Addr file = LoadedFileData(name);
    return file != 0 ? FormLookEffectsOf(file) : 0;
}

std::uint32_t SummonSyncFriendsObject(unsigned player) {
    if (player >= kPartyPlayerCount) return 0;
    const SummonPacket& last = g_remote[player].last;
    for (int i = 0; i < last.count && i < 2; ++i)
        if (last.actor[i].slot == 0) return last.actor[i].obj;
    return 0;
}

int SummonSyncFriendsTime(summon_gauge::Bar& bar) {
    const int who = g_on ? OtherSummoner(NetLinkPlayerId(), NetLinkNowMs()) : -1;
    if (who < 0) return -1;
    bar = {g_remote[who].last.timeBars, g_remote[who].last.timeLeft};
    return bar.bars != 0 ? who : -1;
}

bool SummonSyncResting() {
    static bool told = false;
    if (g_rest.on && !told)
        told = ShowTip(L"After a summon leaves, the party waits a minute before the next one.", GetTickCount64(), InfoPanelNotice);
    return g_rest.on;
}

bool SummonSyncOtherSummonOut() {
    if (!g_on || !g_greyOn) return false;
    const int who = OtherSummoner(NetLinkPlayerId(), NetLinkNowMs());
    if (who < 0) return false;
    // The menu asks every frame for every row it shows: log the first few times only.
    if (g_greyLogs++ < 4)
        LogLine("summon sync: our Summon and Drive are greyed: player %d's summon is out (one at a time)", who + 1);
    return true;
}

bool SummonSyncSkipsBrain(std::uintptr_t actor) {
    if (!SummonSyncIsStandIn(actor)) return false;
    if (g_brainSkips++ % 3600 == 0)  // the first, then once a minute
        LogLine("summon sync: a stand-in's brain skipped (%u times so far): it only moves as its player's game says",
            g_brainSkips);
    return true;
}

bool SummonSyncIsStandIn(std::uintptr_t actor) {
    if (!g_on || actor == 0) return false;
    for (const Remote& r : g_remote)
        for (const StandIn& s : r.stand)
            if (s.actor == actor) return true;
    for (int i = 0; i < kParkedCap; ++i)
        if (g_parked[i] == actor && ParkedStill(i)) return true;
    return false;
}

}  // namespace kh2coop
