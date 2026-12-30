// The game's screen size list must not call itself forever on a screen that lists no display modes (display_modes.hpp).
#include "display_modes.hpp"

#include <windows.h>

#include <cstdint>

#include "common.hpp"
#include "hook_engine.hpp"

namespace kh2coop {
namespace {

// int ListScreenModes(graphics, float* out, int max, char only16x9): the window is [graphics+0x3F0]; the retry with
// every size is the call at exe+0x11CB72 (only16x9 = 0), after which the game counts one entry written (exe+0x11CB77
// MOV EDI,1) without looking.
constexpr std::uintptr_t kListModes = 0x11C970;
constexpr std::uint8_t kListModesBytes[] = {0x40, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55,
                                            0x41, 0x56, 0x41, 0x57, 0x48, 0x8D, 0x6C, 0x24, 0xA0};
constexpr std::uintptr_t kWindowField = 0x3F0;

using ListModesFn = int(__fastcall*)(void* graphics, float* out, int max, char only16x9);
ListModesFn g_realListModes = nullptr;

// Set while the game's every-size try runs on this thread: a call for every size inside it is that try's own retry.
thread_local bool t_everySizeTry = false;

struct EverySizeTry {
    bool owner;
    explicit EverySizeTry(bool start) : owner(start) {
        if (owner) t_everySizeTry = true;
    }
    ~EverySizeTry() {
        if (owner) t_everySizeTry = false;
    }
};

// The size the screen under the game's window shows now: its current mode, else the monitor's rectangle, else the
// primary screen's size.
void CurrentScreenSize(void* graphics, int& width, int& height, char* device, unsigned deviceSize) {
    width = height = 0;
    if (deviceSize) device[0] = '\0';
    HWND window = nullptr;
    __try {
        window = *reinterpret_cast<HWND*>(static_cast<char*>(graphics) + kWindowField);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        window = nullptr;
    }
    MONITORINFOEXA info = {};
    info.cbSize = sizeof(info);
    if (GetMonitorInfoA(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &info)) {
        strncpy_s(device, deviceSize, info.szDevice, _TRUNCATE);
        DEVMODEA mode = {};
        mode.dmSize = sizeof(mode);
        if (EnumDisplaySettingsA(info.szDevice, ENUM_CURRENT_SETTINGS, &mode) && mode.dmPelsWidth && mode.dmPelsHeight) {
            width = static_cast<int>(mode.dmPelsWidth);
            height = static_cast<int>(mode.dmPelsHeight);
            return;
        }
        width = info.rcMonitor.right - info.rcMonitor.left;
        height = info.rcMonitor.bottom - info.rcMonitor.top;
    }
    if (width <= 0 || height <= 0) {
        width = GetSystemMetrics(SM_CXSCREEN);
        height = GetSystemMetrics(SM_CYSCREEN);
    }
    if (width <= 0 || height <= 0) {
        width = 1920;
        height = 1080;
    }
}

int __fastcall HookListModes(void* graphics, float* out, int max, char only16x9) {
    if (only16x9 || !t_everySizeTry) {
        const EverySizeTry scope(!only16x9);
        return g_realListModes(graphics, out, max, only16x9);
    }
    // The every-size try found no mode of 800x600 or more and asks again (it would forever).
    int width = 0, height = 0;
    char device[32];
    CurrentScreenSize(graphics, width, height, device, sizeof(device));
    if (max > 0 && out) {
        out[0] = static_cast<float>(width);
        out[1] = static_cast<float>(height);
    }
    static LONG s_told = 0;
    if (InterlockedExchange(&s_told, 1) == 0)
        LogLine("screen modes: Windows lists no display mode of 800x600 or more for %s (a virtual display, e.g. Parsec's "
                "after its client left?): the game would ask again until its stack ran out; it gets the screen's "
                "current size %dx%d instead",
            device[0] ? device : "the game's screen", width, height);
    return max > 0 ? 1 : 0;
}

// Test only (KH2COOP_TEST_NO_SCREEN_MODES=1): Windows' mode list is empty, the current mode still reads (as with a
// Parsec virtual display).
using EnumModesFn = BOOL(WINAPI*)(LPCSTR device, DWORD modeNum, DEVMODEA* mode);
EnumModesFn g_realEnumModes = nullptr;

BOOL WINAPI TestEnumModes(LPCSTR device, DWORD modeNum, DEVMODEA* mode) {
    if (modeNum == ENUM_CURRENT_SETTINGS || modeNum == ENUM_REGISTRY_SETTINGS)
        return g_realEnumModes(device, modeNum, mode);
    return FALSE;
}

}  // namespace

void DisplayModesInit() {
    if (SettingInt("KH2COOP_SCREEN_MODES_GUARD", 1) != 1) {
        LogLine("screen modes: guard off (SCREEN_MODES_GUARD=0): a screen that lists no display mode crashes the game "
                "at start");
    } else {
        InstallHookAlways(kListModes, kListModesBytes, sizeof(kListModesBytes), reinterpret_cast<void*>(&HookListModes),
            reinterpret_cast<void**>(&g_realListModes),
            "screen size list (a screen that lists no display mode gets its current size)");
    }
    if (SettingInt("KH2COOP_TEST_NO_SCREEN_MODES", 0) == 1) {
        void* site = nullptr;
        hook::Init();  // AlreadyInitialized when the guard's hook (or another) brought it up
        const bool ok = hook::CreateApi(L"user32.dll", "EnumDisplaySettingsA", reinterpret_cast<void*>(&TestEnumModes),
                            reinterpret_cast<void**>(&g_realEnumModes), &site) == hook::Status::Ok &&
                        hook::Enable(site) == hook::Status::Ok;
        LogLine("screen modes: TEST: Windows' display mode list is empty for this game (TEST_NO_SCREEN_MODES=1): %s",
            ok ? "on" : "FAILED");
    }
}

}  // namespace kh2coop
