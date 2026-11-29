// base/os real-time broker (the desktop's rtkit hook): used only when the process has no real-time rights of its own;
// the limit then is the broker's, and a real-time thread start asks it with the thread's id. The checks run in a fresh
// copy of this test program whose RLIMIT_RTPRIO is 0 (the process's own rights are computed once per process);
// skipped when the process has CAP_SYS_NICE.
#include <catch_amalgamated.hpp>

#include "base/os/Process.h"
#include "base/os/Thread.h"

#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>

#include <atomic>
#include <cstdlib>

namespace
{
constexpr const char* kName = "without rights of its own the process uses the real-time broker";
std::atomic<std::uint64_t> askedTid {0};
std::atomic<int> askedPrio {0};

bool fakeBroker(std::uint64_t tid, int prio, void* context)
{
    askedTid = tid;
    askedPrio = prio;
    return context != nullptr;
}
} // namespace

TEST_CASE(kName, "[base_os]")
{
    if (std::getenv("LIVESP16_BROKER_CHILD") == nullptr)
    {
        const auto exe = base::os::executablePath();
        const pid_t child = ::fork();
        REQUIRE(child >= 0);
        if (child == 0)
        {
            rlimit rl {0, 0};
            ::setrlimit(RLIMIT_RTPRIO, &rl);
            ::setenv("LIVESP16_BROKER_CHILD", "1", 1);
            // Under qemu-user (scripts/armel-check.sh) the test binary is not runnable by itself: exec it through qemu.
            if (const char* qemu = std::getenv("LIVESP16_QEMU"); qemu != nullptr && *qemu != '\0')
            {
                const char* sysroot = std::getenv("LIVESP16_QEMU_SYSROOT");
                ::execl(qemu, qemu, "-L", sysroot != nullptr ? sysroot : "/", exe.c_str(), kName,
                        static_cast<char*>(nullptr));
            }
            ::execl(exe.c_str(), exe.c_str(), kName, static_cast<char*>(nullptr));
            ::_exit(127);
        }
        int status = 0;
        ::waitpid(child, &status, 0);
        REQUIRE(WIFEXITED(status));
        if (WEXITSTATUS(status) == 77)
            SKIP("CAP_SYS_NICE: real-time rights of its own");
        CHECK(WEXITSTATUS(status) == 0);
        return;
    }
    // The child: no rights of its own.
    if (base::os::realtimeByOwnRights())
        std::_Exit(77);
    CHECK(base::os::realtimePriorityLimit() == 0);
    static int context = 1;
    base::os::setRealtimeBroker(&fakeBroker, &context, 20);
    CHECK(base::os::realtimePriorityLimit() == 20);
    base::os::ThreadSpec spec;
    spec.name = "rt-test";
    spec.sched = base::os::SchedClass::Realtime;
    spec.priority = 30;
    base::os::Applied applied {};
    std::atomic<std::uint64_t> tid {0};
    auto t = base::os::Thread::start(spec, [&] { tid = base::os::currentThreadId(); },
                                     [&](const base::os::Applied& a) { applied = a; });
    REQUIRE(t.ok());
    t.value().join();
    CHECK(applied.realtime);
    CHECK(applied.priority == 20); // fitted to the broker's range
    CHECK(askedPrio.load() == 20);
    CHECK(askedTid.load() == tid.load());
    CHECK(tid.load() != 0);
    base::os::setRealtimeBroker(nullptr, nullptr, 0);
    CHECK(base::os::realtimePriorityLimit() == 0);
}
