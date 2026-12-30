#pragma once
// Helpers shared by the source files of the kh2coop DLL.

#include <cstddef>
#include <cstdint>

namespace kh2coop {

// The game-thread frame counter (kh2coop.cpp, advanced once per frame in LogStatusLine).
std::uint64_t CoopFrameCount();

// Appends a timestamped line to kh2coop_<pid>.log for this process.
void LogLine(const char* fmt, ...);
const char* NameForLog(const char* name);  // a player's name for a log line: "(hidden)", or the name itself in test runs (log_private.hpp)
// A player's name as it arrives (UTF-8; `player` = the player id 0..5, -1 = not known yet): from then on no log line shows
// it. Cheap for a name already known.
void RememberName(int player, const char* utf8);
// LogLine only queues the line; a background thread writes it. These wait for the file (bounded):
// LogFlush before the process is ended on purpose (TerminateProcess), LogCrashBegin/End around a crash report (every line
// is written as it is logged, and the scope ENDS with a flush: not sticky, the first-chance report also covers faults the
// game survives).
void LogFlush(unsigned timeoutMs);
void LogCrashBegin();
void LogCrashEnd();

// Load address of KINGDOM HEARTS II FINAL MIX.exe in this process (0 when the running exe is not KH2).
std::uintptr_t GameBase();
// Accept game table entries or our bounded, registered character aliases.
bool CharacterSkinEntry(std::uintptr_t row);
inline bool IsObjectEntry(std::uintptr_t row){const auto exe=GameBase();return (row>exe&&row<exe+0x3000000)||CharacterSkinEntry(row);}

// Writes the caller's call chain as exe offsets ("0x152A1C <- 0x3A4F90 <- ..."; "?" for frames
// outside the exe), leaving out `skip` frames above the function that calls this.
void CallStackText(char* out, unsigned size, int skip);

// Reads a setting. The environment variable `name` (KH2COOP_...) wins when set. Otherwise the
// same key without the "KH2COOP_" prefix is read from section [kh2coop] of kh2coop.ini (game
// folder first, then beside this DLL). A personal key (kOwnKeyNames in kh2coop.cpp) is read from
// section [player] of kh2coop_player.ini instead. If none of these has it, `fallback` is used.
int SettingInt(const char* name, int fallback);
// Same lookup for text: returns false and leaves `out` empty when the value is not set.
bool SettingText(const char* name, char* out, unsigned size);
// A setting that follows the session (session_settings_rules.hpp): for a WORLD key the host's value while this game is a
// friend in a party or on a two-player link, else SettingInt. PERSONAL and BENCH keys read as SettingInt. Never cache the
// result in a static or at start: the host's set arrives after the link is up.
int SessionSettingInt(const char* name, int fallback);
// The partner setting from the link's form: steam, steam:<SteamID64>, <ipv4>:<port> or auto.
// PEER=steam reads STEAM_ID= (the host's SteamID64; empty waits for Join Game; ignored when
// ROLE=host). PEER=local reads LOCAL_IP= (the host's IP; port 27701 unless given as ip:port).
// The older one-line forms (steam:<id>, ip:port) are still accepted. Returns false when the
// setting is unset or incomplete, and logs why.
bool PartnerSetting(char* out, unsigned size);
// The game shows its title screen (scene type 4 at exe+0x9006B4): where a party can be joined for now.
bool GameAtTitle();
// Writes one personal setting (kOwnKeyNames in kh2coop.cpp) to kh2coop_player.ini. Some settings apply at once (their
// modules read the saved value again or keep a live value: party_rules.cpp), the rest at the next game start.
// False when the file is missing or cannot be written, or the key is not a personal one.
bool SetPlayerSetting(const char* key, int value);
bool SetPlayerSettingText(const char* key, const char* value);
// The value SAVED in kh2coop_player.ini for a personal key (no KH2COOP_ prefix), ignoring the environment: what a
// settings menu shows and cycles. SettingText / SettingInt give the value this start runs with (an environment variable from
// a launcher wins), which a menu that saves to the file can't change. False: not saved.
bool SavedPlayerSetting(const char* key, char* out, unsigned size);
int SavedPlayerSettingInt(const char* key, int fallback);
// Locates kh2coop.ini and kh2coop_player.ini (creates the latter with defaults if it is
// missing). Call once from OnInit, before any setting is read.
void ReadSettingsFile();

// Do the game's bytes at exe+rva equal `signature` (`length` <= 64)? Use this, never a plain memcmp on the exe:
// the hook engine overwrites the first 5 bytes of every function we hook, so a compare after a hook was enabled would read our
// own jump and call a good build "different". Answers from the live bytes with the saved original bytes of our hooks laid over
// them (hook::OriginalBytes). False when the bytes differ or are unreadable. Logs once per rva when it had to look through a
// hook of ours (or could not). KH2COOP_CODE_ORIGINAL_CHECK=0 = a raw compare.
bool ExeCodeIs(std::uintptr_t rva, const std::uint8_t* signature, std::size_t length);

// Inline detour (kh2coop::hook) on the exe function at `rva`, only if its first bytes equal
// `expected`, which protects against a different game build. Logs the result.
// This hook is active only while co-op is on (see CoopOn).
bool InstallHook(std::uintptr_t rva, const std::uint8_t* expected, std::size_t size, void* detour,
                  void** original, const char* name);
// Same, but active at all times (used for the title's LOAD (CO-OP) row, the save path and controller input).
bool InstallHookAlways(std::uintptr_t rva, const std::uint8_t* expected, std::size_t size, void* detour,
                        void** original, const char* name);

// Co-op state. It starts off, and so does NEW GAME and LOAD from the title, where the game runs as plain KH2.
// LOAD (CO-OP) turns it on. While off, the co-op hooks are disabled, the per-frame co-op code is skipped and the link
// ignores the friend.
bool CoopOn();
// Requests co-op on or off. The change applies at the next OnFrame, between game frames.
void AskCoop(bool on, const char* why);

// Sends the game's save-folder writes to a sandbox (see save_guard.cpp). It is always on when
// `forced` (KH2COOP_SAVE_GUARD=1, used by tests); otherwise it is on only while co-op is active.
void StartSaveGuard(bool forced);

// Injects button presses into the game's input (raw slot 0, PS2 bit layout, e.g.
// 0x0008 = Start). PadInjectEnable() installs the input hook unless a controller filter
// or virtual pad already did (pass-through: the game's own input is
// untouched); PadInject ORs `bits` in for `frames` game frames, including repeated input reads.
bool PadInjectEnable();
void PadInject(std::uint16_t bits, int frames);
// Which controller this game reads, changed while the game runs (a second game on this PC: second_game.cpp). seat 0-3 = only
// that XInput slot, -2 = the keyboard only (every pad ignored), -1 = back to what this start ran with. It turns the raw input
// override on (installing it if this start had none) and BACKGROUND input too, so each game reads its own seat whichever
// window is in front. Call it on the game thread. False: the input hook could not be installed (or a bad seat). It cannot
// hide Steam Input / DirectInput pads from a game that started without XINPUT_ONLY: the override rewrites the game's raw
// records, so those pads and the game's own keyboard bits are dropped, but a pad that does not show up as XInput is no seat.
bool InputAssignSeat(int seat);
// XInputGetState for this DLL's own pad reads (the input override, the second game's pad split, the pad report).
// A test run (KH2COOP_DEBUG=1 + KH2COOP_TEST_XINPUT=1) gets four fake pads instead, from the shared memory block
// "kh2coop_test_xinput": every game on the PC sees the same pads.
unsigned long PadRead(unsigned long slot, struct _XINPUT_STATE* state);
// Raw slot 0 button blocks. Each feature sets and clears only its own (0 clears it), so one never lifts another's.
enum class PadOwner : std::uint8_t { Down, Mickey, GameOver, Scene, PartyList, Pause };
constexpr unsigned kPadOwners = 6;
// The buttons the game doesn't get. A screen that needs the pad gets it: the "Connection lost" screen all of it, the
// Game Over menu everything but the Game Over's own lock.
constexpr std::uint16_t PadBlockMerge(const std::uint16_t (&blocks)[kPadOwners], bool linkMenuUp, bool gameOverUp) {
    if (linkMenuUp) return 0;
    if (gameOverUp) return blocks[static_cast<unsigned>(PadOwner::GameOver)];
    std::uint16_t all = 0;
    for (const std::uint16_t bits : blocks) all |= bits;
    return all;
}
// When any bit is blocked, the left stick is also centred; the right stick (the camera) stays free. Exception: a block of
// Start alone (0x0008) leaves the left stick free (pause_sync: a cutscene, where a dialogue choice may need it, and the pause's rows).
void PadBlock(PadOwner owner, std::uint16_t bits);
void PadBlockClearAll();  // co-op switched off
// The blocked buttons held in the latest input read (what the player pressed that the game didn't get): a downed player's
// spectate switch (downed.cpp). 0 while nothing is blocked.
std::uint16_t PadBlockedHeld();
// What features other than `self` block, so a feature can stay out while another holds the input.
std::uint16_t PadBlockedByOthers(PadOwner self);

// The window that is actually in front. The game's GetForegroundWindow is hooked to always return the game's own window, so this returns the real one.
void* TrueForegroundWindow();
// The game's own main window (HWND, exe+0x8BBCB8: what its pad reader compares GetForegroundWindow() with), nullptr
// until it exists. Never search "this process's visible window" for it: the co-op diagnostics panel is one too.
void* GameWindow();

// Writes fatal exceptions to our log: the location, the registers and an approximate call chain.
void StartCrashLog();
void TellLastCrash(const wchar_t* logPath);  // the last run crashed: the title shows one notice that says where its log is
void LastCrashFrame();
void KeepCrashLogFirst();  // moves the handler back to the front, ahead of handlers added since
void WatchGameWindowForExit();  // logs the game window's close and session-end messages (exit logger)
void UnwatchGameWindowForExit();  // takes those hooks off again

}  // namespace kh2coop
