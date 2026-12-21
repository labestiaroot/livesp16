// PR-COV-1 Pass 2 QA (Partition 3): bounds, timeout clamping, and map-filter tests for base/os/
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "base/os/Memory.h"
#include "base/os/Poller.h"
#include "base/os/Process.h"
#include "base/os/Time.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <atomic>
#include <cerrno>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <limits>
#include <span>
#include <string>

#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>

namespace
{
using ClockNanosleepFn = int (*)(clockid_t, int, const timespec*, timespec*);

thread_local bool gCaptureClockNanosleep = false;
thread_local int gCapturedCallCount = 0;
thread_local clockid_t gCapturedClockId = 0;
thread_local int gCapturedFlags = 0;
thread_local timespec gCapturedRequest{};

std::atomic<ClockNanosleepFn> gRealClockNanosleep{nullptr};

ClockNanosleepFn resolveRealClockNanosleep() noexcept
{
    ClockNanosleepFn fn = gRealClockNanosleep.load(std::memory_order_acquire);
    if (fn != nullptr)
        return fn;
    void* sym = ::dlsym(RTLD_NEXT, "clock_nanosleep");
    if (sym == nullptr)
        return nullptr;
    std::memcpy(&fn, &sym, sizeof fn);
    gRealClockNanosleep.store(fn, std::memory_order_release);
    return fn;
}

struct ClockNanosleepCapture
{
    ClockNanosleepCapture() noexcept
    {
        gCapturedCallCount = 0;
        gCapturedClockId = 0;
        gCapturedFlags = 0;
        gCapturedRequest = {};
        gCaptureClockNanosleep = true;
    }

    ~ClockNanosleepCapture() noexcept { gCaptureClockNanosleep = false; }

    ClockNanosleepCapture(const ClockNanosleepCapture&) = delete;
    ClockNanosleepCapture& operator=(const ClockNanosleepCapture&) = delete;
};

struct PipeGuard
{
    int fds[2]{-1, -1};

    bool open() noexcept { return ::pipe2(fds, O_NONBLOCK | O_CLOEXEC) == 0; }

    ~PipeGuard() noexcept
    {
        if (fds[0] >= 0)
            ::close(fds[0]);
        if (fds[1] >= 0)
            ::close(fds[1]);
    }

    PipeGuard() = default;
    PipeGuard(const PipeGuard&) = delete;
    PipeGuard& operator=(const PipeGuard&) = delete;
};
} // namespace

extern "C" int clock_nanosleep(clockid_t clockId, int flags, const timespec* request, timespec* remain)
{
    if (gCaptureClockNanosleep)
    {
        ++gCapturedCallCount;
        gCapturedClockId = clockId;
        gCapturedFlags = flags;
        if (request != nullptr)
            gCapturedRequest = *request;
        return 0;
    }
    const ClockNanosleepFn realFn = resolveRealClockNanosleep();
    if (realFn == nullptr)
        return ENOSYS;
    return realFn(clockId, flags, request, remain);
}

TEST_CASE("cov1.base_os: Poller::wait clamps INT64_MAX and boundary timeouts on an immediate-ready pipe",
          "[base_os][cov1][poller]")
{
    constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();
    constexpr std::int64_t kMin = std::numeric_limits<std::int64_t>::min();
    constexpr std::int64_t kMaxTimeoutNs = static_cast<std::int64_t>(std::numeric_limits<int>::max()) * 1'000'000;

    PipeGuard pipe;
    REQUIRE(pipe.open());
    const char byte = 'x';
    REQUIRE(::write(pipe.fds[1], &byte, 1) == 1);

    base::os::Poller poller;
    REQUIRE(poller.valid());
    constexpr std::uint64_t kInitialTag = 0xCAFEBABEULL;
    REQUIRE(poller.add(pipe.fds[0], base::os::kReadable, kInitialTag));

    // Empty output span returns 0 immediately even for INT64_MAX timeout.
    CHECK(poller.wait(std::span<base::os::PollReady>{}, kMax) == 0);

    const std::array<std::int64_t, 8> timeouts{
        kMax, kMax - 1, kMaxTimeoutNs, kMaxTimeoutNs - 1, 1, 0, -1, kMin,
    };
    std::array<base::os::PollReady, 4> ready{};
    for (const std::int64_t timeoutNs : timeouts)
    {
        INFO("timeoutNs=" << timeoutNs);
        ready = {};
        REQUIRE(poller.wait(ready, timeoutNs) == 1);
        CHECK(ready[0].tag == kInitialTag);
        CHECK((ready[0].mask & base::os::kReadable) != 0);
    }

    // modify() updates tag cleanly, draining yields 0 on poll, remove() deletes registration.
    constexpr std::uint64_t kUpdatedTag = 0x12345678ULL;
    REQUIRE(poller.modify(pipe.fds[0], base::os::kReadable, kUpdatedTag));
    REQUIRE(poller.wait(ready, kMax) == 1);
    CHECK(ready[0].tag == kUpdatedTag);

    char drained = 0;
    REQUIRE(::read(pipe.fds[0], &drained, 1) == 1);
    CHECK(poller.wait(ready, 0) == 0);
    CHECK(poller.remove(pipe.fds[0]));
    CHECK_FALSE(poller.remove(pipe.fds[0]));
}

TEST_CASE("cov1.base_os: Child::wait handles INT64_MAX timeout without overflow on immediate-exit child",
          "[base_os][cov1][process]")
{
    constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();

    // Default-constructed child safely no-ops.
    base::os::Child empty;
    CHECK(empty.pid() <= 0);
    CHECK_FALSE(empty.wait(kMax).has_value());
    empty.kill();

    // /bin/true with INT64_MAX and near-INT64_MAX timeouts reaps cleanly with exit status 0.
    auto okMax = base::os::Child::spawn("/bin/true", {});
    REQUIRE(okMax.ok());
    const auto statusMax = okMax.value().wait(kMax);
    REQUIRE(statusMax.has_value());
    CHECK(*statusMax == 0);
    CHECK_FALSE(okMax.value().wait(0).has_value());

    auto okNearMax = base::os::Child::spawn("/bin/true", {});
    REQUIRE(okNearMax.ok());
    const auto statusNearMax = okNearMax.value().wait(kMax - 1000);
    REQUIRE(statusNearMax.has_value());
    CHECK(*statusNearMax == 0);

    // /bin/false with INT64_MAX timeout reports exit status 1 cleanly.
    auto failMax = base::os::Child::spawn("/bin/false", {});
    REQUIRE(failMax.ok());
    const auto statusFail = failMax.value().wait(kMax);
    REQUIRE(statusFail.has_value());
    CHECK(*statusFail == 1);
}

TEST_CASE("cov1.base_os: toTimespec clamps negative values to zero and large positives to valid timespec",
          "[base_os][cov1][time]")
{
    constexpr std::int64_t kNsPerSec = 1'000'000'000;
    constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();
    constexpr std::int64_t kMin = std::numeric_limits<std::int64_t>::min();
    constexpr auto kTimeMax = std::numeric_limits<decltype(timespec::tv_sec)>::max();

    const std::array<std::int64_t, 5> nonPositive{
        0, -1, -kNsPerSec, -(kNsPerSec + 1), kMin,
    };
    for (const std::int64_t ns : nonPositive)
    {
        INFO("ns=" << ns);
        ClockNanosleepCapture capture;
        base::os::sleepUntilNs(ns);
        REQUIRE(gCapturedCallCount == 1);
        CHECK(gCapturedClockId == CLOCK_MONOTONIC);
        CHECK(gCapturedFlags == TIMER_ABSTIME);
        CHECK(gCapturedRequest.tv_sec == 0);
        CHECK(gCapturedRequest.tv_nsec == 0);
        CHECK(gCapturedRequest.tv_nsec >= 0);
    }

    const std::array<std::int64_t, 6> positive{
        1, 999'999'999, kNsPerSec, kNsPerSec + 1, 4'000'000'000'123'456'789LL, kMax,
    };
    for (const std::int64_t ns : positive)
    {
        INFO("ns=" << ns);
        const std::int64_t sec = ns / kNsPerSec;
        decltype(timespec::tv_sec) expectedSec = 0;
        decltype(timespec::tv_nsec) expectedNsec = 0;
        if (sec > static_cast<std::int64_t>(kTimeMax))
        {
            expectedSec = kTimeMax;
            expectedNsec = 999'999'999;
        }
        else
        {
            expectedSec = static_cast<decltype(timespec::tv_sec)>(sec);
            expectedNsec = static_cast<decltype(timespec::tv_nsec)>(ns % kNsPerSec);
        }

        ClockNanosleepCapture capture;
        base::os::sleepUntilNs(ns);
        REQUIRE(gCapturedCallCount == 1);
        CHECK(gCapturedClockId == CLOCK_MONOTONIC);
        CHECK(gCapturedFlags == TIMER_ABSTIME);
        CHECK(gCapturedRequest.tv_sec == expectedSec);
        CHECK(gCapturedRequest.tv_nsec == expectedNsec);
        CHECK(gCapturedRequest.tv_nsec >= 0);
        CHECK(gCapturedRequest.tv_nsec < kNsPerSec);
    }

    // sleepForNs skips non-positive durations and clamps INT64_MAX without signed overflow.
    {
        ClockNanosleepCapture capture;
        base::os::sleepForNs(0);
        base::os::sleepForNs(-100);
        CHECK(gCapturedCallCount == 0);
    }
    {
        ClockNanosleepCapture capture;
        base::os::sleepForNs(kMax);
        REQUIRE(gCapturedCallCount == 1);
        CHECK(gCapturedRequest.tv_nsec >= 0);
        CHECK(gCapturedRequest.tv_nsec < kNsPerSec);
    }
}

TEST_CASE("cov1.base_os: shouldSurgicalLockMapLine filters GPU, stack, overlong (>1024B), and malformed lines",
          "[base_os][cov1][memory]")
{
    bool prevWasGuard = false;
    std::uint64_t prevEnd = 0;
    std::uint64_t startOut = 0;
    std::uint64_t sizeOut = 0;

    // Valid code mappings: tab separators, CRLF, uppercase hex, 1-byte size, and exact 32 MiB cap.
    REQUIRE(base::os::shouldSurgicalLockMapLine("00A0B000-00A0B001\tr-xp\t00000000\t08:01\t1\t/usr/bin/app\r\n",
                                                prevWasGuard, prevEnd, startOut, sizeOut));
    CHECK(startOut == 0x00A0B000ULL);
    CHECK(sizeOut == 1ULL);
    CHECK_FALSE(prevWasGuard);
    CHECK(prevEnd == 0x00A0B001ULL);

    REQUIRE(base::os::shouldSurgicalLockMapLine("10000000-12000000 r-xp 00000000 08:01 123 /usr/lib/libok.so\n",
                                                prevWasGuard, prevEnd, startOut, sizeOut));
    CHECK(sizeOut == 32ULL * 1024ULL * 1024ULL);

    // 32 MiB + 1 byte exceeds kMaxSurgicalLockBytes.
    CHECK_FALSE(base::os::shouldSurgicalLockMapLine("10000000-12000001 r-xp 00000000 08:01 123 /usr/lib/libbig.so\n",
                                                    prevWasGuard, prevEnd, startOut, sizeOut));

    // Guard page boundary: exactly 64 KiB sets prevWasGuard, 64 KiB + 1 does not.
    prevWasGuard = false;
    CHECK_FALSE(base::os::shouldSurgicalLockMapLine("40000000-40010000 ---p 00000000 00:00 0\n", prevWasGuard, prevEnd,
                                                    startOut, sizeOut));
    CHECK(prevWasGuard);
    CHECK(prevEnd == 0x40010000ULL);

    CHECK_FALSE(base::os::shouldSurgicalLockMapLine("40010000-40020001 ---p 00000000 00:00 0\n", prevWasGuard, prevEnd,
                                                    startOut, sizeOut));
    CHECK_FALSE(prevWasGuard);
    CHECK(prevEnd == 0x40020001ULL);

    // Excluded paths: galcore, libGAL, libEGL, libGLES, /dev/, [stack], [heap], [vdso], [vsyscall], anonymous.
    constexpr const char* kExcluded[] = {
        "50000000-50010000 r-xp 00000000 00:05 1 /dev/galcore\n",
        "50000000-50010000 r-xp 00000000 08:01 2 /usr/lib/galcore_dri.so\n",
        "50000000-50010000 r-xp 00000000 08:01 3 /usr/lib/libGAL-fb.so\n",
        "50000000-50010000 r-xp 00000000 08:01 4 /opt/vivante/libGAL.so\n",
        "50000000-50010000 r-xp 00000000 08:01 5 /usr/lib/libEGL-fb.so.1\n",
        "50000000-50010000 r-xp 00000000 08:01 6 /usr/lib/libGLESv2.so.2\n",
        "50000000-50010000 r-xp 00000000 00:05 7 /dev/shm/jit\n",
        "50000000-50010000 r-xp 00000000 00:00 0 [stack]\n",
        "50000000-50010000 rw-p 00000000 00:00 0 [stack]\n",
        "50000000-50010000 r-xp 00000000 00:00 0 [heap]\n",
        "50000000-50010000 r-xp 00000000 00:00 0 [vdso]\n",
        "50000000-50010000 r-xp 00000000 00:00 0 [vsyscall]\n",
        "50000000-50010000 r-xp 00000000 00:00 0   \n",
        "50000000-50010000 r-xp 00000000 00:00 0\n",
        "50000000-50010000 rw-p 00000000 08:01 8 /usr/bin/app\n",
        "50000000-50010000 r--p 00000000 08:01 8 /usr/bin/app\n",
        "50000000-50010000 r-xs 00000000 08:01 8 /usr/bin/app\n",
    };
    for (const char* line : kExcluded)
    {
        INFO("line=" << line);
        CHECK_FALSE(base::os::shouldSurgicalLockMapLine(line, prevWasGuard, prevEnd, startOut, sizeOut));
    }

    // Overlong lines (> 1024 bytes): pure parser handles full line cleanly and still rejects trailing galcore.
    const std::string overlongValid =
        "60000000-60001000 r-xp 00000000 08:01 9 /opt/" + std::string(1200, 'a') + ".so\n";
    REQUIRE(overlongValid.size() > 1024);
    REQUIRE(base::os::shouldSurgicalLockMapLine(overlongValid, prevWasGuard, prevEnd, startOut, sizeOut));
    CHECK(startOut == 0x60000000ULL);
    CHECK(sizeOut == 0x1000ULL);

    const std::string overlongGalcore =
        "60000000-60001000 r-xp 00000000 08:01 9 /opt/" + std::string(1200, 'b') + "/galcore.so\n";
    REQUIRE(overlongGalcore.size() > 1024);
    CHECK_FALSE(base::os::shouldSurgicalLockMapLine(overlongGalcore, prevWasGuard, prevEnd, startOut, sizeOut));

    // Malformed lines must return false and reset prevWasGuard to false.
    const std::string overlongBad = "not-valid-" + std::string(1200, 'z');
    const std::string malformed[] = {
        "",
        "   \r\n",
        "00400000 00401000 r-xp 00000000 08:01 1 /usr/bin/app",
        "00400000- r-xp 00000000 08:01 1 /usr/bin/app",
        "FFFFFFFFFFFFFFFF0-FFFFFFFFFFFFFFFF1 r-xp 00000000 08:01 1 /usr/bin/app",
        "00401000-00401000 r-xp 00000000 08:01 1 /usr/bin/app",
        "00402000-00401000 r-xp 00000000 08:01 1 /usr/bin/app",
        "00400000-00401000r-xp 00000000 08:01 1 /usr/bin/app",
        "00400000-00401000 r-x 00000000 08:01 1 /usr/bin/app",
        "00400000-00401000 r-xpp 00000000 08:01 1 /usr/bin/app",
        "00400000-00401000 r-xp zzzz 08:01 1 /usr/bin/app",
        "00400000-00401000 r-xp 00000000",
        "00400000-00401000 r-xp 00000000 08:01",
        "00400000-00401000 r-xp 00000000 08:01 12x /usr/bin/app",
        "00400000-00401000 r-xp 00000000 08:01 18446744073709551616 /usr/bin/app",
        "00400000-00401000 r-xp 00000000 08:01 999999999999999999999 /usr/bin/app",
        overlongBad,
    };
    for (const auto& line : malformed)
    {
        INFO("malformed len=" << line.size());
        prevWasGuard = true;
        CHECK_FALSE(base::os::shouldSurgicalLockMapLine(line, prevWasGuard, prevEnd, startOut, sizeOut));
        CHECK_FALSE(prevWasGuard);
    }
}
