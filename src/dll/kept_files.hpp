// The player's kept files (level, gear, munny) are written by a thread of their own. Writing and _commit on the game's
// thread, up to every 2 s in a fight (the EXP changes with every kill), would stutter on a slow disk and hang the game on a
// disk that hangs.
//
// Rules:
//  - Put never waits for the disk. Only the newest data of a file is written; files go out in the order they were put.
//  - A write that fails is tried again every kRetryMs until it works or newer data replaces it; told once a file.
//  - Settle waits until everything put before has been tried once: called before any kept file is read or renamed.
//  - ExitDrain (the process is ending, its other threads are gone) writes what is left, without waiting for a lock.
#pragma once

#include <windows.h>

#include <algorithm>
#include <cstddef>
#include <string>
#include <utility>
#include <vector>

namespace kh2coop::kept_files {

// Whole or not at all: renamed over the old file only when it is on the disk.
inline bool WriteWhole(const std::string& path, const std::vector<unsigned char>& data, const char* ending = ".tmp") {
    const std::string tmp = path + ending;
    const HANDLE f = CreateFileA(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    const bool wrote = WriteFile(f, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) &&
                       written == data.size() && FlushFileBuffers(f);
    return CloseHandle(f) && wrote && MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
}

class Writer {
public:
    using WriteFn = bool (*)(const std::string& path, const std::vector<unsigned char>& data, const char* ending);
    using FailFn = void (*)(const char* path);
    static constexpr DWORD kRetryMs = 2000;

    explicit Writer(FailFn failed, WriteFn write = &WriteWhole) : failed_(failed), write_(write) {}
    Writer(const Writer&) = delete;
    Writer& operator=(const Writer&) = delete;

    // False when there is no thread to hand it to: written here instead, and that failed.
    bool Put(const char* path, const void* data, std::size_t size) {
        const auto* bytes = static_cast<const unsigned char*>(data);
        std::vector<unsigned char> copy(bytes, bytes + size);
        AcquireSRWLockExclusive(&lock_);
        if (!thread_)
            thread_ = CreateThread(nullptr, 256 * 1024, &Writer::Run, this, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
        if (!thread_) {
            ReleaseSRWLockExclusive(&lock_);
            return write_(path, copy, ".tmp");
        }
        const auto same = std::find_if(files_.begin(), files_.end(), [&](const File& f) { return f.path == path; });
        if (same != files_.end()) {
            same->data = std::move(copy);
            same->put = ++puts_;
        } else {
            files_.push_back({path, std::move(copy), ++puts_, 0, 0, false});
        }
        ReleaseSRWLockExclusive(&lock_);
        WakeAllConditionVariable(&work_);
        return true;
    }

    void Settle() {
        AcquireSRWLockExclusive(&lock_);
        const unsigned long long upTo = puts_;
        while (std::any_of(files_.begin(), files_.end(), [&](const File& f) { return f.put <= upTo && f.tried != f.put; }))
            SleepConditionVariableSRW(&tried_, &lock_, INFINITE, 0);
        ReleaseSRWLockExclusive(&lock_);
    }

    void ExitDrain() {
        if (!TryAcquireSRWLockExclusive(&lock_)) return;  // held by a thread that is gone
        // Another ending: the writer may have been stopped with the .tmp still open.
        for (const File& f : files_) write_(f.path, f.data, ".end");
        files_.clear();
        ReleaseSRWLockExclusive(&lock_);
    }

private:
    struct File {
        std::string path;
        std::vector<unsigned char> data;
        unsigned long long put, tried;  // the number of its newest Put, and of the one tried last
        ULONGLONG again;                // a failed one: not before this time
        bool told;
    };

    static DWORD WINAPI Run(void* self) {
        static_cast<Writer*>(self)->Loop();
        return 0;
    }

    void Loop() {
        AcquireSRWLockExclusive(&lock_);
        for (;;) {
            const ULONGLONG now = GetTickCount64();
            const auto next = std::find_if(files_.begin(), files_.end(),
                                           [&](const File& f) { return f.tried != f.put || now >= f.again; });
            if (next == files_.end()) {
                SleepConditionVariableSRW(&work_, &lock_, files_.empty() ? INFINITE : kRetryMs / 4, 0);
                continue;
            }
            const std::string path = next->path;
            const std::vector<unsigned char> data = next->data;
            const unsigned long long put = next->put;
            ReleaseSRWLockExclusive(&lock_);
            const bool ok = write_(path, data, ".tmp");
            AcquireSRWLockExclusive(&lock_);
            const auto at = std::find_if(files_.begin(), files_.end(), [&](const File& f) { return f.path == path; });
            bool tell = false;
            if (at != files_.end()) {
                if (ok && at->put == put) {
                    files_.erase(at);
                } else {
                    at->tried = put;
                    at->again = GetTickCount64() + kRetryMs;
                    tell = !ok && !at->told;
                    at->told = !ok;
                }
            }
            WakeAllConditionVariable(&tried_);
            if (!tell || !failed_) continue;
            ReleaseSRWLockExclusive(&lock_);
            failed_(path.c_str());
            AcquireSRWLockExclusive(&lock_);
        }
    }

    FailFn failed_;
    WriteFn write_;
    SRWLOCK lock_ = SRWLOCK_INIT;
    CONDITION_VARIABLE work_ = CONDITION_VARIABLE_INIT, tried_ = CONDITION_VARIABLE_INIT;
    HANDLE thread_ = nullptr;
    std::vector<File> files_;
    unsigned long long puts_ = 0;
};

}  // namespace kh2coop::kept_files
