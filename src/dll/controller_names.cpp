// The real names of the XInput controllers for the CO-OP CONFIG menu (controller_names.hpp).
//
// XInput itself has no names. Its hidden XInputGetCapabilitiesEx (xinput1_4 ordinal 108) gives each slot's USB vendor
// and product id; the HID device with that vendor and product id (Windows' device list, SetupAPI) has the product
// string the controller reports ("Xbox Wireless Controller", "DualSense Wireless Controller", ...). Both DLLs are loaded
// here at run time, so nothing new is linked. A controller that Steam Input turns into a virtual Xbox pad reports
// the virtual pad's ids, so it shows as an Xbox controller.

#include "controller_names.hpp"
#include "controller_name_rules.hpp"

#include <windows.h>
#include <setupapi.h>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwchar>

namespace kh2coop {
namespace {

#pragma pack(push, 1)
struct CapabilitiesEx {      // XINPUT_CAPABILITIES_EX (undocumented, as xinput1_4 fills it)
    std::uint8_t caps[20];   // XINPUT_CAPABILITIES
    WORD vendor, product, version, unknown1;
    DWORD unknown2;
};
#pragma pack(pop)

struct Cached {
    bool connected = false;
    char name[64] = {};
};
Cached g_cache[4];
controller_names_rules::ProductCache g_products;
ULONGLONG g_cachedAt = 0;

using GetCapsEx = DWORD(WINAPI*)(DWORD, DWORD, DWORD, CapabilitiesEx*);
using GetState = DWORD(WINAPI*)(DWORD, void*);

// The HID product string of the device with this vendor / product id, "" if none answers.
void HidProduct(WORD vendor, WORD product, char* out, std::size_t size) {
    out[0] = 0;
    HMODULE setup = LoadLibraryW(L"setupapi.dll");
    HMODULE hid = LoadLibraryW(L"hid.dll");
    if (!setup || !hid) return;
    using ClassDevs = HANDLE(WINAPI*)(const GUID*, PCWSTR, HWND, DWORD);
    using EnumIfaces = BOOL(WINAPI*)(HANDLE, void*, const GUID*, DWORD, SP_DEVICE_INTERFACE_DATA*);
    using IfaceDetail = BOOL(WINAPI*)(HANDLE, SP_DEVICE_INTERFACE_DATA*, SP_DEVICE_INTERFACE_DETAIL_DATA_W*, DWORD, DWORD*, void*);
    using Destroy = BOOL(WINAPI*)(HANDLE);
    using ProductString = BOOLEAN(WINAPI*)(HANDLE, PVOID, ULONG);
    auto classDevs = reinterpret_cast<ClassDevs>(GetProcAddress(setup, "SetupDiGetClassDevsW"));
    auto enumIfaces = reinterpret_cast<EnumIfaces>(GetProcAddress(setup, "SetupDiEnumDeviceInterfaces"));
    auto detail = reinterpret_cast<IfaceDetail>(GetProcAddress(setup, "SetupDiGetDeviceInterfaceDetailW"));
    auto destroy = reinterpret_cast<Destroy>(GetProcAddress(setup, "SetupDiDestroyDeviceInfoList"));
    auto productString = reinterpret_cast<ProductString>(GetProcAddress(hid, "HidD_GetProductString"));
    if (!classDevs || !enumIfaces || !detail || !destroy || !productString) return;
    static const GUID kHid = {0x4D1E55B2, 0xF16F, 0x11CF, {0x88, 0xCB, 0x00, 0x11, 0x11, 0x00, 0x00, 0x30}};
    HANDLE list = classDevs(&kHid, nullptr, nullptr, DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
    if (list == INVALID_HANDLE_VALUE) return;
    wchar_t want[32];
    std::swprintf(want, 32, L"vid_%04x&pid_%04x", vendor, product);
    for (DWORD i = 0; !out[0]; ++i) {
        SP_DEVICE_INTERFACE_DATA iface{};
        iface.cbSize = sizeof(iface);
        if (!enumIfaces(list, nullptr, &kHid, i, &iface)) break;
        alignas(8) std::uint8_t buffer[1024];
        auto* d = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W*>(buffer);
        d->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
        if (!detail(list, &iface, d, sizeof(buffer), nullptr, nullptr)) continue;
        wchar_t path[512];
        wcsncpy_s(path, d->DevicePath, _TRUNCATE);
        _wcslwr_s(path);
        if (!std::wcsstr(path, want)) continue;
        HANDLE h = CreateFileW(d->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        wchar_t name[128] = {};
        if (productString(h, name, sizeof(name)) && name[0])
            WideCharToMultiByte(CP_UTF8, 0, name, -1, out, static_cast<int>(size), nullptr, nullptr);
        CloseHandle(h);
        controller_names_rules::TerminateName(out, size);  // a name that fills the buffer is cut without its NUL
    }
    destroy(list);
}

const char* VendorName(WORD vendor) {
    switch (vendor) {
    case 0x045E: return "Xbox Controller";          // Microsoft
    case 0x054C: return "PlayStation Controller";   // Sony
    case 0x057E: return "Nintendo Controller";      // Nintendo
    case 0x28DE: return "Steam Controller";         // Valve
    case 0x046D: return "Logitech Controller";
    case 0x0E6F: return "PDP Controller";
    case 0x24C6: return "PowerA Controller";
    case 0x0F0D: return "Hori Controller";
    case 0x2DC8: return "8BitDo Controller";
    default: return "Controller";
    }
}

void Refresh() {
    HMODULE xinput = GetModuleHandleW(L"XINPUT1_4.dll");
    if (!xinput) xinput = LoadLibraryW(L"XINPUT1_4.dll");
    // Through GetProcAddress, not the game's import table: our pad filter there would hide the other slots.
    auto getState = xinput ? reinterpret_cast<GetState>(GetProcAddress(xinput, "XInputGetState")) : nullptr;
    auto getCaps = xinput ? reinterpret_cast<GetCapsEx>(GetProcAddress(xinput, MAKEINTRESOURCEA(108))) : nullptr;
    for (unsigned slot = 0; slot < 4; ++slot) {
        Cached& c = g_cache[slot];
        std::uint8_t state[16] = {};
        c.connected = getState && getState(slot, state) == ERROR_SUCCESS;
        if (!c.connected) {
            std::snprintf(c.name, sizeof(c.name), "Controller %u", slot + 1);
            continue;
        }
        char product[64] = {};
        CapabilitiesEx caps{};
        WORD vendor = 0;
        if (getCaps && getCaps(1, slot, 0, &caps) == ERROR_SUCCESS) {
            vendor = caps.vendor;
            // The SetupAPI walk is slow and its answer only depends on (vendor, product): done once, not every refresh.
            controller_names_rules::LookupProduct(g_products, caps.vendor, caps.product, GetTickCount64(), product, sizeof(product),
                [&](char* out, std::size_t size) { HidProduct(caps.vendor, caps.product, out, size); });
        }
        std::snprintf(c.name, sizeof(c.name), "%s %u", product[0] ? product : VendorName(vendor), slot + 1);
    }
    g_cachedAt = GetTickCount64();
}

}  // namespace

bool ControllerName(unsigned slot, char* out, std::size_t size) {
    if (slot >= 4 || !out || !size) return false;
    if (!g_cachedAt || GetTickCount64() - g_cachedAt > 2000) Refresh();
    std::snprintf(out, size, "%s", g_cache[slot].name);
    return g_cache[slot].connected;
}

}  // namespace kh2coop
