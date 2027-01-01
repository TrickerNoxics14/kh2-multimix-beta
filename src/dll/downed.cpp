// "Downed" co-op rule. Normally a fatal blow ends the run. While a teammate's Sora is still standing in the same room,
// our Sora is instead held at 1 HP on the ground with its controls disabled. It stands again when a timer runs out,
// when the fight has been over for a while, when it receives a healing item or spell, or when the teammate's Mickey
// form lifts it. If no one remains standing, every game runs the normal Game Over.
//
// A patch that keeps visual effects ticking while they are off camera lives here too.

#include <windows.h>

#include <intrin.h>

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "aggro.hpp"
#include "avatar_link.hpp"
#include "common.hpp"
#include "down_clock_rules.hpp"
#include "down_menu.hpp"
#include "downed.hpp"
#include "log_words.hpp"
#include "form_look.hpp"
#include "freed_actor_rules.hpp"
#include "fx_range.hpp"
#include "name_tags.hpp"
#include "own_fx.hpp"
#include "party_link.hpp"
#include "party_players.hpp"
#include "party_presence_rules.hpp"
#include "pause_sync.hpp"
#include "player_body_rules.hpp"
#include "puppet.hpp"
#include "riku_hold.hpp"
#include "scene_away_rules.hpp"
#include "sound_guard.hpp"
#include "spawn_sync.hpp"
#include "stand_in.hpp"
#include "watch_bar.hpp"
#include "world_census.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

using u8 = std::uint8_t;
using u16 = std::uint16_t;
using u32 = std::uint32_t;
using u64 = std::uint64_t;
using uptr = std::uintptr_t;

// ---- addresses inside the game process (added to the exe base) ----------------------------------------------------
namespace gv {
constexpr uptr kNow = static_cast<uptr>(::kh2coop::offsets::kNow);    // byte world followed by byte room; world 0xFF means nothing loaded
constexpr uptr kInField = static_cast<uptr>(::kh2coop::offsets::kInField);      // byte; zero while a room is still loading
constexpr uptr kListHead = static_cast<uptr>(::kh2coop::offsets::kListHead); // pointer to our Sora's actor
constexpr uptr HpBlock = 0x2A23598;        // u32 current HP, then u32 maximum HP
constexpr uptr kAntiInBattle = static_cast<uptr>(::kh2coop::offsets::kAntiInBattle);    // u32; non-zero while enemies are active
constexpr uptr kSummonState = static_cast<uptr>(::kh2coop::offsets::kSummonState);    // u32: 0 none, 1 appear scene, 2 out, 3 leaving
constexpr uptr FrameTime = 0x717484;       // float: what this frame counts for, in 1/60 s (without slow motion)
constexpr uptr SummonSlot0 = 0x2A24EE8;    // u64: the summon actor
constexpr uptr SummonTask = 0x2A24EF8;     // u64: the summon's start (or end) task while it runs
}  // namespace gv

// ---- field offsets inside game objects ------------------------------------------------------------------------------
namespace fld {
constexpr uptr Motion = 0x180;          // i32 current motion id
constexpr uptr MotionTime = 0x19C;      // float, time inside the motion
constexpr uptr StatusBits = 0x9B8;      // u32
constexpr u32 DeadMask = 0x4;
constexpr uptr ObjectRow = 0x918;       // the object's table row, its number first
constexpr uptr WeaponPair = 0xD60;      // two consecutive u64 weapon pointers on the actor
constexpr uptr WeaponBits = 0x124;      // u32 on a weapon
constexpr u32 HiddenMask = 0x400;       // set while the weapon is sheathed
constexpr uptr FxSysData = 0xA0;        // effect system -> its data block
constexpr uptr FxSysSuspend = 0xF8;     // byte in that block: effects suspend when off camera
}  // namespace fld

// Motion ids.
constexpr int MotStand = 0;
constexpr int MotFallen = 54;
constexpr int MotOnGround = 252;
constexpr int MotStandUp = 253;

// Timing, in 1/60 s of play (Runtime::clock) unless stated.
constexpr u64 StandUpMaxFrames = 330;
constexpr float SheatheUntilTime = 238.0f;
constexpr float FallenTimeLimit = 18.0f;
constexpr u64 SettleFrames = 10;
constexpr u64 QuietFramesForRise = 360;  // the fight is over
constexpr u64 kNobodyHelpsFor = 300;     // nobody stands here who could heal us (they left, or are in another room)
constexpr u64 FormEndTimeout = 120;  // frames
constexpr u64 kTinkerBellFrames = 600;  // she brings Sora back 4 s after his death
constexpr u64 kRecoveryMs = 2000;  // no hits land for this long after getting up

// Code in the game exe (RVAs) and the bytes expected at each.
namespace code {
constexpr uptr ResolveHandler = 0x4AD270;
constexpr uptr ShowWeapon = 0x3D6A90;
constexpr uptr kEffectStart = static_cast<uptr>(::kh2coop::offsets::kEffectStart);
constexpr uptr FxTick = 0x2C28E0;
constexpr uptr kSoraRevive = static_cast<uptr>(::kh2coop::offsets::kSoraRevive);
// The game's death (exe+0x404D60 / 0x4051E0) does two things for a summon that the downed rule must do too: with Peter
// Pan out and Tinker Bell ready (exe+0x3DE320) it takes the Tinker Bell Game Over (kind 2: she revives Sora, no Game
// Over); otherwise, with a summon out (state 2), it dismisses it (exe+0x3DE010) and sets the stat block's +0x1AF.
constexpr uptr TinkerBellReady = 0x3DE320;  // () -> bool: Peter Pan's summon is out and Tinker Bell can revive
constexpr uptr DismissSummon = 0x3DE010;    // (): state 2 -> 3 and the summon's end task (the menu's Dismiss too)
constexpr uptr WeaponFlashSite = 0x3EFB69;  // return address of the per-frame appear flash call
constexpr uptr WeaponTrailSite = 0x3EFC61;  // return address of the weapon update's trail start (effect 10)

const u8 bytesResolve[] = {0x85, 0xC9, 0x75, 0x03, 0x33, 0xC0, 0xC3};
const u8 bytesShow[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8D, 0x99, 0x60, 0x0D, 0x00, 0x00};
const u8 bytesStartFx[] = {0x48, 0x83, 0xEC, 0x38, 0x4C, 0x8D, 0x91, 0x80, 0x00, 0x00, 0x00};
const u8 bytesFxTick[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x30};
const u8 bytesRevive[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x30, 0x83, 0xA1, 0xB8, 0x09, 0x00, 0x00, 0xFB};
const u8 bytesTinker[] = {0x48, 0x83, 0xEC, 0x28, 0xB9, 0x32, 0x01, 0x00, 0x00};
const u8 bytesDismiss[] = {0x48, 0x83, 0xEC, 0x48, 0x83, 0x3D};
}  // namespace code

// ---- runtime state --------------------------------------------------------------------------------------------------
enum class Stage { Standing, OnGround, Rising };

struct Runtime {
    bool enabled = false;
    Stage stage = Stage::Standing;
    uptr victim = 0;  // the actor that is on the ground or rising

    u64 tick = 0;          // frames counted since start
    u64 clock = 0;         // 1/60 s of play since start (down_clock::Step): the times below are counted with it
    u64 stageStart = 0;    // when the ground time or the rise began
    u64 quietStart = 0;    // when combat stopped; 0 while fighting or untracked
    u64 aloneStart = 0;    // since when nobody stands here who could heal us; 0 while somebody does
    u64 grace = 120;       // damage immunity after standing
    u64 graceEnd = 0;
    u64 tinkerUntil = 0;         // Tinker Bell brings us back from the death we are in

    bool riseRequested = false;
    bool killRequested = false;
    int riseHp = 0;  // 0 means use the standard rising HP
    bool roomRise = false;   // another room got us up: the HP of a get-up follows once our Sora is there
    bool overFromDown = false;  // everybody was down: our death has begun, the HP is 0 until a Continue or a Mickey

    bool hasGroundMotions = false;
    bool riseDone = false;
    float prevMotionTime = 0.0f;

    bool weaponOk = false;      // the weapon calls were verified
    bool weaponReturned = false;
    bool weaponSheathed = false;

    bool formExitPending = false;  // a form or capture must end before we can lie down
    bool formExitWanted = false;  // an end-form request is queued for the next update
    bool summonExitWanted = false;  // our summon ends once it is fully built (the game's death does it at once)
    u64 summonExitSince = 0;  // tick
    bool summonCodeOk = false;      // exe+0x3DE320 and exe+0x3DE010 are the build we know
    bool viaCapture = false;
    u64 formExitStart = 0;  // tick

    bool mickeyLock = false;


    u32 nDowned = 0, nRevived = 0, nAllDown = 0, nHitsIgnored = 0, nHealsIgnored = 0, nHealRevives = 0;
    u32 nGraceHits = 0, nFlashesSuppressed = 0, nFxKept = 0;
    u32 nFxRefused = 0;
};
Runtime rt;

using FxTickFn = u64(__fastcall*)(uptr, int);
using StartEffectFn = u64(__fastcall*)(uptr, u64, u64, u32, uptr);

FxTickFn origFxTick = nullptr;
StartEffectFn origStartEffect = nullptr;

// ---- memory and game-state helpers --------------------------------------------------------------------------------
template <class T>
T ReadAt(uptr address) {
    return *reinterpret_cast<const T*>(address);
}
template <class T>
void WriteAt(uptr address, T value) {
    *reinterpret_cast<T*>(address) = value;
}

uptr PlayerActor() { return ReadAt<uptr>(GameBase() + gv::kListHead); }
u32 CurrentHp() { return ReadAt<u32>(GameBase() + gv::HpBlock); }
u32 MaxHp() { return ReadAt<u32>(GameBase() + gv::HpBlock + 4); }
u8 CurrentWorld() { return ReadAt<u8>(GameBase() + gv::kNow); }
u8 CurrentRoom() { return ReadAt<u8>(GameBase() + gv::kNow + 1); }

bool ExeBytesEqual(uptr rva, const u8* expected, size_t count) {
    return kh2coop::ExeCodeIs(rva, expected, count);
}

// Standing-up HP: about a quarter of the maximum (26%, rounded up), never below 1.
int StandardRiseHp(int maximum) {
    const int quarterish = (maximum * 26 + 99) / 100;
    return quarterish < 1 ? 1 : quarterish;
}

const char* PoseName() {
    return rt.hasGroundMotions ? "lying, motion 252" : "motion set without 252/253: collapse pose";
}

bool ActorHasGroundMotions(uptr actor) {
    return ProxyHasMotion(actor, MotOnGround) && ProxyHasMotion(actor, MotStandUp);
}

bool BelongsToActor(uptr owner, uptr candidate) {
    const uptr first = ReadAt<uptr>(owner + fld::WeaponPair);
    const uptr second = ReadAt<uptr>(owner + fld::WeaponPair + 8);
    return candidate == first || candidate == second;
}

// Leave the down state and give the controls back.
void EndDownState(const char* reason) {
    rt.stage = Stage::Standing;
    rt.mickeyLock = false;
    rt.weaponSheathed = false;
    rt.victim = 0;
    PadBlock(PadOwner::Down, 0);
    LogLine("downed: %s", reason);
}

// Raise HP to at least `goal`: first through the game's own HP routine, then by writing the value if that fell short.
void EnsureHpAtLeast(uptr actor, int goal, const char* reason) {
    const int old = static_cast<int>(CurrentHp());
    if (old >= goal) return;
    ProxyApplyHp(actor, goal - old, 0);
    if (static_cast<int>(CurrentHp()) >= goal) return;
    WriteAt<u32>(GameBase() + gv::HpBlock, static_cast<u32>(goal));
    LogLine("downed: HP %d -> %d written directly (%s; the game's HP change left it)", old, goal, reason);
}

void ResetDeadBit(uptr actor) {
    const u32 bits = ReadAt<u32>(actor + fld::StatusBits);
    if ((bits & fld::DeadMask) == 0) return;
    WriteAt<u32>(actor + fld::StatusBits, bits & ~fld::DeadMask);
    LogLine("downed: our Sora's dead flag (+0x9B8 bit 2) cleared: the game's HP changes reach it again");
}

// Walks both weapon slots. Sheathes every visible weapon when `sheathe` is set. Returns whether any was visible on entry.
bool ServiceWeapons(uptr actor, bool sheathe) {
    if (!rt.weaponOk) return false;
    using ResolveFn = void**(__fastcall*)(u32);
    using SheatheFn = void(__fastcall*)(void**, uptr);
    bool anyVisible = false;
    for (int i = 0; i < 2; ++i) {
        const uptr weapon = ReadAt<uptr>(actor + fld::WeaponPair + 8 * i);
        if (weapon == 0) continue;
        if (ReadAt<u32>(weapon + fld::WeaponBits) & fld::HiddenMask) continue;
        anyVisible = true;
        if (!sheathe) continue;
        void** handler = reinterpret_cast<ResolveFn>(GameBase() + code::ResolveHandler)(ReadAt<u32>(weapon));
        if (handler == nullptr) continue;
        void** table = reinterpret_cast<void**>(*handler);
        reinterpret_cast<SheatheFn>(table[0x80 / sizeof(void*)])(handler, weapon);
    }
    return anyVisible;
}

bool TeammateStanding(const PeerPose& p) {
    return p.hasActor && p.world == CurrentWorld() && p.room == CurrentRoom() && !presence::IsDown(p.downed, p.hp, p.gettingUp);
}

// True when some teammate is alive, upright and in our room. A teammate whose game is busy for a moment (no pose for
// half a second) still counts: otherwise our lethal hit is a real death, a Game Over while the party stands.
bool AnyTeammateStanding() {
    PeerPose pose{};
    const unsigned total = NetLinkPlayerCount();
    if (total < 3) return NetLinkPeerRecent(pose, kPresentPoseMs) && TeammateStanding(pose);
    const unsigned self = NetLinkPlayerId();
    // Only the players in the party, as AllTeammatesDown counts them: a friend who left is not standing for us, even in
    // the moments its last pose is still recent.
    const unsigned here = NetLinkPartyMask();
    for (unsigned who = 0; who < total; ++who) {
        if (who == self) continue;
        if (here && !((here >> who) & 1u)) continue;
        if (NetLinkPlayerRecent(who, pose, kPresentPoseMs) && TeammateStanding(pose)) return true;
    }
    return false;
}

// Peter Pan's summon is out and Tinker Bell can revive us (the game's own test, exe+0x3DE320), in no form 12 (the game's
// death leaves that case to its form code).
bool TinkerBellRevives(uptr actor) {
    if (!rt.summonCodeOk) return false;
    __try {
        if (ReadAt<u32>(actor + 0xDE0) == 0xC) return false;
        return reinterpret_cast<bool(__fastcall*)()>(GameBase() + code::TinkerBellReady)();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// True when every teammate in the game is known, in our room, and down or dead.
bool AllTeammatesDown() {
    PeerPose pose{};
    const unsigned total = NetLinkPlayerCount();
    if (total < 3) {
        if (!NetLinkPeerNow(pose)) return false;
        if (pose.world != CurrentWorld() || pose.room != CurrentRoom()) return false;
        return presence::IsDown(pose.downed, pose.hp, pose.gettingUp);
    }
    const unsigned self = NetLinkPlayerId();
    // Only the players who are in the party: a place nobody took or a friend who left has no one to wait for, and the
    // wipe would never come.
    const unsigned here = NetLinkPartyMask();
    presence::Mate mates[kPartyPlayerCount] = {};
    for (unsigned who = 0; who < total && who < kPartyPlayerCount; ++who) {
        if (who == self || (here && !((here >> who) & 1u))) continue;
        presence::Mate& m = mates[who];
        m.inParty = true;
        m.hasPose = NetLinkPlayerNow(who, pose);
        if (!m.hasPose) {
            m.away = !NetLinkPlayerRecent(who, pose, presence::kAwayMs);
            continue;
        }
        m.poseWorld = pose.world;
        m.downHere = pose.world == CurrentWorld() && pose.room == CurrentRoom() && presence::IsDown(pose.downed, pose.hp, pose.gettingUp);
    }
    return presence::AllMatesDown(mates, kPartyPlayerCount);
}

// Common setup for any new down, whatever caused it.
void EnterDownState(uptr actor) {
    LogLine("downed: down until a Cure, an item or the end of the fight");
    rt.stage = Stage::OnGround;
    rt.victim = actor;
    rt.stageStart = rt.clock;
    rt.quietStart = 0;
    rt.aloneStart = 0;
    rt.riseRequested = false;
    rt.killRequested = false;
    rt.riseDone = false;
    rt.riseHp = 0;
    rt.hasGroundMotions = ActorHasGroundMotions(actor);
    PadBlock(PadOwner::Down, kDownedPadBlock);
    ++rt.nDowned;
}

// ---- spectate ----------------------------------------------------------------------------------------------------
// While our Sora lies on the ground the camera follows a teammate's Sora copy that is still standing in our room; L1 / R1
// (or left / right) switches between them. The game's own setter (exe+0x164C60: stores the actor at exe+0x718CB0 and
// restarts the follow; a no-op restart while exe+0x718CA8 is 7, the scene camera) moves it, as mickey_sync.cpp does for
// its stand-in. The followed copy is checked every frame (still standing, in this room, shown, alive); the camera comes
// back to our Sora when we get up, when nobody is standing, or when the copy goes, and the player-removal hooks
// (KnockDownActorRemoving) take it off a copy before the game frees it (our copies' removal hides the game's player
// pointer, so the game's own cleanup would leave the camera on the freed copy).
namespace spec {
constexpr uptr kCameraSet = static_cast<uptr>(::kh2coop::offsets::kCameraSet);
constexpr uptr kCameraTarget = static_cast<uptr>(::kh2coop::offsets::kCameraTarget);
constexpr uptr CameraMode = 0x718CA8;  // 7: a scene camera
constexpr uptr kPlayer = static_cast<uptr>(::kh2coop::offsets::kPlayer);  // the game's player pointer (0 once the player is removed)
constexpr uptr MenuId = 0x7435D0;       // 0xFF = no menu
constexpr uptr SceneState = 0xB65210;   // 3 = a story cutscene
constexpr uptr ActorPosition = 0x670;   // float x, y, z
constexpr uptr ActorHandle = 0x8;       // 0 once freed
constexpr uptr ActorRemoveFlags = 0x120;
const u8 bytesCameraSet[] = {0x48, 0x83, 0xEC, 0x28, 0x83, 0x3D};
constexpr u64 StartAfter = 75;           // 1/60 s on the ground first: the fall plays on our own Sora
constexpr u16 SwitchNext = 0x0800 | 0x0020;  // R1, right
constexpr u16 SwitchBack = 0x0400 | 0x0080;  // L1, left
constexpr int SlotLabel = 0, SlotHint = 1;
constexpr u64 RestoreGiveUp = 900;       // frames: a restore that never finds a room
constexpr u32 MaxRetargets = 12;         // the game took the camera back this often for one teammate: leave it to the game
// frames the followed teammate's pose may fail (a late or missing packet, a one-frame flag) while the copy itself stays:
// the camera keeps it instead of jumping to our Sora and straight back
constexpr u64 PoseGrace = 45;
// the label's place in the game's 2D space (512 x 416, centre x 256): bottom middle, between the command menu and the
// HP gauge, under the followed Sora (higher up it sits on the Sora's legs)
constexpr int kLabelX = 256, kLabelY = 345;
constexpr u64 HelpShown = 600;           // 1/60 s of every fall: the line that says how one gets up again
}  // namespace spec

struct Spectating {
    bool codeOk = false;     // the setter's bytes match this build
    bool wanted = true;      // SPECTATE (read again every two seconds)
    int watching = -1;       // the player id followed; -1 = our own Sora
    uptr target = 0;         // the copy the camera was put on
    u16 held = 0;            // the blocked buttons held last frame (for presses)
    bool restorePending = false;  // the camera still has to come back from `restoreFrom` to our Sora
    uptr restoreFrom = 0;
    u64 restoreSince = 0;
    u32 retargets = 0;       // the game moved the camera off the teammate (for this one)
    bool gaveUp = false;     // this down: the game kept taking the camera
    bool poseLost = false;   // the followed teammate's pose fails, its copy is still there (spec::PoseGrace)
    u64 poseLostSince = 0;
    u32 poseHolds = 0;       // pose failures the grace rode out
    int leftHidden = -1;     // followed until their copy was hidden (the host's scene): the camera goes back
    int mickeyOf = -1;       // this player's Mickey is watched (KnockDownWatchMickey); -1 = none
    u32 starts = 0, switches = 0, lost = 0, logs = 0;
    // actors the removal hooks saw going in this room: never followed, even while a party list still holds them
    uptr removed[8] = {};
    unsigned removedNext = 0;
    u16 removedRoom = 0xFFFF;
};
Spectating sp;

bool RemovedHere(uptr actor) {
    for (const uptr gone : sp.removed)
        if (gone == actor) return true;
    return false;
}

uptr SpectateCopyOf(unsigned id) {
    if (!PartyPlayersEnabled()) return ProxyCloneActor();
    if (static_cast<int>(id) == PartyPlayersCanonicalPeer()) return ProxyCloneActor();
    return PartyPlayerForPeer(id);
}

// That player's copy, if the camera may sit on it at all: there, shown and not being removed (the pose aside).
uptr FollowableCopy(unsigned id) {
    if (id >= kPartyPlayerCount || id == NetLinkPlayerId()) return 0;
    const uptr copy = SpectateCopyOf(id);
    if (!copy || copy == rt.victim || ProxyCopyHidden(copy) || RemovedHere(copy)) return 0;
    if (ReadAt<u32>(copy + spec::ActorHandle) == 0 || freed_actor::IsDying(ReadAt<u32>(copy + spec::ActorRemoveFlags))) return 0;
    return copy;
}

// That player's copy, if the camera can follow it now: its player standing in our room, and the copy followable.
uptr Watchable(unsigned id) {
    if (id >= kPartyPlayerCount || id == NetLinkPlayerId()) return 0;
    PeerPose pose{};
    if (!NetLinkPlayerNow(id, pose) || !TeammateStanding(pose)) return 0;
    return FollowableCopy(id);
}

// The standing teammate nearest to our Sora, -1 if none.
int NearestWatchable() {
    int best = -1;
    float bestDistance = 0.0f;
    const uptr sora = rt.victim;
    if (!sora) return -1;
    const float* at = reinterpret_cast<const float*>(sora + spec::ActorPosition);
    for (unsigned id = 0; id < kPartyPlayerCount; ++id) {
        const uptr copy = Watchable(id);
        if (!copy) continue;
        const float* there = reinterpret_cast<const float*>(copy + spec::ActorPosition);
        const float dx = there[0] - at[0], dz = there[2] - at[2];
        const float distance = dx * dx + dz * dz;
        if (best < 0 || distance < bestDistance) {
            best = static_cast<int>(id);
            bestDistance = distance;
        }
    }
    return best;
}

// The next standing teammate after `from` going up (step 1) or down (step -1); `from` itself when it is the only one.
int StepWatchable(int from, int step) {
    const int count = static_cast<int>(kPartyPlayerCount);
    for (int n = 1; n <= count; ++n) {
        const int id = ((from + step * n) % count + count) % count;
        if (Watchable(static_cast<unsigned>(id))) return id;
    }
    return -1;
}

bool CallCameraSet(uptr actor) {
    __try {
        reinterpret_cast<void(__fastcall*)(uptr, int)>(GameBase() + spec::kCameraSet)(actor, 0);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    return true;
}

// The camera on `actor` through the game's setter; false while a scene camera has it, or when the call failed.
bool PointCamera(uptr actor) {
    const uptr base = GameBase();
    if (ReadAt<u32>(base + spec::CameraMode) == 7) return false;
    if (!CallCameraSet(actor)) {
        sp.codeOk = false;
        LogLine("downed: spectate: exception in the game's camera setter: spectate off until the game restarts");
        return false;
    }
    return ReadAt<uptr>(base + spec::kCameraTarget) == actor;
}

void ClearSpectateLabel() {
    WatchBarHide();
    ScreenTextClear(spec::SlotLabel, 2);
}

void ShowSpectateLabel(int id) {
    char name[40];
    NameTagsPlayerName(static_cast<unsigned>(id), name, sizeof(name));
    // the name bar with their face (Mickey's while they play him: our own stand-in then), or just the name
    const bool bar = WatchBarShow(spec::SlotLabel, static_cast<unsigned>(id), name, sp.mickeyOf >= 0 ? PlayerActor() : sp.target);
    if (!bar) ScreenTextSet(spec::SlotLabel, name, spec::kLabelX, spec::kLabelY, NameTagsPlayerColor(static_cast<unsigned>(id)), 0x18, 2);
    // first how one gets up, then, with someone else to watch, how to switch (while Mickey is out everybody lies)
    const int other = StepWatchable(id, 1);
    const char* hint = nullptr;
    if (sp.mickeyOf < 0 && rt.clock - rt.stageStart < spec::HelpShown) hint = "A friend's Cure or Potion gets you up.";
    else if (sp.mickeyOf < 0 && other >= 0 && other != id) hint = "[L1] or [R1] to switch";
    if (hint)
        ScreenTextSet(spec::SlotHint, hint, bar ? kWatchBarPlateX : spec::kLabelX, bar ? kWatchBarHintY : spec::kLabelY + 18,
                      0x80C8C8C8u, bar ? 0x0B : 0x14, 2);
    else ScreenTextClear(spec::SlotHint);
}

// The camera back to our Sora, now or (while the room loads) once it is there.
void StopWatching(const char* why) {
    ClearSpectateLabel();
    if (sp.target) {
        sp.restorePending = true;
        sp.restoreFrom = sp.target;
        sp.restoreSince = rt.tick;
    }
    if (sp.watching >= 0 && sp.logs++ < 40) LogLine("downed: spectate: back to our own Sora (%s)", why);
    sp.watching = -1;
    sp.target = 0;
    sp.retargets = 0;
    sp.poseLost = false;
}

void FinishRestore() {
    const uptr base = GameBase();
    const uptr camera = ReadAt<uptr>(base + spec::kCameraTarget);
    if (camera != sp.restoreFrom) {  // the game moved it itself (a room load, a revive): nothing left to do
        sp.restorePending = false;
        return;
    }
    const uptr sora = PlayerActor();
    const bool fieldReady = ReadAt<u8>(base + gv::kInField) != 0 && ReadAt<u8>(base + gv::kNow) != 0xFF;
    if (!fieldReady || !sora || ReadAt<u32>(base + spec::CameraMode) == 7) {
        if (rt.tick - sp.restoreSince > spec::RestoreGiveUp) {
            sp.restorePending = false;
            LogLine("downed: spectate: the camera's restore found no room in %llu frames: left to the game",
                static_cast<unsigned long long>(spec::RestoreGiveUp));
        }
        return;
    }
    if (PointCamera(sora)) sp.restorePending = false;
}

void SpectateFrame() {
    const uptr base = GameBase();
    const u16 room = ReadAt<u16>(base + gv::kNow);
    if (room != sp.removedRoom) {  // a new room: its actors may sit where the old ones were
        for (uptr& gone : sp.removed) gone = 0;
        sp.removedRoom = room;
        sp.leftHidden = -1;
    }
    if (rt.tick % 120 == 0) {
        const int saved = SavedPlayerSettingInt("SPECTATE", -1);
        const bool wanted = (saved < 0 ? SettingInt("KH2COOP_SPECTATE", 1) : saved) == 1;
        if (wanted != sp.wanted) LogLine("downed: spectate %s", wanted ? "on" : "off");
        sp.wanted = wanted;
    }
    if (sp.restorePending) FinishRestore();

    if (sp.mickeyOf >= 0) {  // the camera is the game's own here: it is on our stand-in Mickey, the player
        if (ReadAt<u8>(base + spec::MenuId) != 0xFF || ReadAt<u32>(base + spec::SceneState) == 3) ClearSpectateLabel();
        else ShowSpectateLabel(sp.mickeyOf);
        sp.held = PadBlockedHeld();
        return;
    }

    const bool lying = rt.stage == Stage::OnGround && rt.victim != 0 && !rt.formExitPending;
    if (!lying) sp.gaveUp = false;
    if (!lying || !sp.wanted || sp.gaveUp) {
        sp.leftHidden = -1;
        if (sp.watching >= 0 || sp.target) StopWatching(!lying ? "we are getting up" : "spectate is off");
        sp.held = PadBlockedHeld();
        return;
    }
    if (rt.clock - rt.stageStart < spec::StartAfter) {
        sp.held = PadBlockedHeld();
        return;
    }
    const bool fieldReady = ReadAt<u8>(base + gv::kInField) != 0 && ReadAt<u8>(base + gv::kNow) != 0xFF;
    if (!fieldReady || ReadAt<u8>(base + spec::MenuId) != 0xFF || ReadAt<u32>(base + spec::SceneState) == 3 ||
        ReadAt<u32>(base + spec::CameraMode) == 7) {
        ClearSpectateLabel();  // a menu, a scene or a load: the game's camera; we pick up again after it
        return;
    }

    const u16 held = PadBlockedHeld();
    const u16 pressed = static_cast<u16>(held & ~sp.held);
    sp.held = held;

    int want = sp.watching;
    bool holding = false;  // riding out a pose failure on the same copy
    if (want >= 0 && !Watchable(static_cast<unsigned>(want))) {
        // Only a pose that is missing (late or no packets) is ridden out: one that says down, gone or another room
        // moves the camera at once, as before.
        PeerPose pose{};
        const bool poseMissing = !NetLinkPlayerNow(static_cast<unsigned>(want), pose);
        const bool copyStays =
            poseMissing && FollowableCopy(static_cast<unsigned>(want)) == sp.target && sp.target != 0;
        if (copyStays && !sp.poseLost) {
            sp.poseLost = true;
            sp.poseLostSince = rt.tick;
        }
        if (copyStays && rt.tick - sp.poseLostSince < spec::PoseGrace) {
            holding = true;
        } else {
            ++sp.lost;
            sp.poseLost = false;
            if (sp.logs++ < 40)
                LogLine("downed: spectate: player %d went down, left or is gone%s: another teammate", want + 1,
                    copyStays ? " (for longer than the grace)" : "");
            // still standing here, only not drawn (the host's scene): back to them when they are
            if (!poseMissing && TeammateStanding(pose) && ProxyCopyHidden(SpectateCopyOf(static_cast<unsigned>(want))))
                sp.leftHidden = want;
            want = -1;
        }
    } else if (sp.poseLost) {
        sp.poseLost = false;
        if (want >= 0 && ++sp.poseHolds <= 20)
            LogLine("downed: spectate: player %d's pose failed for %llu frames and came back: the camera stayed on them",
                want + 1, static_cast<unsigned long long>(rt.tick - sp.poseLostSince));
    }
    if (holding) {
        // keep the camera where it is; L1 / R1 still switch to a teammate who is standing
        if (pressed & (spec::SwitchNext | spec::SwitchBack)) {
            const int next = StepWatchable(want, (pressed & spec::SwitchNext) ? 1 : -1);
            if (next >= 0 && next != want) {
                want = next;
                ++sp.switches;
                sp.leftHidden = -1;  // the player's own choice stands
                sp.poseLost = false;
                holding = false;
            }
        }
        if (holding) {
            const uptr camera = ReadAt<uptr>(base + spec::kCameraTarget);
            if (camera != sp.target) PointCamera(sp.target);
            ShowSpectateLabel(want);
            return;
        }
    } else if (want < 0) {
        want = NearestWatchable();
    } else if (pressed & (spec::SwitchNext | spec::SwitchBack)) {
        const int next = StepWatchable(want, (pressed & spec::SwitchNext) ? 1 : -1);
        if (next >= 0 && next != want) {
            want = next;
            ++sp.switches;
            sp.leftHidden = -1;
        }
    }
    want = scene_away::WatchAfterHide(sp.leftHidden, want,
        sp.leftHidden >= 0 && Watchable(static_cast<unsigned>(sp.leftHidden)) != 0);
    if (want < 0) {
        if (sp.watching >= 0 || sp.target) StopWatching("nobody is standing");
        return;
    }
    const uptr copy = Watchable(static_cast<unsigned>(want));
    if (!copy) return;
    const uptr camera = ReadAt<uptr>(base + spec::kCameraTarget);
    if (want != sp.watching || copy != sp.target || camera != copy) {
        const bool retarget = want == sp.watching && copy == sp.target;  // the game took the camera back
        if (retarget && ++sp.retargets > spec::MaxRetargets) {
            sp.gaveUp = true;
            LogLine("downed: spectate: the game keeps moving the camera back to our Sora: left to the game for this down");
            StopWatching("the game keeps the camera");
            return;
        }
        if (!retarget) sp.retargets = 0;
        if (!PointCamera(copy)) return;
        if (sp.watching < 0) ++sp.starts;
        if (sp.logs++ < 40)
            LogLine("downed: spectate: the camera follows player %d's Sora (copy exe+0x%llX)%s", want + 1,
                static_cast<unsigned long long>(copy - base), retarget ? " again (the game had moved it)" : "");
        sp.watching = want;
        sp.target = copy;
        sp.restorePending = false;
    }
    ShowSpectateLabel(want);
}

// A fault inside SpectateFrame: off for good, and the camera off any copy it may be on.
void SpectateFault() {
    sp.codeOk = false;
    ClearSpectateLabel();
    __try {
        uptr* const camera = reinterpret_cast<uptr*>(GameBase() + spec::kCameraTarget);
        if (sp.target && *camera == sp.target) *camera = ReadAt<uptr>(GameBase() + spec::kPlayer);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    sp.watching = -1;
    sp.target = 0;
    sp.restorePending = false;
    LogLine("downed: spectate: exception in its frame: spectate off until the game restarts");
}

// ---- effect hooks -----------------------------------------------------------------------------------------------------
// Reads the suspend-off-camera byte of an effect system; any access fault counts as "does not suspend".
bool SuspendsOffCamera(uptr fxSystem) {
    __try {
        const uptr block = ReadAt<uptr>(fxSystem + fld::FxSysData);
        return block && ReadAt<u8>(block + fld::FxSysSuspend) != 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The effect step must never walk the handle array of a system whose data block is gone (crash exe+0x4B0FFF in
// exe+0x4B0FD0's first loop: the array's first handle reads 0 and the handler lookup returns null). ps = the step's first
// argument (exe+0x2C28E0 compares ps+0x98, the data block, with its table cache): ps+0x64 the handle count, ps+0x80 the
// array right behind a copy of that count. A system failing the check is not stepped (return 0: the caller frees it); a
// fault inside the original step is caught, logged and counted the same way and the game's pool cursor (exe+0x2B0EC00)
// cleared. Both log (first 16, then every 100th) with the file the data block came from when the mod moved it, so the
// guard cannot hide the cause.
bool Readable(uptr p, size_t n) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (p < 0x10000 || !VirtualQuery(reinterpret_cast<const void*>(p), &mbi, sizeof(mbi))) return false;
    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD))) return false;
    return p + n <= reinterpret_cast<uptr>(mbi.BaseAddress) + mbi.RegionSize;
}
u32 g_fxStale = 0, g_fxFaulted = 0;
void LogFxStep(const char* why, uptr system, u32 n) {
    if (!fx_range::ShouldLog(n)) return;
    uptr data = 0, now = 0;
    if (Readable(system + 0x98, 8)) data = ReadAt<uptr>(system + 0x98);
    const char* file = FormLookMovedFileFor(data, &now);
    LogLine("effects: step guard %s #%u: system %p, count %d, data block %p (file moved away from there: %s, "
            "now %p)",
        why, n, reinterpret_cast<void*>(system), Readable(system + 0x64, 4) ? ReadAt<int>(system + 0x64) : -1,
        reinterpret_cast<void*>(data), file, reinterpret_cast<void*>(now));
}
const char* FileHolding(uptr p, u8& state, uptr& place, u64& size);  // below
u32 g_fxSuspect = 0;
// The guard's verdict for `system` (fx_range::StepVerdict): Skip = unreadable system, null / unreadable handle array
// behind a positive count, or a count-word mismatch whose data block lies in a file the mod moved. A count-word mismatch
// whose data block is not in a moved file (the invariant is not proven for every system kind) is StepSuspect: the system
// is stepped under the SEH net, counted separately and the first ones are logged in full, so a false positive of the
// invariant cannot silently kill healthy effects.
fx_range::StepAction FxSystemVerdict(uptr system, uptr& dataOut) {
    dataOut = 0;
    if (!Readable(system, 0xB0)) return fx_range::StepAction::Skip;
    const int count = ReadAt<int>(system + 0x64);
    const uptr array = ReadAt<uptr>(system + 0x80);
    const bool readable = array > 4 && Readable(array - 4, 8);
    const int word = readable ? ReadAt<int>(array - 4) : 0;
    dataOut = ReadAt<uptr>(system + 0x98);
    if (!fx_range::PsStale(count, array, readable, word)) return fx_range::StepAction::Step;
    const bool moved = FormLookMovedFileFor(dataOut, nullptr)[0] != '-';
    return fx_range::StepVerdict(true, count, array, readable, word, moved);
}
// Full detail for a mismatch the guard did not act on: kind is not a known field of the system, so its first 0x30 bytes
// are logged with the count word, the array and the word in front of it, and the file that holds the data block now.
void LogFxSuspect(uptr system, uptr data, u32 n) {
    if (!fx_range::ShouldLog(n)) return;
    u8 state = 0;
    uptr place = 0;
    u64 size = 0;
    const char* holder = FileHolding(data, state, place, size);
    const uptr array = ReadAt<uptr>(system + 0x80);
    LogLine("effects: step guard count-word mismatch on a system whose data block is in NO moved file, "
            "stepped anyway (SEH net) #%u: system %p, count %d, array %p, word before the array %d, data block %p (now in "
            "file %.40s, state %u), first 0x30 bytes %016llx %016llx %016llx %016llx %016llx %016llx",
        n, reinterpret_cast<void*>(system), ReadAt<int>(system + 0x64), reinterpret_cast<void*>(array),
        (array > 4 && Readable(array - 4, 4)) ? ReadAt<int>(array - 4) : -1, reinterpret_cast<void*>(data), holder, state,
        static_cast<unsigned long long>(ReadAt<u64>(system)), static_cast<unsigned long long>(ReadAt<u64>(system + 8)),
        static_cast<unsigned long long>(ReadAt<u64>(system + 0x10)), static_cast<unsigned long long>(ReadAt<u64>(system + 0x18)),
        static_cast<unsigned long long>(ReadAt<u64>(system + 0x20)), static_cast<unsigned long long>(ReadAt<u64>(system + 0x28)));
}
u64 StepOriginalGuarded(uptr system, int offscreen) {
    __try {
        return origFxTick(system, offscreen);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        WriteAt<uptr>(GameBase() + 0x2B0EC00, 0);
        LogFxStep("fault in the step, caught", system, g_fxFaulted++);
        return 0;
    }
}

u64 __fastcall OnEffectSystemStep(uptr system, int offscreen) {
    uptr data = 0;
    const fx_range::StepAction verdict = FxSystemVerdict(system, data);
    if (verdict == fx_range::StepAction::Skip) {
        LogFxStep("stale system, not stepped", system, g_fxStale++);
        return 0;
    }
    if (verdict == fx_range::StepAction::StepSuspect) LogFxSuspect(system, data, g_fxSuspect++);
    if (offscreen != 0 && SuspendsOffCamera(system)) {
        offscreen = 0;
        ++rt.nFxKept;
        if (rt.nFxKept == 1 || rt.nFxKept % 100000 == 0)
            LogLine("effects: off-screen effects kept running %u times (they would pause there)", rt.nFxKept);
    }
    return StepOriginalGuarded(system, offscreen);
}

// The game's file list entry that holds p: its name, state (+1: 3 loaded, 1 / 2 being read), place and size.
const char* FileHolding(uptr p, u8& state, uptr& place, u64& size) {
    state = 0; place = 0; size = 0;
    if (!p) return "-";
    const uptr base = GameBase();
    uptr r = ReadAt<uptr>(base + 0x29F33C8);
    for (unsigned n = 0; r && n < 4000; ++n) {
        const uptr at = ReadAt<uptr>(r + 0x58);
        const u64 len = ReadAt<u64>(r + 0x50);
        if (at && p >= at && p - at < len) {
            state = ReadAt<u8>(r + 1); place = at; size = len;
            return reinterpret_cast<const char*>(r + 4);
        }
        const u32 h = ReadAt<u32>(r + 0x70);
        r = (h & 0x80000000u) ? (ReadAt<uptr>(base + 0x2B0D720 + 8 * ((h >> 25) & 0x3F)) | (h & 0x1FFFFFF)) : 0;
    }
    return "in no file";
}

// A weapon's effect start reads its effect pack (actor +0x80 the PAX, +0x88 its entry list = PAX + 0x10, +0x90 its
// bundle table = PAX + *(PAX + 0xC), all inside its .a.us) and the particle data a bundle entry's handle names, with no
// check at all (exe+0x2C6B30 -> 0x2BD510 -> 0x2C3470). A Keyblade the game has taken off another player's copy and not
// deleted yet, whose trail slot (+0xC00) our effect stop emptied, starts its trail (effect 10) again from a pack whose
// file may have moved or be read again from disc: with no bundle entry the effect's data stays 0 and the game reads
// through it (exe+0x2C34AE), or the data has no such sub-entry (exe+0x2C6BE7). Such a start is refused: kEffectStart
// returns 0 itself for an empty pack, and the weapon asks again next frame. The checks follow the game's own lookups step
// by step; an effect the pack has no entry for is left to the game (it returns 0 itself).
const char* WhyWeaponFxUnusable(uptr actor, u64 id) {
    const uptr pax = ReadAt<uptr>(actor + 0x80);
    if (!pax) return nullptr;
    const uptr entries = ReadAt<uptr>(actor + 0x88), bundles = ReadAt<uptr>(actor + 0x90);
    u8 state = 0;
    uptr at = 0;
    u64 size = 0;
    FileHolding(pax, state, at, size);
    if (!at) return "its effect file is in no file the game has";
    if (state != 3) return "its effect file is not loaded (being read again)";
    const auto inside = [&](uptr p, u64 len) { return p >= at && p - at <= size && len <= size - (p - at); };
    if (!inside(entries, 0x10) || !inside(bundles, 0x10)) return "its effect tables lie outside its effect file";
    const int n = ReadAt<int>(pax + 8);
    if (n <= 0 || n > 256 || !inside(entries, 0x50ull * static_cast<u64>(n))) return "a bad effect count";
    int entryId = -1;
    for (int i = 0; i < n && entryId < 0; ++i)
        if (ReadAt<u16>(entries + 0x50ull * i + 2) == id) entryId = ReadAt<u16>(entries + 0x50ull * i);
    if (entryId < 0) return nullptr;  // no such effect in the pack: the game's lookup returns 0 by itself
    const int count = ReadAt<int>(bundles + 0xC);
    if (count <= 0 || count > 256 || !inside(bundles + 0x10, 0x20ull * static_cast<u64>(count))) return "a bad bundle count";
    for (int i = 0; i < count; ++i) {
        const uptr e = bundles + 0x10 + 0x20ull * i;
        if (ReadAt<u32>(e + 8) != static_cast<u32>(entryId)) continue;
        const u32 handle = ReadAt<u32>(e);
        if (!handle) return "its bundle entry has no data";
        using HandleFn = void**(__fastcall*)(u32);  // exe+0x4AD270: a compressed handle to its pointer
        void** data = reinterpret_cast<HandleFn>(GameBase() + code::ResolveHandler)(handle);
        const uptr d = reinterpret_cast<uptr>(data);
        u8 dataState = 0;
        uptr dataAt = 0;
        u64 dataSize = 0;
        FileHolding(d, dataState, dataAt, dataSize);
        if (!d || !dataAt || dataState != 3) return "its particle data lies in no loaded file";
        const int parts = ReadAt<int>(d + 4);
        const u32 part = ReadAt<u32>(e + 4) & 0xFF;
        if (parts <= 0 || static_cast<int>(part) >= parts) return "its particle data has no such part";
        const u64 offset = ReadAt<u32>(d + 8 + 4ull * part);
        if (d + offset + 0x110 > dataAt + dataSize || d + offset < dataAt) return "its particle part lies outside its file";
        return nullptr;
    }
    return "its bundle table has no entry for the effect";
}

// WhyWeaponFxUnusable under a guard: a pack that can't even be read is refused too.
const char* WhyWeaponFxUnusableGuarded(uptr actor, u64 id) {
    __try {
        return WhyWeaponFxUnusable(actor, id);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return "its effect pack can't be read";
    }
}

// While a sheathed Keyblade would replay its appear flash every frame, drop those calls for our own weapons.
u64 __fastcall OnEffectStarted(uptr actor, u64 id, u64 a3, u32 a4, uptr a5) {
    const uptr base = GameBase();
    const uptr caller = reinterpret_cast<uptr>(_ReturnAddress());
    const bool isHeldFlash = rt.weaponSheathed && rt.victim && caller == base + code::WeaponFlashSite && BelongsToActor(rt.victim, actor);
    if (isHeldFlash) {
        ++rt.nFlashesSuppressed;
        return 0;
    }
    // A weapon's own effect starts (its trail and its appear flash, both from the weapon update exe+0x3EFA60) from a
    // pack whose data is not there are refused (WhyWeaponFxUnusable).
    if (caller == base + code::WeaponTrailSite || caller == base + code::WeaponFlashSite) {
        if (const char* why = WhyWeaponFxUnusableGuarded(actor, id)) {
            ++rt.nFxRefused;
            if (rt.nFxRefused <= 40 || rt.nFxRefused % 500 == 0)
                LogLine("effects: a weapon's effect %llu not started from actor %p (object %#x): %s (%u so far)",
                    static_cast<unsigned long long>(id), reinterpret_cast<void*>(actor), ReadAt<u32>(actor + 0x914), why,
                    rt.nFxRefused);
            return 0;
        }
    }
    u64 effect = 0;
    OwnFxStartedBy(caller);
    __try {
        effect = origStartEffect(actor, id, a3, a4, a5);
    } __finally {
        OwnFxStartedBy(0);
    }
    return effect;
}

}  // namespace

// ---- exported -------------------------------------------------------------------------------------------------------

void KnockDownInit() {
    InstallHook(code::FxTick, code::bytesFxTick, sizeof code::bytesFxTick, reinterpret_cast<void*>(&OnEffectSystemStep),
                 reinterpret_cast<void**>(&origFxTick), "effect step (off-screen effects keep running)");

    if (SettingInt("KH2COOP_DOWNED", 1) != 1) return;
    rt.enabled = true;
    DownMenuInit();
    rt.grace = kRecoveryMs * 60 / 1000;

    rt.summonCodeOk = ExeBytesEqual(code::TinkerBellReady, code::bytesTinker, sizeof code::bytesTinker) &&
                      ExeBytesEqual(code::DismissSummon, code::bytesDismiss, sizeof code::bytesDismiss);
    rt.weaponOk = ExeBytesEqual(code::ResolveHandler, code::bytesResolve, sizeof code::bytesResolve) &&
                  ExeBytesEqual(code::ShowWeapon, code::bytesShow, sizeof code::bytesShow);
    if (rt.weaponOk &&
        !InstallHook(code::kEffectStart, code::bytesStartFx, sizeof code::bytesStartFx, reinterpret_cast<void*>(&OnEffectStarted),
                      reinterpret_cast<void**>(&origStartEffect), "effect start (Keyblade flash while downed)"))
        rt.weaponOk = false;
    if (!rt.weaponOk) LogLine("downed: weapon function bytes differ (other game build?); the Keyblade stays as the game has it");
    if (!PadInjectEnable()) LogLine("downed: input hook missing; a downed player could still move");
    LogLine("downed: on (a lethal hit with the other player in the room = down until a heal or the end of the fight; both down = Game Over)");

    sp = Spectating{};
    sp.codeOk = ExeBytesEqual(spec::kCameraSet, spec::bytesCameraSet, sizeof spec::bytesCameraSet);
    const int saved = SavedPlayerSettingInt("SPECTATE", -1);
    sp.wanted = (saved < 0 ? SettingInt("KH2COOP_SPECTATE", 1) : saved) == 1;
    LogLine("downed: spectate %s", !sp.codeOk  ? "off: the game's camera setter differs (other game build?)"
                                   : sp.wanted ? "on: while down, the camera follows a standing teammate (L1 / R1 switch)"
                                               : "off (SPECTATE=0)");
}

// A role change (only possible with co-op off) just clears any down state.
void DownedSetRole(bool host) {
    (void)host;
    if (!rt.enabled) return;
    rt.stage = Stage::Standing;
    rt.victim = 0;
    rt.mickeyLock = false;
    rt.weaponSheathed = false;
    PadBlock(PadOwner::Down, 0);
    ClearSpectateLabel();
    sp.watching = -1;
    sp.target = 0;
}

bool KnockDownIsDown() { return rt.enabled && rt.stage != Stage::Standing; }
bool KnockDownIsLying() { return rt.enabled && rt.stage == Stage::OnGround; }
bool KnockDownHidesCommandMenu() {
    if (rt.overFromDown && CurrentHp() != 0) rt.overFromDown = false;
    return rt.enabled && (rt.stage != Stage::Standing || sp.mickeyOf >= 0 || rt.overFromDown);
}
bool KnockDownTinkerBellComes() { return rt.enabled && rt.clock < rt.tinkerUntil && CurrentHp() <= 0; }

bool KnockDownBlocksMotion(std::uintptr_t actor) {
    if (!rt.enabled || rt.stage == Stage::Standing) return false;
    if (actor != rt.victim) return false;
    return !rt.formExitWanted && !rt.formExitPending;
}

bool KnockDownIgnoresHits() { return rt.enabled && (rt.stage != Stage::Standing || rt.clock < rt.graceEnd); }

bool KnockDownInterceptDamage(std::uintptr_t actor, int delta, int react, int* hpOut) {
    if (!rt.enabled || delta >= 0 || actor == 0 || actor != PlayerActor()) return false;
    const int hp = static_cast<int>(CurrentHp());

    if (rt.stage != Stage::Standing) {
        ++rt.nHitsIgnored;
        *hpOut = hp;
        return true;
    }
    if (rt.clock < rt.graceEnd) {
        if (rt.nGraceHits++ < 20) LogLine("downed: a hit of %d during our recovery frames: no damage", -delta);
        *hpOut = hp;
        return true;
    }
    const bool survives = hp + delta > 0;
    if (survives || hp <= 0) return false;
    const bool tinkerBell = TinkerBellRevives(actor);
    rt.tinkerUntil = tinkerBell ? rt.clock + kTinkerBellFrames : 0;
    if (!tinkerBell && !AnyTeammateStanding()) return false;
    // As the game's own death (exe+0x404D60): with Peter Pan out and Tinker Bell ready, she revives us (the Game Over of
    // kind 2, which mickey_sync and game_over.cpp leave alone): the hit is the game's, not a down.
    if (tinkerBell) {
        LogLine("downed: our Sora took a lethal hit (%d at HP %d) with Peter Pan out: Tinker Bell revives us, as in the "
            "game (no down)", -delta, hp);
        return false;
    }

    *hpOut = hp > 1 ? ProxyApplyHp(actor, -(hp - 1), react) : hp;
    if (RikuHoldFallsLater()) return true;
    EnterDownState(actor);
    const int formId = ProxyDriveForm();
    rt.viaCapture = SubstituteWeAreCaptured();
    rt.formExitWanted = formId != 0 || rt.viaCapture;
    rt.formExitPending = false;
    // The game's death dismisses a summon that is out; a down must too, or it fights on while we lie there. It goes once
    // it is fully built (KnockDownAfterUpdate).
    rt.summonExitWanted = ReadAt<u32>(GameBase() + gv::kSummonState) != 0;
    rt.summonExitSince = rt.tick;
    if (rt.summonExitWanted)
        LogLine("downed: our summon is out (state %u): it is dismissed as the game's death does", ReadAt<u32>(GameBase() + gv::kSummonState));
    if (rt.viaCapture)
        LogLine("downed: our Sora took a lethal hit (%d at HP %d) while a boss's capture (die / card) has it; down instead of dead, %s; ending the capture first", -delta, hp,
            kh2coop::OtherUpWords(NetLinkPlayerCount()));
    else if (formId != 0)
        LogLine("downed: our Sora took a lethal hit (%d at HP %d) in Drive Form %d; down instead of dead, %s; ending the form first", -delta, hp, formId,
            kh2coop::OtherUpWords(NetLinkPlayerCount()));
    else
        LogLine("downed: our Sora took a lethal hit (%d at HP %d); down instead of dead, %s (%s)", -delta, hp, kh2coop::OtherUpWords(NetLinkPlayerCount()),
            PoseName());
    return true;
}

bool KnockDownFallNow() {
    const uptr actor = PlayerActor();
    if (!rt.enabled || rt.stage != Stage::Standing || !actor || !AnyTeammateStanding()) return false;
    EnterDownState(actor);
    rt.viaCapture = false;
    rt.formExitWanted = ProxyDriveForm() != 0;
    rt.formExitPending = false;
    rt.summonExitWanted = false;
    return true;
}

bool KnockDownInterceptHeal(std::uintptr_t actor, int amount, bool revives, const char* what) {
    if (!rt.enabled || rt.stage != Stage::OnGround) return false;
    if (actor == 0 || actor != rt.victim || amount <= 0) return false;
    if (rt.mickeyLock) {
        if (rt.nHealsIgnored++ < 20) LogLine("downed: %s (+%d) does nothing: only the other player's Mickey gets us up", what, amount);
        return true;
    }
    if (!revives) {
        if (rt.nHealsIgnored++ < 20) LogLine("downed: %s (+%d) does nothing while down", what, amount);
        return true;
    }
    if (rt.riseRequested || rt.killRequested) return true;
    const int maximum = static_cast<int>(MaxHp());
    const int afterHeal = (1 + amount < maximum) ? 1 + amount : maximum;
    const int minimum = StandardRiseHp(maximum);
    rt.riseHp = afterHeal > minimum ? afterHeal : minimum;
    rt.riseRequested = true;
    ++rt.nHealRevives;
    LogLine("downed: %s (+%d) reached our Sora: getting up now with HP %d", what, amount, rt.riseHp);
    return true;
}

namespace {

// Our summon goes the way the game's death sends it: the dismissal (exe+0x3DE010) and the stat block's +0x1AF = 1.
// Only once it is fully built (state 2, its actor in the slot, the start task done): a dismissal while the start task
// still builds it crashes the game.
void EndOurSummon(uptr actor) {
    const uptr base = GameBase();
    const u32 state = ReadAt<u32>(base + gv::kSummonState);
    if (state == 0 || state == 3) {
        rt.summonExitWanted = false;
        LogLine("downed: our summon is %s", state == 0 ? "already gone" : "already leaving");
        return;
    }
    const bool built = state == 2 && ReadAt<uptr>(base + gv::SummonSlot0) != 0 && ReadAt<uptr>(base + gv::SummonTask) == 0;
    if (!built) {
        if (rt.tick - rt.summonExitSince > 600) {
            rt.summonExitWanted = false;
            LogLine("downed: our summon never finished its start (state %u): left as it is", state);
        }
        return;
    }
    rt.summonExitWanted = false;
    if (!rt.summonCodeOk) {
        LogLine("downed: the game's summon dismissal isn't the build we know: our summon stays");
        return;
    }
    __try {
        reinterpret_cast<void(__fastcall*)()>(base + code::DismissSummon)();
        const uptr stats = ReadAt<uptr>(actor + 0x5C0);
        if (stats) WriteAt<u8>(stats + 0x1AF, 1);
        LogLine("downed: our summon dismissed (as the game's death does)");
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        rt.summonCodeOk = false;
        LogLine("downed: the game's summon dismissal faulted: our summon stays (off from now on)");
    }
}

// Starts ending the Drive Form or boss capture that is still on our Sora. Runs once, on the frame after the lethal hit.
void BeginFormExit(uptr actor) {
    rt.formExitWanted = false;
    if (rt.viaCapture) {
        using CaptureEndFn = void(__fastcall*)(u64*);
        CaptureEndFn endCapture = reinterpret_cast<CaptureEndFn>(ScriptCensusTrapReal(1, 243));
        u64 params[16] = {};
        if (endCapture) endCapture(params);
        rt.formExitPending = endCapture != nullptr;
        rt.formExitStart = rt.tick;
        LogLine("downed: %s", endCapture ? "capture end sent (the game's trap_player_capture_form_end)"
                                     : "can't end the capture (no such call): collapse pose");
        return;
    }
    if (ProxyRevertForm(actor)) {
        rt.formExitPending = true;
        rt.formExitStart = rt.tick;
        LogLine("downed: Revert sent for the Drive Form");
    } else {
        LogLine("downed: can't end the Drive Form (no command hook): collapse pose");
    }
}

// Final Game Over path: both players are down.
void FinishWithGameOver(uptr actor) {
    rt.killRequested = false;
    rt.overFromDown = true;
    EndDownState(kh2coop::AllDownWords(NetLinkPlayerCount()));
    SoundGuardDump(kh2coop::AllDownWords(NetLinkPlayerCount()));  // the sound queue state when the Game Over layout starts
    ++rt.nAllDown;
    const int hp = static_cast<int>(CurrentHp());
    if (hp > 0) ProxyApplyHp(actor, -hp, 0);
}

// Switches from lying to the stand-up animation with restored HP.
void StartRising(uptr actor) {
    rt.riseRequested = false;
    const int hpBefore = static_cast<int>(CurrentHp());
    const int maximum = static_cast<int>(MaxHp());
    const int goal = rt.riseHp > 0 ? rt.riseHp : StandardRiseHp(maximum);
    rt.riseHp = 0;
    EnsureHpAtLeast(actor, goal, "getting up");
    rt.stage = Stage::Rising;
    rt.stageStart = rt.clock;
    rt.prevMotionTime = 0.0f;
    rt.weaponReturned = false;
    ++rt.nRevived;
    if (rt.hasGroundMotions) {
        ProxySetMotion(actor, MotStandUp);
    } else {
        ProxySetMotion(actor, MotStand);
        rt.riseDone = true;
    }
    kh2coop::OwnFxRevived();
    LogLine("downed: getting up with HP %d/%d", goal > hpBefore ? goal : hpBefore, maximum);
}

// One frame of the stand-up animation: keep the Keyblade sheathed, then bring it back near the end.
void StepRising(uptr actor, int motion, float motionTime) {
    if (rt.riseDone) return;
    const bool inStandUp = rt.hasGroundMotions && motion == MotStandUp && !rt.weaponReturned;
    rt.weaponSheathed = inStandUp && motionTime < SheatheUntilTime;
    if (inStandUp) {
        if (motionTime < SheatheUntilTime) {
            ServiceWeapons(actor, true);
        } else if (ServiceWeapons(actor, false)) {
            rt.weaponReturned = true;
        } else if (motionTime >= SheatheUntilTime + 6.0f) {
            reinterpret_cast<void(__fastcall*)(uptr)>(GameBase() + code::ShowWeapon)(actor);
            rt.weaponReturned = true;
            LogLine("downed: Keyblade brought back at frame %.0f of the get-up", motionTime);
        }
    }
    const bool animationOver = motion != MotStandUp || motionTime + 1.0f < rt.prevMotionTime || rt.clock - rt.stageStart > StandUpMaxFrames;
    if (animationOver) {
        ProxySetMotion(actor, MotStand);
        rt.riseDone = true;
    }
    rt.prevMotionTime = motionTime;
}

// One frame of lying on the ground.
void StepLying(uptr actor, int motion, float motionTime) {
    if (rt.hasGroundMotions) {
        if (motion != MotOnGround) ProxySetMotion(actor, MotOnGround);
        rt.weaponSheathed = true;
        ServiceWeapons(actor, true);
        return;
    }
    if (motion != MotFallen) {
        ProxySetMotion(actor, MotFallen);
        return;
    }
    if (motionTime >= FallenTimeLimit) WriteAt<float>(actor + fld::MotionTime, FallenTimeLimit - 1.0f);
}

bool OnRide(uptr actor) {
    const uptr row = ReadAt<uptr>(actor + fld::ObjectRow);
    return row != 0 && player_body::IsRide(ReadAt<u32>(row));
}

// Another room got us up: the HP and the short protection that every other way up gives, once our Sora is there.
void FinishRoomRise() {
    const uptr actor = PlayerActor();
    if (actor == 0 || ReadAt<u8>(GameBase() + gv::kInField) == 0 || CurrentWorld() == 0xFF || !ProxyIsFieldPlayer(actor)) return;
    rt.roomRise = false;
    if (CurrentHp() == 0) return;
    EnsureHpAtLeast(actor, StandardRiseHp(static_cast<int>(MaxHp())), "up in another room");
    rt.graceEnd = rt.clock + rt.grace;
    LogLine("downed: up in another room with HP %u/%u", CurrentHp(), MaxHp());
}

// Frame logic that may touch memory the game is in the middle of freeing; the caller wraps it in __try.
void WatchDownedState() {
    const uptr base = GameBase();
    const uptr current = PlayerActor();
    const bool fieldReady = ReadAt<u8>(base + gv::kInField) != 0;
    const char* formKind = rt.viaCapture ? "capture" : "Drive Form";

    if (rt.formExitPending && fieldReady && current != 0 && current != rt.victim) {
        rt.formExitPending = false;
        rt.victim = current;
        rt.hasGroundMotions = ActorHasGroundMotions(current);
        LogLine("downed: the %s ended after %llu frames; down on the normal Sora (%s)", formKind,
            static_cast<unsigned long long>(rt.tick - rt.formExitStart), PoseName());
    } else if (rt.formExitPending && rt.tick - rt.formExitStart > FormEndTimeout) {
        rt.formExitPending = false;
        LogLine("downed: the %s didn't end within %d frames: collapse pose", formKind, static_cast<int>(FormEndTimeout));
    }

    if (PlayerActor() != rt.victim || !fieldReady || ReadAt<u8>(base + gv::kNow) == 0xFF) {
        EndDownState("our Sora changed (room load); up again");
        rt.roomRise = true;
        return;
    }

    // Each frame: co-op off clears every block. A menu and a story scene need the pad: a downed player can vote to retry or leave
    // the party.
    const bool padElsewhere = ReadAt<u8>(base + spec::MenuId) != 0xFF || ReadAt<u32>(base + spec::SceneState) == 3;
    PadBlock(PadOwner::Down, padElsewhere ? 0 : kDownedPadBlock);
    if (rt.stage == Stage::Rising) {
        if (rt.riseDone && rt.clock - rt.stageStart >= SettleFrames) {
            EndDownState("control is back");
            if (rt.grace != 0) rt.graceEnd = rt.clock + rt.grace;
        }
        return;
    }
    if (rt.mickeyLock) return;
    if (AllTeammatesDown()) {
        rt.killRequested = true;
        return;
    }

    // State 2 is held by a room or a script, with or without enemies.
    const u32 fight = ReadAt<u32>(base + gv::kAntiInBattle);
    if (fight == 1 || (fight != 0 && (SpawnShareBattleTest() || ThreatEnemyAlive()))) rt.quietStart = 0;
    else if (rt.quietStart == 0) rt.quietStart = rt.clock;

    // On a carpet, a light cycle or a ship nobody can reach us.
    if (AnyTeammateStanding() && !OnRide(rt.victim)) rt.aloneStart = 0;
    else if (rt.aloneStart == 0) rt.aloneStart = rt.clock;

    const bool calmLongEnough = rt.quietStart != 0 && rt.clock - rt.quietStart >= QuietFramesForRise;
    const bool nobodyHelps = rt.aloneStart != 0 && rt.clock - rt.aloneStart >= kNobodyHelpsFor;
    if (!calmLongEnough && !nobodyHelps) return;
    if (!rt.riseRequested) LogLine("downed: %s: getting up by ourselves", calmLongEnough ? "the fight is over" : "nobody is here who could heal us");
    rt.riseRequested = true;
}

}  // namespace

void KnockDownAfterUpdate(std::uintptr_t actor) {
    if (!rt.enabled || rt.stage == Stage::Standing || rt.victim == 0) return;

    if (actor != rt.victim) {
        // One of our weapons just updated and may have reappeared; sheathe it again.
        if (rt.weaponSheathed && rt.weaponOk && BelongsToActor(rt.victim, actor)) ServiceWeapons(rt.victim, true);
        return;
    }

    if (rt.summonExitWanted) EndOurSummon(actor);
    if (rt.formExitWanted && !rt.killRequested) {
        BeginFormExit(actor);
        return;
    }
    if (rt.formExitPending) return;

    if (rt.killRequested) {
        FinishWithGameOver(actor);
        return;
    }
    if (rt.riseRequested) {
        StartRising(actor);
        return;
    }

    const int motion = ReadAt<int>(actor + fld::Motion);
    const float motionTime = ReadAt<float>(actor + fld::MotionTime);
    if (rt.stage == Stage::Rising)
        StepRising(actor, motion, motionTime);
    else
        StepLying(actor, motion, motionTime);
}

void KnockDownFrame() {
    if (!rt.enabled) return;
    ++rt.tick;
    const bool held = down_clock::Held(PauseSharePartyPaused(), ReadAt<u8>(GameBase() + spec::MenuId) != 0xFF);
    rt.clock += down_clock::Step(ReadAt<float>(GameBase() + gv::FrameTime), held);
    if (held) {  // a form or a summon can't end in a pause either
        ++rt.formExitStart;
        ++rt.summonExitSince;
    }
    if (rt.tick % 600 == 0 && rt.nDowned != 0)
        LogLine("downed: downs %u, revives %u (by a heal %u), both down %u, hits dropped while down %u, heals dropped %u, Keyblade flashes skipped %u",
            rt.nDowned, rt.nRevived, rt.nHealRevives, rt.nAllDown, rt.nHitsIgnored, rt.nHealsIgnored, rt.nFlashesSuppressed);
    if (rt.stage != Stage::Standing) {
        __try {
            WatchDownedState();
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            EndDownState("exception; up again");
        }
    } else if (rt.roomRise) {
        __try {
            FinishRoomRise();
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            rt.roomRise = false;
        }
    }
    if (!sp.codeOk) return;
    __try {
        SpectateFrame();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        SpectateFault();
    }
}

void KnockDownActorRemoving(std::uintptr_t actor) {
    if (!actor || !sp.codeOk) return;
    sp.removed[sp.removedNext++ % (sizeof(sp.removed) / sizeof(sp.removed[0]))] = actor;
    if (!sp.target && !sp.restorePending) return;
    __try {
        uptr* const camera = reinterpret_cast<uptr*>(GameBase() + spec::kCameraTarget);
        if (*camera != actor) return;
        const uptr player = ReadAt<uptr>(GameBase() + spec::kPlayer);
        *camera = player != actor ? player : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return;
    }
    if (sp.target == actor) sp.target = 0;  // the next frame picks another teammate, or our Sora
    if (sp.restoreFrom == actor) sp.restorePending = false;
    if (sp.logs++ < 40)
        LogLine("downed: spectate: the followed copy (exe+0x%llX) is being removed: the camera is back on our Sora",
            static_cast<unsigned long long>(actor - GameBase()));
}

void KnockDownCopyBorn(std::uintptr_t actor) {
    // A copy made at an address the removal hooks saw going is a new actor, so the old note is stale: left in,
    // FollowableCopy refuses the new copy while we are downed.
    if (!actor) return;
    for (uptr& gone : sp.removed)
        if (gone == actor) gone = 0;
}

bool KnockDownWatchMickey(int player) {
    if (player < 0 || player >= static_cast<int>(kPartyPlayerCount) || !sp.codeOk || !sp.wanted) player = -1;
    if (player == sp.mickeyOf) return player >= 0;
    if (player >= 0) {
        if (sp.logs++ < 40) LogLine("downed: spectate: the camera follows player %d's Mickey", player + 1);
    } else {
        if (sp.logs++ < 40) LogLine("downed: spectate: player %d's Mickey is no longer watched", sp.mickeyOf + 1);
        ClearSpectateLabel();
    }
    sp.mickeyOf = player;
    return player >= 0;
}

void KnockDownMickeyHold() {
    if (!rt.enabled) return;
    const uptr actor = PlayerActor();
    if (!actor) return;
    if (ExeBytesEqual(code::kSoraRevive, code::bytesRevive, sizeof code::bytesRevive)) {
        reinterpret_cast<void(__fastcall*)(uptr)>(GameBase() + code::kSoraRevive)(actor);
        const int hp = static_cast<int>(CurrentHp());
        if (hp > 1) ProxyApplyHp(actor, 1 - hp, 0);
        LogLine("downed: the game's revive (exe+0x3AA8D0) on our Sora, then HP %d -> 1", hp);
    } else {
        LogLine("downed: the game's revive doesn't match this build: dead flag only (no jump after the get-up)");
    }
    ResetDeadBit(actor);
    EnsureHpAtLeast(actor, 1, "down after the other player's Mickey");
    EnterDownState(actor);
    rt.formExitWanted = false;
    rt.formExitPending = false;
    rt.summonExitWanted = false;
    rt.viaCapture = false;
    rt.mickeyLock = true;
    LogLine("downed: down while the other player's Mickey is out (no time limit; %s)", PoseName());
}

void KnockDownMickeyRelease() {
    if (!rt.enabled || rt.stage != Stage::OnGround || !rt.mickeyLock) return;
    rt.mickeyLock = false;
    rt.stageStart = rt.clock;
    rt.quietStart = 0;
    rt.aloneStart = 0;
    LogLine("downed: a player's Mickey got their Sora up: we stay down until a Cure, an item or the end of the fight");
}

void KnockDownGetUp(const char* why) {
    if (!rt.enabled || rt.stage != Stage::OnGround || rt.mickeyLock || rt.killRequested || rt.riseRequested) return;
    LogLine("downed: %s: getting up", why);
    rt.riseRequested = true;
}

void KnockDownMickeyEnd() {
    if (!rt.enabled || rt.stage != Stage::OnGround || !rt.mickeyLock) return;
    rt.mickeyLock = false;
    rt.killRequested = true;
}

}  // namespace kh2coop
