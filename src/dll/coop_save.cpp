// Co-op save support for the title's LOAD (CO-OP) entry.
//
// The game keeps exactly one "save store" object alive and reaches it through a single global pointer. Besides
// the player's regular store we create two more: one backed by a separate co-op file inside our own folder, and
// one that exists purely in memory so an online party member can browse the host's save. Confirming LOAD (CO-OP)
// points the global at one of them, and NEW GAME / LOAD points it back. The regular Steam save is never
// modified by this code. Because the game's own constructor and writer do the encryption with the local
// account's key, the co-op file can only be opened again by the same Steam account.
//
// The co-op file is written, checked and kept with three backups by save_backup.hpp's rules.

#include <windows.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "common.hpp"
#include "coop_save.hpp"
#include "diag_hud.hpp"
#include "own_character.hpp"
#include "party_save.hpp"
#include "save_backup.hpp"
#include "store_retry_rules.hpp"

namespace kh2coop {
namespace {

// Offsets from the executable's base address.
constexpr std::uintptr_t kOffPathFn = 0x103E40;      // void(const char* name, char* dirOut, char* fileOut)
constexpr std::uintptr_t kOffWriteFn = 0x100810;     // int32(store*), flushes the store to its file
constexpr std::uintptr_t kOffStoreCtor = 0xFEF80;    // store*(memory, slotSize, slotCount, name)
constexpr std::uintptr_t kOffAlloc = 0x439064;       // the game's operator new(size_t)
constexpr std::uintptr_t kOffAddEntry = 0x101590;    // void(store*, data, name, size), adds an in-memory entry
constexpr std::uintptr_t kOffActiveStore = 0x79CB10; // store*, the store currently in use
constexpr std::uintptr_t kOffSlotBytes = 0x79CC2C;   // int32
constexpr std::uintptr_t kOffSlotTotal = 0x79CD34;   // int32

// Expected function prologues, used to confirm we are on the right game build.
const std::uint8_t kSigPathFn[] = {0x48, 0x89, 0x5C, 0x24, 0x20, 0x55, 0x56, 0x57,
                                   0x48, 0x81, 0xEC, 0x60, 0x01, 0x00, 0x00};
const std::uint8_t kSigWriteFn[] = {0x48, 0x8B, 0xC4, 0x56, 0x57, 0x41, 0x56,
                                    0x48, 0x81, 0xEC, 0xB0, 0x05, 0x00, 0x00};
const std::uint8_t kSigStoreCtor[] = {0x40, 0x55, 0x56, 0x57, 0x41, 0x54, 0x41, 0x55, 0x41, 0x56, 0x41, 0x57};
const std::uint8_t kSigAlloc[] = {0x40, 0x53, 0x48, 0x83, 0xEC, 0x20, 0x48, 0x8B, 0xD9};

// Field positions inside a store object.
constexpr std::size_t kStoreBytes = 0x178;      // allocation size of one store
constexpr std::size_t kMagicLen = 16;           // length of the identifying header
constexpr std::size_t kFldBuffer = 0x10;        // pointer to the loaded file data
constexpr std::size_t kFldSlotTable = 0x18;     // pointer to the slot table
constexpr std::size_t kFldPartyBuffer = 0x20;   // data pointer of the in-memory store
constexpr std::size_t kFldSlotNum = 0x28;       // int32 number of slots
constexpr std::size_t kFldSlotLen = 0x30;       // int64 size of each slot
constexpr std::size_t kFldResult = 0x3C;        // int32 load status, 0 when fine
constexpr std::size_t kFldFolder = 0x40;        // folder string
constexpr std::size_t kFolderCap = 0x104;
constexpr std::size_t kFldLeaf = 0x144;         // file name string
constexpr std::size_t kLeafCap = 0x20;

using PathFnT = void(__fastcall*)(const char*, char*, char*);
using WriteFnT = std::int32_t(__fastcall*)(void*);
using StoreCtorT = void*(__fastcall*)(void*, std::int32_t, std::int32_t, const char*);
using AllocFnT = void*(__fastcall*)(std::size_t);
using AddEntryT = void(__fastcall*)(void*, const void*, const char*, std::int32_t);

// Mutable module state.
bool s_hooked = false;               // true once both hooks went in
char s_folder[MAX_PATH] = {};        // co-op file folder (ANSI, without a trailing separator)
bool s_redirect = false;             // set while our own constructor call runs
void* s_steamStore = nullptr;        // the game's original store
void* s_coopStore = nullptr;         // store backed by the co-op file
void* s_memberStore = nullptr;       // memory-only store for party members
bool s_memberMode = false;
PathFnT s_origPath = nullptr;
WriteFnT s_origWrite = nullptr;
constexpr const wchar_t* kCantUse = L"The co-op save file cannot be used. Check Controlled Folder Access.";
const wchar_t* s_problem = kCantUse;  // CoopFileProblem

// Memory access helpers.
inline std::uint8_t* Abs(std::uintptr_t off) { return reinterpret_cast<std::uint8_t*>(GameBase() + off); }
inline void* ActiveStore() { return *reinterpret_cast<void* volatile*>(Abs(kOffActiveStore)); }
inline void SwitchStore(void* s) { *reinterpret_cast<void* volatile*>(Abs(kOffActiveStore)) = s; }
inline std::int32_t SlotBytes() { return *reinterpret_cast<volatile std::int32_t*>(Abs(kOffSlotBytes)); }
inline std::int32_t SlotTotal() { return *reinterpret_cast<volatile std::int32_t*>(Abs(kOffSlotTotal)); }

template <typename T>
inline T ReadAt(void* obj, std::size_t off) {
    return *reinterpret_cast<T*>(static_cast<std::uint8_t*>(obj) + off);
}
inline const char* StrAt(void* obj, std::size_t off) {
    return reinterpret_cast<const char*>(static_cast<std::uint8_t*>(obj) + off);
}

bool SigMatches(std::uintptr_t off, const std::uint8_t* sig, std::size_t len) {
    return std::memcmp(Abs(off), sig, len) == 0;
}

// Text after the last backslash, or the whole text when there is none (null stays null).
const char* LeafOf(const char* path) {
    if (!path) return nullptr;
    const char* cut = std::strrchr(path, '\\');
    return cut ? cut + 1 : path;
}

// What the game's writer returns when all is written: the size of the file's save chunk.
std::int32_t SaveChunkBytes() {
    return ((SlotBytes() + 0x158) * SlotTotal() + 0x40F) & static_cast<std::int32_t>(0xFFFFFC00);
}

// Runs the game's store constructor on fresh memory with redirection enabled. Null when allocation fails.
void* ConstructStore(const char* name) {
    void* raw = reinterpret_cast<AllocFnT>(Abs(kOffAlloc))(kStoreBytes);
    if (!raw) return nullptr;
    s_redirect = true;
    void* built = reinterpret_cast<StoreCtorT>(Abs(kOffStoreCtor))(raw, SlotBytes(), SlotTotal(), name);
    s_redirect = false;
    return built;
}

// Creates every missing directory on the way to s_folder (skips the drive prefix).
void MakeFolderChain() {
    char buf[MAX_PATH];
    strcpy_s(buf, s_folder);
    for (std::size_t i = 3; buf[i] != 0; ++i) {
        if (buf[i] != '\\' && buf[i] != '/') continue;
        const char sep = buf[i];
        buf[i] = 0;
        CreateDirectoryA(buf, nullptr);
        buf[i] = sep;
    }
    CreateDirectoryA(buf, nullptr);
}

// Hooks.
void __fastcall PathHook(const char* name, char* dirOut, char* fileOut) {
    if (!s_redirect || !fileOut) {
        s_origPath(name, dirOut, fileOut);
        return;
    }
    strcpy_s(dirOut, kFolderCap, s_folder);
    const char* leaf = LeafOf(name);
    snprintf(fileOut, kLeafCap, "\\%s", leaf ? leaf : "");
}

// Writes the co-op store into a new file, which takes the old one's place once it is whole (save_backup.hpp).
std::int32_t WriteCoopStore(void* store) {
    // The writer's own answer for no room: the game says the save failed. Its two calls for this store (exe+0xFF990 and
    // exe+0x10038C) look at the answer only; the result field, which the writer sets too, is read when a store is made.
    constexpr std::int32_t kNotWritten = -3;
    static std::uint64_t lastBackup = 0;
    char* leaf = static_cast<char*>(store) + kFldLeaf;
    const std::string file = std::string(s_folder) + leaf, fresh = file + save_backup::kNew;
    const auto chunk = static_cast<std::uint32_t>(SaveChunkBytes());
    DWORD error = save_backup::MakeNew(file, chunk + (1u << 20));
    if (!error) {
        char kept[kLeafCap];
        std::memcpy(kept, leaf, kLeafCap);
        // The writer encrypts the start of the store's data in place and, when the file can't be written, leaves it so
        // (exe+0x100A47): the next save would encrypt it again, and the first save of the list would be lost in a whole file.
        auto* const data = ReadAt<std::uint8_t*>(store, kFldBuffer);
        std::uint8_t start[0x100];
        std::memcpy(start, data, sizeof(start));
        snprintf(leaf, kLeafCap, "%s%s", kept, save_backup::kNew);
        const std::int32_t rc = s_origWrite(store);
        std::memcpy(leaf, kept, kLeafCap);
        if (rc < 0) std::memcpy(data, start, sizeof(start));
        if (rc >= 0 && save_backup::Check(fresh, chunk) == save_backup::State::Whole) {
            const std::uint64_t now = GetTickCount64();
            const bool keepOld = save_backup::BackupDue(now, lastBackup);
            if (save_backup::TakePlace(file, keepOld)) {
                if (keepOld) lastBackup = now;
                return rc;
            }
            error = GetLastError();
        } else {
            DeleteFileA(fresh.c_str());
        }
    }
    lastBackup = 0;  // the game now drops this slot from its list: the next save that works keeps the file before it
    LogLine("co-op save: NOT saved (error %lu): the co-op save file stays as it was", error);
    InfoPanelNotice(error == ERROR_DISK_FULL ? L"Not saved! The disk is full. Make room and save again."
                                             : L"Not saved! Check free disk space and Controlled Folder Access. Then save again.",
        15000);
    return kNotWritten;
}

std::int32_t __fastcall WriteHook(void* store) {
    if (store && store == s_memberStore) {
        static int shown = 0;
        if (shown < 3) {
            ++shown;
            LogLine("save: a party member's save is not written (only the leader's save is kept)");
        }
        PartyNoteMemberSave();
        return SaveChunkBytes();
    }
    const std::int32_t rc = store == s_coopStore ? WriteCoopStore(store) : s_origWrite(store);
    const char* label;
    const char* place;
    if (store == s_coopStore) {
        label = "the CO-OP save file";
        place = s_folder;
    } else {
        void* steam = s_steamStore ? s_steamStore : ActiveStore();
        label = (store == steam) ? "the Steam save" : "another save file";
        place = StrAt(store, kFldLeaf);
    }
    LogLine("save: the game wrote %s (%s), result %d, co-op %s", label, place, rc, CoopOn() ? "on" : "off");
    return rc;
}

// rr/small-fixes (2): a store that could not read the co-op file is leaked on purpose (freeing it is not safe), so the same
// unreadable file must not be tried again until it (or the Steam store it is checked against) changes.
store_retry::FailMemo s_coopFail;

store_retry::FileStamp StampOf(const char* path) {
    store_retry::FileStamp stamp;
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &data)) return stamp;
    stamp.valid = true;
    stamp.size = (static_cast<std::uint64_t>(data.nFileSizeHigh) << 32) | data.nFileSizeLow;
    stamp.mtime = (static_cast<std::uint64_t>(data.ftLastWriteTime.dwHighDateTime) << 32) | data.ftLastWriteTime.dwLowDateTime;
    return stamp;
}

// Where the player's own save file is, and the co-op one with the same name.
struct SavePaths {
    char steam[2 * kFolderCap] = {}, coop[2 * kFolderCap] = {};
    explicit SavePaths(void* steamStore) {
        snprintf(steam, sizeof(steam), "%s%s", StrAt(steamStore, kFldFolder), StrAt(steamStore, kFldLeaf));
        snprintf(coop, sizeof(coop), "%s%s", s_folder, StrAt(steamStore, kFldLeaf));
    }
};

// Opens (creating on first use) the store backed by the co-op file.
bool EnsureCoopStore() {
    if (s_coopStore) return true;
    void* steam = ActiveStore();
    if (!steam) {
        LogLine("co-op save: the game has no save file open (no Steam save yet?); LOAD (CO-OP) can't be used");
        s_problem = L"The game has no save file open yet. Try again in a moment.";
        return false;
    }
    const SavePaths paths(steam);
    const char* const coopFile = paths.coop;
    const save_backup::Repaired found = save_backup::Repair(coopFile, static_cast<std::uint32_t>(SaveChunkBytes()));
    if (found == save_backup::Repaired::Blocked) {
        LogLine("co-op save: the co-op save file can't be read or replaced now (error %lu)", GetLastError());
        s_problem = L"The co-op save file cannot be opened. Try again, or check Controlled Folder Access.";
        return false;
    }
    if (found == save_backup::Repaired::FromBackup || found == save_backup::Repaired::Restored) {
        const bool gone = found == save_backup::Repaired::Restored;
        LogLine("co-op save: the co-op save file was %s: the newest backup is in its place (a broken one is kept as %s%s)",
            gone ? "missing" : "broken", LeafOf(coopFile), save_backup::kBroken);
        InfoPanelNotice(gone ? L"Your co-op save file was missing. A backup was loaded. Start over: CO-OP CONFIG."
                             : L"Your co-op save file was damaged. The save before it was loaded.",
            15000);
    }
    if (found == save_backup::Repaired::Missing || found == save_backup::Repaired::NothingLeft) {
        // No co-op file: build the folders and seed the file from the Steam save.
        MakeFolderChain();
        if (!CopyFileA(paths.steam, coopFile, TRUE)) {
            s_problem = L"The co-op save file could not be made. Check free disk space and Controlled Folder Access.";
            LogLine("co-op save: could not start %s as a copy of the Steam save (error %lu)", coopFile, GetLastError());
            return false;
        }
        LogLine("co-op save: first LOAD (CO-OP): started %s as a copy of your Steam save", coopFile);
        OwnCharacterNewSaveFile();
        if (found == save_backup::Repaired::NothingLeft) {
            LogLine("co-op save: the file before it was broken and had no backup: kept as %s%s", LeafOf(coopFile), save_backup::kBroken);
            InfoPanelNotice(L"Your co-op save file was damaged. Your own saves were copied into a new one.", 15000);
        }
    }

    if (!store_retry::MayRetry(s_coopFail, StampOf(coopFile), reinterpret_cast<std::uintptr_t>(steam))) return false;  // already logged

    char label[64];
    snprintf(label, sizeof(label), "KH2 Coop saves%s", StrAt(steam, kFldLeaf));
    void* raw = reinterpret_cast<AllocFnT>(Abs(kOffAlloc))(kStoreBytes);
    if (!raw) return false;
    s_redirect = true;
    void* store = reinterpret_cast<StoreCtorT>(Abs(kOffStoreCtor))(raw, SlotBytes(), SlotTotal(), label);
    s_redirect = false;

    // Verify the constructor read our file with this account's key.
    const std::int32_t loadRc = store ? ReadAt<std::int32_t>(store, kFldResult) : -2;
    const std::uint8_t* buffer = store ? ReadAt<const std::uint8_t*>(store, kFldBuffer) : nullptr;
    bool failed = !store || loadRc != 0 || !buffer || std::strcmp(StrAt(store, kFldFolder), s_folder) != 0;
    bool wrongAccount = false;
    if (store) {
        wrongAccount = std::memcmp(store, steam, kMagicLen) != 0;
        if (wrongAccount) failed = true;
        if (buffer && std::memcmp(buffer, store, kMagicLen) != 0) failed = true;
    }
    if (failed) {
        LogLine("co-op save: could not read %s (status %d, folder \"%s\", %s); LOAD (CO-OP) can't be used. If it was "
            "copied from another PC or Steam account: CO-OP CONFIG, Copy My Saves Again starts a new copy",
            coopFile, loadRc, store ? StrAt(store, kFldFolder) : "",
            wrongAccount ? "not this Steam account's save" : "no save data");
        s_problem = wrongAccount ? L"These co-op saves belong to another Steam account. To start over, open CO-OP CONFIG." : kCantUse;
        // The memory is deliberately leaked; freeing it here is not safe. Remember this file so the next ask does not leak
        // another store: the file's stamp is read again after the open (the constructor may have touched it).
        store_retry::Remember(s_coopFail, StampOf(coopFile), reinterpret_cast<std::uintptr_t>(steam));
        return false;
    }
    store_retry::Forget(s_coopFail);
    s_steamStore = steam;
    s_coopStore = store;
    LogLine("co-op save: opened %s (slot size %d, %d slots)", coopFile, SlotBytes(), SlotTotal());
    return true;
}

// Creates the memory-only store used by party members.
bool s_memberBuildFailed = false;  // rr/small-fixes (2): a store built wrong is leaked (not safe to free): never build another

bool EnsureMemberStore() {
    if (s_memberStore) return true;
    if (!s_hooked || s_memberBuildFailed) return false;
    if (!ActiveStore()) {
        LogLine("co-op save: party: the game has no save file open yet");
        return false;
    }
    // The name points at a file that never exists, so the store starts empty and nothing reaches the disk.
    char label[96];
    snprintf(label, sizeof(label), "KH2 Coop saves\\party_%lu.png", GetCurrentProcessId());
    void* store = ConstructStore(label);
    void* table = store ? ReadAt<void*>(store, kFldSlotTable) : nullptr;
    void* buffer = store ? ReadAt<void*>(store, kFldPartyBuffer) : nullptr;
    const std::int32_t slots = store ? ReadAt<std::int32_t>(store, kFldSlotNum) : 0;
    const std::int64_t slotLen = store ? ReadAt<std::int64_t>(store, kFldSlotLen) : 0;
    if (!store || !table || !buffer || slots <= 0 || slotLen != SlotBytes()) {
        LogLine("co-op save: party: the in-memory save container could not be made (entries %p, data %p, count %d, size %lld)",
            table, buffer, slots, static_cast<long long>(slotLen));
        if (store) s_memberBuildFailed = true;  // the same game build builds it the same way: no retry, no new leak
        return false;
    }
    s_memberStore = store;
    LogLine("co-op save: party: in-memory save container ready (%d slots of %lld bytes, never written to disk)", slots,
        static_cast<long long>(slotLen));
    return true;
}

}  // namespace

void CoopFileInit() {
    char fromEnv[MAX_PATH] = {};
    if (SettingText("KH2COOP_COOP_SAVE_DIR", fromEnv, sizeof(fromEnv))) {
        wchar_t utf16[MAX_PATH] = {};
        if (MultiByteToWideChar(CP_UTF8, 0, fromEnv, -1, utf16, MAX_PATH) > 0)
            WideCharToMultiByte(CP_ACP, 0, utf16, -1, s_folder, MAX_PATH, nullptr, nullptr);
        s_folder[MAX_PATH - 1] = 0;  // a path that fills the buffer is cut without its NUL
    } else {
        char exePath[MAX_PATH] = {};
        const DWORD got = GetModuleFileNameA(nullptr, exePath, MAX_PATH);
        char* lastSep = (got > 0 && got < MAX_PATH) ? std::strrchr(exePath, '\\') : nullptr;
        if (lastSep) {
            *lastSep = 0;
            snprintf(s_folder, sizeof(s_folder), "%s\\KH2 Coop saves", exePath);
        } else {
            s_folder[0] = 0;
        }
    }
    std::size_t used = std::strlen(s_folder);
    while (used > 0 && (s_folder[used - 1] == '\\' || s_folder[used - 1] == '/')) {
        s_folder[used - 1] = 0;
        --used;
    }

    if (s_folder[0] == 0 || std::strlen(s_folder) + 0x20 >= kFolderCap) {
        LogLine("co-op save: OFF: the co-op save folder \"%s\" is empty or too long", s_folder);
        return;
    }
    if (!SigMatches(kOffStoreCtor, kSigStoreCtor, sizeof(kSigStoreCtor)) ||
        !SigMatches(kOffAlloc, kSigAlloc, sizeof(kSigAlloc))) {
        LogLine("co-op save: OFF: the game's save code differs (different game build?)");
        return;
    }
    s_hooked = InstallHookAlways(kOffPathFn, kSigPathFn, sizeof(kSigPathFn), reinterpret_cast<void*>(PathHook),
                                  reinterpret_cast<void**>(&s_origPath), "save path (co-op save)") &&
               InstallHookAlways(kOffWriteFn, kSigWriteFn, sizeof(kSigWriteFn), reinterpret_cast<void*>(WriteHook),
                                  reinterpret_cast<void**>(&s_origWrite), "save write (co-op save)");
    LogLine("co-op save: %s%s", s_hooked ? "LOAD (CO-OP) uses the co-op save file in " : "OFF (hooks failed)",
        s_hooked ? s_folder : "");
}

bool CoopFileSelect(bool coop) {
    void* active = ActiveStore();
    if (!coop) {
        const bool onOurs = (s_coopStore && active == s_coopStore) || (s_memberStore && active == s_memberStore);
        if (onOurs) {
            SwitchStore(s_steamStore);
            LogLine("co-op save: back to your Steam save");
        }
        return true;
    }
    if (s_memberMode) {
        if (!s_hooked || !EnsureMemberStore()) return false;
        if (active != s_memberStore) {
            if (active != s_coopStore) s_steamStore = active;
            SwitchStore(s_memberStore);
            LogLine("co-op save: the save list and saves now use the party's save (in memory only)");
        }
        return true;
    }
    // A party's in-memory store still in use (its party ended without a role change) is never the Steam save: back to the
    // Steam store before the co-op file is opened from it, or EnsureCoopStore would name the co-op file after it (no menu
    // path reaches this, so it is a safety net).
    if (s_memberStore && active == s_memberStore && s_steamStore) {
        SwitchStore(s_steamStore);
        active = s_steamStore;
        LogLine("co-op save: back to your Steam save (the party's save was still in use)");
    }
    if (!s_hooked || !EnsureCoopStore()) return false;
    if (active != s_coopStore) {
        // A party's in-memory store still in use is never the game's own container: keeping it as the Steam save
        // would bring the old leader's save back at the next 'back to your Steam save'.
        if (active != s_steamStore && !(s_memberStore && active == s_memberStore)) {
            LogLine("co-op save: the game's own save container changed since we opened ours; keeping the new one as the Steam save");
            s_steamStore = active;
        }
        SwitchStore(s_coopStore);
        LogLine("co-op save: the save list and saves now use the co-op save file");
    }
    return true;
}

void CoopFilePartySetMode(bool on) {
    const bool changed = (on != s_memberMode);
    if (changed) LogLine("co-op save: party member mode %s", on ? "on: LOAD (CO-OP) shows the leader's save" : "off");
    s_memberMode = on;
}

void CoopFilePartyEnd(const char* why) {
    // Member mode is otherwise cleared only by the member's own per-frame line (party_save.cpp), which stops running once the
    // role is the leader's: a friend who left and then hosted would have LOAD (CO-OP) show the old leader's save from the
    // in-memory store.
    CoopFilePartySetMode(false);
    if (!s_hooked || !s_memberStore || !s_steamStore) return;
    if (ActiveStore() == s_memberStore) {
        SwitchStore(s_steamStore);
        LogLine("co-op save: back to your Steam save (%s)", why ? why : "the party ended");
    }
}

bool CoopFilePartyInject(const char* entryName, const void* data, int size) {
    if (!entryName || !data || size <= 0) return false;
    if (!EnsureMemberStore()) return false;
    const int cap = SlotBytes();
    if (size > cap) {
        LogLine("co-op save: party: the leader's save (%d bytes) does not fit a slot (%d bytes)", size, cap);
        return false;
    }
    reinterpret_cast<AddEntryT>(Abs(kOffAddEntry))(s_memberStore, data, entryName, size);
    LogLine("co-op save: party: the leader's save is filed as %s (%d bytes)", entryName, size);
    return true;
}

bool CoopFileCopyAgain() {
    CoopFileSelect(false);
    void* steam = ActiveStore();
    if (!s_hooked || !steam) return false;
    const SavePaths paths(steam);
    const std::string file = paths.coop, fresh = file + save_backup::kNew;
    SYSTEMTIME t{};
    GetLocalTime(&t);
    char date[32];
    snprintf(date, sizeof(date), ".%04u%02u%02u-%02u%02u%02u", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    MakeFolderChain();
    const bool had = GetFileAttributesA(file.c_str()) != INVALID_FILE_ATTRIBUTES;
    // Copied first: when that fails, the co-op saves are still where they were.
    bool done = CopyFileA(paths.steam, fresh.c_str(), FALSE) && (!had || save_backup::Move(file, file + date));
    DWORD error = done ? 0 : GetLastError();
    if (done && !save_backup::Move(fresh, file)) {
        error = GetLastError();
        if (had) save_backup::Move(file + date, file);
        done = false;
    }
    if (!done) {
        // Left beside the co-op file, the copy would pass for its newest save once that one is damaged.
        if (save_backup::There(file)) DeleteFileA(fresh.c_str());
        LogLine("co-op save: the player's saves could not be copied again (error %lu)", error);
        return false;
    }
    s_coopStore = nullptr;  // leaked, as a store that failed: the next LOAD (CO-OP) opens the new file
    store_retry::Forget(s_coopFail);
    OwnCharacterNewSaveFile();
    LogLine("co-op save: a new copy of the player's saves; the co-op saves before it: %s%s", LeafOf(paths.coop), had ? date : " (none)");
    return true;
}

const wchar_t* CoopFileProblem() { return s_problem; }

void* CoopFileCoopContainer() { return s_coopStore; }

bool CoopFileIsParty(void* container) { return container != nullptr && container == s_memberStore; }

int CoopFileSlotSize() { return s_hooked ? SlotBytes() : 0; }

}  // namespace kh2coop
