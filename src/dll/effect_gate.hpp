// The effect gate: when the mod may create an effect bound to a field actor (pure rules, no game access).
#pragma once

#include <cstdint>

namespace kh2coop {

// An effect bound to a field actor (exe+0x2C6B30 with an owner) may be created only while the effect mode exe+0xB63628
// is the field's 1. In mode 3 (a menu is up) the effect reads its owner as a menu model and the first bone fetch faults at
// exe+0x1A7B05. Same test as world_mirror.cpp's EffectsNotRunning.
inline bool FieldEffectCreateAllowed(unsigned effectMode) { return effectMode == 1; }

// What summon_sync.cpp CallOrbStep does for one copy this frame: not in the call motion, or its orb already made -> Skip; in the call
// while the effect mode is not 1 -> Wait (`done` stays false, the orb is made once the mode is 1 again); in the call at mode 1 -> Make.
enum class CallOrbAct { Skip, Wait, Make };
inline CallOrbAct CallOrbDecision(bool inCallMotion, bool done, unsigned effectMode) {
    if (!inCallMotion || done) return CallOrbAct::Skip;
    return FieldEffectCreateAllowed(effectMode) ? CallOrbAct::Make : CallOrbAct::Wait;
}

constexpr std::uintptr_t kEffectModeRva = 0xB63628;  // dword: the effect system's mode, 1 in the field, 3 while a menu is up

// The effect system's mode now (0xFFFFFFFF when it cannot be read). One shared read for every creator of a field-bound effect.
inline std::uint32_t ReadEffectMode(std::uintptr_t gameBase) {
    __try {
        return *reinterpret_cast<const volatile std::uint32_t*>(gameBase + kEffectModeRva);
    } __except (1 /* EXCEPTION_EXECUTE_HANDLER */) {
        return 0xFFFFFFFFu;
    }
}

}  // namespace kh2coop
