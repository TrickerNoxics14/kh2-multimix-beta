// HID name requests that a device never answers are cut short (hid_guard.hpp).
#include "hid_guard.hpp"

#include <windows.h>
#include <intrin.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <cwchar>

#include "common.hpp"
#include "hook_engine.hpp"

namespace kh2coop {
namespace {

// A device that answers at all does so in well under a millisecond; some (a headset's control parts) take Windows' own
// 5 s limit each.
constexpr DWORD kAnswerMs = 500;
constexpr ULONG kMaxBytes = 4096;  // HID strings are at most 126 wide characters; a bigger ask passes straight through

using StringFn = BOOLEAN(WINAPI*)(HANDLE, PVOID, ULONG);
using IndexedFn = BOOLEAN(WINAPI*)(HANDLE, ULONG, PVOID, ULONG);
StringFn g_realProduct = nullptr;
StringFn g_realMaker = nullptr;
StringFn g_realSerial = nullptr;
IndexedFn g_realIndexed = nullptr;

enum class Ask { Product, Maker, Serial, Indexed };

// The devices (the name of their device object) that answered nothing in time; each is logged once.
constexpr int kSlowMax = 16;
constexpr std::size_t kNameCap = 160;
wchar_t g_slow[kSlowMax][kNameCap] = {};
int g_slowCount = 0;
SRWLOCK g_slowLock = SRWLOCK_INIT;

struct ObjectName {
    USHORT length;
    USHORT maximumLength;
    PWSTR buffer;
};
using QueryObjectFn = LONG(NTAPI*)(HANDLE, int, PVOID, ULONG, PULONG);
QueryObjectFn g_queryObject = nullptr;

// "\Device\..." of the device object behind `device`; empty when it can't be read.
void DeviceName(HANDLE device, wchar_t* out, std::size_t cap) {
    out[0] = 0;
    if (!g_queryObject) return;
    alignas(8) std::uint8_t info[1024];
    ULONG got = 0;
    if (g_queryObject(device, 1 /* ObjectNameInformation */, info, sizeof(info), &got) < 0) return;
    const auto* name = reinterpret_cast<const ObjectName*>(info);
    if (!name->buffer || name->length == 0) return;
    std::size_t chars = name->length / sizeof(wchar_t);
    if (chars >= cap) chars = cap - 1;
    std::memcpy(out, name->buffer, chars * sizeof(wchar_t));
    out[chars] = 0;
}

bool IsSlow(const wchar_t* name) {
    AcquireSRWLockShared(&g_slowLock);
    bool slow = false;
    for (int i = 0; i < g_slowCount && !slow; ++i) slow = std::wcscmp(g_slow[i], name) == 0;
    ReleaseSRWLockShared(&g_slowLock);
    return slow;
}

// True when `name` was not on the list yet (and is now, while there is room).
bool RememberSlow(const wchar_t* name) {
    AcquireSRWLockExclusive(&g_slowLock);
    bool known = false;
    for (int i = 0; i < g_slowCount && !known; ++i) known = std::wcscmp(g_slow[i], name) == 0;
    if (!known && g_slowCount < kSlowMax) wcsncpy_s(g_slow[g_slowCount++], name, _TRUNCATE);
    ReleaseSRWLockExclusive(&g_slowLock);
    return !known;
}

// A thread that starts while this one holds the loader lock waits for it before it runs, so a request made under the
// loader lock goes straight through (no timer could be fair to it).
bool LoaderLockHeld() {
    const auto* peb = reinterpret_cast<const std::uint8_t*>(__readgsqword(0x60));
    const auto* lock = *reinterpret_cast<CRITICAL_SECTION* const*>(peb + 0x110);  // PEB.LoaderLock (x64)
    return lock && reinterpret_cast<DWORD_PTR>(lock->OwningThread) == GetCurrentThreadId();
}

BOOLEAN CallReal(Ask kind, HANDLE device, ULONG index, PVOID buffer, ULONG size) {
    switch (kind) {
        case Ask::Product: return g_realProduct(device, buffer, size);
        case Ask::Maker: return g_realMaker(device, buffer, size);
        case Ask::Serial: return g_realSerial(device, buffer, size);
        default: return g_realIndexed(device, index, buffer, size);
    }
}

// One request on its own thread. The thread works on its own open of the device (its own file object: a synchronous
// handle runs one request at a time, so a request left running on the caller's handle would hold the caller's next
// one for the same 5 s) and its own buffer; whichever of the two threads lets go last frees it.
struct Job {
    volatile LONG refs;
    HANDLE device;
    HANDLE done;
    Ask kind;
    ULONG index;
    ULONG size;
    BOOLEAN ok;
    DWORD error;
    std::uint8_t data[kMaxBytes];
};

void Release(Job* job) {
    if (InterlockedDecrement(&job->refs) != 0) return;
    CloseHandle(job->device);
    CloseHandle(job->done);
    HeapFree(GetProcessHeap(), 0, job);
}

DWORD WINAPI AskOnItsOwn(void* param) {
    auto* job = static_cast<Job*>(param);
    job->ok = CallReal(job->kind, job->device, job->index, job->data, job->size);
    job->error = GetLastError();
    SetEvent(job->done);
    Release(job);
    return 0;
}

BOOLEAN Guarded(Ask kind, HANDLE device, ULONG index, PVOID buffer, ULONG size) {
    if (!buffer || size == 0 || size > kMaxBytes || LoaderLockHeld()) return CallReal(kind, device, index, buffer, size);
    wchar_t name[kNameCap];
    DeviceName(device, name, kNameCap);
    if (name[0] && IsSlow(name)) {
        SetLastError(ERROR_SEM_TIMEOUT);
        return FALSE;
    }
    HANDLE own = ReOpenFile(device, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, 0);
    if (own == INVALID_HANDLE_VALUE) return CallReal(kind, device, index, buffer, size);
    auto* job = static_cast<Job*>(HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(Job)));
    HANDLE done = job ? CreateEventW(nullptr, TRUE, FALSE, nullptr) : nullptr;
    HANDLE thread = nullptr;
    if (job && done) {
        job->refs = 2;
        job->device = own;
        job->done = done;
        job->kind = kind;
        job->index = index;
        job->size = size;
        thread = CreateThread(nullptr, 64 * 1024, AskOnItsOwn, job, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    }
    if (!thread) {  // no thread: the request runs here as before
        if (done) CloseHandle(done);
        if (job) HeapFree(GetProcessHeap(), 0, job);
        CloseHandle(own);
        return CallReal(kind, device, index, buffer, size);
    }
    CloseHandle(thread);
    if (WaitForSingleObject(done, kAnswerMs) == WAIT_OBJECT_0) {
        const BOOLEAN ok = job->ok;
        const DWORD error = job->error;
        if (ok) std::memcpy(buffer, job->data, size);
        Release(job);
        SetLastError(error);
        return ok;
    }
    Release(job);  // the thread frees it when the device answers or Windows gives up on it
    if (name[0] && RememberSlow(name))
        LogLine("HID guard: device %ls answered no name request within %lu ms: reported nameless from now on (Windows "
                "itself waits 5 s per request; it held the game's start 40 s on 2026-11-27)",
            name, kAnswerMs);
    SetLastError(ERROR_SEM_TIMEOUT);
    return FALSE;
}

BOOLEAN WINAPI OnProduct(HANDLE device, PVOID buffer, ULONG size) {
    return Guarded(Ask::Product, device, 0, buffer, size);
}
BOOLEAN WINAPI OnMaker(HANDLE device, PVOID buffer, ULONG size) {
    return Guarded(Ask::Maker, device, 0, buffer, size);
}
BOOLEAN WINAPI OnSerial(HANDLE device, PVOID buffer, ULONG size) {
    return Guarded(Ask::Serial, device, 0, buffer, size);
}
BOOLEAN WINAPI OnIndexed(HANDLE device, ULONG index, PVOID buffer, ULONG size) {
    return Guarded(Ask::Indexed, device, index, buffer, size);
}

}  // namespace

void HidGuardInit() {
    if (SettingInt("KH2COOP_HID_GUARD", 1) != 1) {
        LogLine("HID guard: off (HID_GUARD=0): a device that answers no name request holds the game's start 5 s per "
                "request");
        return;
    }
    if (!LoadLibraryW(L"hid.dll")) {
        LogLine("HID guard: off (hid.dll could not be loaded)");
        return;
    }
    g_queryObject = reinterpret_cast<QueryObjectFn>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "NtQueryObject")));
    hook::Init();  // AlreadyInitialized when another hook brought it up
    struct Target {
        const char* name;
        void* detour;
        void** real;
    };
    const Target targets[] = {
        {"HidD_GetProductString", reinterpret_cast<void*>(&OnProduct), reinterpret_cast<void**>(&g_realProduct)},
        {"HidD_GetManufacturerString", reinterpret_cast<void*>(&OnMaker), reinterpret_cast<void**>(&g_realMaker)},
        {"HidD_GetSerialNumberString", reinterpret_cast<void*>(&OnSerial), reinterpret_cast<void**>(&g_realSerial)},
        {"HidD_GetIndexedString", reinterpret_cast<void*>(&OnIndexed), reinterpret_cast<void**>(&g_realIndexed)},
    };
    int on = 0;
    for (const Target& t : targets) {
        void* site = nullptr;
        const hook::Status made = hook::CreateApi(L"hid.dll", t.name, t.detour, t.real, &site);
        const hook::Status enabled = made == hook::Status::Ok ? hook::Enable(site) : made;
        if (enabled == hook::Status::Ok) ++on;
        else LogLine("HID guard: %s not hooked (%s)", t.name, hook::StatusName(enabled));
    }
    LogLine("HID guard: %d of 4 HID name requests answer within %lu ms or report the device nameless", on,
        kAnswerMs);
}

}  // namespace kh2coop
