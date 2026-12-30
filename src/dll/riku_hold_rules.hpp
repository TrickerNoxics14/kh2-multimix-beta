// Final Xemnas holds a player and Riku is steered with that player's pad: the rules, no game (riku_hold.cpp; tested by
// tools/test_riku_hold_rules.cpp).
#pragma once
#include <cmath>
#include <cstdint>
#include <cstring>

namespace kh2coop::riku_hold {

// kGrabbed: he has the player, his script still plays the grab. kHeld: the player steers Riku, his health runs down.
// kFreeing: Riku lets the player out.
enum class Stage : std::uint8_t { kNone, kGrabbed, kHeld, kFreeing };

constexpr int kGrabMotion = 261;  // the motion his script puts the caught player in
constexpr std::uint32_t kStrike = 652, kAura = 653, kRescue = 654;  // Riku's commands while he holds a player

// The laser barrage runs in every game with its own Sora (shared_move.cpp): during these moves his player stays ours.
inline bool IsOwnMove(const char* act) {
    static constexpr const char* kMoves[] = {"btl_super_hard", "atk_crowd_laser", "rc_crowd_laser", "rc_crowd_laser_finish",
                                             "crowd_laser_finish", "laser_faint"};
    for (const char* move : kMoves)
        if (std::strcmp(act, move) == 0) return true;
    return false;
}
// From the catch to the last blow, the part of it that has the player ("laser_faint" is him, dazed, and everyone free).
inline bool IsLaserHold(const char* act) { return IsOwnMove(act) && std::strcmp(act, "laser_faint") != 0; }

// Who may give Riku a command: only whoever steers him. The game's command table offers all three to nobody else (they
// need the chain value 657 of the held player's menu), the one that frees them too.
enum class Verdict { kNotOurs, kRun, kDrop };
constexpr Verdict JudgeCommand(std::uint32_t command, bool fromHeld, Stage stage) {
    if (command < kStrike || command > kRescue || stage == Stage::kNone) return Verdict::kNotOurs;
    return stage == Stage::kHeld && fromHeld ? Verdict::kRun : Verdict::kDrop;
}

// Why he has to let the player go now. With nobody else in the fight the game's own rules stand.
enum class LetGo { kNo, kHealth, kRiku, kGone };
constexpr LetGo MustLetGo(Stage stage, bool others, bool healthOut, bool rikuOut, bool gone) {
    if (stage != Stage::kHeld) return LetGo::kNo;
    if (gone) return LetGo::kGone;
    if (!others) return LetGo::kNo;
    if (healthOut) return LetGo::kHealth;
    return rikuOut ? LetGo::kRiku : LetGo::kNo;
}

// The held friend's pad as the host's game has it. A press counts once and only for a moment, like a press on our own pad.
constexpr std::uint64_t kPressMs = 120, kPadMs = 500;
struct Pad {
    std::uint32_t seq = 0;
    std::uint64_t held = 0, pressed = 0;
    std::uint64_t pressedAt = 0, heardAt = 0;
    float move[4] = {0.0f, 0.0f, 0.0f, 1.0f};
};
inline bool TakePad(Pad& pad, std::uint32_t seq, std::uint64_t held, const float (&move)[4], std::uint64_t nowMs) {
    if (static_cast<std::int32_t>(seq - pad.seq) <= 0 && pad.heardAt) return false;  // late or told twice
    for (float v : move)
        if (!std::isfinite(v) || std::fabs(v) > 2.0f) return false;
    pad.seq = seq;
    pad.held = held;
    std::memcpy(pad.move, move, sizeof pad.move);
    pad.heardAt = nowMs;
    return true;
}
// Presses come one by one and never get lost (reliable), so they may be older than the newest pad.
inline void TakePresses(Pad& pad, std::uint64_t pressed, std::uint64_t nowMs) {
    pad.pressed = pad.pressedAt && nowMs - pad.pressedAt <= kPressMs ? pad.pressed | pressed : pressed;
    pad.pressedAt = nowMs;
}
inline bool PadFresh(const Pad& pad, std::uint64_t nowMs) { return pad.heardAt && nowMs - pad.heardAt <= kPadMs; }
inline bool IsHeldDown(const Pad& pad, unsigned button, std::uint64_t nowMs) {
    return button < 64 && PadFresh(pad, nowMs) && ((pad.held >> button) & 1) != 0;
}
inline bool TakePress(Pad& pad, unsigned button, std::uint64_t nowMs) {
    if (button >= 64 || !pad.pressedAt || nowMs - pad.pressedAt > kPressMs || !((pad.pressed >> button) & 1)) return false;
    pad.pressed &= ~(std::uint64_t{1} << button);
    return true;
}
inline void Movement(const Pad& pad, std::uint64_t nowMs, float (&out)[4]) {
    static constexpr float kNone[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    std::memcpy(out, PadFresh(pad, nowMs) ? pad.move : kNone, sizeof out);
}

// A held friend's game undoes the hold by itself when the host has said nothing about it for this long.
constexpr std::uint64_t kSilentMs = 4000;

}  // namespace kh2coop::riku_hold
