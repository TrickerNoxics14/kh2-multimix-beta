// A character's HUD face out of the game's own files (see face_file.hpp).

#include "face_file.hpp"

#include <windows.h>

#include <cstring>

#include "common.hpp"

namespace kh2coop {
namespace {

constexpr std::uintptr_t kFileSize = 0x3F95F0;     // (path) -> bytes, 0 if there's no such file
constexpr std::uintptr_t kReadFile = 0x3F9850;     // (path, buffer) -> bytes read
constexpr std::uintptr_t kMakePicture = 0x190680;  // (IMGD): its texture (entry +8 becomes its handle)
constexpr std::uintptr_t kTexSet = 0x1909E0;       // (texture state, IMGD)
constexpr std::uintptr_t kTexBlock = 0x191870;     // (texture state, VRAM block)
// (texture state): the 2D draw finds it at its block. Always: exe+0x190D20 skips a picture flagged to go up at
// its draw (IMGD +0x3C bit 0, as the faces are), and nothing draws ours that way.
constexpr std::uintptr_t kTexUpload = 0x190870;

using FileSizeFn = std::int64_t(__fastcall*)(const char*);
using ReadFileFn = std::int64_t(__fastcall*)(const char*, void*);
using PictureFn = void(__fastcall*)(std::uintptr_t);
using TexSetFn = void(__fastcall*)(void*, std::uintptr_t);
using TexBlockFn = void(__fastcall*)(void*, int);
using TexFn = void(__fastcall*)(void*);

FaceFile g_files[128];  // a body, a form or a summon each; callers keep what they get, so the places never move
int g_count = 0;

template <typename F>
F Fn(std::uintptr_t rva) {
    return reinterpret_cast<F>(GameBase() + rva);
}

}  // namespace

const FaceFile* FaceFromFile(const char* path) {
    for (int i = 0; i < g_count; ++i)
        if (std::strcmp(g_files[i].path, path) == 0) return g_files[i].picture ? &g_files[i] : nullptr;
    if (g_count == static_cast<int>(sizeof(g_files) / sizeof(g_files[0]))) {
        static bool said = false;
        if (!said) LogLine("face file: no place left for %s", path);
        said = true;
        return nullptr;
    }
    FaceFile& f = g_files[g_count++];
    strcpy_s(f.path, path);
    std::uint8_t* data = nullptr;
    bool read = false;  // the game's read had the buffer: it stays
    __try {
        const std::int64_t size = Fn<FileSizeFn>(kFileSize)(path);
        if (size < 0x20 || size > 0x400000) {
            LogLine("face file: %s: %s", path, size <= 0 ? "no such file" : "not a face file (size)");
            return nullptr;
        }
        // Room to spare: the game sizes its own buffers for this read the same way, rounded up.
        const std::size_t room = ((static_cast<std::size_t>(size) + 0x7FF) & ~static_cast<std::size_t>(0x7FF)) + 0x1000;
        data = static_cast<std::uint8_t*>(VirtualAlloc(nullptr, room, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
        if (!data) return nullptr;
        read = true;
        const std::int64_t got = Fn<ReadFileFn>(kReadFile)(path, data);
        if (got != size || std::memcmp(data, "BAR", 3) != 0) {
            LogLine("face file: reading %s gave %lld of %lld bytes; no face from it", path, got, size);
            return nullptr;
        }
        const auto count = *reinterpret_cast<const std::uint32_t*>(data + 4);
        const std::uint8_t *picture = nullptr, *layout = nullptr;
        for (std::uint32_t i = 0; i < count && 0x10 + (i + 1) * 0x10 <= static_cast<std::uint64_t>(size); ++i) {
            const std::uint8_t* e = data + 0x10 + i * 0x10;
            const auto type = *reinterpret_cast<const std::uint32_t*>(e);
            const auto off = *reinterpret_cast<const std::uint32_t*>(e + 8);
            const auto len = *reinterpret_cast<const std::uint32_t*>(e + 12);
            if (std::memcmp(e + 4, "face", 4) != 0 || static_cast<std::uint64_t>(off) + len > static_cast<std::uint64_t>(size))
                continue;
            if (type == 0x18 && len >= 0x40 && std::memcmp(data + off, "IMGD", 4) == 0) {
                picture = data + off;
                f.pictureBytes = len;
            }
            if (type == 0x19 && len >= 0x30 && std::memcmp(data + off, "SEQD", 4) == 0) {
                layout = data + off;
                f.layoutBytes = len;
            }
        }
        if (!picture || !layout) {
            LogLine("face file: %s has no face", path);
            return nullptr;
        }
        MakePicture(reinterpret_cast<std::uintptr_t>(picture));
        f.picture = reinterpret_cast<std::uintptr_t>(picture);
        f.layout = reinterpret_cast<std::uintptr_t>(layout);
        LogLine("face file: %s's face read (%ux%u)", path, *reinterpret_cast<const std::uint16_t*>(picture + 0x1C),
            *reinterpret_cast<const std::uint16_t*>(picture + 0x1E));
        return &f;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        LogLine("face file: reading %s's face faulted; no face from it", path);
        f.picture = f.layout = 0;
        if (data && !read) VirtualFree(data, 0, MEM_RELEASE);
        return nullptr;
    }
}

void MakePicture(std::uintptr_t picture) { Fn<PictureFn>(kMakePicture)(picture); }

void PictureToTexture(void* texture, std::uintptr_t picture, int block) {
    std::memset(texture, 0, 0x100);
    Fn<TexSetFn>(kTexSet)(texture, picture);
    Fn<TexBlockFn>(kTexBlock)(texture, block);
    Fn<TexFn>(kTexUpload)(texture);
}

}  // namespace kh2coop
