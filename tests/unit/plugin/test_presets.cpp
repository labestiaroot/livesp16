// Presets and state files of a PLUGIN track (plan §10.2): the plug-in's bundled presets through preset-discovery
// (a PLUGIN location in the SDK example, a FILE location in the fixture) loaded with preset-load, project state
// stored by content hash, and user presets saved as the plug-in's state with a header.
#include "PluginTestUtil.h"
#include "plugin/clap/Presets.h"
#include "plugin/clap/StateFiles.h"

#include "SynthCore.h"

#include <clap/factory/preset-discovery.h>

#include "base/os/File.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"

#include <catch_amalgamated.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>

using plugin::clap::BundledPresets;
using plugin::clap::StateStore;
using plugin::clap::UserPresets;
using plugintest::Hosted;
namespace fs = std::filesystem;

namespace
{
constexpr const char* kSynth = "org.freesp16.example-synth";

struct TempDir
{
    std::string path;
    explicit TempDir(const char* tag)
    {
        path = base::os::tempDirectory() + "/" + tag + "-" + std::to_string(base::os::processId());
        fs::remove_all(path);
        fs::create_directories(path);
    }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    void write(const std::string& name, const std::string& text) const { std::ofstream(path + "/" + name) << text; }
};
} // namespace

TEST_CASE("presets: the SDK example's bundled presets (a PLUGIN location)", "[plugin][presets]")
{
    Hosted h(plugintest::exampleSynth(), kSynth);
    auto idx = BundledPresets::index(h.reg, plugintest::exampleSynth(), kSynth);
    REQUIRE(idx);
    REQUIRE(idx.value().locations().size() == 1);
    CHECK(idx.value().locations()[0].kind == CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN);
    REQUIRE(idx.value().presets().size() == 3);
    const auto* pad = idx.value().find("Soft Pad");
    REQUIRE(pad != nullptr);
    CHECK(pad->loadKey == "pad");
    CHECK((pad->flags & CLAP_PRESET_DISCOVERY_IS_FACTORY_CONTENT) != 0);

    h.inst->clearDirty();
    REQUIRE(BundledPresets::load(*h.inst, *pad));
    CHECK(h.inst->value(sp16example::Attack) == 600.0);
    CHECK(h.inst->value(sp16example::Wave) == 2.0);
    CHECK(h.inst->takePresetLoaded());
    CHECK(h.inst->stateDirty());

    plugin::clap::PresetEntry bogus = *pad;
    bogus.loadKey = "nope";
    CHECK_FALSE(BundledPresets::load(*h.inst, bogus));

    // Presets that name another plug-in are not listed for this one.
    auto other = BundledPresets::index(h.reg, plugintest::exampleSynth(), "some.other.plugin");
    REQUIRE(other);
    CHECK(other.value().presets().empty());
}

TEST_CASE("presets: a FILE location is walked for the declared file type", "[plugin][presets]")
{
    TempDir t("clap-presets");
    t.write("loud.tsyp", "name=Loud\nplugin=test.synth.clap\ngain=1.75\n");
    t.write("any.tsyp", "name=Any\ngain=0.25\n");
    t.write("other.tsyp", "name=Other\nplugin=test.synth.midi\ngain=0.5\n");
    t.write("notes.txt", "name=Ignored\ngain=1\n");
    fs::create_directories(t.path + "/sub");
    t.write("sub/deep.tsyp", "name=Deep\ngain=0.5\n");
    ::setenv("FIXTURE_PRESET_DIR", t.path.c_str(), 1);

    Hosted h(plugintest::behaviourFixture(), "test.synth.clap");
    auto idx = BundledPresets::index(h.reg, plugintest::behaviourFixture(), "test.synth.clap");
    ::unsetenv("FIXTURE_PRESET_DIR");
    REQUIRE(idx);
    CHECK(idx.value().presets().size() == 3); // Loud, Any, Deep
    const auto* loud = idx.value().find("Loud");
    REQUIRE(loud != nullptr);
    CHECK(loud->kind == CLAP_PRESET_DISCOVERY_LOCATION_FILE);
    CHECK(loud->location == t.path + "/loud.tsyp");
    CHECK(loud->creators == std::vector<std::string> {"fixture"});
    CHECK(idx.value().find("Other") == nullptr);
    CHECK(idx.value().find("Ignored") == nullptr);
    CHECK(idx.value().find("Deep") != nullptr);

    REQUIRE(BundledPresets::load(*h.inst, *loud));
    CHECK(h.inst->value(1) == 1.75);
    plugin::clap::PresetEntry gone = *loud;
    gone.location = t.path + "/missing.tsyp";
    CHECK_FALSE(BundledPresets::load(*h.inst, gone));
}

TEST_CASE("state files: stored by content hash, verified on read", "[plugin][state]")
{
    TempDir t("clap-states");
    const StateStore store(t.path + "/states");
    Hosted a(plugintest::exampleSynth(), kSynth);
    REQUIRE(a.inst->setValue(sp16example::Cutoff, 1234.0));
    a.block(); // the edit reaches the plug-in
    auto id = store.save(*a.inst);
    REQUIRE(id);
    CHECK(id.value().rfind("sha256:", 0) == 0);
    auto again = store.save(*a.inst);
    REQUIRE(again);
    CHECK(again.value() == id.value()); // identical state: stored once
    std::size_t files = 0;
    for ([[maybe_unused]] const auto& e : fs::directory_iterator(t.path + "/states"))
        ++files;
    CHECK(files == 1);

    Hosted b(plugintest::exampleSynth(), kSynth);
    REQUIRE(store.restore(*b.inst, id.value()));
    CHECK(b.inst->value(sp16example::Cutoff) == 1234.0);

    // A damaged blob and a malformed id are refused.
    {
        std::ofstream f(store.pathOf(id.value()), std::ios::binary | std::ios::app);
        f << "x";
    }
    auto bad = store.get(id.value());
    REQUIRE_FALSE(bad);
    CHECK(bad.error().message == "The plug-in state is damaged");
    CHECK(store.pathOf("sha256:../../etc").empty());
    CHECK_FALSE(store.get("md5:abc"));
}

TEST_CASE("user presets: the plug-in's state with a header, per plug-in", "[plugin][presets][state]")
{
    TempDir t("clap-user-presets");
    const UserPresets presets(t.path + "/example", kSynth);
    Hosted a(plugintest::exampleSynth(), kSynth);
    REQUIRE(a.inst->setValue(sp16example::Release, 3000.0));
    a.block();
    auto saved = presets.save(*a.inst, "My Pad / 2");
    REQUIRE(saved);
    CHECK(fs::path(saved.value()).filename().string().find('/') == std::string::npos);
    REQUIRE(presets.save(*a.inst, "Bass"));
    CHECK(presets.list() == std::vector<std::string> {"Bass", "My Pad / 2"});
    CHECK_FALSE(presets.save(*a.inst, ""));

    Hosted b(plugintest::exampleSynth(), kSynth);
    REQUIRE(presets.load(*b.inst, "My Pad / 2"));
    CHECK(b.inst->value(sp16example::Release) == 3000.0);

    // The same file offered to another plug-in is refused; so is a missing or damaged one.
    fs::create_directories(t.path + "/other");
    fs::copy_file(saved.value(), t.path + "/other/" + fs::path(saved.value()).filename().string());
    const UserPresets others(t.path + "/other", "some.other.plugin");
    auto wrong = others.load(*b.inst, "My Pad / 2");
    REQUIRE_FALSE(wrong);
    CHECK(wrong.error().message == "The preset is for another plug-in");
    CHECK_FALSE(presets.load(*b.inst, "Nothing"));
    {
        std::ofstream f(presets.pathOf("Bass"), std::ios::binary | std::ios::app);
        f << "trailing";
    }
    CHECK_FALSE(presets.load(*b.inst, "Bass"));
    REQUIRE(presets.remove("Bass"));
    CHECK(presets.list() == std::vector<std::string> {"My Pad / 2"});
}
