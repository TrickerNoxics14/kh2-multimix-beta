// Limit files preload: see limit_preload.hpp. Sender: when the game's file list holds Limit files of the known table
// (limit_file.hpp), say so now and then. Receiver: ask the game for the files another player has and we have not, only
// when every gate of limit_file::PreloadRefusal passes (the pattern of eternal_session.cpp's Session preload).

#include "limit_preload.hpp"

#include <windows.h>

#include <cstdio>
#include <cstring>

#include "avatar_link.hpp"
#include "common.hpp"
#include "follow.hpp"
#include "form_look.hpp"
#include "heap_guard.hpp"
#include "limit_file.hpp"
#include "party_link.hpp"
#include "offsets.hpp"

namespace kh2coop {

namespace {

namespace lf = limit_file;

constexpr std::uint32_t kTag = 0x6B32484B;  // "KH2k"
constexpr std::uint16_t kVersion = 2;  // 2: paths instead of hashes of a closed table

#pragma pack(push, 1)
struct FilesPacket {
    std::uint32_t tag;
    std::uint16_t ver;
    std::uint32_t buildId;
    std::uint16_t roomId;
    std::uint8_t count;
    char paths[lf::kMaxFiles][lf::kPathLen];  // NUL-padded, validated by limit_file::NormalizeLimitPath on both ends
};
#pragma pack(pop)
static_assert(sizeof(FilesPacket) == 4 + 2 + 4 + 2 + 1 + lf::kPathLen * lf::kMaxFiles, "KH2k v2 packet: 237 bytes");
static_assert(sizeof(FilesPacket) < 1200, "KH2k packet fits one datagram");

constexpr std::uintptr_t kResHead = 0x29F33C8;       // the loaded-file list: +1 state (3 = in), +4 name, +0x58 data, +0x70 next
constexpr std::uintptr_t kHandleToActor = 0x4AD270;  // (handle) -> object
constexpr std::uintptr_t kLoadFile = 0x39DF10;       // (path, group, flags, 0): the game's file load (eternal_session.cpp)
constexpr std::uintptr_t kForm = ::kh2coop::offsets::kForm;       // our Drive Form worn: 0 none
constexpr std::uintptr_t kNow = ::kh2coop::offsets::kNow;
constexpr int kGroup = 0x1388;                       // group 5000: the Drive / Limit area, where the game puts a Limit's files

constexpr std::uint64_t kScanPeriodMs = 500;
constexpr std::uint64_t kRemoteFreshMs = 45000;      // a friend's list older than this (3 keepalives) is forgotten

struct Remote {
    char paths[lf::kMaxFiles][lf::kPathLen] = {};
    int count = 0;
    std::uint64_t stampMs = 0;
};

unsigned gListGen = 0;  // counts changes of any friend's announced list (a changed list ends a thrash hold)
unsigned gCntDrops = 0, gCntThrashHeld = 0;  // files we ASKED for, saw loaded, and the game dropped again; asks held back by the thrash rule
std::uint64_t gLastDropMs = 0;               // when the last one was dropped
char gLastDropPath[lf::kPathLen] = {};
Remote gRemote[kPartyPlayerCount];
std::uint64_t gLastScanMs = 0;
// Sender
char gSentPaths[lf::kMaxFiles][lf::kPathLen] = {};
int gSentCount = 0;
std::uint64_t gSentAtMs = 0;
std::uint16_t gSentRoom = 0xFFFF;
// Receiver
std::uint16_t gRoom = 0xFFFF;
std::uint64_t gRoomSinceMs = 0;
// One slot per path a friend announced (the table is open; with all slots taken, the oldest is reused).
constexpr int kSlots = 24;
struct Slot {
    char path[lf::kPathLen] = {};
    std::uint64_t askedAt = 0;   // when it was last asked for (0 = never)
    bool pending = false;
    bool wasLoaded = false;      // seen loaded (state 3) since the last drop
    int drops = 0;               // drops inside the last 30 s window (limit_file::NoteDrop)
    std::uint64_t dropWindowMs = 0;
    std::uint64_t lastDropMs = 0;
    unsigned genAtDrop = 0;      // gListGen when it was dropped
    bool thrashLogged = false;
    unsigned refusedLogged = 0;  // the refusal last logged for it (changes only)
    std::uint64_t lastUse = 0;
};
Slot gSlots[kSlots];
char gSeen[32][lf::kPathLen] = {};   // paths whose first sighting in our own list was logged
int gSeenCount = 0;
unsigned gCntNoFile = 0;             // remote Limit events dropped for a missing file (LimitPreloadNoteNoFile)
// Counters (one 30 s line while anything changed)
unsigned gCntSent = 0, gCntReceived = 0, gCntAsked = 0, gCntLoaded = 0, gCntRefused = 0, gCntGone = 0;
unsigned gCntRefusedBy[12] = {};
unsigned gStatsAtTotal = 0;
std::uint64_t gStatsMs = 0;

std::uint64_t NowMs() { return GetTickCount64(); }

std::uintptr_t Decode(std::uint32_t handle) {
    return reinterpret_cast<std::uintptr_t(__fastcall*)(std::uint32_t)>(GameBase() + kHandleToActor)(handle);
}

// State of the file in the game's list: 0 not in it, 1 listed (asked for or being read), 3 loaded.
int FileState(const char* path) {
    int state = 0;
    __try {
        std::uintptr_t r = *reinterpret_cast<const std::uintptr_t*>(GameBase() + kResHead);
        for (int n = 0; r && n < 4096; ++n) {
            if (_stricmp(reinterpret_cast<const char*>(r + 4), path) == 0) {
                const int s = *reinterpret_cast<const std::uint8_t*>(r + 1) == 3 ? 3 : 1;
                if (s > state) state = s;
            }
            const std::uint32_t next = *reinterpret_cast<const std::uint32_t*>(r + 0x70);
            r = next ? Decode(next) : 0;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static int logs = 0;
        if (logs++ < 3) LogLine("limit preload: reading the game's file list faulted (counted, goes on)");
        ++gCntGone;
    }
    return state;
}

// Paths of the Limit files that are loaded in our game now (state 3), validated, distinct, at most kMaxFiles.
int ScanOwn(char (*out)[lf::kPathLen]) {
    char found[64][lf::kPathLen] = {};
    int n = 0;
    __try {
        std::uintptr_t r = *reinterpret_cast<const std::uintptr_t*>(GameBase() + kResHead);
        for (int guard = 0; r && guard < 4096 && n < 64; ++guard) {
            if (*reinterpret_cast<const std::uint8_t*>(r + 1) == 3) {
                char name[33] = {};
                std::memcpy(name, reinterpret_cast<const void*>(r + 4), 32);
                if (lf::NormalizeLimitPath(name, found[n])) ++n;  // the open rule
            }
            const std::uint32_t next = *reinterpret_cast<const std::uint32_t*>(r + 0x70);
            r = next ? Decode(next) : 0;
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        static int logs = 0;
        if (logs++ < 3) LogLine("limit preload: reading the game's file list faulted (counted, goes on)");
        ++gCntGone;
    }
    return lf::CleanPathList(found, n, out);
}

bool SamePaths(const char (*a)[lf::kPathLen], int an, const char (*b)[lf::kPathLen], int bn) {
    if (an != bn) return false;
    for (int i = 0; i < an; ++i) {
        bool has = false;
        for (int k = 0; k < bn; ++k) has = has || std::strcmp(a[i], b[k]) == 0;
        if (!has) return false;
    }
    return true;
}

std::uint16_t ReadRoom() {
    std::uint16_t id = 0;
    __try {
        id = *reinterpret_cast<const std::uint16_t*>(GameBase() + kNow);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        id = 0;
    }
    return id;
}

void SendState(const char (*paths)[lf::kPathLen], int count, std::uint16_t room) {
    FilesPacket p{};
    p.tag = kTag;
    p.ver = kVersion;
    p.buildId = NetLinkBuild();
    p.roomId = room;
    p.count = static_cast<std::uint8_t>(count);
    std::memcpy(p.paths, paths, static_cast<size_t>(count) * lf::kPathLen);
    NetLinkSendRaw(&p, static_cast<int>(sizeof(p)));
    ++gCntSent;
    static int logs = 0;
    if (logs++ < 20) {
        char names[200] = {};
        for (int i = 0; i < count; ++i) {
            std::snprintf(names + std::strlen(names), sizeof(names) - std::strlen(names), "%s%s", i ? ", " : "", paths[i]);
        }
        LogLine("limit preload: told the other games our Limit files: %d file(s): %s", count, count ? names : "(none)");
    }
}

// First time a path shows up in our own list (state 3): the time the Limit's file became resident, to compare with
// the command time of a Limit ('limit probe' lines). First 40 only.
void NoteSeenOwn(const char (*paths)[lf::kPathLen], int count) {
    for (int i = 0; i < count; ++i) {
        bool known = false;
        for (int k = 0; k < gSeenCount && !known; ++k) known = std::strcmp(gSeen[k], paths[i]) == 0;
        if (known || gSeenCount >= 32) continue;
        std::memcpy(gSeen[gSeenCount++], paths[i], lf::kPathLen);
        LogLine("limit preload: our game holds %s now (announced to the other games with the next list)", paths[i]);
    }
}

Slot* SlotFor(const char* path, std::uint64_t now) {
    Slot* free = nullptr;
    Slot* oldest = &gSlots[0];
    for (Slot& sl : gSlots) {
        if (sl.path[0] && std::strcmp(sl.path, path) == 0) {
            sl.lastUse = now;
            return &sl;
        }
        if (!sl.path[0] && !free) free = &sl;
        if (sl.lastUse < oldest->lastUse) oldest = &sl;
    }
    Slot* use = free ? free : oldest;
    if (!free && use->pending) return nullptr;  // never drop an ask still being read
    *use = Slot{};
    std::memcpy(use->path, path, lf::kPathLen);
    use->lastUse = now;
    return use;
}

void ReceiverFrame(bool own, bool remote, std::uint32_t summonState, std::uint64_t now) {
    // Files other players have, that nobody asks for twice.
    char wanted[kSlots][lf::kPathLen] = {};
    int nWanted = 0;
    for (unsigned p = 0; p < kPartyPlayerCount; ++p) {
        const Remote& r = gRemote[p];
        if (r.stampMs == 0 || now < r.stampMs || now - r.stampMs > kRemoteFreshMs) continue;
        for (int i = 0; i < r.count && nWanted < kSlots; ++i) {
            bool dup = false;
            for (int k = 0; k < nWanted; ++k) dup = dup || std::strcmp(wanted[k], r.paths[i]) == 0;
            if (!dup) std::memcpy(wanted[nWanted++], r.paths[i], lf::kPathLen);
        }
    }
    if (nWanted == 0) return;

    // A file we asked for that shows up as loaded: say so once.
    bool outstanding = false;
    for (Slot& sl : gSlots) {
        if (!sl.pending) continue;
        const int state = FileState(sl.path);
        if (state == 3) {
            sl.pending = false;
            ++gCntLoaded;
            LogLine("limit preload: %s loaded %llu ms after the ask", sl.path, static_cast<unsigned long long>(now - sl.askedAt));
        } else if (lf::AskOutstanding(true, false, sl.askedAt, now)) {
            outstanding = true;
        } else {
            sl.pending = false;  // not in within the give-up time (a slow read, or dropped again)
            LogLine("limit preload: %s asked for %llu ms ago and still not loaded: given up (may be asked again)", sl.path,
                static_cast<unsigned long long>(now - sl.askedAt));
        }
    }

    const char* notCalm = nullptr;
    const bool calm = GameCalm(&notCalm);

    // A file we saw loaded and that is gone now was dropped by the game (its Limit manager reloads rows, a Drive Form /
    // summon takes the area): counted, so a re-ask follows the drop rule instead of a blind 10 s wait.
    int states[kSlots] = {};
    char held[kSlots][lf::kPathLen] = {};
    int nHeld = 0;
    for (int w = 0; w < nWanted; ++w) {
        Slot* sl = SlotFor(wanted[w], now);
        states[w] = FileState(wanted[w]);
        if (states[w] != 0) std::memcpy(held[nHeld++], wanted[w], lf::kPathLen);
        if (!sl) continue;
        if (states[w] == 3) {
            sl->wasLoaded = sl->askedAt != 0;  // only a file we asked for counts: our own game loads its own rows natively
        } else if (states[w] == 0 && sl->wasLoaded && !sl->pending) {
            sl->wasLoaded = false;
            sl->lastDropMs = now;
            sl->genAtDrop = gListGen;
            sl->thrashLogged = false;
            const int n = lf::NoteDrop(sl->drops, sl->dropWindowMs, now);
            ++gCntDrops;
            gLastDropMs = now;
            std::memcpy(gLastDropPath, sl->path, lf::kPathLen);
            static int logs = 0;
            if (logs++ < 30) {
                LogLine("limit preload: %s was loaded and is gone again (the game dropped it; drop %d in 30 s, %u in all)",
                    sl->path, n, gCntDrops);
            }
        }
    }

    // Which missing files are asked for, in which order (Sora-alone files first, at most two): limit_file::RankWanted.
    // Files that cannot be asked now (pending, asked a moment ago, thrash-held) go in with the held ones, so they do not use up
    // the two slots and block a third file that is due.
    char ranked[kSlots][lf::kPathLen] = {};
    int nRanked = 0;
    char blocked[kSlots][lf::kPathLen] = {};
    int nBlocked = 0;
    for (int w = 0; w < nHeld; ++w) std::memcpy(blocked[nBlocked++], held[w], lf::kPathLen);
    for (int w = 0; w < nWanted; ++w) {
        if (states[w] != 0) continue;
        Slot* sl = SlotFor(wanted[w], now);
        if (!sl) continue;
        const bool listChanged = gListGen != sl->genAtDrop;
        if (!lf::AskBlockedNow(sl->pending, true, sl->drops, sl->lastDropMs, sl->askedAt, listChanged, now)) continue;
        if (nBlocked < kSlots) std::memcpy(blocked[nBlocked++], wanted[w], lf::kPathLen);
        if (!sl->pending && sl->drops >= lf::kThrashMaxDrops && sl->lastDropMs > sl->askedAt && !sl->thrashLogged) {
            sl->thrashLogged = true;
            ++gCntThrashHeld;
            LogLine("limit preload: %s dropped %d times in 30 s: not asked again until a friend's list changes",
                sl->path, sl->drops);
        }
    }
    nRanked = lf::RankWanted(wanted, nWanted, blocked, nBlocked, true, ranked);
    static char lastHead[lf::kPathLen] = {};
    static int headLogs = 0;
    if (nRanked > 0 && std::strcmp(lastHead, ranked[0]) != 0 && headLogs++ < 20) {
        std::memcpy(lastHead, ranked[0], lf::kPathLen);
        LogLine("limit preload: %d file(s) announced, %d held here, %d can be asked now; asks go to %d at a time, %s first",
            nWanted, nHeld, nRanked, lf::kMaxAskedPerScan, ranked[0]);
    }

    for (int w = 0; w < nRanked; ++w) {
        Slot* sl = SlotFor(ranked[w], now);
        if (!sl || sl->pending) continue;
        if (FileState(sl->path) != 0) continue;           // here already (or on its way)
        if (sl->drops > 0 && sl->lastDropMs > sl->askedAt) {
            // Dropped after our last ask: ask again soon, but not in a loop (two drops in 30 s hold it until the list changes).
            if (!lf::DropReaskDue(sl->drops, sl->lastDropMs, gListGen != sl->genAtDrop, now)) {
                if (sl->drops >= lf::kThrashMaxDrops && !sl->thrashLogged) {
                    sl->thrashLogged = true;
                    ++gCntThrashHeld;
                    LogLine("limit preload: %s dropped %d times in 30 s: not asked again until a friend's list changes",
                        sl->path, sl->drops);
                }
                continue;
            }
        } else if (!lf::AskAgainDue(sl->askedAt, now)) {
            continue;  // asked a moment ago
        }

        lf::Gates g;
        g.enabled = true;
        g.outstandingOk = !outstanding;
        g.roomStable = lf::RoomStable(gRoomSinceMs, now) && calm;
        g.noMenu = !MenuIsOpen();  // the menu's own models lie behind this group (5100): a new ask would move them
        g.noOwnLimit = !own && !remote;  // no Limit of anyone's runs: the game's own reload and our hold are quiet
        g.noSummon = summonState == 0;
        __try {
            g.formZero = *reinterpret_cast<const std::uint8_t*>(GameBase() + kForm) == 0;
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            g.formZero = false;
        }
        g.copyLookWorn = FormLookCopyBusy();  // our ask would move the look files (5050+)
        long long room2 = 0, spare = 0;
        int blocks = 0;
        g.heapReserveOk = FileHeapRoom(room2, blocks) &&
                          room2 >= static_cast<long long>(lf::kFileBytesEstimate + FileHeapReserve());
        g.areaFits = FormLookDriveAreaFits(lf::kFileBytesEstimate, spare);
        g.modLoadGateOpen = ModLoadGateOpen();
        const lf::Refusal why = lf::PreloadRefusal(g);
        if (why != lf::Refusal::None) {
            ++gCntRefused;
            ++gCntRefusedBy[static_cast<unsigned>(why)];
            // Said once per change of reason; "switched off" once per file.
            if (sl->refusedLogged != static_cast<unsigned>(why) + 1) {
                sl->refusedLogged = static_cast<unsigned>(why) + 1;
                LogLine("limit preload: %s not asked for: %s (heap %lld KB left, area spare %lld KB)", sl->path,
                    lf::RefusalText(why), room2 >> 10, spare >> 10);
            }
            continue;
        }
        __try {
            reinterpret_cast<void(__fastcall*)(const char*, int, int, int)>(GameBase() + kLoadFile)(sl->path, kGroup, 7, 0);
            ModLoadStart();
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            LogLine("limit preload: the game's file load faulted for %s", sl->path);
            sl->askedAt = now;
            ++gCntGone;
            return;
        }
        sl->askedAt = now;
        sl->pending = true;
        sl->refusedLogged = 0;
        ++gCntAsked;
        LogLine("limit preload: asked for %s (heap %lld KB left, area spare %lld KB): another player has it", sl->path,
            room2 >> 10, spare >> 10);
        return;  // one ask per scan
    }
}

}  // namespace

void LimitPreloadInit() {
    LogLine("limit preload: ask order ranked (Sora-alone files first, at most %d at a time, a dropped file is asked again "
            "after %llu ms, held after %d drops in %llu s until a friend's list changes)",
        lf::kMaxAskedPerScan, static_cast<unsigned long long>(lf::kReaskAfterDropMs), lf::kThrashMaxDrops,
        static_cast<unsigned long long>(lf::kThrashWindowMs / 1000));
}

void LimitPreloadFrame(bool own, bool remote, std::uint32_t summonState) {
    const std::uint64_t now = NowMs();
    if (gLastScanMs != 0 && now >= gLastScanMs && now - gLastScanMs < kScanPeriodMs) return;
    gLastScanMs = now;

    // Sender: our known Limit files, told on a change, in a new room and as a slow keepalive.
    char mine[lf::kMaxFiles][lf::kPathLen] = {};
    const int count = ScanOwn(mine);
    NoteSeenOwn(mine, count);
    const std::uint16_t room = ReadRoom();
    if (room != gRoom) {  // kept with nothing announced too: the settle time runs from the room's load, not from a friend's first Limit
        gRoom = room;
        gRoomSinceMs = now;
    }
    const bool changed = !SamePaths(mine, count, gSentPaths, gSentCount);
    const bool newRoom = room != gSentRoom;
    if (count > 0 || gSentCount > 0) {
        if (lf::StateDue(changed, newRoom, gSentAtMs, now)) {
            SendState(mine, count, room);
            std::memcpy(gSentPaths, mine, sizeof(mine));
            gSentCount = count;
            gSentAtMs = now;
            gSentRoom = room;
        }
    }

    ReceiverFrame(own, remote, summonState, now);

    if (now - gStatsMs >= 30000) {
        gStatsMs = now;
        const unsigned total = gCntSent + gCntReceived + gCntAsked + gCntLoaded + gCntRefused + gCntGone + gCntNoFile + gCntDrops;
        if (total != gStatsAtTotal) {
            gStatsAtTotal = total;
            LogLine("limit preload: lists sent %u, received %u; files asked %u, loaded %u; friends' Limit events without a file %u; refused by a gate %u (loader %u, "
                    "area %u, heap %u, form %u, summon %u, own/remote Limit %u, menu %u, room %u, outstanding %u, off %u, copy look %u); "
                    "dropped again %u, thrash-held %u; faults %u", gCntSent, gCntReceived, gCntAsked, gCntLoaded, gCntNoFile, gCntRefused,
                gCntRefusedBy[static_cast<unsigned>(lf::Refusal::ModLoad)], gCntRefusedBy[static_cast<unsigned>(lf::Refusal::AreaFits)],
                gCntRefusedBy[static_cast<unsigned>(lf::Refusal::Heap)], gCntRefusedBy[static_cast<unsigned>(lf::Refusal::Form)],
                gCntRefusedBy[static_cast<unsigned>(lf::Refusal::Summon)], gCntRefusedBy[static_cast<unsigned>(lf::Refusal::OwnLimit)],
                gCntRefusedBy[static_cast<unsigned>(lf::Refusal::Menu)], gCntRefusedBy[static_cast<unsigned>(lf::Refusal::Room)],
                gCntRefusedBy[static_cast<unsigned>(lf::Refusal::Outstanding)], gCntRefusedBy[static_cast<unsigned>(lf::Refusal::Off)], gCntRefusedBy[static_cast<unsigned>(lf::Refusal::CopyLook)],
                gCntDrops, gCntThrashHeld, gCntGone);
        }
    }
}

void LimitPreloadOnPacket(const char* buf, int n) {
    if (n != static_cast<int>(sizeof(FilesPacket))) return;
    FilesPacket in;
    std::memcpy(&in, buf, sizeof(in));
    if (in.tag != kTag || in.ver != kVersion || in.buildId != NetLinkBuild()) return;
    const unsigned from = NetLinkReceivePlayerId();
    if (from >= kPartyPlayerCount || from == NetLinkPlayerId()) return;
    Remote& r = gRemote[from];
    char clean[lf::kMaxFiles][lf::kPathLen] = {};
    const int count = lf::CleanPathList(in.paths, in.count > lf::kMaxFiles ? lf::kMaxFiles : in.count, clean);
    const bool changed = !SamePaths(clean, count, r.paths, r.count);
    std::memcpy(r.paths, clean, sizeof(clean));
    r.count = count;
    r.stampMs = NowMs();
    ++gCntReceived;
    if (changed) {
        ++gListGen;
        char names[240] = {};
        for (int i = 0; i < count; ++i) {
            std::snprintf(names + std::strlen(names), sizeof(names) - std::strlen(names), "%s%s", i ? ", " : "", clean[i]);
        }
        LogLine("limit preload: player %u has Limit file(s): %s", from + 1, count ? names : "(none)");
    }
}

void LimitPreloadNoteNoFile(char* text, int cap) {
    ++gCntNoFile;
    if (!text || cap <= 0) return;
    text[0] = 0;
    const std::uint64_t now = NowMs();
    int announced = 0;
    char names[120] = {};
    for (unsigned p = 0; p < kPartyPlayerCount; ++p) {
        const Remote& r = gRemote[p];
        if (r.stampMs == 0 || now < r.stampMs || now - r.stampMs > kRemoteFreshMs) continue;
        for (int i = 0; i < r.count; ++i) {
            ++announced;
            std::snprintf(names + std::strlen(names), sizeof(names) - std::strlen(names), "%s%s", names[0] ? ", " : "", r.paths[i]);
        }
    }
    // Was the file here and dropped (residency at the time of the miss), or never asked for?
    char drop[96] = {};
    if (gCntDrops > 0) {
        std::snprintf(drop, sizeof(drop), "; the game dropped %u file(s) we asked for, last %llu ms ago", gCntDrops,
            static_cast<unsigned long long>(now >= gLastDropMs ? now - gLastDropMs : 0));
    }
    std::snprintf(text, static_cast<size_t>(cap), "; friends announced %d file(s)%s%s%s",
        announced,announced ? ": " : "", names, drop);
}

}  // namespace kh2coop
