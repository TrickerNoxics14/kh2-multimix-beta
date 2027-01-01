#pragma once
// The co-op save file is never lost to one bad write (coop_save.cpp, tools/test_save_backup.cpp). Every co-op save sits in
// this one file and the game writes it in place, so a save goes into FILE.new first and takes FILE's place once it is
// whole. The file before it becomes FILE.bak1, then .bak2 and .bak3. No good file is written over or deleted before the new
// one is in place, so a save that fails or is stopped anywhere leaves all of them.
//
// What the game opens (its constructor exe+0xFEF80 and the PNG reader below it): a PNG with every chunk there, the image
// chunks' sums right, and an "sqEX" chunk of exactly the size of all its slots. Its PNG reader has no error handler: a cut
// file or a bad image chunk ends the game, and over a PNG without the sqEX chunk it writes empty saves at once. So the file
// is checked here first. A wrong sum of the sqEX chunk doesn't stop it: each slot has a sum of its own.

#include <windows.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <string>
#include <vector>

namespace kh2coop::save_backup {

inline constexpr const char* kNew = ".new";
inline constexpr const char* kBroken = ".broken";
// Newest first; a name may be missing. .bak4 is the oldest one's place while a save is under way: it goes when the save is done.
inline constexpr const char* kBackups[] = {".bak1", ".bak2", ".bak3", ".bak4"};
constexpr int kKept = 3;
// One save at a save point writes the file twice, and a player may save again at once: a backup is worth its place when it
// is at least this old.
constexpr std::uint64_t kBackupEveryMs = 60000;

constexpr bool BackupDue(std::uint64_t now, std::uint64_t last) { return !last || now - last >= kBackupEveryMs; }

enum class State {
    Missing,
    Blocked,  // there, but it can't be read now: never taken for a broken one
    Broken,   // the game can't open it
    Opens,    // the game opens it, but its save chunk's sum is wrong
    Whole
};

inline std::uint32_t Crc(const std::uint8_t* data, std::size_t size) {
    static const auto table = [] {
        std::array<std::uint32_t, 256> t{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
            t[i] = c;
        }
        return t;
    }();
    std::uint32_t crc = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < size; ++i) crc = (crc >> 8) ^ table[(crc ^ data[i]) & 0xFF];
    return ~crc;
}

inline std::uint32_t Big32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) << 24 | static_cast<std::uint32_t>(p[1]) << 16 |
           static_cast<std::uint32_t>(p[2]) << 8 | p[3];
}

// `saveBytes`: the size the game expects of the sqEX chunk.
inline State CheckBytes(const std::uint8_t* data, std::size_t size, std::uint32_t saveBytes) {
    constexpr std::uint8_t kPng[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    if (size < sizeof(kPng) || std::memcmp(data, kPng, sizeof(kPng)) != 0) return State::Broken;
    bool image = false, saves = false, sumRight = true;
    for (std::size_t at = sizeof(kPng); size - at >= 12;) {
        const std::uint32_t length = Big32(data + at);
        const std::uint8_t* type = data + at + 4;
        if (length > size - at - 12) return State::Broken;
        const bool right = Crc(type, length + std::size_t{4}) == Big32(type + 4 + length);
        if (std::memcmp(type, "sqEX", 4) == 0) {
            if (length != saveBytes) return State::Broken;
            saves = true;
            sumRight = right;
        } else if (!right) {
            return State::Broken;
        }
        if (std::memcmp(type, "IDAT", 4) == 0) image = true;
        if (std::memcmp(type, "IEND", 4) == 0) return !image || !saves ? State::Broken : sumRight ? State::Whole : State::Opens;
        at += std::size_t{12} + length;
    }
    return State::Broken;
}

// A virus scanner holds a file for a moment after it was written: `does` is tried for up to 0.3 s. False: GetLastError says why.
template <class F>
bool WhenLetGo(F does) {
    for (int tries = 0;; ++tries) {
        if (does()) return true;
        const DWORD error = GetLastError();
        if ((error != ERROR_ACCESS_DENIED && error != ERROR_SHARING_VIOLATION) || tries == 10) return false;
        Sleep(30);
    }
}

inline HANDLE Open(const std::string& file, DWORD access, DWORD share, DWORD how) {
    HANDLE h = INVALID_HANDLE_VALUE;
    WhenLetGo([&] {
        h = CreateFileA(file.c_str(), access, share, nullptr, how, FILE_ATTRIBUTE_NORMAL, nullptr);
        return h != INVALID_HANDLE_VALUE;
    });
    return h;
}

inline State Check(const std::string& file, std::uint32_t saveBytes) {
    const HANDLE h = Open(file, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, OPEN_EXISTING);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? State::Missing : State::Blocked;
    }
    LARGE_INTEGER size{};
    std::vector<std::uint8_t> data;
    bool read = GetFileSizeEx(h, &size) != 0;
    const bool sane = read && size.QuadPart <= (64 << 20);
    if (sane) {
        data.resize(static_cast<std::size_t>(size.QuadPart));
        DWORD got = 0;
        read = data.empty() || (ReadFile(h, data.data(), static_cast<DWORD>(data.size()), &got, nullptr) && got == data.size());
    }
    CloseHandle(h);
    if (!read) return State::Blocked;
    return sane ? CheckBytes(data.data(), data.size(), saveBytes) : State::Broken;
}

inline bool There(const std::string& file) { return GetFileAttributesA(file.c_str()) != INVALID_FILE_ATTRIBUTES; }

// A rename over `to`.
inline bool Move(const std::string& from, const std::string& to) {
    return WhenLetGo([&] { return MoveFileExA(from.c_str(), to.c_str(), MOVEFILE_REPLACE_EXISTING) != 0; });
}

// An empty FILE.new, made before the game writes: its writer crashes on a file it can't open and on a full disk. 0, or the
// error that says why nothing can be saved.
inline DWORD MakeNew(const std::string& file, std::uint64_t bytes) {
    const std::string fresh = file + kNew;
    // Twice: a scanner may take the new file as soon as it is closed, and the game's writer opens it next.
    for (const DWORD how : {CREATE_ALWAYS, OPEN_EXISTING}) {
        const HANDLE h = Open(fresh, GENERIC_WRITE, 0, how);
        if (h == INVALID_HANDLE_VALUE) return GetLastError();
        CloseHandle(h);
    }
    ULARGE_INTEGER room{};
    const std::string folder = file.substr(0, file.find_last_of("\\/") + 1);
    if (GetDiskFreeSpaceExA(folder.c_str(), &room, nullptr, nullptr) && room.QuadPart < bytes) return ERROR_DISK_FULL;
    return 0;
}

// FILE.new takes FILE's place. `keepOld`: the old one becomes the newest backup. Renames only: nothing is copied, so
// nothing waits for the disk, and Repair finishes one that was stopped half way. False: GetLastError says why.
inline bool TakePlace(const std::string& file, bool keepOld) {
    bool kept = false;
    if (keepOld && There(file)) {
        // The backups before the first free name move up by one. One that another program holds stays: no backup this time.
        int free = 0;
        while (free < kKept && There(file + kBackups[free])) ++free;
        while (free > 0 && Move(file + kBackups[free - 1], file + kBackups[free])) --free;
        kept = free == 0;
        if (kept && !Move(file, file + kBackups[0])) return false;
    }
    if (!Move(file + kNew, file)) {
        const DWORD error = GetLastError();
        if (kept) Move(file + kBackups[0], file);
        SetLastError(error);
        return false;
    }
    if (kept) DeleteFileA((file + kBackups[kKept]).c_str());
    return true;
}

enum class Repaired {
    Fine,
    Missing,      // no file, and no backup that opens: the caller makes one
    Blocked,      // it, or a backup that may be the newest good one, can't be read or put right now: try again
    FromBackup,   // broken: kept as FILE.broken, the newest backup that opens is in its place
    Restored,     // gone: the newest backup that opens is in its place
    NothingLeft   // broken: kept as FILE.broken, and no backup opens
};

// Before the game opens FILE.
inline Repaired Repair(const std::string& file, std::uint32_t saveBytes) {
    const std::string fresh = file + kNew;
    const State found = Check(file, saveBytes);
    if (found == State::Whole || found == State::Opens) return Repaired::Fine;
    if (found == State::Blocked) return Repaired::Blocked;
    const bool gone = found == State::Missing;

    const State stopped = Check(fresh, saveBytes);  // whole: the newest save, stopped between TakePlace's two renames
    if (stopped == State::Blocked) return Repaired::Blocked;
    bool ready = stopped == State::Whole;
    if (ready && gone) return Move(fresh, file) ? Repaired::Fine : Repaired::Blocked;
    // The backup is copied before the broken file is moved away: stopped anywhere, the next start finds one of them.
    for (const State wanted : {State::Whole, State::Opens}) {
        for (const char* backup : kBackups) {
            if (ready) break;
            const State state = Check(file + backup, saveBytes);
            if (state == State::Blocked) return Repaired::Blocked;  // newer than the ones after it
            if (state != wanted) continue;
            if (!CopyFileA((file + backup).c_str(), fresh.c_str(), FALSE)) return Repaired::Blocked;
            ready = true;
        }
    }
    if (!gone && !Move(file, file + kBroken)) return Repaired::Blocked;
    if (!ready) return gone ? Repaired::Missing : Repaired::NothingLeft;
    if (!Move(fresh, file)) return Repaired::Blocked;
    return gone ? Repaired::Restored : Repaired::FromBackup;
}

}  // namespace kh2coop::save_backup
