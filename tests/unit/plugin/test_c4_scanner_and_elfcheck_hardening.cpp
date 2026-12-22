// PR-C4 scanner and ElfCheck hardening: executable behavioural checks for the
// multi-symbol export policy (benign auxiliary exports pass, forbidden host
// interposition symbols fail, missing clap_entry still fails) and the i.MX6
// 1 GiB / 0-swap Scanner bounds (maxBinaryBytes pre-probe cap,
// maxScannedBinaries truncation flag, maxFailureLogs FIFO pruning,
// maxCacheBytes load cap). Behavioural only: no source-text inspection.
#include "PluginTestUtil.h"
#include "plugin/scan/ElfCheck.h"
#include "plugin/scan/Probe.h"
#include "plugin/scan/Scanner.h"

#include "base/os/File.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

using namespace plugin::scan;
namespace fs = std::filesystem;

namespace
{
struct TempDir
{
    std::string path;
    TempDir()
    {
        static std::atomic<unsigned> seq{0};
        const unsigned n = seq.fetch_add(1u);
        path =
            base::os::tempDirectory() + "/c4-scan-" + std::to_string(base::os::processId()) + "-" + std::to_string(n);
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
    }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

ScanOptions baseOptions(const TempDir& t)
{
    ScanOptions o;
    plugintest::setProbe(o, CLAP_PROBE_TOOL);
    o.timeoutNs = 1500000000;
    o.cacheFile = t.path + "/cache.txt";
    o.workDir = t.path;
    return o;
}

ElfInfo unitCleanCopy(const ElfInfo& from)
{
    ElfInfo out = from;
    out.glibcMajor = 0;
    out.glibcMinor = 0;
    out.needed.clear();
    return out;
}

void setSortedExports(ElfInfo& info, std::vector<std::string> exports)
{
    std::sort(exports.begin(), exports.end());
    info.exports = std::move(exports);
}

std::size_t countLogFiles(const std::string& dir)
{
    std::size_t n = 0;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; ! ec && it != end; it.increment(ec))
    {
        if (! it->is_regular_file(ec))
            continue;
        if (it->path().extension() == ".log")
            ++n;
    }
    return n;
}

std::size_t countProbeArtifacts(const std::string& dir)
{
    std::size_t n = 0;
    std::error_code ec;
    const std::string needle = "clap-probe-";
    for (fs::directory_iterator it(dir, ec), end; ! ec && it != end; it.increment(ec))
    {
        if (! it->is_regular_file(ec))
            continue;
        if (it->path().filename().string().find(needle) != std::string::npos)
            ++n;
    }
    return n;
}

std::string makeIncompleteProbeStub(const TempDir& t)
{
    const std::string p = t.path + "/probe_stub.sh";
    const std::string script = "#!/bin/sh\n"
                               "echo \"probe stdout noise\"\n"
                               "echo \"probe stderr noise\" 1>&2\n"
                               "result=\"\"\n"
                               "for result do :; done\n"
                               "printf 'plugin\\tbogus\\n' > \"$result\"\n"
                               "exit 0\n";
    REQUIRE(base::os::writeFileSynced(p, {reinterpret_cast<const std::byte*>(script.data()), script.size()}));
    std::error_code ec;
    fs::permissions(p,
                    fs::perms::owner_exec | fs::perms::owner_read | fs::perms::owner_write | fs::perms::group_exec |
                        fs::perms::group_read | fs::perms::others_exec | fs::perms::others_read,
                    fs::perm_options::replace, ec);
    REQUIRE(! ec);
    return p;
}
} // namespace

TEST_CASE("c4: ElfCheck permits benign auxiliary exports alongside clap_entry", "[plugin][c4]")
{
    const ElfInfo* host = hostElf();
    REQUIRE(host != nullptr);
    auto base = readElf(plugintest::exampleSynth());
    REQUIRE(base);
    REQUIRE(base.value().exportsSymbol("clap_entry"));

    ElfInfo synth = unitCleanCopy(base.value());
    setSortedExports(synth, {"clap_entry", "_init", "_fini", "helper_sym"});
    CHECK(synth.exports.size() == 4u);
    CHECK(synth.exportsSymbol("clap_entry"));

    AbiPolicy unit;
    unit.unit = true;
    CHECK(checkCompatible(synth, *host, unit));

    // Desktop policy also accepts the multi-export binary.
    CHECK(checkCompatible(synth, *host, AbiPolicy{}));
}

TEST_CASE("c4: ElfCheck rejects forbidden host-interposition exports", "[plugin][c4]")
{
    const ElfInfo* host = hostElf();
    REQUIRE(host != nullptr);
    auto base = readElf(plugintest::exampleSynth());
    REQUIRE(base);

    const std::vector<std::string> forbidden = {"malloc", "free",   "dlopen", "main",  "abort", "_ZnwmPv",
                                                "_ZnaPv", "_ZdlPv", "_ZdaPv", "dlsym", "exit"};
    AbiPolicy unit;
    unit.unit = true;

    for (const auto& sym : forbidden)
    {
        ElfInfo synth = unitCleanCopy(base.value());
        setSortedExports(synth, {"clap_entry", "_init", sym});
        REQUIRE(synth.exportsSymbol("clap_entry"));
        auto r = checkCompatible(synth, *host, unit);
        REQUIRE_FALSE(r);
        CHECK(r.error().message == "Exports forbidden host symbol");
        CHECK(r.error().detail == sym);
    }
}

TEST_CASE("c4: ElfCheck still requires clap_entry", "[plugin][c4]")
{
    const ElfInfo* host = hostElf();
    REQUIRE(host != nullptr);
    auto base = readElf(plugintest::exampleSynth());
    REQUIRE(base);

    ElfInfo missing = unitCleanCopy(base.value());
    setSortedExports(missing, {"_init", "_fini", "helper_sym"});
    CHECK_FALSE(missing.exportsSymbol("clap_entry"));

    auto desktop = checkCompatible(missing, *host, AbiPolicy{});
    REQUIRE_FALSE(desktop);
    CHECK(desktop.error().message == "Not a CLAP plug-in");

    AbiPolicy unit;
    unit.unit = true;
    auto onUnit = checkCompatible(missing, *host, unit);
    REQUIRE_FALSE(onUnit);
    CHECK(onUnit.error().message == "Not a CLAP plug-in");
}

TEST_CASE("c4: Scanner rejects oversized binaries before probe", "[plugin][c4]")
{
    TempDir t;
    const std::string big = t.path + "/big.clap";
    fs::copy_file(plugintest::exampleSynth(), big);
    std::error_code ec;
    const auto bigSize = fs::file_size(big, ec);
    REQUIRE(! ec);
    REQUIRE(bigSize > static_cast<std::uint64_t>(4096));

    ScanOptions o = baseOptions(t);
    o.maxBinaryBytes = static_cast<std::uint64_t>(4096);
    Scanner s(o);
    const auto& entry = s.scan(big);
    CHECK(entry.blocked == "The plug-in file is too large");
    CHECK(entry.detail.find("byte cap") != std::string::npos);
    CHECK_FALSE(entry.crashed);
    CHECK(entry.plugins.empty());
    CHECK(s.probesRun() == 0u);
    CHECK(countProbeArtifacts(t.path) == 0u);

    // A small file below the cap is not rejected by the size guard: it falls
    // through to the ELF check instead.
    const std::string tiny = t.path + "/tiny.clap";
    const char junk[] = "not a binary at all";
    REQUIRE(base::os::writeFileSynced(tiny, {reinterpret_cast<const std::byte*>(junk), sizeof(junk) - 1u}));
    const auto& small = s.scan(tiny);
    CHECK(small.blocked != "The plug-in file is too large");
    CHECK(small.blocked == "Not a plug-in binary");
    CHECK(s.probesRun() == 0u);
}

TEST_CASE("c4: Scanner caps scanned binaries and reports truncation", "[plugin][c4]")
{
    TempDir t;
    const std::string dir = t.path + "/scan";
    std::error_code ec;
    fs::create_directories(dir, ec);
    REQUIRE(! ec);
    const char junk[] = "not a binary";
    for (int i = 0; i < 5; ++i)
    {
        const std::string p = dir + "/p0" + std::to_string(i) + ".clap";
        REQUIRE(base::os::writeFileSynced(p, {reinterpret_cast<const std::byte*>(junk), sizeof(junk) - 1u}));
    }
    REQUIRE(Scanner::findBinaries({dir}).size() == 5u);

    ScanOptions capped = baseOptions(t);
    capped.maxScannedBinaries = static_cast<std::size_t>(3);
    Scanner s(capped);
    s.scanAll({dir});
    CHECK(s.scanTruncated());
    CHECK(s.files().size() == static_cast<std::size_t>(3));
    CHECK(s.probesRun() == 0u);

    ScanOptions full = baseOptions(t);
    full.cacheFile = t.path + "/full-cache.txt";
    Scanner f(full);
    f.scanAll({dir});
    CHECK_FALSE(f.scanTruncated());
    CHECK(f.files().size() == static_cast<std::size_t>(5));
}

TEST_CASE("c4: Scanner prunes failure logs FIFO to maxFailureLogs", "[plugin][c4]")
{
    TempDir t;
    const std::string crash = plugintest::fixture("clap_crash_fixture.clap");
    REQUIRE(fs::exists(crash));

    std::vector<std::string> copies;
    for (int i = 0; i < 3; ++i)
    {
        const std::string p = t.path + "/crash" + std::to_string(i) + ".clap";
        fs::copy_file(crash, p);
        copies.push_back(p);
    }

    ScanOptions o = baseOptions(t);
    o.cacheFile.clear();
    o.maxFailureLogs = static_cast<std::size_t>(2);
    Scanner s(o);
    for (const auto& p : copies)
    {
        const auto& entry = s.scan(p);
        REQUIRE(entry.blocked == "The plug-in crashes while loading");
        CHECK(entry.crashed);
    }
    CHECK(s.probesRun() == static_cast<std::size_t>(3));
    CHECK(s.retainedFailureLogCount() == static_cast<std::size_t>(2));
    const std::size_t logs = countLogFiles(t.path);
    CHECK(logs == static_cast<std::size_t>(2));
    CHECK(logs <= static_cast<std::size_t>(2));
}

TEST_CASE("c4: retained failure logs are the newest probes, and maxFailureLogs 0 keeps none (BL-02)",
          "[plugin][c4][bl02]")
{
    const std::string crash = plugintest::fixture("clap_crash_fixture.clap");
    REQUIRE(fs::exists(crash));

    // The serial suffix of clap-probe-<pid>-<serial>.log: this Scanner's probe order.
    const auto probeSerials = [](const std::string& dir)
    {
        std::vector<std::uint64_t> out;
        std::error_code ec;
        for (fs::directory_iterator it(dir, ec), end; ! ec && it != end; it.increment(ec))
        {
            if (! it->is_regular_file(ec))
                continue;
            const std::string name = it->path().filename().string();
            if (! name.starts_with("clap-probe-") || ! name.ends_with(".log"))
                continue;
            const std::size_t dash = name.rfind('-');
            const std::size_t dot = name.size() - 4; // ".log"
            REQUIRE(dot > dash + 1);
            std::uint64_t serial = 0;
            const char* first = name.data() + dash + 1;
            const char* last = name.data() + dot;
            REQUIRE(std::from_chars(first, last, serial).ec == std::errc{});
            out.push_back(serial);
        }
        std::sort(out.begin(), out.end());
        return out;
    };

    SECTION("the oldest probe log is the one evicted")
    {
        TempDir t;
        std::vector<std::string> copies;
        for (int i = 0; i < 3; ++i)
        {
            const std::string p = t.path + "/crash" + std::to_string(i) + ".clap";
            fs::copy_file(crash, p);
            copies.push_back(p);
        }
        ScanOptions o = baseOptions(t);
        o.cacheFile.clear();
        o.maxFailureLogs = static_cast<std::size_t>(2);
        Scanner s(o);
        for (const auto& p : copies)
            REQUIRE(s.scan(p).crashed);
        CHECK(s.probesRun() == static_cast<std::size_t>(3));

        // This Scanner probed serials 1, 2, 3: retention keeps the newest two and evicts the first.
        const std::vector<std::uint64_t> serials = probeSerials(t.path);
        REQUIRE(serials.size() == static_cast<std::size_t>(2));
        CHECK(serials[0] == 2);
        CHECK(serials[1] == 3);
        CHECK(s.retainedFailureLogCount() == static_cast<std::size_t>(2));
    }

    SECTION("maxFailureLogs 0 deletes the probe log immediately")
    {
        TempDir t;
        const std::string p = t.path + "/crash.clap";
        fs::copy_file(crash, p);
        ScanOptions o = baseOptions(t);
        o.cacheFile.clear();
        o.maxFailureLogs = 0;
        Scanner s(o);
        REQUIRE(s.scan(p).crashed);
        CHECK(s.probesRun() == static_cast<std::size_t>(1));
        CHECK(s.retainedFailureLogCount() == static_cast<std::size_t>(0));
        CHECK(probeSerials(t.path).empty());
        CHECK(countLogFiles(t.path) == static_cast<std::size_t>(0));
    }
}

TEST_CASE("c4: Scanner rejects oversized cache without loading", "[plugin][c4]")
{
    TempDir t;

    // Junk larger than the cap is rejected by size before any parsing.
    ScanOptions tiny = baseOptions(t);
    tiny.maxCacheBytes = static_cast<std::uint64_t>(32);
    {
        std::vector<std::byte> big(static_cast<std::size_t>(2048),
                                   static_cast<std::byte>(static_cast<unsigned char>('x')));
        REQUIRE(base::os::writeFileSynced(tiny.cacheFile, big));
    }
    {
        Scanner s(tiny);
        auto r = s.loadCache();
        REQUIRE_FALSE(r);
        CHECK(r.error().message == "The plug-in cache is too large");
        CHECK(r.error().detail.find("byte cap") != std::string::npos);
    }

    // A valid cache larger than the tiny cap is rejected the same way, while
    // the default cap loads it.
    const std::string vdir = t.path + "/vdir";
    std::error_code ec;
    fs::create_directories(vdir, ec);
    REQUIRE(! ec);
    const char junk[] = "not a binary";
    REQUIRE(base::os::writeFileSynced(vdir + "/x.clap", {reinterpret_cast<const std::byte*>(junk), sizeof(junk) - 1u}));

    ScanOptions wide = baseOptions(t);
    wide.cacheFile = t.path + "/valid-cache.txt";
    wide.maxCacheBytes = ScanOptions::kDefaultMaxCacheBytes;
    {
        Scanner w(wide);
        w.scanAll({vdir});
        REQUIRE(w.saveCache());
        const auto cacheSize = fs::file_size(wide.cacheFile, ec);
        REQUIRE(! ec);
        REQUIRE(cacheSize > static_cast<std::uint64_t>(32));
    }
    {
        Scanner ok(wide);
        CHECK(ok.loadCache());
    }
    {
        ScanOptions narrow = wide;
        narrow.maxCacheBytes = static_cast<std::uint64_t>(32);
        Scanner s(narrow);
        auto r = s.loadCache();
        REQUIRE_FALSE(r);
        CHECK(r.error().message == "The plug-in cache is too large");
    }
}

TEST_CASE("c4: Scanner reports incomplete probe result and prunes retained failure logs", "[plugin][c4]")
{
    SECTION("maxFailureLogs=2 retains and FIFO-prunes .log files")
    {
        TempDir t;
        const std::string stub = makeIncompleteProbeStub(t);
        const std::string src = plugintest::exampleSynth();
        REQUIRE(fs::exists(src));

        const auto makeCopy = [&](const std::string& name)
        {
            const std::string p = t.path + "/" + name;
            fs::copy_file(src, p);
            return p;
        };

        ScanOptions o = baseOptions(t);
        o.probeExe = stub;
        o.probeArgs.clear();
        o.cacheFile.clear();
        o.maxFailureLogs = static_cast<std::size_t>(2);
        Scanner s(o);

        const auto& first = s.scan(makeCopy("p1.clap"));
        CHECK(first.blocked == "The plug-in could not be checked");
        CHECK(first.crashed == true);
        CHECK(s.retainedFailureLogCount() == static_cast<std::size_t>(1));
        CHECK(countLogFiles(t.path) == static_cast<std::size_t>(1));

        for (int i = 2; i <= 3; ++i)
        {
            const auto& entry = s.scan(makeCopy("p" + std::to_string(i) + ".clap"));
            CHECK(entry.blocked == "The plug-in could not be checked");
            CHECK(entry.crashed == true);
        }
        CHECK(s.retainedFailureLogCount() == static_cast<std::size_t>(2));
        CHECK(countLogFiles(t.path) == static_cast<std::size_t>(2));
    }

    SECTION("maxFailureLogs=0 keeps no .log files")
    {
        TempDir t;
        const std::string stub = makeIncompleteProbeStub(t);
        const std::string src = plugintest::exampleSynth();
        REQUIRE(fs::exists(src));

        const std::string p = t.path + "/z1.clap";
        fs::copy_file(src, p);

        ScanOptions o = baseOptions(t);
        o.probeExe = stub;
        o.probeArgs.clear();
        o.cacheFile.clear();
        o.maxFailureLogs = static_cast<std::size_t>(0);
        Scanner s(o);

        const auto& entry = s.scan(p);
        CHECK(entry.blocked == "The plug-in could not be checked");
        CHECK(entry.crashed == true);
        CHECK(s.retainedFailureLogCount() == static_cast<std::size_t>(0));
        CHECK(countLogFiles(t.path) == static_cast<std::size_t>(0));
    }
}

TEST_CASE("c4: DD-B-01 a new Scanner instance prunes a previous run's persisted clap-probe logs on disk",
          "[plugin][c4][dd-b-01]")
{
    // One clap-probe-*.log as a previous run could have left it, aged by an exact number of hours so the
    // FIFO order on disk is deterministic.
    const auto makeAgedLog = [](const std::string& dir, const char* name, int ageHours)
    {
        const std::string p = dir + "/" + name;
        const char body[] = "clap probe failure log\n";
        REQUIRE(base::os::writeFileSynced(p, {reinterpret_cast<const std::byte*>(body), sizeof(body) - 1u}));
        std::error_code ec;
        fs::last_write_time(p, fs::file_time_type::clock::now() - std::chrono::hours(ageHours), ec);
        REQUIRE(! ec);
        return p;
    };

    SECTION("loadCache() hydrates the FIFO: the 2 oldest logs are gone from disk, the 2 newest retained")
    {
        TempDir t;
        ScanOptions prior = baseOptions(t);
        {
            Scanner saver(prior); // a previous run's (empty) cache in the same workDir
            REQUIRE(saver.saveCache());
        }
        const std::string oldest = makeAgedLog(t.path, "clap-probe-a-first.log", 4);
        const std::string old = makeAgedLog(t.path, "clap-probe-b-second.log", 3);
        const std::string kept1 = makeAgedLog(t.path, "clap-probe-c-third.log", 2);
        const std::string kept2 = makeAgedLog(t.path, "clap-probe-d-fourth.log", 1);

        ScanOptions o = prior;
        o.maxFailureLogs = static_cast<std::size_t>(2);
        Scanner s(o); // a fresh instance: the on-disk FIFO only survives through the prune-on-load
        REQUIRE(s.loadCache());
        CHECK(s.retainedFailureLogCount() == static_cast<std::size_t>(2));
        CHECK(countLogFiles(t.path) == static_cast<std::size_t>(2));
        CHECK_FALSE(fs::exists(oldest));
        CHECK_FALSE(fs::exists(old));
        CHECK(fs::exists(kept1));
        CHECK(fs::exists(kept2));
    }

    SECTION("scan() prunes the same way on its first use")
    {
        TempDir t;
        const std::string oldest = makeAgedLog(t.path, "clap-probe-a-first.log", 4);
        const std::string old = makeAgedLog(t.path, "clap-probe-b-second.log", 3);
        const std::string kept1 = makeAgedLog(t.path, "clap-probe-c-third.log", 2);
        const std::string kept2 = makeAgedLog(t.path, "clap-probe-d-fourth.log", 1);

        ScanOptions o = baseOptions(t);
        o.cacheFile.clear();
        o.maxFailureLogs = static_cast<std::size_t>(2);
        Scanner s(o);

        const std::string junk = t.path + "/junk.clap";
        const char body[] = "not a binary at all";
        REQUIRE(base::os::writeFileSynced(junk, {reinterpret_cast<const std::byte*>(body), sizeof(body) - 1u}));
        const auto& entry = s.scan(junk);
        CHECK(entry.blocked == "Not a plug-in binary");
        CHECK(s.probesRun() == 0u); // no new log: only the previous run's four were on the table
        CHECK(s.retainedFailureLogCount() == static_cast<std::size_t>(2));
        CHECK(countLogFiles(t.path) == static_cast<std::size_t>(2));
        CHECK_FALSE(fs::exists(oldest));
        CHECK_FALSE(fs::exists(old));
        CHECK(fs::exists(kept1));
        CHECK(fs::exists(kept2));
    }
}
