// Auto Atlantica (inspired by KSX's Auto Atlantica LuaBackend mod; this implementation is our own, from our own research)
//
// The Atlantica music game ends a stage with one decision function (exe+0x2D9EE0). It first asks "is the assist bit
// set?" through a 5-byte thunk (exe+0x2E0530 -> 0x2E53A0, which returns bit 1 of the global dword exe+0xBEDF10).
// With the bit set the decision skips every check and takes its own pass branch (the result object with text 0x2EF4).
// Without it the stage's own rule runs (stage 1: never net-hit; 2: best combo 5; 3: score 6000; 4: 8000; 5: 30000) and
// a miss spawns the fail object (text 0x2EF5).
//
// Our way: hook that thunk. When it is called from the decision (return address exe+0x2D9F04) while a music stage is
// active and the party's Auto Atlantica rule is on, it answers 1, so the game takes its own pass branch. Every other
// caller (the note judge calls the same thunk, 18 other places read the bit directly) gets the game's real answer, so
// notes, score and HUD stay natural and nothing is written to the game's memory. The result scene is each game's own;
// the rule is the host's party rule, so every game passes alike and no story flag differs. No packet is needed.
//
// Safety: nothing is installed unless the exe bytes match exactly (the build marker "epicuser", the decision's call
// site, the thunk's jump target, the thunk target's body). Switch: AUTO_ATLANTICA=0 (party rule, ini, menu, env) is
// read live. The story step after the pass result scene has not been verified in a real game.

#include "auto_atlantica.hpp"

#include <windows.h>
#include <intrin.h>

#include <cstdint>
#include <cstring>

#include "atlantica_rules.hpp"
#include "common.hpp"
#include "hook_engine.hpp"
#include "party_rules.hpp"

namespace kh2coop {
namespace {

constexpr std::uintptr_t kMarker = 0x585E59;  // "epicuser": the Steam global build these addresses belong to
constexpr char kMarkerText[8] = {'e', 'p', 'i', 'c', 'u', 's', 'e', 'r'};
constexpr std::uintptr_t kThunk = 0x2E0530;       // E9 rel32 -> kAssistBody
constexpr std::uintptr_t kAssistBody = 0x2E53A0;  // mov eax,[rip+..]; shr eax,1; and al,1; ret   (bit 1 of kAssistWord)
constexpr std::uintptr_t kAssistWord = 0xBEDF10;
constexpr std::uintptr_t kDecision = 0x2D9EE0;    // the stage's result decision (sub rsp,28h ...)
constexpr std::uintptr_t kDecisionCall = 0x2D9EFF;  // E8 <thunk> ; test al,al ; jnz pass
constexpr std::uintptr_t kDecisionReturn = 0x2D9F04;  // the return address of that call
// the music game's state block (ours, from the game's own code)
constexpr std::uintptr_t kActive = 0xB64FA5;  // u8: a music stage is running
constexpr std::uintptr_t kStage = 0xB65D70;   // 1..5 (from the room event name lm_event_901..905)
constexpr std::uintptr_t kScore = 0xB65D74;
constexpr std::uintptr_t kCombo = 0xB65D78;   // best combo
constexpr std::uintptr_t kLife = 0xB65D84;    // miss counter, starts at 5

int g_state = -1;  // -1 not decided, 0 not installed, 1 hook installed
int g_on = -1;     // the party's Auto Atlantica rule as last seen
std::uintptr_t g_base = 0;
unsigned char (*g_real)() = nullptr;
volatile long g_forced = 0;

bool Match(std::uintptr_t offset, const std::uint8_t* want, const bool* care, std::size_t n, const char* what) {
    std::uint8_t got[16] = {};
    if (n > sizeof(got) || hook::OriginalBytes(reinterpret_cast<const void*>(g_base + offset), n, got, nullptr) != hook::Status::Ok) {
        LogLine("auto atlantica: off (cannot read the code at exe+0x%llX: %s)", static_cast<unsigned long long>(offset), what);
        return false;
    }
    for (std::size_t i = 0; i < n; ++i)
        if ((!care || care[i]) && got[i] != want[i]) {
            LogLine("auto atlantica: off (code differs at exe+0x%llX: %s)", static_cast<unsigned long long>(offset), what);
            return false;
        }
    return true;
}

bool CodeMatches() {
    const std::uint8_t call[9] = {0xE8, 0x2C, 0x66, 0x00, 0x00, 0x84, 0xC0, 0x75, 0x38};
    if (!Match(kDecisionCall, call, nullptr, sizeof(call), "the decision's call to the assist question")) return false;
    const std::uint8_t prologue[4] = {0x48, 0x83, 0xEC, 0x28};
    if (!Match(kDecision, prologue, nullptr, sizeof(prologue), "the decision function")) return false;
    std::uint8_t thunk[5] = {};
    if (hook::OriginalBytes(reinterpret_cast<const void*>(g_base + kThunk), sizeof(thunk), thunk, nullptr) != hook::Status::Ok ||
        thunk[0] != 0xE9) {
        LogLine("auto atlantica: off (code differs at exe+0x%llX: the assist thunk)", static_cast<unsigned long long>(kThunk));
        return false;
    }
    std::int32_t rel;
    std::memcpy(&rel, thunk + 1, 4);
    if (static_cast<std::uintptr_t>(static_cast<std::int64_t>(kThunk + 5) + rel) != kAssistBody) {
        LogLine("auto atlantica: off (the assist thunk does not jump to exe+0x%llX)", static_cast<unsigned long long>(kAssistBody));
        return false;
    }
    // the body: mov eax,[rip+disp]; shr eax,1; and al,1; ret  with the dword at kAssistWord
    std::uint8_t body[11] = {};
    if (hook::OriginalBytes(reinterpret_cast<const void*>(g_base + kAssistBody), sizeof(body), body, nullptr) != hook::Status::Ok ||
        body[0] != 0x8B || body[1] != 0x05 || body[6] != 0xD1 || body[7] != 0xE8 || body[8] != 0x24 || body[9] != 0x01 ||
        body[10] != 0xC3) {
        LogLine("auto atlantica: off (code differs at exe+0x%llX: the assist question's body)", static_cast<unsigned long long>(kAssistBody));
        return false;
    }
    std::int32_t disp;
    std::memcpy(&disp, body + 2, 4);
    if (static_cast<std::uintptr_t>(static_cast<std::int64_t>(kAssistBody + 6) + disp) != kAssistWord) {
        LogLine("auto atlantica: off (the assist question reads another word than exe+0x%llX)", static_cast<unsigned long long>(kAssistWord));
        return false;
    }
    return true;
}

// The hooked assist question. Cheapest test first: the note judge calls it for every note and must pass straight through.
__declspec(noinline) unsigned char AssistDetour() {
    const unsigned char real = g_real();
    if (reinterpret_cast<std::uintptr_t>(_ReturnAddress()) != g_base + kDecisionReturn) return real;
    const bool active = *reinterpret_cast<const std::uint8_t*>(g_base + kActive) != 0;
    const int stage = *reinterpret_cast<const std::int32_t*>(g_base + kStage);
    const bool ruleOn = PartyRuleValue(PartyRule::AutoAtlantica) == 1;
    if (!atlantica::AssistAnswer(real != 0, atlantica::ForcePass(ruleOn, active, stage, true))) return real;
    if (real) return real;
    const int score = *reinterpret_cast<const std::int32_t*>(g_base + kScore);
    const int combo = *reinterpret_cast<const std::int32_t*>(g_base + kCombo);
    const int life = *reinterpret_cast<const std::int32_t*>(g_base + kLife);
    const long n = InterlockedIncrement(&g_forced);
    if (atlantica::LogForcedPass(n))
        LogLine("auto atlantica: forced pass, stage %d score %d combo %d life %d (the game's own verdict would be: %s) #%ld"
            "", stage, score, combo, life,
            atlantica::NaturalPass(stage, score, combo, life) ? "pass" : "fail", n);
    return 1;
}

bool InstallAtlanticaHook() {
    g_base = GameBase();
    auto* marker = reinterpret_cast<const char*>(g_base + kMarker);
    if (IsBadReadPtr(marker, sizeof(kMarkerText)) || std::memcmp(marker, kMarkerText, sizeof(kMarkerText)) != 0) {
        LogLine("auto atlantica: not the Steam global build (no \"epicuser\" at exe+0x%llX): off", static_cast<unsigned long long>(kMarker));
        return false;
    }
    const hook::Status engine = hook::Init();
    if (engine != hook::Status::Ok && engine != hook::Status::AlreadyInitialized) {
        LogLine("auto atlantica: off (hook engine: %s)", hook::StatusName(engine));
        return false;
    }
    if (!CodeMatches()) return false;
    void* target = reinterpret_cast<void*>(g_base + kThunk);
    hook::Status s = hook::Create(target, reinterpret_cast<void*>(&AssistDetour), reinterpret_cast<void**>(&g_real));
    if (s != hook::Status::Ok) {
        LogLine("auto atlantica: off (hook create: %s)", hook::StatusName(s));
        return false;
    }
    s = hook::Enable(target);
    if (s != hook::Status::Ok) {
        LogLine("auto atlantica: off (hook enable: %s)", hook::StatusName(s));
        hook::Remove(target);
        return false;
    }
    LogLine("auto atlantica: ready (a music stage's result decision is answered 'pass' while the party's Auto Atlantica rule "
        "is on, now %s; our own hook on exe+0x%llX)",
        PartyRuleValue(PartyRule::AutoAtlantica) == 1 ? "on" : "off", static_cast<unsigned long long>(kThunk));
    return true;
}

}  // namespace

void AutoAtlanticaFrame() {
    if (g_state < 0) g_state = InstallAtlanticaHook() ? 1 : 0;
    if (!g_state) return;
    const int on = PartyRuleValue(PartyRule::AutoAtlantica) == 1 ? 1 : 0;
    if (g_on >= 0 && on != g_on)
        LogLine("auto atlantica: now %s (%s)", on ? "on" : "off", PartyRulesSetByHost() ? "the host's rule" : "our party rule");
    g_on = on;
}

}  // namespace kh2coop
