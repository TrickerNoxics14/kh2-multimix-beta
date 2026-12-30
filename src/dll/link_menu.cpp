// Connection-lost screen. While the other game cannot be reached, the game's built-in pause menu (menu 8) is
// shown with a list we build ourselves: Keep Waiting, Continue Alone, Title Screen. When the other game returns,
// the screen is dismissed by injecting a Start press. This file never touches the network.
#include "talk_vote.hpp"
#include "link_menu.hpp"
#include "link_menu_rules.hpp"

#include <windows.h>
#include <intrin.h>

#include <cstdint>
#include <cstring>

#include "character_catalog.hpp"
#include "character_skin.hpp"
#include "common.hpp"
#include "gummi_lobby.hpp"
#include "name_tags.hpp"
#include "name_rooms.hpp"
#include "name_text.hpp"
#include "native_config.hpp"
#include "party_vote.hpp"
#include "coop_menu.hpp"
#include "ready_menu.hpp"
#include "save_look.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

// ---- code locations inside the game executable (offsets from its base) ----
constexpr std::uintptr_t kRvaShowPause = 0x2E4C20;     // void(void* list, void* def): shows menu 8 for a given list
constexpr std::uintptr_t kRvaPopMenu = 0x2EB790;       // void(): pops the pause menu, like its own Continue entry
constexpr std::uintptr_t kRvaTextById = 0x3AD9A0;      // const uint8_t*(int id): text lookup
constexpr std::uintptr_t kRvaBuildSprites = 0x31F1F0;  // void(): creates the text sprites of the pause menu

const std::uint8_t kShowPauseBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x57, 0x48, 0x83, 0xEC, 0x20};
const std::uint8_t kPopMenuBytes[] = {0x48, 0x83, 0xEC, 0x28, 0xE8};
const std::uint8_t kTextByIdBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C,
                                       0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18, 0x57};
const std::uint8_t kBuildSpritesBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x18, 0x48, 0x89, 0x6C,
                                           0x24, 0x20, 0x56, 0x41, 0x54, 0x41, 0x56};

// ---- game variables (offsets from the executable base) ----
constexpr std::uintptr_t kVarPauseLists = 0x2A11498;   // pointer to a table: int32 count at +4, 0x40-byte lists from +8
constexpr std::uintptr_t kVarShownList = 0xBEF540;     // pointer to the list the open pause menu came from
constexpr std::uintptr_t kVarSpriteArray = 0xBEF518;   // pointer to the pause menu's three text sprites (0x220 each)
constexpr std::uintptr_t kVarMenuId = 0x7435D0;        // byte, 0xFF when no menu is open
constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;         // byte world id, 0xFF on the title screen
constexpr std::uintptr_t kVarHealth = 0x2A23598;       // dword; zero means game over, which also shows menu 8
constexpr std::uintptr_t kPauseBlock = ::kh2coop::offsets::kPauseBlock;   // dword, must be zero
constexpr std::uintptr_t kInField = ::kh2coop::offsets::kInField;     // byte, must be non-zero
constexpr std::uintptr_t kVarBusyA = 0x9006B0;         // byte, must be zero
constexpr std::uintptr_t kVarBusyB = 0xABB4B8;         // dword, must be zero
constexpr std::uintptr_t kVarBusyC = 0xAC0F48;         // qword, must be zero
constexpr std::uintptr_t kVarMenuBlocked = 0x9A8738;   // byte, must be zero

constexpr std::uint16_t kPadStartBit = 0x0008;
constexpr int kPauseListId = 6;

// Entry kinds the game has no handler for; it forwards them to the function stored at def+0x28.
constexpr int kEntryAlone = 0x40;
constexpr int kEntryTitle = 0x41;
constexpr int kEntryWait = 0x42;

// Text ids outside sys.bar, answered by our lookup hook.
constexpr int kTextAlone = 0x7F40;
constexpr int kTextTitle = 0x7F41;
constexpr int kTextWait = 0x7F42;

// Text ids of character names.
constexpr int kTextSora = 0x51F;
constexpr int kTextRiku = 0x52C;
constexpr int kTextRoxas = 0x52D;
constexpr int kOwnNameText = -1;  // marker meaning "use the string built here"

// ---- tuning, counted in LostLinkMenuFrame calls ----
constexpr std::uint64_t kShowTimeout = 30;
constexpr std::uint64_t kQuickRetry = 15;
constexpr std::uint64_t kSlowRetry = 300;
constexpr std::uint64_t kChoiceSettle = 10;
constexpr std::uint32_t kShowLogLimit = 20;

// ---- state ----
bool s_ready = false;     // byte checks passed and hooks installed
bool s_isHost = false;
bool s_canPress = false;  // we can inject pad input

alignas(8) std::uint8_t s_pauseList[0x40] = {};  // the list we hand to the game
alignas(8) std::uint8_t s_pauseDef[0x30] = {};   // only the callback at +0x28 is filled in

std::uint8_t s_strAlone[32] = {};
std::uint8_t s_strTitle[32] = {};
std::uint8_t s_strWait[32] = {};
std::uint8_t s_strBanner[96] = {};

bool s_shown = false;
bool s_sawOpen = false;
link_menu_rules::Dismiss s_dis;       // the Start presses that close the screen
std::uint64_t s_backTick = 0;          // the frame the other game was first seen back while the screen was up (0 = not yet)
std::uint64_t s_tick = 0;
std::uint64_t s_shownTick = 0;
std::uint64_t s_hiddenTick = 0;
int s_picked = 0;
std::uint32_t s_showCount = 0;
std::uint64_t s_retryDelay = kQuickRetry;

const std::uint8_t* (__fastcall* s_origText)(int) = nullptr;
void(__fastcall* s_origSprites)() = nullptr;

// ---- raw memory access ----
template <typename T>
T ReadGame(std::uintptr_t rva) {
  const volatile T* where = reinterpret_cast<const volatile T*>(GameBase() + rva);
  return *where;
}

template <typename T>
void StoreBytes(std::uint8_t* buf, std::size_t offset, T v) {
  std::memcpy(buf + offset, &v, sizeof(T));
}

template <typename T>
T LoadBytes(const std::uint8_t* buf, std::size_t offset) {
  T v;
  std::memcpy(&v, buf + offset, sizeof(T));
  return v;
}

bool CodeIs(std::uintptr_t rva, const std::uint8_t* expected, std::size_t len) {
  return kh2coop::ExeCodeIs(rva, expected, len);
}

// ---- strings in the game's character table ----
std::uint8_t GlyphOf(char ch) {
  if (ch >= 'A' && ch <= 'Z') return static_cast<std::uint8_t>(0x2E + (ch - 'A'));
  if (ch >= 'a' && ch <= 'z') return static_cast<std::uint8_t>(0x9A + (ch - 'a'));
  switch (ch) {
    case '\n': return 0x02;
    case '.': return 0x4F;
    case '!': return 0x48;
    case '?': return 0x49;
    case ':': return 0x52;
    case '\'': return 0xEC;
    default: return 0x01;
  }
}

void WriteGameString(const char* src, std::uint8_t* dst, std::size_t cap) {
  std::size_t len = 0;
  while (src[len] != '\0' && len + 1 < cap) {
    dst[len] = GlyphOf(src[len]);
    ++len;
  }
  dst[len] = 0;
}

// Which text id stands in for "Sora" given the player's look; 0 keeps the original, kOwnNameText uses our string.
int NameOverride() {
  const unsigned look = CharacterSkinOwnLook();
  if (look == 0 || look >= kCharacterCount) return 0;
  if (LookIs(look, "riku")) {
    return kCharacters[look].owner ? kOwnNameText : kTextRiku;
  }
  if (LookIs(look, "roxas")) return kTextRoxas;
  return 0;
}

// Original text followed by a line break and an extra note, built into one of two alternating buffers.
// The note stands on a line of its own, or behind the last one when the help box has no line left (three fit).
constexpr int kHelpLines = 3;
int Lines(const std::uint8_t* text) {
  int lines = 1;
  for (std::size_t i = 0; i < 100 && text[i]; ++i) {
    if (text[i] == 0x02) ++lines;
    if (text[i] == 0x09) ++i;  // a button's picture: its number follows
  }
  return lines;
}
const std::uint8_t* AppendNote(const std::uint8_t* original, const std::uint8_t* note, bool sameLine = false) {
  static std::uint8_t pool[2][192];
  static int which = 0;
  which ^= 1;
  std::uint8_t* dst = pool[which];
  std::size_t pos = 0;
  for (std::size_t i = 0; i < 100 && original[i]; ++i) dst[pos++] = original[i];
  for (int i = 0; sameLine && i < 3; ++i) dst[pos++] = 0x01;  // spaces
  if (!sameLine) dst[pos++] = 0x02;
  for (std::size_t i = 0; note[i] && pos + 1 < sizeof pool[0]; ++i) dst[pos++] = note[i];
  dst[pos] = 0;
  return dst;
}

// ---- names that must fit ----
// The game fetches a character's name by text id and lays the window out for that name's length. The LEVEL UP! window
// draws 'LV.' and the level right before the name, so a long one ('Sora Riku') runs into the level digits. A window that
// lays the name out beside other text is listed here by the return address of the call that asks for it (a call of the
// game's name function exe+0x3E6090) with the most letters its layout has room for. Every other window (the party card,
// the pickers, Status, Get Bonus, the left-hand window, the Drive/Level window at the bottom right) fits the full name.
// The callers and their letter caps are in name_rooms.hpp.

// `full` when it fits in `letters` (0 = no limit); else `shortForm`, a buffer of codes that does: the look's one-word
// name (the game's own text, resolved by the caller) or the player's name cut to `letters` (CutName).
const std::uint8_t* FitName(const std::uint8_t* full, std::size_t letters, const std::uint8_t* shortForm) {
  if (letters == 0) return full;
  std::size_t length = 0;
  while (full[length] != 0) ++length;
  return length <= letters ? full : shortForm;
}

// What a window was answered, for the log. Test scripts read the words.
enum class NameKind { kFull, kShort, kPlayer, kPlayerCut };
const char* const kNameKindText[] = {"full name", "short form", "player name", "player name cut"};

// One log line per window (caller) and answer, 24 at most.
void LogNameAnswer(std::uintptr_t caller, NameKind kind) {
  static std::uintptr_t seen[24];
  static std::size_t count = 0;
  const std::uintptr_t key = caller * 4 + static_cast<std::uintptr_t>(kind);
  for (std::size_t i = 0; i < count; ++i)
    if (seen[i] == key) return;
  if (count == sizeof seen / sizeof seen[0]) return;
  seen[count++] = key;
  LogLine("name text: Sora -> %s at exe+0x%llX", kNameKindText[static_cast<int>(kind)], static_cast<unsigned long long>(caller));
}

// ---- the player's own name instead of Sora / Roxas / Riku (MY_NAME_IN_MENUS) ----
// The option's answer for the text 'Sora': our name in the game's font codes, cut to the room of a narrow window. It is
// resolved from the settings and the name at most every two seconds (the option reads "from the next menu"), and the
// codes are built again only when the name changes. A name with no showable letters (Japanese, Arabic, emoji) or mostly
// such letters is not usable: the menus then keep the character's own name, never blanks.
constexpr std::uint64_t kNameRefreshMs = 2000;
constexpr std::size_t kNameCodes = 48;  // 32 letters, spaces, the terminator
struct MyName {
  bool on = false;       // the option
  bool usable = false;   // the name has letters the font can show
  char raw[64] = {};     // the name as plain text (the cuts are made from it)
  std::uint8_t full[kNameCodes] = {};
  struct Cut {
    std::size_t letters = 0;
    std::size_t width = 0;
    std::uint8_t codes[kNameCodes] = {};
  } cuts[8];
  std::size_t cutCount = 0;
};
MyName g_myName[2];  // built into the one that is not read, then swapped in (a window on another thread never sees half)
volatile LONG g_myNameLive = 0;
std::uint64_t g_myNameCheckedAt = 0;

void RefreshMyName() {
  const std::uint64_t now = GetTickCount64();
  if (g_myNameCheckedAt != 0 && now - g_myNameCheckedAt < kNameRefreshMs) return;
  g_myNameCheckedAt = now;
  const MyName& live = g_myName[g_myNameLive];
  const bool on = SettingInt("KH2COOP_MY_NAME_IN_MENUS", 0) == 1;
  char raw[64] = {};
  if (on) NameTagsOwnRealName(raw, sizeof raw);
  if (on == live.on && std::strcmp(raw, live.raw) == 0) return;  // nothing changed
  MyName& next = g_myName[1 - g_myNameLive];
  next = MyName();
  next.on = on;
  std::strncpy(next.raw, raw, sizeof next.raw - 1);
  const std::size_t codes = EncodeMenuName(raw, next.full, sizeof next.full, 0);
  next.usable = on && MenuNameUsable(codes, CountNameCharacters(raw));
  if (on) {
    LogLine("name text: menu name '%s' (%u letters): %s", NameForLog(raw), static_cast<unsigned>(codes),
            next.usable ? "shown in the menus" : "not usable, the character's name stays");
  }
  InterlockedExchange(&g_myNameLive, 1 - g_myNameLive);
}

// The player's name cut to `letters` codes (the same buffer for the same room while the name stays).
const std::uint8_t* CutName(const MyName& mine, std::size_t letters, std::size_t width) {
  MyName& live = g_myName[g_myNameLive];
  for (std::size_t i = 0; i < live.cutCount; ++i)
    if (live.cuts[i].letters == letters && live.cuts[i].width == width) return live.cuts[i].codes;
  if (live.cutCount == sizeof live.cuts / sizeof live.cuts[0]) return live.full;  // never: a few rooms in the table
  MyName::Cut& cut = live.cuts[live.cutCount];
  cut.letters = letters;
  cut.width = width;
  // letters are not pixels: ten W are wider than the lists beside the stats. A name that ends ' 2' (the second game on a
  // PC, name_tags.cpp) keeps that ending: else both games on one PC read the same.
  CutMenuName(mine.raw, cut.codes, sizeof cut.codes, letters, width);
  char shown[kNameCodes] = {};
  MenuNameToText(cut.codes, shown, sizeof shown);  // test scripts read this line (the ' 2' of a second game)
  LogLine("name text: cut '%s' (%u letters, %u px)", NameForLog(shown), static_cast<unsigned>(letters), static_cast<unsigned>(width));
  ++live.cutCount;
  return cut.codes;
}

// The answer for 'Sora' when the option is on and our name is usable (logged per window); nullptr: today's answers.
const std::uint8_t* PlayerNameAnswer(std::uintptr_t caller) {
  RefreshMyName();
  const MyName& mine = g_myName[g_myNameLive];
  if (!mine.on || !mine.usable) return nullptr;
  const std::size_t room = PlayerRoomOf(caller);  // its own entry in name_rooms.hpp, else kMenuNameCap
  const std::uint8_t* cut = CutName(mine, room, PlayerWidthOf(caller));
  const bool whole = std::strcmp(reinterpret_cast<const char*>(cut), reinterpret_cast<const char*>(mine.full)) == 0;
  const std::uint8_t* answer = whole ? mine.full : cut;
  LogNameAnswer(caller, whole ? NameKind::kPlayer : NameKind::kPlayerCut);
  return answer;
}

// The option is on but the name is not usable: every window keeps the character's own name (and says so in the log).
bool MyNameFallsBack() {
  const MyName& mine = g_myName[g_myNameLive];
  return mine.on && !mine.usable;
}

// ---- hooks ----
const std::uint8_t* __fastcall HookText(int id) {
  const int base = id & 0x7FFF;
  if (base == kTextSora) {
    const std::uintptr_t caller = reinterpret_cast<std::uintptr_t>(_ReturnAddress()) - GameBase();
    if (const std::uint8_t* mine = PlayerNameAnswer(caller)) return mine;
    const int repl = NameOverride();
    if (repl == kOwnNameText) {
      static std::uint8_t pair[16];
      if (pair[0] == 0) WriteGameString("Sora Riku", pair, sizeof pair);
      const std::size_t room = NameRoomOf(caller);
      const std::uint8_t* answer = FitName(pair, room, room ? s_origText(kTextRiku) : pair);
      LogNameAnswer(caller, answer != pair ? NameKind::kShort : NameKind::kFull);
      return answer;
    }
    if (MyNameFallsBack()) LogNameAnswer(caller, NameKind::kFull);
    if (repl != 0) return s_origText(repl);
  }

  if (const std::uint8_t* cfg = NativeConfigMessage(id)) return cfg;
  if (const std::uint8_t* coop = CoopMenuMessage(id)) return coop;
  if (const std::uint8_t* vote = TalkVoteMessage(id)) return vote;
  if (const std::uint8_t* skip = PartyVoteMessage(id)) return skip;

  if (const std::uint8_t* extra = GummiLobbyMessage(id)) {
    const std::uint8_t* original = s_origText(id);
    return original ? AppendNote(original, extra) : extra;
  }

  if (const std::uint8_t* look = SaveLookMessage(id)) return look;
  if (const std::uint8_t* ready = ReadyMenuMessage(id)) return ready;

  if (s_shown) {
    if (base == kTextWait) return s_strWait;
    if (base == kTextAlone) return s_strAlone;
    if (base == kTextTitle) return s_strTitle;
  }
  return s_origText(id);
}

void __fastcall HookSprites() {
  s_origSprites();
  if (ReadGame<std::uintptr_t>(kVarShownList) != reinterpret_cast<std::uintptr_t>(s_pauseList)) return;
  const std::uintptr_t sprites = ReadGame<std::uintptr_t>(kVarSpriteArray);
  if (sprites == 0) return;
  const std::uintptr_t slot = sprites + 0x220 + 0x1F8;
  *reinterpret_cast<const std::uint8_t**>(slot) = s_strBanner;
}

// The game calls this when one of our entry kinds is chosen.
void __fastcall EntryChosen(int kind, void* /*task*/) {
  if (kind != kEntryAlone && kind != kEntryTitle && kind != kEntryWait) return;
  if (kind == kEntryWait) {
    LogLine("link menu: Keep Waiting picked; the screen opens again in a few seconds");
  } else {
    const bool alone = (kind == kEntryAlone);
    s_picked = alone ? 3 : 2;
    LogLine("link menu: %s picked", alone ? "Continue Alone" : "Title Screen");
  }
  using PopFn = void(__fastcall*)();
  reinterpret_cast<PopFn>(GameBase() + kRvaPopMenu)();
}

// ---- showing the screen ----
bool GameIsIdle() {
  if (ReadGame<std::uint8_t>(kNow) == 0xFF) return false;
  if (ReadGame<std::uint8_t>(kVarMenuId) != 0xFF) return false;
  if (ReadGame<std::uint32_t>(kVarHealth) == 0) return false;
  if (ReadGame<std::uint32_t>(kPauseBlock) != 0) return false;
  if (ReadGame<std::uint8_t>(kInField) == 0) return false;
  if (ReadGame<std::uint8_t>(kVarBusyA) != 0) return false;
  if (ReadGame<std::uint32_t>(kVarBusyB) != 0) return false;
  if (ReadGame<std::uint64_t>(kVarBusyC) != 0) return false;
  return ReadGame<std::uint8_t>(kVarMenuBlocked) == 0;
}

void PrepareList() {
  // Fallback header values in case the game's own list is missing.
  s_pauseList[0] = kPauseListId;
  StoreBytes<std::int16_t>(s_pauseList, 0x14, 0);
  StoreBytes<std::int16_t>(s_pauseList, 0x16, 15);
  s_pauseList[0x24] = 1;
  s_pauseList[0x26] = 2;

  bool found = false;
  const std::uintptr_t tablePtr = ReadGame<std::uintptr_t>(kVarPauseLists);
  if (tablePtr != 0) {
    const std::uint8_t* table = reinterpret_cast<const std::uint8_t*>(tablePtr);
    const std::int32_t total = LoadBytes<std::int32_t>(table, 4);
    std::int32_t idx = 0;
    while (idx < total && idx < 256 && !found) {
      const std::uint8_t* rec = table + 8 + 0x40 * static_cast<std::size_t>(idx);
      if (LoadBytes<std::uint16_t>(rec, 0) == kPauseListId) {
        std::memcpy(s_pauseList, rec, sizeof s_pauseList);
        found = true;
      }
      ++idx;
    }
  }

  s_pauseList[2] = 3;  // three entries
  s_pauseList[3] = 0;  // cursor starts on Keep Waiting
  const std::uint16_t entries[6] = {kEntryWait, kTextWait, kEntryAlone, kTextAlone, kEntryTitle, kTextTitle};
  std::memcpy(s_pauseList + 4, entries, sizeof entries);
  StoreBytes<std::uint32_t>(s_pauseList, 0x18, 1);  // non-zero so the banner sprite is created
  s_pauseList[0x25] &= static_cast<std::uint8_t>(0xFE);

  if (!found) LogLine("link menu: the game's combat pause list wasn't found; using the values read from the file");
}

// Notices whether the menu we opened has appeared or gone away again.
void TrackMenuState(bool wanted) {
  if (!s_shown) return;
  if (ReadGame<std::uint8_t>(kVarMenuId) != 0xFF) {
    // A menu byte alone is not our screen: the player's own pause menu (opened while the link was lost) sets it too.
    // Only the menu whose list is ours counts (the same check HookSprites uses).
    const bool ours = ReadGame<std::uintptr_t>(kVarShownList) == reinterpret_cast<std::uintptr_t>(s_pauseList);
    if (ours) {
      s_sawOpen = true;
      link_menu_rules::NoteOpen(s_dis, s_tick);
    } else {
      static unsigned s_foreignLogs = 0;
      if (s_foreignLogs < 10 && (s_tick % 60) == 0) {
        ++s_foreignLogs;
        LogLine("link menu: a menu is open (byte 0x%02X) but it is not our screen; not counted", ReadGame<std::uint8_t>(kVarMenuId));
      }
    }
    return;
  }
  const bool timedOut = (s_tick - s_shownTick > kShowTimeout);
  if (!s_sawOpen && !timedOut) return;

  const bool dropped = wanted && s_picked == 0;
  if (dropped) {
    if (s_sawOpen) LogLine("link menu: closed without a choice (Start or Back); it opens again");
    else LogLine("link menu: the screen didn't open; trying again");
  }
  s_retryDelay = (dropped && s_sawOpen) ? kSlowRetry : kQuickRetry;
  if (s_backTick != 0 && s_sawOpen)
    LogLine("link menu: gone %llu frames after the other game was back (%d Start presses)",
            static_cast<unsigned long long>(s_tick - s_backTick), s_dis.presses);
  s_shown = false;
  s_sawOpen = false;
  link_menu_rules::NoteClosed(s_dis);
  s_backTick = 0;
  s_hiddenTick = s_tick;
}

// Rate limited (once per 60 calls, 40 lines at most): says which gate stopped a Start press while the other game is back
// and our screen is up. It prints the call count next to s_tick, so a stalled s_tick or a frame hook that stopped calling
// shows up as well.
void LogGate(const char* why) {
  static unsigned s_calls = 0, s_lines = 0;
  if (s_calls++ % 60 != 0 || s_lines >= 40) return;
  ++s_lines;
  LogLine("link menu: no Start press (%s): call %u, tick %llu, back %llu frames, sawOpen %d, canPress %d, picked %d, presses %d, "
          "since last press %llu frames, open %llu frames, menu byte 0x%02X, shown list %s",
          why, s_calls - 1, static_cast<unsigned long long>(s_tick),
          static_cast<unsigned long long>(s_backTick == 0 ? 0 : s_tick - s_backTick), s_sawOpen ? 1 : 0, s_canPress ? 1 : 0,
          s_picked, s_dis.presses, static_cast<unsigned long long>(s_dis.presses ? s_tick - s_dis.pressTick : 0),
          static_cast<unsigned long long>(s_dis.open ? s_tick - s_dis.openTick : 0), ReadGame<std::uint8_t>(kVarMenuId),
          ReadGame<std::uintptr_t>(kVarShownList) == reinterpret_cast<std::uintptr_t>(s_pauseList) ? "ours" : "other");
}

void DismissWithStart() {
  if (!s_shown) return;
  if (s_backTick == 0) s_backTick = s_tick;
  const link_menu_rules::Config cfg = link_menu_rules::Fixed();
  if (!s_sawOpen || !s_canPress) {
    LogGate(!s_sawOpen ? "s_sawOpen is false: no menu of ours seen yet" : "s_canPress is false");
    return;
  }
  if (link_menu_rules::Decide(cfg, s_dis, s_tick, s_canPress, s_picked != 0) != link_menu_rules::Act::Press) {
    LogGate(link_menu_rules::GateName(link_menu_rules::BlockedBy(cfg, s_dis, s_tick, s_canPress, s_picked != 0)));
    if (s_dis.presses >= cfg.pressLimit && s_dis.presses != 0 && s_tick - s_dis.pressTick == cfg.repeatTicks)
      LogLine("link menu: still open after %d Start presses (menu byte 0x%02X); the player can close it with Start",
              s_dis.presses, ReadGame<std::uint8_t>(kVarMenuId));
    return;
  }
  link_menu_rules::NotePress(s_dis, s_tick);
  if (link_menu_rules::LogThisPress(s_dis.presses))
    LogLine("link menu: closing: the other game is back (Start press %d, menu byte 0x%02X, open %llu frames, back %llu frames)",
            s_dis.presses, ReadGame<std::uint8_t>(kVarMenuId),
            static_cast<unsigned long long>(s_tick - s_dis.openTick), static_cast<unsigned long long>(s_tick - s_backTick));
  PadInject(kPadStartBit, 3);
}

void ShowScreen() {
  if (s_shown || s_picked != 0) return;
  if (s_tick - s_hiddenTick < s_retryDelay) return;
  if (!GameIsIdle()) return;
  if (s_pauseList[2] == 0) PrepareList();
  s_shown = true;
  s_sawOpen = false;
  link_menu_rules::NoteClosed(s_dis);
  s_backTick = 0;
  s_shownTick = s_tick;
  ++s_showCount;
  if (s_showCount <= kShowLogLimit) LogLine("link menu: opening the 'Connection lost' screen");
  using ShowFn = void(__fastcall*)(void*, void*);
  reinterpret_cast<ShowFn>(GameBase() + kRvaShowPause)(s_pauseList, s_pauseDef);
}

}  // namespace

void LostLinkMenuSetRole(bool host) {
  s_isHost = host;
  const char* banner =
      host ? "Connection lost.\nWaiting for your friend..." : "Connection lost.\nReconnecting to the host...";
  WriteGameString(banner, s_strBanner, sizeof s_strBanner);
}

void LostLinkMenuInit(bool host) {
  WriteGameString("Keep Waiting", s_strWait, sizeof s_strWait);
  WriteGameString("Continue Alone", s_strAlone, sizeof s_strAlone);
  WriteGameString("Title Screen", s_strTitle, sizeof s_strTitle);
  LostLinkMenuSetRole(host);

  void (__fastcall* const handler)(int, void*) = EntryChosen;
  std::memcpy(s_pauseDef + 0x28, &handler, sizeof handler);

  s_canPress = PadInjectEnable();

  bool ok = CodeIs(kRvaShowPause, kShowPauseBytes, sizeof kShowPauseBytes);
  ok = ok && CodeIs(kRvaPopMenu, kPopMenuBytes, sizeof kPopMenuBytes);
  ok = ok && InstallHookAlways(kRvaTextById, kTextByIdBytes, sizeof kTextByIdBytes,
                                reinterpret_cast<void*>(HookText), reinterpret_cast<void**>(&s_origText),
                                "message lookup");
  ok = ok && InstallHook(kRvaBuildSprites, kBuildSpritesBytes, sizeof kBuildSpritesBytes,
                          reinterpret_cast<void*>(HookSprites), reinterpret_cast<void**>(&s_origSprites),
                          "pause item fill");
  s_ready = ok;

  const char* status = s_ready
                           ? "on: the 'Connection lost' screen opens while the other game is gone"
                           : "OFF: the pause menu code differs (other game build?); choices only with debug_cmd link";
  const char* note = (s_ready && !s_canPress)
                         ? " (no input hook: when the other game is back the player closes it with Start)"
                         : "";
  LogLine("link menu: %s%s", status, note);
}

void LostLinkMenuFrame(bool wanted) {
  if (!s_ready) return;
  ++s_tick;

  TrackMenuState(wanted);

  if (wanted) {
    s_backTick = 0;
    if (s_shown && s_dis.presses != 0) {
      LogLine("link menu: the link was lost again while the screen is up; the Start presses start over (had %d)", s_dis.presses);
      link_menu_rules::NoteWanted(s_dis);
    }
    ShowScreen();
  } else {
    DismissWithStart();
  }
}

bool LostLinkMenuUp() { return s_shown; }

int LostLinkMenuTakeChoice() {
  const bool notYet = s_picked == 0 || s_shown || ReadGame<std::uint8_t>(kVarMenuId) != 0xFF ||
                      s_tick - s_hiddenTick < kChoiceSettle;
  if (notYet) return 0;
  const int result = s_picked;
  s_picked = 0;
  return result;
}

}  // namespace kh2coop
