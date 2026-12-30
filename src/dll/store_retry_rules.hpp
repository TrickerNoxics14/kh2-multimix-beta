// rr/small-fixes (2): coop_save.cpp EnsureCoopStore allocates a 0x178-byte store before it knows the file can be read, and a
// failed open deliberately leaks that store (freeing it is not safe). Asked again (every time the menu wants LOAD (CO-OP))
// it leaked another one each time. The failure is remembered with the file's stamp and the Steam store it was tried
// against; nothing is allocated again until one of them changes. Tested by tools/test_small_fixes_rules.cpp.
#pragma once
#include <cstdint>

namespace kh2coop::store_retry {

struct FileStamp {
    std::uint64_t size = 0, mtime = 0;
    bool valid = false;  // the file exists
};

struct FailMemo {
    bool failed = false;
    FileStamp stamp;
    std::uintptr_t steam = 0;
};

constexpr bool SameStamp(const FileStamp& a, const FileStamp& b) {
    return a.valid && b.valid && a.size == b.size && a.mtime == b.mtime;
}

// May the store be built again? Yes unless the same file (and Steam store) already failed.
constexpr bool MayRetry(const FailMemo& m, const FileStamp& now, std::uintptr_t steam) {
    return !m.failed || m.steam != steam || !SameStamp(m.stamp, now);
}

inline void Remember(FailMemo& m, const FileStamp& now, std::uintptr_t steam) {
    m.failed = true;
    m.stamp = now;
    m.steam = steam;
}

inline void Forget(FailMemo& m) { m = FailMemo{}; }

}  // namespace kh2coop::store_retry
