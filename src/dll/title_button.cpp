// The ONLINE button on the title screen: see title_button.hpp.

#include "title_button.hpp"

#include <windows.h>

#include <algorithm>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "common.hpp"
#include "party_save.hpp"
#include "title_layout.hpp"

namespace kh2coop {
namespace {

constexpr std::uintptr_t kLayoutLoad = 0x2EC3B0;  // Tz::Layout load(layout, id, LAYD, IMGZ, animation group, flag)
constexpr std::uint8_t kLayoutLoadBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C,
                                             0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57};
constexpr std::uintptr_t kInputStructPtr = 0x79CF00;  // game input: raw pad records of 0x44 bytes from +0x18
constexpr std::uint16_t kTriangle = 0x1000;           // raw pad bit of Triangle (Y on an Xbox pad)
constexpr int kRawSlots = 8;
constexpr int kKey = 'O';

using PFN_LayoutLoad = void(__fastcall*)(void*, std::uint64_t, const std::uint8_t*, void*, int, int);
PFN_LayoutLoad g_real = nullptr;
bool g_hooked = false, g_shown = false;

// The patched layouts we handed out. A layout lives as long as the title screen and the game keeps a pointer into our copy,
// so a copy is never freed (about 80 KB per title visit). Keyed by where the game loaded the file and a hash of its start
// (the game may reuse the address for another file). Layouts that are not the title's are not remembered: the builder turns
// them down in a few reads.
struct Cached {
    const std::uint8_t* source = nullptr;
    std::uint64_t hash = 0;
    std::unique_ptr<std::vector<std::uint8_t>> patched;
};
std::vector<Cached> g_cache;

// How many bytes from `p` can be read (committed, readable memory), at most `cap`.
std::size_t ReadableBytes(const void* p, std::size_t cap) {
    std::size_t total = 0;
    const auto* cur = static_cast<const std::uint8_t*>(p);
    while (total < cap) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (!VirtualQuery(cur, &mbi, sizeof(mbi))) break;
        constexpr DWORD readable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                                   PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
        if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)) || !(mbi.Protect & readable)) break;
        const auto* end = static_cast<const std::uint8_t*>(mbi.BaseAddress) + mbi.RegionSize;
        total += static_cast<std::size_t>(end - cur);
        cur = end;
    }
    return std::min(total, cap);
}

std::uint64_t Fnv(const std::uint8_t* p, std::size_t n) {
    std::uint64_t h = 1469598103934665603ull;
    for (std::size_t i = 0; i < n; ++i) h = (h ^ p[i]) * 1099511628211ull;
    return h;
}

const std::uint8_t* PatchedLayout(const std::uint8_t* layd) {
    const std::size_t available = ReadableBytes(layd, 1u << 20);
    if (available < 32) return nullptr;
    const std::uint64_t hash = Fnv(layd, std::min<std::size_t>(available, 0xC00));  // the header and the L1 / L2 tables
    for (const Cached& c : g_cache)
        if (c.source == layd && c.hash == hash) return c.patched->data();
    OnlineButtonArt art;
    std::vector<std::uint8_t> built;
    std::string why;
    if (!BuildTitleLayoutWithButton(layd, available, art, built, why)) {
        static int logged = 0;
        const bool quiet = why == "not a LAYD" || why == "not the title's layout (counts)" || why == "not the title's layout (tables)" ||
                           why == "no GAME SETTINGS entry";
        if (!quiet && logged++ < 6) LogLine("title button: the layout at %p is left as it is: %s", static_cast<const void*>(layd), why.c_str());
        return nullptr;
    }
    Cached entry;
    entry.source = layd;
    entry.hash = hash;
    entry.patched = std::make_unique<std::vector<std::uint8_t>>(std::move(built));
    LogLine("title button: the title layout at %p got the ONLINE button (%zu bytes now)", static_cast<const void*>(layd), entry.patched->size());
    g_shown = true;
    g_cache.push_back(std::move(entry));
    return g_cache.back().patched->data();
}

// The button shows whenever the online party can work here: with a role (from a launcher) it opens the party's lobby,
// with none (KH2 started on its own) the Online menu that hosts or joins.
void __fastcall HookLayoutLoad(void* layout, std::uint64_t id, const std::uint8_t* layd, void* imgz, int anim, int flag) {
    if (layd && PartySaveArmed()) {
        const std::uint8_t* patched = PatchedLayout(layd);
        if (patched) layd = patched;
    }
    g_real(layout, id, layd, imgz, anim, flag);
}

std::uint16_t RawPadButtons() {
    const auto input = *reinterpret_cast<const volatile std::uintptr_t*>(GameBase() + kInputStructPtr);
    if (!input) return 0;
    std::uint16_t buttons = 0;
    for (int i = 0; i < kRawSlots; ++i) buttons |= *reinterpret_cast<const volatile std::uint16_t*>(input + 0x18 + i * 0x44);
    return buttons;
}

}  // namespace

void TitleButtonInit() {
    if (!PartySaveArmed()) {
        LogLine("title button: off (no online party here)");
        return;
    }
    g_hooked = InstallHookAlways(kLayoutLoad, kLayoutLoadBytes, sizeof(kLayoutLoadBytes), reinterpret_cast<void*>(HookLayoutLoad),
                                  reinterpret_cast<void**>(&g_real), "title button: layout loader");
    LogLine("title button: %s", g_hooked ? "on (the title layout gets an ONLINE button beside GAME SETTINGS)" : "OFF (hook failed)");
}

bool TitleButtonShown() { return g_hooked && g_shown; }
std::uint16_t TitleRawPad() { return RawPadButtons(); }

bool TitleButtonPressed() {
    if (!TitleButtonShown()) return false;
    static bool padDown = false, keyDown = false;
    const bool pad = (RawPadButtons() & kTriangle) != 0;
    bool key = false;
    if ((GetAsyncKeyState(kKey) & 0x8000) != 0) {
        DWORD pid = 0;
        void* front = TrueForegroundWindow();
        if (front) GetWindowThreadProcessId(static_cast<HWND>(front), &pid);
        key = pid == GetCurrentProcessId();
    }
    const bool pressed = (pad && !padDown) || (key && !keyDown);
    padDown = pad;
    keyDown = key;
    return pressed;
}

}  // namespace kh2coop
