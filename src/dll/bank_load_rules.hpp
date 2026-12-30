// When may a voice bank load go on to the next file? (pure rules, no game).
// exe+0x3CDD60 loads the room's three voice banks (objects 0x236, 0x237, 0x238) one after another from ONE top block:
// every file is read to the same address. The sound engine copies each bank out of that block with a lowest-priority
// thread (exe+0x13C250; exe+0x13A4A0 is nonzero while any copy runs), so the next file read (or the block's release) must
// wait for the copy. The game's own system-bank loaders (exe+0x1DC770, 0x1DC9B0, 0x155E50) wait for it; the voice loader
// waits too, indirectly: the sound fiber (exe+0x1E0140) loops on exe+0x13A4A0 before it calls the load-complete callback
// that exe+0x3CDD60 and LoadExtras wait for. Our drain is therefore cheap defence in depth (its give-up path is believed
// unreachable). Our extra banks (look_voice.cpp LoadExtras) are two more reads into the same block, so they wait after
// each load too.
#pragma once
#include <cstddef>
#include <cstdint>

namespace kh2coop::bank_load {

enum class Drain { Wait, Done, GiveUp };

// One look at the pending-copy count (exe+0x13A4A0) after `waitedMs` of waiting. A limit of 0 = the drain is off.
inline Drain DrainDecision(int pendingCopies, int waitedMs, int limitMs) {
    if (pendingCopies <= 0) return Drain::Done;  // nothing runs (or the count was unreadable)
    if (limitMs <= 0 || waitedMs >= limitMs) return Drain::GiveUp;
    return Drain::Wait;
}

// An extra bank (id 0x40 + member) counts as loaded when the sound engine holds a bank under that id after the load
// (`bankNow` = its entry address, 0 = none). The ADDRESS is no proof of newness: loading under an id frees the old bank
// first (exe+0x1DF560), and a free followed by an equal-size allocation often returns the same address. So a bank at the
// same address as before is still usable; only "no bank at all" means the file was missing and nothing was registered.
inline bool ExtraUsable(std::uintptr_t bankBefore, std::uintptr_t bankNow) {
    (void)bankBefore;
    return bankNow != 0;
}

// True when the new bank sits at the old one's address: either the heap reused it (normal) or a missing file left the old
// bank in place; the two cannot be told apart by address, so the caller logs it instead of silencing the member.
inline bool ExtraSameEntry(std::uintptr_t bankBefore, std::uintptr_t bankNow) { return bankBefore != 0 && bankNow == bankBefore; }

// exe+0x1501D0's answer: the game asks for voice/jp and for obj/<model>.a.fm with these two, without a test for the file.
constexpr bool JapaneseVoices(int language) { return language == 0 || language == 7; }

// A look's voice clips can be there in English only (Roxas and Riku outside their own worlds): better than none.
constexpr bool EnglishBank(int language, bool japaneseFileThere) { return !JapaneseVoices(language) || !japaneseFileThere; }

// The effects and sounds file of a model the game asks for. The other languages fall back to .a.us by themselves
// (exe+0x3E0160); with Japanese voices a missing one takes the game down.
constexpr const char* EffectsExtension(int language) { return JapaneseVoices(language) ? ".a.fm" : ".a.us"; }

// The room loader's three cache banks: each one is drained, not only the last.
inline bool DrainAfterCacheBank(std::uint32_t object) {
    const std::uint32_t o = object & 0xFFFFFFF;
    return o >= 0x236 && o <= 0x238;
}

}  // namespace kh2coop::bank_load
