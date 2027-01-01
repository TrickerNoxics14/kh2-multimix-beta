#include "puppet.hpp"
#include "actor_heading.hpp"
#include "stand_in.hpp"
#include "board_ride.hpp"
#include "form_look.hpp"
#include "watch.hpp"

#include <windows.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <intrin.h>

#include "aggro.hpp"
#include "ally_leads.hpp"
#include "avatar_link.hpp"
#include "desync_log.hpp"
#include "dodge_share.hpp"
#include "body_commands.hpp"
#include "character_skin.hpp"
#include "companion_heal.hpp"
#include "copy_clock.hpp"
#include "companion_sync.hpp"
#include "dead_parent.hpp"
#include "diag_hud.hpp"
#include "common.hpp"
#include "eternal_session.hpp"
#include "freed_actor_rules.hpp"
#include "friend_table.hpp"
#include "downed.hpp"
#include "grab_sync.hpp"
#include "held_reader_rules.hpp"
#include "riku_hold.hpp"
#include "hit_land.hpp"
#include "hit_land_rules.hpp"
#include "hit_hold_rules.hpp"
#include "hit_storm_rules.hpp"
#include "storm_origin_rules.hpp"
#include "limit_run.hpp"
#include "limit_sync.hpp"
#include "mickey_sync.hpp"
#include "motion_mirror.hpp"
#include "body_motion.hpp"
#include "follow.hpp"
#include "noclip_rules.hpp"
#include "party_link.hpp"
#include "party_players.hpp"
#include "endless_combo.hpp"
#include "reaction_rules.hpp"
#include "reaction_sync.hpp"
#include "player_body_rules.hpp"
#include "ride_twin.hpp"
#include "save_heal.hpp"
#include "scene_away_rules.hpp"
#include "grab_orphan_rules.hpp"
#include "spawn_step.hpp"
#include "packet_checks.hpp"
#include "body_fx.hpp"
#include "own_fx.hpp"
#include "drive_start.hpp"
#include "summon_refill.hpp"
#include "summon_sync.hpp"
#include "world_sync.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

// Game offsets confirmed against the exe.
constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;            // u8 world, u8 room
constexpr std::uintptr_t kInField = ::kh2coop::offsets::kInField;        // u8: 0 while a room loads
constexpr std::uintptr_t kFriend1Actor = ::kh2coop::offsets::kFriend1Actor;  // u64 -> Donald's actor (model P_EX020)
constexpr std::uintptr_t kActorEntityOff = 0x640;
constexpr std::uintptr_t kEntityPosOff = 0x30;          // f32 x, y, z
constexpr std::uintptr_t kEntityYawOff = 0x4C;        // f32 facing, radians

// Verified by this slice's test.
constexpr std::uintptr_t kActorMotionCtrlOff = 0x158;       // embedded motion controller
constexpr std::uintptr_t kActorCollisionOff = 0x18C;     // u8, bit 6 = skip actor/terrain collision
constexpr std::uint8_t kNoCollideBit = 0x40;
constexpr std::uintptr_t kActorCarryOff = 0x690;       // 3 f32 displacement added each frame
constexpr std::uintptr_t kActorAccelOff = 0xA48;         // 0x18 bytes of acceleration terms
constexpr std::uintptr_t kActorVelOff = 0xB98;      // 3 f32

// Game functions. Each one's opening bytes are compared with the running exe before it is hooked.
constexpr std::uintptr_t kFnPerEntityUpdate = 0x3BFD30;  // (actor)
constexpr std::uint8_t kSigPerEntityUpdate[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0xD9};
constexpr std::uintptr_t kFnFriendAi = 0x1B0020;         // friend vtable +0x10: (typeHandler, actor)
constexpr std::uint8_t kSigFriendAi[] = {0x48, 0x8B, 0xCA, 0xE9, 0x38, 0x36, 0x21, 0x00};
constexpr std::uintptr_t kFnMotionChainSet = 0x3C88C0;   // (motCtrl, motion, start, blend) -> u8
constexpr std::uint8_t kSigMotionChainSet[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10};
constexpr std::uintptr_t kFnSetMotion = 0x3C86A0;        // (motCtrl, motion, start, blend)
// (motCtrl, motion) -> index of the motion in the actor's motion set(s) (motion * 4 + variant), or -1 when the
// actor has none. Never set a motion the actor lacks: SetMotion would leave the body in a T-pose.
constexpr std::uintptr_t kFindMotion = ::kh2coop::offsets::kFindMotion;
constexpr std::uint8_t kSigFindMotion[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10};
// Stat change funnel (ApplyStatDelta): (actor, delta, stat, reactFlag) -> new value.
// Reads the stat block at actor+0x5C0 (12 bytes per channel: current, max, min); stat 0 is HP.
constexpr std::uintptr_t kFnApplyStatDelta = 0x3D2EB0;
constexpr std::uint8_t kSigApplyStatDelta[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24, 0x18, 0x56};
constexpr std::uintptr_t kActorStatsOff = 0x5C0;
constexpr std::uintptr_t kActorTeamOff = ::kh2coop::actor_field::kTeam;  // u32 lead: 0 untouchable, 1 party, 2 enemies
// Damage from a landed hit: (victim, hit) applies hit+0x28 to the stat at hit+0x25 exactly once, honouring the
// victim's survival rules (Second Chance, Once More). Hit record layout: +0x10 attacker handle, +0x18 flags
// (bit 1 = applied), +0x20 attack handle, +0x25 stat, +0x26 reaction, +0x27 hit kind, +0x28 damage.
constexpr std::uintptr_t kFnApplyHit = 0x3D3BA0;
constexpr std::uint8_t kSigApplyHit[] = {0x48, 0x89, 0x74, 0x24, 0x18, 0x57, 0x48, 0x83, 0xEC, 0x20};
// The Sora-class hit reaction's own entry (actor, hit). The first test of both it and the class entry exe+0x3A73D0
// (which tail-jumps here) is bit 0 of hit+0x18 ("reaction done").
constexpr std::uintptr_t kFnReactionEntry = 0x3D2FE0;
constexpr std::uint8_t kSigReactionEntry[] = {0x40, 0x55, 0x56, 0x41, 0x56, 0x48, 0x8D, 0x6C, 0x24,
                                              0xB9, 0x48, 0x81, 0xEC, 0xB0, 0x00, 0x00, 0x00};
// The script native exe+0x431C40 tail-jumps to exe+0x3D4260 (actor, hit, float in xmm2; void): reaction + knockback on
// an actor a script names, with no hit+0x18 bit-0 test of its own.
constexpr std::uintptr_t kFnReactPicker = 0x3D4260;
constexpr std::uintptr_t kFnEnemyHitLanded = 0x410D60;  // (enemy, hit): the damage, its script's damage event, the flinch
constexpr std::uint8_t kSigEnemyHitLanded[] = {0x40, 0x53, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x44, 0x8B, 0x81, 0x14, 0x0D, 0x00, 0x00};
constexpr std::uintptr_t kActorScriptVm = 0x5B0;
using EnemyHitLandedFn = void(__fastcall*)(std::uintptr_t, std::uintptr_t);
EnemyHitLandedFn g_origEnemyHitLanded = nullptr;
constexpr std::uint8_t kSigReactPicker[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x30,
                                            0x48, 0x8B, 0xD9, 0x0F, 0x29, 0x74};
// The motion set lookup exe+0x40D7A0 (set, index) -> clip pointer or 0: BarFind on the set, then the decode of entry+8
// (exe+0x4AD270, which gives -1 for an unmapped handle slot). Bytes up to its first call.
constexpr std::uintptr_t kFnSetLookup = 0x40D7A0;
constexpr std::uint8_t kSigSetLookup[] = {0x48, 0x83, 0xEC, 0x28, 0x44, 0x8B, 0xC2, 0xBA, 0xFF, 0xFF, 0xFF, 0xFF};
constexpr std::uintptr_t kFnHandleToPtr = 0x4AD270;      // (handle) -> object, 0 for handle 0
constexpr std::uintptr_t kPlayerProtected = ::kh2coop::offsets::kPlayerProtected;  // player class vtable +0xB8: (class, actor) -> protected
constexpr std::uintptr_t kProtectedFlags = ::kh2coop::offsets::kProtectedFlags;   // (actor) -> one of its "can't be hit" states
// The three terms of the protection check that read no actor field: a handle at +4 of the game's keyed block 0x10002
// (size 0xC; exe+0x3F6DF0 finds it, making it zeroed if missing), the world mode bit 1 of exe+0x2A11400, and the running
// event object (exe+0x2A11478) whose script byte (*(+0x48))+2 has bit 0.
constexpr std::uintptr_t kFnKeyedBlock = 0x3F6DF0;       // (id, size) -> the block
// Reflect's slot: the keyed block 0x10002 +4 holds a packed pointer (exe+0x4AD240 packs, exe+0x4AD270 unpacks, with no
// liveness check) to an object of the caster's Reflect (vtable exe+0x5B87A8, in the exe's own pool) whose +0xE0 is the
// caster: our Sora for our casts, the other player's copy for theirs. One slot per game, written by the Reflect script
// (script trap 0x15, exe+0x432D70, hands the script the block's address).
constexpr std::uintptr_t kReflectSlotCasterOff = 0xE0;
constexpr std::uintptr_t kFnActorProtected = 0x3A8EC0;   // (actor) -> the same check for another player class
constexpr std::uintptr_t kFnProtectedRest = 0x3D65A0;    // (actor) -> the check without Reflect's slot
constexpr std::uint8_t kSigPlayerProtected[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xDA};
constexpr std::uint8_t kSigActorProtected[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9};
constexpr std::uintptr_t kWorldModeWord = ::kh2coop::offsets::kWorldModeWord;
constexpr std::uintptr_t kEventObject = ::kh2coop::offsets::kEventObject;
constexpr std::uintptr_t kFnInReaction = 0x3D4880;       // (actor) -> in a hit reaction (Once More's test)
// How the body reacts to a hit (player class vtable entry +0xC8).
constexpr std::uintptr_t kFnPlayerReaction = 0x3A73D0;   // player class vtable +0xC8: (class, actor, hit) -> exe+0x3D2FE0
constexpr std::uintptr_t kFnStatusRemap = 0x3EE9B0;      // (status, hit, actor): the reaction hit+0x26 by our states
constexpr std::uint8_t kReactionFlinch = 3, kReactionPull = 5;
constexpr std::uintptr_t kFnReactionClass = 0x3CE980;    // (reaction) -> 1, 3 (flinch), 4 (knockback), ...
constexpr std::uintptr_t kFnHudHurt[3] = {0x1688F0, 0x1688B0, 0x168930};  // (actor): class 3 / 4 / other, a HUD flag
constexpr std::uintptr_t kFnHandleOf = 0x4AD240;         // (object) -> handle
constexpr std::uintptr_t kFnHitSpeed = 0x3CEAB0;         // (hit) -> knockback speed, from the attack object
constexpr std::uint8_t kSigHitSpeed[] = {0x48, 0x8B, 0xC4, 0x48, 0x81, 0xEC, 0x98, 0x00, 0x00, 0x00};
constexpr std::uintptr_t kUsualHit = 0x2AE5760;          // -> +0x24, +0x28 push, +0x30 speed of a hit whose attack says nothing
constexpr std::uintptr_t kFnHitPush = 0x3CEA00;          // (hit, float*, float*): knockback values, same
constexpr std::uint8_t kSigHitPush[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10};
// Extra data a forwarded hit carries next to its damage (HitMsg.info).
constexpr std::uint32_t kHitInfoValidBit = 1u << 31;      // from the game's hit apply: the fields below are set
constexpr std::uint32_t kHitInfoNoSurviveBit = 1u << 24;  // the attack's +0x12 bit 5 (exe+0x3CEDE0)
constexpr std::uint32_t kHitInfoAttackerBit = 1u << 25;  // the attacker's +0x6C8 bit 7 (exe+0x3CEE50)
// Party layout: {player, friend slot 0, friend slot 1}. exe+0x3D5C50 returns party member n (0 = player, otherwise
// GetFriend(n-1)) and GetFriend(i) reads slots[i]. With the Sora copy around, the slots hold {Goofy, empty}, so the
// copy is not a party member, possibly the reason enemies ignore it. Storing it in the empty slot crashed at once:
// companion AI (exe+0x1B5E30) uses a helper object at actor+0xDF8 of every friend, and a Sora actor has none.
// Instead GetFriend hands out the copy for the empty slot to every caller except companion AI and the party manager.
constexpr std::uintptr_t kFriendSlotsRva = ::kh2coop::offsets::kFriend1Actor;  // u64[2]
constexpr std::uintptr_t kFnGetFriend = 0x3C3270;     // (index) -> actor
constexpr std::uint8_t kSigGetFriend[] = {0x48, 0x63, 0xC1, 0x48, 0x8D, 0x0D};
struct RvaSpan {
    std::uint32_t lo;
    std::uint32_t hi;
};
constexpr RvaSpan kCloneRefusedRanges[] = {
    {0x1B0000, 0x1CE000},  // companion AI
    {0x3C2000, 0x3C4000},  // party manager
};
// Party luck sums: enemy drops (exe+0x3DC170: Lucky Lucky +0x6C, prize factor +0x74) and prize amounts
// (exe+0x3ABA40: Jackpot +0x68) add up every party member's status block. The copy shares our Sora's block, so our
// bonuses counted twice (drop factor 3.0 instead of 2.0). An empty member is skipped (exe+0x3BA720 looks the member
// up in the actor list), so these call sites get the refusal as well.
constexpr std::uint32_t kCloneRefusedReturns[] = {0x3DC208, 0x3DC2E7, 0x3ABA67};
constexpr std::uint8_t kSigSetMotion[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10};

// Object table (00objentry, version 3): a header {u32 version, u32 count} followed by 0x60-byte rows
// {u32 id, u8 type, ..., char model[32] at +8, char motionSet[32] at +0x28}. The header sits at exe+0x2A254D0 and
// holds 1900 rows; id 92 is Donald (P_EX020, type 1 = party member).
constexpr std::uintptr_t kObjTable = ::kh2coop::offsets::kObjTable;
constexpr std::uint32_t kObjectRowSize = 0x60;
constexpr std::uint32_t kObjectTypeOff = 0x04;  // u8: 0 = player class, 1 = party member

// Save data in memory starts with "KH2J". Two addresses are possible (0x9A98B0 and
// 0x9A9830), so check both.
constexpr std::uintptr_t kSaveBlockRvas[] = {0x9A98B0, 0x9A9830};
// World party table at save+0x3534 + 4 * world: {player, active 1, active 2, bench}. Values: 0x00 the playable
// character, 0x01 Donald, 0x02 Goofy, 0x03 the world's ally (Beast, Mulan, Auron; 0x80 has been seen set on it),
// 0x12 empty. Examples: Beast's Castle 00 01 02 12, which becomes 00 03 02 01 once Beast joins; Olympus 00 83 01 02.
// Putting 0x00 in an active slot makes the next room load spawn a real copy of the playable character there.
constexpr std::uintptr_t kPartyTableOff = 0x3534;
constexpr std::uint8_t kSlotPlayable = 0x00, kSlotDonald = 0x01, kSlotGoofy = 0x02, kSlotEmpty = 0x12;
constexpr std::uint32_t kMotIdle = 0, kMotFall = 4, kMotFormAppears = 53;
constexpr std::uint64_t kStaleAfterFrames = 120;

using PerEntityUpdateFn = void(__fastcall*)(void* actor);
using FriendAiFn = void(__fastcall*)(void* typeHandler, void* actor);
// The 3rd argument is the blend length (a crossfade when above a small threshold), the 4th is the clip's START FRAME
// (stored at ctrl+0x44 = actor+0x19C).
using MotionChainSetFn = std::uint8_t(__fastcall*)(void* motCtrl, int motion, float blend, float start);
using SetMotionFn = void(__fastcall*)(void* motCtrl, int motion, float blend, float start);
using ApplyStatDeltaFn = int(__fastcall*)(void* actor, int delta, int stat, int react);
ApplyStatDeltaFn g_origApplyStatDelta = nullptr;
bool g_leaveCollision = false;   // KH2COOP_PUPPET_COLLIDE=1: don't set no-collide on the puppet
// Hit forwarding (clone mode, KH2COOP_FORWARD_HITS, default on): the Sora copy shares our Sora's HP record, so
// damage to the copy is blocked here and sent to the player who owns it; their game applies it to their own Sora.
bool g_hitForwarding = false;
constexpr int kPendingHitCap = 16;
int g_hitQueueDamage[kPendingHitCap], g_hitQueueReact[kPendingHitCap], g_hitQueueInfo[kPendingHitCap];
HitShape g_hitQueueShape[kPendingHitCap];
std::uint64_t g_hitQueueTick[kPendingHitCap];  // GetTickCount64 when it came
int g_hitQueueLen = 0;
using ApplyHitFn = void(__fastcall*)(void* victim, void* hit);
ApplyHitFn g_origApplyHit = nullptr;
using ReactionEntryFn = void(__fastcall*)(std::uintptr_t actor, std::uint32_t* hit);
ReactionEntryFn g_origReactionEntry = nullptr;
using ReactPickerFn = void(__fastcall*)(std::uintptr_t actor, std::uint32_t* hit, float f);
ReactPickerFn g_origReactPicker = nullptr;
using SetLookupFn = std::uintptr_t(__fastcall*)(std::uintptr_t set, int index);
SetLookupFn g_origSetLookup = nullptr;
using PlayerProtectedFn = bool(__fastcall*)(void* cls, std::uintptr_t actor);
using ActorProtectedFn = bool(__fastcall*)(std::uintptr_t actor);
PlayerProtectedFn g_origPlayerProtected = nullptr;
ActorProtectedFn g_origActorProtected = nullptr;
bool g_insideCopyHit = false;  // inside the game's hit apply for the copy, already sent with its raw damage
int g_dbgTarget = -1, g_dbgAmount = 0;  // test command (KH2COOP_DEBUG=1): damage for Sora / companion 1 / 2
std::uintptr_t g_dbgServedActors[8];      // who 4: the scene Soras already given the command
int g_dbgServedCount = 0;
std::uint64_t g_dbgArmedFrame = 0;
// God mode (KH2COOP_GOD=1; automated tests only, never shipped): hits on the party still land (flinches, grabs) but
// cost at most 1 HP, and the HP is refilled right after. KH2COOP_ENEMY_GOD=1 does the same for enemies (team 2) so a
// test fight can run as long as needed. The host applies the friend's hits the same way.
bool g_godMode = false, g_enemyGodMode = false;
// Low-HP hold (test command lowhp; automated tests only): in god mode a hit on our own Sora leaves it at this HP
// rather than full, so the companions see it low. A hit of 9999 or more (the tests' lethal hit) goes on to the
// downed rule, as does every hit while Sora is already down. 0 = off.
int g_godHoldHp = 0;
int g_statLogCount = 0;
PerEntityUpdateFn g_origPerEntityUpdate = nullptr;
FriendAiFn g_origFriendAi = nullptr;
MotionChainSetFn g_origMotionChainSet = nullptr;
SetMotionFn g_origSetMotion = nullptr;

bool g_puppetOn = false;
// KH2COOP_CLONE_TARGET (on by default): GetFriend gives the Sora copy for the empty slot (see kFnGetFriend).
bool g_cloneAsTarget = false;
bool g_itemTrigHooked = false;  // the copy's item motion can't use items (OnItemTrigger): motion 9 allowed
using GetFriendFn = std::uintptr_t(__fastcall*)(int index);
GetFriendFn g_origGetFriend = nullptr;
std::uint64_t g_copyUpdatedFrame = 0;     // frame the copy was last updated by the game
std::uint16_t g_copyUpdatedRoom = 0xFFFF; // world/room it was updated in
std::uintptr_t g_saveBase = 0;      // save data base, once found
bool g_soloMode = false;            // playing on without the other player (link_watch.cpp): no party change
// solo_copy.cpp spawns the copy beside the player in every room, so the copy never takes a slot in the party table
// and Donald, Goofy and the world allies keep theirs.
std::uintptr_t g_copyActor = 0;     // player-class actor other than Sora seen last frame
// A copy we faded out (ProxyRemoveCopy) disappears for everyone at once, although the game keeps updating it until
// the fade ends. Aggro's player swap onto such a copy left the player pointer at exe+0x2A105D0 holding 0 when the
// game finally dropped it (crash at exe+0x3C380C). Reset on the next room change or load.
std::uintptr_t g_fadedCopy = 0;
std::uintptr_t g_copySeenNow = 0; // ... being collected this frame
// Actors that headed the player list earlier in this room. A Drive Form swaps the player to another actor, and when
// it ends the old form body stays in the room, still updated, until the next room change. It is player class but no
// longer the head, so it was mistaken for a second copy and displaced the real one. Cleared on every load.
constexpr int kFormerPlayerCap = 8;
std::uintptr_t g_formerPlayers[kFormerPlayerCap] = {};
int g_formerPlayerCount = 0;
std::uintptr_t g_prevPlayerHead = 0;
std::uint32_t g_altCandidateLogs = 0, g_cutsceneActorLogs = 0;
std::uint32_t g_entityUpdatesInFrame = 0;  // PerEntityUpdate calls since the last ProxyFrame
// A per-player array that starts with every entry at one value. A brace list would only name the first four
// players and leave the fifth at 0, which is a real motion id / a real room, so these fill from the constant.
template <typename T, T kStart>
struct PerPlayerFilled {
    T value[kPartyPlayerCount];
    PerPlayerFilled() {
        for (auto& entry : value) entry = kStart;
    }
    T& operator[](int index) { return value[index]; }
};
PerPlayerFilled<int, -1> g_partyLastMotion;
copy_clock::StanceState g_partyStance[kPartyPlayerCount];
std::uintptr_t g_partyMotionActor[kPartyPlayerCount] = {};
// A party copy hidden because its player sends no pose here: a place in the party nobody has taken, or a player in
// another room or loading. It would stand in its T-pose. Shown again with the player's first pose here.
std::uintptr_t g_partyHidden[kPartyPlayerCount] = {};
unsigned g_partyHideLogs[kPartyPlayerCount] = {};  // per player: one player's flapping never hides another's lines
scene_away::State g_sceneAway[kPartyPlayerCount];  // copies not drawn although their player is here (scene_away_rules.hpp)
bool SceneAwayHides(std::uintptr_t a, bool forSceneOnly) {
    for (const scene_away::State& s : g_sceneAway)
        if (forSceneOnly ? scene_away::HidesForScene(s, a) : scene_away::Hides(s, a)) return true;
    return false;
}
void PartyCopyShown(int slot, std::uintptr_t a, bool show) {
    if (slot < 0 || slot >= static_cast<int>(kPartyPlayerCount)) return;
    if (show ? g_partyHidden[slot] != a : g_partyHidden[slot] == a) return;
    // A captured or downed player's die or card stands in for the copy: showing the copy here would put the plain Sora
    // on top of it after a pose gap. Still noted as hidden, so it is shown once the stand-in lets go.
    if (show && (StandInHidesCopy(a) || SceneAwayHides(a, false))) return;
    if (!StandInShowActor(a, show)) return;
    g_partyHidden[slot] = show ? 0 : a;
    if (g_partyHideLogs[slot]++ < 40)
        LogLine("puppet: player %d's Sora copy %s", slot + 1,
            show ? "shown (its player is here)" : "hidden (its player isn't here: an open place, another room or a load)");
}
// Idle hold: a Sora copy left alone would follow the local controller like Sora does, so while no peer pose applies
// it is held in the idle pose where it stands.
std::uintptr_t g_idleHoldActor = 0;
PeerPose g_idleHoldPose {};
PeerPose g_peerPose {};
std::uint64_t g_puppetFrame = 0, g_peerPoseFrame = 0;
bool g_driving = false;          // puppet driven this frame
std::uintptr_t g_drivenActor = 0;     // actor we are driving
int g_prevMotion = -1;
copy_clock::StanceState g_stance;
int g_debugMotion = -1;  // test command motion: the copies play this motion id instead (-1 = their own)
bool g_ownSetMotionBusy = false;   // our own SetMotion call is in progress
bool g_collisionStashed = false;
bool g_stashedNoCollide = false;
std::uintptr_t g_partyCollisionActor[kPartyPlayerCount] = {};
std::uint32_t g_partyCollisionHandle[kPartyPlayerCount] = {};
PerPlayerFilled<std::uint16_t, 0xFFFF> g_partyCollisionRoom;
bool g_partyCollisionSaved[kPartyPlayerCount] = {};
bool g_partySavedNoCollide[kPartyPlayerCount] = {};
std::uint32_t g_aiSkipTotal = 0, g_transformTotal = 0;

// Exe-relative address of the global that holds our own Sora actor.
constexpr std::uintptr_t kListHead = ::kh2coop::offsets::kListHead;
std::uintptr_t OurSoraActor() {
    return *reinterpret_cast<const std::uintptr_t*>(GameBase() + kListHead);
}

// True when the actor's object-table row marks it as a player-class object (type byte 0).
bool IsPlayerActorClass(std::uintptr_t actor) {
    const auto row = *reinterpret_cast<const std::uintptr_t*>(actor + 0x918);
    return IsObjectEntry(row) && (*reinterpret_cast<const std::uint8_t*>(row + kObjectTypeOff) == 0 ||
                                  player_body::IsRide(*reinterpret_cast<const std::uint32_t*>(row)));  // two of those are type 16
}

std::uintptr_t UnpackHandle(std::uint32_t handle);

// Cutscene actors are built by the actor factory (exe+0x3DF930) when a scene's first SeqPlayAnimation runs
// (exe+0x2D2160), as event actors (exe+0x419230). Their class handle, stored at actor+0, decodes to exe+0x752658
// (the field Sora's decodes to exe+0x750300). The scene's own Sora and our cutscene twin are player-class
// objects as well, but never the copy: this test keeps them from being taken for it, which would freeze the twin
// at its spawn point or drive other scenes' actors with the peer's pose.
constexpr std::uintptr_t kCutsceneClassRva = 0x752658;
bool IsCutsceneActor(std::uintptr_t actor) {
    const std::uintptr_t decoded = UnpackHandle(*reinterpret_cast<const std::uint32_t*>(actor));
    return decoded == GameBase() + kCutsceneClassRva;
}

// Finds the save block (it starts with "KH2J"; the last matching candidate wins) and remembers it in g_saveBase.
bool LocateSaveBlock(std::uintptr_t exe) {
    if (g_saveBase) return true;
    for (const auto rva : kSaveBlockRvas) {
        if (std::memcmp(reinterpret_cast<const void*>(exe + rva), "KH2J", 4) == 0) g_saveBase = exe + rva;
    }
    if (!g_saveBase) return false;
    LogLine("puppet: save data found at exe+0x%llX", static_cast<unsigned long long>(g_saveBase - exe));
    return true;
}

// The party member that goes back to where the copy was found, judged from the neighbouring slot and the bench.
std::uint8_t DisplacedMember(std::uint8_t neighbour, std::uint8_t bench) {
    if (neighbour == kSlotGoofy) return kSlotDonald;
    if (neighbour == kSlotDonald) return kSlotGoofy;
    if (bench == kSlotDonald || bench == kSlotGoofy) return bench;
    return kSlotDonald;
}

// A save can hold the copy in a companion slot of the party table. This runs every frame, so a freshly loaded save or
// a new world is fixed before the next room loads. Left alone, the menu indexes a companion entry that holds Sora out
// of range and crashes (exe+0x36A4B2). The displaced member goes back into the slot and its bench slot is emptied,
// so it is not in the table twice.
void FixSavedCopyLink() {
    if (g_soloMode) return;
    const std::uintptr_t exe = GameBase();
    const std::uint8_t world = *reinterpret_cast<const volatile std::uint8_t*>(exe + kNow);
    if (world >= 32) return;
    if (!LocateSaveBlock(exe)) return;
    auto* party = reinterpret_cast<std::uint8_t*>(g_saveBase + kPartyTableOff + 4 * world);
    const bool inFirst = party[1] == kSlotPlayable;
    const bool inSecond = party[2] == kSlotPlayable;
    if (party[0] != kSlotPlayable || inFirst == inSecond) return;
    const int slot = inFirst ? 1 : 2;
    const std::uint8_t bench = party[3];
    const std::uint8_t restored = DisplacedMember(party[3 - slot], bench);
    LogLine("puppet: world 0x%02X party entry %02X %02X %02X %02X has a Sora copy from a save made during co-op; "
        "repaired: active %d is %s again%s", world, party[0], party[1], party[2], party[3], slot,
        restored == kSlotDonald ? "Donald" : "Goofy", bench == restored ? ", off the bench" : "");
    party[slot] = restored;
    if (bench == restored) party[3] = kSlotEmpty;
}

// Whether the peer's pose should drive the copy now. `held` says a script holds the copy (IsCopyScriptHeld): the
// peer's Sora is then grabbed on their side too (grab_sync.cpp), and an attached actor reports (0, 0, 0), which
// must not be read as a level load.
bool ShouldDriveCopy(bool held) {
    const bool stale = g_puppetFrame - g_peerPoseFrame > kStaleAfterFrames;
    if (stale || !g_peerPose.hasActor) return false;
    const bool atOrigin = g_peerPose.pos[0] == 0.0f && g_peerPose.pos[1] == 0.0f && g_peerPose.pos[2] == 0.0f;
    if (atOrigin && !held) return false;  // the peer is mid-load
    const volatile std::uint8_t* const where = reinterpret_cast<const volatile std::uint8_t*>(GameBase() + kNow);
    const std::uint8_t world = where[0];
    const std::uint8_t room = where[1];
    if (world == 0xFF) return false;
    return g_peerPose.world == world && g_peerPose.room == room;
}

// Lets go of the driven actor: its no-collide bit goes back to the value noted when driving began, and the driver's
// bookkeeping is reset.
void ReleaseCopyHold() {
    if (g_drivenActor != 0 && g_collisionStashed) {
        const bool wasNoCollide = g_stashedNoCollide;
        __try {
            std::uint8_t& bits = *reinterpret_cast<std::uint8_t*>(g_drivenActor + kActorCollisionOff);
            const std::uint8_t current = bits;
            bits = static_cast<std::uint8_t>(wasNoCollide ? (current | kNoCollideBit) : (current & ~kNoCollideBit));
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            // the actor's memory is gone: nothing to restore
        }
    }
    g_collisionStashed = false;
    g_prevMotion = -1;
    g_drivenActor = 0;
}

// Asks the game whether the actor's motion set contains `motion`. The game function's bytes are verified on the
// first call; on a build that does not match, the answer is always "no".
bool ActorHasMotion(std::uintptr_t actor, int motion) {
    static const bool signatureOk = kh2coop::ExeCodeIs(kFindMotion, kSigFindMotion, sizeof(kSigFindMotion));
    if (!signatureOk || motion < 0) return false;
    // exe+0x3C7C50 reads the actor's sets through exe+0x40D7A0 (-> BarFind); a held copy's name the old files. Its motion
    // sets are dropped by the hold anyway (OnMotionChainSet), so "has it" costs nothing.
    if (FormSkinReadSkipped(actor, "ActorHasMotion",
                            static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - GameBase())))
        return true;
    using FindMotionFn = int(__fastcall*)(std::uintptr_t, int);
    const auto findMotion = reinterpret_cast<FindMotionFn>(GameBase() + kFindMotion);
    return findMotion(actor + kActorMotionCtrlOff, motion) >= 0;
}

// The motion the copy should show for a pose: the pose's own, unless it cannot be played here (and then idle, or
// falling when the peer is airborne).
std::uint32_t MotionToShow(std::uintptr_t actor, const PeerPose& pose) {
    const std::uint32_t asked = pose.motion;
    // Item use (motion 9) crashed a Sora clone until the item trigger is blocked on the copy (OnItemTrigger).
    bool usable = asked != 9 || g_itemTrigHooked;
    // Ids above 200 may be missing from this PC's Sora set (the rescue motions 252 and 253, for one).
    if (usable && asked > 200) usable = ActorHasMotion(actor, static_cast<int>(asked));
    // A motion from a Limit's or reaction command's file means something else in Sora's set (252/253 would be our
    // lying down and getting up), so a pose from another file shows idle or falling instead.
    if (pose.otherBank) usable = false;
    std::uint32_t shown = asked;
    if (!usable) shown = pose.airborne ? kMotFall : kMotIdle;
    if (g_debugMotion >= 0) shown = static_cast<std::uint32_t>(g_debugMotion);
    return shown;
}

// Sets a motion on an actor through the game's SetMotion; g_ownSetMotionBusy lets our own call past the motion block.
void PlayMotion(std::uintptr_t actor, int motion, float blend = 0.0f) {
    g_ownSetMotionBusy = true;
    g_origSetMotion(reinterpret_cast<void*>(actor + kActorMotionCtrlOff), motion, blend, 0.0f);  // (blend, start): SetMotionFn
    g_ownSetMotionBusy = false;
}

// ---- The copy's clock (copy_clock.hpp) ----
// A copy plays the owner's motion id through SetMotion with start frame 0, so its clip starts "now" here: out of step after
// a room entry, a look change, or when the owner plays the same id twice (nothing restarts it). The owner's clock rides in
// the pose (PeerPose::motionTime); SetMotion's 4th argument is the start frame (see SetMotionFn), so the clip starts at the
// owner's frame. Only on a motion-id change or an id-restart; never a continuous seek (no trigger replays).
// KH2COOP_COPY_CLOCK=0 turns it off.
copy_clock::ClockState g_copyClock;
copy_clock::ClockState g_partyClock[kPartyPlayerCount];
int g_copyClockOn = -1;       // KH2COOP_COPY_CLOCK (default 1)
int g_copyClockWeapons = -1;  // KH2COOP_COPY_CLOCK_WEAPONS (default 0: starts the weapons' controllers at the same frame; untested)
int g_copyClockLoopFix = -1;  // KH2COOP_COPY_CLOCK_LOOPFIX (default 1): a same-id clock drop that is a loop wrap is not a restart (batch 3)
int g_copySeek = -1;          // KH2COOP_COPY_SEEK (default 1; 0 = no in-loop catch-up)
int g_copySeekWeapons = -1;   // KH2COOP_COPY_SEEK_WEAPONS (default 1): a catch-up seek also starts the weapons at that frame
copy_clock::SeekCfg g_seekCfg;  // KH2COOP_COPY_SEEK_MIN sets minLag (default 8)
bool g_lastWasSeek = false;   // set by CopyMotionDue when its True return is a catch-up seek (read by AfterCopyMotion)
bool g_lastWasHeld = false;   // the same for a clip that ended before its owner's (read by PlayMotionAt)
int g_copyAheadLog = -1;      // KH2COOP_COPY_AHEAD_LOG (default 1): diagnostics only, never changes a clock
int g_copyAheadFar = 1;       // KH2COOP_COPY_AHEAD_FAR (default 1): a copy 60+ frames ahead of a young owner clip for 150 ms is restarted
int g_copyWrapCheck = 1;      // KH2COOP_COPY_WRAP_CHECK (default 1): a one-shot the owner replays under the same id is restarted when the copy is stuck at its end
int g_hitStormLog = 1;        // KH2COOP_HIT_STORM_LOG (default 1): log-only line when a copy is hit 30+ times a second for 3+ seconds
int g_copyBlend = -1;         // KH2COOP_COPY_BLEND (default 1): a clip the owner has not begun yet (cross-fade) starts after the same cross-fade here
constexpr std::uintptr_t kActorBlendOff = 0x1A0;  // float, the running SetMotion cross-fade length (the clock +0x19C is then a counter)
constexpr std::uintptr_t kActorParkedOff = 0x1A4;  // float, the clip frame the cross-fade ends on
struct StartNote {            // the last start of a copy's clip: the first clock read after it says whether the +6 appears at once
    std::uintptr_t actor = 0;
    int motion = -1;
    float start = 0.0f;
    std::uint64_t at = 0;
    bool checked = true;
};
StartNote g_startNotes[8];
unsigned g_aheadSeen = 0, g_aheadNotes = 0;
struct ClockStats {
    unsigned started = 0, restarted = 0, fallback = 0, faults = 0, weapons = 0, loopWraps = 0;
    unsigned blended = 0, blendTaken = 0, blendRefused = 0, midBlendSkips = 0;  // starts with a cross-fade, taken / refused by the game, comparisons skipped mid-blend
    unsigned aheadFarRestarts = 0;  // restarts of a copy far ahead of a young owner clip
    unsigned oneShotRestarts = 0;  // restarts by the post-wrap watch (a one-shot replayed under the same id)
    unsigned seeked = 0, seekFar = 0, seekFail = 0;  // in-loop catch-up seeks, lags beyond the limit, seeks that did not take
    unsigned stallCredits = 0, stallSeeks = 0;       // gaps between two evaluations of a copy that opened a credit, seeks done at the lowered limit
    unsigned driftSeeks = 0;                         // seeks done at the lowered limit because the copy's lag had GROWN (lost frames)
    float driftFramesLost = 0.0f;                    // the lost frames those seeks took back
    unsigned refused[9] = {};  // by copy_clock::Gate
};
ClockStats g_clockStats;
std::uint64_t g_clockSummaryAt = 0;

// Log only: hits per second on each copy (slot 0 = the canonical copy, 1.. = party copy of player N-1).
copy_clock::HitStorm g_hitStorm[9];
unsigned g_stormLines = 0;

// Log lines only, never the hits: a hit storm would write several lines per hit. Each of these lines passes
// KH2COOP_HIT_LOG_RATE times a second (default 10; 0 = every line); the first line of the next second says how many
// were left out.
hit_storm::LogGate g_gateCopyBlocked, g_gateCopyCompare, g_gatePeerVoided;
// Diagnostics: who hit a copy last (set by TraceHitComparison, read by the storm's first line): the boss's model, its
// motion, kind.
char g_lastCopyHitBy[33] = "?";
int g_lastCopyHitMotion = -1, g_lastCopyHitKind = -1;
float g_lastCopyHitClock = -1.0f, g_lastCopyHitDist = -1.0f;  // the attacker's motion clock (+0x19C) and its distance to the copy

// Log only: per tracked copy, one line for each second with 30+ hits on it that names the ATTACKER (motion, clock span,
// attack record bytes) and the distance, so a hit window that never ends can be told from a real multi-hit attack.
// KH2COOP_STORM_ORIGIN_LOG=0 turns it off.
int g_stormOriginLog = 1;
storm_origin::Tally g_originTally[9];
storm_origin::OwnerGate g_ownerGate;
unsigned g_originLines = 0;
void LogOriginSummary(int slot, const storm_origin::Summary& s) {
    if (g_originLines++ >= 300) return;
    LogLine("puppet: hit storm second on the copy (slot %d): %u hits, attacker %.32s motion %d (changed %u times), clock %.1f -> %.1f "
            "(span %.1f), attack record +0x13 %u +0x14 %u, distance %.0f..%.0f, victim motion %d, kind %d: %s (log only)",
            slot, s.hits, g_lastCopyHitBy, s.attackerMotion, s.motionChanges, s.clockFirst, s.clockLast, s.clockMax - s.clockMin,
            static_cast<unsigned>(s.attackRec13), static_cast<unsigned>(s.attackRec14), s.distMin, s.distMax, s.victimMotion, s.kind,
            storm_origin::VerdictText(storm_origin::Judge(s)));
}
int g_hitLogRate = -1;
bool HitLogPass(hit_storm::LogGate& gate, const char* what) {
    if (g_hitLogRate < 0) g_hitLogRate = SettingInt("KH2COOP_HIT_LOG_RATE", 10) < 0 ? 0 : SettingInt("KH2COOP_HIT_LOG_RATE", 10);
    unsigned lostBefore = 0;
    const bool pass = hit_storm::LogGateNote(gate, GetTickCount64(), static_cast<unsigned>(g_hitLogRate), lostBefore);
    if (lostBefore)
        LogLine("puppet: %u '%s' lines of the last second left out by the log limit (KH2COOP_HIT_LOG_RATE %d; every hit is still handled "
                "and forwarded as before)", lostBefore, what, g_hitLogRate);
    return pass;
}
void LogStormEnd(int slot, const copy_clock::HitStorm& h) {
    if (g_stormLines++ < 40)
        LogLine("puppet: hit storm on the copy (slot %d) ENDED: %u hits in all, last window %u", slot, h.total, h.lastWindow);
}

void ClockSummary(bool force) {
    const std::uint64_t now = GetTickCount64();
    if (!force && now - g_clockSummaryAt < 10000) return;
    g_clockSummaryAt = now;
    if (g_stormOriginLog == 1)
        for (int slot = 0; slot < 9; ++slot) {
            storm_origin::Summary closed;
            if (storm_origin::TallyPoll(g_originTally[slot], now, closed)) LogOriginSummary(slot, closed);
        }
    const ClockStats& s = g_clockStats;
    LogLine("puppet: copy clock: %u started at the owner's frame, %u restarted, refused (own %u, body %u, bank %u, no motion %u, held %u, "
            "mirror %u, knocked down %u, form swap %u), fallback motion %u, faults %u, weapon starts %u, loop wraps left alone %u, "
            "catch-up seeks %u (far %u, not taken %u), young clips seen AHEAD of the owner %u, cross-fade starts %u (taken %u, refused %u), "
            "mid-blend comparisons skipped %u (KH2COOP_COPY_BLEND %s), one-shot replays restarted %u (KH2COOP_COPY_WRAP_CHECK %s), "
            "stall credits opened %u, stall-credit seeks %u (KH2COOP_COPY_SEEK_STALL %s, from %.0f frames), "
            "far-ahead restarts %u (KH2COOP_COPY_AHEAD_FAR %s), "
            "lag-growth seeks %u taking back %.0f frames (KH2COOP_COPY_SEEK_DRIFT %s, from %.0f frames grown by %.1f)",
            s.started, s.restarted, s.refused[1], s.refused[2], s.refused[3], s.refused[4], s.refused[5], s.refused[6], s.refused[7],
            s.refused[8], s.fallback, s.faults, s.weapons, s.loopWraps, s.seeked, s.seekFar, s.seekFail, g_aheadSeen, s.blended, s.blendTaken, s.blendRefused, s.midBlendSkips,
            g_copyBlend == 0 ? "off" : "on", s.oneShotRestarts, g_copyWrapCheck ? "on" : "off",
            s.stallCredits, s.stallSeeks, g_seekCfg.stall ? "on" : "off", g_seekCfg.stallMinLag, s.aheadFarRestarts, g_copyAheadFar ? "on" : "off",
            s.driftSeeks, s.driftFramesLost, g_seekCfg.drift ? "on" : "off", g_seekCfg.driftMinLag, g_seekCfg.driftRise);
    if (g_hitStormLog == 1)
        for (int i = 0; i < 9; ++i)
            if (copy_clock::StormPoll(g_hitStorm[i], now) == copy_clock::StormEvent::Ended) LogStormEnd(i, g_hitStorm[i]);
}

// The object id of the copy's body (the peer's pose carries its own in PeerPose::body).
std::uint32_t BodyObjectId(std::uintptr_t actor) {
    __try {
        const auto row = *reinterpret_cast<const volatile std::uintptr_t*>(actor + 0x918);
        return IsObjectEntry(row) ? static_cast<std::uint16_t>(*reinterpret_cast<const volatile std::uint32_t*>(row)) : 0u;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// The lights of the moments a clip that starts at `to` leaves out (copy_clock::SkippedLight), started as the game's own walk
// over the clip's one-shot list (exe+0x40E960) does.
void StartSkippedLights(std::uintptr_t actor, float from, float to) {
    const std::uintptr_t controller = actor + kActorMotionCtrlOff;
    const auto list = *reinterpret_cast<const volatile std::uintptr_t*>(controller + 0x20);
    if (list < 0x10000) return;
    const unsigned count = *reinterpret_cast<const std::uint8_t*>(list + 1);
    std::uintptr_t at = list + *reinterpret_cast<const std::uint16_t*>(list + 2);
    for (unsigned i = 0; i < count; ++i) {
        const float frame = *reinterpret_cast<const std::uint16_t*>(at);
        if (copy_clock::SkippedLight(*reinterpret_cast<const std::uint8_t*>(at + 2), frame, from, to))
            reinterpret_cast<void(__fastcall*)(std::uintptr_t, std::uintptr_t)>(GameBase() + ::kh2coop::offsets::kMotionMoment)(at, controller);
        at += 4 + 2 * static_cast<std::uintptr_t>(*reinterpret_cast<const std::uint8_t*>(at + 3));
    }
}

// The same SetMotion as PlayMotion, with the clip's start frame (and an optional crossfade), through a fault guard.
bool PlayMotionAt(std::uintptr_t actor, int motion, float start, float blend = 0.0f) {
    bool ok = true;
    std::uint32_t fighting = 0;
    g_ownSetMotionBusy = true;
    __try {
        const float had = *reinterpret_cast<const volatile float*>(actor + 0x19C);
        const bool ahead = *reinterpret_cast<const volatile int*>(actor + 0x180) == motion && had < start;
        auto& bits = *reinterpret_cast<volatile std::uint32_t*>(actor + 0x120);
        if (g_lastWasHeld && motion == copy_clock::kStanceMotion) fighting = bits & 0x100000u;
        if (fighting) bits = bits & ~fighting;
        g_origSetMotion(reinterpret_cast<void*>(actor + kActorMotionCtrlOff), motion, blend, start);
        if (fighting) bits = bits | fighting;
        fighting = 0;
        if (start > 0.0f && blend <= 0.0f && *reinterpret_cast<const volatile int*>(actor + 0x180) == motion)
            StartSkippedLights(actor, ahead ? had : -1.0f, start);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
        static unsigned logs = 0;
        ++g_clockStats.faults;
        if (logs++ < 10) LogLine("puppet: SetMotion(%d, start %.0f) faulted on the copy", motion, start);
    }
    if (fighting) {  // the fault came before it was put back
        __try {
            *reinterpret_cast<volatile std::uint32_t*>(actor + 0x120) |= fighting;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    g_ownSetMotionBusy = false;
    return ok;
}

// Optional (KH2COOP_COPY_CLOCK_WEAPONS=1): the weapon actors in the body's weapon slots start the same clip at the same frame,
// only when their motion set holds it.
void StartWeaponsAt(std::uintptr_t actor, int motion, float start, float blend = 0.0f) {
    for (int slot = 0; slot < 2; ++slot) {
        __try {
            const auto weapon = *reinterpret_cast<const volatile std::uintptr_t*>(actor + 0xD60 + 8 * static_cast<std::uintptr_t>(slot));
            if (weapon < 0x10000 || *reinterpret_cast<const volatile int*>(weapon + 0x180) < 0 || !ActorHasMotion(weapon, motion)) continue;
            g_ownSetMotionBusy = true;
            g_origSetMotion(reinterpret_cast<void*>(weapon + kActorMotionCtrlOff), motion, blend, start);
            ++g_clockStats.weapons;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            ++g_clockStats.faults;
        }
        g_ownSetMotionBusy = false;
    }
}

// The facts the game picks a motion's variant from (+0x6C8, +0x120, weapon 0 drawn: its +0x124 bit 0x400 clear).
void LogHeldClip(std::uintptr_t actor, int motion, float copyFrame, float ownerTime, float start) {
    std::uint32_t flags6C8 = 0, flags120 = 0;
    int weaponDrawn = -1;  // -1: no weapon
    __try {
        flags6C8 = *reinterpret_cast<const volatile std::uint32_t*>(actor + 0x6C8);
        flags120 = *reinterpret_cast<const volatile std::uint32_t*>(actor + 0x120);
        const auto weapon = *reinterpret_cast<const volatile std::uintptr_t*>(actor + 0xD60);
        if (weapon > 0x10000) weaponDrawn = (*reinterpret_cast<const volatile std::uint32_t*>(weapon + 0x124) & 0x400) == 0 ? 1 : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ++g_clockStats.faults;
    }
    LogLine("puppet: copy clip held: motion %d stands at %.1f, owner at %.1f, played again from %.1f (+0x6C8 %08X, +0x120 %08X, weapon drawn %d)",
            motion, copyFrame, ownerTime, start, flags6C8, flags120, weaponDrawn);
}

// Shared by both copy drivers (canonical copy and party copies). `must` = SetMotion has to run anyway (a new id, or the
// copy plays no motion). Returns whether to call it now; `start` = the frame to start the clip at (0 = as before).
// Callers have already returned for a script hold and for MoveEchoKeeps, so those gate inputs are false here. A copy that
// plays no motion on a REPEATED set is not given a start frame (its clip never ran); a first set (born copy) is.
bool CopyMotionDue(std::uintptr_t actor, const PeerPose& pose, int motion, bool must, bool repeatOnNoMotion,
                   copy_clock::ClockState& st, float& start, float& blend) {
    start = 0.0f;
    blend = 0.0f;
    g_lastWasSeek = false;
    g_lastWasHeld = false;
    if (g_copyClockOn < 0) {
        g_copyClockOn = SettingInt("KH2COOP_COPY_CLOCK", 1) == 1 ? 1 : 0;
        g_copyClockWeapons = SettingInt("KH2COOP_COPY_CLOCK_WEAPONS", 0) == 1 ? 1 : 0;
        g_copyClockLoopFix = SettingInt("KH2COOP_COPY_CLOCK_LOOPFIX", 1) == 1 ? 1 : 0;
        g_copySeek = SettingInt("KH2COOP_COPY_SEEK", 1) == 1 ? 1 : 0;
        g_copySeekWeapons = SettingInt("KH2COOP_COPY_SEEK_WEAPONS", 1) == 1 ? 1 : 0;
        g_copyAheadLog = SettingInt("KH2COOP_COPY_AHEAD_LOG", 1) != 0 ? 1 : 0;
        g_copyBlend = SettingInt("KH2COOP_COPY_BLEND", 1) == 0 ? 0 : 1;
        g_copyWrapCheck = SettingInt("KH2COOP_COPY_WRAP_CHECK", 1) == 0 ? 0 : 1;
        g_copyAheadFar = SettingInt("KH2COOP_COPY_AHEAD_FAR", 1) == 0 ? 0 : 1;
        LogLine("puppet: copy far-ahead restart %s (KH2COOP_COPY_AHEAD_FAR): a copy %.0f+ frames ahead of an owner clip under %.0f frames old for %llu ms plays it again at the owner's frame",
                g_copyAheadFar ? "on" : "off", copy_clock::kAheadFarGap, copy_clock::kAheadFarYoung, static_cast<unsigned long long>(copy_clock::kAheadFarHoldMs));
        g_hitStormLog = SettingInt("KH2COOP_HIT_STORM_LOG", 1) == 0 ? 0 : 1;
        g_stormOriginLog = SettingInt("KH2COOP_STORM_ORIGIN_LOG", 1) == 0 ? 0 : 1;
        LogLine("puppet: hit storm origin log %s (KH2COOP_STORM_ORIGIN_LOG)", g_stormOriginLog ? "on" : "off");
        LogLine("puppet: one-shot replay watch %s (KH2COOP_COPY_WRAP_CHECK), hit storm log %s (KH2COOP_HIT_STORM_LOG)",
                g_copyWrapCheck ? "on" : "off", g_hitStormLog ? "on" : "off");
        LogLine("puppet: copy cross-fade timeline %s (KH2COOP_COPY_BLEND)", g_copyBlend ? "on" : "off");
        g_seekCfg.minLag = static_cast<float>(SettingInt("KH2COOP_COPY_SEEK_MIN", 8) < 3 ? 3 : SettingInt("KH2COOP_COPY_SEEK_MIN", 8));
        LogLine("puppet: copy clock catch-up seek %s (KH2COOP_COPY_SEEK), from %.0f frames (KH2COOP_COPY_SEEK_MIN), weapons %s", g_copySeek ? "on" : "off",
                g_seekCfg.minLag, g_copySeekWeapons ? "on" : "off");
        // After a gap between two evaluations of a copy (a hold of this game) the limit is lower for 1.5 s.
        g_seekCfg.stall = SettingInt("KH2COOP_COPY_SEEK_STALL", 1) == 1;
        g_seekCfg.stallMinLag = static_cast<float>(SettingInt("KH2COOP_COPY_SEEK_STALL_MIN", 4) < 3 ? 3 : SettingInt("KH2COOP_COPY_SEEK_STALL_MIN", 4));
        LogLine("puppet: copy clock stall credit %s (KH2COOP_COPY_SEEK_STALL): after a gap of %u ms or %.1f x the copy's normal frame gap the seek limit is %.0f frames for %llu ms (KH2COOP_COPY_SEEK_STALL_MIN)",
                g_seekCfg.stall ? "on" : "off", g_seekCfg.stallGapMs, g_seekCfg.stallGapRel, g_seekCfg.stallMinLag,
                static_cast<unsigned long long>(g_seekCfg.stallCreditMs));
        // A slip of 3-7 frames (a pause of the party copies' update that no credit sees) is taken back once the lag has GROWN.
        g_seekCfg.drift = SettingInt("KH2COOP_COPY_SEEK_DRIFT", 1) == 1;
        g_seekCfg.driftMinLag = static_cast<float>(SettingInt("KH2COOP_COPY_SEEK_DRIFT_MIN", 3) < 3 ? 3 : SettingInt("KH2COOP_COPY_SEEK_DRIFT_MIN", 3));
        LogLine("puppet: copy clock lag-growth seek %s (KH2COOP_COPY_SEEK_DRIFT): once a copy's lag has grown by %.1f frames since its lowest lag of the clip, the seek limit is %.0f frames, one seek per %llu ms (KH2COOP_COPY_SEEK_DRIFT_MIN)",
                g_seekCfg.drift ? "on" : "off", g_seekCfg.driftRise, g_seekCfg.driftMinLag,
                static_cast<unsigned long long>(g_seekCfg.driftCooldownMs));
        LogLine("puppet: copy clock %s (KH2COOP_COPY_CLOCK), weapons %s, loop wraps %s (KH2COOP_COPY_CLOCK_LOOPFIX)", g_copyClockOn ? "on" : "off",
                g_copyClockWeapons ? "on" : "off", g_copyClockLoopFix ? "left to the clip" : "restarted (old rule)");
    }
    if (!g_copyClockOn) return must;
    const bool own = actor == OurSoraActor();
    const std::uint32_t id = BodyObjectId(actor);
    const bool knocked = KnockDownBlocksMotion(actor);
    const bool formPending = FormSkinActorPending(actor);
    const copy_clock::Gate gate = copy_clock::GateReason(id != 0 && id == pose.body, pose.otherBank, repeatOnNoMotion, false, false,
                                                         knocked, formPending, own);
    if (gate != copy_clock::Gate::Ok) {
        ++g_clockStats.refused[static_cast<int>(gate)];
        st = copy_clock::ClockState{};
        return must;
    }
    if (motion != static_cast<int>(pose.motion)) {  // a fallback (idle, fall) or a debug motion: the owner's frame is not its frame
        ++g_clockStats.fallback;
        st = copy_clock::ClockState{};
        return must;
    }
    // The owner's clip timeline (negative while its SetMotion cross-fade runs). With the switch off a negative value is 0.
    const float ownerTime = (g_copyBlend == 1 || pose.motionTime >= 0.0f) ? pose.motionTime : 0.0f;
    copy_clock::Act act = g_copyClockLoopFix ? copy_clock::DecideLoopAware(st, motion, ownerTime)
                                                   : copy_clock::Decide(st, motion, ownerTime);
    if (act == copy_clock::Act::Wrap) ++g_clockStats.loopWraps;  // the clip loops by itself: nothing to do (only counted)
    if (!must && act != copy_clock::Act::Restart) {
        // A one-shot (motion 154: ~120 frames) that the owner replays under the same id looks like a loop wrap at the drop; the
        // copy then freezes at its last frame. Watch the copy's own frame AFTER the wrap: stuck and far ahead of the owner =
        // restart it.
        float watchFrame = -1.0f, watchBlend = 0.0f, watchEnd = 0.0f;
        int watchPlaying = -1;
        __try {
            watchFrame = *reinterpret_cast<const volatile float*>(actor + 0x19C);
            watchPlaying = *reinterpret_cast<const volatile int*>(actor + 0x180);
            watchBlend = *reinterpret_cast<const volatile float*>(actor + kActorBlendOff);
            watchEnd = *reinterpret_cast<const volatile float*>(actor + 0x198);  // the clip's last frame
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            ++g_clockStats.faults;
        }
        if (watchPlaying == motion && !copy_clock::MidBlend(watchBlend) && g_copyWrapCheck == 1 &&
            copy_clock::OneShotEnded(st, motion, watchFrame, ownerTime, GetTickCount64())) {
            act = copy_clock::Act::Restart;
            ++g_clockStats.oneShotRestarts;
            static unsigned oneShotLogs = 0;
            if (oneShotLogs++ < 40)
                LogLine("puppet: copy clock: motion %d one-shot ended, owner replays it: restart at %.1f (copy stuck at %.1f, body %X)",
                        motion, copy_clock::StartFrame(ownerTime), watchFrame, id);
        }
        // The replay may not be over for the copy yet, leaving it far ahead of the owner.
        if (act != copy_clock::Act::Restart && g_copyAheadFar == 1 && watchPlaying == motion && !copy_clock::MidBlend(watchBlend) &&
            copy_clock::AheadFarYoung(st, motion, watchFrame, ownerTime, GetTickCount64())) {
            act = copy_clock::Act::Restart;
            ++g_clockStats.aheadFarRestarts;
            static unsigned aheadFarLogs = 0;
            if (aheadFarLogs++ < 40 || aheadFarLogs % 50 == 0)
                LogLine("puppet: copy clock: motion %d copy is %.1f frames AHEAD of a young owner clip (copy %.1f, owner %.1f): restart at %.1f (body %X)",
                        motion, watchFrame - ownerTime, watchFrame, ownerTime, copy_clock::StartFrame(ownerTime), id);
        }
        if (act != copy_clock::Act::Restart && watchPlaying == motion && !copy_clock::MidBlend(watchBlend) &&
            copy_clock::ClipHeld(st, motion, watchFrame, ownerTime, GetTickCount64(), watchEnd > 0.0f && watchFrame >= watchEnd - copy_clock::kHeldSame)) {
            static unsigned heldLogs = 0;
            g_lastWasHeld = true;
            start = copy_clock::HeldStart(st, ownerTime);  // blend stays 0
            if (heldLogs++ < 40) LogHeldClip(actor, motion, watchFrame, ownerTime, start);
            return true;
        }
    }
    if (!must && act != copy_clock::Act::Restart) {
        // Same id, same loop, but the copy's clip clock fell behind (a hold of this game stopped its update).
        // First note this evaluation (before every idle / mid-blend / switch return below): a gap since the previous one = a hold.
        if (copy_clock::NoteEvaluation(st, GetTickCount64(), g_seekCfg)) ++g_clockStats.stallCredits;
        if (g_copySeek != 1) return false;
        if (act == copy_clock::Act::Wrap) st.lagCount = 0;
        float copyFrame = -1.0f, copyBlend = 0.0f;
        int playing = -1;
        __try {
            copyFrame = *reinterpret_cast<const volatile float*>(actor + 0x19C);
            playing = *reinterpret_cast<const volatile int*>(actor + 0x180);
            copyBlend = *reinterpret_cast<const volatile float*>(actor + kActorBlendOff);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            ++g_clockStats.faults;
            return false;
        }
        if (playing != motion) return false;  // the clip ended or another one plays: never seek it
        if (copy_clock::MidBlend(copyBlend)) {  // the copy's clock is a cross-fade counter (2..blend), not a clip frame
            ++g_clockStats.midBlendSkips;
            st.lagCount = 0;
            return false;
        }
        if (copy_clock::OwnerLies(st, motion, copyFrame, ownerTime, GetTickCount64())) {
            __try {
                *reinterpret_cast<volatile float*>(actor + 0x19C) = ownerTime;
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                ++g_clockStats.faults;
            }
            static unsigned lieLogs = 0;
            if (lieLogs++ < 10)
                LogLine("puppet: copy clock: motion %d is held at %.1f as in the owner's game: they are knocked out (copy was at %.1f, body %X)",
                        motion, ownerTime, copyFrame, id);
            return false;
        }
        if (g_copyAheadLog == 1) {
            // Diagnostics only: the first read after our start, and a young clip that runs ahead of the owner's frame.
            for (StartNote& n : g_startNotes) {
                if (n.actor != actor || n.checked) continue;
                n.checked = true;
                static unsigned firstLogs = 0;
                if (n.motion == motion && firstLogs++ < 40)
                    LogLine("puppet: copy clock: first read of motion %d after our start at %.1f: copy %.1f, owner %.1f, %llu ms later "
                            "(copy minus owner %.1f)", motion, n.start, copyFrame, ownerTime,
                            static_cast<unsigned long long>(GetTickCount64() - n.at), copyFrame - ownerTime);
            }
            const float ahead = copy_clock::AheadBy(copyFrame, ownerTime, motion);
            if (ahead > 0.0f) {
                ++g_aheadSeen;
                if (g_aheadNotes < 40 && (g_aheadSeen & 15u) == 1u) {
                    ++g_aheadNotes;
                    LogLine("puppet: copy clock: motion %d is %.1f frames AHEAD of the owner (copy %.1f, owner %.1f, body %X); "
                            "diagnostic only, left alone", motion, ahead, copyFrame, ownerTime, id);
                }
            }
        }
        const unsigned failBefore = st.seekFail;
        const float creditFramesBefore = st.creditFrames;
        float target = 0.0f;
        const copy_clock::Seek seek = copy_clock::SeekDue(st, motion, copyFrame, ownerTime, GetTickCount64(), target, g_seekCfg);
        if (st.seekFail > failBefore) {
            ++g_clockStats.seekFail;
            static unsigned failLogs = 0;
            if (failLogs++ < 30)
                LogLine("puppet: copy clock: the seek of motion %d did not take (copy at %.1f, owner at %.1f), backing off", motion, copyFrame,
                        ownerTime);
        }
        if (seek == copy_clock::Seek::Far) {
            ++g_clockStats.seekFar;
            static unsigned farLogs = 0;
            if (farLogs++ < 30)
                LogLine("puppet: copy clock: motion %d is %.0f frames behind the owner (copy %.1f, owner %.1f): too far, left alone", motion,
                        ownerTime - copyFrame, copyFrame, ownerTime);
            return false;
        }
        if (seek != copy_clock::Seek::Go) return false;
        start = target;
        g_lastWasSeek = true;
        ++g_clockStats.seeked;
        static unsigned seekLogs = 0;
        if (seekLogs++ < 30)
            LogLine("puppet: copy clock: motion %d seeks %.1f -> %.1f (%.1f behind, body %X)", motion, copyFrame, target, target - copyFrame, id);
        if (st.lastGoStall) {
            ++g_clockStats.stallSeeks;
            static unsigned stallLogs = 0;
            if (stallLogs++ < 40 || stallLogs % 50 == 0)
                LogLine("puppet: copy clock: motion %d seeks %.1f -> %.1f after a stall credit (%.1f behind, the gaps explain %.1f frames, body %X)",
                        motion, copyFrame, target, target - copyFrame, creditFramesBefore, id);
        }
        if (st.lastGoDrift) {  // lost frames (the lag grew since the clip's lowest lag) that no gap credit explains
            ++g_clockStats.driftSeeks;
            const float grown = (target - copyFrame) - st.lagMin;  // SeekDue only ever lowers lagMin, and it did not on a growth
            g_clockStats.driftFramesLost += grown > 0.0f ? grown : 0.0f;
            static unsigned driftLogs = 0;
            if (driftLogs++ < 40 || driftLogs % 50 == 0)
                LogLine("puppet: copy clock: motion %d seeks %.1f -> %.1f after lost frames (%.1f behind, the lag grew %.1f since its lowest %.1f; "
                        "the copy's update paused or ran slow, body %X)",
                        motion, copyFrame, target, target - copyFrame, grown, st.lagMin, id);
        }
        return true;
    }
    start = copy_clock::StartFrame(ownerTime);
    if (g_copyBlend == 1) {  // the owner's clip has not begun yet: the copy cross-fades for as long, then its clip starts at 0
        blend = copy_clock::ReceiverBlend(ownerTime);
        if (blend > 0.0f) {
            ++g_clockStats.blended;
            static unsigned blendLogs = 0;
            if (motion != copy_clock::kIdleMotion && (blendLogs++ < 30 || blendLogs % 200 == 0))
                LogLine("puppet: copy clock: motion %d %s with a %.1f-frame cross-fade: the owner's clip begins in %.1f frames (body %X)",
                        motion, must ? "starts" : "restarts", blend, -ownerTime, id);
        }
    }
    unsigned& counter = must ? g_clockStats.started : g_clockStats.restarted;
    ++counter;
    // only the first 30 lines per game, and not the idle clip's (run5: idle took all 30 lines, nothing else was ever logged)
    static unsigned logged = 0;
    if (motion != copy_clock::kIdleMotion && logged++ < 30)
        LogLine("puppet: copy clock: motion %d %s at frame %.1f (body %X)", motion, must ? "starts" : "restarts", start, id);
    if (g_copyAheadLog == 1 && motion != copy_clock::kIdleMotion) {  // remember this start for the first-read line (one slot per copy)
        StartNote* slot = nullptr;
        for (StartNote& n : g_startNotes)
            if (n.actor == actor) slot = &n;
        for (StartNote& n : g_startNotes)
            if (!slot && n.actor == 0) slot = &n;
        if (!slot) slot = &g_startNotes[(actor >> 4) & 7];
        *slot = StartNote{actor, motion, start, GetTickCount64(), false};
    }
    return true;
}

void AfterCopyMotion(std::uintptr_t actor, int motion, float start, float blend = 0.0f) {
    if ((start > 0.0f || blend > 0.0f) && (g_copyClockWeapons == 1 || (g_lastWasSeek && g_copySeekWeapons == 1))) StartWeaponsAt(actor, motion, start, blend);
    if (blend > 0.0f) {  // did the game take the cross-fade? (SetMotion ignores a blend below its threshold or without the controller's bit)
        float now = 0.0f;
        __try {
            now = *reinterpret_cast<const volatile float*>(actor + kActorBlendOff);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            ++g_clockStats.faults;
        }
        if (now > 0.0f) {
            ++g_clockStats.blendTaken;
        } else {
            ++g_clockStats.blendRefused;  // the clip plays at once: this copy leads by the cross-fade, as before this fix
            static unsigned refusedLogs = 0;
            if (refusedLogs++ < 20)
                LogLine("puppet: copy clock: motion %d: the game ignored the %.1f-frame cross-fade (actor+0x1A0 reads %.1f): the copy plays at once",
                        motion, blend, now);
        }
    }
    g_lastWasSeek = false;
    ClockSummary(false);
}

// The motion the actor plays now (+0x180; idle when unreadable). Below 0 it plays none: it shows the bind pose (a T-pose,
// its Keyblade not drawn) and what was last played on it is gone, so the same motion must be set again.
int PlayingMotion(std::uintptr_t actor) {
    __try {
        return *reinterpret_cast<const volatile int*>(actor + 0x180);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return static_cast<int>(kMotIdle);
    }
}

// Plays a player's pose motion on their copy, but only when it differs from the one last played, or the copy plays none
// or the stance instead of idle. While the pose shows a Limit, a reaction command or a spell cast, the motion their game
// sent (motion_mirror.cpp) keeps playing; when it ends, the pose's own motion is set again.
void DriveMotionFor(std::uintptr_t actor, const PeerPose& pose, int& lastMotion, copy_clock::StanceState& stanceState,
                    copy_clock::ClockState& clock) {
    if (BoardRideMoves(actor) || MoveEchoKeeps(actor, pose.otherBank, static_cast<int>(pose.motion))) {
        lastMotion = -1;
        return;
    }
    const int motion = static_cast<int>(MotionToShow(actor, pose));
    // Their new form is there and our copy still wears the old body, which has no such motion: it would stand in the bind pose
    // (a T-pose, its Keyblade gone). It keeps the end of the Drive's start until its own body changes.
    if (motion == static_cast<int>(kMotFormAppears) && motion != lastMotion && !ActorHasMotion(actor, motion)) {
        static unsigned waits = 0;
        if (waits++ < 20) LogLine("puppet: the copy's old body has no motion %d: it waits for the new one", motion);
        return;
    }
    // A spell hold just ended and the sender's pose still shows its cast motion: setting it again would free the spell's
    // effects and replay the clip. The copy keeps its end pose until the pose changes.
    if (MoveEchoCastFinished(actor, static_cast<int>(pose.motion))) {
        lastMotion = motion;
        return;
    }
    const bool same = motion == lastMotion;
    const int playing = PlayingMotion(actor);
    const bool noMotion = same && playing < 0;
    const bool stance = copy_clock::StanceOverIdle(same, motion, playing, GetTickCount64(), stanceState);
    float start = 0.0f, ownBlend = 0.0f;
    if (!CopyMotionDue(actor, pose, motion, !same || noMotion || stance, noMotion, clock, start, ownBlend)) return;
    const float afterHold = MoveEchoBlendAfterHold(actor);
    if (afterHold > 0.0f && ownBlend <= 0.0f) {
        ownBlend = afterHold;
        static unsigned blendLogs = 0;
        if (blendLogs++ < 20)
            LogLine("spell hold: first motion after the hold: %d at %.1f with a %.0f-frame cross-fade", motion, start, ownBlend);
    }
    if (!PlayMotionAt(actor, motion, start, ownBlend)) return;  // faulted: counted and logged
    AfterCopyMotion(actor, motion, start, ownBlend);
    static unsigned againLogs = 0, stanceLogs = 0;  // capped: a set that doesn't take repeats
    if (!same)
        LogLine("puppet: motion %d -> %d (peer %u)", lastMotion, motion, pose.motion);
    else if (stance && stanceLogs++ < 20)
        LogLine("puppet: the copy played the stance (motion %d) for idle: idle set again (%u so far)", playing, stanceLogs);
    else if (noMotion && againLogs++ < 20)
        LogLine("puppet: the copy played motion %d: motion %d set again (%u so far)", playing, motion, againLogs);
    lastMotion = motion;
}

// Puts the copy at the pose's place and facing, clears its movement and, unless collision is kept, makes it pass
// through things (the original no-collide bit is noted for ReleaseCopyHold).
void WritePoseTransform(std::uintptr_t actor, const PeerPose& pose) {
    const std::uintptr_t entity = actor + kActorEntityOff;
    const auto entityFloat = [entity](std::uintptr_t offset) -> float& {
        return *reinterpret_cast<float*>(entity + offset);
    };
    for (int axis = 0; axis < 3; ++axis) reinterpret_cast<float*>(entity + kEntityPosOff)[axis] = pose.pos[axis];
    WriteHeading(actor, pose.angle);
    // Movement left in these fields would pull the copy back toward our Sora before the next write.
    const auto clear = [actor](std::uintptr_t field, std::size_t bytes) {
        std::memset(reinterpret_cast<void*>(actor + field), 0, bytes);
    };
    clear(kActorVelOff, 3 * sizeof(float));
    clear(kActorCarryOff, 3 * sizeof(float));
    clear(kActorAccelOff, 0x18);
    if (g_leaveCollision) return;
    std::uint8_t& flags = *reinterpret_cast<std::uint8_t*>(actor + kActorCollisionOff);
    if (g_collisionStashed == false) {
        g_stashedNoCollide = (flags & kNoCollideBit) != 0;
        g_collisionStashed = true;
    }
    flags = static_cast<std::uint8_t>(flags | kNoCollideBit);
}

// Everything passes through this copy; its own collision is noted for ReleasePartyCollision.
void HoldPartyCollision(int peerId, std::uintptr_t actor) {
    if (g_leaveCollision) return;
    auto* flags = reinterpret_cast<std::uint8_t*>(actor + kActorCollisionOff);
    if (g_partyCollisionActor[peerId] != actor) {
        g_partyCollisionActor[peerId] = actor;
        g_partyCollisionHandle[peerId] = *reinterpret_cast<const volatile std::uint32_t*>(actor + 8);
        g_partyCollisionRoom[peerId] = *reinterpret_cast<const volatile std::uint16_t*>(GameBase() + kNow);
        g_partyCollisionSaved[peerId] = false;
    }
    if (!g_partyCollisionSaved[peerId]) {
        g_partySavedNoCollide[peerId] = (*flags & kNoCollideBit) != 0;
        g_partyCollisionSaved[peerId] = true;
    }
    *flags |= kNoCollideBit;
}

void ApplyPartyTransform(std::uintptr_t actor, const PeerPose& pose, int peerId) {
    if (peerId < 0 || peerId >= kPartyPlayerCount) return;
    std::uintptr_t entity = actor + kActorEntityOff;
    auto* pos = reinterpret_cast<float*>(entity + kEntityPosOff);
    pos[0] = pose.pos[0]; pos[1] = pose.pos[1]; pos[2] = pose.pos[2];
    WriteHeading(actor, pose.angle);
    std::memset(reinterpret_cast<void*>(actor + kActorVelOff), 0, 3 * sizeof(float));
    std::memset(reinterpret_cast<void*>(actor + kActorCarryOff), 0, 3 * sizeof(float));
    std::memset(reinterpret_cast<void*>(actor + kActorAccelOff), 0, 0x18);
    HoldPartyCollision(peerId, actor);
}

void ReleasePartyCollision(int peerId, std::uintptr_t actor) {
    if (peerId < 0 || peerId >= kPartyPlayerCount || !g_partyCollisionSaved[peerId] || g_partyCollisionActor[peerId] != actor)
        return;
    __try {
        const auto sameHandle = *reinterpret_cast<const volatile std::uint32_t*>(actor + 8) == g_partyCollisionHandle[peerId];
        const auto sameRoom = *reinterpret_cast<const volatile std::uint16_t*>(GameBase() + kNow) == g_partyCollisionRoom[peerId];
        if (sameHandle && sameRoom) {
            auto* flags = reinterpret_cast<std::uint8_t*>(actor + kActorCollisionOff);
            if (g_partySavedNoCollide[peerId]) *flags |= kNoCollideBit;
            else *flags &= static_cast<std::uint8_t>(~kNoCollideBit);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    g_partyCollisionSaved[peerId] = false;
    g_partyCollisionActor[peerId] = 0;
    g_partyCollisionHandle[peerId] = 0;
    g_partyCollisionRoom[peerId] = 0xFFFF;
}

// Removing any player-class actor (exe+0x3A8F30(actor), or the class method exe+0x3A7120(?, actor)) runs the player's
// cleanup whenever the player pointer exe+0x2A105D0 is non-null, whichever actor is going: it zeroes that pointer,
// exe+0x718CB0 and exe+0x2A10420 and tears down +0xDC0, which all player-class actors share as one global
// (exe+0x2A10620, set by the constructor exe+0x3A7A40). Fading a copy out therefore left our own Sora without a
// player and crashed (exe+0x3C380C reads the pointer). While one of our copies is removed the pointer is nulled, so
// only the actor's own removal (exe+0x3D6770) runs.
constexpr std::uintptr_t kPlayer = ::kh2coop::offsets::kPlayer;
constexpr std::uintptr_t kFnRemovePlayerA = 0x3A8F30;  // (actor)
constexpr std::uintptr_t kFnRemovePlayerB = 0x3A7120;  // (?, actor)
constexpr std::uint8_t kSigRemovePlayer[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x83, 0x3D};
using RemovePlayerAFn = void(__fastcall*)(std::uintptr_t);
using RemovePlayerBFn = void(__fastcall*)(void*, std::uintptr_t);
RemovePlayerAFn g_origRemovePlayerA = nullptr;
RemovePlayerBFn g_origRemovePlayerB = nullptr;
std::uint32_t g_removalsGuarded = 0;

// Hides the game's player pointer when `actor` is one of our copies. Returns the value to put back afterwards,
// or 0 when nothing was hidden.
std::uintptr_t ConcealPlayerFor(std::uintptr_t actor) {
    std::uintptr_t* const slot = reinterpret_cast<std::uintptr_t*>(GameBase() + kPlayer);
    const std::uintptr_t current = *slot;
    const bool ourCopy = actor != 0 && (actor == g_fadedCopy || PartyPeerForActor(actor) >= 0);
    if (!ourCopy || current == 0 || current == actor) return 0;
    *slot = 0;
    return current;
}

// Puts the player pointer back when the removal left the slot empty.
void RestorePlayerActor(std::uintptr_t saved, std::uintptr_t actor) {
    if (saved == 0) return;
    std::uintptr_t& slot = *reinterpret_cast<std::uintptr_t*>(GameBase() + kPlayer);
    if (slot == 0) slot = saved;
    if (++g_removalsGuarded > 10) return;
    LogLine("puppet: the Sora copy (actor exe+0x%llX) removed without the player's cleanup",
        static_cast<unsigned long long>(actor - GameBase()));
}

// Runs one of the two removal entry points with the player pointer hidden when the actor is one of our copies.
template <typename RemoveCall>
void RemoveWithPlayerHidden(std::uintptr_t actor, RemoveCall removeIt) {
    KnockDownActorRemoving(actor);  // a downed player's camera may follow this copy (spectate): back to our Sora first
    const std::uintptr_t stash = ConcealPlayerFor(actor);
    removeIt();
    RestorePlayerActor(stash, actor);
}

void __fastcall OnRemovePlayerFirst(std::uintptr_t actor) {
    RemoveWithPlayerHidden(actor, [actor] { g_origRemovePlayerA(actor); });
}

void __fastcall OnRemovePlayerSecond(void* a, std::uintptr_t actor) {
    RemoveWithPlayerHidden(actor, [a, actor] { g_origRemovePlayerB(a, actor); });
}

// First call for an actor: records its place and facing as the held pose and plays the idle motion.
void StartHolding(std::uintptr_t actor) {
    const std::uintptr_t entity = actor + kActorEntityOff;
    const float* spot = reinterpret_cast<const float*>(entity + kEntityPosOff);
    const float facing = *reinterpret_cast<const float*>(entity + kEntityYawOff);
    g_idleHoldPose = PeerPose {0, 0, true, false, {spot[0], spot[1], spot[2]}, facing, kMotIdle};
    PlayMotion(actor, static_cast<int>(kMotIdle));
    g_idleHoldActor = actor;
    LogLine("puppet: Sora copy held idle at (%.0f, %.0f, %.0f)", spot[0], spot[1], spot[2]);
}

// Freezes a Sora copy in idle where it stands; every call re-applies the pose recorded on the first one.
void PinCloneHold(std::uintptr_t actor) {
    if (g_idleHoldActor != actor) StartHolding(actor);
    WritePoseTransform(actor, g_idleHoldPose);
}


bool IsCopyScriptHeld(std::uintptr_t copy);  // true while a boss script has the copy held; defined further down
bool ExtraHeldByScript(std::uintptr_t actor, int peerId);  // the same for an extra player's copy (below)

// A copy the game's own AI (or nothing) moves instead of its player's pose. Log only, no behaviour change. Once per
// second per peer: "puppet: copy P<n> not driven by its pose: <reason> (<count> so far)".
void NoteCopyNotDriven(int peerId, const char* reason) {
    if (peerId < 0 || peerId >= static_cast<int>(kPartyPlayerCount)) return;
    static std::uint32_t count[kPartyPlayerCount] = {};
    static std::uint64_t lastMs[kPartyPlayerCount] = {};
    ++count[peerId];
    const std::uint64_t now = GetTickCount64();
    if (now - lastMs[peerId] < 1000) return;
    lastMs[peerId] = now;
    LogLine("puppet: copy P%d not driven by its pose: %s (%u so far)", peerId + 1, reason, count[peerId]);
}

// Plays an extra player's pose motion on their copy, unless a script holds it.
void DrivePartyCopy(std::uintptr_t copy, int peerId) {
    PeerPose pose {};
    const bool havePose = PartyPlayerPoseForActor(copy, pose);
    const bool fresh = havePose && pose.hasActor;
    const bool held = fresh && ExtraHeldByScript(copy, peerId);
    if (!havePose) NoteCopyNotDriven(peerId, "no pose");
    else if (!pose.hasActor) NoteCopyNotDriven(peerId, "pose has no actor");
    else if (held) NoteCopyNotDriven(peerId, "held by script");
    if (fresh && !held) DriveMotionFor(copy, pose, g_partyLastMotion[peerId], g_partyStance[peerId], g_partyClock[peerId]);
}

// The main copy or any other player's: what a guard for "a copy" must ask (g_copyActor alone misses players 3 and up).
bool IsPlayerCopy(std::uintptr_t actor) { return copy_clock::PlayerCopy(actor, g_copyActor, PartyPeerForActor(actor)); }

// Detour for the per-actor friend AI. Copies never run it: another player's copy gets its motion only from that
// player's pose, and the main copy gets either the script's motion (when held) or ours.
// An ally moves with its own leader in the game's place for one (not inside OnFriendAi: its __try takes no such object).
__declspec(noinline) void RunFriendAi(void* typeHandler, void* actor) {
    AllyLeadScope lead(reinterpret_cast<std::uintptr_t>(actor));
    g_origFriendAi(typeHandler, actor);
}

void __fastcall OnFriendAi(void* typeHandler, void* actor) {
    const auto self = reinterpret_cast<std::uintptr_t>(actor);
    if (FormSkinActorPending(self)) return;
    if (HostWorldSkipAi(self)) {  // a companion mirroring the host's
        AllyPlaceStars(self);
        return;
    }
    if (SummonSyncSkipsBrain(self)) return;  // another player's summon shown here: it only moves as their game says
    const int peerId = PartyPeerForActor(self);
    if (peerId >= 0) {
        DrivePartyCopy(self, peerId);
        return;
    }
    if (!g_driving || self != g_drivenActor) {
        if (self != 0 && self == g_copyActor) NoteCopyNotDriven(PartyPlayersEnabled() ? PartyPlayersCanonicalPeer() : (NetLinkPlayerId() == 0 ? 1 : 0), "not driving");
        RunFriendAi(typeHandler, actor);
        return;
    }
    ++g_aiSkipTotal;
    __try {
        if (!IsCopyScriptHeld(self)) DriveMotionFor(self, g_peerPose, g_prevMotion, g_stance, g_copyClock);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("puppet: exception setting motion");
    }
}

// A boss's script can hold the copy: trap_obj_hook(copy, n, boss) sets +0xD48 and the game clears it when the hold
// ends (about 3.5 s). Data Roxas's Keyblade steal runs capture, hook, attach, then the reaction command while
// trap_obj_motion_is_capture(copy) is 1. Driving the copy from the peer's pose meanwhile puts it back in its own
// motion and the script drops the steal before offering it, so while the field is set the motion and the place
// belong to the script: no pose, no motion, no motion block. A frame cap guards against the field staying set forever.
constexpr std::uintptr_t kActorScriptHookOff = 0xD48;
// 60 s: Data Xemnas's skyscraper chains two reaction commands, which a shorter cap cut off mid-scene.
constexpr std::uint64_t kHoldFrameCap = 3600;  // 60 s
std::uint64_t g_holdStartFrame = 0;  // frame the hold on the copy began (0 = not held)
std::uint32_t g_holdCount = 0;

// A copy left in the last frame of a boss's motion on the ground: its script waits for the copy's next motion
// (grab_orphan::HeldMotionEnded), so the copy goes back to its player's own.
bool HeldMotionOver(std::uintptr_t actor) {
    static grab_orphan::EndedHold ended[kPartyPlayerCount];
    static std::uint64_t toldFrame = 0;
    const int player = PartyPeerForActor(actor);
    grab_orphan::EndedHold& e = ended[player >= 0 && player < static_cast<int>(kPartyPlayerCount) ? player : 0];
    const std::uint64_t before = e.since;
    const int motion = *reinterpret_cast<const volatile std::int32_t*>(actor + ::kh2coop::actor_field::kMotionId);
    const bool over = grab_orphan::HeldMotionEnded(e,
        (*reinterpret_cast<const volatile std::uint32_t*>(actor + ::kh2coop::actor_field::kCollisionFlags) & (1u << 14)) != 0,
        *reinterpret_cast<const volatile std::uint64_t*>(actor + ::kh2coop::actor_field::kMotionBank), motion,
        *reinterpret_cast<const volatile float*>(actor + 0x19C), g_puppetFrame);
    if (over && g_puppetFrame - before == grab_orphan::kEndedFrames && toldFrame != g_puppetFrame) {
        toldFrame = g_puppetFrame;
        LogLine("puppet: the boss's motion %d on player %d's copy is over and nothing followed: their own motion again",
            motion, player + 1);
    }
    return over;
}

// Whether a script currently holds the Sora copy, and so owns its motion and place. Turns false again once the
// frame cap is passed.
bool IsCopyScriptHeld(std::uintptr_t actor) {
    if (actor == 0 || actor != g_copyActor) return false;
    const std::uintptr_t hookField = *reinterpret_cast<const volatile std::uintptr_t*>(actor + kActorScriptHookOff);
    // Some grabs never fill the hook field (Data Roxas's motion-256 grab captures, moves to space and attaches, and
    // his throw then lands on the grabbed Sora), so the grab-sync state counts as a hold as well.
    const bool scriptHolds = hookField != 0 ? !HeldMotionOver(actor) : GrabShareCopyHeld();
    if (!scriptHolds) {
        if (g_holdStartFrame != 0) {
            const double heldSeconds = (g_puppetFrame - g_holdStartFrame) / 60.0;
            LogLine("puppet: the script let go of the Sora copy after %.1f s: it follows the other player again",
                heldSeconds);
            g_holdStartFrame = 0;
        }
        return false;
    }
    if (g_holdStartFrame == 0) {
        const char* const how = hookField != 0 ? "hook +0xD48 set" : "an enemy's grab";
        g_holdStartFrame = g_puppetFrame;
        ++g_holdCount;
        LogLine("puppet: a script holds the Sora copy (%s, #%u): its motion and place are the script's", how, g_holdCount);
    }
    const std::uint64_t heldFor = g_puppetFrame - g_holdStartFrame;
    if (heldFor > kHoldFrameCap && !RikuHoldKeeps(g_copyActor)) {
        // Past the cap the pose drives again; this is said once, on the first frame beyond it.
        if (heldFor == kHoldFrameCap + 1)
            LogLine("puppet: the Sora copy still held after %llu s: driven from the other player's pose again",
                static_cast<unsigned long long>(kHoldFrameCap / 60));
        return false;
    }
    return true;
}

// Three or four players: an extra player's copy a boss's script holds (their own-list reaction command, run on the
// host with that copy: reaction_sync.cpp) is the script's too while held, as the canonical copy above: driven from
// their pose meanwhile, the grab broke at once. Same 60 s cap.
// Checked only while their pose is fresh: a hold timer not checked for a few frames (their pose stale, a room change)
// starts over, so an old one can't count against the cap.
std::uint64_t g_extraHeldSince[kPartyPlayerCount] = {}, g_extraHeldChecked[kPartyPlayerCount] = {};
bool ExtraHeldByScript(std::uintptr_t actor, int peerId) {
    if (!actor || actor == g_copyActor || peerId < 0 || peerId >= static_cast<int>(kPartyPlayerCount)) return false;
    std::uint64_t& since = g_extraHeldSince[peerId];
    if (since && g_puppetFrame - g_extraHeldChecked[peerId] > 2) since = 0;
    g_extraHeldChecked[peerId] = g_puppetFrame;
    std::uintptr_t hook = 0;
    bool over = false;
    __try {
        hook = *reinterpret_cast<const volatile std::uintptr_t*>(actor + kActorScriptHookOff);
        over = hook && HeldMotionOver(actor);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
    if (over || (!hook && !GrabShareActorHeld(actor))) {
        if (since) LogLine("puppet: the script let go of player %d's copy after %.1f s: it follows them again", peerId + 1,
                       (g_puppetFrame - since) / 60.0);
        since = 0;
        return false;
    }
    if (!since) {
        since = g_puppetFrame;
        LogLine("puppet: a script holds player %d's copy (%s): its motion and place are the script's", peerId + 1,
            hook ? "hook +0xD48 set" : "an enemy's grab");
    }
    if (g_puppetFrame - since > kHoldFrameCap && !RikuHoldKeeps(actor)) {
        if (g_puppetFrame - since == kHoldFrameCap + 1)
            LogLine("puppet: player %d's copy still held after %llu s: driven from their pose again", peerId + 1,
                static_cast<unsigned long long>(kHoldFrameCap / 60));
        return false;
    }
    return true;
}

const char* LabelForAddress(std::uintptr_t addr);

// Combo trace (KH2COOP_COMBO_TRACE=0 turns it off). For our Sora it logs each motion requested through exe+0x3C88C0
// that differs from the one playing while either is an attack (150-199), with what let it through or blocked it, and
// each Attack press with the menu's answer (HookCmdExecute). Both lines name who "the player" (kPlayer,
// exe+0x2A105D0) is at that moment: aggro.cpp makes it the copy while an enemy's script runs.
constexpr int kAtkMotionLo = 150, kAtkMotionHi = 199;
constexpr std::uint32_t kComboLogCap = 5000;
bool g_comboTraceOn = false;
std::uint32_t g_comboLogCount = 0;

bool IsAttackMotionId(int motion) {
    if (motion < kAtkMotionLo) return false;
    return motion <= kAtkMotionHi;
}

// Name of whoever the game currently treats as "the player" (for the trace lines).
const char* CurrentPlayerName() {
    const std::uintptr_t player = *reinterpret_cast<const std::uintptr_t*>(GameBase() + kPlayer);
    return player ? LabelForAddress(player) : "none";
}

// Traces a motion request made for our own Sora; `blockedBy` names what stopped it (null: it was let through).
void TraceComboBlockQuery(std::uintptr_t actor, int motion, const char* blockedBy) {
    if (g_comboLogCount >= kComboLogCap || actor != OurSoraActor()) return;
    __try {
        const int playing = *reinterpret_cast<const std::int32_t*>(actor + 0x180);
        // Quiet unless the request changes the motion and an attack motion is on either side.
        if (motion == playing || (!IsAttackMotionId(motion) && !IsAttackMotionId(playing))) return;
        if (++g_comboLogCount == kComboLogCap) LogLine("combo: trace full (%u lines): no more combo lines", kComboLogCap);
        LogLine("combo: our Sora asks motion %d (plays %d): %s%s; the player is %s", motion, playing,
            blockedBy ? "blocked by " : "let through", blockedBy ? blockedBy : "", CurrentPlayerName());
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        // unreadable actor: nothing to trace
    }
}

// What stops the game's motion request for `actor` (null: it goes through). The game re-requests every actor's
// motion each frame, which would restart the clip, so on a puppet only our own SetMotion call may pass; so may the
// cast motion of a peer's spell played on the copy (motion_mirror.cpp), since the spell's script looks for it at once
// and stops when the copy is not in it, and anything a script holds.
const char* MotionBlockReason(std::uintptr_t actor, int motion) {
    if (g_ownSetMotionBusy || MoveEchoCasting(actor) || (g_holdStartFrame && actor == g_copyActor)) return nullptr;
    const bool puppetActor = g_driving ? actor == g_drivenActor : actor == g_idleHoldActor;
    if (puppetActor) return "the puppet";
    // A 3rd or 4th player's copy gets its motion only from that player's pose too (DriveMotionFor), unless a script
    // holds it; the game's own per-frame requests would make it play idle or walk clips at run speed.
    const int partyPeer = PartyPeerForActor(actor);
    if (partyPeer >= 0 && !ExtraHeldByScript(actor, partyPeer)) return "a party player's copy";
    if (HostWorldBlocksMotion(actor, motion)) return "world sync";
    if (KnockDownBlocksMotion(actor)) return "downed";
    if (RescueSubstitute(actor)) return "Mickey's stand-in";
    if (SummonSyncIsStandIn(actor)) return "another player's summon";
    return nullptr;
}

// Our own player asked for a motion neither of its sets holds: the game shows the bind pose (a T-pose) and the move waits
// for a motion that never plays, until a hit's reaction takes over. One known case: a jump in Final Form as dual-wield
// Roxas. Logged once per motion, body and form, so a report names the motion.
const char* ModelNameOfActor(std::uintptr_t actor);

// What the game's jump choice reads, logged at the first own 'lack' lines: the object row and its move-table byte
// (row+0x4E), the actor's move table pointer (actor+0xD50), the stat sheet's ability words (sheet+0x1D0), the
// controller's two motion sets (actor+0x158 / +0x160) and the clip pointer (actor+0x170). All raw reads under __try;
// nothing is changed.
std::uint64_t g_lastLackFrame = 0;  // the frame of the last own request whose id the sets lack (the watchdog may act in a lack window)
int g_lastLackMotion = -1;
unsigned g_lackDumps = 0;
constexpr std::uintptr_t kActorClipOff = 0x170;  // ctrl+0x18: the controller's running clip; 0 = no clip (exe+0x3C8A40 clears it)

void DumpMoveTableState(std::uintptr_t actor, const char* why, int motion) {
    __try {
        const std::uintptr_t exe = GameBase();
        const std::uintptr_t row = *reinterpret_cast<const std::uintptr_t*>(actor + 0x918);
        const std::uintptr_t sheet = *reinterpret_cast<const std::uintptr_t*>(actor + kActorStatsOff);
        const std::uintptr_t table = *reinterpret_cast<const std::uintptr_t*>(actor + 0xD50);
        std::uint32_t rowId = 0, ability[8] = {};
        unsigned rowTableByte = 0;
        if (IsObjectEntry(row)) {
            rowId = *reinterpret_cast<const std::uint32_t*>(row);
            rowTableByte = *reinterpret_cast<const std::uint8_t*>(row + 0x4E);
        }
        if (sheet) std::memcpy(ability, reinterpret_cast<const void*>(sheet + 0x1D0), sizeof(ability));
        LogLine("motions: %s, motion %d (%.32s, form %d): row id 0x%X, row+0x4E 0x%X, move table actor+0xD50 = %s0x%llX, "
                "sets ctrl+0 %p / ctrl+8 %p, clip %p, ability words %08X %08X %08X %08X %08X %08X %08X %08X",
            why, motion, ModelNameOfActor(actor), ProxyDriveForm(), rowId, rowTableByte, table >= exe ? "exe+" : "raw ",
            static_cast<unsigned long long>(table >= exe ? table - exe : table),
            reinterpret_cast<void*>(*reinterpret_cast<const std::uintptr_t*>(actor + 0x158)),
            reinterpret_cast<void*>(*reinterpret_cast<const std::uintptr_t*>(actor + 0x160)),
            reinterpret_cast<void*>(*reinterpret_cast<const std::uintptr_t*>(actor + kActorClipOff)), ability[0], ability[1],
            ability[2], ability[3], ability[4], ability[5], ability[6], ability[7]);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("motions: %s: the move-table state is unreadable (exception)", why);
    }
}

void NoteMissingOwnMotion(std::uintptr_t actor, int motion) {
    static std::uint64_t seen[48] = {};
    static unsigned seenCount = 0;
    if (motion < 0) return;
    __try {
        if (actor != *reinterpret_cast<const std::uintptr_t*>(GameBase() + kListHead)) return;
        if (ActorHasMotion(actor, motion)) return;
        g_lastLackFrame = g_puppetFrame;  // every lacking request counts for the watchdog, not only the first of each kind
        g_lastLackMotion = motion;
        if (seenCount >= 48) return;
        const char* model = ModelNameOfActor(actor);
        const int form = ProxyDriveForm();
        std::uint64_t key = static_cast<std::uint64_t>(motion) << 40 | static_cast<std::uint64_t>(form & 0xFF) << 32;
        for (const char* c = model; c && *c; ++c) key = key * 31 + static_cast<unsigned char>(*c);
        for (unsigned i = 0; i < seenCount; ++i)
            if (seen[i] == key) return;
        seen[seenCount++] = key;
        const auto* room = reinterpret_cast<const std::uint8_t*>(GameBase() + kNow);
        LogLine("motions: our player was asked for motion %d, which its motion sets lack (body %.32s, form %d, room "
                "%02X/%02X%s): the game shows the bind pose (a T-pose) until another motion plays",
            motion, model ? model : "-", form, room[0], room[1],
            CharacterDualActor(actor) ? ", a dual-wield look" : "");
        if (g_lackDumps < 12) {
            ++g_lackDumps;
            DumpMoveTableState(actor, "lacking request", motion);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// The OUTCOME of one own request in a Drive Form, read after the game's setter returns: is a clip running? A lack line
// alone is not a freeze (some recover by themselves; ActorHasMotion has false positives), the clip pointer is the truth.
// Counters feed the stats line and the first lines where a request leaves no clip dump the move-table state.
struct FormRequestStats {
    unsigned requests = 0, noClip = 0, jump3 = 0, jump201 = 0, jump209 = 0, jump201NoClip = 0, jump209NoClip = 0;
    unsigned noClipLines = 0;
} g_formReq;

void NoteOwnRequestOutcome(std::uintptr_t actor, int motion) {
    __try {
        if (actor != *reinterpret_cast<const std::uintptr_t*>(GameBase() + kListHead)) return;
        if (ProxyDriveForm() == 0) return;
        const bool noClip = *reinterpret_cast<const volatile std::uintptr_t*>(actor + kActorClipOff) == 0;
        ++g_formReq.requests;
        if (motion == 3) ++g_formReq.jump3;
        if (motion == 201) { ++g_formReq.jump201; g_formReq.jump201NoClip += noClip; }
        if (motion == 209) { ++g_formReq.jump209; g_formReq.jump209NoClip += noClip; }
        if (!noClip) return;
        ++g_formReq.noClip;
        if (g_formReq.noClipLines < 24) {
            ++g_formReq.noClipLines;
            DumpMoveTableState(actor, "request left no clip", motion);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

std::uint8_t __fastcall OnMotionChainSet(void* motCtrl, int motion, float start, float blend) {
    const auto actor = reinterpret_cast<std::uintptr_t>(motCtrl) - kActorMotionCtrlOff;
    NoteMissingOwnMotion(actor, motion);
    // Single-player body characters (Riku's Dark Aura / Dark Shield swing) work with co-op off; the puppet, world
    // sync and downed rules only apply with co-op on.
    if (!CoopOn()) return g_origMotionChainSet(motCtrl, BodyMotionOverride(actor, motion, false), start, blend);
    if (FormSkinActorPending(actor)) {
        // Which game code asks a held copy for a motion (a caller in exe+0x42xxxx = a script native).
        static unsigned asked = 0;
        if (hit_hold::ShouldLog(++asked))
            LogLine("held actor %p was asked for motion %d, dropped (caller exe+0x%llX, total %u)",
                    reinterpret_cast<void*>(actor), motion,
                    static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - GameBase()), asked);
        return 1;
    }
    const char* const blockedBy = MotionBlockReason(actor, motion);
    if (g_comboTraceOn) TraceComboBlockQuery(actor, motion, blockedBy);
    // A body character's Magic-page move starts with its first swing (dropped when that swing is blocked).
    motion = BodyMotionOverride(actor, motion, blockedBy != nullptr);
    if (blockedBy) return 1;
    const std::uint8_t result = g_origMotionChainSet(motCtrl, motion, start, blend);
    NoteOwnRequestOutcome(actor, motion);  // is a clip running now? (own Sora in a Drive Form only)
    return result;
}

// Short name of an actor for log lines.
const char* LabelForAddress(std::uintptr_t actor) {
    const auto actorAt = [](std::uintptr_t rva) { return *reinterpret_cast<const std::uintptr_t*>(GameBase() + rva); };
    if (actor == actorAt(kListHead)) return "Sora";
    if (IsPlayerCopy(actor)) return "Sora copy";
    if (actor == actorAt(kFriend1Actor)) return "companion 1";
    return actor == actorAt(kFriend1Actor + 8) ? "companion 2" : "other";
}

// Healing and the downed rule: HP orbs do nothing while a player is down, a Cure or an item gets them up. The game
// applies every heal through ApplyStatDelta, so the callers are told apart by return addresses on the stack: a Cure
// (like any heal "attack") comes through the hit handler exe+0x3D60C0 (returning to exe+0x3D613C), an item through
// exe+0x3C4B80 -> 0x3C0C30 (returning to exe+0x3C4C5E), and HP orbs through neither.
constexpr int kHealOtherKind = 0, kHealCureKind = 1, kHealItemKind = 2, kHealSavePoint = 3;  // 3: save_heal.cpp
constexpr int kHealItemMpKind = 4;  // an item's MP part: % of max MP
constexpr std::uintptr_t kFnMpAdd = 0x3C0CD0;  // (sheet, amount, flag): MP + amount, as the game's items add it
constexpr std::uint8_t kSigMpAdd[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9};
constexpr std::uint32_t kCureCallerRva = 0x3D613C, kItemCallerRva = 0x3C4C5E;
// A Cure does not heal the copy, and an item used on it lands on our own Sora (the copy has Sora's character id).
// So a Cure that heals our Sora with the copy this close, and an item used on the copy, are sent to the other
// player instead. The reach is an estimate (logged).
constexpr float kCureRange = 500.0f;
std::uint64_t g_copyMenuTargetFrame = 0;  // frame a menu command was executed on the copy (0 = none pending)
int g_copyTargetPeer = -1;
constexpr std::uint64_t kCopyMenuTargetWindow = 600;  // its item lands ~1-2 s after the choice
// Item use (exe+0x3F6D00, called when the item's effect lands): +4 item id (0 = done), +8 target actor, +0x14 target
// character. Item table at *(exe+0x2A25370): u32 count @+4, then 0x18-byte rows from +8 with u16 id @0 and u16 power
// (percent of max HP) @+4 (see exe+0x3E39A0, 0x3C4B80). Ids 1 Potion, 2 Hi-Potion, 4 Elixir, 5 Mega-Potion and
// 7 Megalixir heal HP (5, 6, 7 and 0x83 the whole party); 3 and 6 are MP only.
// MP (exe+0x3C4B80): the same power is a percent of max MP (sheet +0x184) for 3 Ether, 6 Mega-Ether, 4 Elixir,
// 7 Megalixir and 0x83 (whose HP part is the full maximum), with the same item bonus; the MP is added by
// exe+0x3C0CD0(sheet, amount, flag), which also shortens a running MP Charge (sheet +0x1BC / +0x1C0) and ends it at 0.
// The other player's MP part goes as a heal of its own kind (kHealItemMpKind, % of max MP).
constexpr std::uintptr_t kFnItemApply = 0x3F6D00;
constexpr std::uint8_t kSigItemApply[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x83, 0x79, 0x04, 0x00, 0x48};
constexpr std::uintptr_t kItemTableRva = 0x2A25370;
using ItemApplyFn = void(__fastcall*)(std::uint8_t*);
ItemApplyFn g_origItemApply = nullptr;
constexpr int kHealQueueCap = 8;
int g_healQueuePct[kHealQueueCap], g_healQueueSource[kHealQueueCap];
std::uint64_t g_healQueueTick[kHealQueueCap];  // GetTickCount64 when it came
int g_healQueueLen = 0;

bool IsCloneLive();  // defined further down
std::uintptr_t UnpackHandle(std::uint32_t handle);

// Which heal path called ApplyStatDelta: the first known return address among the nearest 12 stack frames decides.
int CurrentHealSource() {
    void* frames[12] = {};
    const USHORT found = CaptureStackBackTrace(0, 12, frames, nullptr);
    const std::uintptr_t cureAt = GameBase() + kCureCallerRva;
    const std::uintptr_t itemAt = GameBase() + kItemCallerRva;
    for (USHORT i = 0; i < found; ++i) {
        const auto address = reinterpret_cast<std::uintptr_t>(frames[i]);
        if (address == cureAt) return kHealCureKind;
        if (address == itemAt) return kHealItemKind;
    }
    return kHealOtherKind;
}

// Address of the actor's world position (three floats); only computes the pointer.
const float* ReadActorPosition(std::uintptr_t actor) {
    return reinterpret_cast<const float*>(actor + kActorEntityOff + kEntityPosOff);
}

// One Cure can reach the other player twice: by distance (RelayCure) and through the game's own party heal landing
// on the copy (RelayCopyHeal); a single cast was seen producing both a 100% and a 79% heal. The distance rule
// therefore waits one frame, and is dropped when the Cure healed the copy itself (the game's own amount wins).
int g_cureRangePct = 0;
int g_cureReachPeerPct[kPartyPlayerCount] = {};
std::uint64_t g_cureRangeFrame = 0, g_copyCastFrame = ~0ull;

void ResetCureReach() {
    if (g_cureRangeFrame == g_puppetFrame) return;
    if (g_cureRangePct) NetLinkSendHeal(g_cureRangePct, kHealCureKind);
    g_cureRangePct = 0;
    for (int peer = 0; peer < kPartyPlayerCount; ++peer) {
        const int queued = g_cureReachPeerPct[peer];
        if (queued) NetLinkSendHealTo(peer, queued, kHealCureKind);
        g_cureReachPeerPct[peer] = 0;
    }
}

int CapPercent(int pct) { return pct < 100 ? pct : 100; }

// `delta` as a percentage of the actor's max HP, rounded up (100 when the maximum is unknown). Reads game memory.
int HealPercentOf(std::uintptr_t actor, int delta) {
    const std::uintptr_t stats = *reinterpret_cast<const std::uintptr_t*>(actor + kActorStatsOff);
    const int maxHp = *reinterpret_cast<const int*>(stats + 4);
    return maxHp > 0 ? (delta * 100 + maxHp - 1) / maxHp : 100;
}

float DistanceBetween(const float* p, const float* q) {
    const float dx = p[0] - q[0], dy = p[1] - q[1], dz = p[2] - q[2];
    return std::sqrt(dx * dx + dy * dy + dz * dz);
}

// The peers a Cure can reach: the canonical one, then each extra one (up to five players in all). Returns the count.
int CurePeerList(int (&peers)[kPartyPlayerCount - 1]) {
    int count = 0;
    peers[count++] = PartyPlayersCanonicalPeer();
    for (unsigned e = 0; e < PartyPlayersExtraCount() && count < kPartyPlayerCount - 1; ++e)
        peers[count++] = PartyPlayersExtraPeer(e);
    return count;
}

// Party mode: queues a Cure's heal for every other player within reach of `from`.
void QueueCureForParty(const float* from, int delta, int pct) {
    g_cureRangeFrame = g_puppetFrame;
    int peers[kPartyPlayerCount - 1];
    const int count = CurePeerList(peers);
    bool reached = false;
    for (int i = 0; i < count; ++i) {
        const int peer = peers[i];
        if (peer < 0) continue;
        const std::uintptr_t remote = PartyPlayerForPeer(peer);
        if (!remote) continue;
        const float dist = DistanceBetween(from, ReadActorPosition(remote));
        if (dist > kCureRange) continue;
        reached = true;
        if (g_copyCastFrame != g_puppetFrame) g_cureReachPeerPct[peer] = CapPercent(pct);
        LogLine("heal: our Cure (+%d) reaches peer %d (%.0f away)", delta, peer, dist);
    }
    if (!reached) LogLine("heal: our Cure (+%d) did not reach another player (reach %.0f)", delta, kCureRange);
}

// A Cure healed our Sora: the other player's copy within reach gets the same heal in their game.
void RelayCure(std::uintptr_t sora, int delta) {
    __try {
        if ((!g_driving || !IsCloneLive()) && !PartyPlayersEnabled()) return;
        const float* from = ReadActorPosition(sora);
        const int pct = HealPercentOf(sora, delta);
        if (PartyPlayersEnabled()) {
            QueueCureForParty(from, delta, pct);
            return;
        }
        const float dist = DistanceBetween(from, ReadActorPosition(g_copyActor));
        if (dist > kCureRange) {
            LogLine("heal: our Cure (+%d) did not reach the other player (%.0f away, reach %.0f)", delta, dist, kCureRange);
            return;
        }
        if (g_copyCastFrame == g_puppetFrame) {
            LogLine("heal: our Cure (+%d) reaches the other player (%.0f away); already sent by its heal on the copy", delta, dist);
            return;
        }
        LogLine("heal: our Cure (+%d) reaches the other player (%.0f away)", delta, dist);
        g_cureRangePct = CapPercent(pct);
        g_cureRangeFrame = g_puppetFrame;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Logs the first 20 heals that land on a copy with the exe-relative return addresses on the stack, to show where
// heals come from.
void TraceHealCallers(int source, int delta, int react) {
    static int traced = 0;
    if (traced++ >= 20) return;
    void* frames[10] = {};
    const USHORT found = CaptureStackBackTrace(0, 10, frames, nullptr);
    const std::uintptr_t base = GameBase();
    char callers[200];
    int used = 0;
    for (USHORT i = 0; i < found && used < 170; ++i) {
        const auto address = reinterpret_cast<std::uintptr_t>(frames[i]);
        if (address > base && address < base + 0x3000000)
            used += sprintf_s(callers + used, sizeof(callers) - used, " %llX",
                              static_cast<unsigned long long>(address - base));
    }
    callers[used] = 0;
    const char* kind = source == kHealCureKind ? "Cure" : source == kHealItemKind ? "item" : "orb or other";
    LogLine("heal: the Sora copy +%d (react %d, %s), exe callers:%s", delta, react, kind, callers);
}

// Called when the game applies a heal to a copy (from OnApplyStatDelta). True when the heal came from a Cure or an
// item and was passed on to the other player; false for anything else (orbs and the like).
bool RelayCopyHeal(std::uintptr_t copy, int delta, int react) {
    const int peerId = PartyPeerForActor(copy);
    const int source = CurrentHealSource();
    TraceHealCallers(source, delta, react);
    if (source == kHealOtherKind) return false;
    __try {
        const bool isCure = source == kHealCureKind;
        int pct = HealPercentOf(copy, delta);
        LogLine("heal: a %s on the Sora copy heals the other player%s", isCure ? "Cure" : "item",
            isCure && g_cureRangePct ? " (instead of the distance rule)" : "");
        if (isCure) {
            // This heal replaces whatever the distance rule had queued for the same Cure.
            g_cureRangePct = 0;
            g_copyCastFrame = g_puppetFrame;
            if (peerId >= 0 && peerId < kPartyPlayerCount) g_cureReachPeerPct[peerId] = 0;
        }
        pct = CapPercent(pct);
        if (peerId >= 0) NetLinkSendHealTo(peerId, pct, source);
        else NetLinkSendHeal(pct, source);
        AllyHealSentToCopy();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return true;
}

// Our Sora's HP-item bonus as a percentage (100 = none), as exe+0x3F6D00 computes it.
int ItemBonusPercent() {
    int bonus = 100;
    if (const std::uintptr_t sora = OurSoraActor()) {
        const std::uintptr_t stats = *reinterpret_cast<const std::uintptr_t*>(sora + kActorStatsOff);
        bonus += *reinterpret_cast<const std::uint16_t*>(stats + 0x1D0 + 0x54);
    }
    return bonus;
}

// The item's power (row +4: a percent of the maximum) with our Sora's item bonus, capped at 100 (0 = no such row).
int ItemPowerPercent(int item) {
    const auto table = *reinterpret_cast<const std::uintptr_t*>(GameBase() + kItemTableRva);
    if (!table) return 0;
    const int rows = *reinterpret_cast<const int*>(table + 4);
    for (int i = 0; i < rows && i < 2048; ++i) {
        const std::uintptr_t row = table + 8 + static_cast<std::uintptr_t>(i) * 0x18;
        if (*reinterpret_cast<const std::uint16_t*>(row) != item) continue;
        const int power = *reinterpret_cast<const std::uint16_t*>(row + 4);
        return CapPercent((power * ItemBonusPercent() + 99) / 100);
    }
    return 0;
}

// Percent of max HP that an HP item restores (0 = not an HP item), with our Sora's item bonus.
int HealPercentOfItem(int item) {
    if (item == 0x83) return 100;
    if (item != 1 && item != 2 && item != 4 && item != 5 && item != 7) return 0;
    return ItemPowerPercent(item);
}

// Percent of max MP that an item restores (0 = no MP part), with our Sora's item bonus (exe+0x3C4B80).
int MpPercentOfItem(int item) {
    if (item != 3 && item != 4 && item != 6 && item != 7 && item != 0x83) return 0;
    return ItemPowerPercent(item);
}

// The command menu's execute step exe+0x3B22D0(menu, command record, target) still knows the target (a 0x10-byte
// target info from exe+0x3BEE60, u32 actor handle @0), but the item use it leads to only keeps the target's character
// id (Sora's, for the copy). A command executed on the copy is therefore remembered until its item lands.
constexpr std::uintptr_t kFnCmdExecute = 0x3B22D0;
constexpr std::uint8_t kSigCmdExecute[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24,
                                           0x10, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xDA};
using CmdExecuteFn = std::uint64_t(__fastcall*)(std::uintptr_t, const std::uint16_t*, std::uintptr_t);
CmdExecuteFn g_origCmdExecute = nullptr;

// A Limit needs a real companion in our party, as in the game: our GetFriend(1) hook puts the Sora copy in an empty
// party slot, which made the menu offer Limits with Sora alone (docs/DECISIONS.md L7). Data Xemnas showed it: Limit
// 0x26C was used by the friend only when the copy was kept out of the party.
bool NoOriginalCompanion() {
    const GetFriendFn getFriend = g_origGetFriend ? g_origGetFriend : reinterpret_cast<GetFriendFn>(GameBase() + kFnGetFriend);
    if (getFriend(0)) return false;
    return !getFriend(1);
}

constexpr std::uintptr_t kFnLimitState = 0x3D88E0;  // (actor, command record, state) -> state; 5 = greyed
constexpr std::uint8_t kSigLimitState[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C,
                                           0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18};
using LimitStateFn = int(__fastcall*)(std::uintptr_t, const std::uint16_t*, int);
LimitStateFn g_origLimitState = nullptr;
std::uint32_t g_limitGreyCount = 0;

int __fastcall OnLimitStateCheck(std::uintptr_t actor, const std::uint16_t* command, int state) {
    // The game's verdict comes first; it is only overridden below.
    const int verdict = g_origLimitState(actor, command, state);
    if (!command) return verdict;
    __try {
        // The Sora player's Session Dark Cannon is never offered here.
        if (EternalSessionOurCommand(command[0])) return 0;
        // A Limit entry with no real partner in the party (and not the tail of a Limit already running, since Eternal
        // Session's partner is not a party member) is greyed out.
        const bool limitEntry = command[1] == 0x51;
        if (limitEntry && verdict < 5 && NoOriginalCompanion() && !ProxyOurLimitRunning()) {
            // Logged on the first greying and then every 600th, so the log stays readable.
            if (g_limitGreyCount++ % 600 == 0)
                LogLine("menu: Limit %#x greyed: no companion in our party (the Sora copy doesn't count; %u so far)",
                    command[0], g_limitGreyCount);
            return 5;
        }
        // Another player's Drive Form or summon holds a companion place (or a companion is leaving): its partner would be removed
        // under our Limit, so the row is greyed as in our own Drive Form.
        const char* why = nullptr;
        unsigned mask = 0;
        int leaving = 0;
        if ((command[1] == 0x51 || command[1] == 0x2C3) && verdict < 5 && command[0] != 0x239 &&
            !ProxyOurLimitRunning() && AllyPlaceBlocksLimit(&why, &mask, &leaving)) {
            static std::uint32_t partnerGrey = 0;
            if (partnerGrey++ % 600 == 0)
                LogLine("menu: Limit %#x greyed: %s (places held 0x%X, leaving %d; %u so far)",
                    command[0], why ? why : "?", mask, leaving, partnerGrey);
            return 5;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return verdict;
}

// Runs the game's execute step, swapping in a body character's own move when there is one. `refused` is set when
// the body-command layer turns the command down.
std::uint64_t RunExecuteStep(std::uintptr_t menu, const std::uint16_t* command, std::uintptr_t info, bool& refused) {
    const std::uint16_t* replacement = BodyCommandInstead(menu, command, refused);
    if (refused) return 0;
    const std::uint64_t result = g_origCmdExecute(menu, replacement ? replacement : command, info);
    if (replacement) BodyCommandExecuted(static_cast<char>(result) != 0);
    return result;
}

// Logs an Attack press while the combo trace runs; otherwise logs a command that ran on a copy and the first 30
// others. Dereferences `command` without a null check on purpose: the caller's __try absorbs a fault.
void LogExecutedCommand(const std::uint16_t* command, std::uintptr_t target, bool onCopy, bool succeeded) {
    static int logged = 0;
    const char* const who = target ? LabelForAddress(target) : "no target";
    const char* const outcome = succeeded ? "ok" : "refused";
    if (g_comboTraceOn && command && command[1] == 0x1 && g_comboLogCount < kComboLogCap) {  // type 1 = Attack
        ++g_comboLogCount;
        const std::uintptr_t sora = OurSoraActor();
        LogLine("combo: Attack press on %s -> %s, our Sora plays %d, the player is %s", who, outcome,
            sora ? *reinterpret_cast<const std::int32_t*>(sora + 0x180) : -1, CurrentPlayerName());
    } else if (onCopy || logged++ < 30) {
        LogLine("menu: command %#x (type %#x) executed on %s -> %s", command[0], command[1], who, outcome);
    }
}

std::uint64_t __fastcall HookCmdExecute(std::uintptr_t menu, const std::uint16_t* command, std::uintptr_t info) {
    bool refused = false;
    // Co-op off (single player is always on): only a body character's move, the game does the rest.
    if (!CoopOn()) return RunExecuteStep(menu, command, info, refused);
    // One Limit at a time: while the other player's Limit runs, ours is answered with the game's own "refused" (the
    // menu can still offer it when an ally stays on as the other Limit's partner).
    if (command && (command[1] == 0x51 || command[1] == 0x2C3) && LimitSharePeerLimit() &&
        !EternalSessionOurCommand(command[0])) {
        LogLine("menu: Limit %#x refused: the other player's Limit runs (one Limit at a time)", command[0]);
        return 0;
    }
    // No summon while another player's Limit runs in our room (limit_sync.cpp): the menu greys the row (body_commands.cpp);
    // a press that comes anyway (the Limit started that frame) is refused the same way.
    if (command && command[1] == 0x48 && LimitShareGreysOurSummon()) {
        LogLine("menu: summon %#x refused: another player's Limit runs in our room", command[0]);
        return 0;
    }
    if (command && command[1] == 0x51 && NoOriginalCompanion() && !EternalSessionOurCommand(command[0]) &&
        !ProxyOurLimitRunning()) {
        LogLine("menu: Limit %#x refused: no companion in our party (the Sora copy doesn't count)", command[0]);
        return 0;
    }
    // A party Limit while another player's form or summon holds a companion place (or a companion leaves): refused.
    if (command && (command[1] == 0x51 || command[1] == 0x2C3) && command[0] != 0x239 &&
        !EternalSessionOurCommand(command[0]) && !ProxyOurLimitRunning()) {
        const char* why = nullptr;
        unsigned mask = 0;
        int leaving = 0;
        if (AllyPlaceBlocksLimit(&why, &mask, &leaving)) {
            LogLine("menu: Limit %#x refused: %s (places held 0x%X, leaving %d): its partner would be removed under the Limit",
                command[0], why ? why : "?", mask, leaving);
            return 0;
        }
    }
    // A body character's own move from the Magic page (Riku's Dark Aura, Dark Shield) is run as an Attack.
    const std::uint64_t result = RunExecuteStep(menu, command, info, refused);
    if (refused) return 0;
    __try {
        // Remember who the command was aimed at: an item's effect later only carries a character id.
        const std::uintptr_t target = info ? UnpackHandle(*reinterpret_cast<const std::uint32_t*>(info)) : 0;
        const bool onCopy = IsPlayerCopy(target);
        const bool succeeded = static_cast<char>(result) != 0;
        LogExecutedCommand(command, target, onCopy, succeeded);
        g_copyMenuTargetFrame = onCopy && succeeded ? g_puppetFrame : 0;
        g_copyTargetPeer = onCopy ? PartyPeerForActor(target) : -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return result;
}

// Decides where an item use goes. Returns true when the item was handed to the other player and the game must not
// apply it too. Runs inside HookItemApply's __try.
bool SendItemHeal(std::uint8_t* use) {
    // Use record: +4 item id, +8 user actor, +0x14 target character (0 = whole party).
    const int item = *reinterpret_cast<const int*>(use + 4);
    if (item == 0) return false;
    const std::uintptr_t user = *reinterpret_cast<const std::uintptr_t*>(use + 8);
    const bool wholeParty = item == 5 || item == 6 || item == 7 || item == 0x83;
    int itemPeer = g_copyTargetPeer;
    const std::uintptr_t base = GameBase();
    bool onCopy = g_copyMenuTargetFrame && g_puppetFrame - g_copyMenuTargetFrame < kCopyMenuTargetWindow && user == OurSoraActor();
    // A companion's HP item aimed at a copy also names Sora as its target character; it goes to that copy's player
    // (with 3 or 4 players, the one the companion looked after).
    int companionPeer = -1;
    const bool companionOnCopy = !wholeParty && AllyHealItemForCopy(user, &companionPeer);
    if (companionOnCopy && !onCopy) itemPeer = companionPeer;
    if (companionOnCopy) onCopy = true;
    const char* userName = user > base && user < base + 0x3000000 ? LabelForAddress(user) : "none";
    const int targetCharacter = *reinterpret_cast<const int*>(use + 0x14);
    const char* const chosenOnCopy = onCopy ? "yes" : "no";
    const char* const copyState = IsCloneLive() ? "alive" : "absent";
    LogLine("heal: item %d lands (user %s, target character %d, chosen on the copy %s, copy %s, peer %s)", item, userName,
        targetCharacter, chosenOnCopy, copyState, g_driving ? "here" : "not here");
    g_copyMenuTargetFrame = 0;
    g_copyTargetPeer = -1;
    // Forward only when the other player can receive it, and only for party items or items aimed at the copy.
    const bool receiverReady = (g_driving && IsCloneLive()) || (PartyPlayersEnabled() && (onCopy || wholeParty));
    if (!receiverReady || !(wholeParty || onCopy)) return false;
    const int pct = HealPercentOfItem(item);
    const int mpPct = MpPercentOfItem(item);  // Ether, Mega-Ether, and the MP part of Elixir / Megalixir
    if (pct <= 0 && mpPct <= 0) return false;
    auto send = [&](int value, int kind) {
        if (value <= 0) return;
        if (itemPeer >= 0) {
            NetLinkSendHealTo(itemPeer, value, kind);
        } else if (PartyPlayersEnabled() && wholeParty) {
            NetLinkSendHealTo(PartyPlayersCanonicalPeer(), value, kind);
            for (unsigned i = 0; i < PartyPlayersExtraCount(); ++i) NetLinkSendHealTo(PartyPlayersExtraPeer(i), value, kind);
        } else {
            NetLinkSendHeal(value, kind);
        }
    };
    send(pct, kHealItemKind);
    send(mpPct, kHealItemMpKind);
    if (wholeParty) {
        LogLine("heal: party item %d also heals the other player (HP %d%%, MP %d%%)", item, pct, mpPct);
        return false;
    }
    AllyHealSentToCopy();
    const char* const byCompanion = companionOnCopy ? " by a companion" : "";
    LogLine("heal: item %d used on the Sora copy%s: it heals the other player (HP %d%%, MP %d%%), not our Sora", item,
        byCompanion, pct, mpPct);
    *reinterpret_cast<int*>(use + 4) = 0;  // the game clears the item id once it has applied the item
    return true;
}

void __fastcall HookItemApply(std::uint8_t* use) {
    __try {
        if (SendItemHeal(use)) return;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    g_origItemApply(use);
}

// God mode: damage to a party member (team 1; team 2 too when enemy god is on) goes through as a 1 HP loss so the
// flinch still plays, then the HP block is refilled. Also used for the other player's forwarded hits and for the
// friend's hits on the host's enemies, which never pass through the hook. True when the hit was handled.
bool ApplyGodModeHit(void* actor, int react, int* hp, int damage) {
    const auto self = reinterpret_cast<std::uintptr_t>(actor);
    if (self == 0 || (!g_godMode && !g_enemyGodMode)) return false;
    __try {
        std::int32_t* block = *reinterpret_cast<std::int32_t* const*>(self + kActorStatsOff);
        const std::uint32_t team = *reinterpret_cast<const std::uint32_t*>(self + kActorTeamOff);
        const bool covered = (team == 1 && g_godMode) || (team == 2 && g_enemyGodMode);
        if (!block || !covered) return false;
        const bool capped = g_godHoldHp > 0 && self == OurSoraActor();
        if (capped && (damage >= 9999 || KnockDownIsDown())) return false;
        g_origApplyStatDelta(actor, block[0] > 1 ? -1 : 0, 0, react);
        // block[0] is the current HP, block[1] the maximum
        const std::int32_t refilled = (capped && g_godHoldHp < block[1]) ? g_godHoldHp : block[1];
        block[0] = refilled;
        *hp = refilled;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Test switch (KH2COOP_TEST_ONE_HIT=1): any damage to an enemy (team 2) removes all of its HP, for our own hits and the
// friend's claims alike (ProxyApplyHit).
bool g_testOneHitKill = false;
std::uint32_t g_oneHitCount = 0;
int ForceOneHitDamage(std::uintptr_t a, int damage) {
    if (!g_testOneHitKill || a == 0 || damage <= 0) return damage;
    __try {
        const std::int32_t* block = *reinterpret_cast<const std::int32_t* const*>(a + kActorStatsOff);
        if (!block || *reinterpret_cast<const std::uint32_t*>(a + kActorTeamOff) != 2 || block[0] <= damage) return damage;
        if (g_oneHitCount++ < 20) LogLine("puppet: TEST one hit: %s %d damage -> %d (all its HP)", LabelForAddress(a), damage, block[0]);
        return block[0];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return damage;
    }
}

// Research trace (KH2COOP_TRACE_STAT2=1): the stat change has a second entry point, exe+0x3D2C50(self, actor, delta,
// channel, flag), in slot +0xE8 of YS::BTLOBJ's function table (exe+0x5C6250), with an identical body. A hit routed
// through it would bypass OnApplyStatDelta (world sync's claim, god mode), so its first calls are logged.
constexpr std::uintptr_t kFnStatDelta2 = 0x3D2C50;
constexpr std::uint8_t kSigStatDelta2[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x48, 0x89, 0x6C, 0x24,
                                           0x18, 0x56, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xDA};
using StatDelta2Fn = int(__fastcall*)(void*, void*, int, int, char);
StatDelta2Fn g_origStatDelta2 = nullptr;
std::uint32_t g_statDelta2Count = 0;

namespace {
// The stored value of one channel (12 bytes apiece) in an actor's stat block; 0 when the block is missing or
// unreadable.
int StatChannelValue(std::uintptr_t actor, int channel) {
    int value = 0;
    __try {
        const std::uintptr_t block = *reinterpret_cast<const std::uintptr_t*>(actor + kActorStatsOff);
        if (block) value = *reinterpret_cast<const int*>(block + 12 * channel);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        value = 0;
    }
    return value;
}
}  // namespace

int __fastcall OnStatDeltaApplied(void* self, void* actor, int delta, int stat, char flag) {
    const auto who = reinterpret_cast<std::uintptr_t>(actor);
    if (g_statDelta2Count++ < 60)
        LogLine("trace: stat change twin on %s (exe+0x%llX): %+d on channel %d, from exe+0x%llX", LabelForAddress(who),
            static_cast<unsigned long long>(who - GameBase()), delta, stat,
            static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - GameBase()));
    const bool hostOwnedGain = delta > 0 && (stat == 0 || stat == 32) && AllyPlaceHostOwns(who);
    if (!hostOwnedGain) return g_origStatDelta2(self, actor, delta, stat, flag);
    if (CurrentHealSource() != kHealOtherKind) AllyPlaceForwardGain(who, delta, stat, flag);
    // The host's game applies the gain to its companion: report the stored value back.
    return StatChannelValue(who, stat);
}

// Logs the first 20 HP losses of a boss part (stat 1-5: the game's part hits from exe+0x3D37D2, such as the dragon's
// tail, cannons and wings in the ship fight).
// Whether LogPartHit may write another line. Normally 20 lines in all. KH2COOP_PART_CENSUS=1 (boss census,
// tools/part_census.py): 12 lines per model and 800 in all, so every boss of a census run shows which entries get hit.
bool PartLogAllowed(std::uintptr_t a) {
    static int census = -1;
    static int partLogs = 0;
    if (census < 0) census = SettingInt("KH2COOP_PART_CENSUS", 0) == 1 ? 1 : 0;
    if (!census) return partLogs++ < 20;
    if (partLogs >= 800) return false;
    char model[24] = "?";
    __try {
        const std::uintptr_t row = *reinterpret_cast<const std::uintptr_t*>(a + 0x918);
        if (row) std::memcpy(model, reinterpret_cast<const char*>(row + 8), 23);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    model[23] = 0;
    static char seenModel[128][24];
    static int seenLines[128];
    static int seenModels = 0;
    int slot = -1;
    for (int i = 0; i < seenModels; ++i)
        if (std::strcmp(seenModel[i], model) == 0) slot = i;
    if (slot < 0 && seenModels < 128) {
        slot = seenModels++;
        std::memcpy(seenModel[slot], model, sizeof(model));
    }
    if (slot >= 0 && seenLines[slot]++ >= 12) return false;
    ++partLogs;
    return true;
}

void LogPartHit(std::uintptr_t a, int delta, int stat, int react, unsigned long long returnRva) {
    if (!PartLogAllowed(a)) return;
    char model[24] = "?";
    int value = -1;
    __try {
        const std::uintptr_t row = *reinterpret_cast<const std::uintptr_t*>(a + 0x918);
        if (row) std::memcpy(model, reinterpret_cast<const char*>(row + 8), 23);
        const std::uintptr_t block = *reinterpret_cast<const std::uintptr_t*>(a + kActorStatsOff);
        if (block) value = *reinterpret_cast<const int*>(block + 12 * stat);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    model[23] = 0;
    LogLine("part HP change: %s %s (team %u) part %d (now %d) %+d (react %d, from exe+0x%llX)", LabelForAddress(a), model,
        *reinterpret_cast<const std::uint32_t*>(a + kActorTeamOff), stat, value, delta, react, returnRva);
}

// Damage aimed at a Sora copy never lands on our HP: it goes to the copy's owner. Returns the HP to report.
int RefuseCopyDamage(std::uintptr_t a, int delta, int react, int partyPeer) {
    int hp = -1;
    __try {
        const std::uintptr_t block = *reinterpret_cast<const std::uintptr_t*>(a + kActorStatsOff);
        hp = block ? *reinterpret_cast<const int*>(block) : -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    // With the host's world live on the friend side, our enemies mirror the host's and the host's own game already
    // applies their hits to the host: forwarding them as well would hit the host twice per attack.
    PeerPose remotePose {};
    const bool freshPose = partyPeer < 0 || PartyPlayerPoseForActor(a, remotePose);
    const bool forward = (partyPeer >= 0 ? freshPose : g_driving) && !HostWorldHostPresent();
    if (forward && !g_insideCopyHit) {
        if (partyPeer >= 0) NetLinkSendHitTo(partyPeer, -delta, react, 0, nullptr);
        else NetLinkSendHit(-delta, react, 0, nullptr);
    }
    if (g_hitStormLog == 1) {  // log only: a copy hit every frame for seconds (air bit stuck on)
        const int slot = partyPeer >= 0 ? (partyPeer & 7) + 1 : 0;
        copy_clock::HitStorm& hs = g_hitStorm[slot];
        const copy_clock::StormEvent ev = copy_clock::StormNote(hs, GetTickCount64());
        if (ev == copy_clock::StormEvent::Ended) LogStormEnd(slot, hs);
        if (ev == copy_clock::StormEvent::Began && g_stormLines++ < 40) {
            int motion = -1;
            unsigned airBit = 0;
            float frame = -1.0f;
            __try {
                motion = *reinterpret_cast<const volatile int*>(a + 0x180);
                frame = *reinterpret_cast<const volatile float*>(a + 0x19C);
                airBit = *reinterpret_cast<const volatile std::uint32_t*>(a + 0x744) & 1u;
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                ++g_clockStats.faults;
            }
            LogLine("puppet: hit storm on the copy (slot %d, party peer %d): %u hits/s for %u s, last raw %d, hit forwarded %d, copy motion %d at %.1f, "
                    "copy air bit %u, host world %d, hit loop inside %d, last hit by %.32s (attacker motion %d at clock %.1f, distance %.0f, kind %d) (log only, nothing is suppressed)",
                    slot, partyPeer, hs.lastWindow, static_cast<unsigned>(copy_clock::kStormWindows), -delta, forward ? 1 : 0, motion, frame, airBit,
                    HostWorldHostPresent() ? 1 : 0, g_insideCopyHit ? 1 : 0, g_lastCopyHitBy, g_lastCopyHitMotion, g_lastCopyHitClock,
                    g_lastCopyHitDist, g_lastCopyHitKind);
        }
    }
    const char* outcome;
    if (g_insideCopyHit) outcome = ", its raw hit already sent";
    else if (forward) outcome = ", forwarded to its owner";
    else if (g_driving || partyPeer >= 0) outcome = ", not forwarded (the host's game owns its hits)";
    else outcome = ", no peer to forward to";
    if (HitLogPass(g_gateCopyBlocked, "HP change on the Sora copy blocked"))
        LogLine("HP change on the Sora copy blocked: %+d (our HP stays %d)%s", delta, hp, outcome);
    return hp;
}

// Logs an HP change the game applied (the first 300).
void LogAppliedHp(std::uintptr_t a, int delta, int react, unsigned long long returnRva) {
    ++g_statLogCount;
    __try {
        const std::uintptr_t block = *reinterpret_cast<const std::uintptr_t*>(a + kActorStatsOff);
        const int hp = block ? *reinterpret_cast<const int*>(block) : -1;
        LogLine("HP change: %s (exe+0x%llX, team %u) %+d -> %d (react %d, from exe+0x%llX)", LabelForAddress(a),
            static_cast<unsigned long long>(a - GameBase()), *reinterpret_cast<const std::uint32_t*>(a + kActorTeamOff),
            delta, hp, react, returnRva);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// The HP and stat change funnel: copy damage forwarding, world sync, the downed rule and heals, each in turn,
// before the game applies whatever is left.
// Host: the enemy the hit being applied may not kill, 0 = none (NoteHitOnHolder).
std::uintptr_t g_hitSpares = 0;
bool g_hurtGainsOnly = false;    // inside GainsForHostsHit
bool g_mirroredAllyHit = false;  // the hit in progress is by our copy of the host's Donald, Goofy or guest
unsigned g_hitsSpared = 0;

int __fastcall OnApplyStatDelta(void* actor, int delta, int stat, int react) {
    const auto a = reinterpret_cast<std::uintptr_t>(actor);
    const int partyPeer = PartyPeerForActor(a);
    const bool remoteCopy = IsPlayerCopy(a);
    const auto returnRva = static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - GameBase());
    const bool hpChannel = stat == 0;
    const bool bossPart = stat >= 1 && stat <= 5;

    // 0. GainsForHostsHit wants only what the game gives for being hurt.
    if (g_hurtGainsOnly) return StatChannelValue(a, stat);
    // 1. A spell the other player cast on our copy (motion_mirror.cpp) is for show: its heals and damage are made in
    //    the caster's game (a Cure there arrives here through RelayCure).
    if (hpChannel && delta != 0 && MoveEchoCopySpellRunning()) {
        static int logged = 0;
        if (logged++ < 10)
            LogLine("HP change from the Sora copy's spell on %s: %+d dropped (the caster's game makes it)", LabelForAddress(a), delta);
        return StatChannelValue(a, 0);
    }
    //    The same for a Cure by our copy of the host's Donald: his heal arrives from the host's game.
    if (delta > 0 && g_mirroredAllyHit) {
        static int logged = 0;
        if (logged++ < 20) LogLine("heal: %s +%d by our copy of the host's companion: left to the host's game", LabelForAddress(a), delta);
        return StatChannelValue(a, stat);
    }
    // 2. Our copy of a host's companion: its HP and MP belong to the host (companion_sync.cpp). Our Cure or item goes
    //    to the host's game; the gains the game itself makes here (the +1s of exe+0x3C0C30) are dropped, since
    //    sending them brought the host's Goofy up at once and once raised our KO'd copy for a frame.
    if (delta > 0 && (stat == 0 || stat == 32) && AllyPlaceHostOwns(a)) {
        if (CurrentHealSource() != kHealOtherKind) AllyPlaceForwardGain(a, delta, stat, react);
        return StatChannelValue(a, stat);
    }
    // 3. A gain on our own Sora: the downed rule may swallow it; a Cure is forwarded to the other player.
    if (hpChannel && delta > 0 && a != 0 && a == OurSoraActor()) {
        const int source = CurrentHealSource();
        static const char* const kHitKindLabels[] = {"an HP gain (orb...)", "a Cure", "an item"};
        if (KnockDownInterceptHeal(a, delta, source != kHealOtherKind, kHitKindLabels[source])) return StatChannelValue(a, 0);
        static int logged = 0;
        if (logged++ < 40) LogLine("heal: our Sora +%d from %s", delta, kHitKindLabels[source]);
        if (source == kHealCureKind) RelayCure(a, delta);
    }
    // 4. A Cure cast with the copy as its target heals the copy itself (the copy is handed out as GetFriend(1) from
    //    exe+0x42FA20, and the effect shows on its Keyblade). A Cure or item heal on the copy is meant for the other
    //    player and is sent to them; HP orbs the copy picks up stay here (everyone collects their own). The copy's HP
    //    block is our own Sora's (exe+0x2A23598), so a heal sent away must not heal us as well (a companion's Cure on
    //    the copy healed the host too).
    if (hpChannel && delta > 0 && remoteCopy && (g_driving || partyPeer >= 0) && RelayCopyHeal(a, delta, react))
        return StatChannelValue(a, 0);
    // 5. Damage on the copy: never applied to our HP, handed to its owner instead.
    if (g_hitForwarding && hpChannel && delta < 0 && remoteCopy) return RefuseCopyDamage(a, delta, react, partyPeer);
    // 6. A boss part losing HP: the first few are logged.
    if (bossPart && delta < 0) LogPartHit(a, delta, stat, react, returnRva);
    // 7. A boss part's HP (the ship fight's dragon: sheet entries 1-5 are its parts' HP pools) is the host's
    //    (world_sync.cpp).
    if (bossPart && delta < 0 && !remoteCopy && HostWorldBlocksPartDamage(a, stat, -delta, react))
        return StatChannelValue(a, stat);
    // 8. - 9. Damage that world sync claims, or that lands on our Mickey (it only stands in for the other player's).
    if (hpChannel && delta < 0 && HostWorldBlocksDamage(a, -delta, react)) return StatChannelValue(a, 0);
    if (hpChannel && delta < 0 && RescueSubstitute(a)) return StatChannelValue(a, 0);
    if (hpChannel && delta < 0) delta = RikuHoldSpares(a, delta, StatChannelValue(a, 0));  // 9b. Riku, steered by a player
    if (hpChannel && delta == 0) return StatChannelValue(a, 0);
    // 10. - 12. One-hit test switch, god mode, downed rule (each sees the delta the previous one left).
    if (hpChannel && delta < 0) delta = -ForceOneHitDamage(a, -delta);
    if (hpChannel && delta < 0 && a != 0 && a == g_hitSpares) {
        const int hp = StatChannelValue(a, 0);
        const int dealt = rc_rules::RcSparedDamage(hp, -delta);
        if (dealt != -delta && g_hitsSpared++ < 40)
            LogLine("world: our hit on %s for %d while it holds another player: HP kept at 1", LabelForAddress(a), -delta);
        if (dealt <= 0) return hp;
        delta = -dealt;
    }
    int godHp = 0;
    if (hpChannel && delta < 0 && ApplyGodModeHit(actor, react, &godHp, -delta)) return godHp;
    int downedHp = 0;
    if (hpChannel && delta < 0 && KnockDownInterceptDamage(a, delta, react, &downedHp)) return downedHp;
    // 13. Nothing claimed it: the game applies the change.
    const int result = g_origApplyStatDelta(actor, delta, stat, react);
    if (hpChannel && delta != 0 && g_statLogCount < 300) LogAppliedHp(a, delta, react, returnRva);
    return result;
}

std::uintptr_t ResolveHandleAddress(std::uint32_t packed) {
    using LookupFn = std::uintptr_t(__fastcall*)(std::uint32_t);
    const auto lookup = reinterpret_cast<LookupFn>(GameBase() + kFnHandleToPtr);
    return lookup(packed);
}

// Raw reads used by the hit and scan code below; callers wrap them in __try where the address may be bad.
std::uint8_t ByteAt(std::uintptr_t address) {
    return *reinterpret_cast<const std::uint8_t*>(address);
}

std::uint32_t WordAt(std::uintptr_t address) {
    return *reinterpret_cast<const std::uint32_t*>(address);
}

// The actor the game currently treats as our own Sora (0 when none).
std::uintptr_t SoraBodyNow() {
    if (const std::uintptr_t carrier = RideTwinOwnSora()) return carrier;
    return *reinterpret_cast<const std::uintptr_t*>(GameBase() + kListHead);
}

// Reaction replay: when the host's game lands a hit on the copy, only our HP used to change and our Sora never
// flinched. The host now sends the hit's shape (HitShape) too. The hit waits out the playback delay (the host's enemy
// reaches it on our screen by then); after that its damage and the game's own reaction, played from a hit record
// rebuilt from the shape, happen together. If our own game hit our Sora just before, it already played a reaction
// and the replay leaves it out.
// Conversely, our own game's reaction to a hit that follows a replay is the same attack seen late and is suppressed:
// once the replay's apply has run, that hit's reaction is marked done (hit+0x18 bit 0, which exe+0x3D2FE0 tests
// first), because a local hit reaches exe+0x3D2FE0 without passing the player class's +0xC8 entry.
// Knockback values come from the attack object, which only the host's game has; the two functions that read it
// return the host's values while we play the reaction.
using HitSpeedFn = float(__fastcall*)(void* hit);
using HitPushFn = void(__fastcall*)(void* hit, float* a, float* b);
HitSpeedFn g_origHitSpeed = nullptr;
HitPushFn g_origHitPush = nullptr;
const HitShape* g_replayingShape = nullptr;  // while we play a forwarded hit's reaction
const void* g_replayingHit = nullptr;
constexpr std::uintptr_t kHitAttackRow = 0x20;  // of a hit record: the handle of the attack's row
constexpr std::uint64_t kOwnHitLeadMs = 300;  // our own hit up to this long before a replay: it played one
constexpr std::uint64_t kOwnHitLagMs = 300;   // our own game's reaction up to this long after a replay: not played
std::uint64_t g_ownHitTickMs = 0;  // our own game's last hit on our Sora
std::uint64_t g_replayTickMs = 0;  // our last replayed reaction
// Once More: the game asks "in a hit reaction?" before a hit's own reaction starts. A forwarded hit is applied about
// 100 ms after it arrives, by which time our game has usually hit our Sora with the same attack and begun that
// reaction, so every hit looked like part of a combo and Once More fired constantly. Hits our game lands on our Sora
// therefore record the state just before them; a forwarded hit takes the oldest record of an own hit made up to
// kOwnHitLeadMs before it arrived (same attack), otherwise the current state (our game never saw that hit).
struct OwnHitSample {
    std::uint64_t ms;  // tick count when the own hit was seen
    bool inReaction;  // whether Sora was mid-reaction just before it
};
OwnHitSample g_ownHitLog[8];
int g_ownHitLogLen = 0;
std::uint32_t g_onceMoreDenied = 0;
using PlayerReactionFn = void(__fastcall*)(void* cls, std::uintptr_t actor, void* hit);
std::uint32_t g_ownReactBlocked = 0;
struct QueuedReaction {
    std::uint64_t arrivedMs;  // when the forwarded hit arrived
    int damage;               // HP to remove
    std::uint32_t info;       // HitMsg.info bits
    HitShape shape;           // knockback and reaction data from the host
};
constexpr int kReactionQueueCap = 8;
QueuedReaction g_reactionQueue[kReactionQueueCap];
int g_reactionQueueLen = 0;
std::uint32_t g_reactPlayedCount = 0, g_reactOwnCount = 0, g_reactSkippedCount = 0;

float __fastcall OnHitSpeedRead(void* record) {
    if (g_replayingShape != nullptr && record == g_replayingHit) return g_replayingShape->speed;
    return g_origHitSpeed(record);
}

void __fastcall OnHitPushVector(void* record, float* outA, float* outB) {
    const bool replayed = g_replayingShape != nullptr && record == g_replayingHit;
    if (replayed) {
        *outA = g_replayingShape->push[0];
        *outB = g_replayingShape->push[1];
    } else {
        g_origHitPush(record, outA, outB);
    }
}

// Fills `shape` from a hit record that landed in our game (host side, on the copy). The speed and push numbers
// come from the game's own getters.
void ReadHitVolume(std::uintptr_t hitAddr, HitShape& shape) {
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(hitAddr);
    std::memcpy(shape.dir, bytes, sizeof(shape.dir));
    shape.b24 = bytes[0x24];
    // Kind 5 is the heal path: the getters would read another object's handle there, so they are not called.
    if (bytes[0x27] == 5) return;
    HitSpeedFn getSpeed = g_origHitSpeed;
    if (getSpeed == nullptr) getSpeed = reinterpret_cast<HitSpeedFn>(GameBase() + kFnHitSpeed);
    HitPushFn getPush = g_origHitPush;
    if (getPush == nullptr) getPush = reinterpret_cast<HitPushFn>(GameBase() + kFnHitPush);
    void* const record = reinterpret_cast<void*>(hitAddr);
    shape.speed = getSpeed(record);
    getPush(record, &shape.push[0], &shape.push[1]);
}

void EnqueueReaction(int damage, std::uint32_t info, const HitShape& shape) {
    if ((info & kHitInfoValidBit) == 0) return;
    if (g_reactionQueueLen >= kReactionQueueCap) return;
    QueuedReaction& slot = g_reactionQueue[g_reactionQueueLen++];
    slot.arrivedMs = GetTickCount64();
    slot.damage = damage;
    slot.info = info;
    slot.shape = shape;
}

void ClearReplayState() {
    g_replayingHit = nullptr;
    g_replayingShape = nullptr;
}

// The game's own question in the reaction (exe+0x3D3015): is this body's kind (the object at its +0xC, +8) the light cycle?
bool OnLightCycle(std::uintptr_t body) {
    const std::uintptr_t kind = ResolveHandleAddress(WordAt(body + 0xC));
    return kind != 0 && WordAt(kind + 8) == 0x17;
}

// Writes the hit record the game's reaction code reads: direction, victim handle, the attack's row, the three info bytes, damage.
void FillReplayHit(std::uint8_t* hit, std::uintptr_t sora, const QueuedReaction& pending) {
    std::memcpy(hit, pending.shape.dir, sizeof(pending.shape.dir));
    using HandleOfFn = std::uint32_t(__fastcall*)(std::uintptr_t);
    const auto handleOf = reinterpret_cast<HandleOfFn>(GameBase() + kFnHandleOf);
    *reinterpret_cast<std::uint32_t*>(hit + 0x14) = handleOf(sora);
    // The attack's row: a player on a light cycle is thrown by its +0x2B (exe+0x4036F0), and a hit without a row faults there.
    if (const std::uintptr_t row = HitLandAttackRow(pending.shape.attack, pending.shape.variant))
        *reinterpret_cast<std::uint32_t*>(hit + kHitAttackRow) = handleOf(row);
    hit[0x24] = pending.shape.b24;
    hit[0x25] = static_cast<std::uint8_t>(pending.info & 0xFF);
    hit[0x26] = static_cast<std::uint8_t>((pending.info >> 8) & 0xFF);
    hit[0x27] = static_cast<std::uint8_t>((pending.info >> 16) & 0xFF);
    // A pull (Magnet) goes toward the body that pulls, which a hit from another game has not (exe+0x40FBF0 faults): a flinch.
    if (hit[0x26] == kReactionPull) hit[0x26] = hit[0x27] = kReactionFlinch;
    *reinterpret_cast<std::int32_t*>(hit + 0x28) = pending.damage;
}

// Starts the game's reaction for a hit record. While it runs, the speed and push hooks answer with the numbers
// of `shape`; the replay state is cleared again afterwards.
void StartReplayedReaction(std::uintptr_t sora, std::uint8_t* hit, const HitShape& shape) {
    if (*reinterpret_cast<const std::uint32_t*>(hit + kHitAttackRow) == 0 && OnLightCycle(sora)) return;
    g_replayingHit = hit;
    g_replayingShape = &shape;
    reinterpret_cast<PlayerReactionFn>(GameBase() + kFnPlayerReaction)(nullptr, sora, hit);
    ClearReplayState();
}

// Runs, on our Sora, the steps the game performs after a hit's damage: remap the status, flash the HUD, start the
// reaction. The hit record is built from the forwarded shape.
void StartQueuedReaction(std::uintptr_t sora, const QueuedReaction& r) {
    alignas(16) std::uint8_t hit[0x40] = {};
    FillReplayHit(hit, sora, r);

    const auto statusWord = [sora](std::uintptr_t off) { return WordAt(sora + off); };
    const std::uint32_t status = (statusWord(0xD10) | statusWord(0xD14)) & ~statusWord(0xD18);
    using StatusRemapFn = void(__fastcall*)(std::uint32_t, void*, std::uintptr_t);
    reinterpret_cast<StatusRemapFn>(GameBase() + kFnStatusRemap)(status, hit, sora);

    using ReactionClassFn = int(__fastcall*)(std::uint8_t);
    const int cls = reinterpret_cast<ReactionClassFn>(GameBase() + kFnReactionClass)(hit[0x26]);
    if (cls == 3 || cls == 4 || r.damage > 0) {
        int hudSlot = 2;
        if (cls == 3) hudSlot = 0;
        else if (cls == 4) hudSlot = 1;
        reinterpret_cast<void(__fastcall*)(std::uintptr_t)>(GameBase() + kFnHudHurt[hudSlot])(sora);
    }

    const int motionBefore = *reinterpret_cast<const std::int32_t*>(sora + 0x180);
    StartReplayedReaction(sora, hit, r.shape);
    g_replayTickMs = GetTickCount64();
    ++g_reactPlayedCount;
    LogLine("hit reaction: the host's hit (-%d, reaction %u, kind %u) played on our Sora: motion %d -> %d", r.damage,
        hit[0x26], hit[0x27], motionBefore, *reinterpret_cast<const std::int32_t*>(sora + 0x180));
}

// Plays one queued hit if our Sora is standing; a fault while playing clears the replay state again.
void ReplayIfStanding(const QueuedReaction& entry) {
    __try {
        const std::uintptr_t body = SoraBodyNow();
        std::uintptr_t stats = 0;
        if (body != 0) stats = *reinterpret_cast<const std::uintptr_t*>(body + kActorStatsOff);
        const bool standing = stats != 0 && *reinterpret_cast<const int*>(stats) > 0 && !KnockDownIsDown();
        if (!standing) {
            ++g_reactSkippedCount;
            return;
        }
        StartQueuedReaction(body, entry);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ClearReplayState();
        LogLine("hit reaction: exception playing the host's hit");
    }
}

// Once per frame: each queued forwarded hit is dropped (our own game already reacted to it, or our Sora is down)
// or played. The queue is empty afterwards.
void RunReactionTick() {
    if (g_reactionQueueLen == 0) return;
    for (int idx = 0; idx < g_reactionQueueLen; ++idx) {
        const QueuedReaction& entry = g_reactionQueue[idx];
        // Our own game's hit on our Sora at about the same time already produced a reaction there.
        if (g_ownHitTickMs + kOwnHitLeadMs >= entry.arrivedMs) {
            ++g_reactOwnCount;
            LogLine("hit reaction: the host's hit (-%d) not played: our own game hit our Sora too (%lld ms from its due time)",
                entry.damage, static_cast<long long>(g_ownHitTickMs) - static_cast<long long>(entry.arrivedMs));
            continue;
        }
        ReplayIfStanding(entry);
    }
    g_reactionQueueLen = 0;
}

// Hit comparison (the friend's game decides the hits its Sora takes): each hit the game applies to our own Sora or to the
// copy is logged together with its attacker, so the host's hits on the copy and the friend's own hits on its Sora can be
// lined up. Enabled unless KH2COOP_HIT_COMPARE=0.
bool g_hitCompareOn = true;
std::uint64_t g_motionLogFrame = 0;  // frame at which our Sora's motion is logged (shows a local hit's reaction)
int g_motionSeenAtHit = -1;

void TraceHitComparison(std::uintptr_t victimAddr, std::uintptr_t hitAddr) {
    if (!g_hitCompareOn) return;
    __try {
        const bool onOurSora = victimAddr == SoraBodyNow();
        const bool onCopy = victimAddr != 0 && victimAddr == g_copyActor;
        const int peer = victimAddr != 0 && !onOurSora ? PartyPeerForActor(victimAddr) : -1;
        if (!onOurSora && !onCopy && peer < 0) return;
        const std::uintptr_t attacker = ResolveHandleAddress(WordAt(hitAddr + 0x10));
        if ((onCopy || peer >= 0) && g_stormOriginLog == 1) {  // every tracked copy, the attacker's own state
            const std::uintptr_t attack = ResolveHandleAddress(WordAt(hitAddr + 0x20));
            storm_origin::HitSample hs;
            hs.victimMotion = *reinterpret_cast<const std::int32_t*>(victimAddr + 0x180);
            hs.kind = ByteAt(hitAddr + 0x27);
            if (attacker) {
                hs.attackerMotion = *reinterpret_cast<const std::int32_t*>(attacker + 0x180);
                hs.attackerClock = *reinterpret_cast<const float*>(attacker + 0x19C);
                hs.distance = storm_origin::Distance2D(reinterpret_cast<const float*>(attacker + kActorEntityOff + kEntityPosOff),
                                                       reinterpret_cast<const float*>(victimAddr + kActorEntityOff + kEntityPosOff));
            }
            if (attack) {
                hs.attackRec13 = static_cast<std::uint8_t>(ByteAt(attack + 0x13));
                hs.attackRec14 = static_cast<std::uint8_t>(ByteAt(attack + 0x14));
            }
            g_lastCopyHitClock = hs.attackerClock;
            g_lastCopyHitDist = hs.distance;
            storm_origin::Summary closed;
            if (storm_origin::TallyNote(g_originTally[peer >= 0 ? (peer & 7) + 1 : 0], GetTickCount64(), hs, closed))
                LogOriginSummary(peer >= 0 ? (peer & 7) + 1 : 0, closed);
        }
        const std::uintptr_t row = attacker ? *reinterpret_cast<const std::uintptr_t*>(attacker + 0x918) : 0;
        const char* model = IsObjectEntry(row) ? reinterpret_cast<const char*>(row + 8) : "?";
        const int motion = *reinterpret_cast<const std::int32_t*>(victimAddr + 0x180);
        if (!onOurSora && !onCopy) {  // a party peer's copy: only the origin tally above, no other lines
            int n = 0;
            for (; n < 32 && model[n]; ++n) g_lastCopyHitBy[n] = model[n];
            g_lastCopyHitBy[n] = 0;
            return;
        }
        const unsigned long long attackerRva = attacker ? attacker - GameBase() : 0;
        if (onCopy) {
            int n = 0;
            for (; n < 32 && model[n]; ++n) g_lastCopyHitBy[n] = model[n];
            g_lastCopyHitBy[n] = 0;
            g_lastCopyHitKind = ByteAt(hitAddr + 0x27);
            g_lastCopyHitMotion = attacker ? *reinterpret_cast<const std::int32_t*>(attacker + 0x180) : -1;
            if (!HitLogPass(g_gateCopyCompare, "hit compare on the copy")) return;
        }
        LogLine("hit compare: on %s: %d raw, stat %u, kind %u, reaction %u, by %.32s (exe+0x%llX), motion %d",
            onOurSora ? "our Sora" : "the copy", static_cast<std::int32_t>(WordAt(hitAddr + 0x28)),
            ByteAt(hitAddr + 0x25), ByteAt(hitAddr + 0x27), ByteAt(hitAddr + 0x26), model, attackerRva, motion);
        if (onOurSora) {
            g_motionSeenAtHit = motion;
            g_motionLogFrame = g_puppetFrame + 8;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Notes whether our Sora was mid-reaction just before one of our own game's hits on it (read later when a
// forwarded hit asks for the Once More rule). The note list keeps the newest 8.
void NoteOwnHit(std::uintptr_t victim) {
    __try {
        if (g_ownHitLogLen == 8) {
            std::memmove(g_ownHitLog, g_ownHitLog + 1, 7 * sizeof(OwnHitSample));
            --g_ownHitLogLen;
        }
        using InReactionFn = bool(__fastcall*)(std::uintptr_t);
        const bool inReaction = reinterpret_cast<InReactionFn>(GameBase() + kFnInReaction)(victim);
        g_ownHitLog[g_ownHitLogLen++] = {g_ownHitTickMs, inReaction};
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Reads a hit the game is about to apply to the copy. True when it is a not-yet-applied HP hit from an attack
// that is not on the game's heal path and has damage left to send; then raw, info and shape are filled.
// Any fault answers false.
bool CaptureForwardedHit(std::uintptr_t h, int& raw, std::uint32_t& info, HitShape& shape) {
    __try {
        const std::uintptr_t attack = ResolveHandleAddress(WordAt(h + kHitAttackRow));
        if ((WordAt(h + 0x18) & 2) != 0) return false;
        if (ByteAt(h + 0x25) != 0) return false;
        if (attack == 0) return false;
        if (static_cast<std::uint8_t>(ByteAt(attack + 4) - 5) < 2) return false;
        raw = static_cast<std::int32_t>(WordAt(h + 0x28));
        if (raw <= 0) return false;
        info = kHitInfoValidBit | ByteAt(h + 0x25) | (static_cast<std::uint32_t>(ByteAt(h + 0x26)) << 8) |
               (static_cast<std::uint32_t>(ByteAt(h + 0x27)) << 16);
        if (ByteAt(attack + 0x12) & 0x20) info |= kHitInfoNoSurviveBit;
        const std::uintptr_t attacker = ResolveHandleAddress(WordAt(h + 0x10));
        if (attacker && (WordAt(attacker + 0x6C8) & 0x80)) info |= kHitInfoAttackerBit;
        ReadHitVolume(h, shape);
        shape.attack = WordAt(attack);
        shape.variant = ByteAt(attack + 0x25);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

// Marks a hit's own reaction as already done (bit 0 of the flags word at +0x18) so it is not played again.
void MarkReactionDone(std::uintptr_t h, std::uint64_t sinceReplayMs) {
    __try {
        std::uint32_t& flagWord = *reinterpret_cast<std::uint32_t*>(h + 0x18);
        if (flagWord & 1) return;
        flagWord |= 1;
        ++g_ownReactBlocked;
        LogLine("hit reaction: our own game's reaction %llu ms after a replayed one: not played (the same attack)",
            static_cast<unsigned long long>(sinceReplayMs));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Berserking (endless_combo.cpp) remembers which enemy each attacker hit last: its finisher comes when that enemy
// is at its last HP.
void NoteHitForCombo(std::uintptr_t h, std::uintptr_t victim) {
    __try {
        EndlessComboNoteHit(ResolveHandleAddress(WordAt(h + 0x10)), victim);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// The game's hit apply, as seen in the host's game for a hit on the copy. The copy shares our Sora's stat record, so the
// game's survive rules would trim the damage using OUR HP and abilities, and a hit trimmed to 0 would never reach the
// stat-change hook. The raw damage and the hit's details therefore go to the friend, whose game applies the same rules to
// its own Sora (ApplyOwnSoraHitRules). The game's own apply still runs here; its HP change on the copy is blocked.
//
// A copy held for a file move (only its own update is skipped) still takes hits from the game's attack pass, and the class
// reaction (exe+0x3D2FE0 -> 3D43B0 -> 3C7D30) reads its motion controller, which names the old places until the layout is
// repaired (crash at exe+0x3A6425). So only the reaction is left out, by marking it done (hit+0x18 bit 0, the first test
// of the reaction) before the apply. KH2COOP_HELD_HIT_GUARD: 0 off, 1 held actors (default), 2 also log a copy whose
// controller names no live file start (log only).
int HeldHitGuardMode() {
    static const int mode = SettingInt("KH2COOP_HELD_HIT_GUARD", 1);
    return mode;
}
unsigned g_heldHitsSkipped = 0, g_heldEntryOnly = 0, g_heldEntryViaApply = 0, g_staleControllerHits = 0, g_heldHitFaults = 0;

void GuardHeldHit(std::uintptr_t v, std::uintptr_t h, int peer, bool trackedRemote, bool own) {
    const int mode = HeldHitGuardMode();
    if (mode <= 0 || v == 0 || h == 0) return;
    __try {
        const bool held = FormSkinActorPending(v);
        const bool stale = !held && mode >= 2 && trackedRemote && FormSkinControllerStale(v);
        const hit_hold::Verdict verdict = hit_hold::HeldHitVerdict(held, own, mode, stale);
        if (verdict == hit_hold::Verdict::Leave) return;
        std::uint32_t& flags = *reinterpret_cast<std::uint32_t*>(h + 0x18);
        if (verdict == hit_hold::Verdict::LogStale) {
            if (hit_hold::ShouldLog(++g_staleControllerHits))
                LogLine("hit on the copy %p (peer %d): its motion controller names no live file start, the reaction goes on "
                        "(log only; total %u)", reinterpret_cast<void*>(v), peer, g_staleControllerHits);
            return;
        }
        if (!hit_hold::NewlySkipped(flags, verdict)) return;
        flags = hit_hold::FlagsAfter(flags, verdict);
        if (hit_hold::ShouldLog(++g_heldHitsSkipped))
            LogLine("hit on the held copy %p (peer %d): reaction left out until its files are repaired (total %u)",
                    reinterpret_cast<void*>(v), peer, g_heldHitsSkipped);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (++g_heldHitFaults <= 8) LogLine("hit on actor %p: the held-copy check faulted (total %u)",
                                            reinterpret_cast<void*>(v), g_heldHitFaults);
    }
}

// The reaction's own entry: the same test for a hit that does not come through OnApplyHit (counted apart, to show any
// path the apply hook does not cover).
void __fastcall OnReactionEntry(std::uintptr_t actor, std::uint32_t* hit) {
    const int mode = HeldHitGuardMode();
    if (mode > 0 && actor != 0 && hit != nullptr) {
        __try {
            const hit_hold::EntryDoor door =
                hit_hold::ClassifyEntry(FormSkinActorPending(actor), actor == SoraBodyNow(), mode, hit[6]);
            if (door == hit_hold::EntryDoor::EntryOnly) {
                hit[6] = hit_hold::FlagsAfter(hit[6], hit_hold::Verdict::SkipReaction);
                if (hit_hold::ShouldLog(++g_heldEntryOnly))
                    LogLine("reaction on the held actor %p reached the reaction entry WITHOUT the hit apply: left out ("
                            "entry-only total %u, via the apply %u)", reinterpret_cast<void*>(actor), g_heldEntryOnly,
                            g_heldEntryViaApply);
            } else if (door == hit_hold::EntryDoor::ViaApply) {
                ++g_heldEntryViaApply;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            if (++g_heldHitFaults <= 8) LogLine("reaction entry %p: the held-actor check faulted",
                                                reinterpret_cast<void*>(actor));
        }
    }
    g_origReactionEntry(actor, hit);
}

// The script native exe+0x431C40 -> exe+0x3D4260 (a reaction + knockback on the actor a script names) does not pass the
// hit apply or the reaction entry. Same test: a held victim (not our own Sora) gets no flinch (hit+0x18 bit 0 set so a
// script polling it does not wait). The first 16 log lines name the caller. Same switch, KH2COOP_HELD_HIT_GUARD.
unsigned g_nativeDoorSkipped = 0, g_nativeDoorCalls = 0;
void __fastcall OnReactPicker(std::uintptr_t actor, std::uint32_t* hit, float f) {
    ++g_nativeDoorCalls;
    if (HeldHitGuardMode() > 0 && actor != 0 && hit != nullptr) {
        __try {
            if (held_reader::NativeDoor(FormSkinActorPending(actor), actor == SoraBodyNow(), HeldHitGuardMode())) {
                hit[6] = held_reader::NativeFlagsAfter(hit[6]);
                if (hit_hold::ShouldLog(++g_nativeDoorSkipped))
                    LogLine("reaction picker (script native door) on the held actor %p: left out (caller exe+0x%llX; "
                            "total %u of %u calls)", reinterpret_cast<void*>(actor),
                            static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - GameBase()),
                            g_nativeDoorSkipped, g_nativeDoorCalls);
                return;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            if (++g_heldHitFaults <= 8) LogLine("reaction picker %p: the held-actor check faulted",
                                                reinterpret_cast<void*>(actor));
        }
    }
    g_origReactPicker(actor, hit, f);
}

// The set lookup answers -1 for a stale entry (a decode of an unmapped handle slot) and exe+0x3C7D30 hands it to BarFind,
// which faults (exe+0x3A6425). Fast path = one compare. Which junk results are made 0 ("not in the set") is decided by
// SetLookupVerdict (held_reader_rules.hpp). KH2COOP_SET_LOOKUP_GUARD=0 turns the hook off.
int SetLookupGuardMode() {
    static const int mode = SettingInt("KH2COOP_SET_LOOKUP_GUARD", 1);
    return mode;
}
unsigned g_setLookupSanitized = 0, g_setLookupCounted = 0, g_setLookupJunkSet = 0, g_setLookupFaults = 0, g_setLookupOpenSites = 0;
__declspec(noinline) std::uintptr_t SetLookupJunk(std::uintptr_t raw, std::uintptr_t set, int index, std::uintptr_t ret) {
    const auto rva = static_cast<std::uint64_t>(ret - GameBase());
    const bool hold = FormSkinAnyHeld();
    const held_reader::SetVerdict v = held_reader::SetLookupVerdict(raw, SetLookupGuardMode(), hold, held_reader::IsDerefSite(rva));
    if (v == held_reader::SetVerdict::Keep) return raw;
    const unsigned n = v == held_reader::SetVerdict::Sanitize ? ++g_setLookupSanitized : ++g_setLookupCounted;
    if (hit_hold::ShouldLog(n))
        LogLine("motion set lookup (set %p, index %d) returned %p%s: %s (caller exe+0x%llX, a hold is %s, "
                "sanitized %u, counted only %u)", reinterpret_cast<void*>(set), index, reinterpret_cast<void*>(raw),
                raw == ~std::uintptr_t{0} ? " (-1, an unmapped handle slot)" : "",
                v == held_reader::SetVerdict::Sanitize ? "no clip" : "left as it is (live actor?)",
                static_cast<unsigned long long>(rva), hold ? "open" : "not open", g_setLookupSanitized, g_setLookupCounted);
    return static_cast<std::uintptr_t>(held_reader::ResultAfter(raw, v));
}
// The original runs under SEH (table based: no cost on the happy path). A fault is logged and counted, never silent.
bool CallOrigSetLookup(std::uintptr_t set, int index, std::uintptr_t* out) {
    __try {
        *out = g_origSetLookup(set, index);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
__declspec(noinline) std::uintptr_t SetLookupBadSet(std::uintptr_t set, int index, std::uintptr_t ret, bool faulted) {
    const auto rva = static_cast<unsigned long long>(ret - GameBase());
    const unsigned n = faulted ? ++g_setLookupFaults : ++g_setLookupJunkSet;
    if (hit_hold::ShouldLog(n))
        LogLine("motion set lookup (set %p, index %d): %s, answered 0 (caller exe+0x%llX, junk sets %u, faults %u)",
                reinterpret_cast<void*>(set), index, faulted ? "the game's lookup FAULTED" : "the set pointer is junk, the game's lookup was not called",
                rva, g_setLookupJunkSet, g_setLookupFaults);
    return 0;
}
std::uintptr_t GuardedSetLookup(std::uintptr_t set, int index, std::uintptr_t ret, int mode) {
    if (held_reader::SetArgGuarded(set, mode)) return SetLookupBadSet(set, index, ret, false);
    std::uintptr_t r = 0;
    if (mode > 0) {
        if (!CallOrigSetLookup(set, index, &r)) return SetLookupBadSet(set, index, ret, true);
    } else {
        r = g_origSetLookup(set, index);
    }
    if (!held_reader::IsJunkPointer(r)) return r;
    return SetLookupJunk(r, set, index, ret);
}
// The answer for a caller that reads the clip without a test when there is no clip to read.
__declspec(noinline) std::uintptr_t SetLookupNoClip(std::uintptr_t clip, std::uintptr_t set, int index, std::uint64_t rva) {
    alignas(16) static const std::uint8_t emptyBar[0x10] = {'B', 'A', 'R', 1};
    if (hit_hold::ShouldLog(++g_setLookupOpenSites))
        LogLine("motion set lookup (set %p, index %d): the clip %p is not in memory: the caller exe+0x%llX gets none (%u so far)",
                reinterpret_cast<void*>(set), index, reinterpret_cast<void*>(clip), static_cast<unsigned long long>(rva), g_setLookupOpenSites);
    return held_reader::TriesOtherSet(rva) ? 0 : reinterpret_cast<std::uintptr_t>(emptyBar);
}
std::uintptr_t __fastcall OnSetLookup(std::uintptr_t set, int index) {
    const int mode = SetLookupGuardMode();
    const auto ret = reinterpret_cast<std::uintptr_t>(_ReturnAddress());
    const std::uintptr_t clip = GuardedSetLookup(set, index, ret, mode);
    const auto rva = static_cast<std::uint64_t>(ret - GameBase());
    if (mode <= 0 || mode >= 3 || !held_reader::IsKnownUntestedSite(rva) || MotionClipLoaded(clip)) return clip;
    return SetLookupNoClip(clip, set, index, rva);
}

// Debug test only (KH2COOP_DEBUG=1 + KH2COOP_TEST_STALE_ON_HOLD=1): when a hold is open, calls the game's own set lookup
// (through our hook, so the guard is in the path) on a fake BAR whose one entry (type 9) names an unmapped handle slot.
// Without the guard (KH2COOP_SET_LOOKUP_GUARD=0) the game's answer is logged raw (-1 expected; a fault is logged too);
// with it the hook's "motion set lookup ... returned" line appears and the answer is 0. At most 4 times, 1 s apart.
bool CallSetLookupGuarded(std::uintptr_t set, std::uintptr_t* out) {
    __try {
        *out = reinterpret_cast<SetLookupFn>(GameBase() + kFnSetLookup)(set, 0);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}
void StaleOnHoldSelfTest() {
    static const bool on = SettingInt("KH2COOP_DEBUG", 0) == 1 && SettingInt("KH2COOP_TEST_STALE_ON_HOLD", 0) == 1;
    static unsigned runs = 0;
    static std::uint64_t lastMs = 0;
    if (!on || runs >= 4 || g_origSetLookup == nullptr) return;
    const std::uint64_t now = GetTickCount64();
    if (now - lastMs < 1000) return;
    lastMs = now;
    ++runs;
    alignas(16) static std::uint8_t bar[0x40] = {'B', 'A', 'R', 1, 1, 0, 0, 0};  // magic, count 1
    *reinterpret_cast<std::uint16_t*>(bar + 0x10) = 9;                              // entry: type 9, dup 0
    std::memcpy(bar + 0x14, "tst", 4);
    *reinterpret_cast<std::uint32_t*>(bar + 0x18) = 0x7E000001;  // offset = handle, slot 63 of the table
    std::uintptr_t answer = 1;
    if (CallSetLookupGuarded(reinterpret_cast<std::uintptr_t>(bar), &answer))
        LogLine("stale-on-hold self-test %u: the game's set lookup on a fake BAR answered %p (guard mode %d)",
                runs, reinterpret_cast<void*>(answer), SetLookupGuardMode());
    else
        LogLine("stale-on-hold self-test %u: the game's set lookup FAULTED on the fake BAR (guard mode %d)", runs,
                SetLookupGuardMode());
}

// Host: a boss that runs a reaction command for one player takes the other players' hits without being staggered out of it
// (the prologue's Axel: every duel ended with the other player's next swing). The damage stays, only the reaction is left out.
unsigned g_duelHitsKept = 0;
bool KeepBossInCommand(std::uintptr_t v, std::uintptr_t h) {
    if (!NetLinkIsHost() || v == 0 || h == 0) return false;
    __try {
        const std::uintptr_t player = CommandShareHeldBy(v);
        if (player == 0) return false;
        const std::uintptr_t attacker = ResolveHandleAddress(WordAt(h + 0x10));
        if (rc_rules::RcHitKeepsStagger(player, attacker, attacker == SoraBodyNow() || IsPlayerCopy(attacker))) return false;
        std::uint32_t& flags = *reinterpret_cast<std::uint32_t*>(h + 0x18);
        if ((flags & hit_hold::kReactionDoneBit) == 0 && hit_hold::ShouldLog(++g_duelHitsKept))
            LogLine("reaction sync: a hit of another player on %s does not stagger it while its reaction command runs (total %u)",
                    LabelForAddress(v), g_duelHitsKept);
        flags |= hit_hold::kReactionDoneBit;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool IsOwnSwing(std::uintptr_t hit) {
    __try {
        const std::uintptr_t attacker = ResolveHandleAddress(WordAt(hit + 0x10));
        return attacker != 0 && attacker == SoraBodyNow();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// An enemy's script hears of every hit (its damage event) and picks its own answer: Axel left the duel for a dodge or a guard.
// For such a hit it hears nothing: the game skips the event for an enemy without a script.
void __fastcall OnEnemyHitLanded(std::uintptr_t enemy, std::uintptr_t hit) {
    if (!HitLandBegin(enemy, hit)) return;  // this swing of a friend's copy was already made to land (hit_land.cpp)
    HitDetails details{};
    if (HitLandCurrent(enemy, details)) HostWorldClaimTouch(enemy, details, IsOwnSwing(hit));
    if (!KeepBossInCommand(enemy, hit)) {
        g_origEnemyHitLanded(enemy, hit);
        HitLandEnd(enemy, hit);
        return;
    }
    auto& script = *reinterpret_cast<std::uintptr_t*>(enemy + kActorScriptVm);
    const std::uintptr_t kept = script;
    script = 0;
    __try {
        g_origEnemyHitLanded(enemy, hit);
    } __finally {
        script = kept;
    }
    HitLandEnd(enemy, hit);
}

// Host: our swing on an enemy whose script holds a friend may not kill it, as LimitClaimedDamage rules for a friend's hit.
void NoteHitOnHolder(std::uintptr_t v, std::uintptr_t h) {
    g_hitSpares = 0;
    if (!NetLinkIsHost() || v == 0 || h == 0) return;
    __try {
        const std::uintptr_t hooked = GrabShareHookedActor(v, true);
        const std::uintptr_t held = hooked ? hooked : CommandShareHeldBy(v);
        if (held == 0) return;
        const std::uintptr_t attacker = ResolveHandleAddress(WordAt(h + 0x10));
        if (attacker == SoraBodyNow() && attacker != held) g_hitSpares = v;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// A friend's Donald plays the host's spells for show (ally_moves.cpp).
bool MirroredAllyHits(std::uintptr_t hit) {
    __try {
        return !NetLinkIsHost() && HostWorldSkipAi(ResolveHandleAddress(WordAt(hit + 0x10)));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// The game notes who hit an enemy, not who hit our Sora; the damage rule (HostWorldBlocksDamage) asks for both.
void NoteOwnHitter(std::uintptr_t sora, std::uintptr_t hit) {
    __try {
        HostWorldAttackerRecorded(sora, ResolveHandleAddress(WordAt(hit + 0x10)));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

void __fastcall OnApplyHit(void* victim, void* hit) {
    const auto v = reinterpret_cast<std::uintptr_t>(victim);
    const auto h = reinterpret_cast<std::uintptr_t>(hit);
    TraceHitComparison(v, h);
    const bool own = v != 0 && v == SoraBodyNow();
    if (own) g_ownHitTickMs = GetTickCount64();
    if (own && !NetLinkIsHost()) {
        NoteOwnHit(v);
        NoteOwnHitter(v, h);
    }

    int raw = 0;
    std::uint32_t info = 0;
    HitShape shape {};
    const int actorPeer = PartyPeerForActor(v);
    PeerPose actorPose{};
    const bool poseFresh = actorPeer < 0 || PartyPlayerPoseForActor(v, actorPose);
    const bool trackedRemote = IsPlayerCopy(v);
    const bool actorDriven = actorPeer >= 0 ? poseFresh : g_driving;
    bool send = false;
    if (g_hitForwarding && actorDriven && trackedRemote && !HostWorldHostPresent())
        send = CaptureForwardedHit(h, raw, info, shape);
    if (send) {
        if (actorPeer >= 0) NetLinkSendHitTo(actorPeer, raw, 0, static_cast<int>(info), &shape);
        else NetLinkSendHit(raw, 0, static_cast<int>(info), &shape);
    }
    g_insideCopyHit = send;
    g_mirroredAllyHit = MirroredAllyHits(h);
    KeepBossInCommand(v, h);
    NoteHitOnHolder(v, h);
    GuardHeldHit(v, h, actorPeer, trackedRemote, own);  // after the send: the owner gets the damage either way
    g_origApplyHit(victim, hit);
    g_insideCopyHit = false;
    g_mirroredAllyHit = false;
    g_hitSpares = 0;
    NoteHitForCombo(h, v);

    // Our own game's hit on our Sora shortly after we played the host's one is the same attack seen late.
    const std::uint64_t sinceReplay = GetTickCount64() - g_replayTickMs;
    if (own && !NetLinkIsHost() && g_replayTickMs && sinceReplay < kOwnHitLagMs)
        MarkReactionDone(h, sinceReplay);
}

// Which of the protection check's actor-free terms holds, as text: when none of our Sora's own fields does, one of these
// made the check say protected.
void DescribeWorldProtection(char* out, int outLen) {
    std::uint32_t handle = 0, mode = 0;
    int event = -1;
    __try {
        const std::uintptr_t base = GameBase();
        const auto block = reinterpret_cast<std::uintptr_t(__fastcall*)(int, int)>(base + kFnKeyedBlock)(0x10002, 0xC);
        handle = block ? WordAt(block + 4) : 0;
        mode = WordAt(base + kWorldModeWord);
        const std::uintptr_t ev = *reinterpret_cast<const std::uintptr_t*>(base + kEventObject);
        const std::uintptr_t script = ev ? *reinterpret_cast<const std::uintptr_t*>(ev + 0x48) : 0;
        event = !ev ? 0 : (script ? ((ByteAt(script + 2) & 1) ? 2 : 1) : 1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        std::snprintf(out, outLen, "the world terms could not be read");
        return;
    }
    std::snprintf(out, outLen, "block 0x10002 handle %08X, world mode %08X%s, event %s", handle, mode,
                  (mode & 2) ? " (bit 1)" : "", event == 0 ? "none" : (event == 2 ? "on, protects" : "on"));
}

// Reflect's slot is one per game, and the player protection check reads any value in it as "protected" for every player
// actor. In co-op the other player's copy casts that player's Reflect in our game too (motion_mirror.cpp
// CastRemoteSpell), so their barrier would protect our own Sora. The hooked check counts the slot only for the barrier's
// caster; any other player actor gets the rest of the check (exe+0x3D65A0). Only player actors we know (our Sora, a
// player's copy) are judged this way, as asker and as caster; anyone else, an empty slot and an unknown caster are left
// to the game. The slot is single, so another player's echoed Reflect cast during ours takes it over: our Sora keeps its
// own barrier for its length (TrackReflectSlot). KH2COOP_REFLECT_OWN_ONLY=0 leaves the check alone.
bool IsKnownPlayerActor(std::uintptr_t actor) {
    return actor != 0 && (actor == *reinterpret_cast<const std::uintptr_t*>(GameBase() + kListHead) ||
                          IsPlayerCopy(actor));
}

std::uintptr_t ReflectSlotCaster() {
    __try {
        const std::uintptr_t base = GameBase();
        const auto block = reinterpret_cast<std::uintptr_t(__fastcall*)(int, int)>(base + kFnKeyedBlock)(0x10002, 0xC);
        const std::uint32_t packed = block ? WordAt(block + 4) : 0;
        const std::uintptr_t slot = packed ? ResolveHandleAddress(packed) : 0;
        if (!slot) return 0;
        const std::uintptr_t caster = *reinterpret_cast<const std::uintptr_t*>(slot + kReflectSlotCasterOff);
        return IsKnownPlayerActor(caster) ? caster : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// Our own barrier's start, while the slot is ours or was taken over by another player's cast during it (0 = none). The
// slot holds a barrier for 0.92 s, from about 0.12 s to 1.04 s after the cast.
std::uint64_t g_ownReflectSince = 0;
bool g_slotWasOurs = false;
constexpr std::uint64_t kOwnBarrierMs = 950;

// Every frame (NoteOwnProtection): when the slot turns ours, our barrier starts; when it empties, it is over.
void TrackReflectSlot(std::uintptr_t sora, std::uint64_t now) {
    const std::uintptr_t caster = ReflectSlotCaster();
    const bool ours = caster != 0 && caster == sora;
    if (ours && !g_slotWasOurs) g_ownReflectSince = now;
    if (caster == 0 && !ours) {
        __try {
            const auto block = reinterpret_cast<std::uintptr_t(__fastcall*)(int, int)>(GameBase() + kFnKeyedBlock)(0x10002, 0xC);
            if (block && WordAt(block + 4) == 0) g_ownReflectSince = 0;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    g_slotWasOurs = ours;
}

bool ReflectSlotHeldByOther(std::uintptr_t actor) {
    const std::uintptr_t caster = ReflectSlotCaster();
    if (caster == 0 || caster == actor || !IsKnownPlayerActor(actor)) return false;
    const bool ourSora = actor == *reinterpret_cast<const std::uintptr_t*>(GameBase() + kListHead);
    if (ourSora && g_ownReflectSince != 0 && GetTickCount64() - g_ownReflectSince < kOwnBarrierMs) return false;
    return true;
}

bool __fastcall OnPlayerProtected(void* cls, std::uintptr_t actor) {
    const bool game = g_origPlayerProtected(cls, actor);
    if (!game || !ReflectSlotHeldByOther(actor)) return game;
    return reinterpret_cast<ActorProtectedFn>(GameBase() + kFnProtectedRest)(actor);
}

bool __fastcall OnActorProtected(std::uintptr_t actor) {
    const bool game = g_origActorProtected(actor);
    if (!game || !ReflectSlotHeldByOther(actor)) return game;
    return reinterpret_cast<ActorProtectedFn>(GameBase() + kFnProtectedRest)(actor);
}

// What protects our Sora now, as bits: kProtect9B8 (+0x9B8 bit 2), kProtectFlags (one of its can't-be-hit states,
// exe+0x3D3570), kProtect126 (+0x126 bit 0, a Limit), kProtectTimer (the invincibility timer +0xD70), kProtectGame (the
// game's player protection check exe+0x3A7360, which holds the others plus world terms such as Reflect's barrier).
// Protected when kProtect9B8 or kProtectGame is set.
constexpr unsigned kProtect9B8 = 1, kProtectFlags = 2, kProtect126 = 4, kProtectTimer = 8, kProtectGame = 16;
static_assert(kProtect9B8 == storm_origin::kBit9B8 && kProtectFlags == storm_origin::kBitFlags && kProtect126 == storm_origin::kBitLimit126 &&
              kProtectTimer == storm_origin::kBitTimer && kProtectGame == storm_origin::kBitGame,
              "puppet.cpp protection bits must match storm_origin_rules.hpp");
unsigned g_ownerLines = 0;  // owner can't-be-hit lines per run, capped at 300 like the origin summaries
unsigned SoraProtectionBits(std::uintptr_t sora) {
    using SoraPredicate = bool(__fastcall*)(std::uintptr_t);
    unsigned bits = 0;
    if (reinterpret_cast<SoraPredicate>(GameBase() + kProtectedFlags)(sora)) bits |= kProtectFlags;
    if (ByteAt(sora + 0x126) & 1) bits |= kProtect126;
    if (*reinterpret_cast<const float*>(sora + 0xD70) > 0.0f) bits |= kProtectTimer;
    if (WordAt(sora + 0x9B8) & 4) bits |= kProtect9B8;
    if (reinterpret_cast<bool(__fastcall*)(void*, std::uintptr_t)>(GameBase() + kPlayerProtected)(nullptr, sora))
        bits |= kProtectGame;
    return bits;
}

bool ProtectionBitsProtect(unsigned bits) { return (bits & (kProtect9B8 | kProtectGame)) != 0; }

// A hit the host's game lands on our copy reaches us late: the host's game shows our pose one playback delay late, the
// hit crosses the network, then waits our own playback delay (ApplyPendingHits). Judged only by our Sora's state when it
// is applied, a hit that lands near the end of a protection (Reflect's barrier, a Limit, a dodge roll's invincibility)
// would be judged after it has ended. So our Sora's protection is sampled every frame here while a peer is linked, and a
// forwarded hit is also judged at the moment the host's game saw our pose: its arrival minus the playback delay and the
// round trip (ProtectedWhenHit). A protection that began within kHitCausedMs of a hit on us (our own game's, or a
// forwarded one applied here) is that hit's own invincibility: it runs on the time we applied the hit, not the host's, so
// it is never used for this (the apply-time check above still sees it).
// KH2COOP_HIT_LAG_MS: -1 (default) = the playback delay plus the round trip, at most 400 ms; 0 = off; N = N ms.
struct ProtectionSample {
    std::uint64_t ms;
    std::uintptr_t sora;
    unsigned bits;
    bool usable;  // protected, and not by the invincibility of a hit on us
};
constexpr int kProtectionSamples = 256;  // two seconds and more of frames
ProtectionSample g_protection[kProtectionSamples] {};
int g_protectionNext = 0;
std::uintptr_t g_protectionSora = 0;  // the Sora the ring holds (it is emptied for another one)
int g_hitLagSetting = -2;  // -2 = not read yet
int g_protectionProbe = -1;  // KH2COOP_REFLECT_PROBE: log when our Sora's protection turns on and off
bool g_protectionWasOn = false;
bool g_protectionFromHit = false;  // the current protection began right after a hit on us
std::uint64_t g_peerHitLandedMs = 0;  // a forwarded hit last landed on our Sora (ApplyOnePeerHit)
constexpr std::uint64_t kHitCausedMs = 300;  // a protection starting this soon after a hit on us is that hit's
constexpr std::uint64_t kSampleNearMs = 16;  // a sample this far after the moment still counts (the tick's grain)
constexpr std::uint64_t kSampleOldMs = 250;  // the newest sample before the moment must be this recent

bool HitLagOn() {
    if (g_hitLagSetting == -2) g_hitLagSetting = SettingInt("KH2COOP_HIT_LAG_MS", -1);
    return g_hitLagSetting != 0;
}

// How long before a forwarded hit reached us the host's game saw our pose (0 = the judgement is off).
int HitLagMs() {
    if (!HitLagOn()) return 0;
    if (g_hitLagSetting > 0) return g_hitLagSetting > 1000 ? 1000 : g_hitLagSetting;
    const int lag = NetLinkHitLagMs();
    return lag < 0 ? 0 : (lag > 400 ? 400 : lag);
}

bool ProtectionProbeOn() {
    if (g_protectionProbe < 0) g_protectionProbe = SettingInt("KH2COOP_REFLECT_PROBE", 0) == 1 ? 1 : 0;
    return g_protectionProbe == 1;
}

const char* ProbeActorLabel(std::uintptr_t actor) {
    if (!actor) return "none";
    if (actor == *reinterpret_cast<const std::uintptr_t*>(GameBase() + kListHead)) return "our Sora";
    if (IsPlayerCopy(actor)) return "a player copy";
    return "other";
}

// Research (probe on): the object in Reflect's slot and its caster (+0xE0).
void DescribeProtectObject(char* out, int outLen) {
    out[0] = 0;
    __try {
        const std::uintptr_t base = GameBase();
        const auto block = reinterpret_cast<std::uintptr_t(__fastcall*)(int, int)>(base + kFnKeyedBlock)(0x10002, 0xC);
        const std::uint32_t packed = block ? WordAt(block + 4) : 0;
        const std::uintptr_t slot = packed ? ResolveHandleAddress(packed) : 0;
        if (!slot) return;
        const std::uintptr_t caster = *reinterpret_cast<const std::uintptr_t*>(slot + kReflectSlotCasterOff);
        std::snprintf(out, outLen, "Reflect's slot object %p (vtable exe+0x%llX), caster %p (%s)",
                      reinterpret_cast<void*>(slot),
                      static_cast<unsigned long long>(*reinterpret_cast<const std::uintptr_t*>(slot) - base),
                      reinterpret_cast<void*>(caster), ProbeActorLabel(caster));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        std::snprintf(out, outLen, "Reflect's slot object unreadable");
    }
}

// Every frame, after our Sora's own update: its protection now, for ProtectedWhenHit.
void NoteOwnProtection(std::uintptr_t a) {
    if (a != *reinterpret_cast<const std::uintptr_t*>(GameBase() + kListHead)) return;
    const bool linked = NetLinkPeerAgeMs() <= 10000;
    if (g_origPlayerProtected && linked) TrackReflectSlot(a, GetTickCount64());
    if (g_stormOriginLog == 1 && linked) {  // the owner's own can't-be-hit states, so a copy's storm can be compared with them
        static std::uint64_t lastSampleMs = 0;
        const std::uint64_t nowMs = GetTickCount64();
        if (nowMs >= lastSampleMs + 100) {
            lastSampleMs = nowMs;
            __try {
                const unsigned bits = SoraProtectionBits(a);
                // Only a live field Sora has states worth logging (a freed or cutscene pointer would print garbage timers every second).
                if (g_ownerLines < 300 && ProxyIsFieldPlayer(a) && storm_origin::OwnerLogDue(g_ownerGate, bits, nowMs)) {
                    ++g_ownerLines;
                    char names[160];
                    storm_origin::ProtectionNames(bits, names, sizeof(names));
                    LogLine("puppet: our Sora's can't-be-hit states now: %s (bits %X, +0x126 %02X, invincibility timer %.2f, motion %d) "
                            "(log only)", names, bits, ByteAt(a + 0x126), *reinterpret_cast<const float*>(a + 0xD70),
                            *reinterpret_cast<const std::int32_t*>(a + 0x180));
                }
            } __except (EXCEPTION_EXECUTE_HANDLER) {
                ++g_clockStats.faults;
            }
        }
    }
    if (!ProtectionProbeOn() && (!HitLagOn() || !linked)) return;  // no peer: no forwarded hits
    __try {
        const std::uint64_t now = GetTickCount64();
        if (a != g_protectionSora) {
            for (ProtectionSample& s : g_protection) s = ProtectionSample {};
            g_protectionSora = a;
            g_protectionWasOn = false;
        }
        const unsigned bits = SoraProtectionBits(a);
        const bool on = ProtectionBitsProtect(bits);
        if (on && !g_protectionWasOn) {
            const std::uint64_t lastHit = g_ownHitTickMs > g_peerHitLandedMs ? g_ownHitTickMs : g_peerHitLandedMs;
            g_protectionFromHit = lastHit != 0 && now >= lastHit && now - lastHit <= kHitCausedMs;
        }
        g_protection[g_protectionNext] = ProtectionSample {now, a, bits, on && !g_protectionFromHit};
        g_protectionNext = (g_protectionNext + 1) % kProtectionSamples;
        if (ProtectionProbeOn() && on != g_protectionWasOn) {
            char world[96] = "", object[160] = "";
            if (on && (bits & ~kProtectGame) == 0) {
                DescribeWorldProtection(world, sizeof(world));
                DescribeProtectObject(object, sizeof(object));
            }
            LogLine("protection probe: our Sora's protection %s (bits %X%s%s%s%s%s)", on ? "on" : "off", bits,
                    on && g_protectionFromHit ? ", right after a hit on us" : "", world[0] ? "; world: " : "", world,
                    object[0] ? "; " : "", object);
        }
        g_protectionWasOn = on;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// True, with the reason written to `why`, when our Sora was protected at the moment the host's game saw our pose for
// a hit that reached us at `receivedMs`: the newest sample of this Sora at that moment says so.
bool ProtectedWhenHit(std::uintptr_t sora, std::uint64_t receivedMs, char* why, int whyLen) {
    const int lag = HitLagMs();
    if (lag <= 0 || receivedMs <= static_cast<std::uint64_t>(lag)) return false;
    const std::uint64_t at = receivedMs - static_cast<std::uint64_t>(lag);
    const ProtectionSample* best = nullptr;
    for (const ProtectionSample& s : g_protection) {
        if (s.sora != sora || s.ms == 0 || s.ms > at + kSampleNearMs) continue;
        if (!best || s.ms > best->ms) best = &s;
    }
    if (!best || best->ms + kSampleOldMs < at || !best->usable) return false;
    const char* what = (best->bits & kProtect9B8) ? "+0x9B8 bit 2"
                       : (best->bits & (kProtectFlags | kProtect126 | kProtectTimer)) ? "a state of its own"
                                                                                  : "a world state: Reflect's barrier or an event";
    std::snprintf(why, whyLen, "our Sora was protected when it was hit (%d ms before the hit reached us: %s, bits %X)",
                  lag, what, best->bits);
    return true;
}

// True, with the reason written to `why`, when our Sora's own protection voids a hit: the first check of the
// game's hit routine (exe+0x3D60C0).
bool SoraIsProtected(std::uintptr_t sora, std::uint32_t status, char* why, int whyLen) {
    const unsigned bits = SoraProtectionBits(sora);
    const bool flags = (bits & kProtectFlags) != 0;
    const bool b126 = (bits & kProtect126) != 0;
    const bool timer = (bits & kProtectTimer) != 0;
    const bool b9b8 = (bits & kProtect9B8) != 0;
    if (!ProtectionBitsProtect(bits)) return false;
    char world[96] = "";
    if (!flags && !b126 && !timer && !b9b8) DescribeWorldProtection(world, sizeof(world));
    std::snprintf(why, whyLen,
                  "our Sora is protected (%s%s%s%s%s%s; +0x120 %08X +0x18C %08X +0x9B8 %08X timer %.2f status %08X)",
                  b9b8 ? "+0x9B8 bit 2 " : "", flags ? "a can't-be-hit state " : "", b126 ? "+0x126 bit 0 " : "",
                  timer ? "invincibility timer " : "", world[0] ? "world: " : "", world,
                  WordAt(sora + 0x120), WordAt(sora + 0x18C), WordAt(sora + 0x9B8),
                  *reinterpret_cast<const float*>(sora + 0xD70), status);
    return true;
}

struct LethalHit {
    std::uintptr_t sora;
    std::uintptr_t block;  // the stat block
    int cur;
    int minimum;
    int stat;
    int react;
    std::uint32_t status;
    bool onceMore;
    bool inReaction;
    bool noSurvive;
    bool attackerFlag;
};

// Which of the game's survive rules (the player class's check at exe+0x3D6670, then exe+0x3D35F0) holds a lethal
// hit at 1 HP; null when none applies.
const char* SurviveRuleFor(const LethalHit& lethal) {
    const auto stateBit = [&lethal](int bit) { return (lethal.status & (1u << bit)) != 0; };
    if (*reinterpret_cast<const std::int32_t*>(lethal.block + 0x1DC) < 0 && lethal.minimum == 0 && lethal.cur > 1)
        return "Second Chance";
    if (lethal.onceMore && lethal.inReaction) return "Once More";
    if (stateBit(9)) return "state bit 9";
    if (stateBit(10) && (stateBit(19) || lethal.stat == 0) && !lethal.noSurvive) return "state bit 10";
    if ((stateBit(11) || lethal.stat != 0) && !lethal.noSurvive && !lethal.attackerFlag) return "state bit 11";
    if ((WordAt(lethal.sora + 0x6C8) & 0x80) && (WordAt(lethal.sora + 0x18C) & (1u << 14)) && lethal.react == 0)
        return "+0x6C8 bit 7 in a grab";
    return nullptr;
}

// Hit kinds that the state-bit-15 rule (exe+0x3CEE00) cuts down.
bool KindIsCutToOne(int kind) {
    switch (kind) {
    case 0: case 1: case 3: case 4: case 6: case 7: case 0xF: case 0x10:
        return true;
    default:
        return false;
    }
}

// Applies the game's rules for a hit on our Sora (exe+0x3D60C0 and exe+0x3D3BA0) to a hit the host's game sent:
// protection (a Limit, invincibility after a hit, ...) voids it; Second Chance, Once More and certain states hold
// a lethal hit at 1 HP; some states cut it to 1 damage. Returns the damage left (0 = none) and writes what
// changed it to `why`. `reactionBefore` says whether our Sora was in a hit reaction just before our own game's hit
// of the same attack (1 / 0); -1 means there was no such hit, so the state is asked now.
int ApplyOwnSoraHitRules(std::uintptr_t sora, int damage, std::uint32_t info, int reactionBefore, std::uint64_t receivedMs,
                         char* why, int whyLen) {
    why[0] = 0;
    const std::uint32_t status = (WordAt(sora + 0xD10) | WordAt(sora + 0xD14)) & ~WordAt(sora + 0xD18);
    if (RikuHoldHoldsUs()) return damage;  // Final Xemnas drains the player he holds: the game asks no hit rules about that
    if (SoraIsProtected(sora, status, why, whyLen)) return 0;
    if (ProtectedWhenHit(sora, receivedMs, why, whyLen)) return 0;
    const auto inReactionNow = [sora]() {
        return reinterpret_cast<bool(__fastcall*)(std::uintptr_t)>(GameBase() + kFnInReaction)(sora);
    };

    // The hit's description, unpacked from `info`.
    const bool valid = (info & kHitInfoValidBit) != 0;
    const int stat = valid ? static_cast<int>(info & 0xFF) : 0;
    const int react = valid ? static_cast<int>((info >> 8) & 0xFF) : 0;
    const int kind = valid ? static_cast<int>((info >> 16) & 0xFF) : -1;
    const bool noSurvive = (info & kHitInfoNoSurviveBit) != 0;
    const bool attackerFlag = (info & kHitInfoAttackerBit) != 0;
    const std::uintptr_t block = *reinterpret_cast<const std::uintptr_t*>(sora + kActorStatsOff);
    if (!block) return damage;
    const int cur = *reinterpret_cast<const int*>(block);
    const int minimum = *reinterpret_cast<const int*>(block + 8);

    if (cur - damage <= minimum) {  // a lethal hit
        const bool onceMore = (ByteAt(block + 0x1E0) & 1) != 0;
        const bool inReaction = reactionBefore >= 0 ? reactionBefore == 1 : inReactionNow();
        if (onceMore && !inReaction && reactionBefore == 0 && inReactionNow()) {
            ++g_onceMoreDenied;
            LogLine("Once More not used for the peer's hit (-%d, HP %d): our Sora wasn't in a hit reaction before our own "
                "game's hit of the same attack (%u so far)", damage, cur, g_onceMoreDenied);
        }
        const LethalHit lethal{sora, block, cur, minimum, stat, react, status, onceMore, inReaction, noSurvive,
                               attackerFlag};
        if (const char* rule = SurviveRuleFor(lethal)) {
            const int left = cur - minimum - 1 < 0 ? 0 : cur - minimum - 1;
            std::snprintf(why, whyLen, "%s: lethal %d trimmed to %d (HP %d)", rule, damage, left, cur);
            damage = left;
        }
    }

    // State bit 15: for the kinds above, damage over 1 becomes 1 unless the attacker is flagged.
    if (damage > 1 && (status & (1u << 15)) && KindIsCutToOne(kind) && !attackerFlag) {
        std::snprintf(why, whyLen, "state bit 15: %d damage made 1", damage);
        damage = 1;
    }
    return damage;
}

// A calling site may be handed the copy unless it lies in a blocked range or is an exactly blocked address.
bool MayCloneRva(std::uint32_t rva) {
    for (const auto& span : kCloneRefusedRanges) {
        if (rva >= span.lo && rva < span.hi) return false;
    }
    for (const auto blockedRva : kCloneRefusedReturns) {
        if (blockedRva == rva) return false;
    }
    return true;
}

// The copy is handed to the game only while it really exists: the game updated it within the last two frames,
// we are still in the room it was made in, we are in the field, and its handle at
// actor+8 decodes (a stale actor can hold a value without bit 31, which is no handle at all). The game's
// character-id lookup follows that handle and faults on a bad one.
bool IsCloneLive() {
    if (g_copyActor == 0 || g_copyActor == g_fadedCopy) return false;
    if (g_puppetFrame - g_copyUpdatedFrame > 2) return false;
    const std::uint16_t room = *reinterpret_cast<const volatile std::uint16_t*>(GameBase() + kNow);
    if (room != g_copyUpdatedRoom) return false;
    const std::uint8_t inField = *reinterpret_cast<const volatile std::uint8_t*>(GameBase() + kInField);
    if (inField == 0) return false;
    const std::uint32_t handle = *reinterpret_cast<const volatile std::uint32_t*>(g_copyActor + 8);
    if (UnpackHandle(handle) == 0) return false;
    return IsPlayerActorClass(g_copyActor);
}

// The game's party-member lookup. Slot 1 is empty without a companion; there the copy is handed out, except to
// the calling sites that must not see it.
std::uintptr_t __fastcall OnGetFriend(int index) {
    const std::uintptr_t realFriend = g_origGetFriend(index);
    if (realFriend != 0 || index != 1 || !IsCloneLive() || ProxyCopyHidden(g_copyActor)) return realFriend;
    const auto callerRva = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - GameBase());
    // During any Limit (ours or the other player's) the copy is no party member: a Limit that sends the allies
    // away would otherwise claim it. The game then sees an empty slot, as in a Limit with no copy present.
    if (LimitShareAnyLimit()) {
        static std::uint64_t lastLimitLogFrame = 0;
        if (g_puppetFrame - lastLimitLogFrame > 600) {
            lastLimitLogFrame = g_puppetFrame;
            LogLine("party: GetFriend(1) from exe+0x%X during a Limit: left empty (the copy is no party member then)",
                callerRva);
        }
        return realFriend;
    }
    return MayCloneRva(callerRva) ? g_copyActor : 0;
}

// The game stores object references as 32-bit "handles" (exe+0x4AD390 packs one, exe+0x4AD3F0 unpacks it).
// Bit 31 marks a valid handle, bits 25..30 pick one of 64 base addresses (32 MB aligned) from the table at
// exe+0x2B0D720, and bits 0..24 are the offset from that base. Any object, or any address inside one, fits.
constexpr std::uintptr_t kHandleBasesRva = 0x2B0D720;  // u64[64]

// Unpacks a handle: bit 31 marks it valid, bits 25..30 select one of 64 base addresses in the table at
// exe+kHandleBasesRva, bits 0..24 are the offset from that base. 0 when the value is no handle or the slot is empty.
std::uintptr_t UnpackHandle(std::uint32_t h) {
    if (!(h >> 31)) return 0;
    const auto* table = reinterpret_cast<const std::uintptr_t*>(GameBase() + kHandleBasesRva);
    const std::uintptr_t base = table[(h >> 25) & 0x3F];
    if (base == 0 || base == static_cast<std::uintptr_t>(-1)) return 0;
    return base | static_cast<std::uintptr_t>(h & 0x1FFFFFF);
}

void TracePartyFlags() {
    const std::uintptr_t exe = GameBase();
    struct Member {
        const char* label;
        std::uintptr_t actor;
    };
    const Member members[] = {{"Sora", SoraBodyNow()},
                              {"Sora copy", g_copyActor},
                              {"companion 1", *reinterpret_cast<const std::uintptr_t*>(exe + kFriend1Actor)},
                              {"companion 2", *reinterpret_cast<const std::uintptr_t*>(exe + kFriend1Actor + 8)}};
    for (const Member& member : members) {
        if (!member.actor) continue;
        const std::uint32_t team = WordAt(member.actor + kActorTeamOff);
        const std::uint8_t collision = ByteAt(member.actor + kActorCollisionOff);
        LogLine("  %s exe+0x%llX: team %u, collision flags 0x%02X", member.label,
            static_cast<unsigned long long>(member.actor - exe), team, collision);
    }
}

// The copy is a complete player actor, so its per-frame update also steps the one shared field command menu
// (exe+0x2A10620, held at each player's +0xDD0) via exe+0x3FD690 -> 0x3B2340 (input, cursor, timers). The menu would
// step twice a frame: one press of down moves the cursor two rows and cross also confirms the submenu's first entry.
// So only Sora's update steps it.
constexpr std::uintptr_t kFnCmdMenuUpdate = 0x3FD690;
constexpr std::uint8_t kSigCmdMenuUpdate[] = {0x40, 0x57, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x83, 0xB9, 0x38, 0x0C, 0x00};
using VoidActorFn = void(__fastcall*)(void*);
VoidActorFn g_origCmdMenuUpdate = nullptr;
std::uintptr_t g_inUpdateActor = 0;  // actor inside PerEntityUpdate right now
std::uint32_t g_menuSkipCount = 0;

// True while PerEntityUpdate is running a player-class actor other than our own Sora.
bool IsCopyUpdateRunning() {
    bool updating = false;
    __try {
        const std::uintptr_t current = g_inUpdateActor;
        updating = current != 0 && current != SoraBodyNow() && IsPlayerActorClass(current);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        updating = false;
    }
    return updating;
}

void __fastcall OnCommandMenuUpdate(void* menu) {
    // The shared field menu is stepped only from Sora's own update. A pass made for the copy is dropped.
    const bool dropPass = IsCopyUpdateRunning();
    if (!dropPass) {
        g_origCmdMenuUpdate(menu);
        return;
    }
    if (g_menuSkipCount == 0) LogLine("puppet: the Sora copy's update no longer runs the command menu");
    ++g_menuSkipCount;
}

// The end of every player body's update (exe+0x3A92C0) counts down the time of a Drive Form or summon through
// exe+0x3C0B50(stat sheet, change) and the MP charge through exe+0x3C0DE0(stat sheet, change). A copy has our Sora's sheet,
// so with two copies our form, our summon and our MP charge ran three times as fast. Only our own body counts.
constexpr std::uintptr_t kFnChangeTime = 0x3C0B50;
constexpr std::uint8_t kSigChangeTime[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x30, 0x48, 0x8B, 0xD9};
constexpr std::uintptr_t kFnChangeMpCharge = 0x3C0DE0;
constexpr std::uint8_t kSigChangeMpCharge[] = {0xF3, 0x0F, 0x10, 0x81, 0xC0, 0x01, 0x00, 0x00, 0x0F, 0x57, 0xD2};
using SheetChangeFn = void(__fastcall*)(std::uintptr_t sheet, float change);
SheetChangeFn g_origChangeTime = nullptr, g_origChangeMpCharge = nullptr;
bool g_sheetTimeLogged = false;

// True while a copy's update is about to change our own Sora's sheet.
bool CopyCountsOnOurSheet(std::uintptr_t sheet) {
    if (!IsCopyUpdateRunning()) return false;
    const std::uintptr_t own = SoraBodyNow();
    if (own == 0 || *reinterpret_cast<const std::uintptr_t*>(own + 0x5C0) != sheet) return false;
    if (!g_sheetTimeLogged) LogLine("puppet: a copy's update no longer counts down our form, summon or MP charge time");
    g_sheetTimeLogged = true;
    return true;
}

void __fastcall OnChangeTime(std::uintptr_t sheet, float change) {
    if (!CopyCountsOnOurSheet(sheet)) g_origChangeTime(sheet, change);
}

void __fastcall OnChangeMpCharge(std::uintptr_t sheet, float change) {
    if (!CopyCountsOnOurSheet(sheet)) g_origChangeMpCharge(sheet, change);
}

// The same shared command record reaches exe+0x405440 (actor, record {u16 id, u16 type}), where a player actor carries
// out the picked command: type 0x51/0x2C3 starts a Limit (limit id at *(actor+0xDD0)+0xA, through exe+0x3D8B40); types 4,
// 5, 0x48, 0x49 and 0x13C have their own paths; anything else goes to exe+0x3A8B10. It runs for Sora and the copy alike,
// so one press would start a Limit twice and the copy's start would replace Sora's in the game's current-Limit pointer
// (exe+0x2A24CC0, user at +0xC), leaving Sora stuck in motion 252. The copy only mirrors the other player and must never
// carry out our commands.
constexpr std::uintptr_t kFnPlayerCommand = 0x405440;
constexpr std::uint8_t kSigPlayerCommand[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x56, 0x48, 0x83, 0xEC, 0x30};
using PlayerCommandFn = void(__fastcall*)(void* actor, const std::uint16_t* command);
PlayerCommandFn g_origPlayerCommand = nullptr;
std::uint32_t g_plrCmdLogCount = 0;
bool g_inLimitCommand = false;  // our Sora is carrying out a Limit command right now (world_sync.cpp)

// True for a Sora copy: an actor other than our own Sora that is a party peer's actor or of the player class.
bool IsCopyActor(std::uintptr_t a) {
    bool copy = false;
    __try {
        copy = a != 0 && a != SoraBodyNow() && (PartyPeerForActor(a) >= 0 || IsPlayerActorClass(a));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        copy = false;
    }
    return copy;
}

// True when the actor is a body character (playable Riku), which has no Drive Forms.
bool BodyCharacterHasNoDrive(std::uintptr_t actor) {
    return CharacterBodyRow(*reinterpret_cast<const std::uint32_t*>(actor + 0x914)) ? true : false;
}

void __fastcall OnPlayerCommand(void* actor, const std::uint16_t* command) {
    const auto a = reinterpret_cast<std::uintptr_t>(actor);
    if (!CoopOn()) {
        // Single player: only the body character's Drive refusal applies.
        if (command && command[1] == 4 && BodyCharacterHasNoDrive(a)) {
            LogLine("command: our body character has no Drive Forms: the Drive is refused");
            return;
        }
        g_origPlayerCommand(actor, command);
        return;
    }
    const bool copy = IsCopyActor(a);
    if (g_plrCmdLogCount < 30) {
        ++g_plrCmdLogCount;
        LogLine("command: %s carries out command 0x%X (type 0x%X)%s", copy ? "the Sora copy" : LabelForAddress(a), command[0],
            command[1], copy ? ": skipped (network puppet)" : "");
    }
    // The copy only shows the other player: it never carries out commands, or the shared Limit state would be
    // started twice.
    if (copy) return;
    // A body character has no Drive Forms (a form's body and motions are Sora's); refused before anything is spent.
    if (command[1] == 4 && BodyCharacterHasNoDrive(a)) {
        LogLine("command: %s has no Drive Forms: the Drive is refused", LabelForAddress(a));
        return;
    }
    // Eternal Session's Dark Cannon in the Riku player's game is carried out in the Sora player's.
    if (!copy && command && EternalSessionPlayerCommand(command[0])) return;
    const bool startsLimit = command[1] == 0x51 || command[1] == 0x2C3;  // the Limit's start and follow-ups
    if (startsLimit) g_inLimitCommand = true;
    g_origPlayerCommand(actor, command);
    g_inLimitCommand = false;
}

// The second consumer of the picked command is exe+0x3A89A0 (each player actor's movement update). It runs the shared
// command record on that actor through exe+0x3D6FC0(actor, record), which returns a pointer to the command's table
// row, or 0. Type 2 (a spell) casts it there (exe+0x3A9DD0 -> exe+0x3C5170(actor, spell, ..), starting the spell's
// script on the actor), type 3 (an item) puts the actor in the item motion, and the rest go on to exe+0x405440. This
// also ran for the copy, so every spell the host cast started on the copy as well (first effect at the copy's Keyblade
// tip) and the copy's spell script then waited forever for a cast motion it never played (stuck script threads piled
// up). On the copy this now does nothing and returns 0, as when the game rejects a command.
constexpr std::uintptr_t kFnRunCommand = 0x3D6FC0;
constexpr std::uint8_t kSigRunCommand[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x30};
using RunCommandFn = std::uintptr_t(__fastcall*)(void* actor, const std::uint16_t* record);
RunCommandFn g_origRunCommand = nullptr;
std::uint32_t g_copyRunSkipCount = 0;

std::uintptr_t __fastcall OnRunCommand(void* actor, const std::uint16_t* record) {
    const auto self = reinterpret_cast<std::uintptr_t>(actor);
    if (!IsCopyActor(self)) return g_origRunCommand(actor, record);
    // On the copy the command does nothing (0, as when the game turns a command down); the first ten are logged.
    if (!record || record[0] == 0) return 0;
    if (g_copyRunSkipCount++ >= 10) return 0;
    LogLine("command: the Sora copy would run command 0x%X: skipped (the copy never acts on our input)", record[0]);
    return 0;
}

// Our gauge moves only through what happens to ourselves. By what the gauge shows (stat sheet +0x1AF), a player's landed blow
// (exe+0x3A8800) adds Drive points, takes time off a form or gives time back to a summon, and being hurt (exe+0x3A85F0) adds
// Drive points. A friend's copy replays its swings and is hit here with our Sora's sheet, so all of it went to our gauge too.
// While either function runs for a copy the gauge shows nothing, which leaves out that part alone: the blow still reaches the
// party's scripts, a Limit and a partner, and the HP change its own function (OnApplyStatDelta, which blocks the copy's).
// Being hurt also gives MP with the ability for it (sheet +0x22C, its rate): the rate is 0 for a copy's hurt.
struct GaugeShowsNothing {
    std::uint8_t* shows = nullptr;
    std::uint8_t before = 0;

    explicit GaugeShowsNothing(std::uintptr_t player, bool forOurs = false) {
        const std::uintptr_t own = forOurs ? player : IsCopyActor(player) ? SoraBodyNow() : 0;
        const std::uintptr_t sheet = own != 0 ? *reinterpret_cast<const std::uintptr_t*>(own + 0x5C0) : 0;
        if (sheet == 0 || *reinterpret_cast<const std::uintptr_t*>(player + 0x5C0) != sheet) return;
        shows = reinterpret_cast<std::uint8_t*>(sheet + 0x1AF);
        before = *shows;
        *shows = 0;
    }
    ~GaugeShowsNothing() {
        if (shows && *shows == 0) *shows = before;
    }
    GaugeShowsNothing(const GaugeShowsNothing&) = delete;
    GaugeShowsNothing& operator=(const GaugeShowsNothing&) = delete;
};

constexpr std::uintptr_t kFnBlowLanded = 0x3A8800;
constexpr std::uint8_t kSigBlowLanded[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C, 0x24, 0x10};
using BlowLandedFn = void(__fastcall*)(std::uintptr_t player, std::uintptr_t target, std::uintptr_t blow, std::uintptr_t row);
BlowLandedFn g_origBlowLanded = nullptr;
constexpr std::uintptr_t kFnPlayerHurt = 0x3A85F0;
constexpr std::uint8_t kSigPlayerHurt[] = {0x48, 0x89, 0x6C, 0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x48, 0x89, 0x7C, 0x24, 0x20, 0x41, 0x56};
using PlayerHurtFn = int(__fastcall*)(std::uintptr_t player, int change, std::uint32_t which, std::uint8_t how);
PlayerHurtFn g_origPlayerHurt = nullptr;

void __fastcall OnBlowLanded(std::uintptr_t player, std::uintptr_t target, std::uintptr_t blow, std::uintptr_t row) {
    const GaugeShowsNothing forCopy(player);
    g_origBlowLanded(player, target, blow, row);
}

// A friend's own Sora gets both for the hit that takes the HP, the one the host sends (GainsForHostsHit), and nothing for the
// one its own game saw: the host's game alone saw about 4 in 10 of a friend's hits, and those gave nothing. A hit on a
// Sora who is down takes no HP, so it gives nothing either.
int __fastcall OnPlayerHurt(std::uintptr_t player, int change, std::uint32_t which, std::uint8_t how) {
    const bool takesNothing = player == OurSoraActor() && KnockDownIgnoresHits();
    const GaugeShowsNothing nothing(player, which == 0 && change < 0 && (takesNothing || HostWorldSendsOurHits(player)));
    if (!nothing.shows) return g_origPlayerHurt(player, change, which, how);
    float& mpForHurt = *reinterpret_cast<float*>(nothing.shows - 0x1AF + 0x22C);
    const float before = mpForHurt;
    mpForHurt = 0.0f;
    const int changed = g_origPlayerHurt(player, change, which, how);  // the HP that really changed: scripts ask for it
    mpForHurt = before;
    return changed;
}

// The Drive points and MP a hit of the host's on our Sora gives, by the game's own function; its HP is taken by the caller.
void GainsForHostsHit(std::uintptr_t sora, int damage, std::uint8_t how, char* text, std::size_t textSize) {
    text[0] = 0;
    const std::uintptr_t sheet = *reinterpret_cast<const std::uintptr_t*>(sora + kActorStatsOff);
    if (!g_origPlayerHurt || sheet == 0 || KnockDownIgnoresHits()) return;
    const auto* drive = reinterpret_cast<const std::uint8_t*>(sheet + 0x1B0);  // points, then full bars
    const auto* mp = reinterpret_cast<const int*>(sheet + 0x180);
    const int driveBefore = drive[0] + 100 * drive[1], mpBefore = *mp;
    g_hurtGainsOnly = true;
    __try {
        g_origPlayerHurt(sora, -damage, 0, how);
    } __finally {
        g_hurtGainsOnly = false;
    }
    std::snprintf(text, textSize, ", Drive %+d, MP %+d", drive[0] + 100 * drive[1] - driveBefore, *mp - mpBefore);
}

// exe+0x404A40(?, actor) is the player class's per-frame method: it calls exe+0x3A89A0(actor) and then the summon and
// form checks. With a summon out (exe+0x3DE250() reads the state at exe+0x2A24EDC == 2) and the actor's stat +0x1B4 at 0,
// those checks ask for command 0x13C and begin the summon's departure (exe+0x3DE010 -> exe+0x3DE080 -> RestoreParty
// exe+0x400440). Running them for the extra copy would dismiss every summon at once, rebuild Donald and Goofy mid-summon
// and crash at exe+0x1B424F (formation index +0xE0C unset). For the copy only the base step runs.
constexpr std::uintptr_t kFnPlayerTick = 0x404A40;
constexpr std::uint8_t kSigPlayerTick[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xCA, 0x48, 0x8B, 0xDA};
constexpr std::uintptr_t kPlayerTickBase = ::kh2coop::offsets::kPlayerTickBase;  // its first call (actor)
constexpr std::uintptr_t kSummonState = ::kh2coop::offsets::kSummonState;    // u32, 2 = a summon is out
using PlayerTickFn = void(__fastcall*)(void* self, void* actor);
PlayerTickFn g_origPlayerTick = nullptr;
std::uint32_t g_summonCheckSkipCount = 0;

void __fastcall OnPlayerTick(void* self, void* actor) {
    if (IsCopyActor(reinterpret_cast<std::uintptr_t>(actor))) {
        const std::uint32_t summonState = *reinterpret_cast<const volatile std::uint32_t*>(GameBase() + kSummonState);
        if (summonState == 2) {
            // A summon is out: the copy gets only the shared base step, never the summon checks.
            if (g_summonCheckSkipCount == 0)
                LogLine("command: a summon is out: the Sora copy doesn't run the summon checks (it would dismiss it)");
            ++g_summonCheckSkipCount;
            reinterpret_cast<VoidActorFn>(GameBase() + kPlayerTickBase)(actor);
            return;
        }
    }
    g_origPlayerTick(self, actor);
}

// Anti Form: the Drive command (exe+0x405440, command type 4) chooses the form through exe+0x421D60(player, form)
// before switching (exe+0x40CE60; current form = save+0x3524, 6 = Anti). For Valor, Wisdom, Limit or Master it adds
// 1 Anti point (EXP field of the Anti Form record, save+0x32F4 + 5 * 0x38 + 4), then takes the chance from the points
// (table exe+0x2AE5708, key 0x61) times the mission's Anti multiplier (mission byte 0x0E, exe+0x3A3950; 1 outside
// missions), or uses 100 when the player's stat +0x1E4 has bit 15 set. It rolls 0-99 and becomes Anti only in battle
// (exe+0x3ABB20 = u32 exe+0x2A11404 != 0) with a party that allows it (exe+0x400740(6) == 0), then removes 4 points
// (Final Form: 10). Every Drive is logged; KH2COOP_TEST_ANTI=1 (tests) sets that bit during the roll so Anti
// happens whenever the game's other conditions permit.
constexpr std::uintptr_t kFnFormRoll = 0x421D60;
constexpr std::uint8_t kSigFormRoll[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C,
                                         0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57,
                                         0x48, 0x83, 0xEC, 0x20};
constexpr std::uintptr_t kAntiPointsRva = 0x9ACCC0;      // i32: save (exe+0x9A98B0) + 0x3410
constexpr std::uintptr_t kAntiInBattle = ::kh2coop::offsets::kAntiInBattle;   // u32, != 0 = Anti allowed
constexpr std::uintptr_t kFnFormPartyCheck = 0x400740;  // int(form): 0 = the party allows it
constexpr std::uintptr_t kStatAntiFlagsOff = 0x1E4;      // u32 in the stat block, bit 15 = Anti chance 100
using FormRollFn = int(__fastcall*)(std::uintptr_t player, int form);
FormRollFn g_origFormRoll = nullptr;
bool g_forceAnti = false;

constexpr std::uint32_t kAntiChanceBit = 0x8000;

// What the Anti roll depends on, read just before the game rolls.
struct FormRollProbe {
    int pointsBefore = -1;
    int partyAnswer = -1;
    std::uint32_t inBattle = 0;
    std::uint32_t* statFlags = nullptr;
    bool bitForced = false;
};

// Snapshots the roll's inputs; the test switch may raise the chance bit for this one call.
void ProbeBeforeRoll(FormRollProbe& probe, std::uintptr_t player, int form) {
    const std::uintptr_t exe = GameBase();
    __try {
        probe.pointsBefore = *reinterpret_cast<const int*>(exe + kAntiPointsRva);
        probe.inBattle = *reinterpret_cast<const std::uint32_t*>(exe + kAntiInBattle);
        probe.partyAnswer = reinterpret_cast<int(__fastcall*)(int)>(exe + kFnFormPartyCheck)(6);
        const std::uintptr_t statBlock = *reinterpret_cast<const std::uintptr_t*>(player + kActorStatsOff);
        if (statBlock) probe.statFlags = reinterpret_cast<std::uint32_t*>(statBlock + kStatAntiFlagsOff);
        const bool wantForce = g_forceAnti && probe.statFlags && form >= 1 && form <= 4;
        if (wantForce && !(*probe.statFlags & kAntiChanceBit)) {
            *probe.statFlags |= kAntiChanceBit;
            probe.bitForced = true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Undoes a forced chance bit and returns the Anti points now (-1 if unreadable).
int FinishRollProbe(const FormRollProbe& probe) {
    int pointsAfter = -1;
    __try {
        if (probe.bitForced) *probe.statFlags &= ~kAntiChanceBit;
        pointsAfter = *reinterpret_cast<const int*>(GameBase() + kAntiPointsRva);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return pointsAfter;
}

int __fastcall OnFormRoll(std::uintptr_t player, int form) {
    FormRollProbe probe;
    ProbeBeforeRoll(probe, player, form);
    const int rolled = g_origFormRoll(player, form);
    const int pointsAfter = FinishRollProbe(probe);
    LogLine("forms: Drive into form %d -> %d%s (Anti points %d -> %d, in battle %u, party check %d%s)", form, rolled,
        rolled == 6 ? " = ANTI FORM" : "", probe.pointsBefore, pointsAfter, probe.inBattle, probe.partyAnswer,
        probe.bitForced ? ", TEST: chance 100" : "");
    return rolled;
}

// Diagnostics for a form change forced on a player (Data Luxord turns players into cards or dice): each call of the
// form-change routine exe+0x40CE60(actor, form) is logged together with its caller. The routine checks the requested form
// against the u8 at save+0x3524 and writes it back there last; trap_player_get_form reads that value. ProxyFrame also
// logs a change of our Sora's body, model or that byte, in case the card or die arrives by another route.
constexpr std::uintptr_t kFnFormChange = 0x40CE60;
constexpr std::uint8_t kSigFormChange[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x57, 0x48, 0x83, 0xEC, 0x20};
using FormChangeFn = void(__fastcall*)(std::uintptr_t actor, int form);
FormChangeFn g_origFormChange = nullptr;

// The model name of an actor ("?" when unreadable): its object-table row is at actor+0x918 and the name text
// starts 8 bytes into the row.
const char* ModelNameOfActor(std::uintptr_t actor) {
    const char* name = "?";
    __try {
        const std::uintptr_t row = actor != 0 ? *reinterpret_cast<const std::uintptr_t*>(actor + 0x918) : 0;
        if (IsObjectEntry(row)) name = reinterpret_cast<const char*>(row + 8);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        name = "?";
    }
    return name;
}

void __fastcall OnFormChange(std::uintptr_t actor, int form) {
    const std::uintptr_t exe = GameBase();
    const unsigned long long callerRva =
        static_cast<unsigned long long>(reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - exe);
    const unsigned long long actorRva = actor ? static_cast<unsigned long long>(actor - exe) : 0ULL;
    LogLine("forms: form change of %s (%.32s, exe+0x%llX) to %d (form now %d), from exe+0x%llX", LabelForAddress(actor),
        ModelNameOfActor(actor), actorRva, form, ProxyDriveForm(), callerRva);
    FormLookModelHeapCensus("before a form change");  // the heap's state when the game makes the new body
    g_origFormChange(actor, form);
}

// In the friend's game a script thread can get hooked onto the host's Sora copy. In Shan-Yu's clash the copy is held for
// under a frame (+0xD48 set); the held-player step exe+0x3D7280 (called from the player's per-frame exe+0x404A40) then
// runs that thread against it (exe+0x3E1C80), which starts the clash scene 're_b_mu100-00' with its camera in the
// friend's game. The clash belongs to the host's game; the friend's game only shows its motions on the copy
// (motion_mirror.cpp). So here, a thread on the copy whose owner (thread +0x60) is an enemy whose brain the host runs
// (one brain, HostWorldSkipsBrain) is ended without running, using the game's own release exe+0x3D6F80, exactly as when
// such a thread finishes (the step then returns 1). Any other thread on the copy is logged and runs as before.
// KH2COOP_COPY_HOOK_GUARD=0 turns the ending off (the log stays).
// The same for our own Sora: our own Shan-Yu (brain off) can hook a thread onto our Sora when our attack meets his, and
// it would start the clash in our game only; the host's Shan-Yu, not in a clash, would then get our push press and its
// script would fault on a clash object never made (exe+0x3C7C6F). Ended as above, so the clash is the host's (its grab
// comes through grab_sync.cpp, the push offer through reaction_sync.cpp). grab_sync.cpp never sends trap_obj_hook, so a
// thread on our Sora from an enemy the host runs is always our own enemy's. Enemies on their own brain here
// (field-object commands, a shared move) keep theirs. KH2COOP_OWN_HOOK_GUARD=0 turns that ending off.
constexpr std::uintptr_t kFnHeldStep = 0x3D7280;
constexpr std::uint8_t kSigHeldStep[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9,
                                         0x48, 0x8B, 0x89, 0x48, 0x0D, 0x00, 0x00};
constexpr std::uintptr_t kFnReleaseHook = 0x3D6F80;  // (actor): ends the thread at +0xD48 and clears it
constexpr std::uintptr_t kThreadOwnerOff = 0x60;
using HeldStepFn = std::uint8_t(__fastcall*)(std::uintptr_t actor);
HeldStepFn g_origHeldStep = nullptr;
bool g_copyHookSuppressed = true, g_ownHookGuard = true;
std::uintptr_t g_lastLoggedCopyThread = 0;  // the last thread on the copy or our Sora we logged
std::uint32_t g_copyHookEndCount = 0, g_copyHookLogCount = 0;

// What happens to a script thread held on the copy or on our Sora, for the log line.
const char* HeldThreadVerdict(bool endIt, bool hostOwnsEnemy, bool onCopy) {
    if (endIt) return "ended without running (the host's game runs that enemy and its scene)";
    if (hostOwnsEnemy) return onCopy ? "runs (KH2COOP_COPY_HOOK_GUARD=0)" : "runs (KH2COOP_OWN_HOOK_GUARD=0)";
    return "runs (not an enemy the host's game runs)";
}

// In the non-host game, a thread hooked onto the copy or our Sora whose owner is an enemy the host's game runs
// must not run here: it would start the host's scene (a clash with its camera) in this game only. Such a thread
// is ended with the game's own release call and true is returned (the step then answers 1). Other threads are
// logged and left alone. Any fault answers false.
bool EndHeldThread(std::uintptr_t actor) {
    __try {
        const std::uintptr_t exe = GameBase();
        const bool onCopy = IsPlayerCopy(actor);
        const bool onOwn = actor && !onCopy && actor == SoraBodyNow();
        if (!onCopy && !onOwn) return false;
        const std::uintptr_t hooked = *reinterpret_cast<const volatile std::uintptr_t*>(actor + kActorScriptHookOff);
        if (hooked == 0 || NetLinkIsHost()) return false;  // the host's own game must run its scenes
        const std::uintptr_t threadOwner = *reinterpret_cast<const std::uintptr_t*>(hooked + kThreadOwnerOff);
        const bool hostOwnsEnemy = threadOwner && HostWorldSkipsBrain(threadOwner);
        const bool endIt = hostOwnsEnemy && (onCopy ? g_copyHookSuppressed : g_ownHookGuard);
        if (hooked != g_lastLoggedCopyThread && g_copyHookLogCount < 100) {
            ++g_copyHookLogCount;
            LogLine("puppet: a script thread of %.32s (exe+0x%llX) holds %s in our game: %s",
                threadOwner ? ModelNameOfActor(threadOwner) : "nobody",
                static_cast<unsigned long long>(threadOwner ? threadOwner - exe : 0),
                onCopy ? "a player's copy" : "our own Sora", HeldThreadVerdict(endIt, hostOwnsEnemy, onCopy));
        }
        g_lastLoggedCopyThread = hooked;
        if (!endIt) return false;
        ++g_copyHookEndCount;
        reinterpret_cast<VoidActorFn>(exe + kFnReleaseHook)(reinterpret_cast<void*>(actor));
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

std::uint8_t __fastcall OnHeldStep(std::uintptr_t actor) {
    if (EndHeldThread(actor)) return 1;
    if (!NetLinkIsHost()) return g_origHeldStep(actor);
    std::uint8_t held = 0;
    HeldStepBegins(actor);
    __try {
        held = g_origHeldStep(actor);
    } __finally {
        HeldStepEnds(actor);
    }
    return held;
}

std::uintptr_t g_watchedBody = 0;
const char* g_watchedBodyModel = nullptr;
int g_watchedBodyForm = -1;
std::uint32_t g_watchedBodyLogs = 0;

void TrackBodyState() {
    if (g_watchedBodyLogs >= 300) return;
    __try {
        const std::uintptr_t exe = GameBase();
        const std::uintptr_t body = *reinterpret_cast<const std::uintptr_t*>(exe + 0x2A171C8);
        const char* model = body ? ModelNameOfActor(body) : nullptr;
        const int form = ProxyDriveForm();
        if (body == g_watchedBody && model == g_watchedBodyModel && form == g_watchedBodyForm) return;
        const auto offsetOf = [exe](std::uintptr_t p) { return static_cast<unsigned long long>(p ? p - exe : 0); };
        const auto nameOf = [](const char* m) { return m ? m : "-"; };
        ++g_watchedBodyLogs;
        LogLine("forms: our Sora is now exe+0x%llX (%.32s), form %d (was exe+0x%llX, %.32s, form %d)", offsetOf(body),
            nameOf(model), form, offsetOf(g_watchedBody), nameOf(g_watchedBodyModel), g_watchedBodyForm);
        g_watchedBody = body;
        g_watchedBodyModel = model;
        g_watchedBodyForm = form;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// The item motion (9) reaches a frame trigger inside exe+0x40DD70, which calls exe+0x3F6790(actor). That function
// reads the actor's pending item (+0xDA8 id, +0xDAA, +0xDAC target) and builds the item-use record (its only caller
// is exe+0x40DFEA). The copy only displays the other player's item use, and that player's own game applies it, so
// on the copy the trigger does nothing and motion 9 is free to play there.
constexpr std::uintptr_t kFnItemTrigger = 0x3F6790;
constexpr std::uint8_t kSigItemTrigger[] = {0x40, 0x56, 0x48, 0x83, 0xEC, 0x20, 0x44, 0x0F, 0xB7, 0x81, 0xAA, 0x0D};
VoidActorFn g_origItemTrigger = nullptr;
std::uint32_t g_copyItemTrigCount = 0;

// A companion that this game mirrors from the host (world_sync.cpp) plays the host's motions with its own AI off,
// so whatever item it has pending is stale; the host's game applies, and forwards, those heals. A stale record can
// name an item that has no table row, and the game then crashes at exe+0x3F6C94.
//
// Any other actor's pending item goes through only when the item table has a row for it. The record waits 30
// frames, then exe+0x3F6B30 reads that row (exe+0x3E39A0) without a check; it crashes at exe+0x3F6C2C for a single
// target and at exe+0x3F6C94 for the whole party. The game's own earlier check (exe+0x3D7E50) consults the user's
// item slots only when actor+0xDAA != 0 and bit 22 of actor+0x6C8 is clear. ItemTableHasRow repeats the exe+0x3E39A0
// lookup (table: kItemTableRva). Shared (puppet.hpp): copy_keyblade.cpp, party_gear.cpp and endless_void.cpp ask it
// before an item id from another game or a save reaches a game lookup that has no null check.
}  // namespace

bool ItemTableHasRow(std::uint16_t id) {
    __try {
        // Header: +4 = row count. Rows follow at +8, 0x18 bytes each, and a row starts with its u16 item id.
        const std::uintptr_t table = *reinterpret_cast<const std::uintptr_t*>(GameBase() + kItemTableRva);
        if (table == 0) return false;
        const int rowCount = *reinterpret_cast<const int*>(table + 4);
        const int checked = rowCount < 4096 ? rowCount : 4096;
        for (int i = 0; i < checked; ++i) {
            const std::uintptr_t rowAt = table + 8 + static_cast<std::uintptr_t>(i) * 0x18;
            if (*reinterpret_cast<const std::uint16_t*>(rowAt) == id) return true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

namespace {

std::uint32_t g_badItemTrigCount = 0;
// Test-only settings. KH2COOP_TEST_BAD_ITEM=1: our Sora's next item use gets an item without a table row (once).
// KH2COOP_ITEM_GUARD=0: let such an item through, to reproduce the crash the guard prevents.
bool g_forceBadItem = false, g_itemGuardOn = true;
// Research setting KH2COOP_TEST_COPY_TEAM=N: the copy's team is held at N every frame (0 = untouchable lead), to
// see whether enemy hits on the copy are what fills the effect pool in the Final Xemnas fight.
int g_forcedCopyTeam = -1;

// Test only: gives our own Sora an item id with no table row (once) and no item-slot check.
void PlantBadItem(std::uintptr_t who) {
    g_forceBadItem = false;
    LogLine("puppet: TEST: our Sora's item use gets item 0x7FFF (no row), +0xDAA 0 (no item-slot check)");
    *reinterpret_cast<std::uint16_t*>(who + 0xDA8) = 0x7FFF;
    *reinterpret_cast<std::uint16_t*>(who + 0xDAA) = 0;  // slot value 0: the game skips its item-slot check
}

void __fastcall OnItemTrigger(void* actor) {
    const auto who = reinterpret_cast<std::uintptr_t>(actor);
    const bool onCopy = IsCopyActor(who);
    // The copy and mirrored companions only show the motion; the item is used in its owner's game.
    if (onCopy || HostWorldSkipAi(who)) {
        if (g_copyItemTrigCount++ < 10)
            LogLine("puppet: %s item motion reached its item trigger: skipped",
                onCopy ? "the Sora copy's" : "a mirrored companion's");
        return;
    }
    if (g_forceBadItem && who == *reinterpret_cast<const std::uintptr_t*>(GameBase() + 0x2A171C8)) PlantBadItem(who);
    const std::uint16_t itemId = *reinterpret_cast<const std::uint16_t*>(who + 0xDA8);
    if (g_itemGuardOn && !ItemTableHasRow(itemId)) {
        if (g_badItemTrigCount++ < 10)
            LogLine("puppet: actor exe+0x%llX (%s) reached its item trigger with item %u, which has no item table row: "
                "skipped (it would crash at exe+0x3F6C2C / 0x3F6C94)",
                static_cast<unsigned long long>(who - GameBase()), LabelForAddress(who), itemId);
        return;
    }
    g_origItemTrigger(actor);
}

// A spell's cast motion (Blizzard 59 and so on) has a frame trigger (type 0x11 in exe+0x40DD70) that releases the
// spell: exe+0x40E1AF reads the actor's cast record *(actor+0xDA0) and, when there is one, calls
// exe+0x3C6150(record). That function resolves the record's two object handles (+0, +4) and dereferences the second
// without a check. The copy's record is a leftover from spells it once started on our commands (see
// OnRunCommand) and can name an object that is gone, which crashes at exe+0x3C6161 (lookup -1) while the host's
// Blizzard plays on the copy. The real spell runs in its owner's game, so for the copy (and for a companion that
// mirrors the host's) the step does nothing. For anyone else the record passes only when the handle that the game
// uses unchecked is live.
constexpr std::uintptr_t kFnSpellTrigger = 0x3C6150;
constexpr std::uint8_t kSigSpellTrigger[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9, 0x8B, 0x49, 0x04};
VoidActorFn g_origSpellTrigger = nullptr;
std::uint32_t g_copySpellTrigCount = 0, g_badSpellRecCount = 0;

// Mirrors the game's handle lookup (exe+0x4AD270 -> 0x4AD3F0): bit 31 is ignored, 0 means null, and any other
// value indexes the base table by its top bits.
bool IsGameHandleValid(std::uint32_t h) {
    if (h == 0) return false;
    const auto* bases = reinterpret_cast<const std::uintptr_t*>(GameBase() + kHandleBasesRva);
    const std::uintptr_t base = bases[(h & 0x7FFFFFFFu) >> 25];  // a live slot holds a real base
    return base != 0 && base != ~std::uintptr_t(0);
}

// An object the trigger reads must be committed, readable memory (actors and spell objects also live in the exe's
// own data block, e.g. exe+0x25B2B00, so a rule "outside the image" would refuse every live record).
constexpr std::uint32_t kFreedFill = 0xEFACCAFE;  // what the game writes over a let-go record
bool SpellObjectReadable(std::uint32_t h) {
    if (h == kFreedFill) return false;
    std::uintptr_t p = UnpackHandle(h | 0x80000000u);
    if (!p) return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<void*>(p), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return false;
    if (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) return false;
    return p + 0x6D0 <= reinterpret_cast<std::uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}

// Whether a spell record's handles name live, readable objects. The game uses the second handle unchecked and the
// first only when set, so both must be readable. A live table slot is not proof enough: a record that was already
// let go carries the freed fill in both handles, which decodes into the exe's own block and faulted at
// exe+0x3C6161.
bool SpellRecordUsable(void* record, std::uintptr_t caster) {
    __try {
        const std::uint32_t* words = reinterpret_cast<const std::uint32_t*>(record);
        const std::uint32_t first = words[0];
        const std::uint32_t second = words[1];
        const bool gone = !IsGameHandleValid(second) || !SpellObjectReadable(second) ||
                          (first != 0 && !SpellObjectReadable(first));
        if (!gone) return true;
        if (g_badSpellRecCount < 10)
            LogLine("puppet: %s's spell record at %p names a missing object (handles 0x%08X 0x%08X, then %08X %08X): "
                "cast trigger skipped", LabelForAddress(caster), record, first, second, words[2], words[3]);
        ++g_badSpellRecCount;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

void __fastcall OnSpellTrigger(void* record) {
    const std::uintptr_t caster = g_inUpdateActor;
    const bool onCopy = IsCopyActor(caster);
    // The one spell the other player cast on the copy (motion_mirror.cpp) goes through while its script runs.
    if (onCopy && MoveEchoCastTrigger(caster, reinterpret_cast<std::uintptr_t>(record))) {
        g_origSpellTrigger(record);
        return;
    }
    // Apart from that, the copy and mirrored companions never release spells; their owner's game does.
    if (onCopy || HostWorldSkipAi(caster)) {
        if (g_copySpellTrigCount++ < 10)
            LogLine("puppet: %s spell reached its cast trigger: skipped", onCopy ? "the Sora copy's" : "a mirrored companion's");
        return;
    }
    if (SpellRecordUsable(record, caster)) g_origSpellTrigger(record);
}

// Type byte (kObjectTypeOff) of the object table row for `id`, or -1 when there is no such row.
int ObjectKindOf(std::uint32_t id) {
    const std::uintptr_t table = GameBase() + kObjTable;
    const std::uint32_t count = *reinterpret_cast<const std::uint32_t*>(table + 4);
    const std::uint32_t version = *reinterpret_cast<const std::uint32_t*>(table);
    if (version != 3 || count > 8192) return -1;
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uintptr_t row = table + 8 + i * kObjectRowSize;
        if (*reinterpret_cast<const std::uint32_t*>(row) == id) return *reinterpret_cast<const std::uint8_t*>(row + kObjectTypeOff);
    }
    return -1;
}

// exe+0x3C2FC0(object id, ...) builds an AI party member. Its constructor (exe+0x1B06E0) picks the AI from the
// member's kind; a player-class object has none, so the constructor dereferences null at exe+0x1CCCF6. When
// Mickey's rescue ends, exe+0x400440 rebuilds every party member from the party table, and exe+0x4008B0 rebuilds
// a single one. A row there can be our playable copy, and the host crashed building it. Both callers cope with
// "no actor", so for those two calls a player-class object is not built and the copy just stays in the room.
constexpr std::uintptr_t kFnBuildMember = 0x3C2FC0;
constexpr std::uint8_t kSigBuildMember[] = {0x48, 0x8B, 0xC4, 0x48, 0x89, 0x58, 0x10, 0x55, 0x48, 0x8D, 0x68, 0xA9};
// (the callers after those calls, exe+0x400551 and 0x40093F, are friend_table::kBringBackCallers)
using BuildMemberFn = std::uintptr_t(__fastcall*)(int objectId, void* where, float a, float b, float c);
BuildMemberFn g_origBuildMember = nullptr;
std::uint32_t g_buildLogCount = 0;
std::uint32_t g_bringBackBuildLogCount = 0;

// The two friend-table cells (exe+0x2A239B0, 0x2A239B8); a read that faults answers empty.
void ReadFriendCells(std::uint64_t* cell0, std::uint64_t* cell1) {
    *cell0 = *cell1 = 0;
    __try {
        const auto cells = reinterpret_cast<const std::uint64_t*>(GameBase() + kFriendSlotsRva);
        *cell0 = cells[0];
        *cell1 = cells[1];
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *cell0 = *cell1 = 0;
    }
}

// After a bring-back's build: the cell index (+0xDD0) and formation index (+0xE0C) of the new member.
void LogBuiltMember(int objectId, std::uint32_t callerRva, std::uintptr_t actor) {
    std::int32_t cellIndex = -1;
    std::uint32_t formation = 0;
    __try {
        cellIndex = *reinterpret_cast<const std::int32_t*>(actor + 0xDD0);
        formation = *reinterpret_cast<const std::uint32_t*>(actor + 0xE0C);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("party: built member object %d from exe+0x%X: unreadable", objectId, callerRva);
        return;
    }
    const bool bad = !friend_table::IndexValid(cellIndex);
    LogLine("party: built member object %d at exe+0x%llX from exe+0x%X: cell index %d, formation index %#x%s", objectId,
        static_cast<unsigned long long>(actor - GameBase()), callerRva, cellIndex, formation,
        bad ? " -- NOT IN A FRIEND-TABLE CELL: never set up, the follower AI will fault" : "");
}

std::uintptr_t __fastcall OnBuildMember(int objectId, void* where, float a, float b, float c) {
    const auto callerRva = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - GameBase());
    int type = -1;
    __try {
        type = ObjectKindOf(static_cast<std::uint32_t>(objectId) & 0xFFFF);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    const bool bringBack = friend_table::IsBringBackCaller(callerRva);
    const bool playerClass = bringBack && type == 0;
    // No free friend-table cell: a member built now is never set up (formation index +0xE0C stays 0xEFACCAFE) and the
    // follower AI faults ~2 s later (exe+0x1B424F). Not built; companion sync builds the place again once a cell is free
    // (both callers cope with "no actor", as for a player-class member).
    std::uint64_t cell0 = 0, cell1 = 0;
    if (bringBack) ReadFriendCells(&cell0, &cell1);
    const bool tableFull = !playerClass && friend_table::RefuseBuild(callerRva, cell0, cell1, bringBack && AllyPlaceRetryRuns());
    // The same object can stand LEAVING in a cell with its fade finished and never be deleted: a second copy built now would
    // make a flood of duplicates; refused like a full table, tried again later.
    bool duplicate = false;
    if (bringBack && !playerClass && !tableFull) {
        summon_start::CellView v0{}, v1{};
        FriendCellViews(&v0, &v1);
        duplicate = summon_start::RefuseDuplicateBuild(static_cast<std::uint32_t>(objectId) & 0xFFFF, v0, v1, AllyPlaceRetryRuns(), true);
    }
    const bool refuse = playerClass || tableFull || duplicate;
    if (refuse || g_buildLogCount < 20 || (bringBack && g_bringBackBuildLogCount < 400)) {
        if (bringBack) ++g_bringBackBuildLogCount;
        if (g_buildLogCount < 20) ++g_buildLogCount;
        LogLine("party: build member object %d (type %d) from exe+0x%X%s", objectId & 0xFFFF, type, callerRva,
            playerClass ? ": a player-class member (our copy's party entry): not built"
            : tableFull ? ": both friend-table cells are taken: not built, tried again later"
            : duplicate ? ": the same object stands LEAVING in a cell and is never deleted: not built, tried again later" : "");
    }
    if (tableFull || duplicate) AllyPlaceBuildRefused(objectId & 0xFFFF, callerRva == friend_table::kBringBackCallers[0]);
    if (refuse) return 0;
    const std::uintptr_t actor = g_origBuildMember(objectId, where, a, b, c);
    if (bringBack && actor != 0) LogBuiltMember(objectId & 0xFFFF, callerRva, actor);
    return actor;
}

// True when `a` is an actor that used to be the player (see RememberPlayerActor).
bool WasPlayerActor(std::uintptr_t a) {
    for (int i = 0; i < g_formerPlayerCount; ++i) {
        if (g_formerPlayers[i] == a) return true;
    }
    return false;
}

// Called with the current player (list head) while in a room; files the previous player actor under "former
// players" when the player changes actors.
void RememberPlayerActor(std::uintptr_t sora) {
    if (sora == g_prevPlayerHead) return;
    const std::uintptr_t previous = g_prevPlayerHead;
    if (previous != 0) {
        if (!WasPlayerActor(previous) && g_formerPlayerCount < kFormerPlayerCap) g_formerPlayers[g_formerPlayerCount++] = previous;
        static int switchLogs = 0;
        if (switchLogs++ < 50) {
            LogLine("puppet: the player switched actors (exe+0x%llX -> exe+0x%llX, Drive Form or Mickey?): the old one "
                "can't be the Sora copy",
                static_cast<unsigned long long>(previous - GameBase()),
                static_cast<unsigned long long>(sora - GameBase()));
        }
    }
    g_prevPlayerHead = sora;
}

// The steps that follow the game's own update of one actor, in the order OnPerEntityUpdate runs them.

// Whether actor `a` may be taken for the other player's Sora copy; every rejection answers false.
bool MayBeSoraCopy(std::uintptr_t a, std::uintptr_t localSora, bool fieldActive) {
    bool eligible = a != localSora && fieldActive && IsPlayerActorClass(a);
    // With the party system owning this actor, only the canonical peer's actor qualifies.
    const int owner = PartyPeerForActor(a);
    if (owner >= 0 && owner != PartyPlayersCanonicalPeer()) eligible = false;
    if (!eligible) return false;
    if (IsCutsceneActor(a)) {
        static std::uintptr_t announced[16];  // each cutscene actor is logged once
        bool listed = false;
        for (std::uint32_t i = 0; i < g_cutsceneActorLogs; ++i) {
            if (announced[i] == a) {
                listed = true;
                break;
            }
        }
        if (!listed && g_cutsceneActorLogs < 16) {
            announced[g_cutsceneActorLogs++] = a;
            LogLine("puppet: actor exe+0x%llX is a cutscene actor: not the copy",
                static_cast<unsigned long long>(a - GameBase()));
        }
        return false;
    }
    if (WasPlayerActor(a)) {
        static std::uintptr_t lastRejected = 0;
        if (lastRejected != a)
            LogLine("puppet: actor exe+0x%llX was the player earlier in this room (old form body?): not the copy",
                static_cast<unsigned long long>(a - GameBase()));
        lastRejected = a;
        return false;
    }
    return true;
}

// Finds the player-class actor that stands in for the other player's Sora.
void TrackCopyCandidate(std::uintptr_t a) {
    __try {
        const std::uintptr_t exe = GameBase();
        const std::uintptr_t localSora = SoraBodyNow();
        const bool fieldActive = *reinterpret_cast<const volatile std::uint8_t*>(exe + kInField) != 0;
        if (fieldActive && localSora) RememberPlayerActor(localSora);
        if (!MayBeSoraCopy(a, localSora, fieldActive)) return;
        // The first copy found stays the copy while the game keeps updating it; another candidate only takes
        // over once the current one has disappeared.
        if (g_copyActor && a != g_copyActor && g_altCandidateLogs < 10) {
            ++g_altCandidateLogs;
            LogLine("puppet: another player-class actor exe+0x%llX ignored: the Sora copy stays exe+0x%llX",
                static_cast<unsigned long long>(a - GameBase()), static_cast<unsigned long long>(g_copyActor - GameBase()));
        }
        if (a == g_copyActor || !g_copySeenNow) g_copySeenNow = a;
        g_copyUpdatedFrame = g_puppetFrame;
        g_copyUpdatedRoom = *reinterpret_cast<const volatile std::uint16_t*>(exe + kNow);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// The player slot exchange that hands a hostile the copy while the native update runs (aggro.cpp).
struct PlayerSlotSwap {
    std::uintptr_t* slot;
    std::uintptr_t to;
    std::uintptr_t saved;
    bool outerActive;
};

PlayerSlotSwap BeginSlotSwap(std::uintptr_t a) {
    PlayerSlotSwap swap{};
    swap.slot = reinterpret_cast<std::uintptr_t*>(GameBase() + 0x2A105D0);
    swap.to = ThreatPlayerSwapFor(a);
    if (swap.to == 0) swap.to = RideTwinRiderOf(a);
    swap.outerActive = g_swapActive;
    if (swap.to != 0) {
        swap.saved = *swap.slot;
        *swap.slot = swap.to;
        g_swapActive = true;
    }
    return swap;
}

void EndSlotSwap(const PlayerSlotSwap& swap) {
    g_swapActive = swap.outerActive;
    if (swap.to != 0 && *swap.slot == swap.to) *swap.slot = swap.saved;
}

// Runs the steps that watch an enemy or mirror other players' state after the actor's update, each one shielded
// from access violations.
void RunUpdateWatchers(std::uintptr_t a) {
    const auto shielded = [](auto&& step) {
        __try {
            step();
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    };
    const auto isHostile = [a]() { return *reinterpret_cast<const std::uint32_t*>(a + kActorTeamOff) == 2; };
    shielded([&] {
        if (isHostile()) DebugWatchOnEnemyUpdate(a);
    });
    shielded([&] { HostWorldAfterUpdate(a); });
    shielded([&] { KnockDownAfterUpdate(a); });
    shielded([&] { RescueAfterUpdate(a); });
}

// Debug target for g_dbgTarget: 0 = our Sora, 3 = the copy, 4 = nobody yet (scene Soras are picked per actor), 1-2 and
// the rest = a friend actor.
std::uintptr_t DebugTargetActor(std::uintptr_t exe) {
    switch (g_dbgTarget) {
        case 0: return *reinterpret_cast<const std::uintptr_t*>(exe + 0x2A171C8);
        case 3: return g_copyActor;
        case 4: return 0;
        default: return *reinterpret_cast<const std::uintptr_t*>(exe + kFriend1Actor + 8 * (g_dbgTarget - 1));
    }
}

// Mode 4 (crown research) takes each Sora actor of the running cutscene once and holds for 30 frames. Cutscene
// actors are listed at *(exe+0xB653E0): 0x60 rows of 40 bytes {object, id, handle}. Answers `a` when it is such a
// Sora not handled yet, else 0.
std::uintptr_t PickSceneSora(std::uintptr_t a, std::uintptr_t exe) {
    static const std::int32_t soraObjects[] = {571, 572, 1729, 1757, 84, 264};
    const auto* table = *reinterpret_cast<const std::uint8_t* const*>(exe + 0xB653E0);
    std::uintptr_t picked = 0;
    for (int row = 0; table && row < 0x60 && !picked; ++row) {
        const std::uint8_t* entry = table + 40 * row;
        const std::int32_t object = *reinterpret_cast<const std::int32_t*>(entry);
        bool isSora = false;
        for (const std::int32_t sora : soraObjects) {
            if (object == sora) isSora = true;
        }
        if (isSora && UnpackHandle(*reinterpret_cast<const std::uint32_t*>(entry + 8)) == a) picked = a;
    }
    for (int i = 0; picked && i < g_dbgServedCount; ++i) {
        if (g_dbgServedActors[i] == a) picked = 0;
    }
    if (picked && g_dbgServedCount < 8) g_dbgServedActors[g_dbgServedCount++] = a;
    return picked;
}

// Crown research: amount value 0xFFFF calls the game's crown pick exe+0x3A9E20(actor), which decides from the
// Proofs owned (A4/9A/9B/9C); any other value goes straight to the setter the pick ends in, exe+0x3CD8A0(actor, value).
void DebugCrownRequest(std::uintptr_t a, std::uintptr_t exe) {
    const int value = g_dbgAmount & 0xFFFF;
    const std::uintptr_t parts = *reinterpret_cast<const std::uintptr_t*>(a + 0x7B0);
    int listed = 0;
    std::uintptr_t part = parts ? *reinterpret_cast<const std::uintptr_t*>(parts + 0x68) : 0;
    while (part && listed < 64) {
        const int index = listed++;
        LogLine("debug: crown: %s part list #%d = %p (vtable exe+0x%llX, +0x288 %p)", LabelForAddress(a), index,
            reinterpret_cast<void*>(part),
            static_cast<unsigned long long>(*reinterpret_cast<const std::uintptr_t*>(part) - exe),
            *reinterpret_cast<void* const*>(part + 0x288));
        part = reinterpret_cast<std::uintptr_t (*)(std::uintptr_t)>(exe + 0x1C13B0)(part);
    }
    if (value == 0xFFFF)
        reinterpret_cast<void (*)(std::uintptr_t)>(exe + 0x3A9E20)(a);
    else
        reinterpret_cast<void (*)(std::uintptr_t, int)>(exe + 0x3CD8A0)(a, value);
    LogLine("debug: crown: %s set %s 0x%X (actor+0x7B0 = %p, %d part(s))", LabelForAddress(a),
        value == 0xFFFF ? "by the game's pick, not" : "to", value, reinterpret_cast<void*>(parts), listed);
}

// Carries out a pending debug request (damage, motion or crown research) on the actor it names.
void RunDebugRequest(std::uintptr_t a, void* actor) {
    __try {
        const std::uintptr_t exe = GameBase();
        std::uintptr_t target = DebugTargetActor(exe);
        if (g_dbgTarget == 4 && a && IsCutsceneActor(a)) target = PickSceneSora(a, exe);
        if (a != 0 && a == target) {
            if ((g_dbgAmount & 0x40000000) != 0) {
                DebugCrownRequest(a, exe);
            } else if (g_dbgAmount >= 0) {
                // Sent through our own hook so it counts as a real enemy hit (downed rule, forwarding).
                const int hp = OnApplyStatDelta(actor, -g_dbgAmount, 0, 0);
                LogLine("debug: %s takes %d damage like an enemy hit -> HP %d", LabelForAddress(a), g_dbgAmount, hp);
            } else {  // a motion request, stored as -(motion + 1)
                const int motion = -g_dbgAmount - 1;
                ProxySetMotion(a, motion);
                LogLine("debug: %s motion set to %d -> now %d", LabelForAddress(a), motion,
                    *reinterpret_cast<const std::int32_t*>(a + 0x180));
            }
            if (g_dbgTarget != 4) g_dbgTarget = -1;
        }
        if (g_dbgTarget == 4 && g_puppetFrame - g_dbgArmedFrame > 30) g_dbgTarget = -1;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_dbgTarget = -1;
    }
}

// Discards our own hit notes too old to belong to the pending hit that arrived at `arrivedMs`, consumes the first
// note recorded for that same attack and answers whether our Sora was in a reaction then (1 / 0); -1 when there
// is no such note.
int TakeOwnHitNote(std::uint64_t arrivedMs, std::uint64_t now) {
    int inReaction = -1;
    int kept = 0;
    for (int n = 0; n < g_ownHitLogLen; ++n) {
        const OwnHitSample note = g_ownHitLog[n];
        if (note.ms + kOwnHitLeadMs < arrivedMs) continue;  // stale: an older attack
        if (inReaction < 0 && note.ms <= now) {
            inReaction = note.inReaction ? 1 : 0;
            continue;
        }
        g_ownHitLog[kept++] = note;
    }
    g_ownHitLogLen = kept;
    return inReaction;
}

// Applies the queued peer hit number `idx` to our Sora, through our own rules first.
void ApplyOnePeerHit(std::uintptr_t a, void* actor, int idx, std::uint64_t now) {
    // Sora's HP is the first word of the stat slot at exe+0x2A23598. A hit arriving after he went down is
    // dropped, otherwise it would strike him during his Game Over.
    if (*reinterpret_cast<const volatile std::uint32_t*>(GameBase() + 0x2A23598) == 0) {
        LogLine("peer's hit ignored (-%d): our Sora is already down", g_hitQueueDamage[idx]);
        return;
    }
    // Our own rules take precedence (god mode included).
    const int inReactionBefore = TakeOwnHitNote(g_hitQueueTick[idx], now);
    char reason[320];
    const int finalDamage = ApplyOwnSoraHitRules(a, g_hitQueueDamage[idx], static_cast<std::uint32_t>(g_hitQueueInfo[idx]),
                                        inReactionBefore, g_hitQueueTick[idx], reason, sizeof(reason));
    if (reason[0] && HitLogPass(g_gatePeerVoided, "the peer's hit on our Sora"))
        LogLine("the peer's hit (-%d) on our Sora: %s", g_hitQueueDamage[idx], reason);
    if (finalDamage <= 0) return;
    g_peerHitLandedMs = now;  // its invincibility, if any, starts now (NoteOwnProtection)
    g_hitQueueDamage[idx] = finalDamage;
    char gains[64];
    GainsForHostsHit(a, finalDamage, static_cast<std::uint8_t>(g_hitQueueReact[idx]), gains, sizeof(gains));
    if (!RikuHoldHoldsUs()) EnqueueReaction(finalDamage, static_cast<std::uint32_t>(g_hitQueueInfo[idx]), g_hitQueueShape[idx]);
    int hpAfter = 0;
    if (ApplyGodModeHit(actor, g_hitQueueReact[idx], &hpAfter, g_hitQueueDamage[idx])) {
        LogLine("the peer's hit (-%d) on our Sora: god mode, HP %d", g_hitQueueDamage[idx], hpAfter);
        return;
    }
    if (KnockDownInterceptDamage(a, -g_hitQueueDamage[idx], g_hitQueueReact[idx], &hpAfter)) {
        LogLine("the peer's hit (-%d) on our Sora went through the downed rule -> HP %d", g_hitQueueDamage[idx], hpAfter);
        return;
    }
    hpAfter = g_origApplyStatDelta(actor, -g_hitQueueDamage[idx], 0, g_hitQueueReact[idx]);
    LogLine("applied the peer's hit to our Sora: -%d -> HP %d%s", g_hitQueueDamage[idx], hpAfter, gains);
}

// Applies the hits the peer forwarded, while our own Sora is the actor being updated.
void ApplyPendingHits(std::uintptr_t a, void* actor) {
    __try {
        if (a == *reinterpret_cast<const std::uintptr_t*>(GameBase() + 0x2A171C8)) {
            const std::uint64_t now = GetTickCount64();
            const std::uint64_t playbackDelay = static_cast<std::uint64_t>(NetLinkInterpMs());
            int kept = 0;  // the queue is compacted in place; this is the write cursor
            for (int idx = 0; idx < g_hitQueueLen; ++idx) {
                // A hit is applied only once the playback delay has passed, so it lands when our copy of the
                // host's enemy performs it on this screen; until then it stays queued.
                if (now - g_hitQueueTick[idx] < playbackDelay) {
                    if (kept != idx) {
                        g_hitQueueDamage[kept] = g_hitQueueDamage[idx];
                        g_hitQueueReact[kept] = g_hitQueueReact[idx];
                        g_hitQueueInfo[kept] = g_hitQueueInfo[idx];
                        g_hitQueueShape[kept] = g_hitQueueShape[idx];
                        g_hitQueueTick[kept] = g_hitQueueTick[idx];
                    }
                    ++kept;
                    continue;
                }
                ApplyOnePeerHit(a, actor, idx, now);
            }
            g_hitQueueLen = kept;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("puppet: exception applying a forwarded hit");
        g_hitQueueLen = 0;
    }
}

// Applies the queued peer heal number `idx` to our Sora; `statSlot` is Sora's stat block.
void ApplyOnePeerHeal(std::uintptr_t a, void* actor, int idx, std::uintptr_t statSlot) {
    const int hpNow = *reinterpret_cast<const volatile int*>(statSlot);
    const int hpMax = *reinterpret_cast<const volatile int*>(statSlot + 4);
    const auto kind = g_healQueueSource[idx];
    const bool fromSave = kind == kHealSavePoint;
    const char* label = "the other player's item";
    if (kind == kHealCureKind) label = "the other player's Cure";
    else if (fromSave) label = "the other player's save point";
    if (hpNow <= 0) {
        LogLine("%s ignored: our Sora is already dead", label);
        return;
    }
    if (kind == kHealItemMpKind) {  // an item's MP part: through the game's own MP add (it ends an MP Charge)
        volatile int* const mp = reinterpret_cast<volatile int*>(statSlot + 0x180);
        const int before = mp[0], mpMax = mp[1];
        if (mpMax <= 0) return;
        const int amount = (mpMax * g_healQueuePct[idx] + 99) / 100;
        const bool game = kh2coop::ExeCodeIs(kFnMpAdd, kSigMpAdd, sizeof(kSigMpAdd));
        if (game) {
            reinterpret_cast<std::uint64_t(__fastcall*)(std::uintptr_t, int, std::uint8_t)>(GameBase() + kFnMpAdd)(
                statSlot, amount, 0);
        } else if (before < mpMax) {
            mp[0] = before + amount < mpMax ? before + amount : mpMax;
        }
        LogLine("%s restores our MP: +%d (%d%%) %d -> %d%s", label, amount, g_healQueuePct[idx], before,
            static_cast<int>(mp[0]), game ? "" : " (written: the game's MP add didn't match)");
        return;
    }
    if (fromSave) {  // a save point refills MP as well, unless MP is 0 (still recharging)
        volatile int* const mp = reinterpret_cast<volatile int*>(statSlot + 0x180);
        const int mpMax = mp[1];
        if (*mp > 0 && *mp < mpMax) {
            LogLine("%s fills our MP: %d -> %d", label, *mp, mpMax);
            *mp = mpMax;
        }
        SavePointFillDrive(9, label);  // and the Drive gauge
        if (hpNow >= hpMax) return;  // HP is already full, nothing to report
    }
    int heal = fromSave ? hpMax - hpNow : (hpMax * g_healQueuePct[idx] + 99) / 100;
    if (heal < 1) heal = 1;
    if (KnockDownInterceptHeal(a, heal, true, label)) return;
    const int hpResult = g_origApplyStatDelta(actor, heal, 0, 0);
    LogLine("%s healed our Sora: +%d -> HP %d", label, heal, hpResult);
}

// Applies the heals the other player forwarded, while our own Sora is the actor being updated.
void ApplyPendingHeals(std::uintptr_t a, void* actor) {
    __try {
        if (a == *reinterpret_cast<const std::uintptr_t*>(GameBase() + 0x2A171C8)) {
            const std::uintptr_t statSlot = GameBase() + 0x2A23598;  // Sora's stats: HP, max HP, ... MP at +0x180
            for (int idx = 0; idx < g_healQueueLen; ++idx) ApplyOnePeerHeal(a, actor, idx, statSlot);
            g_healQueueLen = 0;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("puppet: exception applying a heal from the other player");
        g_healQueueLen = 0;
    }
}

// Hides a copy whose player is in a scene this game is not in, or hidden by the script that holds them (scene_away_rules.hpp).
// Only what is drawn changes: the copy is still driven. `poseCurrent`: the owner's pose is fresh and from this room.
void SceneAwayFor(std::uintptr_t a, const PeerPose& owner, bool poseCurrent) {
    bool viewerInScene = true;  // unreadable: not away
    __try {
        viewerInScene = *reinterpret_cast<const volatile std::uint32_t*>(GameBase() + offsets::kSceneState) == 3;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    const scene_away::Why away = scene_away::Away(owner.inScene,
        scene_away::HeldByAScript(static_cast<int>(owner.motion), owner.otherBank), owner.hiddenHeld, poseCurrent, viewerInScene);
    scene_away::State& state = scene_away::StateOf(g_sceneAway, a);
    switch (scene_away::Step(state, a, away, GetTickCount64())) {
        case scene_away::Act::kHide:
            if (!StandInShowActor(a, false)) return;
            state.hidden = true;
            if (away == scene_away::Why::kHeld) {
                LogLine("puppet: a Sora copy hidden (exe+0x%llX): the script that holds its player has hidden them",
                    static_cast<unsigned long long>(a - GameBase()));
                return;
            }
            InfoPanelNotice(L"Player 1 is in a scene. Keep going!", 4000);
            LogLine("puppet: the host's Sora copy hidden (the host is in a scene)");
            return;
        case scene_away::Act::kShow: {
            bool otherRule = StandInHidesCopy(a);  // a die or card, or a player who isn't here, keeps it hidden
            for (const std::uintptr_t hidden : g_partyHidden) otherRule = otherRule || hidden == a;
            if (!otherRule) StandInShowActor(a, true);
            if (PlayerIdOfCopy(a) == 0) LogLine("puppet: the host's Sora copy shown again");
            else LogLine("puppet: a Sora copy shown again (exe+0x%llX)", static_cast<unsigned long long>(a - GameBase()));
            return;
        }
        case scene_away::Act::kNone:
            return;
    }
}

// Finally poses whichever stand-in this actor is.
void PoseStandIn(std::uintptr_t a) {
    if (g_driving && a == g_drivenActor) {
        ++g_transformTotal;
        bool anyHidden = false;
        for (std::uintptr_t hidden : g_partyHidden) anyHidden = anyHidden || hidden != 0;
        if (anyHidden)
            PartyCopyShown(PlayerIdOfCopy(a), a, true);  // the copy we drive has its player here: never left hidden
        SceneAwayFor(a, g_peerPose, true);
        __try {
            if (!IsCopyScriptHeld(a)) {
                DriveMotionFor(a, g_peerPose, g_prevMotion, g_stance, g_copyClock);  // no friend AI picks the copy's motion
                WritePoseTransform(a, g_peerPose);  // after the actor's own update, so our values win
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            LogLine("puppet: exception writing transform");
        }
        return;
    }
    if (PartyPeerForActor(a) >= 0 && a != g_copyActor) {
        PeerPose peerPose{};
        if (!(PartyPlayerPoseForActor(a, peerPose) && peerPose.hasActor)) {
            SceneAwayFor(a, peerPose, false);
            __try {
                HoldPartyCollision(PartyPeerForActor(a), a);  // nobody bumps into a hidden copy
            } __except (EXCEPTION_EXECUTE_HANDLER) {
            }
            PartyCopyShown(PartyPeerForActor(a), a, false);
            return;
        }
        const int slot = PartyPeerForActor(a);
        if (slot < 0 || slot >= kPartyPlayerCount || ExtraHeldByScript(a, slot)) return;
        PartyCopyShown(slot, a, true);
        SceneAwayFor(a, peerPose, true);
        if (g_partyMotionActor[slot] != a) {
            g_partyMotionActor[slot] = a;
            g_partyLastMotion[slot] = -1;
            g_partyClock[slot] = copy_clock::ClockState{};
        }
        DriveMotionFor(a, peerPose, g_partyLastMotion[slot], g_partyStance[slot], g_partyClock[slot]);
        ApplyPartyTransform(a, peerPose, slot);
        return;
    }
    if (!g_driving && a == g_copyActor && a != 0 && a != g_fadedCopy) {
        // A scene can park the host at (0, 0, 0), which stops the driving: the copy stays hidden while that pose is
        // current, and comes back when the host quits or stalls.
        bool current = false;
        __try {
            const auto where = reinterpret_cast<const volatile std::uint8_t*>(GameBase() + kNow);
            current = g_puppetFrame - g_peerPoseFrame <= kStaleAfterFrames && g_peerPose.world == where[0] &&
                      g_peerPose.room == where[1];
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        SceneAwayFor(a, g_peerPose, current);
        __try {
            PinCloneHold(a);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            LogLine("puppet: exception holding the Sora copy");
        }
        // The party size is a maximum: a place nobody took, or whose player left or is in another room, shows no character, also
        // in a party of two (its copy would stand there frozen). The driving branch above shows it again with that player's first
        // pose.
        // Not while a boss script holds it (the script moves it; the extras' branch leaves a held copy too).
        bool held = true;
        __try {
            held = IsCopyScriptHeld(a);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        if (!held) PartyCopyShown(PlayerIdOfCopy(a), a, false);
    }
}

void __fastcall OnPerEntityUpdate(void* actor) {
    const auto a = reinterpret_cast<std::uintptr_t>(actor);
    // An actor still waiting for its look swap is not run through the game's update at all.
    if (FormSkinActorPending(a)) {
        StaleOnHoldSelfTest();
        FormSkinHeldStep(a);
        if (a == g_copyActor) g_copySeenNow = g_copyActor;
        ++g_entityUpdatesInFrame;
        return;
    }
    const std::uintptr_t outerUpdating = g_inUpdateActor;
    g_inUpdateActor = a;
    const std::uintptr_t ourCarpet = RideTwinBefore(a);
    const PlayerSlotSwap slotSwap = BeginSlotSwap(a);
    __try {
        EntryStepBeforeUpdate(a);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    g_origPerEntityUpdate(actor);
    dead_parent::DeadParentAfterUpdate(a);  // an actor that died inside this update lets go of its children
    EndSlotSwap(slotSwap);
    g_inUpdateActor = outerUpdating;
    FormSkinAfterActorUpdate(a);  // an ended Keyblade's teardown must not leave the copy's slot empty for the effect task
    ++g_entityUpdatesInFrame;
    if (g_puppetOn) TrackCopyCandidate(a);
    RunUpdateWatchers(a);
    if (g_dbgTarget >= 0) RunDebugRequest(a, actor);
    if (g_puppetOn) NoteOwnProtection(a);
    if (g_hitQueueLen > 0) ApplyPendingHits(a, actor);
    if (g_healQueueLen > 0) ApplyPendingHeals(a, actor);
    PoseStandIn(a);
    RideTwinAfter(a, ourCarpet);
}

// The Sora stat sheet's Drive Form link. The game keeps one stat sheet per character (exe+0x3C04E0), so the Sora
// copy shares our Sora's (the same +0x5C0). Each Sora writes its own form (+0xDE0) into it: the constructor
// exe+0x3A7A40 (exe+0x3C0620) and the refreshes exe+0x3A9220 (actor) and exe+0x3A7890 (vtable: self, actor) all
// call exe+0x3C26C0(sheet, form), which sets +0x254 to the handle of that form's save record (0 for no form).
// The copy is never in a form, so its refresh cleared our Valor's link, and Valor's level-up (exe+0x3E8380, on a
// hit) then wrote through the null record (host crash at exe+0x3E84B3). So the copy's refreshes do only their
// recalculation (exe+0x3D6850), and each frame our Sora's link is set back the game's way when it doesn't match
// our form (anything else that clears it, e.g. the copy built after a Drive, is repaired the same way).
// KH2COOP_SORA_SHEET_FIX=0 turns both off, and OnChangeTime, OnChangeMpCharge, OnBlowLanded and OnPlayerHurt.
constexpr std::uintptr_t kFnSheetRefresh = 0x3A9220;    // (actor)
constexpr std::uint8_t kSigSheetRefresh[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9};
constexpr std::uintptr_t kFnSheetRefreshVt = 0x3A7890;  // (self, actor)
constexpr std::uint8_t kSigSheetRefreshVt[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20,
                                               0x48, 0x8B, 0x8A, 0xC0, 0x05, 0x00, 0x00};
constexpr std::uintptr_t kFnSheetRecalc = 0x3D6850;     // (actor): the refresh's recalculation of the sheet
constexpr std::uintptr_t kFnSheetSetForm = 0x3C26C0;    // (sheet, form): +0x254 = handle of the form's record
constexpr std::uintptr_t kSheetPoolRva = 0x2A17290, kSheetPoolEndRva = 0x2A23810;  // 0x278 bytes each
constexpr std::uintptr_t kSheetCharIdOff = 0x260, kSheetFormLinkOff = 0x254, kActorFormOff = 0xDE0;
constexpr std::uintptr_t kFormRecordsRva = 0x9ABDA0 + 0xE04;  // form 1's save record; 0x38 bytes each, forms 1-10
using SheetRefreshVtFn = void(__fastcall*)(std::uintptr_t self, std::uintptr_t actor);
VoidActorFn g_origSheetRefresh = nullptr;
SheetRefreshVtFn g_origSheetRefreshVt = nullptr;
bool g_sheetFixOn = true;
bool g_formTrace = false;
std::uint32_t g_copySheetSkipCount = 0, g_sheetRepairCount = 0;

struct SheetTraceRow {
    const char* label;
    std::uintptr_t actor, objectRow, sheet, formRecord;
    std::uint32_t object, link;
    std::int32_t character, form;
};
struct SheetTraceCache {
    std::uintptr_t target;
    int site;
    std::uint64_t hash;
    bool used;
};
SheetTraceCache g_sheetTraceCache[64]{};
unsigned g_sheetTraceEvents = 0;

void TraceHash(std::uint64_t& hash, std::uint64_t value) {
    for (unsigned i = 0; i < 8; ++i) {
        hash ^= static_cast<std::uint8_t>(value >> (i * 8));
        hash *= 1099511628211ull;
    }
}

void TraceSheetRow(SheetTraceRow& row, const char* label, std::uintptr_t actor) {
    row = {};
    row.label = label;
    row.actor = actor;
    if (!actor) return;
    row.objectRow = *reinterpret_cast<const std::uintptr_t*>(actor + 0x918);
    if (row.objectRow) row.object = *reinterpret_cast<const std::uint32_t*>(row.objectRow);
    row.sheet = *reinterpret_cast<const std::uintptr_t*>(actor + kActorStatsOff);
    row.form = *reinterpret_cast<const std::int32_t*>(actor + kActorFormOff);
    if (!row.sheet) return;
    row.character = *reinterpret_cast<const std::int32_t*>(row.sheet + kSheetCharIdOff);
    row.link = *reinterpret_cast<const std::uint32_t*>(row.sheet + kSheetFormLinkOff);
    row.formRecord = IsGameHandleValid(row.link) ? ResolveHandleAddress(row.link) : 0;
}

// KH2COOP_FORM_TRACE=1: observe target and every registered player's sheet before/after
// the native refresh. Emit only when any tracked actor, form, or sheet link changes.
void TraceSheetRefresh(const char* site, int siteId, const char* phase, std::uintptr_t self,
                       std::uintptr_t target, bool skipped) {
    if (!g_formTrace || !target || g_sheetTraceEvents >= 128) return;
    __try {
        std::uintptr_t exe = GameBase();
        std::uintptr_t local = *reinterpret_cast<const std::uintptr_t*>(exe + kPlayer);
        if (target != local && target != g_copyActor && PartyPeerForActor(target) < 0) return;
        constexpr unsigned kRows = 3 + kPartyPlayerCount;  // target, local, clone, then every peer's copy
        std::uintptr_t actors[kRows] = {target, local, g_copyActor};
        const char* labels[kRows] = {"target", "local", "clone"};
        static const char* const kPeerLabels[] = {"peer0", "peer1", "peer2", "peer3", "peer4", "peer5", "peer6", "peer7"};
        static_assert(sizeof(kPeerLabels) / sizeof(kPeerLabels[0]) >= kPartyPlayerCount, "a label for every peer");
        for (unsigned peer = 0; peer < kPartyPlayerCount; ++peer) {
            actors[3 + peer] = PartyPlayerForPeer(peer);
            labels[3 + peer] = kPeerLabels[peer];
        }
        SheetTraceRow rows[kRows]{};
        unsigned count = 0;
        std::uint64_t hash = 1469598103934665603ull;
        for (unsigned i = 0; i < kRows; ++i) {
            if (!actors[i]) continue;
            bool duplicate = false;
            for (unsigned j = 0; j < count; ++j)
                if (rows[j].actor == actors[i]) { duplicate = true; break; }
            if (duplicate) continue;
            TraceSheetRow(rows[count], labels[i], actors[i]);
            SheetTraceRow& row = rows[count++];
            TraceHash(hash, row.actor);
            TraceHash(hash, row.objectRow);
            TraceHash(hash, row.object);
            TraceHash(hash, row.sheet);
            TraceHash(hash, static_cast<std::uint32_t>(row.character));
            TraceHash(hash, static_cast<std::uint32_t>(row.form));
            TraceHash(hash, row.link);
            TraceHash(hash, row.formRecord);
        }
        SheetTraceCache* cache = nullptr;
        for (auto& candidate : g_sheetTraceCache) {
            if (candidate.used && candidate.target == target && candidate.site == siteId) {
                cache = &candidate;
                break;
            }
            if (!candidate.used && !cache) cache = &candidate;
        }
        if (!cache) return;
        if (cache->used && cache->target == target && cache->site == siteId && cache->hash == hash) return;
        *cache = {target, siteId, hash, true};
        ++g_sheetTraceEvents;
        LogLine("form trace: %s %s self %p target %p peer %d clone %d skip %d; tracked sheets %u hash %016llX",
            site, phase, reinterpret_cast<void*>(self), reinterpret_cast<void*>(target),
            PartyPeerForActor(target), target == g_copyActor ? 1 : 0, skipped ? 1 : 0, count,
            static_cast<unsigned long long>(hash));
        for (unsigned i = 0; i < count; ++i) {
            const auto& row = rows[i];
            LogLine("form trace:   %s actor %p object-row %p object %#x sheet %p char %d actor-form %d link %#x -> record %p",
                row.label, reinterpret_cast<void*>(row.actor), reinterpret_cast<void*>(row.objectRow), row.object,
                reinterpret_cast<void*>(row.sheet), row.character, row.form, row.link,
                reinterpret_cast<void*>(row.formRecord));
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("form trace: exception reading %s %s target %p", site, phase, reinterpret_cast<void*>(target));
    }
}

void __fastcall OnSheetRefresh(void* actor) {
    const auto target = reinterpret_cast<std::uintptr_t>(actor);
    const bool skipNative = g_sheetFixOn && IsPlayerCopy(target);
    TraceSheetRefresh("refresh", 0, "before", 0, target, skipNative);
    if (skipNative) {
        // The copy only gets the plain stat recalculation, never the form-link refresh.
        ++g_copySheetSkipCount;
        reinterpret_cast<VoidActorFn>(GameBase() + kFnSheetRecalc)(actor);
        TraceSheetRefresh("refresh", 0, "after-recalc", 0, target, true);
        return;
    }
    g_origSheetRefresh(actor);
    TraceSheetRefresh("refresh", 0, "after-native", 0, target, false);
}

void __fastcall OnSheetRefreshVirtual(std::uintptr_t self, std::uintptr_t actor) {
    const bool skipNative = g_sheetFixOn && IsPlayerCopy(actor);
    TraceSheetRefresh("refresh-vt", 1, "before", self, actor, skipNative);
    if (skipNative) {
        ++g_copySheetSkipCount;
        reinterpret_cast<VoidActorFn>(GameBase() + kFnSheetRecalc)(reinterpret_cast<void*>(actor));
        TraceSheetRefresh("refresh-vt", 1, "after-recalc", self, actor, true);
        return;
    }
    g_origSheetRefreshVt(self, actor);
    TraceSheetRefresh("refresh-vt", 1, "after-native", self, actor, false);
}

}  // namespace

namespace {

// Hook installers: the signature array's size is taken from its type, and the detour and the saved original keep
// their own function pointer types. Both return the install result.
template <std::size_t N, class Detour, class Real>
bool Install(std::uintptr_t rva, const std::uint8_t (&signature)[N], Detour detour, Real* original, const char* label) {
    return InstallHook(rva, signature, N, reinterpret_cast<void*>(detour), reinterpret_cast<void**>(original), label);
}

template <std::size_t N, class Detour, class Real>
bool InstallAlways(std::uintptr_t rva, const std::uint8_t (&signature)[N], Detour detour, Real* original,
                   const char* label) {
    return InstallHookAlways(rva, signature, N, reinterpret_cast<void*>(detour), reinterpret_cast<void**>(original),
                              label);
}

bool SwitchIsOn(const char* key, int fallback) { return SettingInt(key, fallback) == 1; }

// The three core hooks are chained: a failure stops the chain, and the puppet depends on all of them.
bool InstallCoreHooks() {
    bool ok = Install(kFnPerEntityUpdate, kSigPerEntityUpdate, OnPerEntityUpdate, &g_origPerEntityUpdate,
                      "PerEntityUpdate");
    if (ok) ok = Install(kFnFriendAi, kSigFriendAi, OnFriendAi, &g_origFriendAi, "FriendAI");
    if (ok) ok = InstallAlways(kFnMotionChainSet, kSigMotionChainSet, OnMotionChainSet, &g_origMotionChainSet,
                               "MotionChainSet");
    return ok;
}

// Damage hooks: the stat-delta hook comes first, and the hit hooks go in only when its original was captured.
void InstallDamageHooks(bool coreHooked) {
    if (!coreHooked) return;
    Install(kFnApplyStatDelta, kSigApplyStatDelta, OnApplyStatDelta, &g_origApplyStatDelta, "ApplyStatDelta (HP log)");
    if (!g_origApplyStatDelta) return;
    Install(kFnApplyHit, kSigApplyHit, OnApplyHit, &g_origApplyHit, "hit apply (raw hits on the copy for its owner)");
    Install(kFnEnemyHitLanded, kSigEnemyHitLanded, OnEnemyHitLanded, &g_origEnemyHitLanded,
            "enemy hit landed (a boss in one player's reaction command does not answer the others' hits)");
    if (g_origEnemyHitLanded) HitLandInit();
    if (HeldHitGuardMode() > 0)  // held-hit guard
        Install(kFnReactionEntry, kSigReactionEntry, OnReactionEntry, &g_origReactionEntry,
                "hit reaction entry (a held copy's reaction left out)");
    if (HeldHitGuardMode() > 0)  // held-hit guard: the script native
        Install(kFnReactPicker, kSigReactPicker, OnReactPicker, &g_origReactPicker,
                "reaction picker, script native door (a held copy's flinch left out)");
    if (SetLookupGuardMode() > 0)  // motion set lookup guard
        Install(kFnSetLookup, kSigSetLookup, OnSetLookup, &g_origSetLookup, "motion set lookup (a stale -1 made 'no clip')");
    if (SwitchIsOn("KH2COOP_REFLECT_OWN_ONLY", 1)) {
        Install(kPlayerProtected, kSigPlayerProtected, OnPlayerProtected, &g_origPlayerProtected,
                "player protection check (Reflect protects its caster only)");
        Install(kFnActorProtected, kSigActorProtected, OnActorProtected, &g_origActorProtected,
                "player protection check, second class (same)");
    }
    Install(kFnHitSpeed, kSigHitSpeed, OnHitSpeedRead, &g_origHitSpeed,
            "hit knockback speed (the host's for a replayed reaction)");
    Install(kFnHitPush, kSigHitPush, OnHitPushVector, &g_origHitPush, "hit knockback values (same)");
}

// Settings that the damage code reads, then the test switches that follow them.
void ReadDamageSettings() {
    g_leaveCollision = SwitchIsOn("KH2COOP_PUPPET_COLLIDE", 1);
    g_hitForwarding = g_origApplyStatDelta && SwitchIsOn("KH2COOP_FORWARD_HITS", 1);
    g_godMode = g_origApplyStatDelta && SwitchIsOn("KH2COOP_GOD", 0);
    g_hitCompareOn = SwitchIsOn("KH2COOP_HIT_COMPARE", 1);
    g_comboTraceOn = SwitchIsOn("KH2COOP_COMBO_TRACE", 1);
    if (g_comboTraceOn)
        LogLine("combo trace: on: our Sora's attack motions and Attack presses are logged (up to %u lines)",
            kComboLogCap);
    g_forceBadItem = SwitchIsOn("KH2COOP_TEST_BAD_ITEM", 0);
    g_forcedCopyTeam = SettingInt("KH2COOP_TEST_COPY_TEAM", -1);
    g_forceAnti = SwitchIsOn("KH2COOP_TEST_ANTI", 0);
    if (g_forceAnti) LogLine("puppet: TEST setting: every Drive into Valor/Wisdom/Limit/Master rolls Anti at 100%%");
}

// Drive-form, held-step and form-trace hooks; they go in whatever happened before.
void InstallFormHooks() {
    Install(kFnFormRoll, kSigFormRoll, OnFormRoll, &g_origFormRoll, "Drive form roll (Anti Form log)");
    Install(kFnFormChange, kSigFormChange, OnFormChange, &g_origFormChange, "form change (log)");
    g_copyHookSuppressed = SwitchIsOn("KH2COOP_COPY_HOOK_GUARD", 1);
    g_ownHookGuard = SwitchIsOn("KH2COOP_OWN_HOOK_GUARD", 1);
    Install(kFnHeldStep, kSigHeldStep, OnHeldStep, &g_origHeldStep,
            "held player step (friend: no host enemy's scene on the copy or our Sora)");
    g_formTrace = SwitchIsOn("KH2COOP_FORM_TRACE", 0);
    if (g_formTrace) LogLine("form trace: enabled for local Sora, the Sora copy, and registered remote player actors");
}

// The stat-sheet refresh pair goes in only while the sheet fix is requested.
void InstallSheetHooks() {
    g_sheetFixOn = SwitchIsOn("KH2COOP_SORA_SHEET_FIX", 1);
    if (g_sheetFixOn) {
        Install(kFnSheetRefresh, kSigSheetRefresh, OnSheetRefresh, &g_origSheetRefresh,
                "Sora sheet refresh (the copy keeps out of our form link)");
        Install(kFnSheetRefreshVt, kSigSheetRefreshVt, OnSheetRefreshVirtual, &g_origSheetRefreshVt,
                "Sora sheet refresh 2 (the copy keeps out of our form link)");
    }
    LogLine("puppet: Sora sheet fix %s", g_sheetFixOn ? "on: our Drive Form's link in the shared Sora stat sheet is kept"
                                                : "OFF (KH2COOP_SORA_SHEET_FIX=0)");
    if (g_forcedCopyTeam >= 0) LogLine("puppet: TEST setting: the Sora copy's team held at %d", g_forcedCopyTeam);
    if (SwitchIsOn("KH2COOP_TRACE_STAT2", 0))
        Install(kFnStatDelta2, kSigStatDelta2, OnStatDeltaApplied, &g_origStatDelta2, "stat change twin (trace)");
}

// Item guard and the remaining test switches.
void ReadGuardSettings() {
    g_itemGuardOn = SwitchIsOn("KH2COOP_ITEM_GUARD", 1);
    if (g_forceBadItem || !g_itemGuardOn)
        LogLine("puppet: TEST settings: bad item %d, item guard %d", g_forceBadItem ? 1 : 0, g_itemGuardOn ? 1 : 0);
    if (g_godMode) LogLine("puppet: GOD MODE on (KH2COOP_GOD=1, test setting): hits on the party cost no HP");
    g_enemyGodMode = g_origApplyStatDelta && SwitchIsOn("KH2COOP_ENEMY_GOD", 0);
    if (g_enemyGodMode) LogLine("puppet: ENEMY GOD MODE on (KH2COOP_ENEMY_GOD=1, test setting): hits on enemies cost no HP");
    g_testOneHitKill = g_origApplyStatDelta && SwitchIsOn("KH2COOP_TEST_ONE_HIT", 0);
    if (g_testOneHitKill) LogLine("puppet: TEST setting: any damage to an enemy takes all its HP (KH2COOP_TEST_ONE_HIT=1)");
}

// Command, menu and player hooks need the puppet on; the first three also need the stat-delta original.
void InstallCommandHooks() {
    if (g_origApplyStatDelta) {
        InstallAlways(kFnCmdExecute, kSigCmdExecute, HookCmdExecute, &g_origCmdExecute,
                      "command execute (target = the copy?)");
        Install(kFnLimitState, kSigLimitState, OnLimitStateCheck, &g_origLimitState,
                "Limit menu state (greyed with no companion)");
        Install(kFnItemApply, kSigItemApply, HookItemApply, &g_origItemApply,
                "item use (items on the copy heal its owner)");
    }
    Install(kFnCmdMenuUpdate, kSigCmdMenuUpdate, OnCommandMenuUpdate, &g_origCmdMenuUpdate,
            "command menu update (Sora's only)");
    if (g_sheetFixOn) {
        Install(kFnChangeTime, kSigChangeTime, OnChangeTime, &g_origChangeTime, "form and summon time (our own body's only)");
        Install(kFnChangeMpCharge, kSigChangeMpCharge, OnChangeMpCharge, &g_origChangeMpCharge, "MP charge time (our own body's only)");
        Install(kFnBlowLanded, kSigBlowLanded, OnBlowLanded, &g_origBlowLanded, "blow landed (a copy's leaves our gauge alone)");
        Install(kFnPlayerHurt, kSigPlayerHurt, OnPlayerHurt, &g_origPlayerHurt, "player hurt (a copy's leaves our gauge alone)");
    }
    InstallAlways(kFnPlayerCommand, kSigPlayerCommand, OnPlayerCommand, &g_origPlayerCommand,
                  "player command (Sora's only, e.g. Limits)");
    Install(kFnRunCommand, kSigRunCommand, OnRunCommand, &g_origRunCommand,
            "command record run (Sora's only, e.g. spells)");
    Install(kFnPlayerTick, kSigPlayerTick, OnPlayerTick, &g_origPlayerTick, "player summon check (not on the copy)");
    g_itemTrigHooked =
        Install(kFnItemTrigger, kSigItemTrigger, OnItemTrigger, &g_origItemTrigger, "item motion trigger (not on the copy)");
    Install(kFnSpellTrigger, kSigSpellTrigger, OnSpellTrigger, &g_origSpellTrigger,
            "spell cast trigger (not on the copy)");
    Install(kFnBuildMember, kSigBuildMember, OnBuildMember, &g_origBuildMember,
            "party member build (not the copy's entry)");
    Install(kFnRemovePlayerA, kSigRemovePlayer, OnRemovePlayerFirst, &g_origRemovePlayerA,
            "player removal (not the player's cleanup for a removed copy)");
    Install(kFnRemovePlayerB, kSigRemovePlayer, OnRemovePlayerSecond, &g_origRemovePlayerB,
            "player removal method (same)");
}

}  // namespace

void ProxyInit() {
    if (SettingInt("KH2COOP_PUPPET", 1) != 1) return;
    FormSkinInit();

    const bool coreHooked = InstallCoreHooks();
    InstallDamageHooks(coreHooked);
    ReadDamageSettings();
    InstallFormHooks();
    InstallSheetHooks();
    ReadGuardSettings();

    // The puppet is enabled only with the core chain in place and the motion setter matching its signature.
    if (coreHooked && kh2coop::ExeCodeIs(kFnSetMotion, kSigSetMotion, sizeof(kSigSetMotion))) {
        g_origSetMotion = reinterpret_cast<SetMotionFn>(GameBase() + kFnSetMotion);
        g_puppetOn = true;
    }

    if (g_puppetOn && SwitchIsOn("KH2COOP_CLONE_TARGET", 1))
        g_cloneAsTarget = Install(kFnGetFriend, kSigGetFriend, OnGetFriend, &g_origGetFriend, "GetFriend (clone target)");
    LogLine("puppet: %s", g_puppetOn ? "ready; mode: real Sora copy beside the party (extra copy)"
                                : "DISABLED (hook setup failed)");

    if (g_puppetOn) InstallCommandHooks();
}

// Drops the queued peer hits and heals that waited longer than packet_checks::kQueuedEntryMaxAgeMs: they are applied only while our
// own Sora is the actor being updated, and a load or a cutscene keeps that from happening for a long while.
static void DropStalePeerEntries() {
    const std::uint64_t now = GetTickCount64();
    int kept = 0;
    for (int idx = 0; idx < g_hitQueueLen; ++idx) {
        if (!packet_checks::QueuedEntryFresh(g_hitQueueTick[idx], now)) continue;
        if (kept != idx) {
            g_hitQueueDamage[kept] = g_hitQueueDamage[idx];
            g_hitQueueReact[kept] = g_hitQueueReact[idx];
            g_hitQueueInfo[kept] = g_hitQueueInfo[idx];
            g_hitQueueShape[kept] = g_hitQueueShape[idx];
            g_hitQueueTick[kept] = g_hitQueueTick[idx];
        }
        ++kept;
    }
    if (kept != g_hitQueueLen) LogLine("puppet: %d forwarded hit(s) dropped: they waited too long", g_hitQueueLen - kept);
    g_hitQueueLen = kept;
    kept = 0;
    for (int idx = 0; idx < g_healQueueLen; ++idx) {
        if (!packet_checks::QueuedEntryFresh(g_healQueueTick[idx], now)) continue;
        if (kept != idx) {
            g_healQueuePct[kept] = g_healQueuePct[idx];
            g_healQueueSource[kept] = g_healQueueSource[idx];
            g_healQueueTick[kept] = g_healQueueTick[idx];
        }
        ++kept;
    }
    if (kept != g_healQueueLen) LogLine("puppet: %d forwarded heal(s) dropped: they waited too long", g_healQueueLen - kept);
    g_healQueueLen = kept;
}

void ProxyFlingOurSora(const float (&dir)[4]) {
    __try {
        const std::uintptr_t sora = SoraBodyNow();
        const std::uintptr_t usual = *reinterpret_cast<const std::uintptr_t*>(GameBase() + kUsualHit);
        if (!sora || !usual) return;
        QueuedReaction r{};
        std::memcpy(r.shape.dir, dir, sizeof r.shape.dir);
        r.shape.speed = *reinterpret_cast<const float*>(usual + 0x30);
        std::memcpy(r.shape.push, reinterpret_cast<const void*>(usual + 0x24), sizeof r.shape.push);
        r.info = kHitInfoValidBit | 4u << 8 | 4u << 16;  // reaction 4, kind 4: thrown through the air
        StartQueuedReaction(sora, r);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ClearReplayState();
        LogLine("hit reaction: exception while our Sora was flung away");
    }
}

void ProxyOnPeerHit(int damage, int react, int info, const HitShape& shape) {
    // Queues the peer's hit for the frame loop; a full queue drops it. The numbers go to the game's apply and reaction
    // code as they come, so a hit outside the ranges our senders make is dropped (packet_checks.hpp).
    if (!g_hitForwarding || g_hitQueueLen >= kPendingHitCap) return;
    damage = packet_checks::HitDamageChecked(damage);
    if (damage <= 0) return;
    if (!packet_checks::HitReactionOk(react) || !packet_checks::ShapeOk(shape.dir, shape.speed, shape.push)) {
        static unsigned logs = 0;
        if (logs++ < 10) LogLine("puppet: the peer's hit (-%d, reaction %d) has numbers out of range: dropped", damage, react);
        return;
    }
    DropStalePeerEntries();
    const int at = g_hitQueueLen;
    g_hitQueueDamage[at] = damage;
    g_hitQueueReact[at] = react;
    g_hitQueueInfo[at] = info;
    g_hitQueueShape[at] = shape;
    g_hitQueueTick[at] = GetTickCount64();
    g_hitQueueLen = at + 1;
}

void ProxyOnPeerHeal(int percent, int source) {
    // Queues the peer's heal for the frame loop; a full queue drops it.
    if (!g_origApplyStatDelta || g_healQueueLen >= kHealQueueCap) return;
    percent = packet_checks::HealPercentChecked(percent, source);  // 1..100, a source our senders make (else 0)
    if (percent <= 0) return;
    const int at = g_healQueueLen;
    g_healQueuePct[at] = percent;
    g_healQueueSource[at] = source;
    g_healQueueTick[at] = GetTickCount64();
    g_healQueueLen = at + 1;
}

void ProxyOnPeerPose(const PeerPose& pose) {
    g_peerPoseFrame = g_puppetFrame;  // the frame this pose arrived in
    g_peerPose = pose;
}

void ProxyOnPeerPose(int peerId, const PeerPose& pose) {
    PartyPlayersOnPose(peerId, pose);
}

void ProxyDebugDamage(int who, int amount) {
    if (g_origApplyStatDelta == nullptr) return;
    if (who < 0 || who > 4 || amount == 0) return;
    // Target 4 (the scene Soras) belongs to the crown research: it only counts with the flag bit in the amount.
    if (who == 4 && (amount & 0x40000000) == 0) return;
    g_dbgArmedFrame = g_puppetFrame;
    g_dbgServedCount = 0;
    g_dbgAmount = amount;
    g_dbgTarget = who;
}

void ProxyDebugMotion(int motion) {
    g_debugMotion = motion;
    LogLine("debug: the copies play motion %d%s", motion, motion < 0 ? " (off: their player's own again)" : "");
}

void ProxyDebugLowHp(int hp) {
    g_godHoldHp = hp < 0 ? 0 : hp;
    if (g_godHoldHp == 0) {
        LogLine("debug: low-HP hold off");
        return;
    }
    LogLine("debug: low-HP hold on: god mode leaves our Sora at HP %d after a hit%s", g_godHoldHp,
        g_godMode ? "" : " (no effect: KH2COOP_GOD is off)");
}


// Zeroes `bytes` bytes at `base + offset`; used to stop all motion after a teleport.
static void ClearActorBlock(std::uintptr_t base, std::size_t offset, std::size_t bytes) {
    std::memset(reinterpret_cast<void*>(base + offset), 0, bytes);
}

void ProxyDebugTeleport(float x, float y, float z) {
    __try {
        const std::uintptr_t player = *reinterpret_cast<const std::uintptr_t*>(GameBase() + 0x2A171C8);
        if (!player) return;
        if (!ProxyIsFieldPlayer(player)) {  // the list head is another object for a few frames
            LogLine("debug command: teleport skipped: the game's player is not our field Sora");
            return;
        }
        float* const pos = reinterpret_cast<float*>(player + kActorEntityOff + kEntityPosOff);
        LogLine("debug command: teleport our Sora from (%.0f, %.0f, %.0f) to (%.0f, %.0f, %.0f)", pos[0], pos[1], pos[2],
            x, y, z);
        pos[0] = x;
        pos[1] = y;
        pos[2] = z;
        // No leftover speed, carry or acceleration from the old spot.
        ClearActorBlock(player, kActorVelOff, 3 * sizeof(float));
        ClearActorBlock(player, kActorCarryOff, 3 * sizeof(float));
        ClearActorBlock(player, kActorAccelOff, 0x18);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        // No Sora in memory yet: nothing to move.
    }
}


int ProxyApplyHp(std::uintptr_t actor, int delta, int react) {
    return ProxyApplyStat(actor, delta, 0 /* HP */, react);
}


int ProxyApplyStat(std::uintptr_t actor, int delta, int stat, int react) {
    if (!g_origApplyStatDelta) return -1;
    return g_origApplyStatDelta(reinterpret_cast<void*>(actor), delta, stat, react);
}


int ProxyApplyHit(std::uintptr_t actor, int damage, int react) {
    const int amount = ForceOneHitDamage(actor, damage);
    // God mode may swallow the hit; the HP to display then comes back through shownHp.
    int shownHp = 0;
    if (ApplyGodModeHit(reinterpret_cast<void*>(actor), react, &shownHp, amount)) return shownHp;
    return ProxyApplyHp(actor, -amount, react);
}

int PlayerIdOfCopy(std::uintptr_t actor) {
    if (!IsPlayerCopy(actor)) return -1;
    const int peer = PartyPeerForActor(actor);
    return peer >= 0 ? peer : 1 - static_cast<int>(NetLinkPlayerId());  // two players: the other one
}

bool ProxyHasMotion(std::uintptr_t actor, int motion) {
    return ActorHasMotion(actor, motion);
}

// As the motion start does it (exe+0x3C8CD0, 0x3C8A40): the number's entry, its file from the second set, else from the main
// one, and that file's clip (its first entry of type 9).
std::uintptr_t ProxyClipOf(std::uintptr_t actor, int motion) {
    if (!ActorHasMotion(actor, motion) || FormSkinActorPending(actor)) return 0;
    __try {
        const std::uintptr_t base = GameBase(), ctrl = actor + kActorMotionCtrlOff;
        const auto entryOf = reinterpret_cast<int(__fastcall*)(std::uintptr_t, int)>(base + kFindMotion);
        const auto fileOf = reinterpret_cast<std::uintptr_t(__fastcall*)(std::uintptr_t, int)>(base + kFnSetLookup);
        const auto barEntry = reinterpret_cast<std::uintptr_t(__fastcall*)(std::uintptr_t, int, int)>(base + 0x3A6420);
        const int entry = entryOf(ctrl, motion);
        const std::uintptr_t main = *reinterpret_cast<const volatile std::uintptr_t*>(ctrl);
        const std::uintptr_t second = *reinterpret_cast<const volatile std::uintptr_t*>(ctrl + 8);
        std::uintptr_t file = entry >= 0 && second ? fileOf(second, entry) : 0;
        if (!file && entry >= 0 && main) file = fileOf(main, entry);
        const std::uintptr_t clip = file ? barEntry(file, 9, 0) : 0;
        return clip ? UnpackHandle(*reinterpret_cast<const volatile std::uint32_t*>(clip + 8)) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

// The game keeps its running Limit as a pointer at exe+0x2A24CC0: the Limit start (exe+0x3D8B40, store at
// exe+0x3D8BA7) sets it and the end clears it to 0 (for instance at exe+0x3D8A9B). The object's +0xC holds the
// handle of whoever uses it.
bool ProxyLimitCommand() {
    return g_inLimitCommand;
}


bool ProxyOurLimitRunning() {
    __try {
        const auto running = *reinterpret_cast<const volatile std::uintptr_t*>(GameBase() + 0x2A24CC0);
        if (!running) return false;
        const std::uintptr_t owner = UnpackHandle(*reinterpret_cast<const volatile std::uint32_t*>(running + 0xC));
        return owner != 0 && owner == *reinterpret_cast<const volatile std::uintptr_t*>(GameBase() + 0x2A171C8);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// "Our Limit is ACTING" (as opposed to ProxyOurLimitRunning's "the game's Limit object is alive"). The object can stay
// alive long after its end flag (a party slot stuck away holds it, see limit_run.hpp), so the readers that mean activity
// use the end flag with a grace (limit_run::OwnLimitVerdict). KH2COOP_OWN_LIMIT_BY_FLAG=0 restores the pointer rule.
// The net thread and the game thread both call this.
static void ReadOwnLimitObject(std::uintptr_t* object, std::uint32_t* flags, bool* ours) {
    *object = 0;
    *flags = 0;
    *ours = false;
    __try {
        *object = *reinterpret_cast<const volatile std::uintptr_t*>(GameBase() + 0x2A24CC0);
        if (*object) {
            const std::uintptr_t owner = UnpackHandle(*reinterpret_cast<const volatile std::uint32_t*>(*object + 0xC));
            *ours = owner != 0 && owner == *reinterpret_cast<const volatile std::uintptr_t*>(GameBase() + 0x2A171C8);
            *flags = *reinterpret_cast<const volatile std::uint32_t*>(*object + 0x54);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        *object = 0;
        *ours = false;
    }
}

bool ProxyOurLimitActive() {
    static const bool byFlag = SettingInt("KH2COOP_OWN_LIMIT_BY_FLAG", 1) != 0;
    static kh2coop::limit_run::EndTracker tracker;
    static std::atomic<bool> noted{false};
    std::uintptr_t object = 0;
    std::uint32_t flags = 0;
    bool ours = false;
    ReadOwnLimitObject(&object, &flags, &ours);
    if (!byFlag) return kh2coop::limit_run::OwnLimitActive(kh2coop::limit_run::OwnLimitVerdictByPointer(object, ours));
    const kh2coop::limit_run::Verdict v = kh2coop::limit_run::OwnLimitVerdict(object, flags, ours, GetTickCount64(), tracker);
    if (v == kh2coop::limit_run::Verdict::Inactive || v == kh2coop::limit_run::Verdict::Running) {
        noted.store(false, std::memory_order_relaxed);
    } else if (kh2coop::limit_run::OutlivedNoteDue(v, noted.load(std::memory_order_relaxed)) && !noted.exchange(true)) {
        LogLine("limit sync: the game's Limit object %p outlived its end flag by more than %llu ms: 'our Limit runs' ends now for the "
                "readers of its activity (KH2COOP_OWN_LIMIT_BY_FLAG=0 restores the pointer rule)",
                reinterpret_cast<void*>(object), static_cast<unsigned long long>(kh2coop::limit_run::kOwnGraceMs));
    }
    return kh2coop::limit_run::OwnLimitActive(v);
}


void ProxySetMotion(std::uintptr_t actor, int motion) {
    if (FormSkinActorPending(actor) || g_origSetMotion == nullptr) return;
    // The flag tells the motion-chain hook that this call comes from us.
    g_ownSetMotionBusy = true;
    g_origSetMotion(reinterpret_cast<void*>(actor + kActorMotionCtrlOff), motion, 0.0f, 0.0f);
    g_ownSetMotionBusy = false;
}

void ProxyFollowMotion(std::uintptr_t actor, int motion, float ownerTime, int& last, copy_clock::ClockState& clock) {
    if (FormSkinActorPending(actor) || g_origSetMotion == nullptr) return;
    PeerPose pose{};
    pose.body = BodyObjectId(actor);
    pose.motion = static_cast<std::uint32_t>(motion);
    pose.motionTime = ownerTime;
    const bool none = motion == last && PlayingMotion(actor) < 0;
    float start = 0.0f, blend = 0.0f;
    if (!CopyMotionDue(actor, pose, motion, motion != last || none, none, clock, start, blend)) return;
    if (!PlayMotionAt(actor, motion, start, blend)) return;
    AfterCopyMotion(actor, motion, start, blend);
    last = motion;
}

bool ProxySetMotionGuarded(std::uintptr_t actor, int motion) {
    if (g_origSetMotion == nullptr) return false;
    bool ok = true;
    g_ownSetMotionBusy = true;
    __try {
        g_origSetMotion(reinterpret_cast<void*>(actor + kActorMotionCtrlOff), motion, 0.0f, 0.0f);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        ok = false;
    }
    g_ownSetMotionBusy = false;
    return ok;
}


void ProxyMotionAgain() {
    // Forget the last motion sent, so the current one is sent again.
    g_prevMotion = -1;
}


// Our Sora's Drive Form, a byte in the save at +0x3524: 0 = none, 1 = Valor. 0 while the save is not found.
int ProxyDriveForm() {
    __try {
        return g_saveBase != 0 ? *reinterpret_cast<const volatile std::uint8_t*>(g_saveBase + 0x3524) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}


// Leaves our Sora's Drive Form like the command menu's Revert: a type-5 command sent through exe+0x405440 (the
// menu's Revert logged "command 0x5 (type 0x5)"; that branch reads only the type, calls exe+0x40CE60(actor, 0) to
// change the form, then sets +0x120 |= 0x100). False when the hook is missing.
bool ProxyRevertForm(std::uintptr_t actor) {
    if (!g_origPlayerCommand || !actor) return false;
    const std::uint16_t revertCommand[2] = {0x5, 0x5};
    g_origPlayerCommand(reinterpret_cast<void*>(actor), revertCommand);
    return true;
}

bool ProxySolo() {
    return g_soloMode;
}

bool ProxyEnabled() {
    return g_puppetOn;
}

bool ProxyCommandExecuteHooked() { return g_origCmdExecute != nullptr; }


void ProxySetSolo(bool on) {
    if (g_soloMode == on) return;
    g_soloMode = on;
    LogLine(on ? "puppet: playing on without the other player: no Sora copy from the next room load"
           : "puppet: co-op again: the Sora copy comes back (from the next room load)");
}


// Starts the game's fade-out removal on an actor (as for an enemy that leaves without dying): both fade floats to 0, then
// the removal flag. False if the memory is not writable.
static bool StartFadeOutRemoval(std::uintptr_t actor) {
    __try {
        float* const fade = reinterpret_cast<float*>(actor + 0xA08);
        fade[0] = 0.0f;
        fade[1] = 0.0f;
        *reinterpret_cast<std::uint32_t*>(actor + 0x9B8) |= 0x10;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

bool ProxyRemoveCopy() {
    const std::uintptr_t copy = ProxyCloneActor();
    if (copy == 0) return false;
    ReleaseCopyHold();
    g_fadedCopy = copy;
    g_idleHoldActor = 0;
    if (!StartFadeOutRemoval(copy)) return false;
    LogLine("puppet: the Sora copy (actor exe+0x%llX) removed (fade-out route)",
        static_cast<unsigned long long>(copy - GameBase()));
    return true;
}


std::uintptr_t ProxyCloneActor() {
    return (g_puppetOn && IsCloneLive()) ? g_copyActor : 0;
}
bool ProxyCopyHidden(std::uintptr_t actor) {
    if (!actor) return false;
    for (const std::uintptr_t hidden : g_partyHidden)
        if (hidden == actor) return true;
    return SceneAwayHides(actor, true);  // held and hidden: the copy still says where the player is
}
std::uintptr_t ProxyResourceCloneActor() {
    if(!g_puppetOn || !g_copyActor || g_copyActor==g_fadedCopy) return 0;
    __try {
        if(*reinterpret_cast<const volatile std::uint16_t*>(GameBase()+kNow)!=g_copyUpdatedRoom ||
           !*reinterpret_cast<const volatile std::uint8_t*>(GameBase()+kInField)) return 0;
        if(freed_actor::IsDying(*reinterpret_cast<const volatile unsigned*>(g_copyActor+0x120)) ||
           !UnpackHandle(*reinterpret_cast<const volatile std::uint32_t*>(g_copyActor+8)) ||
           !IsPlayerActorClass(g_copyActor)) return 0;
        return g_copyActor;
    } __except(EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

std::uintptr_t ProxyDrivenActor() {
    if (!g_driving) return 0;
    return g_drivenActor;
}


bool ProxyIsFieldPlayer(std::uintptr_t actor) {
    __try {
        return IsPlayerActorClass(actor) && !IsCutsceneActor(actor);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}


// While our Sora is in a Drive Form, its stat sheet's form link must point at that form's record (the refresh
// hooks above explain how the link gets lost). Sets it back with the game's own call.
void PinSoraSheetForm() {
    if (!g_sheetFixOn) return;
    __try {
        const std::uintptr_t exe = GameBase();
        const std::uintptr_t sora = *reinterpret_cast<const std::uintptr_t*>(exe + 0x2A171C8);
        if (!sora || IsPlayerCopy(sora) || !ProxyIsFieldPlayer(sora)) return;
        const std::uintptr_t sheet = *reinterpret_cast<const std::uintptr_t*>(sora + kActorStatsOff);
        if (sheet < exe + kSheetPoolRva || sheet >= exe + kSheetPoolEndRva) return;
        const std::int32_t sheetChar = *reinterpret_cast<const std::int32_t*>(sheet + kSheetCharIdOff);
        const std::int32_t form = *reinterpret_cast<const std::int32_t*>(sora + kActorFormOff);
        if ((sheetChar != 1 && sheetChar != 0xE) || form < 1 || form > 10) return;
        const std::uintptr_t wanted = exe + kFormRecordsRva + static_cast<std::uintptr_t>(form - 1) * 0x38;
        const std::uint32_t linkRaw = *reinterpret_cast<const std::uint32_t*>(sheet + kSheetFormLinkOff);
        const std::uintptr_t current = IsGameHandleValid(linkRaw) ? ResolveHandleAddress(linkRaw) : 0;
        if (current == wanted) return;
        using SetFormFn = void(__fastcall*)(std::uintptr_t, int);
        reinterpret_cast<SetFormFn>(exe + kFnSheetSetForm)(sheet, form);
        if (++g_sheetRepairCount <= 50)
            LogLine("puppet: our Sora's stat sheet linked to %s, not form %d's record: set back (the game's own call; %u so "
                "far, the copy's refreshes kept out %u)",
                current ? "another form's record" : "no form", form, g_sheetRepairCount, g_copySheetSkipCount);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}


// Steps the remote party players and releases the collision override of any actor that changed.
static void StepRemotePartyPlayers() {
    std::uintptr_t before[kPartyPlayerCount] = {};
    for (int i = 0; i < kPartyPlayerCount; ++i) before[i] = PartyPlayerForPeer(i);
    PartyPlayersFrame();
    for (int i = 0; i < kPartyPlayerCount; ++i) {
        if (before[i] && before[i] != PartyPlayerForPeer(i)) ReleasePartyCollision(i, before[i]);
    }
}

// Prints our Sora's motion a few frames after its own hit, for comparing with the copy's.
static void LogDelayedHitCompare() {
    if (!g_motionLogFrame || g_puppetFrame < g_motionLogFrame) return;
    g_motionLogFrame = 0;
    __try {
        const std::uintptr_t sora = *reinterpret_cast<const std::uintptr_t*>(GameBase() + 0x2A171C8);
        if (sora)
            LogLine("hit compare: our Sora's motion 8 frames after its own hit: %d (was %d)",
                *reinterpret_cast<const std::int32_t*>(sora + 0x180), g_motionSeenAtHit);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// Decides whether the copy is driven this frame; `actor` gets the copy (0 if none or removed).
static bool DecideDriving(std::uintptr_t& actor) {
    bool drive = false;
    __try {
        actor = g_copyActor != g_fadedCopy ? g_copyActor : 0;
        drive = ShouldDriveCopy(g_driving && g_holdStartFrame && actor == g_drivenActor && g_puppetFrame - g_holdStartFrame <= kHoldFrameCap);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        drive = false;
        actor = 0;
    }
    return drive;
}

// The no-clip watchdog. After a room change in a Drive Form a jump request for an id the form lacks (201 / 209) drops our
// Sora's clip and nothing asks again: it stands in its last pose for seconds to the whole form. The trigger is the clip
// pointer itself (null for 20 frames in a row), not the 'lack' line (false positives). The recovery is UnstickOwnSora's:
// STOP_ACTION + SET_ACTION 0, then SetMotion 0 (a bare SetMotion leaves the jump state waiting). Once per episode, then a
// check. Only our own Sora, only in the field with nothing that legitimately has no clip; acts in a Drive Form or within
// 10 s of a lacking request, else it only logs 'would restart'.
// KH2COOP_NOCLIP_RECOVER: 1 on (default), 2 log only, 0 off.
struct NoclipStats {
    unsigned episodes = 0, restarts = 0, recovered = 0, stuck = 0, wouldRestart = 0, framesNull = 0;
} g_noclip;
kh2coop::noclip::Watch g_noclipWatch;
constexpr std::uint32_t kGrabMotionBit = 1u << 14;  // actor+0x18C: a grabber's motion plays (grab_sync.cpp)
constexpr std::uint64_t kNoclipLackWindow = 600;     // frames after a lacking request in which the watchdog may act without a form
constexpr std::uintptr_t kNoclipSceneKindRva = 0xB65210;  // i32: 3 during a story cutscene (follow.cpp kRvaSceneKind)

// Our own Sora and everything that may keep it clip-less on purpose is excluded here.
bool NoclipEligible(std::uintptr_t sora) {
    if (sora == 0 || !GameCalm(nullptr) || !IsPlayerActorClass(sora) || !ProxyIsFieldPlayer(sora)) return false;
    if (*reinterpret_cast<const volatile std::int32_t*>(GameBase() + kNoclipSceneKindRva) == 3) return false;  // a story cutscene
    if (*reinterpret_cast<const std::uint32_t*>(sora + 0x180) >= 250) return false;  // a held end-of-clip motion (grab / reaction / KO)
    if (*reinterpret_cast<const std::uint32_t*>(sora + 0x18C) & kGrabMotionBit) return false;
    if (ProxyLimitCommand() || ProxyOurLimitActive() || KnockDownBlocksMotion(sora)) return false;
    if (*reinterpret_cast<const volatile std::uint32_t*>(GameBase() + kSummonState) == 2) return false;
    if (kh2coop::IsCompositeAddress(*reinterpret_cast<const std::uintptr_t*>(sora + 0x160))) return false;  // dual Roxas / Riku set
    return true;
}

void NoclipStep(int mode) {
    using kh2coop::noclip::Action;
    {
        const std::uintptr_t sora = OurSoraActor();
        const bool eligible = NoclipEligible(sora);
        const bool clipNull = eligible && *reinterpret_cast<const volatile std::uintptr_t*>(sora + kActorClipOff) == 0;
        const int form = ProxyDriveForm();
        const bool recentLack = g_lastLackMotion >= 0 && g_puppetFrame - g_lastLackFrame <= kNoclipLackWindow;
        const bool mayAct = mode == 1 && (form != 0 || recentLack);
        const bool wasNull = g_noclipWatch.nullFrames != 0;
        const Action act = kh2coop::noclip::Step(g_noclipWatch, {eligible, clipNull, mayAct});
        if (clipNull) {
            ++g_noclip.framesNull;
            if (!wasNull) ++g_noclip.episodes;
        }
        const unsigned long long room = *reinterpret_cast<const std::uint16_t*>(GameBase() + kNow);
        const char* const lack = recentLack ? "after a lacking request for" : "no lacking request";
        switch (act) {
            case Action::Restart: {
                ++g_noclip.restarts;
                const bool idleOk = GrabIdleOwnSora(sora);
                ProxySetMotion(sora, 0);
                LogLine("motions: our player had no clip for %u frames (motion %d, body %.32s, form %d, room %02llX/%02llX, %s %d%s): "
                        "idle restarted, STOP_ACTION + SET_ACTION 0 + SetMotion 0 (restart %u)",
                    g_noclipWatch.nullFrames, *reinterpret_cast<const int*>(sora + 0x180), ModelNameOfActor(sora), form,
                    room & 0xFF, room >> 8, lack, recentLack ? g_lastLackMotion : 0, idleOk ? "" : "; the idle call faulted", g_noclip.restarts);
                break;
            }
            case Action::WouldRestart:
                ++g_noclip.wouldRestart;
                if (kh2coop::hit_hold::ShouldLog(g_noclip.wouldRestart) || mode == 2)
                    LogLine("motions: our player has had no clip for %u frames (motion %d, body %.32s, form %d, %s): %s ("
                            "total %u)", g_noclipWatch.nullFrames, *reinterpret_cast<const int*>(sora + 0x180), ModelNameOfActor(sora),
                        form, lack, mode == 2 ? "log only, KH2COOP_NOCLIP_RECOVER=2" : "no Drive Form and no lacking request: not acted",
                        g_noclip.wouldRestart);
                break;
            case Action::Recovered:
                ++g_noclip.recovered;
                LogLine("motions: our player's clip is back after the idle restart (motion %d, form %d; recovered %u of %u restarts)",
                    *reinterpret_cast<const int*>(sora + 0x180), form, g_noclip.recovered, g_noclip.restarts);
                break;
            case Action::StillStuck:
                ++g_noclip.stuck;
                LogLine("motions: our player is STILL without a clip %u frames after the idle restart (motion %d, form %d): nothing more is "
                        "tried (stuck %u of %u restarts)", kh2coop::noclip::kCheckAfterFrames,
                    *reinterpret_cast<const int*>(sora + 0x180), form, g_noclip.stuck, g_noclip.restarts);
                DumpMoveTableState(sora, "still no clip", g_lastLackMotion);
                break;
            case Action::None:
                break;
        }
    }
}

void NoclipReset() { g_noclipWatch = kh2coop::noclip::Watch{}; }

int NoclipMode() {
    static const int mode = SettingInt("KH2COOP_NOCLIP_RECOVER", 1);
    return mode;
}

void NoclipFrame() {
    const int mode = NoclipMode();
    if (mode == 0) return;
    __try {
        NoclipStep(mode);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static unsigned faults = 0;
        if (++faults <= 3) LogLine("motions: the no-clip watchdog faulted (%u)", faults);
        NoclipReset();
    }
    // The stats line (once a minute, only when a Drive Form request or a no-clip episode happened): the base rate of healthy jumps.
    static std::uint64_t lastStats = 0;
    if (g_puppetFrame - lastStats >= 3600 && (g_formReq.requests || g_noclip.episodes)) {
        lastStats = g_puppetFrame;
        LogLine("motions: form requests %u (no clip after %u), form jumps: id 3 %u, 201 %u (no clip %u), 209 %u (no clip %u); no-clip "
                "episodes %u (%u frames), restarts %u, recovered %u, still stuck %u, would restart %u", g_formReq.requests,
            g_formReq.noClip, g_formReq.jump3, g_formReq.jump201, g_formReq.jump201NoClip, g_formReq.jump209, g_formReq.jump209NoClip,
            g_noclip.episodes, g_noclip.framesNull, g_noclip.restarts, g_noclip.recovered, g_noclip.stuck, g_noclip.wouldRestart);
    }
}

// How far this pose is from the one before it; 0 once it has stood still for 100 ms.
double PoseStep(int peer, const PeerPose& pose) {
    static struct { float pos[3]; double step; std::uint64_t at; } last[kPartyPlayerCount] = {};
    auto& l = last[peer];
    const std::uint64_t now = GetTickCount64();
    if (std::memcmp(l.pos, pose.pos, sizeof l.pos) != 0) {
        const double dx = pose.pos[0] - l.pos[0], dy = pose.pos[1] - l.pos[1], dz = pose.pos[2] - l.pos[2];
        l.step = now - l.at < 200 ? std::sqrt(dx * dx + dy * dy + dz * dz) : 0.0;
        std::memcpy(l.pos, pose.pos, sizeof l.pos);
        l.at = now;
    } else if (now - l.at > 100) {
        l.step = 0.0;
        l.at = now;
    }
    return l.step;
}

// Desync log: where a player's copy stands and moves against that player's pose (owner: that player). Not comparable:
// pose not fresh, copy hidden, held by a script, a room transition, the gate closed, or a pose at exactly (0, 0, 0) (that
// player is still loading a room). The motion compare is against what the copy was asked to show (MotionToShow: idle or
// fall for a motion it cannot play) and skips another file's set (Limit, reaction command).
void NoteCopyPose(int peer, std::uintptr_t copy, const PeerPose& pose, bool comparable) {
    static bool open[kPartyPlayerCount] = {};
    if (peer < 0 || peer >= static_cast<int>(kPartyPlayerCount)) return;
    float seen[3] = {0.0f, 0.0f, 0.0f};
    int motion = 0;
    bool differs = false;
    if (comparable && copy != 0 && !ProxyCopyHidden(copy) &&
        !(pose.pos[0] == 0.0f && pose.pos[1] == 0.0f && pose.pos[2] == 0.0f)) {
        __try {
            std::memcpy(seen, reinterpret_cast<const void*>(copy + kActorEntityOff + kEntityPosOff), sizeof seen);
            motion = *reinterpret_cast<const volatile std::int32_t*>(copy + 0x180);
            differs = true;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    if (differs) {
        const double dx = seen[0] - pose.pos[0], dy = seen[1] - pose.pos[1], dz = seen[2] - pose.pos[2];
        differs = desync::CopyPlaceDiffers(std::sqrt(dx * dx + dy * dy + dz * dz), PoseStep(peer, pose)) ||
                  (!pose.otherBank && motion != static_cast<std::int32_t>(pose.motion) &&
                   motion != static_cast<std::int32_t>(MotionToShow(copy, pose)));
    }
    if (!differs && !open[peer]) return;
    differs = differs && DesyncGateOpen(false);
    open[peer] = differs;
    char key[8];
    std::snprintf(key, sizeof key, "P%d", peer + 1);
    std::uint32_t age = 0;
    if (DesyncDiffers(desync::Domain::CopyPose, key, differs, DesyncRoomInstance(), age)) {
        char o[64], h[64];
        std::snprintf(o, sizeof o, "%.0f,%.0f,%.0f/m%d", seen[0], seen[1], seen[2], motion);
        std::snprintf(h, sizeof h, "%.0f,%.0f,%.0f/m%u", pose.pos[0], pose.pos[1], pose.pos[2], static_cast<unsigned>(pose.motion));
        DesyncNote(desync::Domain::CopyPose, key, o, h, peer, age);
    }
}

void ProxyFrame() {
    StepRemotePartyPlayers();
    if (!g_puppetOn) return;
    ++g_puppetFrame;

    // Test setting: pin the copy to a fixed team.
    if (g_forcedCopyTeam >= 0 && g_copyActor) {
        __try {
            *reinterpret_cast<std::uint32_t*>(g_copyActor + kActorTeamOff) = static_cast<std::uint32_t>(g_forcedCopyTeam);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }

    PinSoraSheetForm();
    NoclipFrame();  // no-clip watchdog
    ResetCureReach();  // a Cure the distance rule queued last frame, unless a heal on the copy replaced it
    RunReactionTick();
    TrackBodyState();
    LogDelayedHitCompare();

    // Room tracking. Once the room bytes change the old room's copy is stale, but a load may run no entity updates
    // for a while, so it is dropped at once (otherwise a friend's game kept writing the pose into the dead copy's
    // memory for about a second after each follow load). Reloading the same room rebuilds the actors without
    // touching the room bytes, so a load in progress counts as a transition too.
    const bool roomChanged = *reinterpret_cast<const volatile std::uint16_t*>(GameBase() + kNow) != g_copyUpdatedRoom;
    const bool loading = *reinterpret_cast<const volatile std::uint8_t*>(GameBase() + kInField) == 0;
    const bool roomTransition = roomChanged || loading;
    if (loading) {
        g_copySeenNow = 0;      // anything seen this frame predates the load
        g_formerPlayerCount = 0;  // the next room reuses the actor memory
        g_prevPlayerHead = 0;
    }
    if (g_copyActor && roomTransition) {
        LogLine("puppet: Sora copy gone (actor exe+0x%llX, %s)", static_cast<unsigned long long>(g_copyActor - GameBase()),
            roomChanged ? "room changed" : "room reloading");
        if (g_drivenActor == g_copyActor) g_collisionStashed = false;  // nothing left to restore, so release writes nothing
        // Our own Sora may be built inside the old copy's memory in the next room; a hold left on that actor froze
        // all of our Sora's motion (T-pose, no control).
        g_idleHoldActor = 0;
        g_copyActor = 0;
    }
    if (roomTransition) {
        g_hitQueueLen = 0;  // a friend's hit was meant for the room it was dealt in (heals stay: they still heal)
    }
    DropStalePeerEntries();  // a queue nothing drains (our Sora is not the actor being updated) must not hold old entries
    if (roomTransition) {
        g_fadedCopy = 0;
        for (auto& hidden : g_partyHidden) hidden = 0;  // the next room's copies may sit at the same addresses
        for (auto& away : g_sceneAway) away = {};
    }

    // Menus and pauses stop entity updates, so a frame without updates says nothing about the copy.
    if (g_entityUpdatesInFrame > 0) {
        if (g_copySeenNow != g_copyActor) {
            LogLine("puppet: Sora copy %s (actor exe+0x%llX)", g_copySeenNow ? "found" : "gone",
                static_cast<unsigned long long>(g_copySeenNow ? g_copySeenNow - GameBase() : 0));
            g_idleHoldActor = 0;  // a hold only fits the copy it was made on
        }
        g_copyActor = g_copySeenNow;
        g_copySeenNow = 0;
    }

    __try {
        FixSavedCopyLink();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }

    std::uintptr_t actor = 0;
    bool drive = DecideDriving(actor);
    g_entityUpdatesInFrame = 0;
    drive = drive && actor != 0;
    if (drive) g_idleHoldActor = 0;  // the next hold starts wherever the copy is when driving stops

    if (drive && (!g_driving || actor != g_drivenActor)) {
        ReleaseCopyHold();  // new session or another actor (new room): start clean
        g_drivenActor = actor;
        LogLine("puppet: driving the Sora copy (actor exe+0x%llX)%s", static_cast<unsigned long long>(actor - GameBase()),
            g_leaveCollision ? ", collision kept" : "");
        __try {
            TracePartyFlags();  // before our first write, so it shows the game's own values
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    } else if (!drive && g_driving) {
        LogLine("puppet: released (AI skips %u, transform writes %u)", g_aiSkipTotal, g_transformTotal);
        ReleaseCopyHold();
    }
    g_driving = drive;

    // Extras driven by the peer: death / card stand-in and Drive Form look.
    SubstituteTick(roomTransition);
    SummonSyncFrame(roomTransition);  // our summon to the others, theirs as stand-ins here (KH2COOP_SUMMON_SYNC)
    BodyFxFrame(roomTransition);      // what runs on each player's Sora, on his copy
    OwnFxFrame(roomTransition);       // and the effects its script starts
    const int canonical = PartyPlayersEnabled() ? PartyPlayersCanonicalPeer() : (NetLinkPlayerId() == 0 ? 1 : 0);
    SubstituteFrame(canonical, drive ? actor : 0, drive ? &g_peerPose : nullptr, roomTransition);
    BoardRideTick(roomTransition);
    if (!roomTransition) BoardRideFrame(canonical, drive ? actor : 0, drive ? &g_peerPose : nullptr);
    // Every other player's copy too (a third or later player can be captured). A pose at (0, 0, 0) is a player mid-load (as
    // ShouldDriveCopy): no stand-in at the origin.
    for (unsigned i = 0; i < PartyPlayersExtraCount(); ++i) {
        const int peer = PartyPlayersExtraPeer(i);
        if (peer < 0) continue;
        const std::uintptr_t copy = PartyPlayerForPeer(static_cast<unsigned>(peer));
        PeerPose extra{};
        const bool live = copy != 0 && PartyPlayerPoseForActor(copy, extra) && extra.hasActor &&
                          !(extra.pos[0] == 0.0f && extra.pos[1] == 0.0f && extra.pos[2] == 0.0f);
        SubstituteFrame(peer, live ? copy : 0, live ? &extra : nullptr, roomTransition);
        if (!roomTransition) BoardRideFrame(peer, live ? copy : 0, live ? &extra : nullptr);
        NoteCopyPose(peer, copy, extra, live && !roomTransition && !ExtraHeldByScript(copy, peer));
    }
    DriveStartFrame(roomTransition);  // whose Drive starts: their files now, their look when their body changes
    SummonRefillFrame(roomTransition);
    FormSkinFrame(drive ? actor : 0, drive ? &g_peerPose : nullptr, roomTransition);
    NoteCopyPose(canonical, drive ? actor : 0, g_peerPose, drive && !roomTransition && !IsCopyScriptHeld(actor));
    {  // desync log: the body the canonical copy shows against the form its player sent (owner: that player)
        int wanted = 0, shown = 0;
        const bool comparable = drive && !roomTransition && FormSkinCompareForm(actor, &g_peerPose, wanted, shown) &&
                                DesyncGateOpen();
        static bool open = false;
        if (comparable || open) {
            char key[8];
            std::snprintf(key, sizeof key, "P%d", canonical + 1);
            open = comparable && wanted != shown;
            std::uint32_t age = 0;
            if (DesyncDiffers(desync::Domain::CopyForm, key, open, DesyncRoomInstance(), age)) {
                char o[8], h[8];
                std::snprintf(o, sizeof o, "%d", shown);
                std::snprintf(h, sizeof h, "%d", wanted);
                DesyncNote(desync::Domain::CopyForm, key, o, h, canonical, age);
            }
        }
    }

    // Periodic housekeeping.
    if (g_puppetFrame % 300 == 0) KeepCrashLogFirst();
}

// A party copy was made (again): the game reuses actor addresses from one room to the next, so a copy born where the last
// room's copy was must not inherit that one's per-player state. The motion last played on it: the new copy has none, and
// DriveMotionFor skips "the same" motion, so it would stand in the bind pose (a T-pose, no Keyblade drawn) until its
// player did something else. Its collision note too: the saved bit is the old actor's.
void ProxyPartyCopyBorn(int peerId) {
    if (peerId < 0 || peerId >= static_cast<int>(kPartyPlayerCount)) return;
    g_partyMotionActor[peerId] = 0;
    g_partyLastMotion[peerId] = -1;
    g_partyClock[peerId] = copy_clock::ClockState{};
    g_partyCollisionActor[peerId] = 0;
    g_partyCollisionSaved[peerId] = false;
    g_partyCollisionHandle[peerId] = 0;
    g_partyCollisionRoom[peerId] = 0xFFFF;
}

void ProxyDebugItem(int what) {
    const std::uintptr_t sora = OurSoraActor();
    const auto item = static_cast<std::uint16_t>(what & 0xFF);
    const int player = ((what >> 8) & 0xFF) - 1;
    if (!sora || !g_origItemTrigger || !ItemTableHasRow(item)) {
        LogLine("debug command: item %u can't be used now", item);
        return;
    }
    __try {
        if (player >= 0) {  // as the command menu leaves it when the copy is the target
            g_copyMenuTargetFrame = g_puppetFrame;
            g_copyTargetPeer = PartyPlayersEnabled() ? player : -1;
        }
        *reinterpret_cast<std::uint16_t*>(sora + 0xDA8) = item;
        *reinterpret_cast<std::uint16_t*>(sora + 0xDAA) = 0;
        *reinterpret_cast<std::uint32_t*>(sora + 0xDAC) = 1;
        g_origItemTrigger(reinterpret_cast<void*>(sora));
        LogLine("debug command: item %u used on player %d", item, player >= 0 ? player + 1 : static_cast<int>(NetLinkPlayerId()) + 1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("debug command: item %u faulted", item);
    }
}

int ItemUsedOnPlayer(std::uintptr_t user) {
    int peer = -1;
    if (user == OurSoraActor()) {
        if (!g_copyMenuTargetFrame || g_puppetFrame - g_copyMenuTargetFrame >= kCopyMenuTargetWindow) return -1;
        peer = g_copyTargetPeer;
    } else if (!AllyHealItemIsForCopy(user, &peer)) {
        return -1;
    }
    if (peer >= 0) return peer;
    return PartyPlayersEnabled() ? PartyPlayersCanonicalPeer() : (NetLinkPlayerId() == 0 ? 1 : 0);
}

}  // namespace kh2coop
