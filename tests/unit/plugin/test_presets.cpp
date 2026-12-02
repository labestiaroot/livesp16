// Presets and state files of a PLUGIN track (plan §10.2): the plug-in's bundled presets through preset-discovery
// (a PLUGIN location in the SDK example, a FILE location in the fixture) loaded with preset-load and named by a
// reference, project state stored by content hash, and user presets in the shared standard (PR #16's JSON files in
// <root>/<sha256 of the plug-in id>/p-<name>.preset): files PR #16 wrote load, and a save writes the same bytes.
#include "PluginTestUtil.h"
#include "plugin/clap/Presets.h"
#include "plugin/clap/StateFiles.h"
#include "plugin/clap/UserPresets.h"

#include "SynthCore.h"

#include <clap/factory/preset-discovery.h>

#include "base/os/File.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"

#include <catch_amalgamated.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

using plugin::clap::BundledPresets;
using plugin::clap::DsoRegistry;
using plugin::clap::Instance;
using plugin::clap::Role;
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

std::vector<std::byte> bytes(std::string_view s)
{
    const auto* b = reinterpret_cast<const std::byte*>(s.data());
    return {b, b + s.size()};
}
std::string text(std::span<const std::byte> b)
{
    return {reinterpret_cast<const char*>(b.data()), b.size()};
}
std::string fromHex(std::string_view hex)
{
    std::string out;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2)
        out += static_cast<char>(std::stoi(std::string(hex.substr(i, 2)), nullptr, 16));
    return out;
}
std::string readAll(const std::string& path)
{
    std::ifstream f(path, std::ios::binary);
    std::ostringstream ss;
    ss << f.rdbuf();
    return ss.str();
}
void writeAll(const std::string& path, std::string_view data)
{
    fs::create_directories(fs::path(path).parent_path());
    std::ofstream(path, std::ios::binary) << data;
}
// The behaviour fixture's clap.state: "TSY1" and Gain as a little-endian double.
std::vector<std::byte> synthState(double gain)
{
    std::string s = "TSY1";
    s.append(reinterpret_cast<const char*>(&gain), sizeof gain);
    return bytes(s);
}

// Files as freesp16 PR #16 (v1) writes them: its UserPresets::save and ClapAudioNode::saveStateBase64 run with the
// JUCE it pins (654bdbc), the bytes of each file in hex. A clap.state plug-in (the behaviour fixture, Gain 0.75), a
// plug-in without clap.state (params-v1 of the effect fixture's instrument, Gain = 60), and an id with every kind of
// escape juce's JSON writer makes (" \ TAB U+0001, U+007F and U+00E9 as they are) with a state of the bytes 0-255.
constexpr std::string_view kV1Synth =
    "7b0d0a20202276657273696f6e223a20312c0d0a202022706c7567696e4964223a2022746573742e73796e74682e636c6170222c0d0a2020"
    "227374617465223a202256464e5a4d51414141414141414f672f220d0a7d";
constexpr std::string_view kV1Params =
    "7b0d0a20202276657273696f6e223a20312c0d0a202022706c7567696e4964223a2022746573742e696e737472756d656e74222c0d0a2020"
    "227374617465223a2022706172616d732d76313a5b5b34322c2036302e305d5d220d0a7d";
constexpr std::string_view kV1Escapes =
    "7b0d0a20202276657273696f6e223a20312c0d0a202022706c7567696e4964223a20226f72672e6578616d706c652e5c22715c225c5c705c"
    "74785c75303030317fc3a9222c0d0a2020227374617465223a202241414543417751464267634943516f4c4441304f4478415245684d5546"
    "52595847426b6147787764486838674953496a4a43556d4a7967704b6973734c5334764d4445794d7a51314e6a63344f546f375044302b50"
    "304242516b4e4552555a4853456c4b5330784e546b395155564a54564656575631685a576c746358563566594746695932526c5a6d646f61"
    "5770726247317562334278636e4e3064585a3365486c3665337839666e2b4167594b44684957476834694a696f754d6a5936506b4a47536b"
    "3553566c7065596d5a71626e4a32656e3643686f714f6b7061616e714b6d717136797472712b7773624b7a744c5732743769357572753876"
    "62362f774d484377385446787366497963724c7a4d334f7a3944523074505531646258324e6e6132397a6433742f6734654c6a354f586d35"
    "2b6a70367576733765377638504879382f5431397666342b6672372f50332b2f773d3d220d0a7d";
constexpr const char* kSynthId = "test.synth.clap";
constexpr const char* kInstrumentId = "test.instrument";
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
    auto& fx = plugintest::introspect(*h.inst);
    fx.reset();
    // A file of several plug-ins: only the presets that name this one (sp16plugins 8.1).
    auto idx = BundledPresets::index(h.reg, plugintest::behaviourFixture(), "test.synth.clap");
    // The same presets from a file that holds this plug-in alone: also those that name none.
    fx.onePlugin = true;
    auto alone = BundledPresets::index(h.reg, plugintest::behaviourFixture(), "test.synth.clap");
    fx.onePlugin = false;
    ::unsetenv("FIXTURE_PRESET_DIR");
    REQUIRE(idx);
    CHECK(idx.value().presets().size() == 1); // Loud
    CHECK(idx.value().find("Any") == nullptr);
    CHECK(idx.value().find("Deep") == nullptr);
    REQUIRE(alone);
    CHECK(alone.value().presets().size() == 3); // Loud, Any, Deep
    CHECK(alone.value().find("Any") != nullptr);
    CHECK(alone.value().find("Deep") != nullptr);
    CHECK(alone.value().find("Other") == nullptr);
    const auto* loud = idx.value().find("Loud");
    REQUIRE(loud != nullptr);
    CHECK(loud->kind == CLAP_PRESET_DISCOVERY_LOCATION_FILE);
    CHECK(loud->location == t.path + "/loud.tsyp");
    CHECK(loud->creators == std::vector<std::string> {"fixture"});
    CHECK(idx.value().find("Other") == nullptr);
    CHECK(idx.value().find("Ignored") == nullptr);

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
    { // the ids of what it holds (a file that is not a state is none)
        std::ofstream(t.path + "/states/notes.txt") << "x";
        const auto ids = store.ids();
        REQUIRE(ids.size() == 1);
        CHECK(ids[0] == id.value());
        CHECK(StateStore(t.path + "/none").ids().empty());
    }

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

TEST_CASE("presets: a bundled preset's reference names it back", "[plugin][presets]")
{
    Hosted h(plugintest::exampleSynth(), kSynth);
    auto idx = BundledPresets::index(h.reg, plugintest::exampleSynth(), kSynth);
    REQUIRE(idx);
    const auto* pad = idx.value().find("Soft Pad");
    REQUIRE(pad != nullptr);
    CHECK(pad->inPlugin());
    CHECK(plugin::clap::presetRef(*pad) == "plugin:pad");
    CHECK(idx.value().findRef("plugin:pad") == pad);
    CHECK(idx.value().findRef("plugin:nope") == nullptr);

    std::uint32_t kind = 99;
    std::string location, key;
    REQUIRE(plugin::clap::parsePresetRef("plugin:pad", kind, location, key));
    CHECK(kind == CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN);
    CHECK(key == "pad");
    CHECK(location.empty());
    // A file location with '#' and '%' in it, and a key: they come back as they were.
    const auto ref = plugin::clap::presetRef(CLAP_PRESET_DISCOVERY_LOCATION_FILE, "/p/a#b%c.tsyp", "k#1");
    CHECK(ref == "file:/p/a%23b%25c.tsyp#k%231");
    REQUIRE(plugin::clap::parsePresetRef(ref, kind, location, key));
    CHECK(kind == CLAP_PRESET_DISCOVERY_LOCATION_FILE);
    CHECK(location == "/p/a#b%c.tsyp");
    CHECK(key == "k#1");
    CHECK_FALSE(plugin::clap::parsePresetRef("", kind, location, key));
    CHECK_FALSE(plugin::clap::parsePresetRef("file:/no/key", kind, location, key));
    CHECK_FALSE(plugin::clap::parsePresetRef("file:#k", kind, location, key));
    CHECK_FALSE(plugin::clap::parsePresetRef("plugin:%zz", kind, location, key));
    CHECK_FALSE(plugin::clap::parsePresetRef("user:Bass", kind, location, key));
}

TEST_CASE("user presets: a file PR #16 wrote loads; a save writes the same bytes", "[plugin][presets][v1]")
{
    TempDir t("clap-v1-presets");
    const UserPresets presets(t.path + "/Presets/Plugins");
    // The folder: the plug-in id's sha256 in hex (computed apart from the code under test).
    CHECK(presets.folderOf(kSynthId) ==
          t.path + "/Presets/Plugins/ad6028b78aee29d71c76cc6f3d5bdc7b6ea0ff59f645c91449689d35fb6f4dee");
    CHECK(presets.folderOf(kInstrumentId) ==
          t.path + "/Presets/Plugins/ed8fc6022779fa75441f9b191ed3a6bea9969264fe1e5712eec645fcd5833b72");

    // A clap.state plug-in: read back (the name's case ignored) and loaded.
    const std::string v1Synth = fromHex(kV1Synth);
    writeAll(presets.folderOf(kSynthId) + "/p-Warm Pad.preset", v1Synth);
    CHECK(presets.names(kSynthId) == std::vector<std::string> {"Warm Pad"});
    auto state = presets.read(kSynthId, "warm pad");
    REQUIRE(state);
    CHECK(state.value() == synthState(0.75));
    {
        DsoRegistry reg;
        auto inst = Instance::create(reg, plugintest::behaviourFixture(), kSynthId, Role::Instrument);
        REQUIRE(inst);
        REQUIRE(inst.value()->loadState(state.value()));
        CHECK(inst.value()->value(1) == 0.75);
    }
    // The same state saved here: PR #16's bytes, in the file and from encode().
    CHECK(UserPresets::encode(kSynthId, synthState(0.75)) == v1Synth);
    auto saved = presets.save(kSynthId, "Second", synthState(0.75), false);
    REQUIRE(saved);
    CHECK(saved.value());
    CHECK(readAll(presets.folderOf(kSynthId) + "/p-Second.preset") == v1Synth);

    // A plug-in without clap.state: its params-v1 text, as is.
    const std::string v1Params = fromHex(kV1Params);
    writeAll(presets.folderOf(kInstrumentId) + "/p-Loud.preset", v1Params);
    auto params = presets.read(kInstrumentId, "Loud");
    REQUIRE(params);
    CHECK(text(params.value()) == "params-v1:[[42, 60.0]]");
    {
        DsoRegistry reg;
        auto inst = Instance::create(reg, plugintest::effectFixture(), kInstrumentId, Role::Instrument);
        REQUIRE(inst);
        REQUIRE(inst.value()->loadState(params.value())); // inactive: a main-thread flush
        CHECK(inst.value()->value(42) == 60.0);
        auto again = inst.value()->saveState();
        REQUIRE(again);
        CHECK(UserPresets::encode(kInstrumentId, again.value()) == v1Params);
    }
    REQUIRE(presets.save(kInstrumentId, "Loud 2", bytes("params-v1:[[42, 60.0]]"), false));
    CHECK(readAll(presets.folderOf(kInstrumentId) + "/p-Loud 2.preset") == v1Params);

    // Every escape juce's writer makes, both ways.
    const std::string v1Escapes = fromHex(kV1Escapes);
    const std::string oddId = "org.example.\"q\"\\p\tx\x01\x7f\xC3\xA9";
    std::vector<std::byte> all;
    for (int b = 0; b < 256; ++b)
        all.push_back(static_cast<std::byte>(b));
    CHECK(UserPresets::encode(oddId, all) == v1Escapes);
    auto back = UserPresets::decode(v1Escapes, oddId);
    REQUIRE(back);
    CHECK(back.value() == all);
}

TEST_CASE("user presets: names, case, a lock on the folder; damaged and foreign files are refused", "[plugin][presets]")
{
    TempDir t("clap-user-presets");
    const UserPresets presets(t.path + "/Presets/Plugins");

    // The project-name rule and at most 220 bytes.
    CHECK(UserPresets::nameError("Bass 1").empty());
    CHECK(UserPresets::nameError("Caf\xC3\xA9").empty());
    for (const char* bad : {"", "../escape", "a/b", "a\\b", ".hidden", "trailing ", "what?", "tab\tname"})
    {
        INFO(bad);
        CHECK_FALSE(UserPresets::nameError(bad).empty());
        CHECK_FALSE(presets.save(kSynthId, bad, synthState(1.0), true));
    }
    CHECK_FALSE(UserPresets::nameError(std::string(65, 'a')).empty());
    std::string wide;
    for (int k = 0; k < 55; ++k)
        wide += "\xF0\x9F\x8E\xB9"; // 4 bytes each: 220
    CHECK(UserPresets::nameError(wide).empty());
    CHECK(UserPresets::nameError(wide + "\xF0\x9F\x8E\xB9") == "The name is too long"); // 56 code points, 224 bytes
    std::error_code ec;
    CHECK_FALSE(fs::exists(t.path + "/Presets/escape", ec));
    CHECK_FALSE(fs::exists(t.path + "/Presets/Plugins/escape.preset", ec));

    // Saved, listed, read; another case of the name is the same preset (it keeps the name's first case).
    auto first = presets.save(kSynthId, "Bass", synthState(0.5), false);
    REQUIRE(first);
    CHECK(first.value());
    REQUIRE(presets.save(kSynthId, "Arp", synthState(0.25), false));
    CHECK(presets.names(kSynthId) == std::vector<std::string> {"Arp", "Bass"});
    CHECK(presets.exists(kSynthId, "BASS"));
    auto ask = presets.save(kSynthId, "bass", synthState(1.5), false);
    REQUIRE(ask);
    CHECK_FALSE(ask.value()); // REPLACE PRESET first
    CHECK(presets.read(kSynthId, "Bass").value() == synthState(0.5));
    REQUIRE(presets.save(kSynthId, "bass", synthState(1.5), true));
    CHECK(presets.names(kSynthId) == std::vector<std::string> {"Arp", "Bass"});
    CHECK(presets.read(kSynthId, "BASS").value() == synthState(1.5));
    CHECK(presets.pathOf(kSynthId, "bAsS") == presets.folderOf(kSynthId) + "/p-Bass.preset");
    CHECK(presets.names("some.other.plugin").empty()); // per plug-in

    // Another writer holds the folder: the save is refused, nothing changes.
    {
        auto held = base::os::FolderLock::acquire(presets.folderOf(kSynthId));
        REQUIRE(held);
        auto r = presets.save(kSynthId, "Arp", synthState(2.0), true);
        REQUIRE_FALSE(r);
        CHECK(r.error().message == "Cannot lock the preset folder");
    }
    CHECK(presets.read(kSynthId, "Arp").value() == synthState(0.25));
    REQUIRE(presets.save(kSynthId, "Arp", synthState(2.0), true)); // released
    // No temporary file is left, and none is listed.
    for (const auto& e : fs::directory_iterator(presets.folderOf(kSynthId)))
        CHECK(e.path().extension() == ".preset");

    // Damaged or foreign files are refused; a file with other members and spacing (what JSON allows) is read.
    const std::string dir = presets.folderOf(kSynthId);
    const std::string good = UserPresets::encode(kSynthId, synthState(0.75));
    const auto refused = [&](const std::string& name, const std::string& body, const std::string& why)
    {
        INFO(name << ": " << body);
        writeAll(dir + "/p-" + name + ".preset", body);
        auto r = presets.read(kSynthId, name);
        REQUIRE_FALSE(r);
        CHECK(r.error().message == why);
    };
    refused("Cut", good.substr(0, good.size() - 3), "The preset is damaged");
    refused("Trailing", good + "x", "The preset is damaged");
    refused("Empty", "", "The preset is damaged");
    refused("Array", "[1, 2]", "The preset is damaged");
    refused("Version2", "{\"version\": 2, \"pluginId\": \"test.synth.clap\", \"state\": \"VFNZMQAAAAAAAOg/\"}",
            "The preset is of an unknown kind");
    refused("VersionText", "{\"version\": \"1\", \"pluginId\": \"test.synth.clap\", \"state\": \"VFNZMQAAAAAAAOg/\"}",
            "The preset is of an unknown kind");
    refused("Version1.0", "{\"version\": 1.0, \"pluginId\": \"test.synth.clap\", \"state\": \"VFNZMQAAAAAAAOg/\"}",
            "The preset is of an unknown kind");
    refused("NoState", "{\"version\": 1, \"pluginId\": \"test.synth.clap\", \"state\": \"\"}", "The preset is damaged");
    refused("NumberState", "{\"version\": 1, \"pluginId\": \"test.synth.clap\", \"state\": 5}",
            "The preset is damaged");
    refused("BadBase64", "{\"version\": 1, \"pluginId\": \"test.synth.clap\", \"state\": \"VFNZ*QAA\"}",
            "The preset is damaged");
    refused("ShortBase64", "{\"version\": 1, \"pluginId\": \"test.synth.clap\", \"state\": \"VFNZMQA\"}",
            "The preset is damaged");
    // A preset of another plug-in, copied into this one's folder.
    writeAll(dir + "/p-Foreign.preset", fromHex(kV1Params));
    auto foreign = presets.read(kSynthId, "Foreign");
    REQUIRE_FALSE(foreign);
    CHECK(foreign.error().message == "The preset is for another plug-in");
    writeAll(dir + "/p-Loose.preset", "  {\"extra\": [1, {\"a\": null}, true],\n\"state\":\"VFNZMQAAAAAAAOg/\" ,"
                                      "\"pluginId\" : \"test.synth.clap\", \"version\":1}\n");
    auto loose = presets.read(kSynthId, "Loose");
    REQUIRE(loose);
    CHECK(loose.value() == synthState(0.75));
    CHECK_FALSE(presets.read(kSynthId, "Nothing"));

    // A library without a folder saves nothing.
    const UserPresets none("");
    CHECK_FALSE(none.save(kSynthId, "Bass", synthState(1.0), true));
    CHECK(none.names(kSynthId).empty());
}
