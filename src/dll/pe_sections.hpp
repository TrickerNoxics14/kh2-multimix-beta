#pragma once
// The code part of a loaded module, from its PE headers: the crash log's stack tally counts a word as one of the mod's
// return addresses only when it points into kh2coop.dll's code (the whole image would count its
// headers, read-only data and globals too). Header only.

#include <windows.h>

#include <cstdint>

namespace kh2coop {

// [begin, end) of the code sections (IMAGE_SCN_MEM_EXECUTE) of the module loaded at `base`; false when `base` holds no
// PE image or the image has no code section.
inline bool ModuleCodeRange(std::uintptr_t base, std::uintptr_t& begin, std::uintptr_t& end) {
    if (!base) return false;
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
    const IMAGE_SECTION_HEADER* section = IMAGE_FIRST_SECTION(nt);
    std::uintptr_t lo = 0, hi = 0;
    for (WORD i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section) {
        if (!(section->Characteristics & IMAGE_SCN_MEM_EXECUTE)) continue;
        const std::uintptr_t from = base + section->VirtualAddress;
        const std::uintptr_t to = from + (section->Misc.VirtualSize ? section->Misc.VirtualSize : section->SizeOfRawData);
        if (!lo || from < lo) lo = from;
        if (to > hi) hi = to;
    }
    if (!lo) return false;
    begin = lo;
    end = hi;
    return true;
}

}  // namespace kh2coop
