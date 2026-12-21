// PR-COV-1 Pass 2 QA (Partition 3): bounds, overflow, and edge-path tests for base/
#include "base/IntMath.h"
#include "base/Log.h"
#include "base/os/Cpu.h"
#include "base/rt/CaptureHub.h"
#include "base/rt/ObjectSwap.h"
#include "base/rt/RetireQueue.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

#include <fcntl.h>
#include <unistd.h>

namespace fs = std::filesystem;

namespace
{
std::atomic<unsigned> gDirSeq{0};

struct UniqueTempDir
{
    fs::path path;
    bool created = false;

    explicit UniqueTempDir(const char* tag)
    {
        const auto seq = gDirSeq.fetch_add(1, std::memory_order_relaxed);
        const std::string leaf =
            std::string("livesp16-cov1-base-") + tag + "-" + std::to_string(::getpid()) + "-" + std::to_string(seq);
        path = fs::temp_directory_path() / leaf;
        std::error_code ec;
        created = fs::create_directory(path, ec);
    }

    ~UniqueTempDir()
    {
        if (created && ! path.empty())
        {
            std::error_code ec;
            fs::remove_all(path, ec);
        }
    }

    UniqueTempDir(const UniqueTempDir&) = delete;
    UniqueTempDir& operator=(const UniqueTempDir&) = delete;
};

struct LogStateGuard
{
    LogStateGuard()
    {
        auto& log = base::Log::instance();
        log.closeFiles();
        log.drainRealtime();
        log.setFallbackPath(base::Log::kDefaultFallbackPath);
        log.setStderr(false);
        log.setLevel(base::LogLevel::Info);
    }

    ~LogStateGuard()
    {
        auto& log = base::Log::instance();
        log.drainRealtime();
        log.closeFiles();
        log.setFallbackPath(base::Log::kDefaultFallbackPath);
        log.setLevel(base::LogLevel::Info);
        log.setStderr(true);
    }

    LogStateGuard(const LogStateGuard&) = delete;
    LogStateGuard& operator=(const LogStateGuard&) = delete;
};

std::string readFileText(const fs::path& p)
{
    std::ifstream in(p, std::ios::binary);
    std::ostringstream ss;
    ss << in.rdbuf();
    return ss.str();
}

struct CountedObject
{
    static inline std::atomic<int> alive{0};
    static inline std::atomic<int> destroyed{0};
    int id = 0;

    explicit CountedObject(int value) : id(value) { alive.fetch_add(1, std::memory_order_relaxed); }
    ~CountedObject()
    {
        alive.fetch_sub(1, std::memory_order_relaxed);
        destroyed.fetch_add(1, std::memory_order_relaxed);
    }

    CountedObject(const CountedObject&) = delete;
    CountedObject& operator=(const CountedObject&) = delete;
};

struct DestroyCounter
{
    static inline std::atomic<int> calls{0};
    static inline std::atomic<int> lastTag{0};

    int tag = 0;

    static void destroy(const void* ptr) noexcept
    {
        if (ptr != nullptr)
        {
            const auto* item = static_cast<const DestroyCounter*>(ptr);
            lastTag.store(item->tag, std::memory_order_relaxed);
        }
        calls.fetch_add(1, std::memory_order_relaxed);
    }
};
} // namespace

TEST_CASE("cov1.base: SteppedRemainder::at and wrap handle non-positive sizes, negatives, and INT64 bounds",
          "[base][cov1][intmath]")
{
    constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();
    constexpr std::int64_t kMin = std::numeric_limits<std::int64_t>::min();

    base::SteppedRemainder rem;

    // size <= 0 resets state and returns 0 without dividing by zero or overflowing INT64_MIN % -1.
    CHECK(rem.at(5, 0, 1) == 0);
    CHECK(rem.at(5, -1, 1) == 0);
    CHECK(rem.at(kMin, -1, 1) == 0);
    CHECK(rem.at(kMin, kMin, 1) == 0);
    CHECK(rem.wrap(5, 0) == 0);
    CHECK(rem.wrap(-5, -8) == 0);

    // Warm state followed by size <= 0 must clear cached frame_/size_/at_.
    CHECK(rem.at(10, 8, 1) == 2);
    CHECK(rem.at(11, 0, 1) == 0);
    CHECK(rem.wrap(3, 8) == 3);
    CHECK(rem.at(11, 8, 1) == 3);

    // Normal sequential stepping and wraparound across step == size, step > size, step <= 0.
    rem.reset();
    CHECK(rem.at(0, 8, 3) == 0);
    CHECK(rem.at(3, 8, 3) == 3);
    CHECK(rem.at(6, 8, 3) == 6);
    CHECK(rem.at(9, 8, 3) == 1);
    CHECK(rem.at(17, 8, 8) == 1);  // boundary: step == size (fast path)
    CHECK(rem.at(26, 8, 9) == 2);  // step > size (cold path)
    CHECK(rem.at(26, 8, 0) == 2);  // step == 0 (cold path)
    CHECK(rem.at(25, 8, -1) == 1); // step < 0 (cold path)

    // Negative frames always normalize into [0, size).
    CHECK(rem.at(-1, 8, 1) == 7);
    CHECK(rem.at(-8, 8, 1) == 0);
    CHECK(rem.at(-9, 8, 1) == 7);
    CHECK(rem.at(kMin, 8, 1) == 0);
    CHECK(rem.at(kMin, 7, 1) == 6);
    CHECK(rem.at(kMin, 1, 1) == 0);

    // Near INT64_MAX: old `frame == frame_ + step` overflowed signed int64_t.
    CHECK(rem.at(kMax - 2, 8, 1) == 5);
    CHECK(rem.at(kMax - 2, 8, 10) == 5);
    CHECK(rem.at(kMax, 8, 2) == 7);
    CHECK(rem.at(kMax, 8, 100) == 7);

    // wrap() fast path, negative boundary, mismatched size, and cold fallback.
    CHECK(rem.at(100, 8, 1) == 4);
    CHECK(rem.wrap(99, 8) == 3);
    CHECK(rem.wrap(100, 8) == 4);
    CHECK(rem.wrap(108, 8) == 4);
    CHECK(rem.wrap(-8, 8) == 0);
    CHECK(rem.wrap(-9, 8) == 7);
    CHECK(rem.wrap(10, 5) == 0);
    CHECK(rem.wrap(kMin, 7) == 6);

    CHECK(rem.at(-3, 8, 1) == 5);
    CHECK(rem.wrap(-1, 8) == 7);
}

TEST_CASE("cov1.base: CaptureRing::read guards large from and frames against signed overflow", "[base][cov1][capture]")
{
    constexpr std::int64_t kMax = std::numeric_limits<std::int64_t>::max();
    constexpr int kMaxInt = std::numeric_limits<int>::max();

    base::capture::CaptureRing ring;
    std::array<float, 16> left{};
    std::array<float, 16> right{};

    // Unallocated ring refuses every read and ignores writes.
    CHECK(ring.capacity() == 0);
    CHECK_FALSE(ring.read(0, 1, left.data(), right.data()));
    CHECK_FALSE(ring.read(0, 0, nullptr, nullptr));
    CHECK_FALSE(ring.read(kMax, 1, left.data(), right.data()));
    ring.write(left.data(), right.data(), 4);
    CHECK(ring.head() == 0);

    // Small allocation request clamps to 2 * kMaxWrite.
    REQUIRE(ring.allocate(100));
    CHECK(ring.capacity() == 2 * base::capture::CaptureRing::kMaxWrite);

    // At head == 0, large `from` values must fail cleanly without `from + frames` overflow.
    CHECK(ring.read(0, 0, nullptr, nullptr));
    CHECK(ring.read(kMax, 0, nullptr, nullptr));
    CHECK_FALSE(ring.read(-1, 0, nullptr, nullptr));
    CHECK_FALSE(ring.read(0, -1, left.data(), right.data()));
    CHECK_FALSE(ring.read(kMax, 1, left.data(), right.data()));
    CHECK_FALSE(ring.read(kMax, kMaxInt, left.data(), right.data()));
    CHECK_FALSE(ring.read(kMax - 4, 8, left.data(), right.data()));
    CHECK_FALSE(ring.read(1, 1, left.data(), right.data()));

    // Write valid samples and verify invalid write lengths are ignored.
    for (std::size_t i = 0; i < left.size(); ++i)
        left[i] = static_cast<float>(i + 1);
    ring.write(left.data(), nullptr, 0);
    ring.write(left.data(), nullptr, -4);
    CHECK(ring.head() == 0);

    ring.write(left.data(), nullptr, static_cast<int>(left.size()));
    REQUIRE(ring.head() == static_cast<std::int64_t>(left.size()));

    std::array<float, 16> outL{};
    std::array<float, 16> outR{};
    CHECK_FALSE(ring.read(kMax, 1, outL.data(), outR.data()));
    CHECK_FALSE(ring.read(kMax - 10, 16, outL.data(), outR.data()));
    CHECK_FALSE(ring.read(0, kMaxInt, outL.data(), outR.data()));
    CHECK_FALSE(ring.read(16, 1, outL.data(), outR.data()));
    CHECK_FALSE(ring.read(15, 2, outL.data(), outR.data()));
    REQUIRE(ring.read(15, 1, outL.data(), outR.data()));
    CHECK(outL[0] == 16.0f);
    CHECK(outR[0] == 16.0f);

    base::capture::releaseCaptureHub(nullptr);
}

TEST_CASE("cov1.base: base::os::parseProcStat handles valid, malformed, partial, and boundary lines",
          "[base][cov1][cpu]")
{
    // Empty input.
    {
        const auto s = base::os::parseProcStat("");
        CHECK(s.count == 0);
        CHECK(s.aggBusy == 0);
        CHECK(s.aggTotal == 0);
    }

    // Valid CRLF lines, tab delimiters, 4-col/5-col/8-col/10-col formats, missing trailing newline, and max core cpu7.
    {
        constexpr std::string_view kStat = "cp\r\n"
                                           "cpu\r\n"
                                           "cpux 1 2 3 4\r\n"
                                           "cpu\t10\t20\t30\t40\r\n"
                                           "cpu0 1 2 3 4 5\r\n"
                                           "cpu2\t10 0 20 30 10 5 5 10 99 88\r\n"
                                           "cpu7 1 0 0 9";
        const auto s = base::os::parseProcStat(kStat);
        CHECK(s.aggBusy == 60);
        CHECK(s.aggTotal == 100);
        CHECK(s.count == 8);
        CHECK(s.busy[0] == 6);
        CHECK(s.total[0] == 15);
        CHECK(s.busy[1] == 0);
        CHECK(s.total[1] == 0);
        CHECK(s.busy[2] == 50);
        CHECK(s.total[2] == 90);
        CHECK(s.busy[7] == 1);
        CHECK(s.total[7] == 10);
    }

    // Partial/malformed lines and out-of-range core indices are safely skipped.
    {
        constexpr std::string_view kBad = "\n"
                                          "cpu 1 2 3\n"
                                          "cpu a 2 3 4\n"
                                          "cpu0\n"
                                          "cpu0x 1 2 3 4\n"
                                          "cpu0 1 2 3\n"
                                          "cpu1 abc 2 3 4\n"
                                          "cpu8 10 20 30 40\n"
                                          "cpu99999999999999999999 10 0 0 90\n"
                                          "intr 42 1 2\n";
        const auto s = base::os::parseProcStat(kBad);
        CHECK(s.count == 0);
        CHECK(s.aggBusy == 0);
        CHECK(s.aggTotal == 0);
    }

    // Maximum uint64_t column value and oversized digit string stay defined and crash-free.
    {
        const auto maxVal = base::os::parseProcStat("cpu 18446744073709551615 0 0 0\n");
        CHECK(maxVal.aggBusy == std::numeric_limits<std::uint64_t>::max());
        CHECK(maxVal.aggTotal == std::numeric_limits<std::uint64_t>::max());

        const auto over = base::os::parseProcStat("cpu0 99999999999999999999999999 1 2 3\n");
        CHECK(over.count == 1);
    }
}

TEST_CASE("cov1.base: RetireQueue handles full capacity, grace period, null entries, drain, and reuse",
          "[base][cov1][rt]")
{
    DestroyCounter::calls.store(0, std::memory_order_relaxed);
    DestroyCounter::lastTag.store(0, std::memory_order_relaxed);

    base::rt::RetireQueue<4> q;
    std::array<DestroyCounter, 8> items{{{1}, {2}, {3}, {4}, {5}, {6}, {7}, {8}}};

    // Null pointer consumes no slot.
    CHECK(q.retire(nullptr, &DestroyCounter::destroy, 0));
    CHECK(q.canRetire());

    // Fill to exact capacity (4); 5th must be rejected without calling destroy.
    for (std::size_t i = 0; i < 4; ++i)
    {
        REQUIRE(q.canRetire());
        REQUIRE(q.retire(&items[i], &DestroyCounter::destroy, 10));
    }
    CHECK_FALSE(q.canRetire());
    CHECK_FALSE(q.retire(&items[4], &DestroyCounter::destroy, 10));
    CHECK(DestroyCounter::calls.load(std::memory_order_relaxed) == 0);

    // Block before retiredAtBlock and inside grace period keep all entries pending.
    CHECK(q.collect(9) == 0);
    CHECK(q.pending() == 4);
    CHECK(q.collect(11) == 0);
    CHECK(q.pending() == 4);
    CHECK(DestroyCounter::calls.load(std::memory_order_relaxed) == 0);

    // Exact grace boundary frees all 4.
    CHECK(q.collect(12) == 4);
    CHECK(q.pending() == 0);
    CHECK(DestroyCounter::calls.load(std::memory_order_relaxed) == 4);

    // Reuse after drain, including null destroy callback and custom graceBlocks == 0.
    REQUIRE(q.canRetire());
    REQUIRE(q.retire(&items[4], nullptr, 20));
    REQUIRE(q.retire(&items[5], &DestroyCounter::destroy, 20));
    CHECK(q.collect(20, 0) == 2);
    CHECK(q.pending() == 0);
    CHECK(DestroyCounter::calls.load(std::memory_order_relaxed) == 5);
    CHECK(DestroyCounter::lastTag.load(std::memory_order_relaxed) == 6);

    // retireObject() deletes typed objects after grace period.
    CountedObject::alive.store(0, std::memory_order_relaxed);
    CountedObject::destroyed.store(0, std::memory_order_relaxed);
    REQUIRE(q.retireObject(new CountedObject(42), 30));
    CHECK(CountedObject::alive.load(std::memory_order_relaxed) == 1);
    CHECK(q.collect(31) == 0);
    CHECK(q.collect(32) == 1);
    CHECK(CountedObject::alive.load(std::memory_order_relaxed) == 0);
    CHECK(CountedObject::destroyed.load(std::memory_order_relaxed) == 1);
}

TEST_CASE("cov1.base: ObjectSwap handles empty state, retire backpressure, offer overwrite, and teardown cleanup",
          "[base][cov1][rt]")
{
    CountedObject::alive.store(0, std::memory_order_relaxed);
    CountedObject::destroyed.store(0, std::memory_order_relaxed);

    {
        base::rt::ObjectSwap<CountedObject, 2> swap;
        CHECK(swap.current() == nullptr);
        CHECK(swap.generation() == 0);
        CHECK_FALSE(swap.offerPending());
        CHECK(swap.update(0) == nullptr);

        // First install retires nullptr (consumes no retire slot).
        swap.offer(std::make_unique<CountedObject>(1));
        CHECK(swap.offerPending());
        const CountedObject* c1 = swap.update(10);
        REQUIRE(c1 != nullptr);
        CHECK(c1->id == 1);
        CHECK(swap.generation() == 1);
        CHECK_FALSE(swap.offerPending());

        // Next two swaps fill RetireQueue<2> (1 retired at 20, 2 retired at 21).
        swap.offer(std::make_unique<CountedObject>(2));
        REQUIRE(swap.update(20)->id == 2);
        swap.offer(std::make_unique<CountedObject>(3));
        REQUIRE(swap.update(21)->id == 3);
        CHECK(swap.generation() == 3);
        CHECK(CountedObject::alive.load(std::memory_order_relaxed) == 3);

        // Retire queue full: update() keeps current (3) and retains pending offer (4).
        swap.offer(std::make_unique<CountedObject>(4));
        CHECK(swap.update(22)->id == 3);
        CHECK(swap.offerPending());
        CHECK(swap.generation() == 3);

        // Overwriting the unconsumed pending offer destroys 4 immediately on the writer side.
        swap.offer(std::make_unique<CountedObject>(5));
        CHECK(CountedObject::alive.load(std::memory_order_relaxed) == 4);

        // Partial collect frees 1 (retired at 20) once block reaches 22, leaving 2 (retired at 21) pending.
        CHECK(swap.collect(21) == 0);
        CHECK(swap.collect(22) == 1);
        CHECK(CountedObject::alive.load(std::memory_order_relaxed) == 3);

        // With one free slot, update() installs 5 and retires 3 at block 23.
        REQUIRE(swap.update(23)->id == 5);
        CHECK(swap.generation() == 4);
        CHECK_FALSE(swap.offerPending());

        // Leave one pending offer (6) for destructor cleanup alongside current (5) and retired (2, 3).
        swap.offer(std::make_unique<CountedObject>(6));
        CHECK(swap.offerPending());
    }

    CHECK(CountedObject::alive.load(std::memory_order_relaxed) == 0);
    CHECK(CountedObject::destroyed.load(std::memory_order_relaxed) == 6);
}

TEST_CASE("cov1.base: Log edge paths cover null args, non-.log rotation, repeat flush, truncation, and fallback",
          "[base][cov1][log]")
{
    UniqueTempDir dir("log-edges");
    REQUIRE(dir.created);
    LogStateGuard guard;
    auto& log = base::Log::instance();

    // Closed-state no-ops and failing opens on nonexistent directories.
    log.sync();
    log.syncIfDirty();
    log.closeMirrorFile();
    CHECK_FALSE(log.openFile((dir.path / "missing-dir" / "app.log").string()));
    CHECK_FALSE(log.openMirrorFile((dir.path / "missing-dir" / "mirror.log").string()));
    CHECK(log.primaryFd() == -1);
    CHECK(log.mirrorFd() == -1);

    // Non-.log extension rotation uses "<path>.prev".
    const fs::path txtLog = dir.path / "session.txt";
    const fs::path txtPrev = dir.path / "session.txt.prev";
    REQUIRE(log.openFile(txtLog.string()));
    APP_LOG_INFO("edge", "first-session-txt");
    log.closeFiles();
    REQUIRE(log.openFile(txtLog.string()));
    REQUIRE(fs::exists(txtPrev));
    CHECK(readFileText(txtPrev).find("first-session-txt") != std::string::npos);

    // Null tag and null format stay safe; realtime filters below current level and handles null args.
    log.write(base::LogLevel::Info, nullptr, nullptr);
    log.setLevel(base::LogLevel::Warn);
    log.realtime(base::LogLevel::Info, "rt", "filtered-below-warn");
    CHECK(log.drainRealtime() == 0);
    log.realtime(base::LogLevel::Error, nullptr, nullptr);
    CHECK(log.drainRealtime() == 1);
    log.setLevel(base::LogLevel::Info);

    // Pending duplicate summary flushes on sync() and on openFile().
    APP_LOG_WARN("dup", "repeated-before-sync");
    APP_LOG_WARN("dup", "repeated-before-sync");
    log.sync();
    APP_LOG_WARN("dup", "repeated-before-reopen");
    APP_LOG_WARN("dup", "repeated-before-reopen");

    const fs::path truncLog = dir.path / "trunc.log";
    REQUIRE(log.openFile(truncLog.string()));
    const std::string txtContent = readFileText(txtLog);
    CHECK(txtContent.find("last message repeated 1 time(s)") != std::string::npos);

    // Overlong line (> 1200 bytes) truncates safely with trailing newline in both file and crash ring.
    const std::string longPayload(1400, 'Z');
    APP_LOG_INFO("long", "%s", longPayload.c_str());

    const fs::path dumpPath = dir.path / "ring-trunc.dump";
    const int dumpFd = ::open(dumpPath.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644);
    REQUIRE(dumpFd >= 0);
    log.dumpRecentToFd(dumpFd);
    REQUIRE(::close(dumpFd) == 0);

    const std::string dumped = readFileText(dumpPath);
    REQUIRE_FALSE(dumped.empty());
    CHECK(dumped.back() == '\n');
    CHECK(dumped.size() < base::Log::kRingLineBytes);

    // Mirror write failure while primary stays open MUST NOT trigger RAM fallback.
    const fs::path fbPath = dir.path / "fb" / "fallback.log";
    log.setFallbackPath(fbPath.string());
    REQUIRE(log.openMirrorFile("/dev/full"));
    APP_LOG_INFO("dual", "mirror-fails-primary-survives");
    CHECK_FALSE(log.fallbackActive());
    CHECK(log.mirrorFd() == -1);
    CHECK(log.primaryFd() >= 0);
    log.closeFiles();
    CHECK(readFileText(truncLog).find("mirror-fails-primary-survives") != std::string::npos);

    // Empty fallback path disables fallback switching on sink failure.
    log.setFallbackPath("");
    REQUIRE(log.openFile("/dev/full"));
    APP_LOG_INFO("io", "fail-without-fallback");
    CHECK_FALSE(log.fallbackActive());
    CHECK(log.primaryFd() == -1);
    log.closeFiles();

    // Mirror-only failure with closed primary switches to RAM fallback.
    log.setFallbackPath(fbPath.string());
    REQUIRE(log.openMirrorFile("/dev/full"));
    APP_LOG_INFO("io", "mirror-only-fail-triggers-fallback");
    CHECK(log.fallbackActive());
    CHECK(log.primaryFd() >= 0);
    log.closeFiles();
    CHECK_FALSE(log.fallbackActive());
    CHECK(fs::exists(fbPath));
    CHECK(readFileText(fbPath).find("switched to RAM fallback") != std::string::npos);
}
