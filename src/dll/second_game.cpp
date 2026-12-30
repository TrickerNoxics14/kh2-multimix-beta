// A second game on this PC (second_game.hpp): the gateway starts the guest, splits the controllers and the screen, and
// watches it; the guest places itself, silences itself (only the first game on a PC plays sound) and closes itself
// when the gateway is gone.
#include "second_game.hpp"

#include <windows.h>
#include <xinput.h>
#include <mmdeviceapi.h>
#include <audioclient.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <map>
#include <string>
#include <vector>

#include "avatar_link.hpp"
#include "common.hpp"
#include "party_save.hpp"
#include "party_link.hpp"
#include "session_cap_rules.hpp"

#pragma comment(lib, "ole32.lib")

namespace kh2coop {

bool SecondGameIsGuest() {
    static const bool guest = [] {
        char text[8] = {};
        return GetEnvironmentVariableA("KH2COOP_GUEST", text, sizeof(text)) > 0 && std::atoi(text) == 1;
    }();
    return guest;
}

namespace {

constexpr unsigned long long kMinCommit = 2500ull * 1024 * 1024;  // free commit a second game needs (about 1.55 GB each, plus slack)
constexpr ULONGLONG kJoinTimeoutMs = 180000;
constexpr ULONGLONG kKillAfterMs = 3000;
constexpr const wchar_t kSteamAppId[] = L"2552430";

// ---- Gateway state (game thread; the exit flag is set by the watcher thread) ----
SecondGameState g_state = SecondGameState::kIdle;
char g_note[112] = {};
HANDLE g_process = nullptr;
DWORD g_pid = 0;
ULONGLONG g_startedAt = 0;
std::atomic<bool> g_exited{false};
std::atomic<unsigned long> g_exitCode{0};
std::atomic<unsigned> g_generation{0};
std::atomic<bool> g_closing{false};

bool g_hasWatcher = false;   // a watcher thread waits for the guest's exit (else GatewayFrame polls it)
bool g_seatChanged = false;  // game 1 was re-seated (InputAssignSeat): give it back when the guest is gone
bool g_game1Moved = false;   // game 1's window was put in the left half
HWND g_game1Window = nullptr;
RECT g_game1Before = {};     // where it was (outer rect, screen coordinates)
RECT g_game1Placed = {};     // where we put it
bool g_game1WasZoomed = false;

// ---- Text helpers ----
void SetNote(const char* text) {
    std::snprintf(g_note, sizeof(g_note), "%s", text ? text : "");
}

bool Refuse(char* why, std::size_t size, const char* text) {
    if (why && size) std::snprintf(why, size, "%s", text);
    return false;
}

std::wstring Wide(const char* text) {
    if (!text || !text[0]) return std::wstring();
    const int need = MultiByteToWideChar(CP_UTF8, 0, text, -1, nullptr, 0);
    if (need <= 1) return std::wstring();
    std::wstring out(static_cast<std::size_t>(need), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text, -1, &out[0], need);
    out.resize(static_cast<std::size_t>(need) - 1);
    return out;
}

// ---- Per-monitor DPI: window rects are physical pixels whatever the scaling ----
struct DpiScope {
    using SetCtx = HANDLE(WINAPI*)(HANDLE);
    SetCtx set = nullptr;
    HANDLE previous = nullptr;
    DpiScope() {
        set = reinterpret_cast<SetCtx>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "SetThreadDpiAwarenessContext"));
        if (set) previous = set(reinterpret_cast<HANDLE>(static_cast<std::intptr_t>(-4)));  // PER_MONITOR_AWARE_V2
    }
    ~DpiScope() {
        if (set && previous) set(previous);
    }
};

UINT MonitorDpi(HMONITOR monitor) {
    using Fn = HRESULT(WINAPI*)(HMONITOR, int, UINT*, UINT*);
    static Fn fn = [] {
        HMODULE shcore = LoadLibraryW(L"shcore.dll");
        return shcore ? reinterpret_cast<Fn>(GetProcAddress(shcore, "GetDpiForMonitor")) : nullptr;
    }();
    UINT x = 96, y = 96;
    if (fn && monitor && SUCCEEDED(fn(monitor, 0 /*MDT_EFFECTIVE_DPI*/, &x, &y)) && x) return x;
    return 96;
}

// The frame around a client area of the given style, in physical pixels at `dpi`.
void FrameExtras(DWORD style, DWORD exStyle, UINT dpi, int& frameW, int& frameH) {
    using Fn = BOOL(WINAPI*)(LPRECT, DWORD, BOOL, DWORD, UINT);
    static const Fn adjust = reinterpret_cast<Fn>(GetProcAddress(GetModuleHandleW(L"user32.dll"), "AdjustWindowRectExForDpi"));
    RECT r = {0, 0, 0, 0};
    if (!(adjust && adjust(&r, style, FALSE, exStyle, dpi))) {
        r = {0, 0, 0, 0};
        AdjustWindowRectEx(&r, style, FALSE, exStyle);
    }
    frameW = r.right - r.left;
    frameH = r.bottom - r.top;
}

struct Monitor {
    HMONITOR handle = nullptr;
    RECT full = {}, work = {};
    bool primary = false;
};

// Primary first, then left to right.
std::vector<Monitor> Monitors() {
    std::vector<Monitor> list;
    EnumDisplayMonitors(
        nullptr, nullptr,
        [](HMONITOR handle, HDC, LPRECT, LPARAM data) -> BOOL {
            MONITORINFO info{};
            info.cbSize = sizeof(info);
            if (!GetMonitorInfoW(handle, &info)) return TRUE;
            Monitor m;
            m.handle = handle;
            m.full = info.rcMonitor;
            m.work = info.rcWork;
            m.primary = (info.dwFlags & MONITORINFOF_PRIMARY) != 0;
            reinterpret_cast<std::vector<Monitor>*>(data)->push_back(m);
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&list));
    std::sort(list.begin(), list.end(), [](const Monitor& a, const Monitor& b) {
        if (a.primary != b.primary) return a.primary;
        return a.full.left < b.full.left;
    });
    return list;
}

// The biggest 16:9 client area that fits `area` with a window frame of (frameW, frameH): its outer rect, centred.
bool Fit(const RECT& area, int frameW, int frameH, int& clientW, int& clientH, RECT& outer) {
    const int availW = area.right - area.left - frameW;
    const int availH = area.bottom - area.top - frameH;
    int w = std::min(availW, availH * 16 / 9);
    w = w / 16 * 16;
    if (w < 320) return false;
    clientW = w;
    clientH = w / 16 * 9;
    const int outerW = clientW + frameW, outerH = clientH + frameH;
    const int x = area.left + (area.right - area.left - outerW) / 2;
    const int y = area.top + (area.bottom - area.top - outerH) / 2;
    outer = {x, y, x + outerW, y + outerH};
    return true;
}

struct Layout {
    int clientW = 0, clientH = 0;
    RECT guest = {};
    bool moveGame1 = false;
    RECT game1 = {};
    const char* how = "";
};

// Where the guest goes and whether game 1 moves over (all in physical pixels). False: no usable screen.
bool ComputeLayout(Layout& out) {
    DpiScope dpiScope;
    const std::vector<Monitor> monitors = Monitors();
    if (monitors.empty()) return false;
    const HWND game1 = static_cast<HWND>(GameWindow());
    const HMONITOR game1Monitor = game1 ? MonitorFromWindow(game1, MONITOR_DEFAULTTONEAREST) : monitors[0].handle;
    const LONG_PTR game1Style = game1 ? GetWindowLongPtrW(game1, GWL_STYLE) : 0;
    const bool game1Windowed = game1 && (game1Style & WS_CAPTION) == WS_CAPTION;
    // The guest's own frame: game 1's when it has one, else a plain overlapped window.
    const DWORD style = game1Windowed ? static_cast<DWORD>(game1Style) : static_cast<DWORD>(WS_OVERLAPPEDWINDOW);
    const DWORD exStyle = game1Windowed ? static_cast<DWORD>(GetWindowLongPtrW(game1, GWL_EXSTYLE)) : 0;

    if (monitors.size() >= 2) {
        const Monitor* other = nullptr;
        for (const Monitor& m : monitors) {
            if (m.handle != game1Monitor) {
                other = &m;
                break;
            }
        }
        if (!other) other = &monitors[1];
        int fw = 0, fh = 0;
        FrameExtras(style, exStyle & ~static_cast<DWORD>(WS_EX_TOPMOST), MonitorDpi(other->handle), fw, fh);
        if (!Fit(other->work, fw, fh, out.clientW, out.clientH, out.guest)) return false;
        out.how = "the other screen";
        return true;
    }

    const Monitor& only = monitors[0];
    const RECT work = only.work;
    const int mid = work.left + (work.right - work.left) / 2;
    const RECT leftCell = {work.left, work.top, mid, work.bottom};
    const RECT rightCell = {mid, work.top, work.right, work.bottom};
    int fw = 0, fh = 0;
    FrameExtras(style, exStyle, MonitorDpi(only.handle), fw, fh);
    int lw = 0, lh = 0;
    RECT left = {};
    if (!Fit(leftCell, fw, fh, lw, lh, left) || !Fit(rightCell, fw, fh, out.clientW, out.clientH, out.guest)) return false;
    // The game's full screen is a maximized window with no border: restored, the game makes it a normal window
    // again (display mode 0), so it can take the left half too and is maximized again afterwards.
    const bool game1Maximized = game1 && IsZoomed(game1);
    if (game1Windowed || game1Maximized) {
        out.moveGame1 = true;
        out.game1 = left;
        out.how = game1Windowed ? "this screen in halves" : "this screen in halves (the game leaves full screen meanwhile)";
    } else {
        out.how = "this screen, the game is not windowed";  // some other full screen: not touched
    }
    return true;
}

// Game 1 into the left half; its old place is kept for when the guest is gone. A maximized (full screen) game is
// restored first and moved a moment later (GatewayFrame): the game turns itself into a normal window on the restore.
ULONGLONG g_game1MoveAt = 0;
void PlaceGame1Now() {
    DpiScope dpiScope;
    const HWND hwnd = static_cast<HWND>(GameWindow());
    if (!hwnd || hwnd != g_game1Window) return;
    const RECT& r = g_game1Placed;
    // ASYNC: the game thread is not necessarily the window's thread, and a synchronous move could wait on its pump.
    SetWindowPos(hwnd, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    LogLine("second game: game 1's window placed at %ld,%ld %ldx%ld", r.left, r.top, r.right - r.left, r.bottom - r.top);
}

void MoveGame1(const Layout& layout) {
    if (!layout.moveGame1) return;
    DpiScope dpiScope;
    const HWND hwnd = static_cast<HWND>(GameWindow());
    if (!hwnd) return;
    g_game1Window = hwnd;
    GetWindowRect(hwnd, &g_game1Before);
    g_game1WasZoomed = IsZoomed(hwnd) != FALSE;
    g_game1Placed = layout.game1;
    g_game1Moved = true;
    if (g_game1WasZoomed) {
        ShowWindowAsync(hwnd, SW_RESTORE);
        g_game1MoveAt = GetTickCount64() + 1000;
        LogLine("second game: game 1 leaves full screen while the second game runs");
        return;
    }
    PlaceGame1Now();
}

// Back to where game 1 was, only if it still sits where we put it (the player may have moved it since).
void RestoreGame1Window() {
    if (!g_game1Moved) return;
    g_game1Moved = false;
    DpiScope dpiScope;
    const HWND hwnd = static_cast<HWND>(GameWindow());
    if (!hwnd || hwnd != g_game1Window) return;
    RECT now = {};
    if (!GetWindowRect(hwnd, &now)) return;
    constexpr LONG kSlack = 8;
    const bool sameSpot = std::labs(now.left - g_game1Placed.left) <= kSlack && std::labs(now.top - g_game1Placed.top) <= kSlack &&
                          std::labs(now.right - g_game1Placed.right) <= kSlack &&
                          std::labs(now.bottom - g_game1Placed.bottom) <= kSlack;
    if (!sameSpot) {
        LogLine("second game: game 1's window was moved by the player: left where it is");
        return;
    }
    g_game1MoveAt = 0;
    if (g_game1WasZoomed) {
        ShowWindowAsync(hwnd, SW_MAXIMIZE);  // full screen again
        LogLine("second game: game 1 back to full screen");
        return;
    }
    const RECT& b = g_game1Before;
    SetWindowPos(hwnd, nullptr, b.left, b.top, b.right - b.left, b.bottom - b.top,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    LogLine("second game: game 1's window back where it was");
}

// ---- Controllers ----
struct PadScan {
    unsigned connected = 0;  // bit n = XInput slot n answers
    unsigned pressed = 0;    // of those, a button or trigger is down now
};

// The DLL's own XInputGetState (its import), not the one the game got through the IAT swap: every slot is seen.
PadScan ScanPads() {
    PadScan scan;
    for (DWORD slot = 0; slot < XUSER_MAX_COUNT; ++slot) {
        XINPUT_STATE state{};
        if (PadRead(slot, &state) != ERROR_SUCCESS) continue;
        scan.connected |= 1u << slot;
        const XINPUT_GAMEPAD& g = state.Gamepad;
        if (g.wButtons != 0 || g.bLeftTrigger > 30 || g.bRightTrigger > 30) scan.pressed |= 1u << slot;
    }
    return scan;
}

int LowestSlot(unsigned mask) {
    for (int slot = 0; slot < static_cast<int>(XUSER_MAX_COUNT); ++slot) {
        if (mask & (1u << slot)) return slot;
    }
    return -1;
}

bool BenchOverridesInput() {
    wchar_t text[8];
    return GetEnvironmentVariableW(L"KH2COOP_CHILD_VPAD", text, 8) > 0 || GetEnvironmentVariableW(L"KH2COOP_CHILD_PAD", text, 8) > 0;
}

struct Seats {
    int guest = -2;  // 0-3 = XInput slot, -2 = keyboard
    int game1 = -1;  // InputAssignSeat value: -1 = leave game 1 alone, 0-3 = that slot, -2 = keyboard
};

// Who plays what. Game 1's pad = the connected slots with a button down right now (the player just pressed the menu row
// with it); Steam Input can show one physical pad on two slots, so those slots are one group and game 1 keeps the
// lowest. The guest gets the lowest slot outside that group, or the keyboard when there is none.
bool ChooseSeats(Seats& seats, const char*& why) {
    const PadScan scan = ScanPads();
    const bool bench = BenchOverridesInput();  // a test run drives the guest with CHILD_VPAD / CHILD_PAD, no real pad needed
    LogLine("second game: pads connected mask 0x%X, buttons down mask 0x%X%s", scan.connected, scan.pressed,
        bench ? " (bench: the guest's input comes from CHILD_ keys)" : "");
    if (scan.pressed) {
        seats.game1 = LowestSlot(scan.pressed);
        const unsigned others = scan.connected & ~scan.pressed;
        seats.guest = others ? LowestSlot(others) : -2;
    } else if (scan.connected) {
        seats.game1 = -2;  // the row was confirmed with the keyboard: game 1 keeps the keyboard, the guest gets a pad
        seats.guest = LowestSlot(scan.connected);
    } else if (bench) {
        seats.game1 = -1;
        seats.guest = -2;
    } else {
        why = "Two players need a controller each or one controller and the keyboard.";
        return false;
    }
    if (bench) seats.game1 = -1;  // a test run's game 1 keeps its own virtual pad
    return true;
}

// ---- The guest's environment ----
const char* const kIdentityKeys[] = {"ROLE",   "PEER",         "LISTEN",   "BIND",        "PLAYERS",     "PLAYER_ID",
                                     "PAD",     "PAD_ONLY", "XINPUT_ONLY", "BACKGROUND",
                                     "VPAD",   "VPAD_FALLBACK", "CHARACTER", "COOP_SAVE_DIR", "SANDBOX_DIR", "SAVE_GUARD",
                                     "DISPLAY_MODE", "WINDOW_SIZE", "WINDOW_RECT", "NET_SIM",
                                     "STEAM_ID", "LOCAL_IP", "DIAG_HUD", "PROFILE_DIR", "SOUND", "PEER_CHARACTER"};

}  // namespace

bool SecondGameIdentityKey(const char* key) {
    if (!key) return false;
    for (const char* k : kIdentityKeys)
        if (_stricmp(k, key) == 0) return true;
    return _strnicmp(key, "GUEST", 5) == 0 || _strnicmp(key, "CHILD_", 6) == 0 || _strnicmp(key, "TEST_", 5) == 0;
}

namespace {

bool IsIdentityKey(const std::wstring& upperKey) {
    // GUEST* (the marker, its parent, its name, a test run's GUEST_VPAD), CHILD_* (test overrides, applied last) and
    // TEST_* (test hooks) never carry over; the other KH2COOP_ feature flags must stay identical in both games.
    if (upperKey.rfind(L"GUEST", 0) == 0 || upperKey.rfind(L"CHILD_", 0) == 0 || upperKey.rfind(L"TEST_", 0) == 0) return true;
    for (const char* key : kIdentityKeys) {
        if (upperKey == Wide(key)) return true;
    }
    return false;
}

struct EnvOrder {
    // "=C:" style entries first, then by upper-case name (what CreateProcess asks for).
    bool operator()(const std::wstring& a, const std::wstring& b) const {
        const bool ae = !a.empty() && a[0] == L'=', be = !b.empty() && b[0] == L'=';
        if (ae != be) return ae;
        return a < b;
    }
};
using EnvMap = std::map<std::wstring, std::wstring, EnvOrder>;  // upper-case name -> "Name=Value"

std::wstring Upper(std::wstring text) {
    if (!text.empty()) CharUpperBuffW(&text[0], static_cast<DWORD>(text.size()));
    return text;
}

void SetEnv(EnvMap& env, const std::wstring& name, const std::wstring& value) {
    env[Upper(name)] = name + L"=" + value;
}

void SetEnvInt(EnvMap& env, const wchar_t* name, int value) {
    SetEnv(env, name, std::to_wstring(value));
}

// The guest's name: ours cut to ten characters (not bytes) + " 2"; none while ours is unknown (the guest is then
// "Player N" by its own place, as every unnamed member).
std::wstring GuestName() {
    const char* own = PartySaveOwnName();
    std::string cut;
    int chars = 0;
    for (const char* p = own ? own : ""; *p; ++p) {
        if ((static_cast<unsigned char>(*p) & 0xC0) != 0x80 && ++chars > 10) break;
        cut += *p;
    }
    return cut.empty() ? std::wstring() : Wide(cut.c_str()) + L" 2";
}

bool EnsureDirectory(const std::wstring& path) {
    if (CreateDirectoryW(path.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS) return true;
    if (GetLastError() != ERROR_PATH_NOT_FOUND) return false;
    const std::size_t slash = path.find_last_of(L'\\');
    if (slash == std::wstring::npos || !EnsureDirectory(path.substr(0, slash))) return false;
    return CreateDirectoryW(path.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS;
}

struct Launch {
    std::wstring exe, dir, profile, saves;
    std::wstring block;  // the environment block
    int seat = -2;
    Layout layout;
};

bool BuildEnvironment(Launch& launch) {
    EnvMap env;
    struct Child { std::wstring key, value; };
    std::vector<Child> children;
    wchar_t* strings = GetEnvironmentStringsW();
    if (!strings) return false;
    for (const wchar_t* entry = strings; *entry; entry += wcslen(entry) + 1) {
        const wchar_t* eq = wcschr(entry[0] == L'=' ? entry + 1 : entry, L'=');
        if (!eq) continue;
        const std::wstring name(entry, eq);
        const std::wstring upper = Upper(name);
        if (upper.rfind(L"KH2COOP_", 0) == 0) {
            const std::wstring key = upper.substr(8);
            if (key.rfind(L"CHILD_", 0) == 0 && key.size() > 6) children.push_back({name.substr(14), std::wstring(eq + 1)});
            if (IsIdentityKey(key)) continue;
        }
        env[upper] = entry;
    }
    FreeEnvironmentStringsW(strings);

    SetEnv(env, L"SteamAppId", kSteamAppId);  // a copy started without it is sent back to Steam
    SetEnv(env, L"SteamGameId", kSteamAppId);
    SetEnvInt(env, L"KH2COOP_GUEST", 1);
    SetEnvInt(env, L"KH2COOP_GUEST_PARENT", static_cast<int>(GetCurrentProcessId()));
    SetEnv(env, L"KH2COOP_VIA", L"127.0.0.1:" + std::to_wstring(NetLinkGuestPort()));
    const std::wstring name = GuestName();
    if (!name.empty()) SetEnv(env, L"KH2COOP_GUEST_NAME", name);
    SetEnvInt(env, L"KH2COOP_PLAYERS", 2);  // the ini's PLAYERS=4 must not make the guest host a party
    SetEnvInt(env, L"KH2COOP_SAVE_GUARD", 1);  // real saves and the real display settings stay untouched
    SetEnvInt(env, L"KH2COOP_DISPLAY_MODE", 2);
    SetEnv(env, L"KH2COOP_WINDOW_SIZE", std::to_wstring(launch.layout.clientW) + L"x" + std::to_wstring(launch.layout.clientH));
    const RECT& g = launch.layout.guest;
    SetEnv(env, L"KH2COOP_WINDOW_RECT",
           std::to_wstring(g.left) + L"," + std::to_wstring(g.top) + L"," + std::to_wstring(g.right - g.left) + L"," +
               std::to_wstring(g.bottom - g.top));
    SetEnv(env, L"KH2COOP_PROFILE_DIR", launch.profile);
    SetEnv(env, L"KH2COOP_COOP_SAVE_DIR", launch.saves);
    SetEnvInt(env, L"KH2COOP_PAD", launch.seat);
    if (launch.seat >= 0) SetEnvInt(env, L"KH2COOP_XINPUT_ONLY", 1);
    // A pad seat reads its pad with the window behind (background input); the keyboard seat only takes keys while its
    // window is in front, like any game (typing in the other game or in a chat must not move it).
    SetEnvInt(env, L"KH2COOP_BACKGROUND", launch.seat >= 0 ? 1 : 0);
    SetEnvInt(env, L"KH2COOP_DIAG_HUD", 0);
    // Only the first game's sound: the guest silences its own sound buffers (GuestSilence).
    SetEnvInt(env, L"KH2COOP_SOUND", 0);
    // Last: the test overrides replace anything computed above.
    for (const Child& c : children) SetEnv(env, L"KH2COOP_" + c.key, c.value);

    launch.block.clear();
    for (const auto& item : env) {
        launch.block += item.second;
        launch.block += L'\0';
    }
    launch.block += L'\0';
    return true;
}

// ---- Process threads ----
struct WatchJob {
    HANDLE process;
    unsigned generation;
};

DWORD WINAPI WatchThread(LPVOID param) {
    const WatchJob job = *static_cast<WatchJob*>(param);
    delete static_cast<WatchJob*>(param);
    WaitForSingleObject(job.process, INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(job.process, &code);
    CloseHandle(job.process);
    if (job.generation == g_generation.load()) {
        g_exitCode = code;
        g_exited = true;
    }
    return 0;
}

struct CloseJob {
    HANDLE process;
    DWORD pid;
};

BOOL CALLBACK CloseEnum(HWND hwnd, LPARAM param) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != static_cast<DWORD>(param) || !IsWindowVisible(hwnd) || GetWindow(hwnd, GW_OWNER)) return TRUE;
    wchar_t cls[64] = L"";
    GetClassNameW(hwnd, cls, 64);
    if (wcscmp(cls, L"kh2coop_diag_panel") == 0) return TRUE;
    PostMessageW(hwnd, WM_CLOSE, 0, 0);
    return TRUE;
}

DWORD WINAPI CloseThread(LPVOID param) {
    const CloseJob job = *static_cast<CloseJob*>(param);
    delete static_cast<CloseJob*>(param);
    EnumWindows(CloseEnum, static_cast<LPARAM>(job.pid));
    if (WaitForSingleObject(job.process, static_cast<DWORD>(kKillAfterMs)) == WAIT_TIMEOUT) {
        TerminateProcess(job.process, 1);
        LogLine("second game: did not close in 3 s: ended");
    }
    CloseHandle(job.process);
    g_closing = false;
    return 0;
}

bool Running() {
    return g_process != nullptr && !g_exited.load();
}

// Game 1 gets its controller and window back.
void RestoreGame1() {
    if (g_seatChanged) {
        g_seatChanged = false;
        InputAssignSeat(-1);
        LogLine("second game: game 1's controller seat back to what this game started with");
    }
    RestoreGame1Window();
}

void Finish(SecondGameState state, const char* note) {
    g_state = state;
    SetNote(note);
    RestoreGame1();
}

void FailStart(const char* log, const char* note) {
    LogLine("second game: failed: %s", log);
    g_state = SecondGameState::kFailed;
    SetNote(note);
}

// ---- The guest's own side ----
// Sound off (KH2COOP_SOUND=0: only the first game on the PC plays): every buffer this process hands to Windows is
// marked silent (IAudioRenderClient::ReleaseBuffer with AUDCLNT_BUFFERFLAGS_SILENT; every audio path of the game ends
// there). Not the Windows mixer's mute: Windows keeps that per exe, and both games are one exe, so it could stick on
// the first game or on its next start. Nothing here is stored anywhere.
using ReleaseBufferFn = HRESULT(STDMETHODCALLTYPE*)(IAudioRenderClient*, UINT32, DWORD);
ReleaseBufferFn g_realReleaseBuffer = nullptr;
std::atomic<unsigned> g_silenced{0};

HRESULT STDMETHODCALLTYPE SilentReleaseBuffer(IAudioRenderClient* self, UINT32 frames, DWORD flags) {
    g_silenced.fetch_add(1, std::memory_order_relaxed);
    return g_realReleaseBuffer(self, frames, flags | AUDCLNT_BUFFERFLAGS_SILENT);
}

// The render client's method table is the class's (audioses.dll), shared by every render client of this process:
// one render client of our own finds it.
bool SilenceRenderClients() {
    IMMDeviceEnumerator* enumerator = nullptr;
    IMMDevice* device = nullptr;
    IAudioClient* client = nullptr;
    IAudioRenderClient* render = nullptr;
    WAVEFORMATEX* format = nullptr;
    bool done = false;
    if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                   reinterpret_cast<void**>(&enumerator))) &&
        SUCCEEDED(enumerator->GetDefaultAudioEndpoint(eRender, eConsole, &device)) &&
        SUCCEEDED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&client))) &&
        SUCCEEDED(client->GetMixFormat(&format)) &&
        SUCCEEDED(client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_NOPERSIST, 10000000, 0, format, nullptr)) &&
        SUCCEEDED(client->GetService(__uuidof(IAudioRenderClient), reinterpret_cast<void**>(&render)))) {
        void** table = *reinterpret_cast<void***>(render);
        DWORD old = 0;
        if (table[4] == reinterpret_cast<void*>(&SilentReleaseBuffer)) {
            done = true;
        } else if (VirtualProtect(&table[4], sizeof(void*), PAGE_READWRITE, &old)) {
            g_realReleaseBuffer = reinterpret_cast<ReleaseBufferFn>(table[4]);
            MemoryBarrier();
            table[4] = reinterpret_cast<void*>(&SilentReleaseBuffer);  // one aligned pointer: the swap is atomic
            VirtualProtect(&table[4], sizeof(void*), old, &old);
            done = true;
        }
    }
    if (format) CoTaskMemFree(format);
    if (render) render->Release();
    if (client) client->Release();
    if (device) device->Release();
    if (enumerator) enumerator->Release();
    return done;
}

DWORD WINAPI SilenceThread(LPVOID) {
    const HRESULT init = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    const bool done = SilenceRenderClients();
    LogLine("second game: this game's sound is %s", done ? "off (only the first game on this PC plays sound)" : "still on (the audio hook failed)");
    if (done) {
        Sleep(20000);
        LogLine("second game: %u sound buffers silenced in 20 s", g_silenced.load());
    }
    if (SUCCEEDED(init)) CoUninitialize();
    return 0;
}

bool ParseRect(const char* text, int out[4]) {
    return text && sscanf_s(text, "%d,%d,%d,%d", &out[0], &out[1], &out[2], &out[3]) == 4 && out[2] > 0 && out[3] > 0;
}

// Places the guest's window by itself from KH2COOP_WINDOW_RECT: after the game has settled into its windowed mode (it picks
// the mode a few seconds after the window shows), once, again 3 s later, then never (the player may move it).
void GuestPlaceSelf() {
    static int stage = 0;  // 0 wait for the window, 1 wait until it is steady, 2 placed once, 3 done
    static ULONGLONG seenAt = 0, placedAt = 0;
    static unsigned steady = 0;
    static RECT lastRect = {};
    static LONG_PTR lastStyle = 0;
    static int rect[4] = {};
    static bool parsed = false, haveRect = false;
    if (stage >= 3) return;
    if (!parsed) {
        parsed = true;
        char text[64];
        haveRect = SettingText("KH2COOP_WINDOW_RECT", text, sizeof(text)) && ParseRect(text, rect);
        if (!haveRect) LogLine("second game: no KH2COOP_WINDOW_RECT: this window is not placed");
    }
    if (!haveRect) {
        stage = 3;
        return;
    }
    const HWND hwnd = static_cast<HWND>(GameWindow());
    const ULONGLONG now = GetTickCount64();
    if (!hwnd) return;
    DpiScope dpiScope;
    if (stage == 0) {
        stage = 1;
        seenAt = now;
    }
    if (stage == 1) {
        RECT rc = {};
        GetWindowRect(hwnd, &rc);
        const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
        if (std::memcmp(&rc, &lastRect, sizeof(rc)) != 0 || style != lastStyle) {
            lastRect = rc;
            lastStyle = style;
            steady = 0;
        } else {
            ++steady;
        }
        const bool captioned = (style & WS_CAPTION) == WS_CAPTION;
        if (!(captioned && steady >= 60)) {
            if (now - seenAt > 15000) {
                LogLine("second game: the window has no title bar after 15 s (not windowed): left where it is");
                stage = 3;
            }
            return;
        }
    }
    if (stage == 2 && now - placedAt < 3000) return;
    if (IsZoomed(hwnd)) ShowWindowAsync(hwnd, SW_RESTORE);
    SetWindowPos(hwnd, nullptr, rect[0], rect[1], rect[2], rect[3], SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    LogLine("second game: window placed at %d,%d %dx%d%s", rect[0], rect[1], rect[2], rect[3], stage == 2 ? " (again)" : "");
    if (stage == 1) {
        stage = 2;
        placedAt = now;
    } else {
        stage = 3;
    }
}

// The gateway game is gone: nothing here can work. Close at the title (never mid-game: a player may be looking at it).
void GuestWatchParent() {
    static bool opened = false, gone = false, said = false;
    static HANDLE parent = nullptr;
    static ULONGLONG titleSince = 0;
    if (!opened) {
        opened = true;
        const DWORD pid = static_cast<DWORD>(SettingInt("KH2COOP_GUEST_PARENT", 0));
        if (!pid) {
            gone = false;
            parent = nullptr;
        } else {
            parent = OpenProcess(SYNCHRONIZE, FALSE, pid);
            // Gone only when there is no such process; no access (or any other error) means we never close by ourselves.
            gone = parent == nullptr && GetLastError() == ERROR_INVALID_PARAMETER;
            if (!parent && !gone) LogLine("second game: the first game's process can't be watched (error %lu)", GetLastError());
        }
    }
    if (!parent && !gone) return;
    if (!gone && WaitForSingleObject(parent, 0) == WAIT_OBJECT_0) gone = true;
    if (!gone) return;
    if (!said) {
        said = true;
        LogLine("second game: the first game is gone: this game closes at its title screen");
    }
    if (!GameAtTitle()) {
        titleSince = 0;
        return;
    }
    const ULONGLONG now = GetTickCount64();
    if (!titleSince) titleSince = now;
    if (now - titleSince >= 5000) {
        LogLine("second game: closing (the first game is gone)");
        LogFlush(2000);  // TerminateProcess runs no exit code; the queued lines would be lost
        TerminateProcess(GetCurrentProcess(), 0);  // not ExitProcess: DLL detach in a game with fibers can hang; the title has nothing to save
    }
}

void GuestFrame() {
    static bool started = false;
    if (!started) {
        started = true;
        if (SettingInt("KH2COOP_SOUND", 1) == 0) {
            HANDLE thread = CreateThread(nullptr, 0, SilenceThread, nullptr, 0, nullptr);
            if (thread) CloseHandle(thread);
        }
    }
    GuestPlaceSelf();
    GuestWatchParent();
}

// ---- The gateway's per-frame watch ----
// Test (KH2COOP_DEBUG=1 and KH2COOP_TEST_SPAWN_GUEST=1): the second game starts by itself once this game is in an online
// party at its title, for a PC with nobody at its controls.
void TestSpawn() {
    static const bool on = SettingInt("KH2COOP_DEBUG", 0) == 1 && SettingInt("KH2COOP_TEST_SPAWN_GUEST", 0) == 1;
    static bool done = false;
    if (!on || done || g_state != SecondGameState::kIdle) return;
    char why[112];
    if (!SecondGameCanStart(why, sizeof(why))) return;
    done = true;
    LogLine("second game: test start (KH2COOP_TEST_SPAWN_GUEST)");
    SecondGameStart();
}

void GatewayFrame() {
    TestSpawn();
    if (g_game1MoveAt && GetTickCount64() >= g_game1MoveAt) {
        g_game1MoveAt = 0;
        if (g_game1Moved) PlaceGame1Now();
    }
    if (g_process && !g_hasWatcher && !g_exited.load() && WaitForSingleObject(g_process, 0) == WAIT_OBJECT_0) {
        DWORD code = 0;  // no watcher thread could start: the exit is polled here
        GetExitCodeProcess(g_process, &code);
        g_exitCode = code;
        g_exited = true;
    }
    if (g_process && g_exited.load()) {
        const unsigned long code = g_exitCode.load();
        LogLine("second game: closed (exit code %lu)", code);
        CloseHandle(g_process);
        g_process = nullptr;
        NetLinkGuestClosed();  // its place is free now, not after its 10 s of silence (a new second game joins at once)
        if (g_state == SecondGameState::kStarting) Finish(SecondGameState::kFailed, "The second game closed before it joined.");
        else if (g_state == SecondGameState::kJoined) Finish(SecondGameState::kClosed, "The second game closed.");
        else RestoreGame1();
        return;
    }
    if (g_state == SecondGameState::kStarting) {
        const ULONGLONG waited = GetTickCount64() - g_startedAt;
        const int id = NetLinkGuestPlayerId();
        if (id >= 0) {
            g_state = SecondGameState::kJoined;
            SetNote("");
            LogLine("second game: joined as P%d after %llu s", id + 1, static_cast<unsigned long long>(waited / 1000));
        } else if (waited > kJoinTimeoutMs) {
            LogLine("second game: failed: no join after %llu s", static_cast<unsigned long long>(waited / 1000));
            Finish(SecondGameState::kFailed, "The second game did not join in 3 minutes.");
            SecondGameClose();
        }
    }
}

}  // namespace

bool SecondGameCanStart(char* why, std::size_t size) {
    if (why && size) why[0] = 0;
    if (NetLinkIsGuest()) return Refuse(why, size, "This is already the second game.");
    if (!NetLinkHasRole() || NetLinkGuestPort() == 0)
        return Refuse(why, size, "Needs a party of 3 or more players.");
    if (Running()) return true;  // the row means Close now
    if (NetLinkPartyFreePlaces() == 0) return Refuse(why, size, "The party is full.");
    MEMORYSTATUSEX memory{};
    memory.dwLength = sizeof(memory);
    if (GlobalMemoryStatusEx(&memory) && memory.ullAvailPageFile < kMinCommit)
        return Refuse(why, size, "Not enough free memory for a second game. Close other programs.");
    if (!GameAtTitle()) return Refuse(why, size, "Open this from the title screen.");
    return true;
}

bool SecondGameStart() {
    char why[112];
    if (!SecondGameCanStart(why, sizeof(why))) {
        LogLine("second game: refused: %s", why);
        g_state = SecondGameState::kFailed;
        SetNote(why);
        return false;
    }
    if (Running()) {
        LogLine("second game: refused: one is already running (pid %lu)", g_pid);
        return false;
    }
    if (g_process) {  // a finished one not collected yet
        CloseHandle(g_process);
        g_process = nullptr;
    }

    Launch launch;
    wchar_t exe[1024] = {};
    const DWORD got = GetModuleFileNameW(nullptr, exe, 1024);
    if (got == 0 || got >= 1024) {
        FailStart("the game's path is unknown", "The second game could not start.");
        return false;
    }
    launch.exe = exe;
    launch.dir = launch.exe.substr(0, launch.exe.find_last_of(L'\\'));
    launch.profile = launch.dir + L"\\kh2coop_guest";
    if (!EnsureDirectory(launch.profile)) {  // a game folder that cannot be written: the user's own folder
        wchar_t local[MAX_PATH] = {};
        if (GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH) > 0) launch.profile = std::wstring(local) + L"\\KH2Coop\\guest";
        if (!EnsureDirectory(launch.profile)) {
            FailStart("no folder for the second game's own files", "The second game could not start.");
            return false;
        }
    }
    launch.saves = launch.profile + L"\\coop_saves";
    EnsureDirectory(launch.saves);

    Seats seats;
    const char* seatWhy = "";
    if (!ChooseSeats(seats, seatWhy)) {
        LogLine("second game: refused: %s", seatWhy);
        g_state = SecondGameState::kFailed;
        SetNote(seatWhy);
        return false;
    }
    launch.seat = seats.guest;
    if (!ComputeLayout(launch.layout)) {
        LogLine("second game: refused: no screen space for a second window");
        g_state = SecondGameState::kFailed;
        SetNote("There is no room on the screen for a second game window.");
        return false;
    }
    if (!BuildEnvironment(launch)) {
        FailStart("the environment could not be read", "The second game could not start.");
        return false;
    }

    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_SHOWNOACTIVATE;  // best effort: do not take the keyboard from this game
    PROCESS_INFORMATION info{};
    // Only the quoted exe path: this game's own command line may carry a Steam invite (+kh2coop:...) that would make the
    // guest a Steam joiner.
    std::wstring command = L"\"" + launch.exe + L"\"";
    std::vector<wchar_t> commandBuffer(command.begin(), command.end());
    commandBuffer.push_back(L'\0');
    if (!CreateProcessW(launch.exe.c_str(), commandBuffer.data(), nullptr, nullptr, FALSE, CREATE_UNICODE_ENVIRONMENT,
                        const_cast<wchar_t*>(launch.block.c_str()), launch.dir.c_str(), &startup, &info)) {
        char text[96];
        std::snprintf(text, sizeof(text), "CreateProcess error %lu", GetLastError());
        FailStart(text, "The second game could not start.");
        return false;
    }
    CloseHandle(info.hThread);
    g_process = info.hProcess;
    g_pid = info.dwProcessId;
    g_exited = false;
    g_exitCode = 0;
    const unsigned generation = ++g_generation;
    HANDLE watched = nullptr;
    if (DuplicateHandle(GetCurrentProcess(), g_process, GetCurrentProcess(), &watched, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        HANDLE thread = CreateThread(nullptr, 0, WatchThread, new WatchJob{watched, generation}, 0, nullptr);
        if (thread) {
            CloseHandle(thread);
        } else {
            CloseHandle(watched);
            watched = nullptr;
        }
    }
    g_hasWatcher = watched != nullptr;
    if (!watched) LogLine("second game: no watcher thread: its exit is polled every frame");
    g_startedAt = GetTickCount64();
    g_state = SecondGameState::kStarting;
    SetNote("");

    const RECT& r = launch.layout.guest;
    char pad[32];
    if (launch.seat >= 0) std::snprintf(pad, sizeof(pad), "%d", launch.seat);
    else std::snprintf(pad, sizeof(pad), "keyboard");
    LogLine("second game: started pid %lu (its log kh2coop_%lu.log), pad %s, window %ld,%ld %ldx%ld (%s)", g_pid, g_pid, pad, r.left,
        r.top, r.right - r.left, r.bottom - r.top, launch.layout.how);

    // Game 1 now: its own seat (it must not read the guest's pad or keyboard) and, on one screen, the left half.
    if (seats.game1 != -1) {
        g_seatChanged = InputAssignSeat(seats.game1);
        LogLine("second game: game 1's controller seat %s: %s", seats.game1 == -2 ? "keyboard" : "pad", g_seatChanged ? "set" : "FAILED");
        if (seats.game1 >= 0) LogLine("second game: game 1 reads XInput slot %d only", seats.game1);
    }
    // A test run may name the guest's window (CHILD_WINDOW_RECT): its own windows stay where it put them.
    wchar_t benchRect[8];
    if (GetEnvironmentVariableW(L"KH2COOP_CHILD_WINDOW_RECT", benchRect, 8) == 0) MoveGame1(launch.layout);
    return true;
}

void SecondGameClose() {
    if (!Running()) return;
    if (g_closing.exchange(true)) return;
    LogLine("second game: closing it (pid %lu)", g_pid);
    HANDLE copy = nullptr;
    if (DuplicateHandle(GetCurrentProcess(), g_process, GetCurrentProcess(), &copy, 0, FALSE, DUPLICATE_SAME_ACCESS)) {
        HANDLE thread = CreateThread(nullptr, 0, CloseThread, new CloseJob{copy, g_pid}, 0, nullptr);
        if (thread) {
            CloseHandle(thread);
            return;
        }
        CloseHandle(copy);
    }
    g_closing = false;
    TerminateProcess(g_process, 1);  // no thread to do it politely
}

void SecondGameGetView(SecondGameView& out) {
    out.state = g_state;
    out.playerId = g_state == SecondGameState::kJoined ? NetLinkGuestPlayerId() : -1;
    std::snprintf(out.note, sizeof(out.note), "%s", g_state == SecondGameState::kFailed || g_state == SecondGameState::kClosed ? g_note : "");
}

void SecondGameFrame() {
    if (SecondGameIsGuest()) {
        GuestFrame();
        return;
    }
    GatewayFrame();
}

}  // namespace kh2coop
