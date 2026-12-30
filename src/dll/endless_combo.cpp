// Berserking, Endless Void's ability ("Endless Combo" in the code's names). The game ends a combo through two tests:
// exe+0x3D7780(actor, add) "is this the last hit" and exe+0x3D7850(actor) "is this the finisher state". Both
// answer 0 at once while Berserk Charge (ability bit 107) is on and MP charges; the chain table (exe+0x402750) then
// offers only ordinary entries and the counter at actor+0xD74 runs on (it saturates at 0x64). Berserking gives that
// to our own Sora whenever one of his Keyblades is Endless Void, at any MP:
//   - Continue: both tests answer 0 (the game's own Berserk path);
//   - Finish: the enemy he hit within the last 2 s is at its floor + 1 (HP at most sheet +8 + 1, where exe+0x3D3BA0
// holds a hit that would take it lower unless it is a finisher): the last-hit test answers 1, so the chain picks a
//     finisher entry (exe+0x402750 takes finisher entries only then); the finisher test keeps the game's rule. The
//     floor is a boss's last HP or a phase floor (Shan-Yu: 494, which his script lowers once he is brought to it):
//     without a finisher there an endless combo would hold him at the floor forever;
//   - Original: anything else (another Keyblade, a copy of another player, Endless Void off in this game or put away).
// Only our own Sora (or his Drive Form body): a copy of another player plays what that player's game decided, and the
// copy shares our stat sheet, so nothing here is read from the sheet. "Holds Endless Void" is what our own save has
// equipped (our Sora's own, so a copy never reaches it): Sora's Keyblade (save +0x24F0), and in a form with a second
// Keyblade (Valor, Master, Final: weapon slot 1 present) that form record's (save +0x32F4 + 0x38 * (form - 1)). Not the
// model shown: a look shows its own weapon (the Riku look Way to the Dawn) and still gets the ability.
// KH2COOP_ENDLESS_COMBO_TRACE=1: a log line per noted hit of our Sora and per Finish.

#include "endless_combo.hpp"

#include <windows.h>

#include "common.hpp"
#include "party_link.hpp"
#include "session_cap_rules.hpp"
#include "endless_void.hpp"
#include "party_players.hpp"
#include "puppet.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

constexpr std::uintptr_t kLastHit = 0x3D7780;        // (actor, add) -> the combo's last hit is reached
constexpr std::uint8_t kLastHitBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83,
                                          0xEC, 0x20, 0x48, 0x8B, 0xD9, 0x8B, 0xFA, 0x48};
constexpr std::uintptr_t kFinisherState = 0x3D7850;  // (actor) -> the combo is at its finisher
constexpr std::uint8_t kFinisherStateBytes[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B,
                                                0xD9, 0x48, 0x8B, 0x89, 0xC0, 0x05, 0x00, 0x00};
constexpr std::uintptr_t kListHead = ::kh2coop::offsets::kListHead;       // u64: our Sora's actor
constexpr std::uintptr_t kPlayer = ::kh2coop::offsets::kPlayer;        // u64: the player's actor (our Sora or his Drive Form body)
constexpr std::uintptr_t kSaveKeyblade = 0x9A98B0 + 0x24F0;  // u16: Sora's Keyblade (his record, weapon first)
constexpr std::uintptr_t kSaveForms = 0x9A98B0 + 0x32F4;     // six form records of 0x38 bytes (1 Valor .. 6 Anti): +0
constexpr std::uintptr_t kForm = 0xDE0;              // i32 on the player's actor: 0 none, 1..6 the Drive Form
constexpr std::uintptr_t kWeapons = 0xD60;           // the actor's weapon actors, 8 bytes each (slot 1: a form's second)
constexpr std::uintptr_t kStatSheet = 0x5C0;         // HP at +0, its minimum at +8
constexpr std::uintptr_t kDeadFlags = 0x9B8;         // bit 2: dead
constexpr ULONGLONG kTargetMs = 2000;

using LastHitFn = bool(__fastcall*)(std::uintptr_t, int);
using FinisherFn = bool(__fastcall*)(std::uintptr_t);
LastHitFn g_realLastHit = nullptr;
FinisherFn g_realFinisherState = nullptr;
bool g_on = false, g_trace = false, g_noFinish = false;

struct HitNote {
    std::uintptr_t attacker = 0, victim = 0;
    ULONGLONG at = 0;
};
HitNote g_hits[8];
unsigned g_nextHit = 0, g_hitCount = 0;

template <class T>
T Read(std::uintptr_t a) {
    return *reinterpret_cast<const T*>(a);
}

// Does our own Sora (or his form body) have Endless Void equipped in a hand he holds now?
bool HoldsEndlessVoid(std::uintptr_t actor) {
    if (Read<std::uint16_t>(GameBase() + kSaveKeyblade) == kEndlessVoidItem) return true;
    const int form = Read<std::int32_t>(actor + kForm);
    if (form < 1 || form > 6 || !Read<std::uintptr_t>(actor + kWeapons + 8)) return false;
    return Read<std::uint16_t>(GameBase() + kSaveForms + 0x38 * static_cast<std::uintptr_t>(form - 1)) == kEndlessVoidItem;
}

bool OurOwnSora(std::uintptr_t actor) {
    if (!actor) return false;
    if (actor == Read<std::uintptr_t>(GameBase() + kListHead)) return true;
    // a Drive Form body is the player's actor; a copy of another player can be the game's player pointer for a moment
    // (an enemy script's aggro), never ours
    return actor == Read<std::uintptr_t>(GameBase() + kPlayer) && actor != ProxyCloneActor() && PartyPeerForActor(actor) < 0;
}

bool AtLastHp(std::uintptr_t enemy) {
    const std::uintptr_t sheet = Read<std::uintptr_t>(enemy + kStatSheet);
    if (!sheet || (Read<std::uint32_t>(enemy + kDeadFlags) & 4)) return false;
    const int hp = Read<int>(sheet), minimum = Read<int>(sheet + 8);
    return hp > 0 && hp <= minimum + 1;
}

// The enemy this actor (or one of its Keyblades) hit last, within kTargetMs; 0 for none.
std::uintptr_t LastTarget(std::uintptr_t actor) {
    const std::uintptr_t w0 = Read<std::uintptr_t>(actor + kWeapons), w1 = Read<std::uintptr_t>(actor + kWeapons + 8);
    const ULONGLONG now = GetTickCount64();
    std::uintptr_t best = 0;
    ULONGLONG bestAt = 0;
    for (const HitNote& n : g_hits) {
        if (!n.victim || now - n.at > kTargetMs || n.at < bestAt) continue;
        if (n.attacker == actor || (w0 && n.attacker == w0) || (w1 && n.attacker == w1)) {
            best = n.victim;
            bestAt = n.at;
        }
    }
    return best;
}

ComboVerdict Verdict(std::uintptr_t actor) {
    if (!g_on || !EndlessVoidReady() || EndlessVoidAway() || !OurOwnSora(actor)) return ComboVerdict::Original;
    if (!HoldsEndlessVoid(actor)) return ComboVerdict::Original;
    const std::uintptr_t target = LastTarget(actor);
    // g_noFinish (test only): an endless combo that never gives the finisher, the trap the rule exists for
    return target && AtLastHp(target) && !g_noFinish ? ComboVerdict::Finish : ComboVerdict::Continue;
}

ComboVerdict SafeVerdict(std::uintptr_t actor) {
    __try {
        return Verdict(actor);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return ComboVerdict::Original;
    }
}

unsigned g_argLogs = 0;

// Trace (plan Task 6 step 1): what the combo tests are called with, against our Sora and the player pointer.
void TraceArgument(const char* test, std::uintptr_t arg, int add, ComboVerdict verdict) {
    if (!g_trace || g_argLogs >= 40) return;
    ++g_argLogs;
    __try {
        const std::uintptr_t sora = Read<std::uintptr_t>(GameBase() + kListHead);
        const std::uintptr_t player = Read<std::uintptr_t>(GameBase() + kPlayer);
        LogLine("endless combo: %s test on %p (our Sora %p%s, player %p%s), +0xD74 %u, add %d, verdict %d", test,
            reinterpret_cast<void*>(arg), reinterpret_cast<void*>(sora), arg == sora ? ": it" : "",
            reinterpret_cast<void*>(player), arg == player ? ": it" : "", static_cast<unsigned>(Read<std::uint8_t>(arg + 0xD74)),
            add, static_cast<int>(verdict));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

bool __fastcall HookLastHit(std::uintptr_t actor, int add) {
    const ComboVerdict verdict = SafeVerdict(actor);
    TraceArgument("last-hit", actor, add, verdict);
    switch (verdict) {
    case ComboVerdict::Continue:
        return false;
    case ComboVerdict::Finish:
        if (g_trace) LogLine("endless combo: finisher (target at last HP)");
        return true;
    default:
        return g_realLastHit(actor, add);
    }
}

bool __fastcall HookFinisherState(std::uintptr_t actor) {
    const ComboVerdict verdict = SafeVerdict(actor);
    TraceArgument("finisher", actor, 0, verdict);
    return verdict == ComboVerdict::Continue ? false : g_realFinisherState(actor);
}

}  // namespace

void EndlessComboInit() {
    // The beta zip has none of Endless Void's files: no hooks and no grant there, whatever the setting.
    if (!session_cap::EndlessVoidOffered(BetaBuild())) {
        g_on = false;
        LogLine("endless combo: not in the beta build");
        return;
    }
    g_on = SettingInt("KH2COOP_ENDLESS_VOID", 1) != 0;
    g_trace = SettingInt("KH2COOP_ENDLESS_COMBO_TRACE", 0) != 0;
    g_noFinish = SettingInt("KH2COOP_TEST_ENDLESS_NO_FINISH", 0) != 0;
    if (!g_on) return;
    if (SettingInt("KH2COOP_ENDLESS_COMBO", 1) == 0) {  // test only: Endless Void without its ability
        g_on = false;
        LogLine("endless combo: off (KH2COOP_ENDLESS_COMBO=0): Endless Void combos end as any Keyblade's");
        return;
    }
    const bool a = InstallHookAlways(kLastHit, kLastHitBytes, sizeof(kLastHitBytes), reinterpret_cast<void*>(HookLastHit),
        reinterpret_cast<void**>(&g_realLastHit), "combo last hit (Berserking)");
    const bool b = InstallHookAlways(kFinisherState, kFinisherStateBytes, sizeof(kFinisherStateBytes),
        reinterpret_cast<void*>(HookFinisherState), reinterpret_cast<void**>(&g_realFinisherState),
        "combo finisher state (Berserking)");
    g_on = a && b;
    LogLine("endless combo: %s", g_on ? "on: a combo with Endless Void in hand runs on; at an enemy's last HP the next hit is "
                                        "a finisher" : "off (a combo test's bytes differ: different game build?)");
}

void EndlessComboNoteHit(std::uintptr_t attacker, std::uintptr_t victim) {
    if (!g_on || !attacker || !victim) return;
    g_hits[g_nextHit] = HitNote{attacker, victim, GetTickCount64()};
    g_nextHit = (g_nextHit + 1) % (sizeof(g_hits) / sizeof(g_hits[0]));
    if (g_trace) {
        __try {
            const std::uintptr_t sora = Read<std::uintptr_t>(GameBase() + kListHead);
            const std::uintptr_t w0 = sora ? Read<std::uintptr_t>(sora + kWeapons) : 0;
            if (attacker == sora || (w0 && attacker == w0) || OurOwnSora(attacker))
                LogLine("endless combo: hit %u by our Sora (combo counter %u)", ++g_hitCount,
                    static_cast<unsigned>(Read<std::uint8_t>(sora + 0xD74)));
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
}

}  // namespace kh2coop
