// rr/small-fixes (6): heap_grow.cpp TryMove holds every other game thread while it patches the heap. A fault between the
// pause and the resume (an unreadable address in the checks, a failed write) left every other game thread suspended for
// good: the caller's __except only reports. RunHeld runs the resume in a __finally, so it happens on every path: a normal
// end, a refused pause (threads already held are let go) and an exception. Tested by tools/test_small_fixes_rules.cpp.
// MSVC structured exceptions; no C++ object with a destructor may live in this function.
#pragma once

namespace kh2coop::held_run {

struct HeldCalls {
    bool (*pause)(void* ctx);  // false = the threads could not all be held (the work does not run)
    void (*work)(void* ctx);
    void (*resume)(void* ctx);  // must be safe to call after a refused or partial pause, and more than once
    void* ctx;
};

inline bool RunHeld(const HeldCalls& calls) {
    bool held = false;
    __try {
        held = calls.pause(calls.ctx);
        if (held) calls.work(calls.ctx);
    } __finally {
        calls.resume(calls.ctx);
    }
    return held;
}

}  // namespace kh2coop::held_run
