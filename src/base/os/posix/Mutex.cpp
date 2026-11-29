#include "base/os/Mutex.h"

#include <cerrno>
#include <new>
#include <pthread.h>
#if defined(__linux__)
 #include <linux/futex.h>
 #include <sys/syscall.h>
 #include <unistd.h>
#endif

namespace base::os
{
namespace
{
static_assert(sizeof(pthread_mutex_t) <= 64, "PiMutex storage too small");

static_assert(alignof(pthread_mutex_t) <= 8, "PiMutex storage under-aligned");

// The storage is alignas(8) (Mutex.h); the void* step tells the compiler so (-Wcast-align on ARM).
pthread_mutex_t* native(unsigned char* s) noexcept
{
    return std::launder(static_cast<pthread_mutex_t*>(static_cast<void*>(s)));
}

// FUTEX_UNLOCK_PI on a word nobody owns: EPERM where PI futexes work, ENOSYS where they do not (an old kernel or a
// user-mode emulator that does not forward the operation).
bool probe() noexcept
{
#if defined(__linux__)
    int word = 0;
    const long r = ::syscall(SYS_futex, &word, FUTEX_UNLOCK_PI, 0, nullptr, nullptr, 0);
    return ! (r != 0 && errno == ENOSYS);
#else
    return true;
#endif
}
} // namespace

bool PiMutex::inheritanceAvailable() noexcept
{
    static const bool available = probe();
    return available;
}

PiMutex::PiMutex() noexcept
{
    auto* m = new (storage_) pthread_mutex_t;
    pthread_mutexattr_t attr;
    pthread_mutexattr_init(&attr);
    if (inheritanceAvailable())
        pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT);
    if (pthread_mutex_init(m, &attr) != 0)
        pthread_mutex_init(m, nullptr); // a plain mutex rather than none
    pthread_mutexattr_destroy(&attr);
}

PiMutex::~PiMutex() { pthread_mutex_destroy(native(storage_)); }
void PiMutex::lock() noexcept { pthread_mutex_lock(native(storage_)); }
bool PiMutex::try_lock() noexcept { return pthread_mutex_trylock(native(storage_)) == 0; }
void PiMutex::unlock() noexcept { pthread_mutex_unlock(native(storage_)); }
} // namespace base::os
