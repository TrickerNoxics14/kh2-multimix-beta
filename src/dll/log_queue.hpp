// The log queue. Writing and flushing on the game's own thread lets a busy disk hold the game in NtWriteFile for tens
// of seconds, and friends lose the connection. So a line is copied into a bounded buffer under a lock held for the copy
// only, and ONE background thread writes the buffers to the file.
//
// Rules:
//  - EnqueueLine never waits for the disk: it tries the lock for about 1 ms, and a line that does not fit (or finds the
//    lock taken that long) is counted as dropped, never waited for. The writer prints 'log: N lines dropped (the disk
//    was too slow)' once, after the batch it caught up with.
//  - The file is opened in text mode by the CRT, so a line there ends in CRLF; the writer writes raw bytes, so the queue
//    ends every line with "\r\n" itself (an embedded lone '\n' becomes "\r\n").
//  - Two buffers: the active one takes lines; the writer swaps, writes the other one (the 'in flight' batch stays
//    counted until its write returns, so a writer that died mid-write has its batch rewritten by ExitDrain, never lost).
//  - Flush(ms) waits (bounded) until everything queued before the call is written. From the writer thread itself it
//    writes directly (a fault inside the writer's own write must not wait on itself).
//  - CrashBegin / CrashEnd: scoped, NOT sticky (the VEH reports faults the game survives, up to 20 of them): inside the
//    scope every line is flushed before EnqueueLine returns (until one flush times out), CrashEnd flushes and leaves.
//  - ExitDrain never waits: used when the process is ending (ExitProcess already stopped the writer).
#pragma once

#include <atomic>
#include <cstdarg>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <locale.h>
#include <memory>
#include <mutex>
#include <thread>

namespace kh2coop::log_queue {

using StampOut = std::size_t (*)(char* out, std::size_t capacity);

// Wide text (%ls: paths) is written as UTF-8: without a locale one letter outside Latin-1 fails the whole line.
inline int FormatText(char* out, std::size_t capacity, const char* format, va_list args) {
    static const _locale_t utf8 = _create_locale(LC_CTYPE, ".UTF-8");  // null (an old Wine): the plain "C" rules
    va_list copy;
    va_copy(copy, args);
    int length = _vsnprintf_s_l(out, capacity, _TRUNCATE, format, utf8, copy);
    va_end(copy);
    if (length >= 0) return length;
    va_copy(copy, args);
    length = _vscprintf_l(format, utf8, copy);  // cut: the whole length, as vsnprintf gives it
    va_end(copy);
    return length;
}

// LogLine's formatting: the stamp (taken now, at call time) and the printf text go into one line for the queue.
// A stack buffer first; a longer line is formatted again on the heap, whole (lines can exceed 5000 chars). Only if that
// allocation fails is the line cut, and then it ends in " [cut]" so a reader can tell. allowHeap = false (inside the crash
// report's scope, where the heap may be what faulted or its lock may be held by the faulting thread): a long line is cut
// with " [cut]", never allocated.
template <class Enqueue>  // enqueue(char* text, std::size_t length): it may shorten the text in place
inline void FormatAndEnqueue(StampOut stamp, Enqueue&& enqueue, const char* format, va_list args, bool allowHeap) {
    char text[2048];
    const std::size_t s = stamp(text, sizeof(text));
    const int body = FormatText(text + s, sizeof(text) - s, format, args);
    if (body < 0) {  // a value that can't be written: the line without its values
        std::snprintf(text + s, sizeof(text) - s, "%s", format);
        enqueue(text, s + std::strlen(text + s));
        return;
    }
    const std::size_t total = s + static_cast<std::size_t>(body);
    if (total < sizeof(text)) {
        enqueue(text, total);
        return;
    }
    if (char* big = allowHeap ? static_cast<char*>(std::malloc(total + 1)) : nullptr) {
        std::memcpy(big, text, s);
        FormatText(big + s, total + 1 - s, format, args);
        enqueue(big, total);
        std::free(big);
        return;
    }
    static const char kCut[] = " [cut]";
    const std::size_t keep = sizeof(text) - 1 - (sizeof(kCut) - 1);
    std::memcpy(text + keep, kCut, sizeof(kCut) - 1);
    enqueue(text, keep + sizeof(kCut) - 1);
}

using Sink = std::function<bool(const char*, std::size_t)>;       // writes all bytes; false = the write failed
using StampFn = std::size_t (*)(char* out, std::size_t capacity);  // "HH:MM:SS.mmm " for the writer's own notices

class LogQueue {
public:
    LogQueue(std::size_t capacityPerBuffer, Sink sink, StampFn stamp, bool async, unsigned slowMs)
        : capacity_(capacityPerBuffer), sink_(std::move(sink)), stamp_(stamp), async_(async), slowMs_(slowMs) {
        if (async_) {
            buffer_[0].reset(new char[capacity_]);
            buffer_[1].reset(new char[capacity_]);
        }
    }
    ~LogQueue() { Stop(true); }
    LogQueue(const LogQueue&) = delete;
    LogQueue& operator=(const LogQueue&) = delete;

    // Starts the writer. False (and the queue then works synchronously) when the thread could not be made.
    bool Start() {
        if (!async_ || started_) return async_;
        try {
            stop_ = false;
            writer_ = std::thread([this] { WriterLoop(); });
            started_ = true;
        } catch (...) {
            async_ = false;  // reported by the caller from the false result
            return false;
        }
        return true;
    }

    // Drains what is queued, then ends the writer. join = false when called where joining could deadlock (DllMain).
    void Stop(bool join) {
        if (!started_) return;
        Flush(5000);
        {
            std::lock_guard<std::mutex> g(m_);
            stop_ = true;
        }
        wake_.notify_all();
        if (join && writer_.joinable()) writer_.join();
        else if (writer_.joinable()) writer_.detach();
        started_ = false;
    }
    void Stop() { Stop(true); }

    // One line of text without its end of line. True = queued (or written), false = dropped and counted.
    bool EnqueueLine(const char* line, std::size_t length) {
        const std::size_t need = Translated(line, length, nullptr);
        if (!async_ || !started_) {  // the old behaviour: written on the caller's thread
            std::lock_guard<std::mutex> g(syncLock_);
            std::unique_ptr<char[]> temp(new char[need]);
            Translated(line, length, temp.get());
            return sink_(temp.get(), need);
        }
        if (need > capacity_) { ++dropped_; return false; }
        if (!TryLockShort()) { ++dropped_; return false; }
        if (activeLength_ + need > capacity_) {
            m_.unlock();
            ++dropped_;
            wake_.notify_one();
            return false;
        }
        Translated(line, length, buffer_[active_].get() + activeLength_);
        activeLength_ += need;
        totalQueued_ += need;
        m_.unlock();
        wake_.notify_one();
        if (crash_.load() > 0 && !OnWriterThread()) {
            crashLogged_ = true;
            if (!crashGaveUp_.load() && !Flush(1000)) crashGaveUp_ = true;
        }
        return true;
    }

    // Waits until every byte queued before this call is written, at most timeoutMs. False on timeout.
    bool Flush(unsigned timeoutMs) {
        if (!async_ || !started_) return true;
        if (OnWriterThread()) {
            DirectDrain(50);
            return true;
        }
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
        std::unique_lock<std::mutex> lock(m_, std::defer_lock);
        while (!lock.try_lock()) {
            if (std::chrono::steady_clock::now() >= deadline) return false;
            std::this_thread::yield();
        }
        const std::uint64_t target = totalQueued_;
        wake_.notify_one();
        return done_.wait_until(lock, deadline, [&] { return totalWritten_ >= target; });
    }

    void CrashBegin() { ++crash_; }
    bool InCrash() const { return crash_.load() > 0; }
    void CrashEnd() {
        // A reported fault the game survives and that logged nothing (a repeat past the cap) must not wait for the disk.
        if (crashLogged_.load() && !crashGaveUp_.load()) Flush(3000);
        if (--crash_ <= 0) { crash_ = 0; crashGaveUp_ = false; crashLogged_ = false; }
    }

    // The process is ending: write the batch in flight (a dead writer may not have finished it), then the active buffer.
    // Never waits longer than a short try for the lock.
    void ExitDrain() {
        if (!async_ || !started_) return;
        DirectDrain(50);
    }

    unsigned long long Dropped() const { return dropped_.load(); }
    unsigned long long WriteFailures() const { return writeFailures_.load(); }

private:
    static std::size_t Translated(const char* line, std::size_t length, char* out) {
        std::size_t n = 0;
        for (std::size_t i = 0; i < length; ++i) {
            if (line[i] == '\n' && (i == 0 || line[i - 1] != '\r')) { if (out) out[n] = '\r'; ++n; }
            if (out) out[n] = line[i];
            ++n;
        }
        if (out) { out[n] = '\r'; out[n + 1] = '\n'; }
        return n + 2;
    }

    static std::size_t ThisThreadKey() { return std::hash<std::thread::id>{}(std::this_thread::get_id()); }
    bool OnWriterThread() const { return writerKey_.load() == ThisThreadKey(); }

    // The lock for about 1 ms, then give up (a thread frozen inside the lock must not freeze its callers).
    bool TryLockShort() {
        if (m_.try_lock()) return true;
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(1);
        do {
            std::this_thread::yield();
            if (m_.try_lock()) return true;
        } while (std::chrono::steady_clock::now() < until);
        return false;
    }

    void DirectDrain(unsigned lockMs) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(lockMs);
        while (!m_.try_lock()) {
            if (std::chrono::steady_clock::now() >= until) return;
            std::this_thread::yield();
        }
        if (inflightLength_) sink_(buffer_[1 - active_].get(), inflightLength_);
        if (activeLength_) sink_(buffer_[active_].get(), activeLength_);
        totalWritten_ = totalQueued_;
        inflightLength_ = 0;
        activeLength_ = 0;
        m_.unlock();
        done_.notify_all();
    }

    void WriteNotice(const char* text, unsigned long long number, unsigned long long second = 0) {
        char line[200];
        std::size_t n = stamp_ ? stamp_(line, sizeof(line)) : 0;
        n += static_cast<std::size_t>(std::snprintf(line + n, sizeof(line) - n, text, number, second));
        if (n >= sizeof(line) - 2) n = sizeof(line) - 3;
        line[n] = '\r'; line[n + 1] = '\n';
        sink_(line, n + 2);
    }

    void WriterLoop() {
        writerKey_ = ThisThreadKey();
        std::chrono::steady_clock::time_point lastSlowNotice{};
        bool haveSlowNotice = false;
        for (;;) {
            std::unique_lock<std::mutex> lock(m_);
            wake_.wait_for(lock, std::chrono::milliseconds(50),
                           [&] { return stop_ || activeLength_ > 0 || inflightLength_ > 0 || dropped_.load() > 0; });
            if (stop_ && activeLength_ == 0 && inflightLength_ == 0 && dropped_.load() == 0) break;
            if (inflightLength_ == 0 && activeLength_ > 0) {
                inflightLength_ = activeLength_;
                activeLength_ = 0;
                active_ = 1 - active_;
                ++inflightId_;
            }
            const char* data = buffer_[1 - active_].get();
            const std::size_t length = inflightLength_;
            const std::uint64_t myBatch = inflightId_;
            const unsigned long long drops = dropped_.exchange(0);
            lock.unlock();

            const auto began = std::chrono::steady_clock::now();
            if (length && !sink_(data, length)) ++writeFailures_;
            const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
            if (drops) WriteNotice("log: %llu lines dropped (the disk was too slow)", drops);
            if (length && took >= static_cast<long long>(slowMs_) &&
                (!haveSlowNotice || std::chrono::steady_clock::now() - lastSlowNotice > std::chrono::seconds(10))) {
                WriteNotice("log: the disk took %llu ms for %llu bytes (the game thread was not held up)",
                            static_cast<unsigned long long>(took), length);
                lastSlowNotice = std::chrono::steady_clock::now();
                haveSlowNotice = true;
            }

            lock.lock();
            // A direct drain from another thread may have cleared the batch already; only count what is still ours.
            if (inflightLength_ == length && inflightId_ == myBatch) {
                totalWritten_ += length;
                inflightLength_ = 0;
            }
            lock.unlock();
            done_.notify_all();
        }
        writerKey_ = 0;
    }

    std::size_t capacity_;
    Sink sink_;
    StampFn stamp_;
    bool async_;
    unsigned slowMs_;
    bool started_ = false;
    bool stop_ = false;

    std::mutex m_;
    std::condition_variable wake_, done_;
    std::unique_ptr<char[]> buffer_[2];
    int active_ = 0;
    std::size_t activeLength_ = 0, inflightLength_ = 0;
    std::uint64_t inflightId_ = 0;
    std::uint64_t totalQueued_ = 0, totalWritten_ = 0;
    std::atomic<unsigned long long> dropped_{0}, writeFailures_{0};
    std::atomic<std::size_t> writerKey_{0};
    std::atomic<int> crash_{0};
    std::atomic<bool> crashGaveUp_{false}, crashLogged_{false};
    std::mutex syncLock_;
    std::thread writer_;
};

}  // namespace kh2coop::log_queue
