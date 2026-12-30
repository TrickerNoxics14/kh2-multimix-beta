#pragma once
// Auto Atlantica (inspired by KSX's Auto Atlantica LuaBackend mod; this implementation is our own, from our own research)
// Pure rules (no game memory): how the game's own result check (exe+0x2D9EE0) judges a music stage, and when we make it pass.
namespace kh2coop::atlantica {

constexpr int kLifeStart = 5;  // the game's miss counter starts at 5 (stage 1 fails while it is still 5)

// What the game decides by itself (stage 1..5; any other stage fails only with a score of 0).
inline bool NaturalPass(int stage, int score, int combo, int life) {
    switch (stage) {
        case 1: return life != kLifeStart;  // never hit by a miss
        case 2: return combo >= 5;          // best combo
        case 3: return score >= 6000;
        case 4: return score >= 8000;
        case 5: return score >= 30000;
        default: return score != 0;
    }
}

inline bool ForcePass(bool ruleOn, bool musicActive, int stage, bool callerIsDecision) {
    return ruleOn && musicActive && stage >= 1 && stage <= 5 && callerIsDecision;
}

// The value the decision's "assist" question returns: 1 = skip every check (the game's own pass branch).
inline bool AssistAnswer(bool realAssist, bool force) { return realAssist || force; }

inline bool Verdict(bool force, int stage, int score, int combo, int life) { return force || NaturalPass(stage, score, combo, life); }

// Which forced passes get a log line: every one up to the cap (one per song, five songs a playthrough), then every
// 10th.
constexpr long kForcedPassLogAll = 50;
constexpr bool LogForcedPass(long n) { return n >= 1 && (n <= kForcedPassLogAll || n % 10 == 0); }

}  // namespace kh2coop::atlantica
