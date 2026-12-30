// A default in kh2coop_player.ini that changed since: a file an earlier version wrote still names the old one, and updates
// leave the file alone, so the new default would reach new players only. Used by kh2coop.cpp; no game (tools/test_old_default_rules.cpp).
#pragma once

#include <windows.h>

#include <cwchar>

namespace kh2coop::old_default {

enum class Result { DoneBefore, Marked, Replaced };

// Turns `key` from `was` into `now` once. `markKey`=`mark` then says the file is done: the same value the player picks after that
// stays. New files are written with the mark in them (kOwnIniDefaults).
inline Result ReplaceOnce(const wchar_t* file, const wchar_t* key, const wchar_t* was, const wchar_t* now, const wchar_t* markKey, const wchar_t* mark) {
    wchar_t value[8] = {};
    if (GetPrivateProfileStringW(L"player", markKey, L"", value, 8, file) > 0) return Result::DoneBefore;
    const bool old = GetPrivateProfileStringW(L"player", key, L"", value, 8, file) > 0 && std::wcscmp(value, was) == 0;
    if (old) WritePrivateProfileStringW(L"player", key, now, file);
    WritePrivateProfileStringW(L"player", markKey, mark, file);
    return old ? Result::Replaced : Result::Marked;
}

}  // namespace kh2coop::old_default
