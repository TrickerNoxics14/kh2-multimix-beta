// A body character's command menu (playable Riku). Riku's player row is Sora's (character_skin.cpp), so his menu is
// Sora's:
//  - The Drive row becomes Limit (command 0x51): the game's own Limit page (menu+0x4A8, the Limits of the companions in
//    the party). The menu adds each row with exe+0x3B0F20(page, command, target info, enabled); the root page's builds
//    (exe+0x3F29E0 every frame, exe+0x3F36C0) add Drive (4) there.
//  - The Magic page (menu+0xA8, filled from the spell list at menu+0xB68 by exe+0x3B1840(page, u16 list, 0-ended)) gets
//    his Dark Aura and Dark Shield (his party member's commands 0x262 / 0x263, shown with the spells' icon) after the
//    spells. A page has room for 8 rows (+0x14, 0xC each, up to its cursor at +0x74): six spells and his two moves fill
//    it.
//  - Picked, one of his moves runs an Attack whose first swing is the move's motion (puppet.cpp's execute and motion
//    hooks call BodyCommandInstead / BodyMotionOverride): Dark Aura is Sora's close combo finisher slot 194 (A343: his
//    A330 with his hits, body_motion.cpp), Dark Shield Sora's guard slot 173 (A322: his A400, his barrier). Each costs MP
//    like a spell (kAuraMp, kShieldMp), paid when the move starts through the game's own MP change
//    (exe+0x3D3CF0(actor, delta, 0): more than he has empties it and starts the recharge, as a spell does), and is greyed
//    while MP recharges.
//  - What he can't do stays greyed (exe+0x401D60(command record, actor), the game's state of a command row: 0 usable,
//    5 greyed): the Drive Forms (a form's body and motions are Sora's; putting Valor's body on a copy of him crashes),
//    the summons and Limit Form's Limits (0x2C3).

#include "body_commands.hpp"

#include <windows.h>

#include <cstdint>

#include "character_skin.hpp"
#include "common.hpp"
#include "puppet.hpp"
#include "limit_sync.hpp"
#include "summon_sync.hpp"
#include "offsets.hpp"

namespace kh2coop {
namespace {

constexpr std::uintptr_t kObjectId = 0x914, kStats = 0x5C0;
constexpr std::uintptr_t kStatMp = 0x180;            // stat block: i32 MP, then max MP
constexpr std::uintptr_t kMpRecharging = 0x3C1D10;   // (stat block) -> MP recharging (the game greys spells then)
constexpr std::uintptr_t kChangeMp = 0x3D3CF0;       // (actor, delta, 0): below 0 starts the recharge (MP 0)
constexpr std::uintptr_t kMenuOwner = 0xAE0, kPageMenu = 8, kPageCount = 0x10, kPageRows0 = 0x14;
constexpr std::uintptr_t kMagicPage = 0xA8, kLimitPage = 0x4A8;
constexpr std::uintptr_t kCommandRecord = 0x3B68B0;  // (command id) -> its record (0x30 bytes: u16 id, u16 type, ...)
constexpr std::uintptr_t kRecordIcon = 7;
constexpr std::uintptr_t kAddEntry = 0x3B0F20;
constexpr std::uint8_t kAddEntryBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C,
                                           0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18};
constexpr std::uintptr_t kAddEntries = 0x3B1840;
constexpr std::uint8_t kAddEntriesBytes[] = {0x40, 0x53, 0x41, 0x57, 0x48, 0x83, 0xEC, 0x38, 0x0F, 0xB7, 0x02};
constexpr std::uintptr_t kListHead = ::kh2coop::offsets::kListHead;  // our Sora (the head of the actor chain)
constexpr std::uintptr_t kCommandState = 0x401D60;
constexpr std::uint8_t kCommandStateBytes[] = {0x48, 0x89, 0x5C, 0x24, 0x08, 0x48, 0x89, 0x6C,
                                               0x24, 0x10, 0x48, 0x89, 0x74, 0x24, 0x18};
constexpr std::uintptr_t kFormListed = ::kh2coop::offsets::kFormListed;  // (command record) -> 0 offered, 1 greyed, 2 left out of the FORMS list
constexpr std::uint8_t kFormListedBytes[] = {0x40, 0x53, 0x57, 0x41, 0x56, 0x48, 0x83, 0xEC, 0x30, 0x0F, 0xB7, 0x41, 0x02};
constexpr std::uint16_t kDrive = 4, kSummon = 0x48, kLimit = 0x51, kFormLimit = 0x2C3, kAttack = 1;
// The command menu's second page (menu+0x328, exe+0x3F3860): its fourth row is Limit (0x51, the Limit page's opener)
// once the story has given the Limits (exe+0x39A870), else the empty row 0x68.
constexpr std::uint16_t kDarkAura = 0x262, kDarkShield = 0x263;  // their types are 610 / 611
constexpr std::uint8_t kMagicIcon = 2;
constexpr int kPageRows = 8;
constexpr std::uint64_t kSwingWait = 1500;  // ms: the Attack's first swing comes within this after the pick
constexpr int kAuraMp = 30, kShieldMp = 10;  // MP cost of his two moves

struct Move {
    std::uint16_t command;
    int motion;
    const char* name;
    int mp;
};
constexpr Move kMoves[] = {
    {kDarkAura, 194, "Dark Aura", kAuraMp},
    {kDarkShield, 173, "Dark Shield", kShieldMp},
};
constexpr int kMoveCount = sizeof(kMoves) / sizeof(kMoves[0]);

using PFN_AddEntry = std::uintptr_t(__fastcall*)(std::uintptr_t, std::uint32_t, std::uintptr_t, std::uint32_t);
using PFN_AddEntries = void(__fastcall*)(std::uintptr_t, const std::uint16_t*);
using PFN_CommandState = std::uint64_t(__fastcall*)(std::uintptr_t, std::uintptr_t);
PFN_AddEntry g_realAddEntry = nullptr;
PFN_AddEntries g_realAddEntries = nullptr;
PFN_CommandState g_realCommandState = nullptr;
std::uint64_t(__fastcall* g_realFormListed)(std::uintptr_t) = nullptr;

std::uint32_t g_greyed = 0, g_limitRows = 0, g_magicLogs = 0;
int g_limitKey = -1;
bool g_iconsSet = false;

// The move picked last, till its swing starts.
std::uintptr_t g_armActor = 0;
const Move* g_armMove = nullptr;
std::uint64_t g_armTime = 0;

template <typename T>
T Read(std::uintptr_t a) {
    return *reinterpret_cast<const volatile T*>(a);
}

bool IsBody(std::uintptr_t actor) { return actor && CharacterBodyRow(Read<std::uint32_t>(actor + kObjectId)); }

std::uintptr_t PageOwner(std::uintptr_t page) {
    const std::uintptr_t menu = page ? Read<std::uintptr_t>(page + kPageMenu) : 0;
    return menu ? Read<std::uintptr_t>(menu + kMenuOwner) : 0;
}

std::uintptr_t Record(std::uint16_t command) {
    return reinterpret_cast<std::uintptr_t(__fastcall*)(int)>(GameBase() + kCommandRecord)(command);
}

const Move* MoveFor(std::uint16_t type) {
    for (const Move& m : kMoves)
        if (m.command == type) return &m;
    return nullptr;
}

int Mp(std::uintptr_t actor) {
    const std::uintptr_t stats = Read<std::uintptr_t>(actor + kStats);
    return stats ? Read<std::int32_t>(stats + kStatMp) : 0;
}

bool MpRecharging(std::uintptr_t actor) {
    const std::uintptr_t stats = Read<std::uintptr_t>(actor + kStats);
    return !stats || reinterpret_cast<bool(__fastcall*)(std::uintptr_t)>(GameBase() + kMpRecharging)(stats);
}

// His moves' records show the spells' icon (theirs is 0: his party member's commands aren't shown in a menu).
void SetIcons() {
    if (g_iconsSet) return;
    for (const Move& m : kMoves) {
        const std::uintptr_t r = Record(m.command);
        if (!r || Read<std::uint16_t>(r) != m.command) return;
        DWORD old = 0;
        if (VirtualProtect(reinterpret_cast<void*>(r + kRecordIcon), 1, PAGE_READWRITE, &old))
            *reinterpret_cast<std::uint8_t*>(r + kRecordIcon) = kMagicIcon;
    }
    g_iconsSet = true;
}

// The Limit row's state (row +5: 5 greyed) and the Limit page's commands, each time they change.
void LogLimitRow(std::uintptr_t page, std::uintptr_t row) {
    __try {
        const std::uintptr_t menu = Read<std::uintptr_t>(page + kPageMenu), limits = menu + kLimitPage;
        const int count = Read<int>(limits + kPageCount), state = row ? Read<std::uint8_t>(row + 5) : -1;
        const int key = count * 16 + state;
        if (key == g_limitKey || g_limitRows >= 20) return;
        g_limitKey = key;
        ++g_limitRows;
        char text[128] = {};
        int len = 0;
        for (int i = 0; i < count && i < 8; ++i)
            len += wsprintfA(text + len, " %#x", Read<std::uint16_t>(limits + kPageRows0 + 0xC * i + 2));
        LogLine("body commands: the Drive row is Limit for the body character: state %d; the Limit page has %d%s", state,
            count, text);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

std::uintptr_t __fastcall HookAddEntry(std::uintptr_t page, std::uint32_t command, std::uintptr_t info,
                                       std::uint32_t enabled) {
    bool limit = false;
    if ((command & 0xFFFF) == kDrive) {
        __try {
            if (IsBody(PageOwner(page))) {
                command = kLimit;
                enabled = 1;
                limit = true;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
    }
    const std::uintptr_t row = g_realAddEntry(page, command, info, enabled);
    if (limit) LogLimitRow(page, row);
    return row;
}

void __fastcall HookAddEntries(std::uintptr_t page, const std::uint16_t* ids) {
    std::uint16_t list[kPageRows + 1] = {};
    const std::uint16_t* use = ids;
    __try {
        // His moves run through puppet.cpp's execute hook: without it the game would run his party member's command.
        const std::uintptr_t menu = page ? Read<std::uintptr_t>(page + kPageMenu) : 0;
        if (ids && menu && page == menu + kMagicPage && ProxyCommandExecuteHooked() &&
            IsBody(Read<std::uintptr_t>(menu + kMenuOwner))) {
            SetIcons();
            // The page's free rows: the spells get what his moves leave, the moves never go past the page's 8.
            int open = kPageRows - Read<int>(page + kPageCount);
            open = open < 0 ? 0 : open > kPageRows ? kPageRows : open;
            const int room = open - kMoveCount;
            int n = 0, given = 0;
            for (const std::uint16_t* p = ids; *p && given < 16; ++p, ++given)
                if (n < room) list[n++] = *p;
            for (const Move& m : kMoves)
                if (n < open) list[n++] = m.command;
            list[n] = 0;
            use = list;
            if (g_magicLogs++ == 0) {
                char text[160] = {};
                int len = 0;
                for (int i = 0; i < given && len < 140; ++i) len += wsprintfA(text + len, " %#x", ids[i]);
                LogLine("body commands: the Magic page for the body character: spells%s; %d kept, then his moves", text,
                    n - kMoveCount);
            }
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        use = ids;
    }
    g_realAddEntries(page, use);
}

// While a friend's summon is out nobody drives, as the summoner can't: Donald and Goofy are away for the whole party. With no
// form left in its list the game greys the Drive row and keeps it shut. A form we already wear stays, so its Revert does too.
std::uint64_t __fastcall HookFormListed(std::uintptr_t record) {
    __try {
        if (record && Read<std::uint16_t>(record + 2) == kDrive && Read<std::uint8_t>(GameBase() + offsets::kForm) == 0 &&
            SummonSyncOtherSummonOut())
            return 2;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return g_realFormListed(record);
}

std::uint64_t __fastcall HookCommandState(std::uintptr_t record, std::uintptr_t actor) {
    const std::uint64_t state = g_realCommandState(record, actor);
    __try {
        const std::uint16_t type = record ? Read<std::uint16_t>(record + 2) : 0;
        if ((type == kDrive || type == kSummon || type == kFormLimit) && state < 5 && IsBody(actor)) {
            // The menu asks every frame for every row it shows: the first few only.
            if (g_greyed++ < 6)
                LogLine("body commands: command %#x (type %#x) greyed for %p: not one of Riku's", Read<std::uint16_t>(record),
                    type, reinterpret_cast<void*>(actor));
            return 5;
        }
        // One summon at a time across the party (summon_sync.cpp), and none while another player's Limit runs in our room
        // (limit_sync.cpp): our own Summon row only.
        if (type == kSummon && state < 5 && actor && actor == Read<std::uintptr_t>(GameBase() + kListHead)) {
            if (SummonSyncOtherSummonOut() || SummonSyncResting()) return 5;
            if (LimitShareGreysOurSummon()) {
                static unsigned greyLogs = 0;  // asked every frame for the row: the first few only
                if (greyLogs++ < 4)
                    LogLine("body commands: our Summon row (command %#x) greyed: another player's Limit runs in our room "
                        "(until our allies are back from it)", Read<std::uint16_t>(record));
                return 5;
            }
        }
        if (const Move* m = MoveFor(type)) {
            if (state < 5 && IsBody(actor) && (MpRecharging(actor) || Mp(actor) <= 0)) return 5;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return state;
}

}  // namespace

const std::uint16_t* BodyCommandInstead(std::uintptr_t menu, const std::uint16_t* command, bool& refused) {
    refused = false;
    if (!command) return nullptr;
    __try {
        const Move* m = MoveFor(command[1]);
        const std::uintptr_t player = m && menu ? Read<std::uintptr_t>(menu + kMenuOwner) : 0;
        if (!m || !IsBody(player)) return nullptr;
        if (MpRecharging(player) || Mp(player) <= 0) {
            LogLine("body commands: %s refused: MP %d of %d%s", m->name, Mp(player), m->mp,
                MpRecharging(player) ? " (recharging)" : "");
            refused = true;
            return nullptr;
        }
        const std::uintptr_t attack = Record(kAttack);
        if (!attack) {
            refused = true;
            return nullptr;
        }
        g_armActor = player;
        g_armMove = m;
        g_armTime = GetTickCount64();
        return reinterpret_cast<const std::uint16_t*>(attack);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        refused = true;
        return nullptr;
    }
}

void BodyCommandExecuted(bool ok) {
    if (!g_armMove) return;
    LogLine("body commands: %s picked: its Attack %s", g_armMove->name, ok ? "runs" : "was refused");
    if (!ok) g_armMove = nullptr;
}

int BodyMotionOverride(std::uintptr_t actor, int motion, bool blocked) {
    if (!g_armMove || actor != g_armActor || motion < 150 || motion > 199) return motion;
    const Move* m = g_armMove;
    g_armMove = nullptr;
    if (GetTickCount64() - g_armTime > kSwingWait) return motion;
    if (blocked) {
        // Not on a later swing he didn't pick it for: dropped, its MP kept.
        LogLine("body commands: %s dropped: its swing %d was blocked", m->name, motion);
        return motion;
    }
    __try {
        const int before = Mp(actor);
        reinterpret_cast<std::uint64_t(__fastcall*)(std::uintptr_t, int, int)>(GameBase() + kChangeMp)(actor, -m->mp, 0);
        LogLine("body commands: %s: motion %d in place of the swing %d; MP %d -> %d", m->name, m->motion, motion, before,
            Mp(actor));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return m->motion;
}

void BodyCommandsInit() {
    // Always on (not a co-op hook): looks work in single player too (co-op is off after a plain NEW GAME / LOAD). With no
    // look worn the hooks hand every call on unchanged.
    InstallHookAlways(kCommandState, kCommandStateBytes, sizeof(kCommandStateBytes),
                 reinterpret_cast<void*>(HookCommandState), reinterpret_cast<void**>(&g_realCommandState),
                 "command state (body characters: no Drive Forms or summons; MP for their moves)");
    InstallHook(kFormListed, kFormListedBytes, sizeof(kFormListedBytes), reinterpret_cast<void*>(HookFormListed),
                reinterpret_cast<void**>(&g_realFormListed), "forms offered (none while a friend's summon is out)");
    InstallHookAlways(kAddEntry, kAddEntryBytes, sizeof(kAddEntryBytes), reinterpret_cast<void*>(HookAddEntry),
                 reinterpret_cast<void**>(&g_realAddEntry), "menu row add (body characters: Limit in Drive's place)");
    InstallHookAlways(kAddEntries, kAddEntriesBytes, sizeof(kAddEntriesBytes), reinterpret_cast<void*>(HookAddEntries),
                 reinterpret_cast<void**>(&g_realAddEntries), "menu rows add (body characters: their moves as magic)");
}

}  // namespace kh2coop
