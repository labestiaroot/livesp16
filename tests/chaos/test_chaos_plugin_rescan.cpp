#include "app/EngineHost.h"
#include "app/PluginHost.h"
#include "base/os/Process.h"
#include "edit/CommandBus.h"
#include "plugin/clap/DsoRegistry.h"
#include "plugin/scan/Scanner.h"

#include <catch_amalgamated.hpp>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

namespace
{
namespace fs = std::filesystem;

std::atomic<std::uint64_t> g_rescanCounter{0};

fs::path makeTempDir(const char* name)
{
    const auto n = g_rescanCounter.fetch_add(1, std::memory_order_relaxed);
    const auto stamp = static_cast<std::uint64_t>(std::chrono::steady_clock::now().time_since_epoch().count());
    const fs::path dir = fs::path(APP_ARTIFACT_DIR) / "chaos_plugin" /
                         (std::string(name) + "-" + std::to_string(n) + "-" + std::to_string(stamp));
    fs::create_directories(dir);
    return dir;
}

void writeGarbageFile(const fs::path& p)
{
    std::ofstream out(p, std::ios::binary);
    const char bytes[] = "not-a-real-clap-plugin";
    out.write(bytes, sizeof(bytes));
}

void setProbe(app::PluginHost::Options& o)
{
#if defined(CLAP_PROBE_TOOL)
    o.scan.probeExe = CLAP_PROBE_TOOL;
    const char* qemu = std::getenv("LIVESP16_QEMU");
    const char* sysroot = std::getenv("LIVESP16_QEMU_SYSROOT");
    if (qemu != nullptr && *qemu != 0 && sysroot != nullptr)
    {
        o.scan.probeExe = qemu;
        o.scan.probeArgs = {"-L", sysroot, CLAP_PROBE_TOOL, plugin::scan::kProbeFlag};
    }
#else
    (void)o;
#endif
}

// CI/qemu-safe bounded wait for background PluginHost scan completion.
// PluginHost exposes frame() as its message-thread poll/adopt entry point (there is no poll() method).
void waitForScanDone(app::PluginHost& host, std::uint32_t& nowMs, int maxWaitMs = 15000)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(maxWaitMs);
    int yields = 0;
    while (host.scanning())
    {
        host.frame(nowMs++, 0, -1);
        (void)host.scanned();
        (void)host.scanGeneration();
        (void)host.lastError();
        (void)host.livePluginCount();
        if (const plugin::scan::Scanner* scanner = host.scanner())
            (void)scanner->files().size();
        if (! host.scanning())
            break;
        if (std::chrono::steady_clock::now() >= deadline)
        {
            FAIL("Timed out waiting for background plugin scan after " << maxWaitMs << " ms");
            break;
        }
        std::this_thread::yield();
        if ((++yields % 64) == 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    host.frame(nowMs++, 0, -1);
}
} // namespace

TEST_CASE("PluginHost chaos: repeated rescan/catalog queries (single-thread contract)", "[chaos][plugin]")
{
    const fs::path dir = makeTempDir("rescan");
    const fs::path clapDir = dir / "clap";
    const fs::path bundle = dir / "Song.sixteen";
    fs::create_directories(clapDir);
    fs::create_directories(bundle);

    // Isolated empty/temp plugin directory: no plugins.
    plugin::clap::DsoRegistry libraries;
    app::EngineHost engine{2, 0, 44100.0};
    edit::CommandBus bus;

    app::PluginHost::Options opt;
    setProbe(opt);
    opt.scan.workDir = dir.string();
    opt.searchPaths = {clapDir.string()};
    opt.background = false;
    opt.autosaveMs = 1u << 30;
    opt.sessionFolder = (dir / "session").string();

    {
        app::PluginHost host(libraries, engine.bridge(), 44100.0, bus, [&] { return bundle; }, opt);

        for (int i = 0; i < 40; ++i)
        {
            host.frame(static_cast<std::uint32_t>(i * 16), 0, -1);
            host.rescan();
            (void)host.scanned();
            (void)host.scanning();
            (void)host.scanGeneration();
            (void)host.lastError();
            (void)host.livePluginCount();
            if (const plugin::scan::Scanner* scanner = host.scanner())
            {
                // The catalog grows with the scanned directory at most once per file; it never shrinks mid-rescan.
                CHECK(scanner->files().size() <= 64u);
            }
            host.frame(static_cast<std::uint32_t>(i * 16 + 1), 0, -1);
        }

        // Add synthetic invalid/empty .clap files (scanner may ignore or report them; must not crash).
        writeGarbageFile(clapDir / "broken.clap");
        {
            std::ofstream out(clapDir / "empty.clap", std::ios::binary);
        }

        for (int i = 0; i < 20; ++i)
        {
            host.rescan();
            host.frame(static_cast<std::uint32_t>(1000 + i * 16), 0, -1);
            (void)host.scanned();
            (void)host.scanning();
            (void)host.scanGeneration();
            (void)host.lastError();
        }

        // Deterministic final state: no mounted plugins in an empty/invalid-only dir.
        host.frame(5000, 0, -1);
        CHECK(host.livePluginCount() == 0);
        CHECK_FALSE(host.scanning());
    }

    // Teardown completed without crash/UAF/leak (sanitizers/ASan build will catch issues).
    CHECK(fs::exists(dir));
}

TEST_CASE("PluginHost chaos: background scan worker + message-thread queries", "[chaos][plugin]")
{
    const fs::path dir = makeTempDir("bgscan");
    const fs::path clapDir = dir / "clap";
    const fs::path bundle = dir / "Song.sixteen";
    fs::create_directories(clapDir);
    fs::create_directories(bundle);

    // A couple of invalid files to exercise probe path when probe exists; still safe when absent.
    writeGarbageFile(clapDir / "junk.clap");

    plugin::clap::DsoRegistry libraries;
    app::EngineHost engine{2, 0, 44100.0};
    edit::CommandBus bus;

    app::PluginHost::Options opt;
    setProbe(opt);
    opt.scan.workDir = dir.string();
    opt.searchPaths = {clapDir.string()};
    opt.background = true;
    opt.autosaveMs = 1u << 30;
    opt.sessionFolder = (dir / "session").string();

    app::PluginHost host(libraries, engine.bridge(), 44100.0, bus, [&] { return bundle; }, opt);
    host.requestScan();

    // Message-thread-only polling/query contract while worker may be running.
    for (int i = 0; i < 500; ++i)
    {
        host.frame(static_cast<std::uint32_t>(i), 0, -1);
        (void)host.scanned();
        (void)host.scanning();
        (void)host.scanGeneration();
        (void)host.lastError();
        if (host.scanner() != nullptr)
        {
            (void)host.scanner()->files().size();
        }
        if ((i % 50) == 0)
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }

    // Ensure initial background scan finished (bounded deadline for CI/qemu).
    std::uint32_t nowMs = 1000;
    waitForScanDone(host, nowMs);
    CHECK(host.scanned());
    CHECK_FALSE(host.scanning());
    CHECK(host.livePluginCount() == 0);

    // Three sequential background rescan cycles: query catalog/snapshot APIs and pump frame() while each scan runs,
    // awaiting completion before launching the next cycle so rescan() is never silently dropped.
    for (int cycle = 0; cycle < 3; ++cycle)
    {
        const std::uint64_t prevGen = host.scanGeneration();
        host.rescan();
        for (int k = 0; k < 20; ++k)
        {
            host.frame(nowMs++, 0, -1);
            (void)host.scanned();
            (void)host.scanning();
            (void)host.scanGeneration();
            (void)host.lastError();
            (void)host.livePluginCount();
            if (const plugin::scan::Scanner* scanner = host.scanner())
                (void)scanner->files().size();
        }
        waitForScanDone(host, nowMs);
        CHECK(host.scanned());
        CHECK_FALSE(host.scanning());
        CHECK(host.scanGeneration() > prevGen);
        CHECK(host.livePluginCount() == 0);
    }
}
