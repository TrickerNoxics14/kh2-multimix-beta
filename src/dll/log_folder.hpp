// The folder of kh2coop_<pid>.log files: which to keep, which is the last run's, and whether that run ended in a crash.
#pragma once

#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

namespace kh2coop::log_folder {

inline bool IsLogName(const wchar_t* name) {
    if (_wcsnicmp(name, L"kh2coop_", 8) != 0) return false;
    const wchar_t* at = name + 8;
    while (*at >= L'0' && *at <= L'9') ++at;
    return at != name + 8 && _wcsicmp(at, L".log") == 0;
}

// The log files in `folder`, newest first. Nothing else is ever listed, so nothing else can be deleted.
inline std::vector<std::wstring> List(const std::wstring& folder) {
    std::vector<std::pair<ULONGLONG, std::wstring>> found;
    WIN32_FIND_DATAW file;
    const HANDLE search = FindFirstFileW((folder + L"\\kh2coop_*.log").c_str(), &file);
    if (search == INVALID_HANDLE_VALUE) return {};
    do {
        if ((file.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || !IsLogName(file.cFileName)) continue;
        found.emplace_back(static_cast<ULONGLONG>(file.ftLastWriteTime.dwHighDateTime) << 32 | file.ftLastWriteTime.dwLowDateTime,
                           file.cFileName);
    } while (FindNextFileW(search, &file));
    FindClose(search);
    std::sort(found.rbegin(), found.rend());
    std::vector<std::wstring> names;
    for (auto& f : found) names.push_back(std::move(f.second));
    return names;
}

// A running game's log can't be deleted (it is open), so a second game never takes the first one's.
inline void KeepNewest(const std::wstring& folder, std::size_t keep) {
    const auto names = List(folder);
    for (std::size_t k = keep; k < names.size(); ++k) DeleteFileW((folder + L"\\" + names[k]).c_str());
}

// A log ended in a crash: a crash or abort report with nothing after it but the seconds Windows takes to end the game.
// Not when the game was closing (its window's close, a Windows shutdown, the process's own end) or went on: the reports
// also cover faults it survives. A game ended by the Task Manager or by a fault no handler sees just stops: no crash.
inline bool EndedInCrash(std::string_view log) {
    const auto apart = [](int a, int b) {
        const int d = std::abs(a - b);
        return (std::min)(d, 24 * 3600 - d);
    };
    int now = -1, crash = -1, closing = -1;
    while (!log.empty()) {
        const std::string_view line = log.substr(0, log.find('\n'));
        log.remove_prefix((std::min)(line.size() + 1, log.size()));
        const auto has = [&](const char* text) { return line.find(text) != line.npos; };
        int h, m, s;
        char stamp[9] = {};
        line.copy(stamp, 8);
        if (sscanf_s(stamp, "%2d:%2d:%2d", &h, &m, &s) != 3) continue;
        now = h * 3600 + m * 60 + s;
        if (has("CRASH (first-chance)") || has(" ABORT: ") || has("in our own code; our search")) crash = now;
        if (has(" exit: the process is ending")) return false;
        if (has(" exit: the game's window got ") && !has("WM_QUERYENDSESSION") && !has("called off")) closing = now;
    }
    return crash >= 0 && apart(now, crash) <= 5 && !(closing >= 0 && apart(closing, crash) <= 30);
}

// The name of the last run's log when that run crashed, else empty. Call it before this run's own log is made. A log that
// is still open belongs to a game that runs beside this one.
inline std::wstring LastCrash(const std::wstring& folder) {
    const auto names = List(folder);
    if (names.empty()) return {};
    const HANDLE file = CreateFileW((folder + L"\\" + names[0]).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (file == INVALID_HANDLE_VALUE) return {};
    std::string tail(256 * 1024, 0);  // a run writes at most 20 reports of a few KB each
    LARGE_INTEGER size{};
    GetFileSizeEx(file, &size);
    size.QuadPart = (std::max)(size.QuadPart - static_cast<LONGLONG>(tail.size()), 0LL);
    SetFilePointerEx(file, size, nullptr, FILE_BEGIN);
    DWORD read = 0;
    if (!ReadFile(file, tail.data(), static_cast<DWORD>(tail.size()), &read, nullptr)) read = 0;
    CloseHandle(file);
    return EndedInCrash({tail.data(), read}) ? names[0] : std::wstring();
}

}  // namespace kh2coop::log_folder
