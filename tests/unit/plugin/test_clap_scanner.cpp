// The plug-in scanner (plan §10.2): the ELF check before anything is loaded (architecture, float ABI, clap_entry,
// and the unit's glibc / C++ runtime / export rules), the probe that loads a binary in a child process, the
// blocklist for binaries that crash or hang there, and the cache keyed by path, size and modification time.
#include "PluginTestUtil.h"
#include "plugin/scan/ElfCheck.h"
#include "plugin/scan/Probe.h"
#include "plugin/scan/Scanner.h"

#include "base/os/File.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"

#include <catch_amalgamated.hpp>

#include <cstdlib>
#include <filesystem>

using namespace plugin::scan;
namespace fs = std::filesystem;

namespace
{
struct TempDir
{
    std::string path;
    TempDir()
    {
        path = base::os::tempDirectory() + "/clap-scan-test-" + std::to_string(base::os::processId());
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
};

ScanOptions options(const TempDir& t)
{
    ScanOptions o;
    plugintest::setProbe(o, CLAP_PROBE_TOOL);
    o.timeoutNs = 1'500'000'000;
    o.cacheFile = t.path + "/cache.txt";
    o.workDir = t.path;
    return o;
}

const ScannedPlugin* byId(const std::vector<ScannedPlugin>& v, const std::string& id)
{
    for (const auto& p : v)
        if (p.info.id == id)
            return &p;
    return nullptr;
}
} // namespace

TEST_CASE("elf check: architecture, clap_entry and the unit's ABI rules", "[plugin][scan]")
{
    const ElfInfo* host = hostElf();
    REQUIRE(host != nullptr);
    auto synth = readElf(plugintest::exampleSynth());
    REQUIRE(synth);
    CHECK(synth.value().sharedObject);
    CHECK(synth.value().exports == std::vector<std::string> {"clap_entry"}); // the SDK's version script
    CHECK(synth.value().machine == host->machine);
    CHECK(checkCompatible(synth.value(), *host, {}));

    AbiPolicy unit;
    unit.unit = true;
    auto r = checkCompatible(synth.value(), *host, unit);
#if defined(__arm__)
    // The unit's build (toolchain/cross.cmake: glibc 2.13 sysroot, static C++ runtime) meets the unit's rules.
    CHECK(r);
#else
    // The unit's rules: this desktop build needs a newer glibc and the dynamic C++ runtime.
    REQUIRE_FALSE(r);
    CHECK(r.error().message == "Needs a newer system library");
    unit.maxGlibcMajor = 99;
    r = checkCompatible(synth.value(), *host, unit);
    REQUIRE_FALSE(r);
    CHECK(r.error().message == "Links the C++ runtime dynamically");
#endif

    // A fixture built without the version script exports more than clap_entry (still fine on a desktop).
    auto fx = readElf(plugintest::effectFixture());
    REQUIRE(fx);
    CHECK(fx.value().exports.size() > 1);
    CHECK(fx.value().exportsSymbol("clap_entry"));
    CHECK(checkCompatible(fx.value(), *host, {}));

    // Another processor, and not an ELF at all.
    TempDir t;
    auto bytes = base::os::readFile(plugintest::exampleSynth());
    REQUIRE(bytes);
    auto& b = bytes.value();
    // e_machine = ARM (0x28), or x86-64 (0x3E) when the host is ARM itself
    b[0x12] = std::byte {static_cast<unsigned char>(host->machine == 0x28 ? 0x3E : 0x28)};
    b[0x13] = std::byte {0};
    const std::string arm = t.path + "/arm.clap";
    REQUIRE(base::os::writeFileSynced(arm, b));
    auto armElf = readElf(arm);
    REQUIRE(armElf);
    r = checkCompatible(armElf.value(), *host, {});
    REQUIRE_FALSE(r);
    CHECK(r.error().message == "Built for another processor");
    const std::string text = t.path + "/text.clap";
    const char junk[] = "not a binary at all";
    REQUIRE(base::os::writeFileSynced(text, {reinterpret_cast<const std::byte*>(junk), sizeof junk}));
    CHECK_FALSE(readElf(text));
}

TEST_CASE("probe: every plug-in of a binary with its ports and roles", "[plugin][scan]")
{
    auto r = probeBinary(plugintest::behaviourFixture());
    REQUIRE(r);
    const auto* synth = byId(r.value(), "test.synth.clap");
    REQUIRE(synth != nullptr);
    CHECK(synth->usable());
    CHECK(synth->info.instrument);
    CHECK(synth->notes);
    CHECK(synth->outChannels == 2);
    CHECK(byId(r.value(), "test.synth.midi") != nullptr);

    auto e = probeBinary(plugintest::effectFixture());
    REQUIRE(e);
    int effects = 0;
    for (const auto& p : e.value())
        effects += p.info.effect ? 1 : 0;
    CHECK(effects > 0);
    CHECK_FALSE(probeBinary(plugintest::fixture("no-such.clap")));

    // The line format round-trips, escapes included.
    ScannedPlugin p = *synth;
    p.info.name = "tab\there\nnew \\ line";
    ScannedPlugin back;
    REQUIRE(parsePluginLine(splitFields(pluginLine(p)), back));
    CHECK(back.info.name == p.info.name);
    CHECK(back.info.features == p.info.features);
    CHECK(back.outChannels == 2);
}

TEST_CASE("scanner: probes in a child process, blocklists crashes and hangs, caches", "[plugin][scan]")
{
    TempDir t;
    const std::string dir = fs::path(plugintest::exampleSynth()).parent_path().string();
    const auto found = Scanner::findBinaries({dir});
    REQUIRE(found.size() >= 5);

    Scanner s(options(t));
    s.scanAll({dir});
    CHECK(s.probesRun() == found.size());
    const auto* synth = s.find(fs::weakly_canonical(plugintest::exampleSynth()).string());
    REQUIRE(synth != nullptr);
    CHECK(synth->blocked.empty());
    REQUIRE(synth->plugins.size() == 1);
    CHECK(synth->plugins[0].info.name == "Example Synth");
    CHECK(synth->plugins[0].info.instrument);
    std::string where;
    REQUIRE(s.plugin("org.freesp16.example-synth", &where) != nullptr);
    CHECK(where == synth->path);

    const auto* crash = s.find(fs::weakly_canonical(plugintest::fixture("clap_crash_fixture.clap")).string());
    REQUIRE(crash != nullptr);
    CHECK(crash->crashed);
    CHECK(crash->blocked == "The plug-in crashes while loading");
    const auto* hang = s.find(fs::weakly_canonical(plugintest::fixture("clap_hang_fixture.clap")).string());
    REQUIRE(hang != nullptr);
    CHECK(hang->crashed);
    CHECK(hang->blocked == "The plug-in hangs while loading");
    REQUIRE(s.saveCache());

    // From the cache: nothing is probed again, the blocklist included.
    Scanner c(options(t));
    REQUIRE(c.loadCache());
    c.scanAll({dir});
    CHECK(c.probesRun() == 0);
    REQUIRE(c.find(crash->path) != nullptr);
    CHECK(c.find(crash->path)->blocked == crash->blocked);
    CHECK(c.plugin("org.freesp16.example-synth") != nullptr);
    CHECK(c.find(synth->path)->plugins[0].outChannels == 2);

    // A changed binary is probed again; so is an unblocked one.
    const std::string copy = t.path + "/copy.clap";
    fs::copy_file(plugintest::exampleSynth(), copy);
    c.scan(copy);
    CHECK(c.probesRun() == 1);
    c.scan(copy);
    CHECK(c.probesRun() == 1);
    fs::last_write_time(copy, fs::last_write_time(copy) + std::chrono::seconds(5));
    c.scan(copy);
    CHECK(c.probesRun() == 2);
    c.unblock(crash->path);
    c.scan(crash->path);
    CHECK(c.probesRun() == 3);

    // A damaged cache is refused.
    const char junk[] = "garbage\n";
    REQUIRE(base::os::writeFileSynced(t.path + "/cache.txt", {reinterpret_cast<const std::byte*>(junk), sizeof junk - 1}));
    Scanner d(options(t));
    CHECK_FALSE(d.loadCache());
}

TEST_CASE("scanner: the search path", "[plugin][scan]")
{
    const auto saved = base::os::environment("CLAP_PATH");
    ::setenv("CLAP_PATH", "/a/b:/c", 1);
    const auto dirs = Scanner::defaultSearchPaths();
    if (saved)
        ::setenv("CLAP_PATH", saved->c_str(), 1);
    else
        ::unsetenv("CLAP_PATH");
    REQUIRE(dirs.size() == 5);
    CHECK(dirs[0] == "/a/b");
    CHECK(dirs[1] == "/c");
    CHECK(dirs[2] == base::os::homeDirectory() + "/.clap");
    CHECK(dirs[3] == "/usr/lib/clap");
}

TEST_CASE("scanner: search order, byte order within a folder, the first file of an id wins (sp16plugins 2.3)",
          "[plugin][scan][sp16plugins]")
{
    TempDir t;
    const std::string a = t.path + "/A", b = t.path + "/B";
    fs::create_directories(a + "/Sub");
    fs::create_directories(b);
    // The same plug-in id in four files. Byte order in A: 'C' (0x43) < 'S' (0x53) < 'b' (0x62).
    for (const auto* name : {"/b.clap", "/Sub/c.clap", "/C.clap"})
        fs::copy_file(plugintest::exampleSynth(), a + name);
    fs::copy_file(plugintest::exampleSynth(), b + "/a.clap");
    fs::create_symlink(a + "/b.clap", b + "/link.clap"); // the same file again, through a link
    const auto canon = [](const std::string& p) { return fs::weakly_canonical(p).string(); };

    const auto ab = Scanner::findBinaries({a, b, a});
    CHECK(ab == std::vector<std::string> {canon(a + "/C.clap"), canon(a + "/Sub/c.clap"), canon(a + "/b.clap"),
                                          canon(b + "/a.clap")});
    const auto ba = Scanner::findBinaries({b, a});
    CHECK(ba == std::vector<std::string> {canon(b + "/a.clap"), canon(a + "/b.clap"), canon(a + "/C.clap"),
                                          canon(a + "/Sub/c.clap")});

    constexpr const char* kId = "org.freesp16.example-synth";
    std::string where;
    Scanner s(options(t));
    s.scanAll({b, a});
    REQUIRE(s.plugin(kId, &where) != nullptr);
    CHECK(where == canon(b + "/a.clap"));
    REQUIRE(s.saveCache());

    // Another order, from a cache written in the first one: the search order, not the cache's, decides.
    Scanner c(options(t));
    REQUIRE(c.loadCache());
    c.scanAll({a, b});
    CHECK(c.probesRun() == 0);
    REQUIRE(c.plugin(kId, &where) != nullptr);
    CHECK(where == canon(a + "/C.clap"));
    REQUIRE(c.files().size() == 4);
    CHECK(c.files()[0].path == canon(a + "/C.clap"));
    CHECK(c.files()[3].path == canon(b + "/a.clap"));
}

TEST_CASE("scanner: scanAll preserves unreached cached paths without use-after-move", "[plugin][scan]")
{
    TempDir t;
    const std::string dirA = t.path + "/dirA";
    const std::string dirB = t.path + "/dirB";
    fs::create_directories(dirA);
    fs::create_directories(dirB);
    fs::copy_file(plugintest::exampleSynth(), dirA + "/first.clap");
    fs::copy_file(plugintest::effectFixture(), dirB + "/second.clap");

    const auto canon = [](const std::string& p) { return fs::weakly_canonical(p).string(); };
    const std::string pathA = canon(dirA + "/first.clap");
    const std::string pathB = canon(dirB + "/second.clap");

    Scanner initial(options(t));
    initial.scanAll({dirA, dirB});
    REQUIRE(initial.files().size() == 2);
    REQUIRE(initial.saveCache());

    // Re-scan only dirA: pathB is unreached on this pass and must remain intact after pathA is moved first.
    Scanner reload(options(t));
    REQUIRE(reload.loadCache());
    reload.scanAll({dirA});
    CHECK(reload.probesRun() == 0);
    REQUIRE(reload.files().size() == 2);
    CHECK(reload.files()[0].path == pathA);
    CHECK(reload.files()[1].path == pathB);
    REQUIRE(reload.find(pathA) != nullptr);
    REQUIRE(reload.find(pathB) != nullptr);
    CHECK(reload.plugin("test.instrument") != nullptr);
}
