// Infinite Health + Drive: the "invincibility.lua" LuaBackend mod (JS) as a built-in per-frame rule.
//
// The Lua writes, every frame, Sora's HP byte = his max HP byte and the Drive gauge's current byte = its max byte.
// The Lua's addresses (offsets from an older build: HP 0x24BC74A, Drive bar 0x24BC8F9, i.e. Slot 1 + 0 and
// Slot 1 + 0x1AF with the common 0x56450E base) read zero in this executable; the same layout sits at this build's
// party slot (exe+0x2A23598, the stat block the HUD and avatar link read): +0 HP, +4 max HP (both i32), and the
// Drive gauge's current / max bytes at +0x1B1 / +0x1B2 (checked in a running game: 3 / 9 after some Drive Forms).
// With it goes +0x1B0, the points in the last bar: a full gauge has 100 there, or its bar is drawn empty under MAX. The
// form's own timer (Lua FormBar, +0x1B6) is left alone, so a Drive Form still runs out by itself.
//
// Each game writes only its own player, so in co-op every player is invincible in their own game. On or off by the
// party's Invincible rule (party_rules.cpp: INVINCIBLE at start, the host's choice in a party), read every frame.
// A KO'd player (HP 0) is not raised again.

#include "invincibility.hpp"

#include "common.hpp"
#include "party_link.hpp"
#include "party_rules.hpp"

#include <windows.h>

#include <cstdint>

namespace kh2coop {
namespace {
constexpr std::uintptr_t kSlot = 0x2A23598;  // the party slot's stat block (HP, max HP, ..., Drive gauge)
constexpr std::uintptr_t kDrivePoints = 0x1B0, kDriveNow = 0x1B1, kDriveMax = 0x1B2;
bool g_checked = false, g_on = false;
}  // namespace

void InvincibilityFrame() {
    if (BetaBuild()) {  // the open beta has no Invincible (the rule reads 0 there too); nothing is ever written
        if (!g_checked) {
            g_checked = true;
            LogLine("invincibility: not in the beta build");
        }
        return;
    }
    const bool on = PartyRuleValue(PartyRule::Invincible) == 1;
    if (!g_checked || on != g_on) {
        if (g_checked || on)
            LogLine("invincibility: now %s (%s): %s", on ? "on" : "off", PartyRulesSetByHost() ? "the host's rule" : "our party rule",
                on ? "infinite HP and Drive gauge for this player" : "HP and Drive gauge as the game has them");
        g_checked = true;
        g_on = on;
    }
    if (!g_on || !GameBase()) return;
    __try {
        auto* hp = reinterpret_cast<volatile std::int32_t*>(GameBase() + kSlot);
        const std::int32_t maxHp = hp[1];
        if (maxHp > 0 && maxHp <= 9999 && hp[0] > 0 && hp[0] < maxHp) hp[0] = maxHp;
        auto* drive = reinterpret_cast<volatile std::uint8_t*>(GameBase() + kSlot);
        const std::uint8_t maxDrive = drive[kDriveMax];
        if (maxDrive >= 1 && maxDrive <= 9 && (drive[kDriveNow] < maxDrive || drive[kDrivePoints] < 100)) {
            drive[kDriveNow] = maxDrive;
            drive[kDrivePoints] = 100;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

}  // namespace kh2coop
