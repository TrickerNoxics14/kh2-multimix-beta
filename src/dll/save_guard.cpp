// Save guard
//
// Purpose: while a co-op session is running, the characters held in memory are not the player's own, so letting the
// game save normally would put the wrong data into the real KH2 save directory (and Steam Cloud would then upload
// it). To prevent that, this file wraps the Windows file API. Anything that would change a file inside the save
// directory (write, copy, move, delete, replace) is quietly pointed at a separate scratch directory, while the game
// is told the call succeeded. Reads prefer the scratch copy when one exists and fall back to the genuine file.
//
// Two debugging helpers share the file: one injects a chosen display mode into the settings file, the other lists
// which audio files the game opens.
#include <windows.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <cwctype>

#include "common.hpp"
#include "hook_engine.hpp"

namespace kh2coop {
namespace {

// ===============================================================================================================
// Shared state
// ===============================================================================================================

// How many redirect/open messages may be written in total, and how many audio-trace messages.
constexpr LONG kNoteBudget = 400;
constexpr LONG kAudioBudget = 256;
// Longest path (in characters) looked at when deciding whether a path belongs to the save directory.
constexpr size_t kPathScanLimit = (MAX_PATH * 2) - 1;

bool gForcedMode = false;     // true when the guard was requested explicitly (it must then never fail open)
int gDisplayModeOverride = 0; // 0 = leave the settings file alone
int gAudioTraceOn = 0;
wchar_t gScratchDir[MAX_PATH] = {};  // always terminated by a backslash

volatile LONG gNoteCount = 0;
volatile LONG gAudioNoteCount = 0;
thread_local bool gWritingAudioNote = false;  // stops the logger's own file use from being traced

// Function-pointer types of the Windows calls that get wrapped, and the slots that receive the untouched originals.
using FnCreateFileW = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using FnCreateFileA = HANDLE(WINAPI*)(LPCSTR, DWORD, DWORD, LPSECURITY_ATTRIBUTES, DWORD, DWORD, HANDLE);
using FnCreateFile2 = HANDLE(WINAPI*)(LPCWSTR, DWORD, DWORD, DWORD, void*);
using FnDeleteFileW = BOOL(WINAPI*)(LPCWSTR);
using FnDeleteFileA = BOOL(WINAPI*)(LPCSTR);
using FnMoveFileExW = BOOL(WINAPI*)(LPCWSTR, LPCWSTR, DWORD);
using FnMoveFileExA = BOOL(WINAPI*)(LPCSTR, LPCSTR, DWORD);
using FnMoveFileProgressW = BOOL(WINAPI*)(LPCWSTR, LPCWSTR, LPPROGRESS_ROUTINE, LPVOID, DWORD);
using FnReplaceFileW = BOOL(WINAPI*)(LPCWSTR, LPCWSTR, LPCWSTR, DWORD, LPVOID, LPVOID);
using FnCopyFileW = BOOL(WINAPI*)(LPCWSTR, LPCWSTR, BOOL);
using FnCopyFileA = BOOL(WINAPI*)(LPCSTR, LPCSTR, BOOL);
using FnCopyFileExW = BOOL(WINAPI*)(LPCWSTR, LPCWSTR, LPPROGRESS_ROUTINE, LPVOID, LPBOOL, DWORD);
using FnCopyFile2 = HRESULT(WINAPI*)(LPCWSTR, LPCWSTR, void*);

FnCreateFileW realCreateFileW = nullptr;
FnCreateFileA realCreateFileA = nullptr;
FnCreateFile2 realCreateFile2 = nullptr;
FnDeleteFileW realDeleteFileW = nullptr;
FnDeleteFileA realDeleteFileA = nullptr;
FnMoveFileExW realMoveFileExW = nullptr;
FnMoveFileExA realMoveFileExA = nullptr;
FnMoveFileProgressW realMoveFileProgressW = nullptr;
FnReplaceFileW realReplaceFileW = nullptr;
FnCopyFileW realCopyFileW = nullptr;
FnCopyFileA realCopyFileA = nullptr;
FnCopyFileExW realCopyFileExW = nullptr;
FnCopyFile2 realCopyFile2 = nullptr;

// ===============================================================================================================
// Path utilities
// ===============================================================================================================

bool FileIsPresent(const wchar_t* path) {
    return GetFileAttributesW(path) != INVALID_FILE_ATTRIBUTES;
}

// Returns the part of the path that follows the final slash of either kind.
const wchar_t* LastComponent(const wchar_t* path) {
    const wchar_t* start = path;
    for (; *path != 0; ++path) {
        const bool slash = (*path == L'\\') || (*path == L'/');
        if (slash) start = path + 1;
    }
    return start;
}

bool NamesSettingsFile(const wchar_t* path) {
    return _wcsicmp(LastComponent(path), L"config1525.dat") == 0;
}

// Converts an ANSI string to wide characters; an empty result stands for null or failure.
void AnsiToWide(const char* text, wchar_t* dest) {
    dest[0] = 0;
    if (text == nullptr) return;
    const int got = MultiByteToWideChar(CP_ACP, 0, text, -1, dest, MAX_PATH);
    if (got == 0) dest[0] = 0;
}

// True when a CreateFile-style request could modify the file.
bool RequestChangesFile(DWORD access, DWORD disposition) {
    const DWORD writeBits = GENERIC_WRITE | GENERIC_ALL | FILE_WRITE_DATA | FILE_APPEND_DATA | DELETE;
    if ((access & writeBits) != 0) return true;
    switch (disposition) {
        case CREATE_ALWAYS:
        case CREATE_NEW:
        case TRUNCATE_EXISTING:
            return true;
        default:
            return false;
    }
}

// Copies the path into dest, lower-cased with forward slashes turned into backslashes, cut at kPathScanLimit.
void FoldPath(const wchar_t* path, wchar_t* dest) {
    size_t count = 0;
    while (count < kPathScanLimit && path[count] != 0) {
        const wchar_t lowered = static_cast<wchar_t>(towlower(path[count]));
        dest[count] = (lowered == L'/') ? L'\\' : lowered;
        ++count;
    }
    dest[count] = 0;
}

// True when the path is inside the game's save directory (Steam keeps an account folder there) and the guard is currently supposed to take care of it.
bool GuardOwnsPath(const wchar_t* path) {
    if (path == nullptr) return false;
    if (!gForcedMode && !CoopOn()) return false;
    // Unless the guard was forced, the settings file is left alone so that option changes made while co-op
    // is running are kept.
    if (!gForcedMode && NamesSettingsFile(path)) return false;

    wchar_t folded[kPathScanLimit + 1];
    FoldPath(path, folded);
    return wcsstr(folded, L"\\kingdom hearts hd 1.5+2.5 remix\\") != nullptr;
}

// ===============================================================================================================
// Logging helpers
// ===============================================================================================================

// Reports a redirect (or, with no target, a pass-through read) while the shared message budget lasts.
void ReportAccess(const char* verb, const wchar_t* path, const wchar_t* target) {
    if (InterlockedIncrement(&gNoteCount) > kNoteBudget) return;
    if (target != nullptr) {
        LogLine("save guard: %s %ls -> %ls", verb, path, target);
    } else {
        LogLine("save guard: %s %ls (real file, read only)", verb, path);
    }
}

// ===============================================================================================================
// Scratch directory
// ===============================================================================================================

// Name prefix shared by all scratch directories; the process id follows it.
constexpr wchar_t kScratchPrefix[] = L"save_sandbox_";
constexpr size_t kScratchPrefixChars = (sizeof(kScratchPrefix) / sizeof(kScratchPrefix[0])) - 1;  // 13

// Removes every plain file in a directory (no sub-directories are touched).
void RemoveFilesIn(const wchar_t* dirWithSlash) {
    wchar_t wildcard[MAX_PATH];
    swprintf_s(wildcard, MAX_PATH, L"%s*", dirWithSlash);
    WIN32_FIND_DATAW entry;
    HANDLE search = FindFirstFileW(wildcard, &entry);
    if (search == INVALID_HANDLE_VALUE) return;
    do {
        if ((entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) {
            wchar_t full[MAX_PATH];
            swprintf_s(full, MAX_PATH, L"%s%s", dirWithSlash, entry.cFileName);
            DeleteFileW(full);
        }
    } while (FindNextFileW(search, &entry));
    FindClose(search);
}

// True while the process with this id is alive. A process that cannot be opened is treated as gone.
bool ProcessIsRunning(DWORD pid) {
    HANDLE handle = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (handle == nullptr) return false;
    const bool running = (WaitForSingleObject(handle, 0) == WAIT_TIMEOUT);
    CloseHandle(handle);
    return running;
}

// Clears out scratch directories left behind by game runs that have already ended.
void PurgeStaleScratchDirs(const wchar_t* parent) {
    wchar_t wildcard[MAX_PATH];
    swprintf_s(wildcard, MAX_PATH, L"%ssave_sandbox_*", parent);
    WIN32_FIND_DATAW hit;
    HANDLE search = FindFirstFileW(wildcard, &hit);
    if (search == INVALID_HANDLE_VALUE) return;

    const DWORD ownPid = GetCurrentProcessId();
    int purged = 0;
    do {
        if ((hit.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0) continue;
        const DWORD ownerPid = wcstoul(hit.cFileName + kScratchPrefixChars, nullptr, 10);
        if (ownerPid == ownPid) continue;
        if (ProcessIsRunning(ownerPid)) continue;

        wchar_t withSlash[MAX_PATH];
        swprintf_s(withSlash, MAX_PATH, L"%s%s\\", parent, hit.cFileName);
        RemoveFilesIn(withSlash);
        wchar_t bare[MAX_PATH];
        swprintf_s(bare, MAX_PATH, L"%s%s", parent, hit.cFileName);
        if (RemoveDirectoryW(bare)) ++purged;
    } while (FindNextFileW(search, &hit));
    FindClose(search);

    if (purged > 0) LogLine("save guard: deleted %d sandbox folder(s) of earlier game starts", purged);
}

// Where a save-directory file lives in the scratch directory. The scratch directory has no sub-folders, so only the
// file name is carried over. The directory is created on demand.
const wchar_t* ScratchFor(const wchar_t* path, wchar_t* dest) {
    CreateDirectoryW(gScratchDir, nullptr);
    swprintf_s(dest, MAX_PATH, L"%s%s", gScratchDir, LastComponent(path));
    return dest;
}

// ===============================================================================================================
// Display-mode helper
// ===============================================================================================================

// Byte positions inside the settings file that this helper changes.
constexpr size_t kCfgDisplayLo = 0x18;
constexpr size_t kCfgDisplayHi = 0x19;
constexpr size_t kCfgWidthLo = 0x1A;
constexpr size_t kCfgWidthHi = 0x1B;
constexpr size_t kCfgHeightLo = 0x1C;
constexpr size_t kCfgHeightHi = 0x1D;
constexpr DWORD kCfgMinBytes = 0x1E;

// Reads "<w>x<h>" (either 'x' or 'X') and accepts only sensible window dimensions.
bool ReadWindowSizeSpec(const char* text, unsigned long* width, unsigned long* height) {
    char* after = nullptr;
    const unsigned long w = strtoul(text, &after, 10);
    if (after == nullptr) return false;
    if (*after != 'x' && *after != 'X') return false;
    const unsigned long h = strtoul(after + 1, nullptr, 10);
    const bool widthOk = (w >= 320) && (w <= 7680);
    const bool heightOk = (h >= 240) && (h <= 4320);
    if (!(widthOk && heightOk)) return false;
    *width = w;
    *height = h;
    return true;
}

// Builds the scratch copy of the settings file from the genuine one, with the requested display mode (and the
// window size from the environment, when given) written in. The genuine file is only read.
void BuildSettingsCopy(const wchar_t* genuine, const wchar_t* scratch) {
    HANDLE src = realCreateFileW(genuine, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (src == INVALID_HANDLE_VALUE) return;
    unsigned char image[1024];
    DWORD got = 0;
    const BOOL readOk = ReadFile(src, image, sizeof(image), &got, nullptr);
    CloseHandle(src);

    const bool plausible = readOk && got >= kCfgMinBytes && memcmp(image, "SET-", 4) == 0;
    if (!plausible) {
        LogLine("save guard: settings file not as expected (%lu bytes); display mode left alone", got);
        return;
    }

    const unsigned previousMode = image[kCfgDisplayLo] | (static_cast<unsigned>(image[kCfgDisplayHi]) << 8);
    image[kCfgDisplayLo] = static_cast<unsigned char>(gDisplayModeOverride);
    image[kCfgDisplayHi] = 0;

    char sizeText[24];
    unsigned long wantW = 0;
    unsigned long wantH = 0;
    if (SettingText("KH2COOP_WINDOW_SIZE", sizeText, sizeof(sizeText)) && ReadWindowSizeSpec(sizeText, &wantW, &wantH)) {
        image[kCfgWidthLo] = static_cast<unsigned char>(wantW & 0xFF);
        image[kCfgWidthHi] = static_cast<unsigned char>((wantW >> 8) & 0xFF);
        image[kCfgHeightLo] = static_cast<unsigned char>(wantH & 0xFF);
        image[kCfgHeightHi] = static_cast<unsigned char>((wantH >> 8) & 0xFF);
    }

    HANDLE dst = realCreateFileW(scratch, GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
    if (dst == INVALID_HANDLE_VALUE) return;
    DWORD stored = 0;
    WriteFile(dst, image, got, &stored, nullptr);
    CloseHandle(dst);
    LogLine("save guard: settings read from a sandbox copy with display mode %d (real file: %u)", gDisplayModeOverride,
        previousMode);
}

// ===============================================================================================================
// Redirection
// ===============================================================================================================

// Chooses the path for an operation that modifies a file. When `prime` is set (opens), a missing scratch file is
// first created as a copy of the genuine one.
const wchar_t* RedirectForChange(const wchar_t* path, wchar_t* dest, const char* verb, bool prime = false) {
    if (!GuardOwnsPath(path)) return path;
    ScratchFor(path, dest);
    ReportAccess(verb, path, dest);
    if (prime && !FileIsPresent(dest) && FileIsPresent(path)) {
        const BOOL copied = realCopyFileW(path, dest, TRUE);
        if (copied) {
            LogLine("save guard: seeded sandbox with a copy of the real file");
        } else {
            LogLine("save guard: could not seed sandbox (error %lu)", GetLastError());
        }
    }
    return dest;
}

// Chooses the path for an operation that only reads: the scratch copy when it exists, otherwise the genuine file.
const wchar_t* RedirectForRead(const wchar_t* path, wchar_t* dest, const char* verb) {
    if (!GuardOwnsPath(path)) return path;
    ScratchFor(path, dest);
    const bool wantsDisplaySeed = gDisplayModeOverride > 0 && !FileIsPresent(dest) && NamesSettingsFile(path);
    if (wantsDisplaySeed) BuildSettingsCopy(path, dest);
    if (!FileIsPresent(dest)) {
        ReportAccess(verb, path, nullptr);
        return path;
    }
    ReportAccess(verb, path, dest);
    return dest;
}

// Picks the path an open request should really use.
const wchar_t* RedirectForOpen(const wchar_t* path, wchar_t* dest, DWORD access, DWORD disposition) {
    if (RequestChangesFile(access, disposition)) return RedirectForChange(path, dest, "write", true);
    return RedirectForRead(path, dest, "read");
}

// Records how a redirected open turned out, handing back the handle and keeping the thread's last error intact.
HANDLE ReportOpen(HANDLE handle, const wchar_t* asked, const wchar_t* used, DWORD access, DWORD disposition) {
    if (used == asked) return handle;
    if (InterlockedIncrement(&gNoteCount) > kNoteBudget) return handle;
    const bool failed = (handle == INVALID_HANDLE_VALUE);
    const DWORD error = failed ? GetLastError() : 0;
    LogLine("save guard:   open access 0x%lX disposition %lu -> %s (error %lu)", access, disposition,
        failed ? "FAILED" : "ok", error);
    if (error != 0) SetLastError(error);
    return handle;
}

// ===============================================================================================================
// Audio trace helper
// ===============================================================================================================

// True for "eh21.ard" and for "music<digits>.win32.scd" (case-insensitive).
bool IsTracedAudioName(const wchar_t* path) {
    const wchar_t* name = LastComponent(path);
    if (_wcsicmp(name, L"eh21.ard") == 0) return true;

    constexpr size_t kHead = 5;     // "music"
    constexpr size_t kTail = 10;    // ".win32.scd"
    const size_t length = wcslen(name);
    if (length <= kHead + kTail) return false;
    if (_wcsnicmp(name, L"music", kHead) != 0) return false;
    if (_wcsicmp(name + (length - kTail), L".win32.scd") != 0) return false;
    for (size_t pos = kHead; pos < length - kTail; ++pos) {
        if (name[pos] < L'0' || name[pos] > L'9') return false;
    }
    return true;
}

// Logs a read-only open of a traced audio file (when tracing is on) and returns the handle untouched.
HANDLE TraceAudioOpen(HANDLE handle, const wchar_t* path, DWORD access, DWORD disposition, const char* api) {
    if (gAudioTraceOn == 0 || gWritingAudioNote) return handle;
    if (RequestChangesFile(access, disposition)) return handle;
    if (path == nullptr || !IsTracedAudioName(path)) return handle;

    const DWORD errorBefore = GetLastError();
    if (InterlockedIncrement(&gAudioNoteCount) <= kAudioBudget) {
        gWritingAudioNote = true;
        const bool failed = (handle == INVALID_HANDLE_VALUE);
        LogLine("audio trace: %s %ls access 0x%lX disposition %lu -> %s (error %lu)", api, path, access, disposition,
            failed ? "FAILED" : "ok", failed ? errorBefore : 0);
        gWritingAudioNote = false;
    }
    SetLastError(errorBefore);
    return handle;
}

// ===============================================================================================================
// Wrapper functions installed over the Windows API
// ===============================================================================================================

HANDLE WINAPI WrapCreateFileW(LPCWSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES security,
                              DWORD disposition, DWORD attrs, HANDLE templateFile) {
    wchar_t scratch[MAX_PATH];
    const wchar_t* chosen = RedirectForOpen(path, scratch, access, disposition);
    HANDLE result = realCreateFileW(chosen, access, share, security, disposition, attrs, templateFile);
    TraceAudioOpen(result, chosen, access, disposition, "CreateFileW");
    return ReportOpen(result, path, chosen, access, disposition);
}

HANDLE WINAPI WrapCreateFileA(LPCSTR path, DWORD access, DWORD share, LPSECURITY_ATTRIBUTES security,
                              DWORD disposition, DWORD attrs, HANDLE templateFile) {
    wchar_t widePath[MAX_PATH];
    AnsiToWide(path, widePath);
    if (!GuardOwnsPath(widePath)) {
        HANDLE direct = realCreateFileA(path, access, share, security, disposition, attrs, templateFile);
        TraceAudioOpen(direct, widePath, access, disposition, "CreateFileA");
        return direct;
    }
    wchar_t scratch[MAX_PATH];
    const wchar_t* chosen = RedirectForOpen(widePath, scratch, access, disposition);
    HANDLE result = realCreateFileW(chosen, access, share, security, disposition, attrs, templateFile);
    TraceAudioOpen(result, chosen, access, disposition, "CreateFileA");
    return ReportOpen(result, widePath, chosen, access, disposition);
}

HANDLE WINAPI WrapCreateFile2(LPCWSTR path, DWORD access, DWORD share, DWORD disposition, void* params) {
    wchar_t scratch[MAX_PATH];
    const wchar_t* chosen = RedirectForOpen(path, scratch, access, disposition);
    HANDLE result = realCreateFile2(chosen, access, share, disposition, params);
    TraceAudioOpen(result, chosen, access, disposition, "CreateFile2");
    return ReportOpen(result, path, chosen, access, disposition);
}

BOOL WINAPI WrapDeleteFileW(LPCWSTR path) {
    if (!GuardOwnsPath(path)) return realDeleteFileW(path);
    wchar_t scratch[MAX_PATH];
    RedirectForChange(path, scratch, "delete");
    if (FileIsPresent(scratch)) realDeleteFileW(scratch);
    return TRUE;  // pretend it worked; the genuine file is never removed
}

BOOL WINAPI WrapDeleteFileA(LPCSTR path) {
    wchar_t widePath[MAX_PATH];
    AnsiToWide(path, widePath);
    if (!GuardOwnsPath(widePath)) return realDeleteFileA(path);
    return WrapDeleteFileW(widePath);
}

BOOL WINAPI WrapMoveFileExW(LPCWSTR from, LPCWSTR to, DWORD flags) {
    if (!GuardOwnsPath(from) && !GuardOwnsPath(to)) return realMoveFileExW(from, to, flags);
    wchar_t scratchFrom[MAX_PATH];
    wchar_t scratchTo[MAX_PATH];
    const wchar_t* readFrom = RedirectForRead(from, scratchFrom, "move from");
    const wchar_t* writeTo = RedirectForChange(to, scratchTo, "move to");
    // Nothing in the scratch directory yet means the source is the genuine file. It must stay where it is,
    // so it is copied rather than moved.
    const bool sourceIsGenuine = (readFrom == from) && GuardOwnsPath(from);
    if (sourceIsGenuine) return realCopyFileW(readFrom, writeTo, FALSE);
    return realMoveFileExW(readFrom, writeTo, flags);
}

BOOL WINAPI WrapMoveFileExA(LPCSTR from, LPCSTR to, DWORD flags) {
    wchar_t wideFrom[MAX_PATH];
    wchar_t wideTo[MAX_PATH];
    AnsiToWide(from, wideFrom);
    AnsiToWide(to, wideTo);
    if (!GuardOwnsPath(wideFrom) && !GuardOwnsPath(wideTo)) return realMoveFileExA(from, to, flags);
    return WrapMoveFileExW(wideFrom, wideTo, flags);
}

BOOL WINAPI WrapMoveFileWithProgressW(LPCWSTR from, LPCWSTR to, LPPROGRESS_ROUTINE progress, LPVOID context,
                                      DWORD flags) {
    if (!GuardOwnsPath(from) && !GuardOwnsPath(to)) return realMoveFileProgressW(from, to, progress, context, flags);
    return WrapMoveFileExW(from, to, flags);  // the progress routine is not forwarded
}

BOOL WINAPI WrapReplaceFileW(LPCWSTR victim, LPCWSTR newcomer, LPCWSTR backupName, DWORD flags, LPVOID reserved1,
                             LPVOID reserved2) {
    const bool untouched = !GuardOwnsPath(victim) && !GuardOwnsPath(newcomer) && !GuardOwnsPath(backupName);
    if (untouched) return realReplaceFileW(victim, newcomer, backupName, flags, reserved1, reserved2);
    wchar_t scratchVictim[MAX_PATH];
    wchar_t scratchNewcomer[MAX_PATH];
    wchar_t scratchBackup[MAX_PATH];
    const wchar_t* victimPath = RedirectForChange(victim, scratchVictim, "replace");
    const wchar_t* newcomerPath = RedirectForRead(newcomer, scratchNewcomer, "replace with");
    const wchar_t* backupPath = nullptr;
    if (backupName != nullptr) backupPath = RedirectForChange(backupName, scratchBackup, "replace backup");
    if (!FileIsPresent(victimPath)) return realCopyFileW(newcomerPath, victimPath, FALSE);
    return realReplaceFileW(victimPath, newcomerPath, backupPath, flags, reserved1, reserved2);
}

BOOL WINAPI WrapCopyFileW(LPCWSTR from, LPCWSTR to, BOOL failIfExists) {
    wchar_t scratchFrom[MAX_PATH];
    wchar_t scratchTo[MAX_PATH];
    const wchar_t* readFrom = RedirectForRead(from, scratchFrom, "copy from");
    const wchar_t* writeTo = RedirectForChange(to, scratchTo, "copy to");
    return realCopyFileW(readFrom, writeTo, failIfExists);
}

BOOL WINAPI WrapCopyFileA(LPCSTR from, LPCSTR to, BOOL failIfExists) {
    wchar_t wideFrom[MAX_PATH];
    wchar_t wideTo[MAX_PATH];
    AnsiToWide(from, wideFrom);
    AnsiToWide(to, wideTo);
    if (!GuardOwnsPath(wideFrom) && !GuardOwnsPath(wideTo)) return realCopyFileA(from, to, failIfExists);
    return WrapCopyFileW(wideFrom, wideTo, failIfExists);
}

BOOL WINAPI WrapCopyFileExW(LPCWSTR from, LPCWSTR to, LPPROGRESS_ROUTINE progress, LPVOID context, LPBOOL cancel,
                            DWORD flags) {
    wchar_t scratchFrom[MAX_PATH];
    wchar_t scratchTo[MAX_PATH];
    const wchar_t* readFrom = RedirectForRead(from, scratchFrom, "copy from");
    const wchar_t* writeTo = RedirectForChange(to, scratchTo, "copy to");
    return realCopyFileExW(readFrom, writeTo, progress, context, cancel, flags);
}

HRESULT WINAPI WrapCopyFile2(LPCWSTR from, LPCWSTR to, void* params) {
    wchar_t scratchFrom[MAX_PATH];
    wchar_t scratchTo[MAX_PATH];
    const wchar_t* readFrom = RedirectForRead(from, scratchFrom, "copy from");
    const wchar_t* writeTo = RedirectForChange(to, scratchTo, "copy to");
    return realCopyFile2(readFrom, writeTo, params);
}

// ===============================================================================================================
// Setup
// ===============================================================================================================

// Attaches one wrapper; reports failure in the log.
bool AttachWrapper(const wchar_t* moduleName, const char* exportName, void* wrapper, void** originalSlot) {
    void* site = nullptr;
    const hook::Status created = hook::CreateApi(moduleName, exportName, wrapper, originalSlot, &site);
    if (created != hook::Status::Ok || hook::Enable(site) != hook::Status::Ok) {
        LogLine("save guard: could not hook %ls!%s", moduleName, exportName);
        return false;
    }
    return true;
}

template <class Fn>
bool Attach(const wchar_t* moduleName, const char* exportName, Fn wrapper, Fn* originalSlot) {
    return AttachWrapper(moduleName, exportName, reinterpret_cast<void*>(wrapper),
                         reinterpret_cast<void**>(originalSlot));
}

// Picks gScratchDir: the directory named in KH2COOP_SANDBOX_DIR if set, otherwise a per-process folder beside this
// module. Returns false when no folder could be derived.
bool ChooseScratchDir() {
    wchar_t custom[MAX_PATH];
    const DWORD customChars = GetEnvironmentVariableW(L"KH2COOP_SANDBOX_DIR", custom, MAX_PATH);
    if (customChars > 0) {
        if (customChars >= MAX_PATH - 2) {
            LogLine("save guard: persistent path too long; stopping before game startup");
            ExitProcess(ERROR_BUFFER_OVERFLOW);
        }
        size_t keep = wcslen(custom);
        while (keep > 0 && (custom[keep - 1] == L'\\' || custom[keep - 1] == L'/')) --keep;
        custom[keep] = 0;
        swprintf_s(gScratchDir, MAX_PATH, L"%s\\", custom);
        LogLine("save guard: persistent per-player sandbox selected");
        return true;
    }

    HMODULE thisModule = nullptr;
    const DWORD flags = GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT;
    if (!GetModuleHandleExW(flags, reinterpret_cast<LPCWSTR>(&StartSaveGuard), &thisModule)) thisModule = nullptr;
    wchar_t moduleDir[MAX_PATH];
    GetModuleFileNameW(thisModule, moduleDir, MAX_PATH);
    wchar_t* lastSlash = wcsrchr(moduleDir, L'\\');
    if (lastSlash == nullptr) return false;
    lastSlash[1] = 0;
    PurgeStaleScratchDirs(moduleDir);
    swprintf_s(gScratchDir, MAX_PATH, L"%ssave_sandbox_%lu\\", moduleDir, GetCurrentProcessId());
    return true;
}

}  // namespace

void StartSaveGuard(bool forced) {
    gForcedMode = forced;

    gAudioTraceOn = SettingInt("KH2COOP_AUDIO_TRACE", 0);
    if (gAudioTraceOn)
        LogLine("audio trace: enabled (read opens for eh21.ard and musicNNN.win32.scd; limit %ld)", 256L);

    if (!ChooseScratchDir()) return;

    gDisplayModeOverride = SettingInt("KH2COOP_DISPLAY_MODE", 0);

    const hook::Status engine = hook::Init();
    if (engine != hook::Status::Ok && engine != hook::Status::AlreadyInitialized) {
        LogLine("save guard: hook engine init failed (%s); NOT active", hook::StatusName(engine));
        if (forced) {
            ExitProcess(ERROR_INVALID_FUNCTION);
        }
        return;
    }

    // Most wrappers go on kernelbase, which the exe, the CRT DLLs and kernel32 callers all end up in. The two ANSI
    // entry points that kernel32 exports itself are wrapped there, last. Every attempt is made even after a failure.
    bool allHooked = Attach(L"kernelbase", "CreateFileW", &WrapCreateFileW, &realCreateFileW);
    allHooked = Attach(L"kernelbase", "CreateFileA", &WrapCreateFileA, &realCreateFileA) & allHooked;
    allHooked = Attach(L"kernelbase", "CreateFile2", &WrapCreateFile2, &realCreateFile2) & allHooked;
    allHooked = Attach(L"kernelbase", "DeleteFileW", &WrapDeleteFileW, &realDeleteFileW) & allHooked;
    allHooked = Attach(L"kernelbase", "DeleteFileA", &WrapDeleteFileA, &realDeleteFileA) & allHooked;
    allHooked = Attach(L"kernelbase", "MoveFileExW", &WrapMoveFileExW, &realMoveFileExW) & allHooked;
    allHooked = Attach(L"kernelbase", "MoveFileWithProgressW", &WrapMoveFileWithProgressW, &realMoveFileProgressW) &
                allHooked;
    allHooked = Attach(L"kernelbase", "ReplaceFileW", &WrapReplaceFileW, &realReplaceFileW) & allHooked;
    allHooked = Attach(L"kernelbase", "CopyFileW", &WrapCopyFileW, &realCopyFileW) & allHooked;
    allHooked = Attach(L"kernelbase", "CopyFileExW", &WrapCopyFileExW, &realCopyFileExW) & allHooked;
    allHooked = Attach(L"kernelbase", "CopyFile2", &WrapCopyFile2, &realCopyFile2) & allHooked;
    allHooked = Attach(L"kernel32", "CopyFileA", &WrapCopyFileA, &realCopyFileA) & allHooked;
    allHooked = Attach(L"kernel32", "MoveFileExA", &WrapMoveFileExA, &realMoveFileExA) & allHooked;

    LogLine("save guard: %s; %s go to %ls", allHooked ? "on (13 file functions hooked)" : "INCOMPLETE, see above",
        forced ? "game saves (SAVE_GUARD=1)" : "writes to the Steam save folder while co-op is on", gScratchDir);
    if (forced && !allHooked) ExitProcess(ERROR_INVALID_FUNCTION);  // never run unprotected when forced
}

}  // namespace kh2coop
