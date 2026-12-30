// A friend's spawn of a host enemy can wait for a file a stuck Limit object holds (the game's own wait, correct while the
// file is in use) and then never goes out. These pure rules only name the holder and decide when the wait is reported. They
// never release a file: the Limit object keeps raw pointers into its BAR (3D9130 runs 3CE260 on its +0x58 sub-object every
// frame), so a release would let the next layout move the file under them and crash.
#pragma once
#include <cstdint>

namespace kh2coop::spawn_hold {

constexpr std::uint64_t kFirstDiagMs = 30000;
constexpr std::uint64_t kRepeatDiagMs = 30000;

enum class Holder : unsigned { Unknown = 0, LimitObject, OurSummon, OurDriveForm };

struct Facts {
    std::uint64_t filePlace = 0;         // the blocking file's data place (entry +0x58)
    std::uint64_t limitObject = 0;       // exe+0x2A24CC0
    std::uint64_t limitHandlePlace = 0;  // decode(limit+4): the file place the Limit object holds
    std::uint32_t summonState = 0;       // exe+0x2A24EDC
    std::uint8_t form = 0;               // exe+0x9ACDD4
};

inline Holder ClassifyHolder(const Facts& f) {
    if (f.limitObject != 0 && f.filePlace != 0 && f.filePlace == f.limitHandlePlace) return Holder::LimitObject;
    if (f.summonState != 0) return Holder::OurSummon;
    if (f.form != 0) return Holder::OurDriveForm;
    return Holder::Unknown;
}

inline const char* HolderName(Holder h) {
    switch (h) {
        case Holder::LimitObject: return "the game's Limit object";
        case Holder::OurSummon: return "our summon (state is not 0; probable)";
        case Holder::OurDriveForm: return "our Drive Form (form is not 0; probable)";
        default: return "unknown";
    }
}

// A hold line after 30 s of waiting, then every 30 s (lastDiagMs = hold age at the last line, 0 = none yet).
inline bool DiagDue(std::uint64_t heldMs, std::uint64_t lastDiagMs) {
    if (lastDiagMs == 0) return heldMs >= kFirstDiagMs;
    return heldMs >= lastDiagMs && heldMs - lastDiagMs >= kRepeatDiagMs;
}

// Once per held object: the holder is a Limit object whose end flag has outlived the grace (limit_run Verdict::Outlived) and
// the wait passed 30 s. Counted and logged; the file is NOT released.
inline bool StaleLimitNoteDue(Holder holder, bool endOutlived, std::uint64_t heldMs, bool alreadyNoted) {
    return !alreadyNoted && holder == Holder::LimitObject && endOutlived && heldMs >= kFirstDiagMs;
}

}  // namespace kh2coop::spawn_hold
