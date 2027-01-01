// The pad straight from its Windows driver.
//
// Steam answers XInput in every game it knows. When another program is started through Steam (OBS, seen 2027-01-01) it gives
// the pad to that one, and the running game is told that no pad is connected until the pad is switched off and on. The driver
// itself (xusb22.sys, what XInput reads too) still has it.

#include "pad_driver.hpp"

#include <windows.h>
#include <xinput.h>
#include <setupapi.h>

#include <atomic>

#include "common.hpp"
#include "pad_driver_rules.hpp"

namespace kh2coop {
namespace {

constexpr GUID kXusb = {0xEC87F1E3, 0xC13B, 0x4100, {0xB5, 0xF7, 0x8B, 0x84, 0xD5, 0x42, 0x60, 0xCB}};
constexpr DWORD kGetState = 0x8000E00C;
constexpr int kPads = 4;

std::atomic<HANDLE> g_pad[kPads];
std::atomic<ULONGLONG> g_askedAt;

bool Ask(HANDLE pad, pad_driver::Pad& out) {
    const std::uint8_t in[3] = {1, 1, 0};    // version 1.1, the receiver's first pad
    std::uint8_t answer[pad_driver::kAnswerSize] = {};
    DWORD n = 0;
    return DeviceIoControl(pad, kGetState, const_cast<std::uint8_t*>(in), sizeof in, answer, sizeof answer, &n, nullptr) &&
           pad_driver::ReadAnswer(answer, static_cast<int>(n), out);
}

void OpenPads() {
    const HMODULE setup = LoadLibraryW(L"setupapi.dll");
    if (!setup) return;
    const auto classDevs = reinterpret_cast<decltype(&SetupDiGetClassDevsW)>(GetProcAddress(setup, "SetupDiGetClassDevsW"));
    const auto enumerate = reinterpret_cast<decltype(&SetupDiEnumDeviceInterfaces)>(GetProcAddress(setup, "SetupDiEnumDeviceInterfaces"));
    const auto detail = reinterpret_cast<decltype(&SetupDiGetDeviceInterfaceDetailW)>(GetProcAddress(setup, "SetupDiGetDeviceInterfaceDetailW"));
    const auto destroy = reinterpret_cast<decltype(&SetupDiDestroyDeviceInfoList)>(GetProcAddress(setup, "SetupDiDestroyDeviceInfoList"));
    if (!classDevs || !enumerate || !detail || !destroy) return;
    const HDEVINFO list = classDevs(&kXusb, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (list == INVALID_HANDLE_VALUE) return;
    SP_DEVICE_INTERFACE_DATA iface = {sizeof iface};
    int at = 0;
    for (DWORD i = 0; at < kPads && enumerate(list, nullptr, &kXusb, i, &iface); ++i) {
        alignas(SP_DEVICE_INTERFACE_DETAIL_DATA_W) std::uint8_t room[1024];
        auto* path = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(room);
        path->cbSize = sizeof *path;
        if (!detail(list, &iface, path, sizeof room, nullptr, nullptr)) continue;
        const HANDLE pad = CreateFileW(path->DevicePath, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        pad_driver::Pad state;
        if (pad == INVALID_HANDLE_VALUE) continue;
        if (Ask(pad, state))
            g_pad[at++] = pad;
        else
            CloseHandle(pad);
    }
    destroy(list);
    if (at != 0) LogLine("controllers: XInput has none, but %d answer%s at the driver: read from there (Steam gave it to another program)", at, at == 1 ? "s" : "");
}

// Looking for pads takes milliseconds: not on the game's thread.
DWORD WINAPI Search(void*) {
    for (;; Sleep(1000)) {
        if (GetTickCount64() - g_askedAt > 2000) continue;
        bool any = false;
        for (const auto& pad : g_pad) any = any || pad != nullptr;
        if (!any) OpenPads();
    }
}

bool OurWindowInFront() {
    DWORD pid = 0;
    GetWindowThreadProcessId(GetForegroundWindow(), &pid);
    return pid == GetCurrentProcessId();
}

}  // namespace

bool PadDriverRead(XINPUT_STATE* out, bool anyWindow) {
    static const HANDLE search = CreateThread(nullptr, 0, Search, nullptr, 0, nullptr);
    static std::uint32_t packets[kPads];
    static int used = 0;    // the pad that was used last
    g_askedAt = GetTickCount64();
    if (!search || (!anyWindow && !OurWindowInFront())) return false;
    pad_driver::Pad pads[kPads];
    bool on[kPads] = {};
    for (int i = 0; i < kPads; ++i) {
        const HANDLE pad = g_pad[i];
        if (!pad) continue;
        on[i] = Ask(pad, pads[i]);
        if (!on[i]) {
            if (const HANDLE gone = g_pad[i].exchange(nullptr)) CloseHandle(gone);
        } else if (pads[i].packet != packets[i]) {
            packets[i] = pads[i].packet;
            if (pad_driver::InHand(pads[i])) used = i;
        }
    }
    for (int i = 0; i < kPads && !on[used]; ++i)
        if (on[i]) used = i;
    if (!on[used]) return false;
    const pad_driver::Pad& p = pads[used];
    out->dwPacketNumber = p.packet;
    out->Gamepad = {static_cast<WORD>(p.buttons & ~pad_driver::kGuide), p.lt, p.rt, p.lx, p.ly, p.rx, p.ry};
    return true;
}

}  // namespace kh2coop
