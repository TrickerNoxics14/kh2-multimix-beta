// A look's own voice: Riku, as the body character and as his look on Sora's moves, speaks with Riku's battle voice
// clips instead of Sora's, and Roxas's looks speak with Roxas's (member 14, P_EX110).
//
// How the game picks a battle voice:
// - Each room load fills a cache of three voice banks (exe+0x2A244A8, 12 bytes each: flags, member, number):
//   exe+0x3CDD60 calls exe+0x3CDE50(object, heap) for the player (0x236) and the two party members (0x237, 0x238).
//   That reads the object's row (exe+0x3DFEB0, which turns 0x236 into the player's body through our SelectForm and
//   LookupRow hooks) for its character member at row+0x4C (1 Sora ... 13 Riku, names at exe+0x74BEB0) and loads
//   voice/us/battle/<world>0_<name>.win32.scd.
// - A player-class actor's constructor (exe+0x3D5840) binds its voice component (actor+0xD78, its handle at +0xBB4)
//   to the cache place of its own row's member (exe+0x3B5B20 reads it, exe+0x3CDA70 finds the place); with no bank
//   of that member in the cache it gets no voice.
// - A motion's voice trigger (0x0D / 0x0E, exe+0x40E107) calls the class's method +0xA0, exe+0x3D5180(class, actor,
//   id, extra): exe+0x3CDB60(member, id, partner, &priority) picks a clip from the game's voice table
//   (*(exe+0x2A244E0): 14-byte entries {member, id, priority, pad, 5 x (clip, weight)}), and exe+0x3DAD90 queues it
//   on the actor's component, whose bank it plays from. The table comes from 00battle.bin's "vtbl" entry (exe+0x3F4C30
//   -> exe+0x3CDD20: {u32 version, u32 count} then the entries). The ids mean the same lines for everyone (29, 30 hurt,
//   1 a heavy hit, 2 knocked out, 3 calling a partner, 4 an attack, 5 a finisher, 6 a jump attack, 7 a combo shout and
//   every spell's start, 8 a special; 11-13 and 22-25 are spell names, from the "magc" records' +0x34..+0x36).
//   Sora (1) has 23 ids; Riku (13) 18, only 8 of them Sora's (0, 1, 2, 3, 4, 6, 29, 30); Roxas (14) 14, 13 of them
//   Sora's (0-7, 26-30) plus 33.
//
// Row +0x4C is also the character for stats, Limits and the party, so a look keeps Sora's there (its gameplay identity).
// Instead: our player's bank is the look's (Riku's object 0x819: <world>0_riku, a copy of eh0_riku made for every
// world by tools/make_riku_skin.py; Roxas's 0x5A: <world>0_roxas, copies of tt0_roxas by tools/make_roxas_voice.py),
// and the look's voice lines are looked up as its character's, on a component bound to that bank. A look whose game
// has no bank of its character (another player's copy of him in a Sora player's game: the cache has room for three)
// stays silent rather than speaking with Sora's voice. A line the character has is his own; a line he lacks takes his
// nearest one (Nearest), or none: a spell name Roxas never had stays silent (Sora's clip numbers mean nothing in
// another character's bank).
#include "look_voice.hpp"

#include <windows.h>

#include <cstdint>

#include "bank_load_rules.hpp"
#include "character_skin.hpp"
#include "common.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

constexpr std::uintptr_t kLoadBank = 0x3CDE50;  // (object, heap)
constexpr std::uint8_t kLoadBankBytes[] = {0x85, 0xC9, 0x0F, 0x84, 0x93, 0x01, 0x00, 0x00,
                                           0x41, 0x56, 0x48, 0x83, 0xEC, 0x70, 0x48, 0x8B};
constexpr std::uintptr_t kVoice = 0x3D5180;     // (class, actor, voice id, extra): the base player class's (+0xA0)
constexpr std::uint8_t kVoiceBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x56, 0x48, 0x83,
                                        0xEC, 0x20, 0x8B, 0x8A, 0xB4, 0x0B, 0x00, 0x00};
// (actor, voice id, extra): the same for our player, whose class (object exe+0x750300, vtable exe+0x5CBA28) has
// +0xA0 = exe+0x404D00, which goes here unless actor+0xDE0 is 6 (the hook above never sees it).
constexpr std::uintptr_t kPlayerVoice = 0x3D69B0;
constexpr std::uint8_t kPlayerVoiceBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x10, 0x44, 0x89, 0x44,
                                              0x24, 0x18, 0x56, 0x48, 0x83, 0xEC, 0x20, 0x48};
constexpr std::uintptr_t kBankPlace = 0x3CDA70;  // (member) -> its bank's place in the cache, -1 none
constexpr std::uintptr_t kRowLookup = 0x3E0F10;  // (object) -> its row
constexpr std::uintptr_t kDecode = 0x4AD270;     // (handle) -> pointer
constexpr std::uintptr_t kEncode = 0x4AD240;     // (pointer) -> handle
constexpr std::uintptr_t kComponentVtable = 0x5C6AC8;
constexpr std::uint32_t kPlayerObject = 0x236;
constexpr std::uintptr_t kListHead = ::kh2coop::offsets::kListHead;  // the actor list's head: our player
// actor
constexpr std::uintptr_t kRowHandle = 0x8, kObjectId = 0x914, kVoiceHandle = 0xBB4, kComponent = 0xD78;
constexpr std::uintptr_t kRowMember = 0x4C;  // row: u16
constexpr std::uintptr_t kVoiceTable = 0x2A244E0;  // u64: 00battle.bin's "vtbl" (exe+0x3CDD20 sets it)
constexpr int kRikuMember = 13, kRoxasMember = 14;
// the component (actor+0xD78): what the constructor sets when it binds one
constexpr std::uintptr_t kCompBound = 0xD80, kCompClip = 0xD84, kCompState = 0xD88, kCompFlags = 0xD90,
                         kCompBank = 0xD98;

using PFN_LoadBank = void(__fastcall*)(int, std::uintptr_t);
using PFN_Voice = void(__fastcall*)(std::uintptr_t, std::uintptr_t, int, int);
using PFN_PlayerVoice = void(__fastcall*)(std::uintptr_t, int, int);
PFN_LoadBank g_realLoadBank = nullptr;
PFN_Voice g_realVoice = nullptr;
PFN_PlayerVoice g_realPlayerVoice = nullptr;
// One voice call, to hand on to the game's own with a line: through the class method or the player's.
struct Call {
    std::uintptr_t cls, actor;
    int extra;
    bool player;
};
void Real(const Call& c, int line) {
    if (c.player) g_realPlayerVoice(c.actor, line, c.extra);
    else g_realVoice(c.cls, c.actor, line, c.extra);
}
std::uint32_t g_played = 0, g_silent = 0, g_bound = 0, g_banks = 0;

template <typename T>
T Read(std::uintptr_t a) {
    return *reinterpret_cast<const volatile T*>(a);
}
std::uintptr_t Decode(std::uint32_t h) {
    return reinterpret_cast<std::uintptr_t(__fastcall*)(std::uint32_t)>(GameBase() + kDecode)(h);
}

// The character member of a game object (its row's +0x4C), 0 if none.
int MemberOf(std::uint32_t object) {
    const std::uintptr_t row = reinterpret_cast<std::uintptr_t(__fastcall*)(unsigned)>(GameBase() + kRowLookup)(object);
    return row ? Read<std::uint16_t>(row + kRowMember) : 0;
}

bool HasLine(int member, int id);

// ---- Extra banks: every player's character can be heard -----------------------------------------------------------
// The room's three-place cache (exe+0x2A244A8) is only bookkeeping: a "place" is the id the bank is loaded under in the
// sound engine, which keeps its banks in an open list (Axa::BankEntry, head exe+0x713450) found by (id, kind -1) and
// has no slot table (exe+0x1DF0E0 -> exe+0x1DF560 -> exe+0x13B2E0; playback exe+0x139B70 walks the list). So the
// characters the cache lacks this room (Sora when we wear Roxas or Riku, Roxas or Riku when another player wears them)
// are loaded under ids of ours, 0x40 + member, the way exe+0x3CDE50 loads the cache's, and the cache's lookup
// exe+0x3CDA70 (member -> place: the player-class constructor exe+0x3D5840 binds every copy's voice through it, and
// Speak below) knows them. Loading a bank under an id that has one deletes the old one first (exe+0x1DF560), so a
// room reload replaces them cleanly.
constexpr std::uintptr_t kCache = 0x2A244A8;       // 3 x {u32 flags (bit 0 used), u32 member, u32 number}
constexpr std::uintptr_t kLoaderTask = 0x2A244D8;  // u64: the room-load task while exe+0x3CDD60 runs
constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;     // u8: the world
constexpr std::uintptr_t kPlaceRow = 0x3A58C0;     // (-1, -1) -> the room's place row; u16 +0x30 its bank number
constexpr std::uintptr_t kLanguage = 0x1501D0;     // () -> 0 / 7 = Japanese voices
constexpr std::uintptr_t kWorldPrefix = 0x1531F0;  // (world) -> "tt", "hb" ...
constexpr std::uintptr_t kFormat = 0x7C540;        // sprintf
constexpr std::uintptr_t kPathJp = 0x5C5E20, kPathUs = 0x5C5E48;  // "voice/jp|us/battle/%s%d_%s.win32.scd"
constexpr std::uintptr_t kMemberNames = 0x74BEB0;  // const char*[16]: 1 sora ... 13 riku, 14 roxas
constexpr std::uintptr_t kFileSize = 0x3F95F0;     // (path) -> its size in the game's archives or the mod's files, 0 none
constexpr std::uintptr_t kLoadFile = 0x3A0B30;     // (path, heap, callback, user): reads the file, then the callback
constexpr std::uintptr_t kBankLoaded = 0x3CDDF0;   // the cache's callback: gives the file to the sound engine as `user`
constexpr std::uintptr_t kTaskWait = 0x150060;     // (task, 0): lets the load run one step
constexpr std::uint8_t kPlaceOfBytes[] = {0x33, 0xD2, 0x48, 0x8D, 0x05, 0x33, 0x6A, 0x65,
                                          0x02, 0x4C, 0x8D, 0x05, 0x50, 0x6A, 0x65, 0x02};
constexpr int kExtraBase = 0x40;
// The sound engine's bank list (exe+0x713450 = the head entry; entry +8 next, +0x48 id, +0x4C kind) and its
// pending-copy count exe+0x13A4A0 (no arguments; nonzero while a bank's copy thread, exe+0x13C250, still reads its
// source).
constexpr std::uintptr_t kBankList = 0x713450, kCopiesPending = 0x13A4A0;
constexpr std::uint8_t kCopiesPendingBytes[] = {0x33, 0xD2, 0x48, 0x39, 0x15, 0x5F, 0x18, 0x78,
                                                0x00, 0x75, 0x03, 0x33, 0xC0, 0xC3, 0x48, 0x8B};
constexpr int kDrainLimitMs = 250;  // per bank: a stuck copy thread costs at most this at a room load
bool g_drainOn = false;
struct Extra {
    int member;
    int world = -1, number = -1;
    bool loaded = false;
};
Extra g_extras[] = {{1}, {kRikuMember}, {kRoxasMember}};  // Sora, Riku, Roxas
bool g_extrasOn = false;
using PFN_PlaceOf = int(__fastcall*)(int);
PFN_PlaceOf g_realPlaceOf = nullptr;

// The sound engine's bank entry under (id, kind -1), 0 when there is none (or the list cannot be read: -1 is never returned).
std::uintptr_t FindBank(int id) {
    __try {
        std::uintptr_t e = Read<std::uintptr_t>(GameBase() + kBankList);
        for (int guard = 0; e && guard < 4096; ++guard, e = Read<std::uintptr_t>(e + 8))
            if (Read<std::int32_t>(e + 0x48) == id && Read<std::int32_t>(e + 0x4C) == -1) return e;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("look voice: the sound engine's bank list could not be read (id %#x)", id);
    }
    return 0;
}

// Wait until no bank copy thread runs, before the next voice file is read to the same top-block address (or the block
// is released). Bounded. Returns the copies still pending (0 = drained).
// This is defence in depth, not the only wait. The sound fiber (exe+0x1E0140) runs the type-3 load message (copy
// thread started, entry+0x6C = 1) and then loops on exe+0x13A4A0 with no timeout before it calls the load-complete
// callback (exe+0x3CE030) that both loaders wait for, so a drain that gives up should be unreachable. A TIMED OUT /
// GAVE UP line in the log means it is not.
int DrainBankCopies(const char* what, unsigned id) {
    if (!g_drainOn) return 0;
    static int s_checks = 0, s_acted = 0;
    int pending = 0, waited = 0;
    const std::uint64_t start = GetTickCount64();
    __try {
        auto count = [] { return reinterpret_cast<int(__fastcall*)()>(GameBase() + kCopiesPending)(); };
        pending = count();
        const int first = pending;
        while (bank_load::DrainDecision(pending, waited, kDrainLimitMs) == bank_load::Drain::Wait) {
            Sleep(1);  // a real sleep: the copy thread has the lowest priority and must get the CPU
            waited = static_cast<int>(GetTickCount64() - start);
            pending = count();
        }
        if (first > 0 || s_checks++ < 6) {
            const bool gaveUp = pending > 0;
            if (!first || s_acted++ < 40 || gaveUp)
                LogLine("look voice: %s (%s %#x): copies pending %d at first, %d at the end, waited %d ms",
                    gaveUp ? "WARN bank copy drain TIMED OUT" : (first ? "bank copy drain waited" : "bank copy drain idle"), what, id,
                    first, pending, waited);
            if (gaveUp) {  // the callers carry on, so say what happens next
                static int s_gaveUp = 0;
                if (s_gaveUp++ < 20)
                    LogLine("look voice: bank copy drain GAVE UP (%s %#x, give-ups so far %d): the next voice file is read onto the same "
                            "block while %d copy thread(s) may still read it (the engine's fiber should have waited; this line means it did not)",
                        what, id, s_gaveUp, pending);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        g_drainOn = false;  // never fault the room load again; the rest of the run behaves as before
        LogLine("look voice: the bank copy count faulted; the drain is OFF for this run");
        return 0;
    }
    return pending;
}

int CachePlace(int member) {  // the game's own: exe+0x3CDA70 (it ignores the used bit, so does this)
    for (int i = 0; i < 3; ++i)
        if (Read<std::uint32_t>(GameBase() + kCache + 12 * i + 4) == static_cast<std::uint32_t>(member)) return i;
    return -1;
}

int __fastcall HookPlaceOf(int member) {
    const int place = CachePlace(member);
    if (place >= 0 || !g_extrasOn) return place;
    for (const Extra& e : g_extras)
        if (e.member == member && e.loaded) {
            static int logged = 0;
            if (logged++ < 12) LogLine("look voice: member %d's voice is in the extra bank %#x", member, kExtraBase + member);
            return kExtraBase + member;
        }
    return -1;
}

int VoiceLanguage() { return reinterpret_cast<int(__fastcall*)()>(GameBase() + kLanguage)(); }

// A character's voice file for a world. True when it is the English one.
bool VoicePath(char (&path)[96], int member, int world, int number) {
    const std::uintptr_t base = GameBase();
    const char* name = Read<const char*>(base + kMemberNames + 8 * member);
    const char* prefix = reinterpret_cast<const char*(__fastcall*)(int)>(base + kWorldPrefix)(world);
    path[0] = 0;
    if (!name || !prefix) return false;
    const auto format = [&](std::uintptr_t text) {
        reinterpret_cast<int(*)(char*, const char*, ...)>(base + kFormat)(path, reinterpret_cast<const char*>(base + text), prefix,
            number, name);
    };
    format(kPathJp);
    if (!bank_load::EnglishBank(VoiceLanguage(), reinterpret_cast<long long(__fastcall*)(const char*)>(base + kFileSize)(path) > 0))
        return false;
    format(kPathUs);
    return true;
}

// Loads a voice file under `id`, as exe+0x3CDE50 does: waits for the callback (a missing file calls it too, with nothing).
void LoadVoiceFile(const char* path, std::uintptr_t heap, int id) {
    const std::uintptr_t base = GameBase();
    reinterpret_cast<void(__fastcall*)(const char*, std::uintptr_t, std::uintptr_t, std::uintptr_t)>(base + kLoadFile)(
        path, heap, base + kBankLoaded, static_cast<std::uintptr_t>(id));
    const std::uintptr_t task = Read<std::uintptr_t>(base + kLoaderTask);
    *reinterpret_cast<volatile std::uint32_t*>(task + 0x18) = 1;
    do {
        reinterpret_cast<void(__fastcall*)(std::uintptr_t, int)>(base + kTaskWait)(task, 0);
    } while (Read<std::uint32_t>(Read<std::uintptr_t>(base + kLoaderTask) + 0x18) != 0);
}

int RoomVoiceNumber() {
    const std::uintptr_t row = reinterpret_cast<std::uintptr_t(__fastcall*)(int, int)>(GameBase() + kPlaceRow)(-1, -1);
    return row ? Read<std::uint16_t>(row + 0x30) : 0;
}

// Our look's bank in the cache after the game loaded it: with Japanese voices the game asked for a file that may not be there.
void LoadEnglishInstead(int member, std::uintptr_t heap) {
    __try {
        const std::uintptr_t base = GameBase();
        const int place = CachePlace(member);
        if (!bank_load::JapaneseVoices(VoiceLanguage()) || place < 0 || !Read<std::uintptr_t>(base + kLoaderTask)) return;
        char path[96] = {};
        if (!VoicePath(path, member, Read<std::uint8_t>(base + kNow), RoomVoiceNumber())) return;
        LoadVoiceFile(path, heap, place);
        static int logged = 0;
        if (logged++ < 12) LogLine("look voice: no Japanese voice for member %d here: %s instead", member, path);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("look voice: the English voice bank load faulted; skipped");
    }
}

// Inside the room-load task, with its heap (exe+0x3CDD60 after the cache's third bank): the extra banks this room needs.
void LoadExtras(std::uintptr_t heap) {
    if (!g_extrasOn || !CoopOn()) return;
    __try {
        const std::uintptr_t base = GameBase();
        if (!Read<std::uintptr_t>(base + kLoaderTask)) return;
        const int world = Read<std::uint8_t>(base + kNow);
        const int number = RoomVoiceNumber();
        for (Extra& e : g_extras) {
            if (CachePlace(e.member) >= 0) continue;  // the game's cache has it
            if (e.loaded && e.world == world && e.number == number) continue;  // still the one loaded under our id
            char path[96] = {};
            VoicePath(path, e.member, world, number);
            if (!path[0]) continue;
            const std::uintptr_t before = g_drainOn ? FindBank(kExtraBase + e.member) : 0;  // an OLD room's bank of this id
            LoadVoiceFile(path, heap, kExtraBase + e.member);
            // The next file lands on the same top-block address: let this bank's copy finish first
            DrainBankCopies("extra", static_cast<unsigned>(kExtraBase + e.member));
            if (g_drainOn) {
                // loaded only when the engine now holds a NEW bank under the id (a missing file registers nothing)
                const std::uintptr_t now = FindBank(kExtraBase + e.member);
                if (!bank_load::ExtraUsable(before, now)) {
                    e.loaded = false;
                    static int missing = 0;
                    if (missing++ < 12) LogLine("look voice: no bank under id %#x after loading %s (file missing or bank list full): not used", kExtraBase + e.member, path);
                    continue;
                }
                if (bank_load::ExtraSameEntry(before, now)) {  // heap reuse (normal) or the old bank kept: cannot tell, keep it
                    static int same = 0;
                    if (same++ < 12) LogLine("look voice: extra bank id %#x sits at the old entry address %#llx (heap reuse); kept as loaded", kExtraBase + e.member, static_cast<unsigned long long>(now));
                }
            }
            e.loaded = true;
            e.world = world;
            e.number = number;
            static int logged = 0;
            if (logged++ < 24) LogLine("look voice: extra voice bank %s under id %#x (not in this room's cache)", path, kExtraBase + e.member);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("look voice: an extra voice bank load faulted; skipped");
    }
}

constexpr std::uint32_t kPartyObject2 = 0x238;  // the cache's third bank: the second party member's

void __fastcall HookLoadBankBody(int object, std::uintptr_t heap);
void __fastcall HookLoadBank(int object, std::uintptr_t heap) {
    HookLoadBankBody(object, heap);
    // Each cache bank's copy must finish before the next file is read to the same block (not only the last)
    if (bank_load::DrainAfterCacheBank(static_cast<std::uint32_t>(object))) DrainBankCopies("cache", static_cast<unsigned>(object) & 0xFFFFFFF);
    if ((static_cast<std::uint32_t>(object) & 0xFFFFFFF) == kPartyObject2) LoadExtras(heap);  // the cache's last bank
}

void __fastcall HookLoadBankBody(int object, std::uintptr_t heap) {
    const std::uint32_t voice = (static_cast<std::uint32_t>(object) & 0xFFFFFFF) == kPlayerObject ? CharacterOwnVoiceObject() : 0;
    if (voice) {
        const int member = MemberOf(voice);
        if (g_banks++ < 20) {
            // how many of Sora's and his lines the game's table has (a wrong table layout shows here: 0 / 0)
            int sora = 0, his = 0;
            for (int id = 0; id < 64; ++id) {
                sora += HasLine(1, id) ? 1 : 0;
                his += HasLine(member, id) ? 1 : 0;
            }
            LogLine("look voice: the room's voice banks: ours is object %#x's (member %d, %d lines; Sora has %d), not Sora's",
                voice, member, his, sora);
        }
        g_realLoadBank(static_cast<int>(voice), heap);
        LoadEnglishInstead(member, heap);
        return;
    }
    g_realLoadBank(object, heap);
}

// The game's voice table has a line `id` for character `member` (the lookup exe+0x3CDB60 does: byte 0 member, byte 1
// id, from entry +8, 14 bytes each).
bool HasLine(int member, int id) {
    __try {
        const std::uintptr_t table = Read<std::uintptr_t>(GameBase() + kVoiceTable);
        if (!table) return false;
        const std::uint32_t count = Read<std::uint32_t>(table + 4);
        for (std::uint32_t i = 0; i < count && i < 1024; ++i) {
            const std::uintptr_t e = table + 8 + 14 * i;
            if (Read<std::uint8_t>(e) == member && Read<std::uint8_t>(e + 1) == id) return true;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return false;
}

// The line a character plays for Sora's line `id`: his own when he has it, else his nearest one, else `id` (which he
// lacks: silent). Riku (13): a finisher (5) his heavier attack (6), the combo lines (7, 36) his attack (4). Roxas (14):
// Sora's 36 is the same line as 7 (the same clips), so his own 7; a special (8) his long attack shout (6).
int Nearest(int member, int id) {
    if (HasLine(member, id)) return id;
    if (member == kRikuMember) {
        switch (id) {
            case 5: return 6;
            case 7: case 36: return 4;
            default: return id;
        }
    }
    if (member == kRoxasMember) {
        switch (id) {
            case 36: return 7;
            case 8: return 6;
            default: return id;
        }
    }
    return id;
}

void Speak(const Call& c, int id) {
    const std::uintptr_t actor = c.actor;
    std::uint32_t voice = 0;
    __try {
        // By its row: a skin's actor keeps Sora's object id; a body character's has his own.
        voice = actor ? CharacterVoiceObjectOfRow(Decode(Read<std::uint32_t>(actor + kRowHandle))) : 0;
        if (!voice && actor) voice = CharacterVoiceObject(Read<std::uint32_t>(actor + kObjectId));
        // Our own player in a body that isn't one of the look's rows (body Riku in a world body, which stays Sora's):
        // our bank is the look's (HookLoadBank), so his lines are too.
        if (!voice && actor && actor == Read<std::uintptr_t>(GameBase() + kListHead)) voice = CharacterOwnVoiceObject();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        voice = 0;
    }
    if (!voice) {
        Real(c, id);
        return;
    }
    std::uint16_t* member = nullptr;
    std::uint16_t was = 0;
    __try {
        const int own = MemberOf(voice);
        const int place = own ? reinterpret_cast<int(__fastcall*)(int)>(GameBase() + kBankPlace)(own) : -1;
        const std::uintptr_t row = Decode(Read<std::uint32_t>(actor + kRowHandle));
        if (place < 0 || !row) {
            if (g_silent++ < 10)
                LogLine("look voice: line %d of a look with member %d's voice (object %#x): no bank of his in this room's "
                    "cache: silent", id, own, Read<std::uint32_t>(actor + kObjectId));
            return;
        }
        // The component plays from its bank: bound to his (the constructor bound it to Sora's, or to none).
        if (!Decode(Read<std::uint32_t>(actor + kVoiceHandle))) {
            *reinterpret_cast<volatile std::uint32_t*>(actor + kCompClip) = 0xFFFFFFFF;
            *reinterpret_cast<volatile std::uint64_t*>(actor + kCompState) = 0;
            *reinterpret_cast<volatile std::uint32_t*>(actor + kCompFlags) = 0x1800;
            *reinterpret_cast<volatile std::uintptr_t*>(actor + kComponent) = GameBase() + kComponentVtable;
            *reinterpret_cast<volatile std::int32_t*>(actor + kCompBank) = place;
            *reinterpret_cast<volatile std::uint32_t*>(actor + kCompBound) = 1;
            *reinterpret_cast<volatile std::uint32_t*>(actor + kVoiceHandle) = static_cast<std::uint32_t>(
                reinterpret_cast<std::uint64_t(__fastcall*)(std::uintptr_t)>(GameBase() + kEncode)(actor + kComponent));
            if (g_bound++ < 10) LogLine("look voice: a voice component for %p, on his bank (place %d)", reinterpret_cast<void*>(actor), place);
        } else if (Read<std::int32_t>(actor + kCompBank) != place) {
            *reinterpret_cast<volatile std::int32_t*>(actor + kCompBank) = place;
            if (g_bound++ < 10) LogLine("look voice: %p's voice moved to his bank (place %d)", reinterpret_cast<void*>(actor), place);
        }
        const int line = Nearest(own, id);
        // The line is looked up as his: the row says Sora's member for the length of the call.
        member = reinterpret_cast<std::uint16_t*>(row + kRowMember);
        was = *member;
        *member = static_cast<std::uint16_t>(own);
        Real(c, line);
        *member = was;
        member = nullptr;
        if (g_played++ < 12)
            LogLine("look voice: line %d (as %d%s) played in member %d's voice", id, line,
                HasLine(own, line) ? "" : ", which he lacks: silent", own);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        if (member) *member = was;
        LogLine("look voice: a line faulted; skipped");
    }
}

void __fastcall HookVoice(std::uintptr_t cls, std::uintptr_t actor, int id, int extra) {
    Speak(Call{cls, actor, extra, false}, id);
}

void __fastcall HookPlayerVoice(std::uintptr_t actor, int id, int extra) {
    Speak(Call{0, actor, extra, true}, id);
}

}  // namespace

void LookVoiceInit() {
    // Always on (not a co-op hook): looks work in single player too (co-op off after a plain NEW GAME / LOAD). With no
    // look worn the hooks hand every call on unchanged.
    // The bank goes last: with Riku's bank in place of Sora's but no line hooks, our player would be silent.
    const bool a = InstallHookAlways(kVoice, kVoiceBytes, sizeof(kVoiceBytes), reinterpret_cast<void*>(HookVoice),
                                reinterpret_cast<void**>(&g_realVoice), "voice line, player class (a look's own voice)");
    const bool b = a && InstallHookAlways(kPlayerVoice, kPlayerVoiceBytes, sizeof(kPlayerVoiceBytes),
                                     reinterpret_cast<void*>(HookPlayerVoice), reinterpret_cast<void**>(&g_realPlayerVoice),
                                     "voice line, our player (a look's own voice)");
    const bool c = b && InstallHookAlways(kLoadBank, kLoadBankBytes, sizeof(kLoadBankBytes), reinterpret_cast<void*>(HookLoadBank),
                                     reinterpret_cast<void**>(&g_realLoadBank), "voice bank load (a look's own bank)");
    // Wait for each bank's copy thread between voice loads (see DrainBankCopies).
    g_drainOn = c && ExeCodeIs(kCopiesPending, kCopiesPendingBytes, sizeof(kCopiesPendingBytes));
    LogLine("look voice: bank copy drain %s", g_drainOn ? "on (a bank's copy finishes before the next voice file is read)" : "off");
    LogLine("look voice: %s", c ? "on: Riku and Roxas speak with their own voices" : "OFF: a hook failed");
    // In co-op, every player's character is heard: the banks the room's cache lacks are loaded under ids of ours.
    if (c)
        g_extrasOn = InstallHookAlways(kBankPlace, kPlaceOfBytes, sizeof(kPlaceOfBytes), reinterpret_cast<void*>(HookPlaceOf),
                                       reinterpret_cast<void**>(&g_realPlaceOf), "voice bank place (extra banks)");
    LogLine("look voice: extra voice banks %s", g_extrasOn ? "on (co-op: Sora, Riku and Roxas copies keep their voices)"
                                                         : "off (another player's character may be silent)");
}

}  // namespace kh2coop
