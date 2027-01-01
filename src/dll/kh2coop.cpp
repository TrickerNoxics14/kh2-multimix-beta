// kh2coop.dll: a plugin that OpenKH Panacea loads from <mod_path>\kh2\dll\.
// Panacea calls OnInit(modFolder) a single time at start-up and then OnFrame()
// every game frame, on the game's own thread.
//
// This file writes a per-process log (kh2coop_<pid>.log beside the DLL, or in the game folder) with the
// world / room and Sora's HP once a second, reports which XInput slots are
// connected and which buttons change inside the game process, and can bind a
// game copy to one controller so that two copies can share a PC.
// The controller features stay off unless the copy is started with these
// environment variables:
//   KH2COOP_PAD=<n>          this copy listens to XInput slot n only: once KH2's input
//                            collector has run in a frame, raw slot 0 is replaced by that
//                            pad (PS2 layout) and every other slot is cleared. The game's
//                            own XInputGetState calls are filtered the same way.
//   KH2COOP_BACKGROUND=0     the copy ignores input while its window is not focused (default 1)
//   KH2COOP_RUN_MINIMIZED=0  a party's game stops while its window is minimized, as in single player (default 1)
//   KH2COOP_XINPUT_ONLY=1    Steam Input reports zero controllers and DirectInput lists no
//                            game controllers (keyboard and mouse stay), so all pads arrive
//                            through XInput, where KH2COOP_PAD filters them. (Refusing the
//                            whole "SteamInput006" interface crashes the game, which never
//                            null-checks it.) KH2 lists DirectInput devices of class
//                            DI8DEVCLASS_GAMECTRL at exe+0x133642.
// All of it works by exchanging two entries of the exe's import table: XInputGetState
// (XINPUT1_4 ordinal 2) and GetForegroundWindow. The game only reacts to pad input
// while its window is the foreground window.

#include <vector>
#include <winsock2.h>
#include <windows.h>
#define DIRECTINPUT_VERSION 0x0800
#include <dinput.h>
#include <xinput.h>

#include "hook_engine.hpp"
#include "code_match_rules.hpp"

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <mutex>
#include <string>
#include <utility>
#include <io.h>  // _get_osfhandle: the exit line written past the C runtime's file lock
#include <share.h>
#include <shlobj.h>

#include "avatar_link.hpp"
#include "common.hpp"
#include "desync_log.hpp"
#include "session_settings.hpp"
#include "session_settings_rules.hpp"
#include "exe_build.hpp"
#include "log_folder.hpp"
#include "log_private.hpp"
#include "log_queue.hpp"
#include "old_default_rules.hpp"
#include "audio_trace.hpp"
#include "sound_guard.hpp"
#include "puppet.hpp"
#include "aggro.hpp"
#include "follow.hpp"
#include "load_barrier.hpp"
#include "scene_sync.hpp"
#include "game_over.hpp"
#include "link_menu.hpp"
#include "result_sync.hpp"
#include "prologue_skip.hpp"
#include "own_character.hpp"
#include "own_gear.hpp"
#include "pad_seat_rules.hpp"
#include "eternal_session.hpp"
#include "heap_guard.hpp"
#include "stack_info.hpp"
#include "display_modes.hpp"
#include "hid_guard.hpp"
#include "hit_fx_mirror.hpp"
#include "body_fx.hpp"
#include "own_fx.hpp"
#include "draw_number.hpp"
#include "drive_start.hpp"
#include "party_rules.hpp"
#include "room_rolls.hpp"
#include "coop_menu.hpp"
#include "party_gear.hpp"
#include "mickey_sync.hpp"
#include "minimized.hpp"
#include "world_sync.hpp"
#include "grab_sync.hpp"
#include "spawn_sync.hpp"
#include "down_menu.hpp"
#include "downed.hpp"
#include "fx_pool.hpp"
#include "party_vote.hpp"
#include "pause_sync.hpp"
#include "ally_leads.hpp"
#include "ally_moves.hpp"
#include "ready_menu.hpp"
#include "gummi_fly.hpp"
#include "gummi_share.hpp"
#include "gummi_lobby.hpp"
#include "watch.hpp"
#include "prize_guard.hpp"
#include "dead_parent.hpp"
#include "sweep_guard.hpp"
#include "party_hud.hpp"
#include "cutscene_twin.hpp"
#include "spawn_step.hpp"
#include "title_menu.hpp"
#include "title_skip.hpp"
#include "auto_atlantica.hpp"
#include "invincibility.hpp"
#include "enemy_scale.hpp"
#include "save_heal.hpp"
#include "scene_guard.hpp"
#include "party_save.hpp"
#include "title_button.hpp"
#include "dialogue_sync.hpp"
#include "shared_progress.hpp"
#include "party_menu.hpp"
#include "native_config.hpp"
#include "notice.hpp"
#include "character_skin.hpp"
#include "body_motion.hpp"
#include "body_commands.hpp"
#include "save_look.hpp"
#include "look_voice.hpp"
#include "solo_copy.hpp"
#include "form_look.hpp"
#include "model_heap_grow.hpp"
#include "frame_pulse.hpp"
#include "coop_save.hpp"
#include "crown.hpp"
#include "skip_sync.hpp"
#include "link_watch.hpp"
#include "live_menu.hpp"
#include "motion_mirror.hpp"
#include "world_census.hpp"
#include "summon_gauge.hpp"
#include "summon_refill.hpp"
#include "level_ups.hpp"
#include "ride_moves.hpp"
#include "riku_hold.hpp"
#include "summon_sync.hpp"
#include "diag_hud.hpp"
#include "item_targets.hpp"
#include "party_lineup.hpp"
#include "copy_keyblade.hpp"
#include "controller_names.hpp"
#include "second_game.hpp"
#include "endless_void.hpp"
#include "install_check.hpp"
#include "endless_combo.hpp"
#include "sync_probe.hpp"
#include "file_heap.hpp"
#include "offsets.hpp"
#include "pad_driver.hpp"
#include "pad_driver_rules.hpp"

#pragma comment(lib, "shell32.lib")  // SHGetFolderPathW

using namespace kh2coop;

namespace {

// Game addresses (offsets from the exe base).
constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;    // bytes: world, room, door
constexpr std::uintptr_t kSoraStatsRva = 0x2A23598;   // HP (u32), then max HP (u32)
constexpr std::uintptr_t kPartyStatsSpan = 0x278;     // every earlier party slot lies this far below Sora's

constexpr char kGameExeFile[] = "KINGDOM HEARTS II FINAL MIX.exe";

HMODULE g_thisModule = nullptr;
std::uintptr_t g_gameBase = 0;
FILE* g_logFile = nullptr;
// The background log writer (null = fputs + fflush on the caller's thread, KH2COOP_LOG_ASYNC=0).
// Never freed: at ExitProcess the writer thread is already gone, and a detached writer must not outlive its queue.
kh2coop::log_queue::LogQueue* g_logQueue = nullptr;
HANDLE g_logHandle = INVALID_HANDLE_VALUE;
std::uint64_t g_frameCounter = 0;
DWORD g_connectedPadMask = 0;      // bit n set: XInput slot n is connected
WORD g_prevPadButtons[XUSER_MAX_COUNT] = {};
std::uint8_t g_prevPadStatus[3 + 6 * 4] = {};
bool g_debugInputLog = false;       // KH2COOP_INPUT_DEBUG=1 enables pad / raw slot logging

// The game's own input slots. The pointer at exe+0x79CF00 leads to the input block:
//   +0x14   number of controllers
//   +0x129C index of the controller the collector swapped into raw slot 0
//   +0x18 + i*0x44   raw slot i: u16 buttons, u8 right X, right Y, left X, left Y (0x80 = centred)
constexpr std::uintptr_t kInputStatePtrRva = 0x79CF00;
constexpr int kRawPadSlots = 8;
std::uint8_t g_prevRawPads[kRawPadSlots][6] = {};
std::int32_t g_prevActiveIdx = -2, g_prevPadCount = -2;

// The per-frame input collector sits at exe+0x105810 and takes the input block; its first
// bytes are compared with the expected prologue before it is hooked.
constexpr std::uintptr_t kCollectorRva = 0x105810;
constexpr std::uint8_t kCollectorPrologue[] = {0x4C, 0x8B, 0xDC, 0x56, 0x48, 0x81, 0xEC, 0xF0, 0x00, 0x00, 0x00};
using CollectorFn = void(__fastcall*)(void*);
CollectorFn g_origCollector = nullptr;

// State of the per-copy controller assignment.
using XInputGetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_STATE*);
using XInputSetStateFn = DWORD(WINAPI*)(DWORD, XINPUT_VIBRATION*);
using GetForegroundWindowFn = HWND(WINAPI*)();
using FindUserInterfaceFn = void*(__cdecl*)(std::int32_t, const char*);
FindUserInterfaceFn g_origFindUserInterface = nullptr;
XInputGetStateFn g_origXInputGetState = nullptr;
XInputSetStateFn g_origXInputSetState = nullptr;
GetForegroundWindowFn g_origGetForegroundWindow = nullptr;
int g_padFilterSlot = -1;          // XInput slot this copy listens to; -1 = no filtering
int g_padSetting = -1;             // the Controller setting this start runs with: -2 keyboard, -1 any, 0-3 one slot
bool g_keyboardSeat = false;       // InputAssignSeat(-2): this game is played with the keyboard (second game on this PC)

void** g_xinputImportEntry = nullptr;  // import-table entry that holds the game's XInputGetState pointer
volatile LONG g_xinputCallCount = 0;   // XInputGetState calls that went through our hook
WORD g_lastSeenButtons = 0;            // buttons the game was last shown, after filtering

// A stack overflow (__chkstk on a room load) gives no warning of its own. A new low of the stack left, under
// g_lowStackKb (128 KB; KH2COOP_LOW_STACK_KB, read at start; set it high to see the usual margin), is logged with the
// game's call chain before the line that found it, again only 8 KB lower. Not under 16 KB: the extra line itself would
// take what is left.
std::size_t g_lowStackKb = 128;
std::size_t g_lowStackLogged = 0;  // bytes left at the last logged low (0 = none yet)
volatile LONG g_lowStackBusy = 0;  // its own line goes through LogLine
void NoteLowStack() {
    std::size_t total = 0;
    const std::size_t left = StackHeadroom(&total);
    if (!left || left >= (g_lowStackKb << 10) || left < 16 * 1024) return;
    if (g_lowStackLogged && left + 8 * 1024 > g_lowStackLogged) return;
    if (InterlockedExchange(&g_lowStackBusy, 1)) return;
    g_lowStackLogged = left;
    char chain[200];
    kh2coop::CallStackText(chain, sizeof(chain), 1);
    kh2coop::LogLine("low stack: %zu KB left of %zu KB on thread %lu (the next line's caller); from %s",
        left >> 10, total >> 10, GetCurrentThreadId(), chain);
    InterlockedExchange(&g_lowStackBusy, 0);
}

}  // namespace

static bool g_logPrivate = true;  // names, Steam IDs and public addresses stay out of the log (log_private.hpp)

static std::size_t LogStampText(char* out, std::size_t capacity) {
    SYSTEMTIME clock;
    GetLocalTime(&clock);
    const int n = std::snprintf(out, capacity, "%02d:%02d:%02d.%03d ", clock.wHour, clock.wMinute, clock.wSecond,
        clock.wMilliseconds);
    return n > 0 ? static_cast<std::size_t>(n) : 0;
}

const char* kh2coop::NameForLog(const char* name) { return g_logPrivate ? "(hidden)" : name; }

void kh2coop::RememberName(int player, const char* utf8) {
    if (!utf8) return;
    log_private::RememberName(player, utf8);
    char shown[64];
    MenuSafe(utf8, shown, sizeof(shown), 0, "");  // as the menus and notices write it
    log_private::RememberName(player, shown);
}

void kh2coop::LogFlush(unsigned timeoutMs) {
    if (g_logQueue) g_logQueue->Flush(timeoutMs);
}
void kh2coop::LogCrashBegin() {
    if (g_logQueue) g_logQueue->CrashBegin();
}
void kh2coop::LogCrashEnd() {
    if (g_logQueue) g_logQueue->CrashEnd();
}

void kh2coop::LogLine(const char* format, ...) {
    if (g_logFile == nullptr) return;
    NoteLowStack();
    // One line per call: "HH:MM:SS.mmm ", the message, a newline. The stamp is taken here, at call time. A line longer than
    // the stack buffer is formatted on the heap, whole (never inside a crash report). The text is copied into the queue and a
    // background thread writes it: no disk call on this thread. Without the queue (KH2COOP_LOG_ASYNC=0, or before it exists)
    // the line is written with one call, so two threads' lines never mix.
    va_list more;
    va_start(more, format);
    kh2coop::log_queue::FormatAndEnqueue(LogStampText,
        [](char* text, std::size_t length) {
            if (g_logPrivate) length = log_private::Scrub(text, length);
            if (g_logQueue) {
                g_logQueue->EnqueueLine(text, length);
                return;
            }
            text[length] = '\n';  // over the text's own ending zero
            std::fwrite(text, 1, length + 1, g_logFile);
            std::fflush(g_logFile);
        },
        format, more, !g_logQueue || !g_logQueue->InCrash());
    va_end(more);
}

std::uint64_t kh2coop::CoopFrameCount() { return g_frameCounter; }

std::uintptr_t kh2coop::GameBase() {
    return g_gameBase;
}

void kh2coop::CallStackText(char* text, unsigned capacity, int framesToSkip) {
    // Up to ten return addresses as exe-relative offsets ("?" for an address outside the exe image).
    void* trace[10] = {};
    const USHORT traceLength = CaptureStackBackTrace(framesToSkip + 1, 10, trace, nullptr);
    unsigned filled = 0;
    text[0] = '\0';
    for (USHORT i = 0; i < traceLength && filled + 16 < capacity; ++i) {
        const auto address = reinterpret_cast<std::uintptr_t>(trace[i]);
        const char* separator = i != 0 ? " <- " : "";
        const bool insideExe = address >= g_gameBase && address - g_gameBase < 0x4000000;
        const int written =
            insideExe ? std::snprintf(text + filled, capacity - filled, "%s0x%llX", separator,
                                      static_cast<unsigned long long>(address - g_gameBase))
                      : std::snprintf(text + filled, capacity - filled, "%s?", separator);
        if (written < 0) break;
        filled += static_cast<unsigned>(written);
    }
}

namespace {
// Settings are split over two files:
//   kh2coop.ini         [kh2coop]  the connection plus the co-op features both PCs must agree on (compared
//                                  when the games connect); replaced by friend updates.
//   kh2coop_player.ini  [player]   each player's personal choices (kOwnKeyNames); the PCs may differ, updates never
//                                  touch it, and the DLL creates it with the defaults when it is missing.
// Every key is read from exactly one of them; a personal key found in kh2coop.ini is ignored (and logged).
wchar_t g_sharedIniPath[MAX_PATH] = {};  // empty: no kh2coop.ini
wchar_t g_ownIniPath[MAX_PATH] = {};     // empty: no kh2coop_player.ini, defaults apply

constexpr const char* kOwnKeyNames[] = {"ACHIEVEMENTS", "CUTSCENE_TWIN", "DIAG_HUD", "CHARACTER",
                                       "TITLE_SKIP",   "INVINCIBLE",   "AUTO_ATLANTICA", "PLAYERS",
                                       "PAD",          "XINPUT_ONLY",  "BACKGROUND",     "ONLINE_LINK", "ONLINE_LOBBY",
                                       "ONLINE_LAST",
                                       "ENEMY_SCALE",  "NAME_TAGS",    "NAME",           "SPECTATE",
                                       "MY_NAME_IN_MENUS", "TIP_LIVE_MENU"};

// Must match the defaults in the code (InstallAchievementGuard, cutscene_twin.cpp, diag_hud.cpp,
// character_skin.cpp, title_skip.cpp, invincibility.cpp, auto_atlantica.cpp, party_link.cpp,
// EnableInputInterception).
constexpr char kOwnIniDefaults[] =
    "; Kingdom Hearts 2: Multimix: your personal settings. Every player has their own copy of this file beside\r\n"
    "; \"KINGDOM HEARTS II FINAL MIX.exe\" and everyone can use different values.\r\n"
    "; Most of them can be changed in the game too: Co-op Config at the title, and Start, Config, Co-op while you play.\r\n"
    "; Mod updates leave this file alone. Delete it to start over (the mod then writes a fresh one).\r\n"
    "[player]\r\n"
    "; Steam achievements during co-op play: 1 = allowed (the default), 0 = blocked\r\n"
    "ACHIEVEMENTS=1\r\n"
    "ACHIEVEMENTS_DEFAULT=2\r\n"
    "; the other players stand beside you in story scenes: 1 = on, 0 = off\r\n"
    "CUTSCENE_TWIN=1\r\n"
    "; a small panel on the left with your ping and the link: 1 = shown from the start, 0 = hidden (F3 shows and hides it)\r\n"
    "DIAG_HUD=0\r\n"
    "; who you play as, the others see it too: sora, roxas, sora_kh3 or sora_kh1\r\n"
    "CHARACTER=sora\r\n"
    "; skip the opening logos and go straight to the title menu: 1 = on, 0 = off\r\n"
    "TITLE_SKIP=1\r\n"
#ifndef KH2COOP_BETA  // the beta has no Invincible
    "; HP and the Drive gauge stay full for every player of a party you host: 0 = off, 1 = on\r\n"
    "INVINCIBLE=0\r\n"
#endif
    "; Atlantica's music stages count as passed: 1 = on, 0 = off\r\n"
    "AUTO_ATLANTICA=1\r\n"
    "; when you host: how many players your party takes, you included: 2 or 3 with the beta, 2 to 6 with the full version.\r\n"
    "; Empty = 3 with the beta, 2 with the full version. The others need no setting. Do not change PLAYERS_DEFAULT.\r\n"
    "PLAYERS=\r\n"
    "PLAYERS_DEFAULT=3\r\n"
    "; when you host: more HP for enemies for every player after the first, in percent, up to 200 (0 = the game's own HP).\r\n"
    "; Empty = 50 in a party and the game's own HP when you play alone. Do not change ENEMY_SCALE_DEFAULT.\r\n"
    "ENEMY_SCALE=\r\n"
    "ENEMY_SCALE_DEFAULT=50\r\n"
    "; the names of the other players over their heads, small and in their colors: 1 = on, 0 = off\r\n"
    "; Empty = on. Do not change NAME_TAGS_DEFAULT.\r\n"
    "NAME_TAGS=\r\n"
    "NAME_TAGS_DEFAULT=1\r\n"
    "; the name the others see for you (empty = your Steam name)\r\n"
    "NAME=\r\n"
    "; PRIVATE, do not post it: the party that Rejoin Last Party goes back to (another player's Steam ID or address). Gone after a day\r\n"
    "ONLINE_LAST=\r\n"
    "; your own name in the menus instead of your character's: 1 = on, 0 = off\r\n"
    "MY_NAME_IN_MENUS=0\r\n"
    "; while you are down your camera follows a teammate who still stands (L1 and R1 switch): 1 = on, 0 = off\r\n"
    "SPECTATE=1\r\n"
    "; which controller this game reads: -1 = any, 0 to 3 = only XInput controller 1 to 4, -2 = only the keyboard\r\n"
    "PAD=-1\r\n"
    "; 0 = every kind of controller (Steam Input, XInput, DirectInput), 1 = only XInput controllers\r\n"
    "XINPUT_ONLY=0\r\n"
    "; the controller still works while another window is in front: 1 = on, 0 = off\r\n"
    "BACKGROUND=1\r\n";

bool IsPlayerBoundKey(const char* name) {
    constexpr std::size_t kCount = sizeof(kOwnKeyNames) / sizeof(kOwnKeyNames[0]);
    std::size_t i = 0;
    while (i < kCount && std::strcmp(kOwnKeyNames[i], name) != 0) ++i;
    return i < kCount;
}

// Puts the path of `fileName`, in the folder that holds `module` (the game exe or this DLL), into `out`.
bool PathBesideModule(HMODULE module, const wchar_t* fileName, wchar_t* out) {
    const DWORD length = GetModuleFileNameW(module, out, MAX_PATH);
    if (length == 0 || length >= MAX_PATH) return false;
    wchar_t* slash = wcsrchr(out, L'\\');
    if (slash == nullptr) return false;
    const std::size_t room = static_cast<std::size_t>(MAX_PATH - (slash + 1 - out));
    return wcscpy_s(slash + 1, room, fileName) == 0;
}

// Searches the game folder first (a rebuild of the mod folder leaves it alone), then the DLL's folder.
bool LocateSettingsFile(const wchar_t* name, wchar_t* found) {
    wchar_t probe[MAX_PATH];
    const auto existsNextTo = [&](HMODULE module) {
        return PathBesideModule(module, name, probe) && GetFileAttributesW(probe) != INVALID_FILE_ATTRIBUTES;
    };
    if (!existsNextTo(GetModuleHandleW(nullptr)) && !existsNextTo(g_thisModule)) return false;
    wcscpy_s(found, MAX_PATH, probe);
    return true;
}

// Defaults that changed after players had a file with the old one in it (old_default_rules.hpp).
void MigrateOldDefaults() {
    if (!g_ownIniPath[0]) return;
    using old_default::Result;
    // Achievements are allowed by default: an ini that still holds 0 is moved to 1 once.
    const Result achievements = old_default::ReplaceOnce(g_ownIniPath, L"ACHIEVEMENTS", L"0", L"1", L"ACHIEVEMENTS_DEFAULT", L"2");
    if (achievements != Result::DoneBefore) {
        LogLine("personal settings: achievements are allowed by default now%s",
            achievements == Result::Replaced ? " (the file's ACHIEVEMENTS=0, the old default, is 1 now)" : "");
    }
    // The beta's party takes three players by default since Beta 3. Beta 2 wrote PLAYERS=2 at its first start: its hosts would
    // turn their second friend away. The full version's default is still two, so nothing changes there.
    if (BetaBuild() && old_default::ReplaceOnce(g_ownIniPath, L"PLAYERS", L"2", L"", L"PLAYERS_DEFAULT", L"3") == Result::Replaced) {
        LogLine("personal settings: a party takes 3 players by default now (the file's PLAYERS=2, the old default, is empty now)");
    }
    // Enemies have half as much HP again for every friend by default.
    if (old_default::ReplaceOnce(g_ownIniPath, L"ENEMY_SCALE", L"0", L"", L"ENEMY_SCALE_DEFAULT", L"50") == Result::Replaced) {
        LogLine("personal settings: Enemy HP is Up 50 in a party by default now (the file's ENEMY_SCALE=0, the old default, is empty now)");
    }
    // The name tags are on by default (small ones); older versions wrote NAME_TAGS=0.
    if (old_default::ReplaceOnce(g_ownIniPath, L"NAME_TAGS", L"0", L"", L"NAME_TAGS_DEFAULT", L"1") == Result::Replaced) {
        LogLine("personal settings: name tags are on by default now (the file's NAME_TAGS=0, the old default, is empty now)");
    }
}

// Writes the default personal settings to `target` (a new file only). lastError says why not.
bool WriteDefaultPlayerIni(const wchar_t* target, DWORD& lastError) {
    const DWORD templateBytes = sizeof(kOwnIniDefaults) - 1;
    HANDLE file = CreateFileW(target, GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    const bool opened = file != INVALID_HANDLE_VALUE;
    DWORD written = 0;
    const bool saved = opened && WriteFile(file, kOwnIniDefaults, templateBytes, &written, nullptr) &&
                       written == templateBytes;
    lastError = saved ? 0 : GetLastError();
    if (opened) CloseHandle(file);
    return saved;
}

bool MakeDirectories(const wchar_t* path) {
    if (CreateDirectoryW(path, nullptr) || GetLastError() == ERROR_ALREADY_EXISTS) return true;
    if (GetLastError() != ERROR_PATH_NOT_FOUND) return false;
    wchar_t parent[MAX_PATH];
    if (wcscpy_s(parent, path) != 0) return false;
    wchar_t* slash = wcsrchr(parent, L'\\');
    if (!slash) return false;
    *slash = 0;
    if (!MakeDirectories(parent)) return false;
    return CreateDirectoryW(path, nullptr) || GetLastError() == ERROR_ALREADY_EXISTS;
}

// KH2COOP_PROFILE_DIR (the second game on this PC): its personal settings file lives in that folder, never in the game
// folder, which belongs to the first game. Made from a copy of the game folder's file once (the same look and rules to
// start from), else from the defaults. True: handled (g_ownIniPath is the profile's file, or empty if it can't be had).
bool LoadProfileSettings() {
    wchar_t dir[MAX_PATH];
    const DWORD len = GetEnvironmentVariableW(L"KH2COOP_PROFILE_DIR", dir, MAX_PATH);
    if (len == 0 || len >= MAX_PATH) return false;
    wchar_t target[MAX_PATH];
    if (swprintf_s(target, L"%ls\\kh2coop_player.ini", dir) < 0) return true;
    if (!MakeDirectories(dir)) {
        LogLine("personal settings: the profile folder %ls can't be made (error %lu); using the defaults", dir, GetLastError());
        return true;
    }
    if (GetFileAttributesW(target) == INVALID_FILE_ATTRIBUTES) {
        wchar_t source[MAX_PATH];
        DWORD lastError = 0;
        if (PathBesideModule(GetModuleHandleW(nullptr), L"kh2coop_player.ini", source) &&
            GetFileAttributesW(source) != INVALID_FILE_ATTRIBUTES && CopyFileW(source, target, TRUE)) {
            LogLine("personal settings: profile file %ls made from %ls", target, source);
        } else if (WriteDefaultPlayerIni(target, lastError)) {
            LogLine("personal settings: profile file %ls made with the defaults", target);
        } else {
            LogLine("personal settings: the profile file %ls can't be made (error %lu); using the defaults", target, lastError);
            return true;
        }
    }
    wcscpy_s(g_ownIniPath, target);
    LogLine("personal settings: %ls (this game's own profile)", g_ownIniPath);
    MigrateOldDefaults();
    return true;
}
}  // namespace

namespace {

// No personal file yet: write one with the defaults into the game folder so the player has something to edit.
void CreateDefaultPlayerIni() {
    wchar_t target[MAX_PATH];
    if (!PathBesideModule(GetModuleHandleW(nullptr), L"kh2coop_player.ini", target)) return;
    DWORD lastError = 0;
    if (!WriteDefaultPlayerIni(target, lastError)) {
        LogLine("personal settings: none, and %ls could not be written (error %lu); using the defaults", target, lastError);
        return;
    }
    wcscpy_s(g_ownIniPath, target);
    LogLine("personal settings: none yet; wrote %ls with the defaults", target);
}

}  // namespace

void kh2coop::ReadSettingsFile() {
    const bool haveSharedIni = LocateSettingsFile(L"kh2coop.ini", g_sharedIniPath);
    if (haveSharedIni) {
        LogLine("settings file: %ls (environment variables override it)", g_sharedIniPath);
    } else {
        LogLine("settings file: none (kh2coop.ini in the game folder); using environment variables and defaults");
    }

    if (LoadProfileSettings()) return;

    const bool havePersonalIni = LocateSettingsFile(L"kh2coop_player.ini", g_ownIniPath);
    if (!havePersonalIni) {
        CreateDefaultPlayerIni();
        return;
    }
    LogLine("personal settings: %ls", g_ownIniPath);
    MigrateOldDefaults();
}

bool kh2coop::GameAtTitle() {
    const std::uintptr_t base = GameBase();
    return base && *reinterpret_cast<const volatile std::uint32_t*>(base + 0x9006B4) == 4;
}

bool kh2coop::SetPlayerSetting(const char* key, int value) {
    char text[16];
    sprintf_s(text, "%d", value);
    return SetPlayerSettingText(key, text);
}

bool kh2coop::SetPlayerSettingText(const char* key, const char* value) {
    if (!IsPlayerBoundKey(key) || !g_ownIniPath[0]) return false;
    wchar_t wkey[64], wvalue[64];
    if (!MultiByteToWideChar(CP_UTF8, 0, key, -1, wkey, 64) || !MultiByteToWideChar(CP_UTF8, 0, value, -1, wvalue, 64))
        return false;
    return WritePrivateProfileStringW(L"player", wkey, wvalue, g_ownIniPath) != FALSE;
}

bool kh2coop::SavedPlayerSetting(const char* key, char* out, unsigned size) {
    if (!size) return false;
    out[0] = 0;
    if (!IsPlayerBoundKey(key) || !g_ownIniPath[0]) return false;
    wchar_t wkey[64], wout[256];
    if (!MultiByteToWideChar(CP_UTF8, 0, key, -1, wkey, 64)) return false;
    if (GetPrivateProfileStringW(L"player", wkey, L"", wout, 256, g_ownIniPath) == 0) return false;
    WideCharToMultiByte(CP_UTF8, 0, wout, -1, out, static_cast<int>(size), nullptr, nullptr);
    return out[0] != 0;
}

int kh2coop::SavedPlayerSettingInt(const char* key, int fallback) {
    char buf[64];
    return SavedPlayerSetting(key, buf, sizeof(buf)) ? std::atoi(buf) : fallback;
}

namespace {

// Wide string to UTF-8 in `out` (`size` bytes).
void WideToUtf8(const wchar_t* wide, char* out, unsigned size) {
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, out, static_cast<int>(size), nullptr, nullptr);
}

// One ini value into `wide` (256 characters). Returns the character count: 0 when the entry is missing or empty.
DWORD ReadIniValue(const wchar_t* section, const wchar_t* key, const wchar_t* file, wchar_t* wide) {
    return GetPrivateProfileStringW(section, key, L"", wide, 256, file);
}

}  // namespace

bool kh2coop::SettingText(const char* variable, char* out, unsigned size) {
    if (size == 0) return false;
    *out = '\0';
    // Lookup order: process environment, then the one ini that owns this key.
    const DWORD fromEnvironment = GetEnvironmentVariableA(variable, out, size);
    if (fromEnvironment > 0 && fromEnvironment < size) return true;
    *out = '\0';

    const bool prefixed = std::strncmp(variable, "KH2COOP_", 8) == 0;
    const char* settingKey = prefixed ? variable + 8 : variable;
    wchar_t wideKey[64], wideValue[256];
    MultiByteToWideChar(CP_UTF8, 0, settingKey, -1, wideKey, 64);

    // The second game on a PC shares the first one's folder, but the link settings in
    // kh2coop.ini belong to the first game: it only ever joins through the first game.
    const bool guest = SecondGameIsGuest();
    const bool personal = IsPlayerBoundKey(settingKey);
    if (guest && !personal && SecondGameIdentityKey(settingKey)) return false;
    // The public beta has no test commands and no scripted pad for anyone: only the process environment turns them on.
    if (BetaBuild() && (std::strncmp(settingKey, "DEBUG", 5) == 0 || std::strncmp(settingKey, "TEST_", 5) == 0 || std::strcmp(settingKey, "VPAD") == 0)) return false;
    if (personal && g_sharedIniPath[0] != 0 && ReadIniValue(L"kh2coop", wideKey, g_sharedIniPath, wideValue) > 0) {
        LogLine("settings: %s in kh2coop.ini is ignored; it's a personal setting, set it in kh2coop_player.ini", settingKey);
    }

    const wchar_t* iniFile = personal ? g_ownIniPath : g_sharedIniPath;
    if (iniFile[0] == 0) return false;
    if (ReadIniValue(personal ? L"player" : L"kh2coop", wideKey, iniFile, wideValue) == 0) return false;
    WideToUtf8(wideValue, out, size);
    return *out != 0;
}

namespace {

// Steam starts a closed game for an accepted invite / Join Game with the host's connect text (see steam_link.cpp) on the
// command line. That counts as a Steam join: wait for the host as a friend.
bool PeerFromCommandLine(char* out, unsigned size) {
    const wchar_t* tag = size > 6 ? std::wcsstr(GetCommandLineW(), L"+kh2coop") : nullptr;
    if (!tag) return false;
    // "+kh2coop:<host SteamID64>" connects to that host at once; a bare "+kh2coop" waits for Join Game.
    const unsigned long long hostId = tag[8] == L':' ? std::wcstoull(tag + 9, nullptr, 10) : 0ull;
    if (hostId != 0) {
        sprintf_s(out, size, "steam:%llu", hostId);
    } else {
        strcpy_s(out, size, "steam");
    }
    static bool reported = false;
    if (!reported) LogLine("settings: started by a Steam invite or Join Game (+kh2coop on the command line): PEER=%s", out);
    reported = true;
    return true;
}

// PEER=steam: a friend can name the host to join in STEAM_ID.
void AddSteamHostId(char* out, unsigned size) {
    char role[16], hostId[64];
    // The host just waits for its friend, so a STEAM_ID left in its ini must not change anything.
    const bool isHost = SettingText("KH2COOP_ROLE", role, sizeof(role)) && _stricmp(role, "host") == 0;
    if (isHost) return;
    if (SettingText("KH2COOP_STEAM_ID", hostId, sizeof(hostId))) sprintf_s(out, size, "steam:%s", hostId);
}

// PEER=local: the address comes from LOCAL_IP, with the host's default LISTEN port when none is given.
bool CompleteLocalPeer(char* out, unsigned size) {
    char address[64];
    if (!SettingText("KH2COOP_LOCAL_IP", address, sizeof(address))) {
        static bool complained = false;  // asked twice during startup, so say it only once
        if (!complained) LogLine("settings: PEER=local needs LOCAL_IP=<host IP>; co-op link off");
        complained = true;
        *out = '\0';
        return false;
    }
    if (std::strchr(address, ':') != nullptr) {
        strcpy_s(out, size, address);
    } else {
        sprintf_s(out, size, "%s:27701", address);
    }
    return true;
}

}  // namespace

bool kh2coop::PartnerSetting(char* out, unsigned size) {
    // The second game on this PC joins through the first one (KH2COOP_VIA): a PEER in kh2coop.ini, or a Steam invite on
    // the command line, must never start a role of its own in it.
    if (SecondGameIsGuest()) {
        if (size) *out = '\0';
        return false;
    }
    if (!SettingText("KH2COOP_PEER", out, size)) return PeerFromCommandLine(out, size);
    if (_stricmp(out, "steam") == 0) {
        AddSteamHostId(out, size);
    } else if (_stricmp(out, "local") == 0) {
        return CompleteLocalPeer(out, size);
    }
    return true;
}

int kh2coop::SettingInt(const char* variable, int defaultValue) {
    char text[64];
    return SettingText(variable, text, sizeof(text)) ? std::atoi(text) : defaultValue;
}

// The session's value of a setting. A WORLD key, once the host's set is active, is the host's value (or the call site's
// default when the host left it unset); otherwise this game's own. The own value is read once per key (the ini does not
// change while the game runs for a WORLD key), and a call site passes a string literal, so a small pointer cache skips the
// name search on every later call.
int kh2coop::SessionSettingInt(const char* variable, int defaultValue) {
    namespace ss = kh2coop::session_settings;
    constexpr unsigned kSlots = 2048;  // a power of two, more than the key count
    static const char* slotName[kSlots] = {};
    static std::int16_t slotKey[kSlots] = {};
    static std::int32_t ownValue[ss::kMaxKeys] = {};
    static std::uint8_t ownState[ss::kMaxKeys] = {};  // 0 not read, 1 read and unset, 2 read and set
    if (!variable) return defaultValue;
    const unsigned h = static_cast<unsigned>((reinterpret_cast<std::uintptr_t>(variable) >> 3) * 2654435761u) & (kSlots - 1);
    int id;
    if (slotName[h] == variable) {
        id = slotKey[h];
    } else {
        const ss::Key* key = ss::Lookup(variable);
        if (!key) {
            static bool told = false;
            if (!told) LogLine("session settings: unknown key %s", variable);
            told = true;
            return SettingInt(variable, defaultValue);
        }
        id = key->index;
        slotName[h] = variable;
        slotKey[h] = static_cast<std::int16_t>(id);
    }
    const ss::Key& key = ss::kKeys[id];
    if (key.cls != ss::Class::World || ss::kInstallFlags[id]) return SettingInt(variable, defaultValue);
    int hostValue = 0;
    const bool active = SessionSettingsActive();
    const bool hostHas = active && SessionSettingsHostValue(static_cast<std::uint16_t>(id), &hostValue);
    if (active) return ss::EffectiveWorld(true, hostHas, hostValue, 0, defaultValue);
    if (ownState[id] == 0) {
        char text[64];
        if (SettingText(variable, text, sizeof(text))) {
            ownValue[id] = std::atoi(text);
            ownState[id] = 2;
        } else {
            ownState[id] = 1;
        }
    }
    return ownState[id] == 2 ? ownValue[id] : defaultValue;
}

namespace {

// Co-op on/off state (see common.hpp). g_coopHookTargets lists the targets of the co-op hooks; they are enabled only
// while co-op is on. No fixed limit: a full fixed table would leave the next hooks out without a word.
std::vector<void*> g_coopHookTargets;
bool g_coopOn = false;
bool g_coopRequested = false;
const char* g_coopReason = "";

// The hook library is brought up on the first call only (the save guard may already have done it).
bool HookLibraryReady() {
    namespace hk = kh2coop::hook;
    static const bool ready = [] {
        const hk::Status status = hk::Init();
        return status == hk::Status::Ok || status == hk::Status::AlreadyInitialized;
    }();
    return ready;
}

// Which hook already owns an exe address (the label it was installed under), so a second install on the same address says
// so instead of failing as "AlreadyCreated" / "bytes differ" (the first one patched them).
std::vector<std::pair<std::uintptr_t, std::string>> g_hookLabels;
unsigned g_alreadyHooked = 0;

const char* HookLabelAt(std::uintptr_t offset) {
    for (const auto& e : g_hookLabels)
        if (e.first == offset) return e.second.c_str();
    return nullptr;
}

bool InstallDetour(std::uintptr_t offset, const std::uint8_t* signature, std::size_t length, void* detour,
                void** trampoline, const char* label, bool coopHook) {
    namespace hk = kh2coop::hook;
    void* const target = reinterpret_cast<void*>(g_gameBase + offset);
    const unsigned long long shownOffset = offset;

    // Two features on one function: the second one would silently go without. Say so.
    if (const char* owner = HookLabelAt(offset)) {
        ++g_alreadyHooked;
        LogLine("hook %s at exe+0x%llX: ALREADY hooked as '%s': NOT hooking again (this feature goes without; %u such installs)",
                label, shownOffset, owner, g_alreadyHooked);
        return false;
    }

    // Refuse to patch code that is not the build these addresses were taken from.
    if (!kh2coop::ExeCodeIs(offset, signature, length)) {
        LogLine("hook %s: bytes at exe+0x%llX differ (different game build?); NOT hooking", label, shownOffset);
        return false;
    }

    bool installed = HookLibraryReady() && hk::Create(target, detour, trampoline) == hk::Status::Ok;
    // A co-op hook stays dormant while co-op is off; every other hook goes live right away.
    if (installed && !(coopHook && !g_coopOn)) installed = hk::Enable(target) == hk::Status::Ok;
    if (installed && coopHook) g_coopHookTargets.push_back(target);
    if (installed) g_hookLabels.emplace_back(offset, label ? label : "?");

    const char* outcome = "FAILED";
    if (installed) outcome = !coopHook ? "ok (always on)" : g_coopOn ? "ok" : "ok (runs once co-op is on)";
    LogLine("hook %s at exe+0x%llX: %s", label, shownOffset, outcome);
    return installed;
}

// Called every frame: moves the co-op hooks to whatever state AskCoop last asked for.
void ApplyCoopModeChange() {
    namespace hk = kh2coop::hook;
    if (g_coopOn == g_coopRequested) return;  // nothing to change

    // Queue the whole batch, then flip it in one go.
    const bool enabling = g_coopRequested;
    for (void* target : g_coopHookTargets) {
        if (enabling) {
            hk::QueueEnable(target);
        } else {
            hk::QueueDisable(target);
        }
    }
    const hk::Status status = g_coopHookTargets.empty() ? hk::Status::Ok : hk::ApplyQueued();

    if (status != hk::Status::Ok) {
        LogLine("co-op: switching %s FAILED (hook %s); staying %s", enabling ? "on" : "off", hk::StatusName(status),
            g_coopOn ? "on" : "off");
        g_coopRequested = g_coopOn;  // drop the request, keep the old state
        return;
    }

    const bool adopted = g_coopRequested;
    g_coopOn = adopted;
    if (!adopted) {
        // Release anything a co-op wait was holding on the controls.
        PadBlockClearAll();
        PadInject(0, 0);
    }
    LogLine("co-op: %s (%s): %d co-op hooks %s", g_coopOn ? "ON" : "OFF, the game plays as normal KH2", g_coopReason,
        static_cast<int>(g_coopHookTargets.size()), g_coopOn ? "enabled" : "disabled");
}

}  // namespace

namespace {

// Raw compare of game bytes, safe against an unreadable address (no objects here: __try).
bool RawBytesAre(const void* at, const std::uint8_t* signature, std::size_t length) {
    __try {
        return std::memcmp(at, signature, length) == 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// True the first time `rva` is reported for `kind` (so a check that runs every frame logs once).
bool FirstReport(std::uintptr_t rva, int kind) {
    static std::mutex lock;
    static std::vector<std::pair<std::uintptr_t, int>> seen;
    std::lock_guard<std::mutex> hold(lock);
    for (const auto& e : seen)
        if (e.first == rva && e.second == kind) return false;
    seen.emplace_back(rva, kind);
    return true;
}

}  // namespace

bool kh2coop::ExeCodeIs(std::uintptr_t rva, const std::uint8_t* signature, std::size_t length) {
    namespace hk = kh2coop::hook;
    if (!g_gameBase || !signature) return false;
    if (length == 0) return true;
    const void* const at = reinterpret_cast<const void*>(g_gameBase + rva);
    const unsigned long long shown = rva;
    static const bool lookThroughHooks = SettingInt("KH2COOP_CODE_ORIGINAL_CHECK", 1) != 0;
    std::uint8_t live[64];
    if (!lookThroughHooks || length > sizeof(live)) {
        if (length > sizeof(live) && FirstReport(rva, 3))
            LogLine("code check: exe+0x%llX: a %u-byte signature is over the 64-byte window: raw compare", shown,
                    static_cast<unsigned>(length));
        return RawBytesAre(at, signature, length);
    }
    std::size_t overlaid = 0;
    const hk::Status status = hk::OriginalBytes(at, length, live, &overlaid);
    if (status == hk::Status::MemoryProtect) {
        if (FirstReport(rva, 1)) LogLine("code check: exe+0x%llX is not readable: signature NOT matched", shown);
        return false;
    }
    if (status != hk::Status::Ok) {
        // The calling thread holds the hook engine's lock: the raw bytes may hold our jump. Compare them, but say so.
        if (FirstReport(rva, 2))
            LogLine("code check: exe+0x%llX asked while the hook engine's lock was held: compared the RAW bytes (a hook of ours "
                    "on it would show as a mismatch)", shown);
        return std::memcmp(live, signature, length) == 0;
    }
    const bool same = std::memcmp(live, signature, length) == 0;
    if (overlaid != 0 && FirstReport(rva, same ? 4 : 5))
        LogLine("code check: exe+0x%llX is hooked by us (%u of %u bytes): compared the game's saved original bytes: %s",
                shown, static_cast<unsigned>(overlaid), static_cast<unsigned>(length),
                same ? "match" : "DIFFERENT build");
    return same;
}

bool kh2coop::InstallHook(std::uintptr_t offset, const std::uint8_t* signature, std::size_t length, void* detour,
                           void** trampoline, const char* label) {
    // A co-op hook: created now, enabled only while co-op is on.
    constexpr bool kCoopHook = true;
    return InstallDetour(offset, signature, length, detour, trampoline, label, kCoopHook);
}

bool kh2coop::InstallHookAlways(std::uintptr_t offset, const std::uint8_t* signature, std::size_t length, void* detour,
                                 void** trampoline, const char* label) {
    // An always-on hook: enabled as soon as it is created.
    constexpr bool kCoopHook = false;
    return InstallDetour(offset, signature, length, detour, trampoline, label, kCoopHook);
}

bool kh2coop::CoopOn() {
    return g_coopOn;
}

void* kh2coop::GameWindow() {
    const std::uintptr_t base = GameBase();
    if (!base) return nullptr;
    const HWND own = *reinterpret_cast<const volatile HWND*>(base + 0x8BBCB8);  // see kGameOwnWindow
    return own && IsWindow(own) ? own : nullptr;
}

void* kh2coop::TrueForegroundWindow() {
    const GetForegroundWindowFn query = g_origGetForegroundWindow ? g_origGetForegroundWindow : &::GetForegroundWindow;
    return query();
}

void kh2coop::AskCoop(bool enable, const char* reason) {
    const bool changes = enable != g_coopRequested;
    if (changes) LogLine("co-op: switching %s at the next frame (%s)", enable ? "on" : "off", reason);
    g_coopRequested = enable;
    g_coopReason = reason;
}

namespace {

constexpr std::size_t kLogBufferBytes = 4u << 20;  // 323 lines/s x 150 B x 30 s = 1.5 MB was the worst seen

// The folder of `module`'s file, `up` folders higher.
std::wstring FolderOf(HMODULE module, int up = 0) {
    wchar_t path[MAX_PATH];
    if (!PathBesideModule(module, L"", path)) return {};
    std::wstring folder(path);
    for (int k = 0; k <= up; ++k) folder.erase((std::min)(folder.find_last_of(L"\\/"), folder.size()));
    return folder;
}

// Mods Manager's Build empties the mod folder, so its package logs into the game folder; empty: beside the DLL.
std::wstring GameLogFolder() {
    // The marker's name alone: its path may hold letters InstallReadPackage can't open.
    std::error_code error;
    if (!std::filesystem::exists(std::filesystem::path(FolderOf(g_thisModule, 1)) / kPackageMarker, error)) return {};
    const std::wstring folder = FolderOf(nullptr) + L"\\KH2 Coop logs";
    return CreateDirectoryW(folder.c_str(), nullptr) || GetLastError() == ERROR_ALREADY_EXISTS ? folder : std::wstring();
}

// What the log's filter needs to know before the first line (log_private.hpp).
void PrepareLogFilter() {
    char whole[4] = {};
    g_logPrivate = !(GetEnvironmentVariableA("KH2COOP_LOG_PRIVATE", whole, sizeof(whole)) > 0 && whole[0] == '0');
    for (int b = 0; b < 256; ++b) log_private::g_leadByte[b] = IsDBCSLeadByte(static_cast<BYTE>(b)) != FALSE;
    const auto add = [](const char* label, const wchar_t* path) {
        for (const UINT page : {static_cast<UINT>(CP_UTF8), static_cast<UINT>(CP_ACP)}) {  // %ls and the ...A functions
            char text[3 * MAX_PATH] = {};
            WideCharToMultiByte(page, 0, path, -1, text, sizeof(text), nullptr, nullptr);
            log_private::AddRoot(label, text);
        }
    };
    add("<game>", FolderOf(nullptr).c_str());
    add("<mod>", FolderOf(g_thisModule, 1).c_str());
    wchar_t path[MAX_PATH] = {};
    if (SHGetFolderPathW(nullptr, CSIDL_PERSONAL, nullptr, 0, path) == S_OK) add("<docs>", path);
    if (SHGetFolderPathW(nullptr, CSIDL_PROFILE, nullptr, 0, path) == S_OK) add("<user>", path);  // it may be moved out of Users
}

// Makes this run's log in `folder`; `lastCrash` gets the last run's log there if that run crashed.
bool OpenLogIn(const std::wstring& folder, std::wstring& lastCrash) {
    lastCrash = log_folder::LastCrash(folder);  // before our own file is made: it may take the same name
    if (!lastCrash.empty()) lastCrash = folder + L"\\" + lastCrash;
    // The process id in the name keeps several running game copies from overwriting one another's log.
    wchar_t fileName[48];
    swprintf_s(fileName, L"\\kh2coop_%lu.log", GetCurrentProcessId());
    // _SH_DENYNO lets outside tools read the log while the game is still writing it.
    g_logFile = _wfsopen((folder + fileName).c_str(), L"w", _SH_DENYNO);
    return g_logFile != nullptr;
}

void StartLogWriter() {
    // The background writer (switch KH2COOP_LOG_ASYNC, default on; 0 = every line is written and flushed on the thread that
    // logs it). Read from the environment only: the settings files need the log to report errors.
    char switchText[16] = {};
    const bool async = !(GetEnvironmentVariableA("KH2COOP_LOG_ASYNC", switchText, sizeof(switchText)) > 0 &&
                         switchText[0] == '0');
    if (!async) return;
    const int descriptor = _fileno(g_logFile);
    g_logHandle = descriptor >= 0 ? reinterpret_cast<HANDLE>(_get_osfhandle(descriptor)) : INVALID_HANDLE_VALUE;
    if (g_logHandle == INVALID_HANDLE_VALUE) return;
    auto* queue = new kh2coop::log_queue::LogQueue(
        kLogBufferBytes,
        [](const char* data, std::size_t length) {
            // Raw writes on the file's handle: no C runtime lock, so a thread ExitProcess ended can't leave one held.
            while (length) {
                DWORD written = 0;
                if (!WriteFile(g_logHandle, data, static_cast<DWORD>(length > 0x100000 ? 0x100000 : length), &written, nullptr) ||
                    written == 0)
                    return false;
                data += written;
                length -= written;
            }
            return true;
        },
        &LogStampText, true, 1000);
    if (!queue->Start()) {
        delete queue;
        kh2coop::LogLine("log: the background writer could not start; every line is written on the game's thread");
        return;
    }
    g_logQueue = queue;
    kh2coop::LogLine("log: async writer on (buffer %u MB x 2; KH2COOP_LOG_ASYNC=0 turns it off)",
        static_cast<unsigned>(kLogBufferBytes >> 20));
}

void OpenLog() {
    constexpr std::size_t kLogsKept = 20;
    PrepareLogFilter();
    std::wstring lastCrash;
    const std::wstring folder = GameLogFolder();
    if (!folder.empty() && OpenLogIn(folder, lastCrash)) {
        log_folder::KeepNewest(folder, kLogsKept);
    } else if (!OpenLogIn(FolderOf(g_thisModule), lastCrash)) {
        return;
    }
    StartLogWriter();
    if (g_logPrivate) LogLine("%s", log_private::kNoNames);
    if (!lastCrash.empty()) TellLastCrash(lastCrash.c_str());
}

template <typename Value>
Value ReadExeMemory(std::uintptr_t rva) {
    // volatile: the game changes these bytes behind our back.
    return *reinterpret_cast<const volatile Value*>(g_gameBase + rva);
}

DWORD WINAPI OnXInputGetState(DWORD userIndex, XINPUT_STATE* out);
bool InstallPadOverride();
bool StartVirtualPadSocket(int udpPort);

// Walks the exe's import table for one import, by name (or by ordinal when `function` is null). Returns its
// address-table slot, or null when the exe has no such import.
IMAGE_THUNK_DATA64* FindImportSlot(const char* module, const char* function, WORD ordinal) {
    auto* const base = reinterpret_cast<std::uint8_t*>(g_gameBase);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    const IMAGE_DATA_DIRECTORY& imports = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_IMPORT];
    auto* descriptor = reinterpret_cast<const IMAGE_IMPORT_DESCRIPTOR*>(base + imports.VirtualAddress);
    IMAGE_THUNK_DATA64* located = nullptr;
    for (; descriptor->Name != 0 && !located; ++descriptor) {
        if (_stricmp(reinterpret_cast<const char*>(base + descriptor->Name), module) != 0) continue;
        auto* names = reinterpret_cast<const IMAGE_THUNK_DATA64*>(base + descriptor->OriginalFirstThunk);
        auto* slots = reinterpret_cast<IMAGE_THUNK_DATA64*>(base + descriptor->FirstThunk);
        for (; names->u1.AddressOfData != 0 && !located; ++names, ++slots) {
            bool match;
            if (IMAGE_SNAP_BY_ORDINAL64(names->u1.Ordinal)) {
                match = !function && IMAGE_ORDINAL64(names->u1.Ordinal) == ordinal;
            } else {
                const auto* entry = reinterpret_cast<const IMAGE_IMPORT_BY_NAME*>(base + names->u1.AddressOfData);
                match = function && std::strcmp(entry->Name, function) == 0;
            }
            if (match) located = slots;
        }
    }
    return located;
}

// Points one import of the exe (by name, or by ordinal when `function` is null) from `module` at `replacement`.
// Returns the pointer that was there before, or null when no such import exists.
void* RedirectImportEntry(const char* module, const char* function, WORD ordinal, void* replacement) {
    IMAGE_THUNK_DATA64* slot = FindImportSlot(module, function, ordinal);
    if (slot == nullptr) return nullptr;
    DWORD previousProtection;
    VirtualProtect(&slot->u1.Function, sizeof(void*), PAGE_READWRITE, &previousProtection);
    void* const previous = reinterpret_cast<void*>(slot->u1.Function);
    slot->u1.Function = reinterpret_cast<ULONGLONG>(replacement);
    if (replacement == reinterpret_cast<void*>(OnXInputGetState)) {
        g_xinputImportEntry = reinterpret_cast<void**>(&slot->u1.Function);
    }
    VirtualProtect(&slot->u1.Function, sizeof(void*), previousProtection, &previousProtection);
    return previous;
}

// PAD=-2 (Keyboard in CO-OP CONFIG): the game sees no XInput controller at all.
DWORD WINAPI HookXInputNone(DWORD, XINPUT_STATE*) { return ERROR_DEVICE_NOT_CONNECTED; }

// The test pads (PadRead): {u32 'KXIN', u32 connected mask, 4 x {u32 packet, u16 buttons, u8 lt, rt,
// s16 lx, ly, rx, ry}}.
#pragma pack(push, 1)
struct TestPad { std::uint32_t packet; std::uint16_t buttons; std::uint8_t lt, rt; std::int16_t lx, ly, rx, ry; };
struct TestPads { std::uint32_t magic, connected; TestPad pad[4]; };
#pragma pack(pop)
const volatile TestPads* TestPadsView() {
    static const bool on = SettingInt("KH2COOP_DEBUG", 0) == 1 && SettingInt("KH2COOP_TEST_XINPUT", 0) == 1;
    static const volatile TestPads* view = nullptr;
    static ULONGLONG nextTry = 0;
    if (!on || view) return view;
    const ULONGLONG now = GetTickCount64();
    if (now < nextTry) return nullptr;
    nextTry = now + 1000;
    HANDLE map = OpenFileMappingW(FILE_MAP_READ, FALSE, L"kh2coop_test_xinput");
    if (!map) return nullptr;
    view = static_cast<const volatile TestPads*>(MapViewOfFile(map, FILE_MAP_READ, 0, 0, sizeof(TestPads)));
    CloseHandle(map);  // the view keeps the block alive
    if (view) LogLine("test pads: on (the bench's fake XInput pads replace the real ones in this DLL's pad reads)");
    return view;
}

// XInput's answer for the first pad; when it has no pad at all for good, the driver's.
DWORD FirstPadState(XInputGetStateFn read, XINPUT_STATE* out) {
    static const bool none = SettingInt("KH2COOP_DEBUG", 0) == 1 && SettingInt("KH2COOP_TEST_NO_XINPUT", 0) == 1;
    static kh2coop::pad_driver::Gone gone;
    static ULONGLONG nextLook = 0;    // asking for an empty slot takes long: once a second
    static bool others = false;
    const DWORD answer = none ? ERROR_DEVICE_NOT_CONNECTED : read(0, out);
    const ULONGLONG now = GetTickCount64();
    if (!gone.Lasts(answer != ERROR_SUCCESS, now)) return answer;
    if (!none && now >= nextLook) {
        nextLook = now + 1000;
        others = false;
        XINPUT_STATE other;
        for (DWORD slot = 1; slot < XUSER_MAX_COUNT && !others; ++slot) others = read(slot, &other) == ERROR_SUCCESS;
    }
    return !others && kh2coop::PadDriverRead(out, none) ? ERROR_SUCCESS : answer;
}

// Shows the game only the assigned physical pad, presented as controller 0; with none assigned, all of them.
DWORD WINAPI OnXInputGetState(DWORD userIndex, XINPUT_STATE* out) {
    InterlockedExchangeAdd(&g_xinputCallCount, 1);
    if (g_padFilterSlot < 0 && g_padSetting == -1 && !g_keyboardSeat) return userIndex == 0 ? FirstPadState(g_origXInputGetState, out) : g_origXInputGetState(userIndex, out);
    if (userIndex != 0) return ERROR_DEVICE_NOT_CONNECTED;
    if (g_padFilterSlot < 0) return ERROR_DEVICE_NOT_CONNECTED;
    if (g_padFilterSlot == 0) return FirstPadState(g_origXInputGetState, out);
    const DWORD realSlot = static_cast<DWORD>(g_padFilterSlot);
    return g_origXInputGetState(realSlot, out);
}


// The game's vibration goes to the pad this game reads (at start or given at run time), not to controller 0.
DWORD WINAPI OnXInputSetState(DWORD userIndex, XINPUT_VIBRATION* vibration) {
    const bool keyboard = g_keyboardSeat || g_padSetting == -2;
    const int slot = kh2coop::pad_seat::RumbleSlot(g_padFilterSlot, keyboard, userIndex);
    static int logged = -2;
    if (userIndex == 0 && slot != logged) {
        logged = slot;
        LogLine("rumble: the game's controller 0 vibration goes to XInput slot %d (-1 = none)", slot);
    }
    if (slot < 0) return ERROR_DEVICE_NOT_CONNECTED;
    return g_origXInputSetState(static_cast<DWORD>(slot), vibration);
}

// The window the game's pad reader (exe+0x134FF0) compares GetForegroundWindow() with: it reads no pad unless they match.
constexpr std::uintptr_t kGameOwnWindow = 0x8BBCB8;  // HWND, the game's main window (0 until it exists)

// Logs what the game is told whenever that changes, and says so when it isn't the game's own window.
HWND ToldWindow(HWND answer) {
    static HWND lastAnswer = reinterpret_cast<HWND>(-1), lastOwn = reinterpret_cast<HWND>(-1);
    const HWND own = ReadExeMemory<HWND>(kGameOwnWindow);
    if (answer == lastAnswer && own == lastOwn) return answer;
    lastAnswer = answer;
    lastOwn = own;
    wchar_t cls[64] = L"";
    if (answer) GetClassNameW(answer, cls, 64);
    LogLine("background input: the game is told its window is %p (%ls)%s", static_cast<void*>(answer), cls,
        own && answer != own ? ": NOT the game's own window, so its pad reader reads no pad" : "");
    return answer;
}

// Tells the game its window is always in front, so it keeps reading pad input. The pad reader compares the answer with
// the game's own main window (kGameOwnWindow), so that exact window is what we return (a launcher host's reparented
// child included). Only before that window exists does the real answer go through.
HWND WINAPI OnGetForegroundWindow() {
    // The keyboard seat (InputAssignSeat(-2)): this game must read no pad of any kind, but keep its own keyboard and mouse.
    // The pad reader (exe+0x134FF0) is the one place every pad route (XInput, Steam Input, DirectInput) is read through, and
    // it reads nothing while the answer here differs from the game's window; the exe has no other caller of this import (one
    // direct use, at exe+0x13501C). So the game is told another window is in front: the desktop, which is never the game's
    // own. Before the seat the answer is the game's own window.
    if (g_keyboardSeat) return GetDesktopWindow();
    HWND answer = static_cast<HWND>(kh2coop::GameWindow());
    if (!answer) answer = g_origGetForegroundWindow();
    return ToldWindow(answer);
}

// ISteamInput006 vtable slots, taken from the flat wrappers in the game's own steam_api64.dll
// (every SteamAPI_ISteamInput_* wrapper is: mov rax,[rcx]; jmp [rax+offset]).
constexpr int kSiSlotConnectedControllers = 0x30 / 8;
constexpr int kSiSlotControllerForPad = 0x130 / 8;
constexpr int kSiTableSize = 64;  // room for the highest slot of the 48 methods
void* g_siTable[kSiTableSize];

// Steam Input stand-ins: report zero connected controllers / no handle for any gamepad index.
int __fastcall ReportNoControllers(void*, std::uint64_t*) {
    return 0;
}
std::uint64_t __fastcall ReportNoControllerForIndex(void*, int) {
    return 0;
}

// Steam achievements (ACHIEVEMENTS is a personal setting): allowed by default; ACHIEVEMENTS=0 blocks them while co-op is
// set up in this game. The game requests ISteamUserStats with the version string below (the only one in the exe). The
// vtable slot numbers come from the flat wrappers in the game's own steam_api64.dll, as for Steam Input (MSVC places the
// float overload of each pair first). Unlocks, progress pop-ups and stat writes get a fake "success" reply and never reach
// Steam, so achievements driven by a stat cannot unlock either; reads and StoreStats go through.
constexpr char kStatsInterfaceName[] = "STEAMUSERSTATS_INTERFACE_VERSION012";
constexpr int kUsSlotSetStatFloat = 0x18 / 8;
constexpr int kUsSlotSetStatInt = 0x20 / 8;
constexpr int kUsSlotUpdateAvgRate = 0x28 / 8;
constexpr int kUsSlotSetAchievement = 0x38 / 8;
constexpr int kUsSlotProgress = 0x68 / 8;
constexpr int kUsTableSize = 64;  // room for the highest slot of the 45 methods (0x160 / 8)
void* g_usTable[kUsTableSize];
bool g_steamInputHidden = false;        // set by KH2COOP_XINPUT_ONLY=1
bool g_achievementsBlocked = false;     // decided in InstallAchievementGuard
bool g_statsRequested = false;          // the game asked for ISteamUserStats through our hook
volatile LONG g_unlocksSwallowed = 0, g_statWritesSwallowed = 0;

void* g_origStats[kUsTableSize];  // the genuine methods (achievements behave normally while co-op is off)

template <typename F>
F OriginalStatValue(int slot) {
    return reinterpret_cast<F>(g_origStats[slot]);
}

bool __fastcall SkipSetAchievement(void* object, const char* achievement) {
    using SetAchievementFn = bool(__fastcall*)(void*, const char*);
    if (CoopOn()) {
        InterlockedExchangeAdd(&g_unlocksSwallowed, 1);
        LogLine("achievements: blocked the unlock of \"%s\"", achievement ? achievement : "(null)");
        return true;
    }
    return OriginalStatValue<SetAchievementFn>(kUsSlotSetAchievement)(object, achievement);
}

bool __fastcall SkipAchievementProgress(void* object, const char* achievement, std::uint32_t current,
                                              std::uint32_t maximum) {
    using ProgressFn = bool(__fastcall*)(void*, const char*, std::uint32_t, std::uint32_t);
    if (!CoopOn()) return OriginalStatValue<ProgressFn>(kUsSlotProgress)(object, achievement, current, maximum);
    InterlockedExchangeAdd(&g_unlocksSwallowed, 1);
    LogLine("achievements: blocked the progress pop-up of \"%s\" (%u/%u)", achievement ? achievement : "(null)", current,
        maximum);
    return true;
}

// Swallows a stat write. Only the first 20 are logged, so a chatty game can't flood the log.
bool IsSuppressedStat(const char* stat) {
    constexpr LONG kLogLimit = 20;
    if (InterlockedIncrement(&g_statWritesSwallowed) <= kLogLimit) {
        LogLine("achievements: blocked a change of stat \"%s\"", stat ? stat : "(null)");
    }
    return true;
}

bool __fastcall SkipSetStatFloat(void* object, const char* stat, float value) {
    using StatFn = bool(__fastcall*)(void*, const char*, float);
    if (CoopOn()) return IsSuppressedStat(stat);
    return OriginalStatValue<StatFn>(kUsSlotSetStatFloat)(object, stat, value);
}

bool __fastcall SkipSetStatInt(void* object, const char* stat, std::int32_t value) {
    using StatFn = bool(__fastcall*)(void*, const char*, std::int32_t);
    if (CoopOn()) return IsSuppressedStat(stat);
    return OriginalStatValue<StatFn>(kUsSlotSetStatInt)(object, stat, value);
}

bool __fastcall SkipAvgRateStatUpdate(void* object, const char* stat, float count, double sessionLength) {
    using StatFn = bool(__fastcall*)(void*, const char*, float, double);
    if (CoopOn()) return IsSuppressedStat(stat);
    return OriginalStatValue<StatFn>(kUsSlotUpdateAvgRate)(object, stat, count, sessionLength);
}

// Gives the user-stats object a copy of its vtable whose write methods are our blockers.
void SuppressUserStatsObject(void* object, const char* version) {
    g_statsRequested = true;
    const bool knownVersion = std::strcmp(version, kStatsInterfaceName) == 0;
    if (!knownVersion) {
        LogLine("%s: unknown version, achievements NOT blocked", version);
        return;
    }
    void** realTable = *static_cast<void***>(object);
    if (realTable == g_usTable) return;  // already swapped
    std::memcpy(g_usTable, realTable, sizeof(g_usTable));
    std::memcpy(g_origStats, realTable, sizeof(g_origStats));
    struct Replacement {
        int index;
        void* detour;
    };
    const Replacement replacements[] = {
        {kUsSlotSetStatFloat, reinterpret_cast<void*>(SkipSetStatFloat)},
        {kUsSlotSetStatInt, reinterpret_cast<void*>(SkipSetStatInt)},
        {kUsSlotUpdateAvgRate, reinterpret_cast<void*>(SkipAvgRateStatUpdate)},
        {kUsSlotSetAchievement, reinterpret_cast<void*>(SkipSetAchievement)},
        {kUsSlotProgress, reinterpret_cast<void*>(SkipAchievementProgress)},
    };
    for (const Replacement& r : replacements) g_usTable[r.index] = r.detour;
    *static_cast<void***>(object) = g_usTable;
    LogLine("%s: achievements blocked while co-op is on (ACHIEVEMENTS=0 in kh2coop_player.ini; 1 allows them)", version);
}

// The Steam Input object keeps living, but with a copied vtable whose controller queries answer "none".
void HideSteamInputControllers(void* object, const char* version) {
    void** realTable = *static_cast<void***>(object);
    if (realTable == g_siTable) return;
    std::memcpy(g_siTable, realTable, sizeof(g_siTable));
    void* const noControllers = reinterpret_cast<void*>(ReportNoControllers);
    void* const noGamepad = reinterpret_cast<void*>(ReportNoControllerForIndex);
    g_siTable[kSiSlotConnectedControllers] = noControllers;
    g_siTable[kSiSlotControllerForPad] = noGamepad;
    *static_cast<void***>(object) = g_siTable;
    LogLine("%s: controller queries now report none", version);
}

// Detour for steam_api's interface factory, keyed on the version string: the user-stats object goes to SuppressUserStatsObject
// (unlocks become no-ops), the Steam Input object to HideSteamInputControllers.
void* __cdecl OnFindUserInterface(std::int32_t userId, const char* interfaceName) {
    void* object = g_origFindUserInterface(userId, interfaceName);
    if (!object || !interfaceName) return object;
    if (g_achievementsBlocked && std::strncmp(interfaceName, "STEAMUSERSTATS_INTERFACE_VERSION", 32) == 0) {
        SuppressUserStatsObject(object, interfaceName);
    }
    if (g_steamInputHidden && std::strncmp(interfaceName, "SteamInput", 10) == 0) {
        HideSteamInputControllers(object, interfaceName);
    }
    return object;
}

// IDirectInput8 vtable layout (dinput.h): slots 0-2 are IUnknown, 3 is CreateDevice, 4 is EnumDevices,
// ... 10 is ConfigureDevices.
using DirectInput8CreateFn = HRESULT(WINAPI*)(HINSTANCE, DWORD, REFIID, LPVOID*, LPUNKNOWN);
using EnumDevicesFn = HRESULT(STDMETHODCALLTYPE*)(void*, DWORD, LPDIENUMDEVICESCALLBACKW, LPVOID, DWORD);
constexpr int kDiSlotEnumDevices = 4;
constexpr int kDiTableSize = 11;
using CreateDeviceFn = HRESULT(STDMETHODCALLTYPE*)(void*,REFGUID,void**,LPUNKNOWN);
CreateDeviceFn g_origCreateDevice = nullptr;
bool g_dropDiPads = false;
// The second game on a PC (second_game.cpp) takes keys only while its window is really in front: the game reads its
// DirectInput keyboard whatever window is in front, so typing in the first game (or a chat) would move it too.
bool g_keysNeedFocus = false;
struct MouseHook {
    void* self;
    void* table[32];
};
MouseHook g_mouseHooks[8]{};
struct KeyboardHook {
    void* self;
    void* table[32];
};
KeyboardHook g_keyboardHooks[8]{};
using GetDeviceStateFn = HRESULT(STDMETHODCALLTYPE*)(void*, DWORD, void*);
using GetDeviceDataFn = HRESULT(STDMETHODCALLTYPE*)(void*, DWORD, LPDIDEVICEOBJECTDATA, LPDWORD, DWORD);
GetDeviceStateFn g_origKeyboardState = nullptr;
GetDeviceDataFn g_origKeyboardData = nullptr;
DirectInput8CreateFn g_origDirectInput8Create = nullptr;
EnumDevicesFn g_origEnumDevices = nullptr;
void* g_diTable[kDiTableSize];

struct EnumRelay {
    LPDIENUMDEVICESCALLBACKW gameCallback;
    LPVOID gameContext;
};

// Enumeration callback shared by the A and W interfaces (their structs differ only in the string fields, told apart by
// dwSize). Keyboards and mice go on to the game's own callback; every other device is logged and skipped, so the game
// never sees it.
BOOL CALLBACK AcceptGamepadDevice(LPCDIDEVICEINSTANCEW device, LPVOID context) {
    const auto* gameSide = static_cast<const EnumRelay*>(context);
    char productName[MAX_PATH];
    if (device->dwSize == sizeof(DIDEVICEINSTANCEW)) {
        WideCharToMultiByte(CP_UTF8, 0, device->tszProductName, -1, productName, sizeof(productName), nullptr, nullptr);
    } else {
        strcpy_s(productName, reinterpret_cast<LPCDIDEVICEINSTANCEA>(device)->tszProductName);
    }
    const BYTE type = GET_DIDEVICE_TYPE(device->dwDevType);
    const bool keep = type == DI8DEVTYPE_KEYBOARD || type == DI8DEVTYPE_MOUSE;
    LogLine("DirectInput device \"%s\" type 0x%02X: %s", productName, type, keep ? "kept" : "hidden");
    if (!keep) return DIENUM_CONTINUE;
    return gameSide->gameCallback(device, gameSide->gameContext);
}

HRESULT STDMETHODCALLTYPE OnEnumDevices(void* object, DWORD deviceType, LPDIENUMDEVICESCALLBACKW gameCallback,
                                          LPVOID gameContext, DWORD flags) {
    EnumRelay gameSide{gameCallback, gameContext};
    return g_origEnumDevices(object, deviceType, AcceptGamepadDevice, &gameSide, flags);
}

HRESULT STDMETHODCALLTYPE MouseNoAcquire(void*) { return DI_OK; }
HRESULT STDMETHODCALLTYPE MouseNoState(void*,DWORD size,void* data) {
    if(!data || size>4096) return DIERR_INVALIDPARAM;
    std::memset(data,0,size); return DI_OK;
}
HRESULT STDMETHODCALLTYPE MouseNoData(void*,DWORD,LPDIDEVICEOBJECTDATA,LPDWORD count,DWORD) {
    if(!count) return DIERR_INVALIDPARAM;
    *count=0; return DI_OK;
}
HRESULT STDMETHODCALLTYPE MouseNoCoop(void*,HWND,DWORD) { return DI_OK; }

bool OurWindowInFront() {
    DWORD pid = 0;
    GetWindowThreadProcessId(static_cast<HWND>(kh2coop::TrueForegroundWindow()), &pid);
    return pid == GetCurrentProcessId();
}
// The keyboard gate (g_keysNeedFocus): with another window in front every key reads as up, and buffered presses
// are dropped (releases are kept, so no key stays held).
HRESULT STDMETHODCALLTYPE KeyboardFocusState(void* self, DWORD size, void* data) {
    const HRESULT hr = g_origKeyboardState(self, size, data);
    if (SUCCEEDED(hr) && data && size <= 4096 && !OurWindowInFront()) std::memset(data, 0, size);
    return hr;
}
HRESULT STDMETHODCALLTYPE KeyboardFocusData(void* self, DWORD itemSize, LPDIDEVICEOBJECTDATA items, LPDWORD count, DWORD flags) {
    const HRESULT hr = g_origKeyboardData(self, itemSize, items, count, flags);
    if (FAILED(hr) || !items || !count || itemSize < sizeof(DIDEVICEOBJECTDATA) || OurWindowInFront()) return hr;
    DWORD kept = 0;
    auto* bytes = reinterpret_cast<std::uint8_t*>(items);
    for (DWORD i = 0; i < *count; ++i) {
        auto* item = reinterpret_cast<DIDEVICEOBJECTDATA*>(bytes + i * itemSize);
        if (item->dwData & 0x80) continue;  // a press typed into another window
        if (kept != i) std::memmove(bytes + kept * itemSize, item, itemSize);
        ++kept;
    }
    *count = kept;
    return hr;
}
HRESULT STDMETHODCALLTYPE HookCreateDevice(void* self,REFGUID guid,void** out,LPUNKNOWN outer) {
    HRESULT result=g_origCreateDevice(self,guid,out,outer);
    // Windows SDK dinput.h GUID_SysMouse; compare in place without dxguid.lib.
    constexpr GUID mouse{0x6F1D2B60,0xD5A0,0x11CF,{0xBF,0xC7,0x44,0x45,0x53,0x54,0,0}};
    if(SUCCEEDED(result) && out && *out && std::memcmp(&guid,&mouse,sizeof(GUID))==0) {
        for(auto& entry:g_mouseHooks) {
            if(entry.self && entry.self!=*out) continue;
            auto table=*static_cast<void***>(*out);
            if(table==entry.table) break;
            // The game still gets a valid mouse COM object, with neutral
            // state and successful no-op acquire/cooperative-level methods.
            using Unacquire=HRESULT(STDMETHODCALLTYPE*)(void*);
            reinterpret_cast<Unacquire>(table[8])(*out);
            entry.self=*out; std::memcpy(entry.table,table,sizeof(entry.table));
            entry.table[7]=entry.table[8]=entry.table[25]=reinterpret_cast<void*>(MouseNoAcquire);
            entry.table[9]=reinterpret_cast<void*>(MouseNoState);
            entry.table[10]=reinterpret_cast<void*>(MouseNoData);
            entry.table[13]=reinterpret_cast<void*>(MouseNoCoop);
            *static_cast<void***>(*out)=entry.table;
            LogLine("DirectInput mouse: neutralized (controllers remain active)");
            break;
        }
    }
    constexpr GUID keyboard{0x6F1D2B61,0xD5A0,0x11CF,{0xBF,0xC7,0x44,0x45,0x53,0x54,0,0}};  // GUID_SysKeyboard
    if(g_keysNeedFocus && SUCCEEDED(result) && out && *out && std::memcmp(&guid,&keyboard,sizeof(GUID))==0) {
        for(auto& entry:g_keyboardHooks) {
            if(entry.self && entry.self!=*out) continue;
            auto table=*static_cast<void***>(*out);
            if(table==entry.table) break;
            if(!g_origKeyboardState) g_origKeyboardState=reinterpret_cast<GetDeviceStateFn>(table[9]);
            if(!g_origKeyboardData) g_origKeyboardData=reinterpret_cast<GetDeviceDataFn>(table[10]);
            entry.self=*out; std::memcpy(entry.table,table,sizeof(entry.table));
            entry.table[9]=reinterpret_cast<void*>(KeyboardFocusState);
            entry.table[10]=reinterpret_cast<void*>(KeyboardFocusData);
            *static_cast<void***>(*out)=entry.table;
            LogLine("keyboard: the game's DirectInput keyboard only reads keys while this window is in front");
            break;
        }
    }
    return result;
}

HRESULT WINAPI OnDirectInput8Create(HINSTANCE module, DWORD version, REFIID iid, LPVOID* out, LPUNKNOWN outer) {
    const HRESULT hr = g_origDirectInput8Create(module, version, iid, out, outer);
    if (FAILED(hr) || !out || !*out) return hr;
    void*** const objectTable = static_cast<void***>(*out);
    void** const realTable = *objectTable;
    if (realTable != g_diTable) {
        // First object seen: keep a copy and remember the real methods we may replace.
        std::memcpy(g_diTable, realTable, sizeof(g_diTable));
        g_origEnumDevices = reinterpret_cast<EnumDevicesFn>(realTable[kDiSlotEnumDevices]);
        if (g_dropDiPads) g_diTable[kDiSlotEnumDevices] = reinterpret_cast<void*>(OnEnumDevices);
        g_origCreateDevice = reinterpret_cast<CreateDeviceFn>(realTable[3]);
        if (g_keysNeedFocus) g_diTable[3] = reinterpret_cast<void*>(HookCreateDevice);
    }
    *objectTable = g_diTable;
    LogLine("DirectInput8Create: hide pads %d", g_dropDiPads);
    return hr;
}

// One import patch serves both the Steam Input hiding and the achievement block: patching twice would hand back our own
// detour as the "real" function.
bool InstallSteamInterfaceHooks() {
    if (g_origFindUserInterface) return true;
    void* previous = RedirectImportEntry("steam_api64.dll", "SteamInternal_FindOrCreateUserInterface", 0,
                                 reinterpret_cast<void*>(OnFindUserInterface));
    g_origFindUserInterface = reinterpret_cast<FindUserInterfaceFn>(previous);
    return static_cast<bool>(g_origFindUserInterface);
}

// The block applies only when co-op is configured for this game: a partner (PEER) is set and, unless that partner is
// reached over Steam, a link port too. With neither (say kh2coop.ini renamed to play plain KH2) achievements stay
// untouched. A game started without a PEER can still host or join from the title's ONLINE menu, so it is set up for
// them too: the block only acts while co-op is on.
void InstallAchievementGuard() {
    char peerText[64];
    bool configured = true;
    if (PartnerSetting(peerText, sizeof(peerText))) {
        configured = _strnicmp(peerText, "steam", 5) == 0 || SettingInt("KH2COOP_LISTEN", 0) > 0;
    }
    if (!configured) {
        LogLine("achievements: as normal (co-op isn't set up in this game)");
        return;
    }
    const bool allowedByPlayer = SettingInt("KH2COOP_ACHIEVEMENTS", 1) == 1;
    if (allowedByPlayer) {
        LogLine("achievements: allowed (ACHIEVEMENTS=1)");
        return;
    }
    const bool hooked = InstallSteamInterfaceHooks();
    g_achievementsBlocked = hooked;
    const char* verdict = hooked ? "will be blocked while co-op is on (ACHIEVEMENTS=0)"
                                  : "NOT blocked: Steam import not found";
    LogLine("achievements: %s", verdict);
}

// One-time sanity check about a minute in (frame 3600): did the game reach Steam through our detour?
void RunAchievementFrame() {
    constexpr std::uint64_t kCheckFrame = 3600;
    if (!g_achievementsBlocked || g_frameCounter != kCheckFrame) return;
    if (g_statsRequested) return;
    LogLine("achievements: WARNING the game hasn't asked Steam for its achievements through our hook yet");
}

// BACKGROUND input: the game reads its pad while its window is not in front (OnGetForegroundWindow). A plain import
// swap, so it can also be done (and undone) while the game runs.
bool g_backgroundHooked = false;
bool g_backgroundByUs = false;  // InputAssignSeat put it in (the player's BACKGROUND setting was off): it takes it out again

bool InstallBackgroundInput() {
    if (g_backgroundHooked) return true;
    g_origGetForegroundWindow = &::GetForegroundWindow;  // the hook answers through it from its first call on
    void* before = RedirectImportEntry("USER32.dll", "GetForegroundWindow", 0, reinterpret_cast<void*>(OnGetForegroundWindow));
    g_backgroundHooked = before != nullptr;
    g_origGetForegroundWindow = before ? reinterpret_cast<GetForegroundWindowFn>(before) : nullptr;
    LogLine("background input: %s", g_backgroundHooked ? "hooked" : "import NOT FOUND");
    return g_backgroundHooked;
}

void RemoveBackgroundInput() {
    if (!g_backgroundHooked) return;
    // g_origGetForegroundWindow stays set: the hook may still be running on another thread, and TrueForegroundWindow uses it.
    RedirectImportEntry("USER32.dll", "GetForegroundWindow", 0, reinterpret_cast<void*>(g_origGetForegroundWindow));
    g_backgroundHooked = false;
    LogLine("background input: unhooked again");
}

// KH2COOP_VPAD: open the loopback socket for test scripts and put the collector override in.
void SetUpVirtualPad() {
    const int udpPort = SettingInt("KH2COOP_VPAD", 0);
    if (udpPort <= 0) return;
    const bool listening = StartVirtualPadSocket(udpPort);
    LogLine("virtual pad on 127.0.0.1:%d: %s", udpPort, listening ? "listening" : "FAILED");
    if (listening) InstallPadOverride();
    // Exclusive test input only changes the selected source, not the installed Steam / DirectInput / window hooks; the
    // normal launch path below runs as well.
}

// PAD=-2 (keyboard only): no XInput slot answers at all.
void HideXInputPads() {
    const bool hooked = RedirectImportEntry("XINPUT1_4.dll", nullptr, 2, reinterpret_cast<void*>(HookXInputNone)) != nullptr;
    LogLine("pad filter: keyboard only (XInput %s; Steam Input and DirectInput pads hidden)", hooked ? "answers no controller" : "import NOT FOUND");
}

// PAD=0..3: the game sees only that physical pad, presented as controller 0.
void FilterToOnePad(int slot) {
    void* const previous = RedirectImportEntry("XINPUT1_4.dll", nullptr, 2, reinterpret_cast<void*>(OnXInputGetState));
    g_origXInputGetState = reinterpret_cast<XInputGetStateFn>(previous);
    if (g_origXInputGetState) g_padFilterSlot = slot;
    LogLine("pad filter: XInput slot %d -> game slot 0 (%s)", slot, g_origXInputGetState ? "hooked" : "import NOT FOUND");
    // The raw-record override also drops the keyboard, because the game's key bindings land in those same records. A pad
    // picked in kh2coop_player.ini keeps the keyboard with the XInput filter alone; a launcher that sets KH2COOP_PAD gets
    // the override. KH2COOP_PAD_ONLY=0 / 1 overrides either.
    char launcherValue[8];
    const bool setByLauncher = GetEnvironmentVariableA("KH2COOP_PAD", launcherValue, sizeof(launcherValue)) > 0;
    const bool padOnly = SettingInt("KH2COOP_PAD_ONLY", setByLauncher ? 1 : 0) == 1;
    LogLine("pad filter: %s", padOnly ? "the pad only (raw records rewritten)" : "XInput filter only (the keyboard still works)");
    if (g_padFilterSlot >= 0 && padOnly) InstallPadOverride();
}

void HookDirectInput() {
    void* const previous = RedirectImportEntry("DINPUT8.dll", "DirectInput8Create", 0, reinterpret_cast<void*>(OnDirectInput8Create));
    g_origDirectInput8Create = reinterpret_cast<DirectInput8CreateFn>(previous);
    LogLine("DirectInput filtering: %s", g_origDirectInput8Create ? "hooked" : "import NOT FOUND");
}

void EnableInputInterception() {
    SetUpVirtualPad();
    const int pad = SettingInt("KH2COOP_PAD", -1);
    g_padSetting = pad;
    g_origXInputSetState = reinterpret_cast<XInputSetStateFn>(
        RedirectImportEntry("XINPUT1_4.dll", nullptr, 3, reinterpret_cast<void*>(OnXInputSetState)));
    if (!g_origXInputSetState) LogLine("rumble: the XInput vibration import was not found, so vibration stays on controller 0");
    // PAD=-2 is keyboard only: besides the XInput answer, Steam Input and DirectInput pads are hidden as with
    // XINPUT_ONLY (keyboard and mouse untouched), so this game ignores every controller. On a PC running two games,
    // one plays on the keyboard while the other takes a controller.
    const bool keyboardOnly = pad == -2;
    if (keyboardOnly) HideXInputPads();
    if (pad >= 0 && pad < static_cast<int>(XUSER_MAX_COUNT)) FilterToOnePad(pad);
    if (const IMAGE_THUNK_DATA64* entry = pad == -1 ? FindImportSlot("XINPUT1_4.dll", nullptr, 2) : nullptr) {
        g_origXInputGetState = reinterpret_cast<XInputGetStateFn>(entry->u1.Function);
        RedirectImportEntry("XINPUT1_4.dll", nullptr, 2, reinterpret_cast<void*>(OnXInputGetState));
    }
    g_dropDiPads = SettingInt("KH2COOP_XINPUT_ONLY", 0) == 1 || keyboardOnly;
    if (g_dropDiPads) {
        const bool hidden = InstallSteamInterfaceHooks();
        g_steamInputHidden = hidden;
        LogLine("hide Steam Input: %s", hidden ? "hooked" : "import NOT FOUND");
    }
    g_keysNeedFocus = SettingInt("KH2COOP_KEYBOARD_FOCUS", kh2coop::SecondGameIsGuest() ? 1 : 0) == 1;
    if (g_dropDiPads || g_keysNeedFocus) HookDirectInput();
    if (SettingInt("KH2COOP_BACKGROUND", 1) == 1) InstallBackgroundInput();
}

// XInput buttons to the game's raw button word, which follows the PS2 pad's bit order. Confirmed: A, B, X, D-pad down,
// Start, Back, LB, R3. The other bits follow the same order (unconfirmed).
std::uint16_t MapPadButtonsToKh2(const XINPUT_GAMEPAD& pad) {
    struct Mapping {
        WORD xinput;
        std::uint16_t kh2;
    };
    static const Mapping kMappings[] = {
        {XINPUT_GAMEPAD_BACK, 0x0001},
        {XINPUT_GAMEPAD_LEFT_THUMB, 0x0002},
        {XINPUT_GAMEPAD_RIGHT_THUMB, 0x0004},
        {XINPUT_GAMEPAD_START, 0x0008},
        {XINPUT_GAMEPAD_DPAD_UP, 0x0010},
        {XINPUT_GAMEPAD_DPAD_RIGHT, 0x0020},
        {XINPUT_GAMEPAD_DPAD_DOWN, 0x0040},
        {XINPUT_GAMEPAD_DPAD_LEFT, 0x0080},
        {XINPUT_GAMEPAD_LEFT_SHOULDER, 0x0400},
        {XINPUT_GAMEPAD_RIGHT_SHOULDER, 0x0800},
        {XINPUT_GAMEPAD_Y, 0x1000},
        {XINPUT_GAMEPAD_B, 0x2000},
        {XINPUT_GAMEPAD_A, 0x4000},
        {XINPUT_GAMEPAD_X, 0x8000},
    };
    std::uint16_t word = 0;
    for (const Mapping& m : kMappings) {
        if (pad.wButtons & m.xinput) word |= m.kh2;
    }
    // The triggers are analog in XInput but plain bits here.
    if (pad.bLeftTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD) word |= 0x0100;   // L2
    if (pad.bRightTrigger > XINPUT_GAMEPAD_TRIGGER_THRESHOLD) word |= 0x0200;  // R2
    return word;
}

// A signed XInput stick axis (+Y is up) as the PS2-style byte: 0x80 at rest, 0 for up / left, 255 for down / right.
// Values strictly inside the dead zone read as centred.
std::uint8_t MapStickAxisToKh2(SHORT value, SHORT deadzone, bool invert) {
    if (value > -deadzone && value < deadzone) return 0x80;
    const int level = (value + 32768) >> 8;
    return static_cast<std::uint8_t>(invert ? 255 - level : level);
}

// Scripted test pad (KH2COOP_VPAD=<udp port>): a test script on this PC sends datagrams to 127.0.0.1:<port>
// holding "KH2V", u16 KH2 buttons, then u8 right X, right Y, left X, left Y (PS2 layout, 0x80 = centre). Raw
// slot 0 then carries that state instead of a physical pad. With no datagram for 30 frames the state reads as
// neutral, so a crashed script cannot leave a button held down.
SOCKET g_testPadSocket = INVALID_SOCKET;
std::uint8_t g_testPadState[6] = {0, 0, 0x80, 0x80, 0x80, 0x80};
std::uint32_t g_testPadAge = 1000;  // collector calls since the last datagram
bool g_testPadFallback = false;    // opt-in: return control to the physical pad after a bot goes idle
bool g_testPadOwnInput = false;    // with the fallback and KH2COOP_PAD_ONLY=0: the game's own input then, plus the pad

std::uint16_t g_testPadLatched = 0;   // buttons shown down for one poll after a press and its release came in one drain
std::uint32_t g_testPadLatchCount = 0;

// Drains every queued datagram; the newest valid one wins. The age counter ticks once per call. A button pressed and
// released again within one drain (a frame that takes longer than the tap: a stall) would never reach the game, so it is
// shown down for this poll and let go at the next one.
void ReadVirtualPadDatagrams() {
    g_testPadAge += 1;
    if (g_testPadLatched) {
        std::uint16_t held = 0;
        std::memcpy(&held, g_testPadState, sizeof(held));
        held = static_cast<std::uint16_t>(held & ~g_testPadLatched);
        std::memcpy(g_testPadState, &held, sizeof(held));
        g_testPadLatched = 0;
    }
    std::uint16_t pressedInDrain = 0;
    bool any = false;
    char datagram[64];
    for (;;) {
        const int received = recv(g_testPadSocket, datagram, sizeof(datagram), 0);
        if (received <= 0) break;
        const bool valid = received >= 10 && std::memcmp(datagram, "KH2V", 4) == 0;
        if (!valid) continue;
        std::memcpy(g_testPadState, datagram + 4, 6);
        std::uint16_t buttons = 0;
        std::memcpy(&buttons, datagram + 4, sizeof(buttons));
        pressedInDrain = static_cast<std::uint16_t>(pressedInDrain | buttons);
        any = true;
        g_testPadAge = 0u;
    }
    if (any) {
        std::uint16_t newest = 0;
        std::memcpy(&newest, g_testPadState, sizeof(newest));
        const std::uint16_t lost = static_cast<std::uint16_t>(pressedInDrain & ~newest);
        if (lost) {
            newest = static_cast<std::uint16_t>(newest | lost);
            std::memcpy(g_testPadState, &newest, sizeof(newest));
            g_testPadLatched = lost;
            if (g_testPadLatchCount++ < 50)
                LogLine("virtual pad: buttons %04X were pressed and let go between two polls: shown down for one poll",
                    lost);
        }
    }
    // KH2COOP_VPAD_LOG=1: logs every change of the virtual pad's buttons, to tell a script's press from what the game made
    // of it.
    static const bool logChanges = SettingInt("KH2COOP_VPAD_LOG", 0) == 1;
    static std::uint16_t previousButtons = 0;
    std::uint16_t current = 0;
    std::memcpy(&current, g_testPadState, sizeof(current));
    if (logChanges && current != previousButtons) LogLine("virtual pad: buttons %04X", current);
    previousButtons = current;
}

// Binds the non-blocking loopback UDP socket the test scripts talk to.
bool StartVirtualPadSocket(int udpPort) {
    g_testPadFallback = SettingInt("KH2COOP_VPAD_FALLBACK", 0) == 1;
    // A person plays a game that has a scripted pad: VPAD_FALLBACK=1 with PAD_ONLY=0 hands back the game's own input once
    // the script's pad goes quiet (the keyboard, as in a normal start) with the assigned pad added on top (AddPadToOwnInput).
    // The fallback alone rewrites the records from that pad, and that drops the keyboard.
    g_testPadOwnInput = g_testPadFallback && SettingInt("KH2COOP_PAD_ONLY", 1) == 0;
    WSADATA startup;
    if (WSAStartup(MAKEWORD(2, 2), &startup) != 0) return false;
    const SOCKET opened = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    g_testPadSocket = opened;
    if (opened == INVALID_SOCKET) return false;
    u_long enableNonBlocking = 1;
    ioctlsocket(opened, FIONBIO, &enableNonBlocking);
    sockaddr_in loopback{};
    loopback.sin_family = AF_INET;
    loopback.sin_port = htons(static_cast<u_short>(udpPort));
    loopback.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(opened, reinterpret_cast<const sockaddr*>(&loopback), sizeof(loopback)) != SOCKET_ERROR) return true;
    closesocket(opened);
    g_testPadSocket = INVALID_SOCKET;
    return false;
}

// Button injection (pause sync): these bits are OR-ed into raw slot 0 for a few frames. When there is no
// controller filter and no scripted pad the hook runs "pass-through": the game's own input stays untouched
// and only the injected bits are added.
bool g_injectOnly = false;
FramePulse g_injectPulse;

std::uint16_t g_padBlocks[kPadOwners] = {};  // PadBlock: the buttons each feature clears in raw slot 0
volatile std::uint16_t g_blockedHeld = 0;  // the blocked buttons the player held in the latest read (PadBlockedHeld)

void InjectInputBlock(void* inputBlock) {
    std::uint8_t* const pad0 = static_cast<std::uint8_t*>(inputBlock) + 0x18;
    std::uint16_t blocked = 0;
    for (const std::uint16_t bits : g_padBlocks) blocked |= bits;
    if (blocked != 0) blocked = PadBlockMerge(g_padBlocks, LostLinkMenuUp(), GameOverScreenUp());
    g_blockedHeld = static_cast<std::uint16_t>(*reinterpret_cast<const std::uint16_t*>(pad0) & blocked);
    if (blocked != 0) {
        // Slot layout: u16 buttons, right stick X/Y (camera), left stick X/Y (movement). Only the buttons and the left
        // stick are cleared; the camera stays free so a downed player can still look around.
        *reinterpret_cast<std::uint16_t*>(pad0) &= static_cast<std::uint16_t>(~blocked);
        if (blocked != 0x0008) std::memset(pad0 + 4, 0x80, 2);  // a Start-only block (pause_sync's cutscene guard) leaves the stick alone
    }
    if (const auto pulse = g_injectPulse.Read(g_frameCounter)) *reinterpret_cast<std::uint16_t*>(pad0) |= pulse;
}

// Where raw slot 0 takes its state from this frame.
struct SlotSource {
    bool virtualActive = false;  // a test script's virtual pad is sending
    bool connected = false;      // a real pad answers in its XInput slot
    XINPUT_STATE xinput{};
};

void ChooseSlotSource(SlotSource& src) {
    const bool haveSocket = g_testPadSocket != INVALID_SOCKET;
    if (haveSocket) ReadVirtualPadDatagrams();
    // A physical pad is read unless a virtual pad is in charge (it can hand control back once its script goes idle).
    const bool readPhysical = !haveSocket || (g_testPadFallback && g_testPadAge >= 30);
    if (readPhysical && g_padFilterSlot >= 0) {
        const DWORD slot = static_cast<DWORD>(g_padFilterSlot);
        src.connected = (slot == 0 && !TestPadsView() ? FirstPadState(XInputGetState, &src.xinput) : PadRead(slot, &src.xinput)) == ERROR_SUCCESS;
    }
    src.virtualActive = haveSocket && g_testPadAge < 30;
}

void LogSlotSource(const SlotSource& src, bool sourcePresent) {
    static int lastRoute = -1;
    const int route = src.virtualActive ? 2 : src.connected ? 1 : 0;
    if (route == lastRoute) return;
    lastRoute = route;
    const char* label = route == 2   ? "virtual pad"
                        : route == 1 ? "physical pad"
                                     : "DISCONNECTED";
    LogLine("controller routing: %s, assigned XInput %d; logical count %d, active raw 0", label, g_padFilterSlot,
        sourcePresent ? 1 : 0);
}

// The buttons and sticks (right X/Y, left X/Y) raw slot 0 gets from its source; they stay as passed in (nothing
// pressed, sticks centred) when no source is present.
void SlotZeroState(const SlotSource& src, std::uint16_t& buttons, std::uint8_t (&sticks)[4]) {
    if (src.virtualActive) {
        std::memcpy(&buttons, g_testPadState, 2);
        std::memcpy(sticks, g_testPadState + 2, 4);
    } else if (src.connected) {
        const XINPUT_GAMEPAD& pad = src.xinput.Gamepad;
        buttons = MapPadButtonsToKh2(pad);
        sticks[0] = MapStickAxisToKh2(pad.sThumbRX, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE, false);
        sticks[1] = MapStickAxisToKh2(pad.sThumbRY, XINPUT_GAMEPAD_RIGHT_THUMB_DEADZONE, true);
        sticks[2] = MapStickAxisToKh2(pad.sThumbLX, XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE, false);
        sticks[3] = MapStickAxisToKh2(pad.sThumbLY, XINPUT_GAMEPAD_LEFT_THUMB_DEADZONE, true);
    }
}

// Rewrites every raw record: slot 0 from the chosen source, the others neutral.
void WriteRawSlots(std::uint8_t* input, const SlotSource& src) {
    std::uint8_t* const firstRecord = input + 0x18;
    for (int slotNumber = 0; slotNumber < kRawPadSlots; ++slotNumber) {
        std::uint16_t held = 0;
        std::uint8_t axes[4] = {0x80, 0x80, 0x80, 0x80};
        if (slotNumber == 0) SlotZeroState(src, held, axes);
        std::uint8_t* const record = firstRecord + slotNumber * 0x44;
        std::memcpy(record, &held, 2);
        std::memcpy(record + 2, axes, 4);
    }
}

// The keyboard seat (InputAssignSeat(-2)): the game's own keyboard and mouse stay as the original collector made them (the
// player's key bindings, the mouse camera and buttons, every action), because the pads are removed at their source (the
// foreground answer in OnGetForegroundWindow), not by rewriting the records. Only a game whose window is not the real
// foreground one reads nothing: the other game on this PC shares the Windows session, so its keys and its mouse must not
// act here (the DirectInput keyboard and mouse are read in the background too, and the device objects were made before
// the seat, so the guest's device gate can't be put on them now: all records go neutral instead).
void KeyboardSeatInput(std::uint8_t* input) {
    // One logical controller, raw slot 0, always: the game ignores the first key after every pause without it. The pad
    // reader that normally sets the connected byte (+0x1F, which exe+0x39BBE0 wants to be exactly 1) is skipped for this
    // seat, so it is set here.
    *reinterpret_cast<std::int32_t*>(input + 0x14) = 1;
    *reinterpret_cast<std::int32_t*>(input + 0x129C) = 0;
    input[0x18 + 0x1F] = 1;
    if (!OurWindowInFront()) {
        const SlotSource nothing;
        WriteRawSlots(input, nothing);
    }
}

// Own input (g_testPadOwnInput): the records stay as the game made them (its key bindings, the keyboard), and the assigned
// pad as this DLL reads it is added on top: its buttons OR-ed into raw slot 0, a stick out of its dead zone in place of
// the record's. The pad the game reads by itself lands there too, so a pad seen twice changes nothing.
void AddPadToOwnInput(std::uint8_t* input, const SlotSource& src) {
    std::uint16_t buttons = 0;
    std::uint8_t sticks[4] = {0x80, 0x80, 0x80, 0x80};
    SlotZeroState(src, buttons, sticks);
    std::uint8_t* const record = input + 0x18;
    std::uint16_t held = 0;
    std::memcpy(&held, record, 2);
    held = static_cast<std::uint16_t>(held | buttons);
    std::memcpy(record, &held, 2);
    for (int axis = 0; axis < 4; ++axis)
        if (sticks[axis] != 0x80) record[2 + axis] = sticks[axis];
    if (*reinterpret_cast<std::int32_t*>(input + 0x14) < 1) *reinterpret_cast<std::int32_t*>(input + 0x14) = 1;
}

void __fastcall OnInputCollect(void* inputBlock) {
    g_origCollector(inputBlock);
    if (g_injectOnly) {
        InjectInputBlock(inputBlock);
        SceneGuardInput(inputBlock);
        return;
    }
    SlotSource src;
    ChooseSlotSource(src);
    std::uint8_t* const bytes = static_cast<std::uint8_t*>(inputBlock);
    if (g_testPadOwnInput) {
        static int ownInputShown = -1;
        if (ownInputShown != (src.virtualActive ? 0 : 1)) {
            ownInputShown = src.virtualActive ? 0 : 1;
            LogLine("controller routing: %s", src.virtualActive ? "virtual pad" : "the game's own input (the keyboard) plus the assigned pad");
        }
        if (!src.virtualActive) {
            if (src.connected) AddPadToOwnInput(static_cast<std::uint8_t*>(inputBlock), src);
            InjectInputBlock(inputBlock);
            SceneGuardInput(inputBlock);
            return;
        }
    }
    if (g_keyboardSeat && !src.virtualActive) {
        // Keyboard and mouse as the game made them; a test script's virtual pad still takes the records over below.
        KeyboardSeatInput(bytes);
        InjectInputBlock(inputBlock);
        SceneGuardInput(inputBlock);
        return;
    }
    const bool sourcePresent = src.virtualActive || src.connected;
    // The original collector can switch +0x129C to a different native Steam / DirectInput device, and replacing the raw
    // bytes alone would leave that metadata behind. Every filtered copy exposes exactly one logical pad: raw slot 0.
    *reinterpret_cast<std::int32_t*>(bytes + 0x14) = sourcePresent ? 1 : 0;
    *reinterpret_cast<std::int32_t*>(bytes + 0x129C) = 0;
    LogSlotSource(src, sourcePresent);
    WriteRawSlots(bytes, src);
    InjectInputBlock(inputBlock);
    SceneGuardInput(inputBlock);
}

bool g_collectorInstalled = false;

bool InstallPadOverride() {
    if (!g_collectorInstalled) {
        void* const detour = reinterpret_cast<void*>(OnInputCollect);
        void** const trampolineOut = reinterpret_cast<void**>(&g_origCollector);
        g_collectorInstalled = InstallHookAlways(kCollectorRva, kCollectorPrologue, sizeof(kCollectorPrologue), detour,
                                               trampolineOut, "InputCollector");
    }
    return g_collectorInstalled;
}

// Traces changes in the game's own input block: controller count, active slot, and each raw record.
void LogInputSlotTable() {
    const std::uintptr_t block = ReadExeMemory<std::uintptr_t>(kInputStatePtrRva);
    if (block == 0) return;
    const std::int32_t controllers = *reinterpret_cast<const volatile std::int32_t*>(block + 0x14);
    const std::int32_t activeSlot = *reinterpret_cast<const volatile std::int32_t*>(block + 0x129C);
    if (controllers != g_prevPadCount || activeSlot != g_prevActiveIdx) {
        LogLine("game input: controller count %d, active raw index %d", controllers, activeSlot);
        g_prevPadCount = controllers;
        g_prevActiveIdx = activeSlot;
    }
    for (int slotIndex = 0; slotIndex < kRawPadSlots; ++slotIndex) {
        std::uint8_t now[6];
        std::memcpy(now, reinterpret_cast<const void*>(block + 0x18 + slotIndex * 0x44), sizeof(now));
        if (std::memcmp(now, g_prevRawPads[slotIndex], sizeof(now)) == 0) continue;
        std::memcpy(g_prevRawPads[slotIndex], now, sizeof(now));
        const int buttons = now[0] | (now[1] << 8);
        LogLine("game raw slot %d: buttons 0x%04X right %02X,%02X left %02X,%02X", slotIndex, buttons, now[2], now[3], now[4],
            now[5]);
    }
}

}  // namespace

unsigned long kh2coop::PadRead(unsigned long slot, struct _XINPUT_STATE* state) {
    if (const volatile TestPads* t = TestPadsView()) {
        if (slot >= XUSER_MAX_COUNT || t->magic != 0x4E49584Bu || !((t->connected >> slot) & 1u)) return ERROR_DEVICE_NOT_CONNECTED;
        const volatile TestPad& p = t->pad[slot];
        *state = XINPUT_STATE {};
        state->dwPacketNumber = p.packet;
        state->Gamepad.wButtons = p.buttons;
        state->Gamepad.bLeftTrigger = p.lt;
        state->Gamepad.bRightTrigger = p.rt;
        state->Gamepad.sThumbLX = p.lx;
        state->Gamepad.sThumbLY = p.ly;
        state->Gamepad.sThumbRX = p.rx;
        state->Gamepad.sThumbRY = p.ry;
        return ERROR_SUCCESS;
    }
    return XInputGetState(slot, state);
}

namespace {

// Debug aid: reports which XInput slots hold a controller, and every button change on a connected slot.
void LogPadStates() {
    DWORD present = 0;
    for (DWORD slot = 0; slot < XUSER_MAX_COUNT; ++slot) {
        XINPUT_STATE pad{};
        if (PadRead(slot, &pad) != ERROR_SUCCESS) {
            g_prevPadButtons[slot] = 0;
            continue;
        }
        present |= 1u << slot;
        const WORD held = pad.Gamepad.wButtons;
        if (held == g_prevPadButtons[slot]) continue;
        LogLine("pad %lu buttons 0x%04X", slot, held);
        g_prevPadButtons[slot] = held;
    }
    if (present == g_connectedPadMask) return;
    const auto tag = [present](unsigned bit, const char* text) { return (present & bit) ? text : ""; };
    LogLine("pads connected: %s%s%s%s(mask 0x%lX)", tag(1, "0 "), tag(2, "1 "), tag(4, "2 "), tag(8, "3 "), present);
    g_connectedPadMask = present;
}

}  // namespace

bool kh2coop::PadInjectEnable() {
    if (!g_collectorInstalled) {
        // This game has no pad filter or virtual pad: it keeps its own input and only gets the injected bits added.
        g_injectOnly = true;
        InstallPadOverride();
    }
    return g_collectorInstalled;
}

// A second game runs on this PC: this game reads only its own seat (see common.hpp). The game thread calls it, as the input
// collector runs there. Every value is set before g_injectOnly turns the override on, so the collector never sees a
// half-made seat.
bool kh2coop::InputAssignSeat(int seat) {
    // What this start ran with, kept at the first re-seat so -1 can give it back.
    static bool saved = false, wasKeyboard = false, wasPassThrough = false, wasHooked = false;
    static int wasPad = -1, wasSetting = -1;
    if (seat < -2 || seat >= static_cast<int>(XUSER_MAX_COUNT)) {
        LogLine("input seat: %d is not a seat (0-3 a pad, -2 the keyboard, -1 as started)", seat);
        return false;
    }
    if (seat == -1) {
        if (!saved) return true;
        saved = false;
        g_padFilterSlot = wasPad;
        g_padSetting = wasSetting;
        g_keyboardSeat = wasKeyboard;
        MemoryBarrier();
        // A collector that was only put in for the seat has no pad of its own to go back to: pass-through, the game's input.
        g_injectOnly = wasHooked ? wasPassThrough : true;
        if (g_backgroundByUs) RemoveBackgroundInput();
        g_backgroundByUs = false;
        LogLine("input seat: back to what this start ran with (Controller %d)", wasSetting);
        return true;
    }
    if (!saved) {
        wasPad = g_padFilterSlot;
        wasSetting = g_padSetting;
        wasKeyboard = g_keyboardSeat;
        wasPassThrough = g_injectOnly;
        wasHooked = g_collectorInstalled;
    }
    if (!g_collectorInstalled) {
        g_injectOnly = true;  // a freshly hooked collector must not run the override before the seat is set
        if (!InstallPadOverride()) {
            LogLine("input seat: the input hook can't be installed: this game keeps reading every controller");
            return false;
        }
    }
    saved = true;
    // BACKGROUND input: with the player's setting off, only the game in front would read its pad.
    if (!g_backgroundHooked) g_backgroundByUs = InstallBackgroundInput();
    if (seat == -2 && !g_backgroundHooked) {
        // The keyboard seat takes the pads away through this import's answer (OnGetForegroundWindow): without it, every
        // controller would still move this game, so the seat is not taken.
        LogLine("input seat: keyboard seat NOT taken: the foreground-window import was not found, so this game keeps reading every controller");
        return false;
    }
    g_padFilterSlot = seat >= 0 ? seat : -1;  // -1: XInputGetState is not called; a pad hook made at start answers "none"
    g_padSetting = seat;
    g_keyboardSeat = seat == -2;
    MemoryBarrier();
    g_injectOnly = false;
    LogLine("input seat: %s", seat >= 0 ? "XInput slot only" : "keyboard only (the game is told another window is in front, so its pad reader reads no pad; its own keyboard and mouse bindings stay, only while this window is the real foreground one)");
    if (seat >= 0) LogLine("input seat: this game reads XInput slot %d only", seat);
    return true;
}

void kh2coop::PadBlock(PadOwner owner, std::uint16_t bits) {
    g_padBlocks[static_cast<unsigned>(owner)] = bits;
}
void kh2coop::PadBlockClearAll() {
    for (std::uint16_t& bits : g_padBlocks) bits = 0;
    g_blockedHeld = 0;
}
std::uint16_t kh2coop::PadBlockedHeld() { return g_blockedHeld; }
std::uint16_t kh2coop::PadBlockedByOthers(PadOwner self) {
    std::uint16_t others = 0;
    for (unsigned i = 0; i < kPadOwners; ++i)
        if (i != static_cast<unsigned>(self)) others |= g_padBlocks[i];
    return others;
}

void kh2coop::PadInject(std::uint16_t bits, int frames) { g_injectPulse.Set(bits, frames); }

// The game's PC code runs .NET code (clr.dll, loaded by the exe) on its task fibers, and the .NET runtime keeps the stack
// range of the thread it first ran on (the main stack): on a fiber whose stack lies below that range it sees a stack
// overflow (clr.dll+0x5F8AE0, probing its "guard" there) and the game ends. A 1 MB fiber made at a room load can take the
// first free space below the main stack once our allocations and short-lived threads have moved things. So the free
// address space just below the main thread's stack is reserved (address space only, no memory): later stacks go above it.
// Below OnInit's thread at once, and below the frames' thread from the first frame on, every half second, so a hole a
// thread leaves when it ends there is kept too. KH2COOP_STACK_GUARD=0 turns it off.
constexpr std::uintptr_t kBelowStackWindow = 0x10000000;  // 256 MB
void KeepStacksAboveMainStack(const char* when, bool quiet = false) {
    static const bool on = SettingInt("KH2COOP_STACK_GUARD", 1) != 0;
    if (!on) return;
    const auto* tib = reinterpret_cast<const NT_TIB*>(NtCurrentTeb());
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(tib->StackLimit, &mbi, sizeof(mbi))) return;
    const auto stackLow = reinterpret_cast<std::uintptr_t>(mbi.AllocationBase);
    if (!stackLow) return;
    const std::uintptr_t floor = stackLow > kBelowStackWindow + 0x10000 ? stackLow - kBelowStackWindow : 0x10000;
    unsigned long long reserved = 0;
    unsigned regions = 0;
    for (std::uintptr_t at = floor; at < stackLow && VirtualQuery(reinterpret_cast<void*>(at), &mbi, sizeof(mbi));) {
        const auto start = reinterpret_cast<std::uintptr_t>(mbi.BaseAddress);
        const std::uintptr_t end = start + mbi.RegionSize < stackLow ? start + mbi.RegionSize : stackLow;
        const std::uintptr_t from = (start + 0xFFFF) & ~static_cast<std::uintptr_t>(0xFFFF);
        if (mbi.State == MEM_FREE && end > from &&
            VirtualAlloc(reinterpret_cast<void*>(from), end - from, MEM_RESERVE, PAGE_NOACCESS)) {
            reserved += end - from;
            ++regions;
        }
        at = start + mbi.RegionSize;
    }
    if (quiet && !regions) return;
    LogLine("stack guard (%s): thread %lu's stack at %p: %llu KB of free address space below it kept for nothing else (%u "
        "regions), so the game's fibers are made above it", when, GetCurrentThreadId(), tib->StackBase,
        reserved >> 10, regions);
}

namespace {

// Whether the process was started with arguments, and with a Steam "Join Game" on a closed game (the host's connect text
// after the exe name). Never the arguments themselves: a launcher may pass a login there.
void LogLaunchArguments() {
    const wchar_t* commandLine = GetCommandLineW();
    const wchar_t* args = commandLine;
    if (const wchar_t* afterQuoted = std::wcsstr(commandLine, L".exe\"")) {
        args = afterQuoted + 5;
    } else if (const wchar_t* afterBare = std::wcsstr(commandLine, L".exe")) {
        args = afterBare + 4;
    }
    LogLine("started with arguments: %s, a join among them: %s", args[std::wcsspn(args, L" \t")] ? "yes" : "no",
        std::wcsstr(args, L"+kh2coop") ? "yes" : "no");
}

// The addresses in this DLL are the Steam build's; the exe's PE time stamp tells builds apart. Returns false (and
// clears g_gameBase) on any other exe, and tells the player: nothing else on screen would say why there is no co-op.
bool ExeBuildMatches() {
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(g_gameBase);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(g_gameBase + dos->e_lfanew);
    const DWORD stamp = nt->FileHeader.TimeDateStamp;
    if (const wchar_t* refusal = ExeRefusal(stamp)) {
        LogLine("kh2coop.dll works with the Steam version of the game only (exe time stamp %08lX), but this exe is %08lX%s: "
            "staying inactive.",
            kSteamExeStamp, static_cast<unsigned long>(stamp), stamp == kEpicExeStamp ? " (Epic Games Store)" : "");
        g_gameBase = 0;
        const auto show = [](void* text) -> DWORD {  // its own thread: the game goes on behind it
            MessageBoxW(nullptr, static_cast<const wchar_t*>(text), L"Kingdom Hearts 2: Multimix",
                MB_OK | MB_ICONINFORMATION | MB_TOPMOST | MB_SETFOREGROUND);
            return 0;
        };
        if (const HANDLE thread = CreateThread(nullptr, 0, show, const_cast<wchar_t*>(refusal), 0, nullptr)) CloseHandle(thread);
        return false;
    }
    LogLine("game build: Steam (exe time stamp %08lX)", static_cast<unsigned long>(stamp));
    return true;
}

// The game guards its file manager (exe+0x79CFC0, semaphore at +0x18) with a semaphore that it creates by name
// ("CFileMan", exe+0x1071DE), so every KH2 on one PC shares it. A game that is killed or crashes while it opens a file
// never gives it back (Windows frees a dead process's mutex, not a semaphore), and every other KH2 on that PC stops for
// good at its next file. Each game gets its own.
decltype(&CreateSemaphoreA) g_origCreateSemaphoreA = nullptr;
HANDLE WINAPI OnCreateSemaphoreA(LPSECURITY_ATTRIBUTES security, LONG initial, LONG maximum, LPCSTR name) {
    if (name && std::strcmp(name, "CFileMan") == 0) {
        LogLine("file lock: this game has its own, not the one every KH2 on this PC shares");
        name = nullptr;
    }
    return g_origCreateSemaphoreA(security, initial, maximum, name);
}

void OwnFileLockInit() {
    constexpr std::uintptr_t kFileManagerRva = 0x79CFC0;
    if (ReadExeMemory<std::uintptr_t>(kFileManagerRva) != 0) {
        LogLine("file lock: made before we loaded: this game shares it with every KH2 on this PC");
        return;
    }
    if (IMAGE_THUNK_DATA64* slot = FindImportSlot("KERNEL32.dll", "CreateSemaphoreA", 0)) {
        g_origCreateSemaphoreA = reinterpret_cast<decltype(&CreateSemaphoreA)>(slot->u1.Function);
        RedirectImportEntry("KERNEL32.dll", "CreateSemaphoreA", 0, reinterpret_cast<void*>(OnCreateSemaphoreA));
    } else {
        LogLine("file lock: no CreateSemaphoreA import: this game shares it with every KH2 on this PC");
    }
}

// Save guard: KH2COOP_SAVE_GUARD=1 (all saves into the sandbox) counts only from the real process environment, as our
// test launchers set it. Older friend packages wrote it into kh2coop.ini, which would keep normal saves off the real
// save, so that value is ignored.
bool InstallSaveGuardFromEnvironment() {
    char text[8];
    const bool forced = GetEnvironmentVariableA("KH2COOP_SAVE_GUARD", text, sizeof(text)) > 0 && std::atoi(text) == 1;
    if (!forced && SettingInt("KH2COOP_SAVE_GUARD", 0) == 1)
        LogLine("settings: SAVE_GUARD=1 in kh2coop.ini is ignored: normal saves go to your Steam save, co-op saves to the "
            "co-op save file (you can delete that line)");
    StartSaveGuard(forced);
    return forced;
}

// The first lines a Linux (Proton, Steam Deck) report needs: which system runs the game, and whether the hook engine
// works on it at all (every hook of every feature goes through it). Wine's ntdll exports wine_get_version; Windows'
// does not.
void LogPlatformAndHookEngine() {
    HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    using WineVersionFn = const char*(__cdecl*)();
    using WineHostFn = void(__cdecl*)(const char**, const char**);
    using RtlGetVersionFn = LONG(WINAPI*)(RTL_OSVERSIONINFOW*);
    const auto proc = [ntdll](const char* name) {
        return ntdll ? reinterpret_cast<void*>(GetProcAddress(ntdll, name)) : nullptr;
    };
    if (const auto wineVersion = reinterpret_cast<WineVersionFn>(proc("wine_get_version"))) {
        const char* hostSystem = nullptr;
        const char* hostRelease = nullptr;
        if (const auto host = reinterpret_cast<WineHostFn>(proc("wine_get_host_version"))) host(&hostSystem, &hostRelease);
        LogLine("platform: Wine %s on %s %s (Proton or Wine)", wineVersion(), hostSystem ? hostSystem : "?",
            hostRelease ? hostRelease : "?");
    } else {
        RTL_OSVERSIONINFOW info = {};
        info.dwOSVersionInfoSize = sizeof(info);
        const auto getVersion = reinterpret_cast<RtlGetVersionFn>(proc("RtlGetVersion"));
        if (getVersion && getVersion(&info) == 0)
            LogLine("platform: Windows %lu.%lu build %lu", info.dwMajorVersion, info.dwMinorVersion,
                info.dwBuildNumber);
        else
            LogLine("platform: Windows (version unknown)");
    }

    kh2coop::hook::SelfCheckResult check;
    const kh2coop::hook::Status status = kh2coop::hook::SelfCheck(check);
    if (status == kh2coop::hook::Status::Ok)
        LogLine("hook engine: self-check ok (froze %u other threads)", check.frozen);
    else
        LogLine("hook engine: self-check FAILED at %s (%s): no hook can work on this system", check.step,
            kh2coop::hook::StatusName(status));
}

}  // namespace

extern "C" __declspec(dllexport) void OnInit(const wchar_t* modFolder) {
    HMODULE exeModule = GetModuleHandleA(kGameExeFile);
    if (!exeModule) return;  // the loader also serves other games' mods: outside KH2 not even a log
    g_gameBase = reinterpret_cast<std::uintptr_t>(exeModule);
    OpenLog();
    LogLine("kh2coop slice 3d loaded (pid %lu). mod folder: %ls", GetCurrentProcessId(), modFolder ? modFolder : L"(null)");
    KeepStacksAboveMainStack("init");
    LogLaunchArguments();
    LogLine("exe base 0x%llX", static_cast<unsigned long long>(g_gameBase));
    LogPlatformAndHookEngine();
    if (!ExeBuildMatches()) return;

    OwnFileLockInit();  // before the game makes its file manager
    ReadSettingsFile();
    char ownName[64];
    if (SettingText("KH2COOP_NAME", ownName, sizeof(ownName))) RememberName(-1, ownName);
    FileHeapGrowInit();  // before the game's engine uses its file heap at all
    StartCrashLog();
    DisplayModesInit();  // before the game's graphics start: a screen that lists no display mode crashed it at start
    HidGuardInit();      // before the game's input starts: a device that answers no name request can hold it for 40 s
    HitFxMirrorInit();   // our Limits' hit bursts in the other games
    BodyFxInit();        // the effects on a player's Sora, the same on his copy
    OwnFxInit();         // and the effects our summon's script starts
    LevelUpsInit();      // every player's LEVEL UP! window
    DriveStartInit();    // a friend's Drive start: the new look in time, the room dark
    DrawNumberInit();    // before any actor of ours is made
    ModelHeapGrowInit(); // a bigger model heap, so the game's own body make never gets null
    g_debugInputLog = SettingInt("KH2COOP_INPUT_DEBUG", 0) == 1;
    EnableInputInterception();
    InstallAchievementGuard();

    const bool forcedGuard = InstallSaveGuardFromEnvironment();

    AudioTraceInit();
    SoundGuardInit();
    DebugWatchInit();
    prize_guard::PrizeGuardInit();  // guard; write watch with KH2COOP_WATCH_PRIZE=1
    dead_parent::DeadParentInit();
    sweep_guard::SweepGuardInit();  // breaks a spin in the actor-removal sweep
    ThreatInit();
    ProxyInit();
    if (forcedGuard && SettingInt("KH2COOP_DEBUG", 0) == 1 && SettingInt("KH2COOP_DIAGNOSTIC_SOLO", 0) == 1)
        ProxySetSolo(true);  // single-copy diagnostics only

    PartyRingsInit();
    NetLinkInit();
    ItemTargetsInit();  // after ProxyInit: the other players' Soras are item targets

    NativeConfigInit();
    PartyRulesInit();  // the host's rules for the party (enemy HP, invincible, Atlantica)
    RoomRollsInit();   // a room script's random spawn picks: the host's in every game
    CharacterSkinInit();
    InstallCheckInit();  // after CharacterSkinInit (the mod folder): its files against the installer's list
    g_lowStackKb = static_cast<std::size_t>(SettingInt("KH2COOP_LOW_STACK_KB", 128));
    BodyMotionInit();
    BodyCommandsInit();
    SaveLookInit();
    OwnGearInit();
    OwnCharacterInit();
    EternalSessionInit();
    HeapGuardInit();  // always on: puts back loaded files the game's top blocks wipe
    LookVoiceInit();  // after CharacterSkinInit: Riku speaks with his own voice
    CopyKeybladeInit();
    EndlessVoidInit();  // after CharacterSkinInit (the mod folder for its self-check)
    EndlessComboInit();
    PartyMenuInstallOnline();
    SceneDoubleInit();
    CoopFileInit();
    TitleSkipInit();
    TitleRowsInit();    // after CoopFileInit: LOAD (CO-OP) opens the co-op save file
    PartySaveInit();    // after NetLinkInit and CoopFileInit: lobby and save sharing of the online party
    TitleButtonInit();  // after PartySaveInit: the title's ONLINE button opens the lobby
    ScriptCensusInit();
    SummonGaugeInit();  // ... and their time on our own gauge
    SummonRefillInit();
    SummonSyncInit();   // other players' summons as stand-ins, on by default
    InfoPanelInit();
}

// Controller report: which XInput slots hold a controller and which one(s) the game reads, at the start and whenever
// a controller comes or goes, plus a warning when the Controller setting points at an empty slot. The cheap XInput
// poll runs every 2 s through our own import (so it sees every slot); the names (SetupAPI / HID, slow) are looked up
// only when the set of slots changes.
void ControllerReport() {
    static unsigned lastMask = 0xFFFFFFFFu;
    static ULONGLONG nextPoll = 0;
    const ULONGLONG tick = GetTickCount64();
    if (tick < nextPoll) return;
    nextPoll = tick + 2000;
    unsigned mask = 0;
    for (DWORD slot = 0; slot < XUSER_MAX_COUNT; ++slot) {
        XINPUT_STATE pad{};
        if (PadRead(slot, &pad) == ERROR_SUCCESS) mask |= 1u << slot;
    }
    if (mask == lastMask) return;
    lastMask = mask;
    char connected[320] = "none";
    int len = 0;
    for (unsigned slot = 0; slot < XUSER_MAX_COUNT; ++slot) {
        if (!(mask & (1u << slot))) continue;
        char name[64];
        ControllerName(slot, name, sizeof(name));
        len += std::snprintf(connected + len, sizeof(connected) - len, "%sPad %u (XInput slot %u) %s", len ? ", " : "",
                             slot + 1, slot, name);
        if (len >= static_cast<int>(sizeof(connected))) break;
    }
    char reads[64];
    if (g_padSetting == -2) {
        std::snprintf(reads, sizeof(reads), "no controller (Controller = Keyboard)");
    } else if (g_padSetting >= 0) {
        std::snprintf(reads, sizeof(reads), "only Pad %d (Controller = Pad %d)", g_padSetting + 1, g_padSetting + 1);
    } else {
        std::snprintf(reads, sizeof(reads), "every pad (Controller = Any)");
    }
    LogLine("controllers: connected: %s; the game reads %s%s", connected, reads,
        g_dropDiPads && g_padSetting != -2 ? "; Steam Input and DirectInput pads hidden (XINPUT_ONLY=1)" : "");
    if (g_padSetting >= 0 && g_padSetting < static_cast<int>(XUSER_MAX_COUNT) && !(mask & (1u << g_padSetting)) && mask)
        LogLine("controllers: WARNING: Controller is set to Pad %d, but that slot has no controller now (the pad is in "
            "another slot): this game sees no controller. Set Controller to Any in CO-OP CONFIG.", g_padSetting + 1);
    if (!mask && g_padSetting != -2)
        LogLine("controllers: no XInput controller connected (a PlayStation or Switch pad only shows up through Steam "
            "Input: Steam must be running before the game starts)");
}

namespace {

// Frame work that runs with co-op on or off.
void AlwaysOnFrames() {
    GrabShareScopeWatch();  // grab_sync.cpp: a boss's scope view on our screen never outlives co-op or its boss
    AutoAtlanticaFrame();
    InvincibilityFrame();
    SaveHealFrame();
    HeapGuardFrame();  // co-op on or off
    prize_guard::PrizeGuardFrame();  // the write watch's records into the log (off unless KH2COOP_WATCH_PRIZE=1)
    sweep_guard::SweepGuardFrame();  // the game thread is alive (the guard's watcher)
    SceneGuardFrame();
    GummiFlyFrame();    // Gummi Ship missions run with co-op off
    GummiShareFrame();
    GummiLobbyFrame();  // as does the Gummi Menu after a mission
    PrologueSkipFrame();  // NEW GAME's Skip the Prologue, co-op on or off (the opening movie turns co-op off)
    TitleRowsFrame();     // a notice at the title when co-op can't be offered there
    OwnGearFrame();       // a friend's own equipment and shortcuts (their join's load starts before co-op is on)
    EndlessVoidFrame();   // its self-check once the item table is in memory (solo too)
    LastCrashFrame();
    InstallCheckFrame();  // a notice about missing or differing mod files, once the field is calm
    PartyRulesFrame();    // the host sends its party rules; a friend notices the party ending
    MinimizedFrame();     // a party's game goes on while its window is minimized (lobby too)
    CoopMenuFrame();      // the pause menu's Co-op page goes when its menu closed under it
}

void NetworkCoopFrames() {
    {
        LiveMenuField field;  // behind a live menu the mod works as in the field
        NetLinkFrame();
        RoomRollsFrame();  // the host announces its room script seeds
        LinkGuardFrame();
        ProxyFrame();
        PartyRingsFrame();
        SceneDoubleFrame();
        DebugWatchFrame();
        ThreatFrame();
        SharedProgressFrame();
    }
    PartyMenuFrame();  // the menu's own cards
    LiveMenuField field;
    RoomFollowFrame();
    EntryStepFrame();
    CrownMarkFrame();
    LoadGateFrame();
    DesyncFrame();
    StoryStepFrame();
    DialogueSyncFrame();
    SkipShareFrame();
    MoveEchoFrame();
    HitFxMirrorFrame();
    BodyMotionFrame();
    SaveLookFrame();
    CharacterSkinDualFrame();
    HostWorldFrame();
    AllyMovesFrame();
    AllyLeadsFrame();
    RikuHoldFrame();
    RideMovesFrame();
    LevelUpsFrame();
    PartyLineupFrame();
    SpawnShareFrame();
    KnockDownFrame();
    DownMenuFrame();
    EffectPoolFrame();
    PauseShareFrame();
    ReadyMenuFrame();
    DefeatShareFrame();
    ResultSyncFrame();
    PartyVoteFrame();
    EternalSessionFrame();
    PartyGearFrame();
    RescueShareFrame();
    ScriptCensusFrame();
    FileHeapFrame();   // the handle table's use
    SyncProbeFrame();  // KH2COOP_SYNC_PROBE=1: the sync checker's line
}

void CoopOffFrames() {
    SharedProgressInactive();
    NetLinkIgnore();
    DriveStartOff();
    // Single-player looks: a body character's motions, the save point's Character row and its room reload
    // (FollowSoloFrame only counts frames and guards the one request; nobody follows).
    FollowSoloFrame();
    FormSkinNoticeStep();  // alone with a look: the notice of the deferred Keyblade change
    BodyMotionFrame();
    SaveLookFrame();
    CharacterSkinDualFrame();
    SkipShareFrame();     // a cutscene-only scene (the opening movie) runs with co-op off; its skip still follows the host
    PartyRingsOffFrame();  // party rings made smaller for four players go back to the game's size
    EnemyScaleAloneFrame();  // Enemy HP alone: our own rule, counted once
}

// Input debug: the seat's own XInput slot as the game sees it, and a periodic check that our import swap still stands.
void LogAssignedSlot() {
    XINPUT_STATE pad{};
    // A seat given at run time (InputAssignSeat) has no IAT hook: use the DLL's own XInputGetState then.
    const DWORD result = g_origXInputGetState ? g_origXInputGetState(static_cast<DWORD>(g_padFilterSlot), &pad)
                                              : XInputGetState(static_cast<DWORD>(g_padFilterSlot), &pad);
    const WORD buttons = result == ERROR_SUCCESS ? pad.Gamepad.wButtons : 0;
    if (buttons != g_lastSeenButtons) {
        LogLine("game slot 0 (= XInput slot %d) buttons 0x%04X", g_padFilterSlot, buttons);
        g_lastSeenButtons = buttons;
    }
    if (g_frameCounter % 300 == 0) {
        const bool ours = g_xinputImportEntry && *g_xinputImportEntry == reinterpret_cast<void*>(OnXInputGetState);
        LogLine("filter check: game called XInputGetState %ld times so far; import swap %s", g_xinputCallCount,
            ours ? "still ours" : "OVERWRITTEN");
    }
}

// Frame-stall detector: a frame that takes longer than a quarter second in the field or at the title is logged with where
// the game was (such a stall can swallow a button press; room loads are slow by nature and only counted), and once a
// minute the stalls of that minute are counted. Measured between our per-frame calls.
void FrameStallWatch() {
    static LARGE_INTEGER frequency{}, last{};
    static std::uint32_t logged = 0, over100 = 0, over250 = 0, longest = 0;
    static ULONGLONG nextSummary = 0;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!frequency.QuadPart) QueryPerformanceFrequency(&frequency);
    if (last.QuadPart && frequency.QuadPart) {
        const std::uint32_t ms = static_cast<std::uint32_t>((now.QuadPart - last.QuadPart) * 1000 / frequency.QuadPart);
        if (ms > 100) ++over100;
        if (ms > longest) longest = ms;
        const std::uint32_t scene = ReadExeMemory<std::uint32_t>(0x9006B4);
        const bool loading = ReadExeMemory<std::uint8_t>(0x9BA8D0) == 0 && scene != 4;  // the room-ready byte
        if (ms > 250) ++over250;
        if (ms > 250 && !loading) {
            if (logged < 40 || logged % 50 == 0) {
                LogLine("frame stall: %u ms since the last frame (world %02X room %02X, scene %u%s; virtual pad taps "
                    "kept so far %u)", ms, ReadExeMemory<std::uint8_t>(kNow),
                    ReadExeMemory<std::uint8_t>(kNow + 1), scene, scene == 4 ? ", the title" : "",
                    g_testPadLatchCount);
            }
            ++logged;
        }
    }
    last = now;
    const ULONGLONG tick = GetTickCount64();
    if (!nextSummary) nextSummary = tick + 60000;
    if (tick >= nextSummary) {
        if (over100) LogLine("frame stalls in the last minute: %u over 100 ms, %u over 250 ms, the longest %u ms", over100,
            over250, longest);
        over100 = over250 = longest = 0;
        nextSummary = tick + 60000;
    }
}

// Twice a second at 60 fps: a status line, logged only when it changed. Advances the frame counter.
void LogStatusLine() {
    if (g_frameCounter++ % 30 != 0) return;

    const std::uint8_t world = ReadExeMemory<std::uint8_t>(kNow);
    const std::uint8_t room = ReadExeMemory<std::uint8_t>(kNow + 1);
    const std::uint8_t door = ReadExeMemory<std::uint8_t>(kNow + 2);
    std::uint32_t hp[3], maxHp[3];
    for (int member = 0; member < 3; ++member) {
        hp[member] = ReadExeMemory<std::uint32_t>(kSoraStatsRva - member * kPartyStatsSpan);
        maxHp[member] = ReadExeMemory<std::uint32_t>(kSoraStatsRva - member * kPartyStatsSpan + 4);
    }
    std::uint8_t current[sizeof(g_prevPadStatus)];
    current[0] = world;
    current[1] = room;
    current[2] = door;
    std::memcpy(current + 3, hp, sizeof(hp));
    std::memcpy(current + 3 + sizeof(hp), maxHp, sizeof(maxHp));
    if (std::memcmp(current, g_prevPadStatus, sizeof(current)) == 0) return;
    std::memcpy(g_prevPadStatus, current, sizeof(current));
    // Blocks 2 and 3 are whoever the game gave them to (without Donald or Goofy, another actor: a boss), so no names.
    LogLine("frame %llu world 0x%02X room 0x%02X door 0x%02X | HP: sora %u/%u block2 %u/%u block3 %u/%u",
        static_cast<unsigned long long>(g_frameCounter - 1), world, room, door, hp[0], maxHp[0], hp[1], maxHp[1], hp[2],
        maxHp[2]);
}

}  // namespace

extern "C" __declspec(dllexport) void OnFrame() {
    if (!g_gameBase) return;
    FrameStallWatch();
    {  // The thread the game frames run on (Panacea calls OnInit from another one): new holes below its stack too.
        static ULONGLONG nextGuard = 0;
        const ULONGLONG tick = GetTickCount64();
        if (tick >= nextGuard) {
            KeepStacksAboveMainStack(nextGuard ? "a hole below the game's stack" : "first frame", nextGuard != 0);
            WatchGameWindowForExit();  // once the game's window exists: its close / session-end messages get logged
            nextGuard = tick + 500;
        }
    }
    ControllerReport();
    ApplyCoopModeChange();

    AlwaysOnFrames();

    LiveMenuFrame(CoopOn());
    if (CoopOn()) {
        NetworkCoopFrames();
    } else {
        CoopOffFrames();
    }

    PartySaveFrame();
    SecondGameFrame();  // the gateway watches its guest; the guest places itself, mutes itself and follows its gateway
    RunAchievementFrame();
    InfoPanelFrame();
    NoticeFrame();

    if (g_debugInputLog) {
        LogPadStates();
        LogInputSlotTable();
    }
    if (g_debugInputLog && g_padFilterSlot >= 0) LogAssignedSlot();

    LogStatusLine();
}

BOOL APIENTRY DllMain(HMODULE module, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_thisModule = module;
        DisableThreadLibraryCalls(module);
    } else if (reason == DLL_PROCESS_DETACH) {
        if (reserved) OwnGearExitDrain();
        if (!g_logFile) return TRUE;
        // The exit logger's last line: the process ends through ExitProcess (the game quitting by itself,
        // or after a close message logged as "exit: the game's window got ..."). An outside kill never gets here.
        // Written straight to the file: ExitProcess has already ended the other threads, and one of them may have
        // held the C runtime's lock on the log file.
        if (reserved) {
            if (g_logQueue) g_logQueue->ExitDrain();  // what the writer has not written yet, then the exit line
            SYSTEMTIME clock;
            GetLocalTime(&clock);
            char text[160];
            const int length = std::snprintf(text, sizeof(text),
                "%02d:%02d:%02d.%03d exit: the process is ending (ExitProcess; a close message or crash line above says "
                "why, if any)\r\n", clock.wHour, clock.wMinute, clock.wSecond, clock.wMilliseconds);
            const int descriptor = _fileno(g_logFile);
            const auto file = g_logQueue ? g_logHandle
                : descriptor >= 0 ? reinterpret_cast<HANDLE>(_get_osfhandle(descriptor)) : INVALID_HANDLE_VALUE;
            DWORD written = 0;
            if (length > 0 && file != INVALID_HANDLE_VALUE)
                WriteFile(file, text, static_cast<DWORD>(length), &written, nullptr);
            // No fclose here: it takes the file's lock, which a thread ExitProcess ended may still hold (the game would
            // hang at exit). Every line is already flushed, and Windows closes the file with the process.
            g_logFile = nullptr;
            return TRUE;
        }
        UnwatchGameWindowForExit();  // the DLL is unloaded while the game goes on: its hooks must not outlive it
        if (auto* queue = g_logQueue) {  // write what is queued; the writer ends without a join (loader lock)
            queue->ExitDrain();
            g_logQueue = nullptr;
            queue->Stop(false);
        }
        std::fclose(g_logFile);
        g_logFile = nullptr;
    }
    return TRUE;
}
