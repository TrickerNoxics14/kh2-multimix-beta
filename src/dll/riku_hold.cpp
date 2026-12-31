// Final Xemnas catches a player, and that player steers Riku until they free themselves.
//
// The game knows one player, so he only ever caught the host. He now goes for anyone, as the other bosses do. What that needs:
// - While he holds someone, "the player" is that one for his script, Riku's, the held player's and Riku's stand-in's
//   (RikuHoldPlayerFor); during his laser barrage, which every game plays with its own Sora, it stays our own (RikuHoldOwnMove).
// - Riku lives in the host's game and his script asks the pad. A held friend sends theirs, and the script gets that answer.
// - Riku's commands (652 strike, 653 aura, 654 free the player) are a menu of his files. The held friend's game opens it with
//   its own copy of him, hides its Sora and ties him to its own Riku, as the script does in the host's game. Every friend's
//   Riku gets the motions the script lends the host's.
// - The game's mission script ends the fight when Riku falls, and the held player's health runs down to nothing. With another
//   player in the room neither ends it: he drops the player (Drop), and whoever is out of health lies down like anyone else.
//   The game has no such ending; the only one it has is the rescue, a scene of the three of them that belongs to 654 alone.
//
// His script: B_EX170_LAST, captures with motion 261, then trap 10/6 (the menu) = held, 10/7 = let go, and the held player's
// hook (actor+0xD48) goes with the last animation. The mission script (EH20_MS113) asks trap_obj_is_dead about Riku.
//
// KH2COOP_RIKU_HOLD: 1 on (default), 0 = he only catches the host, as before.
#include "riku_hold.hpp"

#include <windows.h>

#include <cmath>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "downed.hpp"
#include "grab_sync.hpp"
#include "offsets.hpp"
#include "pose_flags.hpp"
#include "puppet.hpp"
#include "reaction_sync.hpp"
#include "reliable_link.hpp"
#include "riku_hold_rules.hpp"
#include "stand_in.hpp"
#include "world_census.hpp"
#include "world_sync.hpp"

namespace kh2coop {
namespace {

using namespace riku_hold;
using Addr = std::uintptr_t;
using Qword = std::uint64_t;

constexpr std::uint32_t kTag = 0x3732484B;  // "KH27"
constexpr std::uint16_t kRev = 1;
constexpr Addr kFnToHandle = 0x4AD240, kFnToObject = 0x4AD270, kFnStartNow = 0x3CAE60, kFnPad = 0x39B780, kFnMovement = 0x3AA4C0, kFnLendMoves = 0x3C7C10;
constexpr Addr kFnStopHook = 0x3D76D0, kFnStopAction = 0x3BFB70, kFnSetAction = 0x3B4DA0, kFnClearMove = 0x3CA440, kFnSetPlace = 0x3B6100;
constexpr Addr kFnOpenMenu = 0x3DB140, kFnCloseMenu = 0x3DB100, kFnAttach = 0x3D9FE0, kMovementAnswer = 0x756B48, kMenuShown = 0x7435D0;
constexpr Addr kNext = 0xA90, kObjectRow = 0x918, kHook = 0xD48, kAttached = 0x6A0, kScript = 0x390, kStateBits = 0x9B8, kFlags = 0x120, kStats = 0x5C0, kMotionId = 0x180;
constexpr Addr kMoveBits = 0x18C;                // bit 14: in a motion somebody else plays on them (1/29)
constexpr std::uint32_t kInGrab = 1u << 14;
constexpr Addr kMotionSets = 0x158, kLentSet = 0x160, kWeapon = 0xD60, kPlace = 0x670, kInAir = 0x744;
constexpr int kLentFile = 251;  // Riku's strike (197) and aura (198), and how he stands with a second blade
constexpr std::uint32_t kDeadBit = 4, kHeldFlags = (1u << 8) | (1u << 3), kMenuOpenBit = 0x800;
constexpr int kMenu = 12, kSeat = 16384;  // Riku's command menu; the place on Riku the held player is tied to
constexpr std::uint32_t kStandIn = 2258, kRikuWeapon = 2079;
constexpr std::uint32_t kCatchMotion = 224;  // "atk_dark"
constexpr Qword kIntTag = 0x544E4940ull << 32, kAddressTag = 0x52444140ull << 32;

enum Kind : std::uint8_t { kState, kPad, kPress, kCommand, kHealthOut };
#pragma pack(push, 1)
struct Msg {
    std::uint32_t tag = kTag;
    std::uint16_t rev = kRev;
    std::uint32_t build = 0;
    std::uint8_t kind = 0, player = 0, stage = 0;
    std::uint8_t lent = 0, dropped = 0;  // Riku has the moves his script lends him; the player falls from `move`
    std::uint16_t room = 0;
    std::uint32_t seq = 0, command = 0;
    std::uint64_t held = 0, pressed = 0;
    float move[4] = {};
};
#pragma pack(pop)

struct Hold {  // host
    Stage stage = Stage::kNone;
    Addr boss = 0, captive = 0;
    int player = -1;
    Qword since = 0, unhookedAt = 0, freedAt = 0, toldAt = 0;
    bool healthOut = false, rikuOut = false, lent = false;
    bool dropped = false, inDrop = false, cutScene = false;  // Drop: done; its command runs now; his part of the rescue must end
    float place[4] = {};                                      // where the player hung
    riku_hold::Pad pad;
};
struct Told {  // friend: what the host said last, and what we did about it
    Stage stage = Stage::kNone;
    int player = -1;
    std::uint32_t seq = 0;
    Qword heardAt = 0;
    bool healthOut = false, lent = false, dropped = false;
    float place[4] = {};
    Addr sora = 0, boss = 0;  // both set while our Sora is tied to Riku
    Addr lentTo = 0;          // our Riku while he has the lent moves
};

bool g_on = false, g_host = false;
std::uint32_t g_seq = 0, g_padSeq = 0, g_roomSeen = 0;
Hold g_hold;
Told g_held;
Qword g_flungAt = 0;      // our Sora was struck out of his hands and hasn't landed yet
bool g_laserOut = false;  // our Sora ran out of health among his lasers

template <typename T>
T Get(Addr address) {
    return *reinterpret_cast<const volatile T*>(address);
}
Addr ToObject(std::uint32_t handle) { return handle ? reinterpret_cast<Addr(__fastcall*)(std::uint32_t)>(GameBase() + kFnToObject)(handle) : 0; }
std::uint32_t ToHandle(Addr object) { return reinterpret_cast<std::uint32_t(__fastcall*)(Addr)>(GameBase() + kFnToHandle)(object); }
// A script's object argument, read the way the game's own calls do.
Addr ActorOf(Qword arg) {
    const Addr object = (arg >> 32) == (kAddressTag >> 32) ? ToObject(static_cast<std::uint32_t>(arg)) : 0;
    return object ? ToObject(Get<std::uint32_t>(object + 4)) : 0;
}
Addr OurSora() { return Get<Addr>(GameBase() + offsets::kListHead); }
const char* NameOf(Addr actor) {
    const Addr row = actor ? Get<Addr>(actor + kObjectRow) : 0;
    return IsObjectEntry(row) ? reinterpret_cast<const char*>(row + 8) : "";
}
bool IsXemnas(Addr actor) { return std::strncmp(NameOf(actor), "B_EX170_LAST", 12) == 0; }
bool IsRiku(Addr actor) { return std::strncmp(NameOf(actor), "P_EH000_LAST", 12) == 0; }
Addr Riku() {
    for (int i = 0; i < 2; ++i) {
        const Addr ally = Get<Addr>(GameBase() + offsets::kFriend1Actor + 8 * i);
        if (ally && IsRiku(ally)) return ally;
    }
    return 0;
}
bool RikuIsDown() {
    const Addr riku = Riku();
    return riku && (Get<std::uint32_t>(riku + kStateBits) & kDeadBit) != 0;
}
Addr FindXemnas() {
    Addr actor = OurSora();
    for (int i = 0; actor && i < 512; ++i, actor = ToObject(Get<std::uint32_t>(actor + kNext)))
        if (IsXemnas(actor) && (g_host || HostWorldSkipsBrain(actor))) return actor;
    return 0;
}
// The body that hangs in his hands for the held player.
Addr FindStandIn() {
    Addr actor = OurSora();
    for (int i = 0; actor && i < 512; ++i, actor = ToObject(Get<std::uint32_t>(actor + kNext))) {
        const Addr row = Get<Addr>(actor + kObjectRow);
        if (IsObjectEntry(row) && Get<std::uint32_t>(row) == kStandIn) return actor;
    }
    return 0;
}
const char* RunningMove(Addr boss) {
    const Addr row = Get<Addr>(boss + kScript + 0x120) ? Get<Addr>(boss + kScript + 0x118) : 0;
    const Addr name = row ? ToObject(Get<std::uint32_t>(row)) : 0;
    return name ? reinterpret_cast<const char*>(name) : "";
}
// Do the lasers of his last attack have our own Sora (one of his two bodies runs it)?
bool LasersHaveUs() {
    Addr actor = OurSora();
    if (!actor || !(Get<std::uint32_t>(actor + kMoveBits) & kInGrab)) return false;
    for (int i = 0; actor && i < 512; ++i, actor = ToObject(Get<std::uint32_t>(actor + kNext)))
        if (IsXemnas(actor) && IsLaserHold(RunningMove(actor))) return true;
    return false;
}
std::uint16_t Room() { return Get<std::uint16_t>(GameBase() + offsets::kNow); }
bool IsHere(unsigned player, unsigned maxAgeMs) {
    PeerPose pose{};
    const std::uint16_t room = Room();
    return NetLinkPlayerRecent(player, pose, maxAgeMs) && pose.hasActor && pose.world == (room & 0xFF) && pose.room == (room >> 8);
}
bool SomeoneElseHere() {
    const unsigned mask = NetLinkPartyMask();
    for (unsigned who = 0; who < NetLinkPlayerCount(); ++who)
        if (who != NetLinkPlayerId() && (!mask || ((mask >> who) & 1u)) && IsHere(who, 4000)) return true;
    return false;
}
int PlayerOf(Addr actor) { return actor && actor == OurSora() ? static_cast<int>(NetLinkPlayerId()) : PlayerIdOfCopy(actor); }
bool FriendHeld() { return g_hold.stage != Stage::kNone && g_hold.player != static_cast<int>(NetLinkPlayerId()); }
bool HoldsUs() { return g_host ? g_hold.stage != Stage::kNone && !FriendHeld() : g_held.stage != Stage::kNone && g_held.player == static_cast<int>(NetLinkPlayerId()); }

Msg Make(Kind kind) {
    Msg m;
    m.build = NetLinkBuild();
    m.kind = kind;
    m.player = static_cast<std::uint8_t>(NetLinkPlayerId());
    m.room = Room();
    return m;
}

// ---- host ----
void Tell(bool news) {
    Msg m = Make(kState);
    m.player = static_cast<std::uint8_t>(g_hold.player);
    m.stage = static_cast<std::uint8_t>(g_hold.stage);
    m.lent = g_hold.lent;
    m.dropped = g_hold.dropped;
    std::memcpy(m.move, g_hold.place, sizeof m.move);
    m.seq = news ? ++g_seq : g_seq;
    if (news) ReliableBroadcast("riku hold", &m, sizeof m);
    else NetLinkSendRaw(&m, sizeof m);
    g_hold.toldAt = GetTickCount64();
}
void Enter(Stage stage, const char* what) {
    LogLine("riku hold: %s P%d", what, g_hold.player + 1);
    g_hold.stage = stage;
    Tell(true);
}
void Fall(Addr actor, const char* who) {
    const Addr stats = Get<Addr>(actor + kStats);
    const int hp = stats ? Get<int>(stats) : 0;
    LogLine("riku hold: free again, %s falls (HP %d)", who, hp);
    if (hp > 0) ProxyApplyHp(actor, -hp, 0);
}
void FallOurselves() {
    if (!KnockDownFallNow()) Fall(OurSora(), "our Sora");
}
void SetFree(Addr actor) {
    reinterpret_cast<void(__fastcall*)(Addr, Addr)>(GameBase() + kFnStopHook)(actor, 0);
    reinterpret_cast<void(__fastcall*)(Addr)>(GameBase() + kFnStopAction)(actor);
    reinterpret_cast<void(__fastcall*)(Addr, int)>(GameBase() + kFnSetAction)(actor, 0);
}
// Our Sora falls out of his hands. Out of health: struck out of them, and down like after any other enemy's last hit as soon
// as they reach the ground (Landed).
void FallFrom(Addr sora, Addr boss, const float* place, bool out) {
    alignas(16) float at[4] = {place[0], place[1], place[2], 1.0f};
    SetFree(sora);
    reinterpret_cast<void(__fastcall*)(Addr, float*)>(GameBase() + kFnSetPlace)(sora, at);
    LogLine("riku hold: our Sora drops from %.0f, %.0f, %.0f%s", at[0], at[1], at[2], out ? ", out of health" : "");
    if (!out) return;
    const float x = at[0] - Get<float>(boss + kPlace), z = at[2] - Get<float>(boss + kPlace + 8), apart = std::sqrt(x * x + z * z);
    const float away[4] = {apart > 1.0f ? x / apart : 0.0f, 0.0f, apart > 1.0f ? z / apart : 1.0f, 0.0f};
    ProxyFlingOurSora(away);
    g_flungAt = GetTickCount64();
}
void Landed() {
    const Addr sora = OurSora();
    const Qword since = GetTickCount64() - g_flungAt;
    if (sora && (since < 200 || (since < 2500 && pose_flags::Airborne(Get<std::uint32_t>(sora + kInAir))))) return;
    g_flungAt = 0;
    if (sora && !KnockDownIsDown()) FallOurselves();
}
// The script lends Riku and his weapon a second motion file (1/75) when he is first steered; it runs in the host's game only.
void LendMoves(Addr riku, bool lend) {
    const Addr bodies[] = {riku, Get<Addr>(riku + kWeapon)};
    for (const Addr body : bodies) {
        if (!body) continue;
        if (lend) reinterpret_cast<void(__fastcall*)(Addr, int)>(GameBase() + kFnLendMoves)(body + kMotionSets, kLentFile);
        else *reinterpret_cast<Addr*>(body + kLentSet) = 0;
    }
    ProxySetMotion(riku, Get<int>(riku + kMotionId));  // the running motion from the set that counts now
    LogLine("riku hold: Riku's lent moves %s (%s)", lend ? "on" : "off", lend == (Get<Addr>(riku + kLentSet) != 0) ? "done" : "his file has none");
}
void End() {
    const bool ours = !g_hold.dropped && !FriendHeld() && g_hold.healthOut, riku = !g_hold.dropped && g_hold.rikuOut;
    Enter(Stage::kNone, "over for");
    const bool lent = g_hold.lent;
    g_hold = Hold{};
    g_hold.lent = lent;
    if (riku && Riku()) Fall(Riku(), "Riku");
    if (ours) FallOurselves();
}
// He lets go without the rescue: the held player or Riku is out of health, or nobody is there to steer him. The script's own
// undoing (654) runs; what ties him, Riku and the player together for its scene is left out (LeftOut).
void Drop(const char* why, bool held = true) {
    Hold& h = g_hold;
    LogLine("riku hold: he drops P%d: %s", h.player + 1, why);
    const Addr from = FindStandIn() ? FindStandIn() : h.boss;
    std::memcpy(h.place, reinterpret_cast<const void*>(from + kPlace), 3 * sizeof(float));
    h.dropped = h.inDrop = true;
    h.freedAt = GetTickCount64();  // a drop that didn't take is tried again 1.5 s later, not every frame
    if (!CommandShareRunOn(h.boss, h.captive, kRescue)) LogLine("riku hold: the game's code failed on that");
    h.inDrop = false;
    if (const Addr riku = Riku()) {
        SetFree(riku);
        if (h.rikuOut) Fall(riku, "Riku");
    }
    if (!held) return;
    if (FriendHeld()) {
        SetFree(h.captive);
        GrabShareLetGo(h.captive);
    } else FallFrom(h.captive, h.boss, h.place, h.healthOut);
}
// Host, before a script's call: a step of the rescue scene that a drop leaves out.
bool LeftOut(int index, Qword* args) {
    if (index == 18 && ActorOf(args[0]) == g_hold.boss) {  // his own part has begun: it ends with this frame
        g_hold.cutScene = true;
        return true;
    }
    if (!g_hold.inDrop) return false;
    if (index == 29) args[0] = kIntTag;
    return index == 13 || index == 18 || index == 29 || index == 58 || index == 112 || index == 153 || index == 157 || index == 217;
}

void HostFrame() {
    Hold& h = g_hold;
    const Qword now = GetTickCount64();
    const Addr riku = Riku();  // he keeps the lent moves after the hold, to the end of the fight
    if (const bool lent = riku && Get<Addr>(riku + kLentSet) != 0; lent != h.lent) {
        h.lent = lent;
        Tell(true);
    }
    if (h.stage == Stage::kNone) {
        if (h.lent && now - h.toldAt > 2000) Tell(false);
        return;
    }
    const bool copyGone = PlayerOf(h.captive) != h.player;
    if (copyGone && h.stage == Stage::kHeld) {  // nobody is left to steer Riku: the undoing runs on our Sora, who wasn't held
        LogLine("riku hold: P%d has left the game", h.player + 1);
        h.captive = OurSora();
        h.player = static_cast<int>(NetLinkPlayerId());
        if (!h.captive) return;
        Drop("their Sora is gone", false);
        return;
    }
    if (h.cutScene) {
        h.cutScene = false;
        reinterpret_cast<void(__fastcall*)(Addr)>(GameBase() + kFnClearMove)(h.boss + kScript);
    }
    const bool hooked = !copyGone && Get<Addr>(h.captive + kHook) != 0;
    if (hooked) h.unhookedAt = 0;
    else if (!h.unhookedAt) h.unhookedAt = now;
    if (copyGone || (!hooked && now - h.unhookedAt > 250)) return End();
    const bool gone = FriendHeld() && !IsHere(static_cast<unsigned>(h.player), 2500);
    const LetGo why = MustLetGo(h.stage, SomeoneElseHere(), h.healthOut, h.rikuOut, gone);
    if (why != LetGo::kNo && now - h.freedAt > 1500)
        Drop(why == LetGo::kHealth ? "out of health" : why == LetGo::kRiku ? "Riku can't go on" : "no word from them");
    if (now - h.toldAt > 250) Tell(false);
}
void NoteGrab(const Qword* args) {
    const Addr boss = ActorOf(args[0]), victim = ActorOf(args[1]);
    if (static_cast<int>(args[2]) != kGrabMotion || !IsXemnas(boss) || PlayerOf(victim) < 0) return;
    if (g_hold.stage != Stage::kNone) return;
    const bool lent = g_hold.lent;
    g_hold = Hold{};
    g_hold.lent = lent;
    g_hold.boss = boss;
    g_hold.captive = victim;
    g_hold.player = PlayerOf(victim);
    g_hold.since = GetTickCount64();
    Enter(Stage::kGrabbed, "Final Xemnas catches");
}

// ---- friend ----
void TieToRiku(Addr sora, Addr boss, Addr riku) {
    reinterpret_cast<void(__fastcall*)(Addr, int)>(GameBase() + kFnOpenMenu)(boss, kMenu);
    StandInShowActor(sora, false);
    *reinterpret_cast<std::uint32_t*>(sora + kFlags) |= kHeldFlags;
    reinterpret_cast<Addr(__fastcall*)(Addr, Addr, int, int)>(GameBase() + kFnAttach)(sora, riku, kSeat, 0);
    g_held.sora = sora;
    g_held.boss = boss;
    LogLine("riku hold: we steer Riku now");
}
void Untie() {
    const Addr sora = g_held.sora, boss = g_held.boss;
    g_held.sora = g_held.boss = 0;
    if (!sora || sora != OurSora()) return;  // another room: both are gone
    if (FindXemnas() == boss || IsXemnas(boss)) reinterpret_cast<void(__fastcall*)(Addr)>(GameBase() + kFnCloseMenu)(boss);
    if (ToObject(Get<std::uint32_t>(sora + kAttached))) reinterpret_cast<void(__fastcall*)(Addr)>(GameBase() + offsets::kDetach)(sora);
    *reinterpret_cast<std::uint32_t*>(sora + kFlags) &= ~kHeldFlags;
    StandInShowActor(sora, true);
    LogLine("riku hold: we are free of Riku");
}
void FollowLentMoves() {
    Told& h = g_held;
    const Addr riku = Riku();
    if (h.lentTo && h.lentTo != riku) h.lentTo = 0;  // another room: that body is gone
    if (!riku || h.lent == (h.lentTo != 0)) return;
    LendMoves(riku, h.lent);
    h.lentTo = h.lent ? riku : 0;
}
void SendPad(Addr sora) {
    const Addr pad = reinterpret_cast<Addr(__fastcall*)(int)>(GameBase() + kFnPad)(0);
    const bool menu = Get<std::uint8_t>(GameBase() + kMenuShown) != 0xFF;
    alignas(16) float move[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    if (!menu) reinterpret_cast<void*(__fastcall*)(Addr, float*)>(GameBase() + kFnMovement)(sora, move);
    Msg m = Make(kPad);
    m.seq = ++g_padSeq;
    m.held = pad && !menu ? Get<Qword>(pad) : 0;
    std::memcpy(m.move, move, sizeof move);
    NetLinkSendRawTo(0, &m, sizeof m);
    m.pressed = pad && !menu ? Get<Qword>(pad + 8) : 0;
    if (!m.pressed) return;
    m.kind = kPress;
    ReliableSendNoted("riku hold press", 0, &m, sizeof m);
}
void FriendFrame() {
    Told& h = g_held;
    if (h.stage != Stage::kNone && GetTickCount64() - h.heardAt > kSilentMs) {
        LogLine("riku hold: nothing from the host any more: over");
        h.stage = Stage::kNone;
    }
    const Addr sora = OurSora();
    const bool steer = HoldsUs() && h.stage == Stage::kHeld;
    if (h.sora && (!steer || h.sora != sora)) {
        const bool falls = h.dropped && h.sora == sora;
        const Addr boss = h.boss;
        Untie();
        if (falls) FallFrom(sora, boss, h.place, h.healthOut);
        if (falls) h.healthOut = false;
    }
    if (steer && !h.sora && sora) {
        const Addr boss = FindXemnas(), riku = Riku();
        if (boss && riku) TieToRiku(sora, boss, riku);
    }
    if (h.sora) SendPad(sora);
    FollowLentMoves();
    if (h.healthOut && !HoldsUs()) {
        h.healthOut = false;
        if (sora) FallOurselves();
    }
}

void Reset() {
    g_hold = Hold{};
    g_held = Told{};
    g_laserOut = false;
    g_flungAt = 0;
}

}  // namespace

void RikuHoldInit(bool host) {
    g_host = host;
    g_on = SettingInt("KH2COOP_RIKU_HOLD", 1) == 1;
    LogLine("riku hold: Final Xemnas catches %s (KH2COOP_RIKU_HOLD)", g_on ? "any player" : "only the host");
}

void RikuHoldSetRole(bool host) {
    if (!g_host) Untie();
    g_host = host;
    Reset();
}

void RikuHoldFrame() {
    if (!g_on) return;
    __try {
        const std::uint32_t room = WorldRoomInstance();
        if (room != g_roomSeen) {
            g_roomSeen = room;
            Untie();
            Reset();
        }
        if (g_flungAt) Landed();
        if (g_laserOut && !LasersHaveUs()) {
            g_laserOut = false;
            FallOurselves();
        }
        if (g_host) HostFrame();
        else FriendFrame();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static int faults = 0;
        if (faults++ < 10) LogLine("riku hold: exception, the hold is forgotten");
        Reset();
    }
}

void RikuHoldOnPacket(const char* buf, int n) {
    Msg m;
    if (!g_on || n != static_cast<int>(sizeof m)) return;
    std::memcpy(&m, buf, sizeof m);
    const int from = static_cast<int>(NetLinkReceivePlayerId());
    if (m.rev != kRev || m.build != NetLinkBuild() || m.room != Room()) return;
    const Qword now = GetTickCount64();
    if (!g_host) {
        if (from != 0 || m.kind != kState || m.stage > static_cast<std::uint8_t>(Stage::kFreeing)) return;
        if (static_cast<std::int32_t>(m.seq - g_held.seq) < 0) return;
        g_held.seq = m.seq;
        g_held.stage = static_cast<Stage>(m.stage);
        g_held.player = m.player;
        g_held.lent = m.lent != 0;
        g_held.dropped = m.dropped != 0;
        std::memcpy(g_held.place, m.move, sizeof g_held.place);
        g_held.heardAt = now;
        return;
    }
    if (from <= 0 || g_hold.stage == Stage::kNone) return;
    const bool held = from == g_hold.player;
    float move[4];
    std::memcpy(move, m.move, sizeof move);
    if (m.kind == kPad && held) TakePad(g_hold.pad, m.seq, m.held, move, now);
    if (m.kind == kPress && held) TakePresses(g_hold.pad, m.pressed, now);
    if (m.kind == kHealthOut && held) g_hold.healthOut = true;
    if (m.kind == kCommand && JudgeCommand(m.command, held, g_hold.stage) == Verdict::kRun) {
        LogLine("riku hold: P%d gives command %u", from + 1, m.command);
        CommandShareRunOn(g_hold.boss, g_hold.captive, m.command);
    }
}

bool RikuHoldOnCall(int table, int index, std::uint64_t* args) {
    if (!g_on) return false;
    // The mission script fails the fight when Riku is down. Not while another player is here.
    if (table == 1 && index == 272) {
        if (ScriptCensusScriptActor() || !IsRiku(ActorOf(args[0])) || !RikuIsDown() || !SomeoneElseHere()) return false;
        args[0] = kIntTag;
        return true;
    }
    // His last attack takes "the player" in its first moment, when his turn may still be another player's: it must be our own
    // Sora (every game plays it with its own), and one on their feet. He asks again every frame.
    if (table == 1 && index == 225 && IsXemnas(ScriptCensusScriptActor()) && std::strcmp(RunningMove(ScriptCensusScriptActor()), "atk_crowd_laser") == 0) {
        if (PlayerIdOfCopy(ActorOf(args[0])) < 0) {
            if (!KnockDownIsDown()) return false;
            if (g_host) KnockDownGetUp("his last attack waits for our Sora");  // he would stand there until somebody heals us
        }
        args[0] = kIntTag | 1;
        return true;
    }
    if (!g_host) {
        // His grab is a trigger inside his motion, so our copy of him gets there too, next to whomever he catches, and takes
        // "the player": here that is our own Sora. Whom he catches is the host's to say: nobody can be caught in our game.
        if (table != 1 || index != 225) return false;
        const Addr boss = ScriptCensusScriptActor();
        if (!IsXemnas(boss) || Get<std::uint32_t>(boss + kMotionId) != kCatchMotion) return false;
        args[0] = kIntTag | 1;
        return true;
    }
    if (table == 1 && g_hold.dropped && LeftOut(index, args)) return true;
    if (table == 1 && index == 29) {
        NoteGrab(args);
        return false;
    }
    if (table == 10 && index == 6 && g_hold.stage == Stage::kGrabbed && ActorOf(args[0]) == g_hold.boss) {
        Enter(Stage::kHeld, "Riku fights for");
        return FriendHeld();  // the menu opens in their game
    }
    if (table == 10 && index == 7 && g_hold.stage == Stage::kHeld && ActorOf(args[0]) == g_hold.boss) {
        Enter(Stage::kFreeing, "Riku lets out");
        return false;
    }
    const Qword now = GetTickCount64();
    const bool steering = table <= 1 && FriendHeld();
    if (steering && table == 0 && (index == 80 || index == 81)) {
        if (!IsRiku(ScriptCensusScriptActor())) return false;
        const unsigned button = static_cast<unsigned>(args[0]);
        const bool down = index == 80 ? IsHeldDown(g_hold.pad, button, now) : TakePress(g_hold.pad, button, now);
        args[0] = kIntTag | (down ? 1u : 0u);
        return true;
    }
    if (steering && table == 1 && index == 113 && ActorOf(args[0]) == g_hold.captive) {
        float move[4];
        Movement(g_hold.pad, now, move);
        std::memcpy(reinterpret_cast<void*>(GameBase() + kMovementAnswer), move, sizeof move);
        args[0] = kAddressTag | ToHandle(GameBase() + kMovementAnswer);
        return true;
    }
    // Before he grabs, his script asks whether the player can be hit and in which Drive Form they are. Riku has to be on his
    // feet for it, and the form is the target's, not ours.
    if (table == 1 && index == 225 && RikuIsDown()) {
        const Addr boss = ScriptCensusScriptActor();
        if (!IsXemnas(boss) || std::strcmp(RunningMove(boss), "atk_dark") != 0) return false;
        args[0] = kIntTag | 1;
        return true;
    }
    if (table == 6 && index == 2 && IsXemnas(ScriptCensusScriptActor())) {
        const int who = PlayerIdOfCopy(Get<Addr>(GameBase() + offsets::kPlayer));
        PeerPose pose{};
        if (who < 0 || !NetLinkPlayerRecent(static_cast<unsigned>(who), pose, 4000)) return false;
        args[0] = kIntTag | pose.form;
        return true;
    }
    return false;
}

bool RikuHoldPlayerFor(std::uintptr_t actor, std::uintptr_t& stand) {
    if (!g_host || g_hold.stage == Stage::kNone || PlayerOf(g_hold.captive) != g_hold.player) return false;
    const Addr row = Get<Addr>(actor + kObjectRow);
    const std::uint32_t id = IsObjectEntry(row) ? Get<std::uint32_t>(row) : 0;
    if (actor != g_hold.captive && id != kStandIn && id != kRikuWeapon && !IsXemnas(actor) && !IsRiku(actor)) return false;
    stand = FriendHeld() ? g_hold.captive : 0;
    return true;
}

bool RikuHoldOwnMove(std::uintptr_t boss) {
    return IsXemnas(boss) && (!g_on || IsOwnMove(RunningMove(boss)));
}

bool RikuHoldOnCommand(std::uintptr_t target, std::uintptr_t user, std::uint32_t command) {
    if (!g_on || !IsXemnas(target) || user != OurSora()) return false;
    const Verdict v = JudgeCommand(command, HoldsUs(), g_host ? g_hold.stage : g_held.stage);
    if (v == Verdict::kNotOurs) return false;
    LogLine("riku hold: our command %u %s", command, v == Verdict::kRun ? "" : "isn't ours to give now");
    if (v == Verdict::kDrop) return true;
    if (g_host) {
        CommandShareRunOn(g_hold.boss, g_hold.captive, command);
        return true;
    }
    Msg m = Make(kCommand);
    m.command = command;
    ReliableSendNoted("riku hold command", 0, &m, sizeof m);
    return true;
}

bool RikuHoldKeeps(std::uintptr_t copy) {
    return g_host && g_hold.stage != Stage::kNone && copy == g_hold.captive;
}

bool RikuHoldHoldsUs() { return g_on && HoldsUs(); }

int RikuHoldSpares(std::uintptr_t actor, int delta, int hp) {
    if (!g_on || !g_host || g_hold.stage == Stage::kNone || hp + delta > 0 || hp <= 0 || !IsRiku(actor) || !SomeoneElseHere()) return delta;
    if (!g_hold.rikuOut) LogLine("riku hold: Riku is out of health, he lets P%d out first", g_hold.player + 1);
    g_hold.rikuOut = true;
    return 1 - hp;
}

bool RikuHoldFallsLater() {
    if (!g_on) return false;
    if (LasersHaveUs()) {  // the attack's clock runs only while they have its player: a fall now, and it would never end
        if (!g_laserOut) LogLine("riku hold: we are out of health among his lasers, we fall when they are over");
        g_laserOut = true;
        return true;
    }
    if (!HoldsUs()) return false;
    bool& told = g_host ? g_hold.healthOut : g_held.healthOut;
    if (!told) {
        LogLine("riku hold: we are out of health, he has to let us go");
        if (!g_host) {
            const Msg m = Make(kHealthOut);
            ReliableSendNoted("riku hold health", 0, &m, sizeof m);
        }
    }
    told = true;
    return true;
}

void RikuHoldDebug(int what) {
    if (SettingInt("KH2COOP_DEBUG", 0) != 1) return;
    const Addr boss = FindXemnas(), riku = Riku();
    LogLine("riku hold: test %d (boss %d, Riku %d)", what, boss ? 1 : 0, riku ? 1 : 0);
    if (what == 1 && boss) reinterpret_cast<void(__fastcall*)(Addr, const char*)>(GameBase() + kFnStartNow)(boss + kScript, "atk_dark");
    if (what == 3 && boss) reinterpret_cast<void(__fastcall*)(Addr, const char*)>(GameBase() + kFnStartNow)(boss + kScript, "atk_crowd_laser");
    if (what == 4 && boss) reinterpret_cast<void(__fastcall*)(Addr, const char*)>(GameBase() + kFnStartNow)(boss + kScript, "atk_air_fight");
    if (what == 5) KnockDownFallNow();
    if (what == 6 && g_host) {  // the Lingering Will fights with cannon and bow: his script picks one of four ways by chance
        Addr will = OurSora();
        while (will && std::strcmp(NameOf(will), "B_EX420") != 0) will = ToObject(Get<std::uint32_t>(will + kNext));
        const Addr thread = will ? Get<Addr>(will + 0x5B0) : 0;  // its memory: dodge_share.cpp
        std::uint32_t* const memory = thread ? Get<std::uint32_t*>(thread + 0x20) : nullptr;
        const std::uint32_t words = memory ? Get<std::uint32_t>(Get<Addr>(thread) + 0x10) * 2 / 4 : 0;
        const std::uint32_t self = will ? ToHandle(will) : 0;
        for (std::uint32_t i = 0; i + 42 < words; ++i) {  // his own block: +4 himself, +160 / +164 / +168 three different ways
            std::uint32_t* const ways = memory + i + 40;
            if (memory[i + 1] != self || ways[0] > 3 || ways[1] > 3 || ways[2] > 3 || ways[0] == ways[1] || ways[1] == ways[2] ||
                ways[0] == ways[2])
                continue;
            LogLine("test: the Lingering Will's ways to fight %u %u %u, now the bow first (word %u)", ways[0], ways[1], ways[2], i);
            for (int k = 1; k < 3; ++k)
                if (ways[k] == 1) ways[k] = ways[0];
            ways[0] = 1;
            break;
        }
    }
    if (what == 2 && riku)  // through the game's own (hooked) damage function, like a hit
        reinterpret_cast<int(__fastcall*)(Addr, int, int, int)>(GameBase() + offsets::kApplyStatDelta)(riku, -1000, 0, 0);
    if (what >= 652 && what <= 654 && boss) RikuHoldOnCommand(boss, OurSora(), static_cast<std::uint32_t>(what));
}

}  // namespace kh2coop
