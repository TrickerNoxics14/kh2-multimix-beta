// rr/small-fixes (5): controller_names.cpp. The HID product string is converted into a 64-byte buffer that is then printed
// with %s: WideCharToMultiByte leaves it unterminated when the name fills it. And the SetupAPI walk behind it ran on the game
// thread every refresh for every connected pad; the answer only depends on (vendor, product), so it is kept. A miss is kept
// only for kMissRetryMs (the HID device can come up a moment after XInput's slot). Tested by
// tools/test_small_fixes_rules.cpp.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>

namespace kh2coop::controller_names_rules {

constexpr std::uint64_t kMissRetryMs = 30000;
constexpr std::size_t kNameCap = 64;

inline void TerminateName(char* out, std::size_t size) {
    if (out && size) out[size - 1] = 0;
}

struct ProductCache {
    struct Entry {
        bool used = false;
        std::uint16_t vendor = 0, product = 0;
        std::uint64_t expiresAt = 0;  // 0 = never (a name was found)
        char name[kNameCap] = {};
    };
    static constexpr unsigned kEntries = 8;
    Entry entry[kEntries];
    unsigned next = 0;
};

// out receives the product name ("" = none). fetch(char* out, size) does the slow lookup and may leave out unterminated.
template <class Fetch>
bool LookupProduct(ProductCache& cache, std::uint16_t vendor, std::uint16_t product, std::uint64_t nowMs, char* out,
                   std::size_t size, Fetch&& fetch) {
    if (!out || !size) return false;
    for (ProductCache::Entry& e : cache.entry) {
        if (!e.used || e.vendor != vendor || e.product != product) continue;
        if (e.expiresAt && nowMs >= e.expiresAt) {
            e.used = false;  // a stale miss: ask again
            break;
        }
        std::snprintf(out, size, "%s", e.name);
        return e.name[0] != 0;
    }
    char found[kNameCap] = {};
    fetch(found, sizeof(found));
    TerminateName(found, sizeof(found));
    ProductCache::Entry& slot = cache.entry[cache.next++ % ProductCache::kEntries];
    slot.used = true;
    slot.vendor = vendor;
    slot.product = product;
    slot.expiresAt = found[0] ? 0 : nowMs + kMissRetryMs;
    std::memcpy(slot.name, found, sizeof(found));
    std::snprintf(out, size, "%s", found);
    return found[0] != 0;
}

}  // namespace kh2coop::controller_names_rules
