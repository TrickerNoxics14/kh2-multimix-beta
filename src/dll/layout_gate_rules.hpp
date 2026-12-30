// A let-go that lays out and an ask that lays out again in the same tick (pure rules, no game). ClearLookSlot starts a
// layout (exe+0x39D460) and closes the mod-load gate for 250 ms; if the look ask that called it then starts its own
// layout in the same step without reading the gate again, the second layout faults at exe+0x1E0D90.
#pragma once
#include <cstdint>

namespace kh2coop::layout_gate {

// A: the ask waits when a layout already ran in this step (the let-go's, or a stand-in taken away first) and the mod-load
// gate (250 ms gap + quiet loader) is not open again. A step with no layout never waits here: the gate was read before it.
inline bool AskMustWait(bool enabled, unsigned layoutsThisStep, bool gateOpenNow) {
    return enabled && layoutsThisStep > 0 && !gateOpenNow;
}
// B: a let-go of a slot whose table entry holds no list entry, keeps nothing and frees nothing has nothing to repack: no layout
// (the ask's own layout repacks). Any entry, kept or freed file keeps the layout.
inline bool LetGoNeedsLayout(bool enabled, unsigned slotEntries, unsigned kept, unsigned released) {
    return !(enabled && slotEntries == 0 && kept == 0 && released == 0);
}
// C: a look ask that faulted (caught) is tried again later, at most twice per object and never in the same tick.
constexpr unsigned kMaxExceptionRetries = 2;
constexpr std::uint64_t kExceptionRetryMinMs = 1000;
inline bool ExceptionMayRetry(bool enabled, unsigned triesSoFar) { return enabled && triesSoFar < kMaxExceptionRetries; }
inline std::uint64_t ExceptionRetryAt(std::uint64_t now) { return now + kExceptionRetryMinMs; }

// D: the depth counter that says "a layout of ours is running" must come back to 0 when the layout faults. The build uses /EHsc, so
// a caught access violation does not unwind C++ scopes and a plain ++/-- pair leaks (every game-started layout after it would be
// taken for ours). __try/__finally runs on the SEH unwind of the catching __except.
template <typename Body>
void CountedCall(int& depth, Body&& body) {
    ++depth;
    __try {
        body();
    } __finally {
        --depth;
    }
}

}  // namespace kh2coop::layout_gate
