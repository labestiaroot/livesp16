// A mutex with priority inheritance, for a lock a real-time thread shares with a normal one: while a FIFO thread
// waits for it, the holder runs at the waiter's priority. Where the kernel lacks PI futexes (some emulators) it is a
// plain mutex; inheritanceAvailable() says which. Lockable, so std::lock_guard works. No condition variable may wait
// on it. (Ported from v1 core/util/PiMutex.)
#pragma once

#include <cstdint>

namespace base::os
{
class PiMutex
{
public:
    PiMutex() noexcept;
    ~PiMutex();
    PiMutex(const PiMutex&) = delete;
    PiMutex& operator= (const PiMutex&) = delete;

    void lock() noexcept;
    bool try_lock() noexcept;
    void unlock() noexcept;

    static bool inheritanceAvailable() noexcept;

private:
    // Storage for the native mutex (pthread_mutex_t is ≤ 40 bytes on every Linux ABI we build for).
    alignas(8) unsigned char storage_[64];
};
} // namespace base::os
