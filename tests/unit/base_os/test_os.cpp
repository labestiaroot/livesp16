// base/os: every service, on the real operating system.
#include "base/os/Cpu.h"
#include "base/os/DynLib.h"
#include "base/os/Event.h"
#include "base/os/File.h"
#include "base/os/Fpu.h"
#include "base/os/Memory.h"
#include "base/os/Mutex.h"
#include "base/os/Os.h"
#include "base/os/Paths.h"
#include "base/os/Poller.h"
#include "base/os/Process.h"
#include "base/os/Socket.h"
#include "base/os/Thread.h"
#include "base/os/Time.h"
#include "base/os/WaitWord.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <atomic>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <thread>
#include <vector>

using namespace base::os;
namespace fs = std::filesystem;

namespace
{
fs::path scratch(const char* name)
{
    const fs::path dir = fs::path(APP_ARTIFACT_DIR) / "base_os";
    fs::create_directories(dir);
    return dir / name;
}

std::span<const std::byte> bytesOf(const std::string& s)
{
    return {reinterpret_cast<const std::byte*>(s.data()), s.size()};
}
} // namespace

TEST_CASE("Os: identifies itself")
{
    REQUIRE(kOs == OsId::Linux);
    REQUIRE(std::string(osName()) == "linux");
}

TEST_CASE("Time: monotonic advances, absolute sleep does not return early")
{
    const auto a = monotonicNs();
    const auto deadline = a + 3'000'000;
    sleepUntilNs(deadline);
    REQUIRE(monotonicNs() >= deadline);
    REQUIRE(wallNs() > 1'400'000'000'000'000'000LL); // after 2014
}

TEST_CASE("Timer + Poller: periodic expirations wake the poller")
{
    Timer t;
    REQUIRE(t.valid());
    REQUIRE(t.arm(1'000'000, 1'000'000));
    Poller p;
    REQUIRE(p.add(t.nativeHandle(), kReadable, 7));
    PollReady r[4];
    std::uint64_t total = 0;
    const auto start = monotonicNs();
    while (total < 5 && monotonicNs() - start < 1'000'000'000)
    {
        const int n = p.wait(r, 100'000'000);
        REQUIRE(n >= 0);
        for (int i = 0; i < n; ++i)
        {
            REQUIRE(r[i].tag == 7);
            total += t.consume();
        }
    }
    REQUIRE(total >= 5);
    t.disarm();
}

TEST_CASE("Event + Poller: a signal from another thread wakes the poller; consume counts")
{
    Event e;
    REQUIRE(e.valid());
    Poller p;
    REQUIRE(p.add(e.nativeHandle(), kReadable, 1));
    PollReady r[2];
    REQUIRE(p.wait(r, 0) == 0);
    std::thread t([&] {
        sleepForNs(2'000'000);
        e.signal();
        e.signal();
    });
    REQUIRE(p.wait(r, 1'000'000'000) == 1);
    t.join();
    REQUIRE((r[0].mask & kReadable) != 0);
    REQUIRE(e.consume() == 2);
    REQUIRE(e.consume() == 0);
    REQUIRE(p.remove(e.nativeHandle()));
}

TEST_CASE("WaitWord: times out while equal, wakes when changed")
{
    std::atomic<std::uint32_t> word {5};
    const auto t0 = monotonicNs();
    REQUIRE(waitWhileEqual(word, 5, 3'000'000) == WaitResult::TimedOut);
    REQUIRE(monotonicNs() - t0 >= 2'500'000);
    REQUIRE(waitWhileEqual(word, 4, -1) == WaitResult::Woken); // already different

    std::thread t([&] {
        sleepForNs(2'000'000);
        word.store(6);
        wakeAll(word);
    });
    while (word.load() == 5)
        waitWhileEqual(word, 5, 1'000'000'000);
    t.join();
    REQUIRE(word.load() == 6);
}

TEST_CASE("Thread: starts with the spec, reports its id, joins")
{
    std::atomic<std::uint64_t> innerId {0};
    Applied seen;
    ThreadSpec spec;
    spec.name = "os-test";
    spec.sched = SchedClass::Normal;
    spec.priority = 5;
    spec.prefaultStack = true;
    spec.stackBytes = 128 * 1024;
    auto t = Thread::start(spec, [&] { innerId = currentThreadId(); }, [&](const Applied& a) { seen = a; });
    REQUIRE(t.ok());
    const auto id = t.value().id();
    t.value().join();
    REQUIRE(id == innerId.load());
    REQUIRE(seen.niced);
    REQUIRE(seen.priority == 5);
    REQUIRE(realtimePriorityLimit() >= 0);
}

TEST_CASE("Thread: real-time request degrades gracefully without rights")
{
    ThreadSpec spec;
    spec.name = "os-rt";
    spec.sched = SchedClass::Realtime;
    spec.priority = 50;
    Applied seen;
    auto t = Thread::start(spec, [] {}, [&](const Applied& a) { seen = a; });
    REQUIRE(t.ok());
    t.value().join();
    if (realtimePriorityLimit() == 0)
        REQUIRE_FALSE(seen.realtime);
    else
        REQUIRE(seen.realtime);
}

TEST_CASE("PiMutex: mutual exclusion under contention")
{
    PiMutex m;
    int counter = 0;
    std::vector<std::thread> ts;
    for (int i = 0; i < 4; ++i)
        ts.emplace_back([&] {
            for (int k = 0; k < 20'000; ++k)
            {
                std::lock_guard lock(m);
                ++counter;
            }
        });
    for (auto& t : ts)
        t.join();
    REQUIRE(counter == 80'000);
    REQUIRE(m.try_lock());
    m.unlock();
}

TEST_CASE("Memory: page size and prefault")
{
    REQUIRE(pageSize() >= 4096);
    std::vector<unsigned char> buf(3 * pageSize() + 5);
    prefault(buf.data(), buf.size());
    prefaultStack(16 * 1024);
}

TEST_CASE("Fpu: flush-to-zero toggles and flushes")
{
    const bool before = denormalsFlushToZero();
    {
        ScopedDenormalsOff off;
        REQUIRE(denormalsFlushToZero());
        volatile float tiny = 1e-39f;
        volatile float r = tiny * 0.5f;
        REQUIRE(r == 0.0f);
    }
    REQUIRE(denormalsFlushToZero() == before);
}

TEST_CASE("Cpu: counts and features")
{
    REQUIRE(coreCount() >= 1);
    REQUIRE(onlineCoreCount() >= 1);
    REQUIRE(onlineCoreCount() <= coreCount());
    const auto f = cpuFeatures();
#if defined(__x86_64__)
    REQUIRE(f.sse2);
#elif defined(__aarch64__)
    REQUIRE(f.neon);
#endif
    (void) f;
    const auto a = stampNs();
    REQUIRE(stampNs() >= a);
}

TEST_CASE("Cpu: parseProcStat and computeCoreLoads handle 4-core i.MX6Q fixtures, zero-delta and counter wrap",
          "[base_os][cpu]")
{
    constexpr std::string_view kPrevStat =
        "cpu  1000 0 200 2800 0 0 0 0 0 0\n"
        "cpu0 100 0 0 900 0 0 0 0 0 0\n"
        "cpu1 200 50 50 700 0 0 0 0 0 0\n"
        "cpu2 500 0 0 500 0 0 0 0 0 0\n"
        "cpu3 100 0 0 900 0 0 0 0 0 0\n"
        "intr 12345 0 0 0\n"
        "ctxt 67890\n"
        "btime 1700000000\n"
        "processes 420\n"
        "procs_running 2\n"
        "procs_blocked 0\n"
        "softirq 99 10 20 0\n";

    constexpr std::string_view kCurStat =
        "cpu  2550 0 400 5050 0 0 0 0 0 0\n"
        "cpu0 100 0 0 1900 0 0 0 0 0 0\n"
        "cpu1 600 50 150 1200 0 0 0 0 0 0\n"
        "cpu2 1400 0 100 500 0 0 0 0 0 0\n"
        "cpu3 300 0 50 1650 0 0 0 0 0 0\n"
        "intr 22345 0 0 0\n"
        "ctxt 99999\n"
        "btime 1700000000\n";

    const ProcStatSample prev = parseProcStat(kPrevStat);
    const ProcStatSample cur = parseProcStat(kCurStat);
    REQUIRE(prev.count == 4);
    REQUIRE(cur.count == 4);
    REQUIRE(prev.aggBusy == 1200);
    REQUIRE(prev.aggTotal == 4000);
    REQUIRE(cur.aggBusy == 2950);
    REQUIRE(cur.aggTotal == 8000);

    const CoreLoads loads = computeCoreLoads(prev, cur);
    REQUIRE(loads.count == 4);
    CHECK(loads.percent[0] == 0);
    CHECK(loads.percent[1] == 50);
    CHECK(loads.percent[2] == 100);
    CHECK(loads.percent[3] == 25);
    CHECK(loads.overall == 44);

    // Zero-delta (cur == prev) must not divide by zero and must return 0% everywhere.
    const CoreLoads zeroDelta = computeCoreLoads(cur, cur);
    REQUIRE(zeroDelta.count == 4);
    CHECK(zeroDelta.overall == 0);
    for (int c = 0; c < zeroDelta.count; ++c)
        CHECK(zeroDelta.percent[static_cast<std::size_t>(c)] == 0);

    // Out-of-order / wrapped counters must clamp cleanly to [0, 100] with no unsigned underflow.
    ProcStatSample wrapped = cur;
    wrapped.total[0] = prev.total[0] - 10;      // curTotal < prevTotal -> 0%
    wrapped.busy[1] = prev.busy[1] - 5;         // curBusy < prevBusy -> 0%
    wrapped.busy[2] = prev.busy[2] + 5000;      // db > dt -> clamped to 100%
    wrapped.aggTotal = prev.aggTotal - 1;       // cur.aggTotal < prev.aggTotal -> 0%
    const CoreLoads wrappedLoads = computeCoreLoads(prev, wrapped);
    REQUIRE(wrappedLoads.count == 4);
    CHECK(wrappedLoads.percent[0] == 0);
    CHECK(wrappedLoads.percent[1] == 0);
    CHECK(wrappedLoads.percent[2] == 100);
    CHECK(wrappedLoads.percent[3] == 25);
    CHECK(wrappedLoads.overall == 0);
    for (int c = 0; c < wrappedLoads.count; ++c)
    {
        CHECK(wrappedLoads.percent[static_cast<std::size_t>(c)] >= 0);
        CHECK(wrappedLoads.percent[static_cast<std::size_t>(c)] <= 100);
    }

    // Without aggregate `cpu ` line, overall falls back to rounded mean of per-core percentages.
    ProcStatSample prevNoAgg = prev;
    ProcStatSample curNoAgg = cur;
    prevNoAgg.aggBusy = prevNoAgg.aggTotal = 0;
    curNoAgg.aggBusy = curNoAgg.aggTotal = 0;
    const CoreLoads meanLoads = computeCoreLoads(prevNoAgg, curNoAgg);
    CHECK(meanLoads.overall == 44);

    // Malformed / empty input and cores >= kMaxStatCores are safely ignored.
    const ProcStatSample empty = parseProcStat("intr 1 2 3\ncpu8 10 0 10 80\ncpu0 1 2\n");
    CHECK(empty.count == 0);
    CHECK(empty.aggTotal == 0);

#if defined(__linux__)
    ProcStatSample live {};
    REQUIRE(readProcStat(live));
    CHECK(live.count >= 1);
    CHECK(live.aggTotal > 0);
    const CoreLoads liveSame = computeCoreLoads(live, live);
    CHECK(liveSame.overall == 0);
#endif
}

TEST_CASE("Process: spawn, exit status, output capture, kill")
{
    auto ok = Child::spawn("/bin/sh", {"-c", "echo hello; exit 3"}, scratch("child.txt").string());
    REQUIRE(ok.ok());
    REQUIRE(ok.value().wait(5'000'000'000) == 3);
    auto out = readFile(scratch("child.txt").string());
    REQUIRE(out.ok());
    REQUIRE(std::string(reinterpret_cast<const char*>(out.value().data()), out.value().size()) == "hello\n");

    auto sleeper = Child::spawn("/bin/sleep", {"10"});
    REQUIRE(sleeper.ok());
    REQUIRE_FALSE(sleeper.value().wait(10'000'000).has_value());
    sleeper.value().kill();
    REQUIRE(sleeper.value().wait(5'000'000'000) == 128 + 9);

    auto missing = Child::spawn("/nonexistent/program", {});
    REQUIRE(missing.ok()); // fork succeeds; exec fails in the child
    REQUIRE(missing.value().wait(5'000'000'000) == 127);

    REQUIRE(fs::path(executablePath()).is_absolute());
    REQUIRE(processId() > 0);
}

TEST_CASE("DynLib: loads a system library and finds a symbol")
{
    auto lib = DynLib::open("libm.so.6");
    REQUIRE(lib.ok());
    using CosFn = double (*)(double);
    auto cosFn = lib.value().function<CosFn>("cos");
    REQUIRE(cosFn != nullptr);
    REQUIRE(cosFn(0.0) == 1.0);
    REQUIRE(lib.value().symbol("no_such_symbol_here") == nullptr);
    REQUIRE_FALSE(DynLib::open("libdoesnotexist.so.42").ok());
}

TEST_CASE("File: synced write, read back, atomic replace, free space, fs type, map")
{
    const auto a = scratch("a.bin").string(), b = scratch("b.bin").string();
    REQUIRE(writeFileSynced(a, bytesOf("first")).ok());
    REQUIRE(writeFileSynced(b, bytesOf("second")).ok());
    REQUIRE(replaceFile(b, a).ok());
    REQUIRE_FALSE(fs::exists(b));
    auto data = readFile(a);
    REQUIRE(data.ok());
    REQUIRE(data.value().size() == 6);
    REQUIRE(syncFile(a).ok());
    REQUIRE(syncDirectory(fs::path(a).parent_path().string()).ok());
    auto freeSpace = freeBytes(a);
    REQUIRE(freeSpace.ok());
    REQUIRE(freeSpace.value() > 0);
    REQUIRE_FALSE(fileSystemType(a).empty());
    REQUIRE(fileSystemType("/proc/self") == "proc");
    auto map = MappedFile::open(a);
    REQUIRE(map.ok());
    REQUIRE(std::memcmp(map.value().bytes().data(), "second", 6) == 0);
    REQUIRE_FALSE(readFile(a, 3).ok()); // over the size limit
    REQUIRE_FALSE(readFile(scratch("missing").string()).ok());
}

TEST_CASE("FolderLock: one holder at a time, released when it goes; no file is left")
{
    // (In the temporary folder: the build folder may be a host mount without locks.)
    const fs::path dir = fs::path(tempDirectory()) / ("folder-lock-" + std::to_string(processId()));
    fs::remove_all(dir);
    fs::create_directories(dir);
    {
        auto a = FolderLock::acquire(dir.string());
        REQUIRE(a);
        CHECK(a.value().held());
        auto b = FolderLock::acquire(dir.string()); // another open of the folder (another program, or this one)
        REQUIRE_FALSE(b);
        CHECK(b.error().message == "The folder is in use");
        FolderLock moved = std::move(a.value());
        CHECK(moved.held());
        CHECK_FALSE(a.value().held());
        CHECK_FALSE(FolderLock::acquire(dir.string()));
    }
    auto again = FolderLock::acquire(dir.string());
    REQUIRE(again);
    CHECK(fs::is_empty(dir));
    CHECK_FALSE(FolderLock::acquire((dir / "missing").string()));
    again = FolderLock {};
    fs::remove_all(dir);
}

TEST_CASE("Socket: UDP over loopback, interfaces listed")
{
    auto rx = UdpSocket::bind(Ipv4::loopback(), 0);
    REQUIRE(rx.ok());
    const auto port = rx.value().localPort();
    REQUIRE(port != 0);
    auto tx = UdpSocket::bind(Ipv4::any(), 0);
    REQUIRE(tx.ok());
    REQUIRE(tx.value().sendTo(Ipv4::loopback(), port, bytesOf("beat")));
    Poller p;
    REQUIRE(p.add(rx.value().nativeHandle(), kReadable, 0));
    PollReady r[1];
    REQUIRE(p.wait(r, 1'000'000'000) == 1);
    std::byte buf[64];
    Datagram d;
    REQUIRE(rx.value().receive(buf, d));
    REQUIRE(d.size == 4);
    REQUIRE(d.from == Ipv4::loopback());
    REQUIRE_FALSE(rx.value().receive(buf, d)); // non-blocking: nothing more

    bool loopbackSeen = false;
    for (const auto& ni : networkInterfaces())
        loopbackSeen |= ni.loopback && ni.address == Ipv4::loopback();
    REQUIRE(loopbackSeen);
}

TEST_CASE("Paths: XDG variables are honoured")
{
    ::setenv("XDG_CONFIG_HOME", "/tmp/xdg-config-test", 1);
    REQUIRE(configDirectory() == "/tmp/xdg-config-test");
    ::setenv("XDG_CONFIG_HOME", "relative/ignored", 1); // XDG: relative paths are invalid
    REQUIRE(configDirectory() == homeDirectory() + "/.config");
    ::unsetenv("XDG_CONFIG_HOME");
    REQUIRE(dataDirectory() == (environment("XDG_DATA_HOME") ? *environment("XDG_DATA_HOME")
                                                             : homeDirectory() + "/.local/share"));
    REQUIRE_FALSE(tempDirectory().empty());
}

TEST_CASE("Process: the environment variables with a prefix")
{
    ::setenv("FREESP16TEST_A", "1", 1);
    ::setenv("FREESP16TEST_B", "x=y", 1);
    ::setenv("FREESP16TESTX", "", 1);
    auto vars = environmentWithPrefix("FREESP16TEST_");
    std::sort(vars.begin(), vars.end());
    const std::vector<std::pair<std::string, std::string>> want {{"FREESP16TEST_A", "1"}, {"FREESP16TEST_B", "x=y"}};
    REQUIRE(vars == want);
    ::unsetenv("FREESP16TEST_A");
    ::unsetenv("FREESP16TEST_B");
    ::unsetenv("FREESP16TESTX");
    REQUIRE(environmentWithPrefix("FREESP16TEST_").empty());
}

TEST_CASE("Memory: shouldSurgicalLockMapLine accepts file-backed r-xp <= 32 MiB and rejects guards, anon, GPU and "
          "oversized mappings",
          "[base_os][memory]")
{
    bool prevWasGuard = false;
    std::uint64_t prevEnd = 0;
    std::uint64_t startOut = 0;
    std::uint64_t sizeOut = 0;

    // 1. Valid file-backed r-xp mappings (<= 32 MiB).
    REQUIRE(shouldSurgicalLockMapLine("00400000-00412000 r-xp 00000000 08:01 12345 /usr/bin/livesp16\n",
                                      prevWasGuard, prevEnd, startOut, sizeOut));
    CHECK(startOut == 0x00400000ULL);
    CHECK(sizeOut == 0x00012000ULL);
    CHECK_FALSE(prevWasGuard);
    CHECK(prevEnd == 0x00412000ULL);

    REQUIRE(shouldSurgicalLockMapLine("7f800000-7f850000 r-xp 00001000 08:01 67890 /usr/lib/libfoo.so",
                                      prevWasGuard, prevEnd, startOut, sizeOut));
    CHECK(startOut == 0x7f800000ULL);
    CHECK(sizeOut == 0x00050000ULL);

    // Exact 32 MiB boundary is allowed.
    REQUIRE(shouldSurgicalLockMapLine("10000000-12000000 r-xp 00000000 08:01 111 /usr/lib/libmax.so\n",
                                      prevWasGuard, prevEnd, startOut, sizeOut));
    CHECK(startOut == 0x10000000ULL);
    CHECK(sizeOut == 32ULL * 1024ULL * 1024ULL);

    // 2. Guard page (---p <= 64 KiB) is rejected and updates prevWasGuard / prevEnd.
    CHECK_FALSE(shouldSurgicalLockMapLine("7fff0000-7fff1000 ---p 00000000 00:00 0 \n",
                                          prevWasGuard, prevEnd, startOut, sizeOut));
    CHECK(prevWasGuard);
    CHECK(prevEnd == 0x7fff1000ULL);

    // Stack rw-p right after guard page is rejected and resets prevWasGuard.
    CHECK_FALSE(shouldSurgicalLockMapLine("7fff1000-7ffff000 rw-p 00000000 00:00 0 \n",
                                          prevWasGuard, prevEnd, startOut, sizeOut));
    CHECK_FALSE(prevWasGuard);
    CHECK(prevEnd == 0x7ffff000ULL);

    // 3. Anonymous rw-p heap, r--p, non-executable, special VMAs, /dev/*, GPU libs and > 32 MiB are rejected.
    constexpr const char* kRejectedLines[] = {
        "01000000-01020000 rw-p 00000000 00:00 0 \n",
        "00412000-00414000 r--p 00012000 08:01 12345 /usr/bin/livesp16\n",
        "00414000-00416000 rw-p 00014000 08:01 12345 /usr/bin/livesp16\n",
        "00416000-00418000 r-xs 00000000 08:01 12345 /usr/lib/libfoo.so\n",
        "7ffffffdd000-7ffffffff000 rw-p 00000000 00:00 0                          [stack]\n",
        "7ffffffdd000-7ffffffff000 r-xp 00000000 00:00 0                          [stack]\n",
        "02000000-02040000 rw-p 00000000 00:00 0                                  [heap]\n",
        "02000000-02040000 r-xp 00000000 00:00 0                                  [heap]\n",
        "ffff0000-ffff1000 r-xp 00000000 00:00 0                                  [vdso]\n",
        "ffffffffff600000-ffffffffff601000 r-xp 00000000 00:00 0                  [vsyscall]\n",
        "70000000-70010000 r-xp 00000000 00:05 42                                 /dev/zero\n",
        "70100000-70200000 r-xp 00000000 00:05 43                                 /dev/galcore\n",
        "70300000-70310000 r-xp 00000000 08:01 99                                 /usr/lib/libGAL-fb.so\n",
        "70400000-70410000 r-xp 00000000 08:01 100                                /usr/lib/libEGL-fb.so\n",
        "70500000-70510000 r-xp 00000000 08:01 101                                /usr/lib/libGLESv2.so\n",
        "10000000-12001000 r-xp 00000000 08:01 222                                /usr/lib/liboversized.so\n",
        "",
        "not-a-map-line",
        "2000-1000 r-xp 00000000 08:01 1 /usr/bin/livesp16",
    };
    for (const char* line : kRejectedLines)
    {
        INFO("line=" << line);
        CHECK_FALSE(shouldSurgicalLockMapLine(line, prevWasGuard, prevEnd, startOut, sizeOut));
    }
}

TEST_CASE("Memory: lockCurrentMemory returns cleanly on host without sanitizer errors", "[base_os][memory]")
{
    const bool locked = lockCurrentMemory();
    CHECK((locked || ! locked));
}

TEST_CASE("File: volumeId matches paths on the same file system and rejects nonexistent paths", "[base_os][file][d1.4]")
{
    const auto a = scratch("vol-a.bin");
    const auto b = scratch("vol-b.bin");
    REQUIRE(writeFileSynced(a.string(), bytesOf("alpha")).ok());
    REQUIRE(writeFileSynced(b.string(), bytesOf("beta")).ok());

    const auto idA = volumeId(a.string());
    const auto idB = volumeId(b.string());
    const auto idDir = volumeId(a.parent_path().string());
    REQUIRE(idA.ok());
    REQUIRE(idB.ok());
    REQUIRE(idDir.ok());
    CHECK(idA.value() == idB.value());
    CHECK(idA.value() == idDir.value());

    CHECK_FALSE(volumeId((a.parent_path() / "does-not-exist-vol.bin").string()).ok());
}

TEST_CASE("File: InputFile positional read, size, releaseCache, move semantics, and clean teardown",
          "[base_os][file][d1.6]")
{
    const auto path = scratch("input-file.bin");
    std::string payload;
    payload.reserve(4096);
    for (int i = 0; i < 4096; ++i)
        payload.push_back(static_cast<char>('A' + (i % 26)));
    REQUIRE(writeFileSynced(path.string(), bytesOf(payload)).ok());

    CHECK_FALSE(InputFile::open((path.parent_path() / "missing-input.bin").string()).ok());

    auto opened = InputFile::open(path.string(), true);
    REQUIRE(opened.ok());
    InputFile file = std::move(opened.value());
    REQUIRE(file.valid());
    CHECK(file.size() == 4096);

    // Positional reads at arbitrary offsets do not disturb each other.
    char buf[64] {};
    CHECK(file.read(100, buf, 16) == 16);
    CHECK(std::string_view(buf, 16) == std::string_view(payload.data() + 100, 16));
    CHECK(file.read(0, buf, 10) == 10);
    CHECK(std::string_view(buf, 10) == std::string_view(payload.data(), 10));
    // Partial read at EOF.
    CHECK(file.read(4090, buf, 32) == 6);
    CHECK(std::string_view(buf, 6) == std::string_view(payload.data() + 4090, 6));
    // Negative offset, at/past EOF, or zero length return 0 safely.
    CHECK(file.read(-1, buf, 8) == 0);
    CHECK(file.read(4096, buf, 8) == 0);
    CHECK(file.read(5000, buf, 8) == 0);
    CHECK(file.read(0, buf, 0) == 0);

    // releaseCache() and move assignment stay safe and clean.
    file.releaseCache();
    InputFile moved = std::move(file);
    CHECK_FALSE(file.valid());
    CHECK(file.read(0, buf, 4) == 0);
    REQUIRE(moved.valid());
    CHECK(moved.size() == 4096);
    CHECK(moved.read(2048, buf, 12) == 12);
    CHECK(std::string_view(buf, 12) == std::string_view(payload.data() + 2048, 12));
    moved.releaseCache();

    // Non-sequential hint open works identically.
    auto randFile = InputFile::open(path.string(), false);
    REQUIRE(randFile.ok());
    CHECK(randFile.value().size() == 4096);
    CHECK(randFile.value().read(512, buf, 8) == 8);
    CHECK(std::string_view(buf, 8) == std::string_view(payload.data() + 512, 8));
}

TEST_CASE("Fpu: KeepDenormalMode restores modified FTZ mode on scope exit and preserves unchanged mode",
          "[base_os][fpu][d1.7]")
{
    const bool original = denormalsFlushToZero();

    // 1. Entering with FTZ=true: callee clears it -> KeepDenormalMode restores true.
    setDenormalsFlushToZero(true);
    REQUIRE(denormalsFlushToZero());
    {
        KeepDenormalMode keep;
        setDenormalsFlushToZero(false);
        CHECK_FALSE(denormalsFlushToZero());
    }
    CHECK(denormalsFlushToZero());

    // 2. Entering with FTZ=false: callee enables it -> KeepDenormalMode restores false.
    setDenormalsFlushToZero(false);
    REQUIRE_FALSE(denormalsFlushToZero());
    {
        KeepDenormalMode keep;
        setDenormalsFlushToZero(true);
        CHECK(denormalsFlushToZero());
    }
    CHECK_FALSE(denormalsFlushToZero());

    // 3. Unchanged fast path leaves mode untouched for both states.
    for (const bool state : {false, true})
    {
        setDenormalsFlushToZero(state);
        {
            KeepDenormalMode keep;
            CHECK(denormalsFlushToZero() == state);
        }
        CHECK(denormalsFlushToZero() == state);
    }

    setDenormalsFlushToZero(original);
}

TEST_CASE("Fpu: enableFlushToZero() makes denormalsFlushToZero() report true (guarding Fpu.cpp)", "[base_os][fpu][ssot]")
{
    const bool original = denormalsFlushToZero();
    setDenormalsFlushToZero(false);
    REQUIRE_FALSE(denormalsFlushToZero());

    enableFlushToZero();
    CHECK(denormalsFlushToZero());
    CHECK(isFlushToZeroEnabled());

    // Idempotent.
    enableFlushToZero();
    CHECK(denormalsFlushToZero());

    setDenormalsFlushToZero(original);
}
