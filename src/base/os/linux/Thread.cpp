#include "base/os/Thread.h"

#include "base/os/Memory.h"

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <pthread.h>
#include <sched.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace base::os
{
struct Thread::Impl
{
    pthread_t handle {};
    std::uint64_t tid = 0;
    ThreadSpec spec;
    std::function<void()> body;
    std::function<void(const Applied&)> onApplied;
    // The new thread publishes its tid here before running the body (id() may be called right after start()).
    std::atomic<std::uint64_t> publishedTid {0};
};

namespace
{
void* entry(void* arg)
{
    auto* impl = static_cast<Thread::Impl*>(arg);
    impl->publishedTid.store(currentThreadId(), std::memory_order_release);
    const Applied applied = applyToCurrentThread(impl->spec);
    if (impl->onApplied)
        impl->onApplied(applied);
    impl->body();
    return nullptr;
}

int coresOnline() noexcept
{
    const long n = ::sysconf(_SC_NPROCESSORS_ONLN);
    return n < 1 ? 1 : (n > 64 ? 64 : static_cast<int>(n));
}

bool setAffinity(std::uint64_t cores) noexcept
{
    cpu_set_t set;
    CPU_ZERO(&set);
    for (int c = 0; c < 64; ++c)
        if ((cores >> c & 1u) != 0)
            CPU_SET(c, &set);
    return ::sched_setaffinity(0, sizeof set, &set) == 0; // 0 = the calling thread
}
} // namespace

Result<Thread> Thread::start(ThreadSpec spec, std::function<void()> body, std::function<void(const Applied&)> onApplied)
{
    auto* impl = new Impl;
    impl->spec = std::move(spec);
    impl->body = std::move(body);
    impl->onApplied = std::move(onApplied);

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    std::size_t stack = impl->spec.stackBytes < 64 * 1024 ? 64 * 1024 : impl->spec.stackBytes;
    pthread_attr_setstacksize(&attr, stack);
    const int rc = ::pthread_create(&impl->handle, &attr, &entry, impl);
    pthread_attr_destroy(&attr);
    if (rc != 0)
    {
        const std::string name = impl->spec.name;
        delete impl;
        return Result<Thread>::failure("Could not start a thread", name + ": " + std::strerror(rc));
    }
    Thread t;
    t.impl_ = impl;
    return t;
}

Thread::~Thread() { join(); }

Thread::Thread(Thread&& o) noexcept : impl_(o.impl_) { o.impl_ = nullptr; }

Thread& Thread::operator= (Thread&& o) noexcept
{
    if (this != &o)
    {
        join();
        impl_ = o.impl_;
        o.impl_ = nullptr;
    }
    return *this;
}

void Thread::join() noexcept
{
    if (impl_ == nullptr)
        return;
    ::pthread_join(impl_->handle, nullptr);
    delete impl_;
    impl_ = nullptr;
}

std::uint64_t Thread::id() const noexcept
{
    if (impl_ == nullptr)
        return 0;
    // Spin briefly until the new thread has published its id (it does so first thing).
    for (;;)
    {
        if (const auto tid = impl_->publishedTid.load(std::memory_order_acquire); tid != 0)
            return tid;
        ::sched_yield();
    }
}

void setCurrentThreadName(const char* name) noexcept
{
    char buf[16] {};
    std::strncpy(buf, name, sizeof buf - 1);
    ::prctl(PR_SET_NAME, buf, 0, 0, 0);
}

std::uint64_t currentThreadId() noexcept { return static_cast<std::uint64_t>(::syscall(SYS_gettid)); }

bool widenCurrentAffinity() noexcept
{
    const int n = coresOnline();
    return setAffinity(n >= 64 ? ~0ull : (1ull << n) - 1);
}

namespace
{
// CAP_SYS_NICE in the effective set (/proc/self/status "CapEff:"): root in a container usually lacks it.
bool hasSysNice() noexcept
{
    std::FILE* f = std::fopen("/proc/self/status", "r");
    if (f == nullptr)
        return false;
    char line[256];
    unsigned long long caps = 0;
    while (std::fgets(line, sizeof line, f) != nullptr)
        if (std::strncmp(line, "CapEff:", 7) == 0)
        {
            caps = std::strtoull(line + 7, nullptr, 16);
            break;
        }
    std::fclose(f);
    constexpr int kCapSysNice = 23;
    return (caps >> kCapSysNice & 1u) != 0;
}

int computeRealtimeLimit() noexcept
{
    int limit = 0;
    if (hasSysNice())
        limit = 98;
    else
    {
        rlimit rl {};
        if (::getrlimit(RLIMIT_RTPRIO, &rl) == 0)
            limit = rl.rlim_cur == RLIM_INFINITY ? 98 : static_cast<int>(rl.rlim_cur > 98 ? 98 : rl.rlim_cur);
    }
    if (limit <= 0)
        return 0;
    // Rights can still be refused (a cgroup without real-time runtime): try FIFO 1 on this thread and put it back.
    const int policy = ::sched_getscheduler(0);
    sched_param previous {};
    ::sched_getparam(0, &previous);
    sched_param probe {};
    probe.sched_priority = 1;
    if (::sched_setscheduler(0, SCHED_FIFO, &probe) != 0)
        return 0;
    ::sched_setscheduler(0, policy, &previous);
    return limit;
}

std::atomic<RealtimeBroker> gBroker {nullptr};
std::atomic<void*> gBrokerContext {nullptr};
std::atomic<int> gBrokerMax {0};

int ownRealtimeLimit() noexcept
{
    static const int limit = computeRealtimeLimit();
    return limit;
}
} // namespace

void setRealtimeBroker(RealtimeBroker broker, void* context, int maxPriority) noexcept
{
    gBrokerContext.store(context);
    gBrokerMax.store(broker != nullptr ? (maxPriority > 98 ? 98 : maxPriority) : 0);
    gBroker.store(broker);
}

bool realtimeByOwnRights() noexcept { return ownRealtimeLimit() > 0; }

// Highest FIFO priority this process can really use: its own rights, else the broker's.
int realtimePriorityLimit() noexcept
{
    const int own = ownRealtimeLimit();
    return own > 0 ? own : gBrokerMax.load();
}

namespace
{
// The broker's grant for this thread (no own rights).
bool brokerRealtime(int prio) noexcept
{
    const auto broker = gBroker.load();
    return broker != nullptr && broker(currentThreadId(), prio, gBrokerContext.load());
}
} // namespace

Applied applyToCurrentThread(const ThreadSpec& spec) noexcept
{
    Applied a;
    if (! spec.name.empty())
        setCurrentThreadName(spec.name.c_str());
    if (spec.cores != 0)
        a.pinned = setAffinity(spec.cores);

    if (spec.sched == SchedClass::Realtime)
    {
        const int limit = realtimePriorityLimit();
        int prio = spec.priority < 1 ? 1 : (spec.priority > 98 ? 98 : spec.priority);
        if (limit > 0 && prio > limit)
            prio = limit; // keep the role order inside a smaller granted range is the caller's job (ThreadMap)
        sched_param sp {};
        sp.sched_priority = prio;
        if (limit > 0 && ownRealtimeLimit() > 0 && ::pthread_setschedparam(::pthread_self(), SCHED_FIFO, &sp) == 0)
        {
            a.realtime = true;
            a.priority = prio;
        }
        else if (limit > 0 && ownRealtimeLimit() == 0 && brokerRealtime(prio))
        {
            a.realtime = true;
            a.priority = prio;
        }
    }
    else
    {
        const int nice = spec.priority < -20 ? -20 : (spec.priority > 19 ? 19 : spec.priority);
        // Linux: setpriority(PRIO_PROCESS, tid) sets the nice value of that one thread.
        a.niced = ::setpriority(PRIO_PROCESS, static_cast<id_t>(currentThreadId()), nice) == 0;
        a.priority = nice;
    }
    if (spec.prefaultStack)
        prefaultStack(spec.stackBytes / 2);
    return a;
}
} // namespace base::os
