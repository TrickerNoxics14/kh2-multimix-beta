// Diagnostics overlay. A small translucent window owned by this module floats above the game's window and lists the
// co-op link health, a one-line notice near the top when the game can't show it itself (notice.cpp), and the party lobby while
// the title screen is up. Because it is
// an independent top-level window rather than part of the game's rendering, it only shows when the game runs windowed
// or borderless. It never grabs focus or mouse input, and it neither hooks nor patches the game.
#include "diag_hud.hpp"

#include <windows.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>

#include "avatar_link.hpp"
#include "common.hpp"
#include "desync_log.hpp"
#include "notice.hpp"
#include "world_sync.hpp"

namespace kh2coop {

namespace {

// ---- tunables ----------------------------------------------------------------------------------------------------

constexpr int kStatusRows = 16;
constexpr int kStatusCap = kNoticeLetters;  // buffer size including the terminating zero; a notice is one row
constexpr int kLobbyRows = 12;  // party_save.cpp's fallback lobby: up to twelve lines (six players)
constexpr int kLobbyCap = 96;
constexpr ULONGLONG kNoticeWaitMs = 300;  // the game has this long to show a new notice itself
constexpr int kWindowSamples = 20;    // 20 samples at 250 ms each cover the last five seconds
constexpr DWORD kSamplePeriodMs = 250;
constexpr UINT_PTR kLayoutTimerId = 1;
constexpr BYTE kOpacity = 215;
constexpr std::uint32_t kNoPacket = 0xFFFFFFFFu;

constexpr COLORREF kTextBright = RGB(235, 235, 240);
constexpr COLORREF kTextDim = RGB(160, 165, 180);
constexpr COLORREF kToneOk = RGB(90, 220, 120);
constexpr COLORREF kToneCaution = RGB(240, 200, 70);
constexpr COLORREF kToneAlarm = RGB(240, 80, 80);
constexpr COLORREF kPanelFill = RGB(14, 16, 24);

// ---- data handed from the game thread to the panel thread ------------------------------------------------------

struct Row {
    wchar_t text[kStatusCap];
    COLORREF color;
};

SRWLOCK g_guard = SRWLOCK_INIT;
Row g_rows[kStatusRows];
int g_rowCount = 0;
COLORREF g_edgeColor = kTextDim;
wchar_t g_lobbyText[kLobbyRows][kLobbyCap];
int g_lobbyRowCount = 0;
wchar_t g_noticeText[kNoticeLetters];
ULONGLONG g_noticeSince = 0, g_noticeExpiry = 0;

volatile LONG g_shown = 0;

// Text height chosen by the layout pass, read again by the painter.
volatile LONG g_textHeight = 14;

HWND g_target = nullptr;

// ---- helpers --------------------------------------------------------------------------------------------------------

// Bounded copy; always leaves a terminated string and tolerates a null source.
void StoreText(wchar_t* dest, int cap, const wchar_t* source) {
    int n = 0;
    if (source != nullptr) {
        while (n < cap - 1 && source[n] != 0) {
            dest[n] = source[n];
            ++n;
        }
    }
    dest[n] = 0;
}

int CountChars(const wchar_t* s) {
    const wchar_t* p = s;
    while (*p) ++p;
    return static_cast<int>(p - s);
}

// Alarm outranks caution, which outranks everything else.
int Severity(COLORREF tone) {
    if (tone == kToneAlarm) return 2;
    return tone == kToneCaution ? 1 : 0;
}

// Keeps `current` unless `candidate` is strictly more severe.
COLORREF Escalate(COLORREF current, COLORREF candidate) {
    return Severity(candidate) > Severity(current) ? candidate : current;
}

// Colour for a metric where bigger is worse.
template <typename T>
COLORREF GradeHigh(T value, T alarmAbove, T cautionAbove) {
    if (value > alarmAbove) return kToneAlarm;
    if (value > cautionAbove) return kToneCaution;
    return kToneOk;
}

// Reads the current world / room bytes from the game; both read as zero when the memory cannot be touched.
bool FetchWorldRoom(std::uint8_t& world, std::uint8_t& room) {
    world = 0;
    room = 0;
    const std::uintptr_t exe = GameBase();
    __try {
        world = *reinterpret_cast<const std::uint8_t*>(exe + 0x717008);
        room = *reinterpret_cast<const std::uint8_t*>(exe + 0x717009);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        world = 0;
        room = 0;
        return false;
    }
}

// Metrics derived from the text height.
struct Metrics {
    int pad;
    int rowHeight;
};

Metrics MetricsFor(int textHeight) {
    Metrics m;
    m.pad = textHeight / 2;
    m.rowHeight = textHeight + textHeight / 5;
    return m;
}

// The value of "name=" in a desync line, up to the next space (empty when absent).
void DesyncField(const char* line, const char* name, char* out, int cap) {
    out[0] = 0;
    char tag[16];
    std::snprintf(tag, sizeof tag, " %s=", name);
    const char* at = std::strstr(line, tag);
    if (!at) return;
    at += std::strlen(tag);
    int n = 0;
    while (at[n] && at[n] != ' ' && n < cap - 1) {
        out[n] = at[n];
        ++n;
    }
    out[n] = 0;
}

// ---- status text (game thread) ------------------------------------------------------------------------------------

struct RowList {
    Row rows[kStatusRows];
    int used = 0;

    void Push(COLORREF color, const wchar_t* format, ...) {
        if (used >= kStatusRows) return;
        Row& r = rows[used];
        va_list ap;
        va_start(ap, format);
        _vsnwprintf(r.text, kStatusCap - 1, format, ap);
        va_end(ap);
        r.text[kStatusCap - 1] = 0;
        r.color = color;
        ++used;
    }
};

struct PacketTally {
    std::uint32_t received;
    std::uint32_t gaps;
};

PacketTally g_ring[kWindowSamples];
int g_ringNext = 0;
int g_ringUsed = 0;

// Records the counters and returns the tally from the start of the window.
PacketTally RecordTally(std::uint32_t received, std::uint32_t gaps) {
    g_ring[g_ringNext].received = received;
    g_ring[g_ringNext].gaps = gaps;
    g_ringNext = (g_ringNext + 1) % kWindowSamples;
    if (g_ringUsed < kWindowSamples) ++g_ringUsed;
    return g_ringUsed < kWindowSamples ? g_ring[0] : g_ring[g_ringNext];
}

void BuildStatus(int fps, int outPerSec, int inPerSec, const LinkDiag& link) {
    std::uint8_t world = 0, room = 0;
    FetchWorldRoom(world, room);

    RowList list;
    COLORREF edge = kTextDim;

    if (CoopOn()) {
        WorldDiag wd{};
        HostWorldDiag(wd);

        const PacketTally start = RecordTally(link.received, link.gaps);
        const std::uint32_t arrived = link.received - start.received;
        const std::uint32_t lost = link.gaps - start.gaps;
        const std::uint32_t seen = arrived + lost;
        double lossPct = 0.0;
        if (seen != 0) lossPct = 100.0 * static_cast<double>(lost) / static_cast<double>(seen);

        const bool noPeerYet = !link.peerKnown || link.peerAgeMs == kNoPacket;

        const COLORREF ageTone = GradeHigh<std::uint32_t>(link.peerAgeMs, 2000, 500);
        const COLORREF lossTone = GradeHigh(lossPct, 10.0, 2.0);
        const COLORREF pingTone = link.rttMs < 0 ? kTextDim : GradeHigh(link.rttMs, 300, 150);
        const COLORREF jitterTone = GradeHigh(link.jitterMs, 150, 80);

        list.Push(kTextBright, L"MULTIMIX   %ls   %ls   (F3 hides)", link.host ? L"HOST" : L"FRIEND",
                  link.steam ? L"Steam" : L"UDP");

        if (noPeerYet) {
            edge = kToneCaution;
            list.Push(kToneCaution, L"Connection: waiting for the other player");
        } else {
            edge = Escalate(Escalate(Escalate(ageTone, lossTone), pingTone), jitterTone);
            const wchar_t* word = L"GOOD";
            if (edge == kToneAlarm) {
                word = link.peerAgeMs > 2000 ? L"LOST" : L"BAD";
            } else if (edge == kToneCaution) {
                word = L"UNSTABLE";
            }
            list.Push(edge, L"Connection: %ls", word);
            if (link.rttMs >= 0) {
                list.Push(pingTone, L"Ping %d ms", link.rttMs);
            } else {
                list.Push(kTextDim, L"Ping: no answer yet (other PC on an older build?)");
            }
            list.Push(jitterTone, L"Jitter %d ms", link.jitterMs);
            list.Push(lossTone, L"Loss %.1f %% (last 5 s)   late %u", lossPct, static_cast<unsigned>(link.late));
            list.Push(ageTone, L"Last packet %u ms ago", static_cast<unsigned>(link.peerAgeMs));
        }

        list.Push(kTextDim, L"Packets/s  out %d   in %d", outPerSec, inPerSec);
        list.Push(kTextDim, L"Playback delay %d ms", link.interpMs);

        if (noPeerYet) {
            list.Push(kTextDim, L"Room %02X/%02X", world, room);
        } else {
            const bool together = link.peerWorld == world && link.peerRoom == room;
            list.Push(together ? kTextDim : kToneCaution, L"Room %02X/%02X   other player %02X/%02X", world, room,
                      link.peerWorld, link.peerRoom);
        }

        if (wd.on) {
            if (wd.host) {
                list.Push(kTextDim, L"Enemies sent %d   (%d part%ls a frame)", wd.hostEnemies, wd.partsLastFrame,
                          wd.partsLastFrame == 1 ? L"" : L"s");
            } else {
                const bool haveHostPacket = wd.hostPacketAgeMs != kNoPacket;
                COLORREF hostTone = kTextDim;
                if (haveHostPacket) {
                    if (wd.hostPacketAgeMs > 2000) {
                        hostTone = kToneAlarm;
                    } else if (wd.hostPacketAgeMs > 500) {
                        hostTone = kToneCaution;
                    }
                }
                list.Push(kTextDim, L"Enemies  host %d   here %d   copying %d", wd.hostEnemies, wd.ourEnemies,
                          wd.bound);
                if (haveHostPacket) {
                    list.Push(hostTone, L"Host world update %u ms ago", static_cast<unsigned>(wd.hostPacketAgeMs));
                }
                if (hostTone != kTextDim) edge = Escalate(edge, hostTone);
            }
        }
        list.Push(kTextDim, L"FPS %d", fps);
    } else {
        list.Push(kTextBright, L"MULTIMIX   (F3 hides)");
        list.Push(kTextDim, L"Co-op is off");
        list.Push(kTextDim, L"Room %02X/%02X   FPS %d", world, room, fps);
    }

    if (DesyncTotal() > 0) {
        char line[320], what[24], key[48], ours[32], theirs[32];
        if (DesyncLastLine(line, sizeof line)) {
            DesyncField(line, "what", what, sizeof what);
            DesyncField(line, "key", key, sizeof key);
            DesyncField(line, "ours", ours, sizeof ours);
            DesyncField(line, "theirs", theirs, sizeof theirs);
            const bool fresh = DesyncLastAgeMs() < 10000;
            list.Push(fresh ? kToneCaution : kTextDim, L"DESYNC  %u  last: %hs %hs %hs/%hs", DesyncTotal(), what, key,
                      ours, theirs);
        }
    }

    AcquireSRWLockExclusive(&g_guard);
    for (int i = 0; i < list.used; ++i) g_rows[i] = list.rows[i];
    g_rowCount = list.used;
    g_edgeColor = edge;
    ReleaseSRWLockExclusive(&g_guard);
}

// ---- the overlay window (panel thread) ------------------------------------------------------------------------------

struct Frozen {
    Row rows[kStatusRows];
    int count = 0;
    COLORREF edge = kTextDim;
};

// The box shows the notice only when the game doesn't. Under g_guard.
bool NoticeInBox(ULONGLONG tick) {
    return g_noticeExpiry > tick && tick - g_noticeSince >= kNoticeWaitMs && !NoticeDrawnByGame();
}

// Picks what to show: an active notice wins, then the lobby, then the link status.
void Freeze(Frozen& out) {
    const ULONGLONG tick = GetTickCount64();
    AcquireSRWLockShared(&g_guard);
    if (NoticeInBox(tick)) {
        StoreText(out.rows[0].text, kStatusCap, g_noticeText);
        out.rows[0].color = kTextBright;
        out.count = 1;
        out.edge = kToneCaution;
    } else if (g_lobbyRowCount > 0) {
        for (int i = 0; i < g_lobbyRowCount; ++i) {
            StoreText(out.rows[i].text, kStatusCap, g_lobbyText[i]);
            out.rows[i].color = (i == 0) ? kToneOk : kTextBright;
        }
        out.count = g_lobbyRowCount;
        out.edge = kToneOk;
    } else {
        out.count = g_rowCount;
        for (int i = 0; i < out.count; ++i) out.rows[i] = g_rows[i];
        out.edge = g_edgeColor;
    }
    ReleaseSRWLockShared(&g_guard);
}

void DrawOverlay(HWND hwnd) {
    PAINTSTRUCT paint;
    HDC screenDc = BeginPaint(hwnd, &paint);

    RECT area;
    GetClientRect(hwnd, &area);
    const int width = area.right - area.left;
    const int height = area.bottom - area.top;
    if (width > 0 && height > 0) {
        Frozen content;
        Freeze(content);

        const int textHeight = static_cast<int>(g_textHeight);
        const Metrics mt = MetricsFor(textHeight);
        const int stripe = textHeight / 5 > 3 ? textHeight / 5 : 3;

        HDC memDc = CreateCompatibleDC(screenDc);
        HBITMAP surface = CreateCompatibleBitmap(screenDc, width, height);
        HGDIOBJ previousSurface = SelectObject(memDc, surface);

        HBRUSH fill = CreateSolidBrush(kPanelFill);
        FillRect(memDc, &area, fill);
        DeleteObject(fill);

        RECT stripeRect = {0, 0, stripe, height};
        HBRUSH stripeBrush = CreateSolidBrush(content.edge);
        FillRect(memDc, &stripeRect, stripeBrush);
        DeleteObject(stripeBrush);

        HFONT face = CreateFontW(-textHeight, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE, DEFAULT_CHARSET,
                                 OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE,
                                 L"Segoe UI");
        HGDIOBJ previousFace = SelectObject(memDc, face);
        SetBkMode(memDc, TRANSPARENT);
        for (int row = 0; row < content.count; ++row) {
            const Row& r = content.rows[row];
            SetTextColor(memDc, r.color);
            TextOutW(memDc, stripe + mt.pad, mt.pad + row * mt.rowHeight, r.text, CountChars(r.text));
        }
        SelectObject(memDc, previousFace);
        DeleteObject(face);

        BitBlt(screenDc, 0, 0, width, height, memDc, 0, 0, SRCCOPY);
        SelectObject(memDc, previousSurface);
        DeleteObject(surface);
        DeleteDC(memDc);
    }
    EndPaint(hwnd, &paint);
}

struct WindowQuery {
    HWND skip;
    HWND result;
};

// Accepts the first visible, unowned window of this process that is not the overlay itself.
BOOL CALLBACK VisitWindow(HWND candidate, LPARAM context) {
    auto* q = reinterpret_cast<WindowQuery*>(context);
    DWORD owner = 0;
    GetWindowThreadProcessId(candidate, &owner);
    if (owner != GetCurrentProcessId() || candidate == q->skip || !IsWindowVisible(candidate) ||
        GetWindow(candidate, GW_OWNER) != nullptr) {
        return TRUE;
    }
    q->result = candidate;
    return FALSE;
}

// Locates the game window: the one the module reports if any, else a scan of this process's windows.
void RefreshTarget(HWND overlay) {
    if (HWND reported = static_cast<HWND>(GameWindow())) g_target = reported;
    if (!g_target || !IsWindow(g_target)) {
        WindowQuery q{overlay, nullptr};
        EnumWindows(VisitWindow, reinterpret_cast<LPARAM>(&q));
        g_target = q.result;
    }
}

// F3 flips the overlay while the game is the foreground window.
void PollToggleKey(bool gameInFront) {
    static bool wasDown = false;
    if (!gameInFront) {
        wasDown = false;
        return;
    }
    const bool isDown = (GetAsyncKeyState(VK_F3) & 0x8000) != 0;
    if (isDown && !wasDown) {
        const LONG after = InterlockedXor(&g_shown, 1) ^ 1;
        LogLine("diagnostic panel: %s (F3)", after ? "shown" : "hidden");
    }
    wasDown = isDown;
}

void LayoutOverlay(HWND overlay) {
    RefreshTarget(overlay);
    HWND game = g_target;
    const bool gameInFront = game && game == static_cast<HWND>(TrueForegroundWindow());

    PollToggleKey(gameInFront);

    bool noticeActive = false;
    int noticeChars = 0;
    int lobbyRows = 0;
    int lobbyWidest = 0;
    int statusRows = 0;
    {
        const ULONGLONG tick = GetTickCount64();
        AcquireSRWLockShared(&g_guard);
        noticeActive = NoticeInBox(tick);
        noticeChars = CountChars(g_noticeText);
        lobbyRows = noticeActive ? 0 : g_lobbyRowCount;
        for (int i = 0; i < lobbyRows; ++i) {
            const int len = CountChars(g_lobbyText[i]);
            if (len > lobbyWidest) lobbyWidest = len;
        }
        statusRows = g_rowCount;
        ReleaseSRWLockShared(&g_guard);
    }

    RECT clientArea{};
    const bool wantShown = (g_shown || noticeActive || lobbyRows > 0) && gameInFront && !IsIconic(game) &&
                           GetClientRect(game, &clientArea) && clientArea.bottom > 0;
    if (!wantShown) {
        if (IsWindowVisible(overlay)) ShowWindow(overlay, SW_HIDE);
        return;
    }

    POINT topLeft{0, 0};
    ClientToScreen(game, &topLeft);

    const int textHeight = clientArea.bottom / 48 > 14 ? clientArea.bottom / 48 : 14;
    const Metrics mt = MetricsFor(textHeight);
    const int rowsShown = noticeActive ? 1 : (lobbyRows > 0 ? lobbyRows : statusRows);
    const int outHeight = 2 * mt.pad + (rowsShown > 1 ? rowsShown : 1) * mt.rowHeight;
    g_textHeight = textHeight;

    int outWidth, outX, outY;
    if (noticeActive || lobbyRows > 0) {
        const int chars = noticeActive ? noticeChars : lobbyWidest;
        const int ideal = textHeight * (chars * 6 / 10 + 3);
        const int limit = clientArea.right - 2 * textHeight;
        outWidth = ideal < limit ? ideal : limit;
        outX = topLeft.x + (clientArea.right - outWidth) / 2;
        outY = topLeft.y + (noticeActive ? clientArea.bottom / 10 : clientArea.bottom / 5);
    } else {
        outWidth = textHeight * 20;
        outX = topLeft.x + textHeight;
        outY = topLeft.y + (clientArea.bottom - outHeight) / 2;
    }

    SetWindowPos(overlay, HWND_TOPMOST, outX, outY, outWidth, outHeight, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(overlay, nullptr, FALSE);
}

LRESULT CALLBACK OverlayProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    if (message == WM_TIMER) {
        LayoutOverlay(hwnd);
        return 0;
    }
    if (message == WM_PAINT) {
        DrawOverlay(hwnd);
        return 0;
    }
    if (message == WM_ERASEBKGND) return 1;
    if (message == WM_NCHITTEST) return HTTRANSPARENT;
    if (message == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

// Opts this thread into per-monitor v2 DPI awareness if the OS offers the API.
void EnableThreadDpiAwareness() {
    using DpiSetter = HANDLE(WINAPI*)(HANDLE);
    HMODULE lib = GetModuleHandleW(L"user32.dll");
    if (!lib) return;
    auto fn = reinterpret_cast<DpiSetter>(reinterpret_cast<void*>(GetProcAddress(lib, "SetThreadDpiAwarenessContext")));
    if (fn) fn(reinterpret_cast<HANDLE>(static_cast<INT_PTR>(-4)));
}

DWORD WINAPI OverlayThread(LPVOID) {
    EnableThreadDpiAwareness();

    const HINSTANCE module = GetModuleHandleW(nullptr);
    WNDCLASSW cls{};
    cls.lpfnWndProc = OverlayProc;
    cls.hInstance = module;
    cls.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    cls.lpszClassName = L"kh2coop_diag_panel";
    if (!RegisterClassW(&cls)) {
        LogLine("diagnostic panel: window class not registered (error %lu)", GetLastError());
        return 0;
    }

    HWND overlay = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
                                   L"kh2coop_diag_panel", L"Kingdom Hearts 2: Multimix diagnostics", WS_POPUP, 0, 0, 10, 10, nullptr,
                                   nullptr, module, nullptr);
    if (!overlay) {
        LogLine("diagnostic panel: window not made (error %lu)", GetLastError());
        return 0;
    }
    SetLayeredWindowAttributes(overlay, 0, kOpacity, LWA_ALPHA);
    SetTimer(overlay, kLayoutTimerId, 100, nullptr);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

}  // namespace

// ---- public interface ------------------------------------------------------------------------------------------------

void InfoPanelShow(bool shown) {
    const LONG before = InterlockedExchange(&g_shown, shown ? 1 : 0);
    if ((before != 0) != shown) LogLine("diagnostic panel: %s (the pause menu's Connection Panel row)", shown ? "shown" : "hidden");
}

bool InfoPanelShown() { return InterlockedCompareExchange(&g_shown, 0, 0) != 0; }

void InfoPanelInit() {
    const bool visibleAtStart = SettingInt("KH2COOP_DIAG_HUD", 0) == 1;
    InterlockedExchange(&g_shown, visibleAtStart ? 1 : 0);
    if (HANDLE thread = CreateThread(nullptr, 0, OverlayThread, nullptr, 0, nullptr)) CloseHandle(thread);
    LogLine("diagnostic panel: %s at the start; F3 shows / hides it (DIAG_HUD in kh2coop_player.ini)",
        visibleAtStart ? "shown" : "hidden");
}

void InfoPanelNotice(const wchar_t* text, unsigned milliseconds) {
    const ULONGLONG tick = GetTickCount64();
    AcquireSRWLockExclusive(&g_guard);
    if (g_noticeExpiry <= tick || std::wcsncmp(g_noticeText, text, kNoticeLetters - 1) != 0) g_noticeSince = tick;
    StoreText(g_noticeText, kNoticeLetters, text);
    g_noticeExpiry = tick + milliseconds;
    ReleaseSRWLockExclusive(&g_guard);
}

bool InfoPanelNoticeNow(wchar_t (&text)[kNoticeLetters]) {
    AcquireSRWLockShared(&g_guard);
    const bool up = g_noticeExpiry > GetTickCount64();
    if (up) StoreText(text, kNoticeLetters, g_noticeText);
    ReleaseSRWLockShared(&g_guard);
    return up;
}

void InfoPanelLobby(const wchar_t* const* lines, int count) {
    int n = (lines != nullptr && count > 0) ? count : 0;
    if (n > kLobbyRows) n = kLobbyRows;
    AcquireSRWLockExclusive(&g_guard);
    for (int i = 0; i < n; ++i) StoreText(g_lobbyText[i], kLobbyCap, lines[i]);
    g_lobbyRowCount = n;
    ReleaseSRWLockExclusive(&g_guard);
}

void InfoPanelFrame() {
    const ULONGLONG tick = GetTickCount64();

    static ULONGLONG windowStart = 0;
    static int frameCount = 0;
    static std::uint32_t prevSent = 0, prevReceived = 0;

    ++frameCount;
    if (!g_shown) {
        windowStart = 0;
        frameCount = 0;
        return;
    }
    if (windowStart == 0) {
        windowStart = tick;
        return;
    }
    if (tick - windowStart < kSamplePeriodMs) return;

    const ULONGLONG span = tick - windowStart;
    const int fps = static_cast<int>(static_cast<ULONGLONG>(frameCount) * 1000 / span);
    LinkDiag link{};
    NetLinkDiag(link);
    const std::uint32_t sentDelta = link.sent - prevSent;
    const std::uint32_t receivedDelta = link.received - prevReceived;
    const int outPerSec = static_cast<int>(static_cast<ULONGLONG>(sentDelta) * 1000 / span);
    const int inPerSec = static_cast<int>(static_cast<ULONGLONG>(receivedDelta) * 1000 / span);
    prevSent = link.sent;
    prevReceived = link.received;
    frameCount = 0;
    windowStart = tick;

    BuildStatus(fps, outPerSec, inPerSec, link);
}

}  // namespace kh2coop
