// PRESETS of a PLUGIN track (app/PluginPresets over PluginHost::presetSlot, the view "plugin.presets" of
// app/views/track/PluginPage.cpp) over real plug-ins: the list (USER, then FACTORY, or INIT when there is no bundled
// preset), a user preset saved with a knob turn still queued for the audio thread and found again from another track
// and another project, REPLACE for an existing name (case ignored), a bundled preset, a user preset and INIT each
// loaded on a fresh instance as one undo step (undo and redo bring the states back, the preset reference with them),
// a list that refuses to act on another plug-in, a project without a bundle (the states held until its first SAVE),
// and SAVE AS, after which undo finds the states it brings back in the new bundle.
#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/PluginHost.h"
#include "app/UiRouter.h"
#include "app/views/track/TrackShared.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "domain/PluginState.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "gui/screens/plugin/PluginPresets.h"
#include "model/Project.h"
#include "params/Params.h"
#include "plugin/clap/StateFiles.h"
#include "plugin/clap/UserPresets.h"
#include "services/store/Bundle.h"
#include "unit/plugin/PluginTestUtil.h"

#include "SynthCore.h"

#include <catch_amalgamated.hpp>

#include <cstdlib>
#include <filesystem>
#include <fstream>

#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
namespace
{
namespace fs = std::filesystem;
using gui::screens::PluginPresetItem;
using gui::screens::PluginPresetSource;
using Kind = PluginPresetItem::Kind;
using Saved = PluginPresetSource::Saved;
constexpr const char* kSynth = "org.freesp16.example-synth";
constexpr const char* kTestSynth = "test.synth.clap";

void makePlugin(edit::CommandBus& bus, app::EngineHost& audio, int track, const std::string& id)
{
    bus.execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                 base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{track}),
                                                 static_cast<double>(model::TrackType::Plugin)));
    audio.engine().router().setTrackParam(0, track, engine::notes::TrackField::Type,
                                          static_cast<float>(model::TrackType::Plugin));
    REQUIRE(domain::plugins::setTrackPlugin(bus, 0, track, id, id));
}

struct Rig
{
    fs::path dir = fs::path(base::os::tempDirectory()) / ("plugin-presets-" + std::to_string(base::os::processId()));
    fs::path clapDir = dir / "clap", bundle = dir / "Song.sixteen", presets = dir / "Presets" / "Plugins";
    plugin::clap::DsoRegistry libraries;
    app::EngineHost engine{2, 0, 44100.0};
    edit::CommandBus ownBus;
    edit::CommandBus* bus = &ownBus;
    std::function<fs::path()> where = [this] { return bundle; };
    explicit Rig(bool fresh = true)
    {
        if (fresh)
            fs::remove_all(dir);
        fs::create_directories(clapDir);
        fs::create_directories(bundle);
        std::error_code ec;
        fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_behaviour_fixture.clap", clapDir / "synth.clap", ec);
        fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "sp16_example_synth.clap", clapDir / "example.clap", ec);
    }
    std::unique_ptr<app::PluginHost> host()
    {
        app::PluginHost::Options o;
        plugintest::setProbe(o.scan, CLAP_PROBE_TOOL);
        o.scan.workDir = dir.string();
        o.searchPaths = {clapDir.string()};
        o.background = false;
        o.autosaveMs = 1u << 30; // only the saves the test asks for
        o.presetsFolder = presets.string();
        o.sessionFolder = (dir / "session").string();
        return std::make_unique<app::PluginHost>(libraries, engine.bridge(), 44100.0, *bus, where, o);
    }
    void blocks(int n = 2)
    {
        for (int k = 0; k < n; ++k)
            engine.engine().processBlock();
    }
    const model::PluginInstrument& slot(int track = 0) const
    {
        return bus->project().scenes[0].tracks[static_cast<std::size_t>(track)].plugin;
    }
};

// The Track area's PLUGIN parts over a host, as the GUI reaches them.
struct Page
{
    app::AppContext ctx;
    std::unique_ptr<app::track::Shared> shared;
    std::unique_ptr<app::UiRouter> router;
    Page(edit::CommandBus& bus, app::PluginHost& host)
    {
        ctx.bus = &bus;
        ctx.plugins = &host;
        shared = std::make_unique<app::track::Shared>(ctx);
        router = std::make_unique<app::UiRouter>();
        app::track::registerPlugins(*router, *shared);
        app::track::registerPluginPage(*router, *shared);
    }
    ~Page() { router.reset(); }
    PluginPresetSource& source() const
    {
        const auto* v = static_cast<const gui::screens::PluginPresetsView*>(router->view("plugin.presets"));
        REQUIRE(v != nullptr);
        REQUIRE(v->source != nullptr);
        return *v->source;
    }
    bool command(std::string_view id, int a = 0, int b = 0, int c = 0) const { return router->command({id, a, b, c}); }
};

std::vector<PluginPresetItem> listOf(PluginPresetSource& s, std::uint64_t& token)
{
    std::vector<PluginPresetItem> out;
    REQUIRE(s.list(out, token));
    return out;
}
int indexOf(const std::vector<PluginPresetItem>& items, std::string_view name)
{
    for (std::size_t i = 0; i < items.size(); ++i)
        if (items[i].name == name)
            return static_cast<int>(i);
    return -1;
}
plugin::clap::Instance& live(app::PluginHost& host, int track = 0)
{
    auto* node = host.tracks().node(0, track);
    REQUIRE(node != nullptr);
    return node->instance();
}
// A preset load's swap: the old instance lets go at its next block, the new one is installed in its place.
void settle(Rig& rig, app::PluginHost& host, std::uint32_t& now)
{
    for (int k = 0; k < 3; ++k)
    {
        rig.blocks();
        host.frame(now += 16, 0, -1);
    }
}
// A state's value of parameter `id`, read back through a fresh inactive instance of the plug-in.
double valueIn(plugin::clap::DsoRegistry& reg, const std::string& path, const char* pluginId,
               const std::vector<std::byte>& state, clap_id id)
{
    auto inst = plugin::clap::Instance::create(reg, path, pluginId, plugin::clap::Role::Instrument);
    REQUIRE(inst);
    REQUIRE(inst.value()->loadState(state));
    return inst.value()->value(id);
}
} // namespace

TEST_CASE("plugin presets: USER A to Z, then FACTORY; INIT when the plug-in has parameters but no bundled preset",
          "[app][plugin][presets]")
{
    Rig rig;
    auto host = rig.host();
    Page page(*rig.bus, *host);
    std::vector<PluginPresetItem> items;
    std::uint64_t token = 0;
    CHECK_FALSE(page.source().list(items, token)); // a SAMPLE track: no plug-in

    makePlugin(*rig.bus, rig.engine, 0, kSynth);
    host->frame(0, 0, -1);
    items = listOf(page.source(), token);
    REQUIRE(items.size() == 3);
    CHECK(items[0].name == "Init");
    CHECK(items[1].name == "Soft Pad");
    CHECK(items[2].name == "Bright Lead");
    for (const auto& it : items)
    {
        CHECK(it.kind == Kind::Factory);
        CHECK_FALSE(it.current);
    }
    std::string why;
    REQUIRE(page.source().save(token, "Zed", false, why) == Saved::Done);
    REQUIRE(page.source().save(token, "alpha", false, why) == Saved::Done);
    items = listOf(page.source(), token);
    REQUIRE(items.size() == 5);
    CHECK(items[0].name == "alpha"); // A to Z, ASCII case ignored (presets::PresetFiles::names)
    {
        // The PRESET card: the slot names the preset saved last, unmodified (the state it records is the file's).
        gui::PresetInfo info;
        REQUIRE(page.source().info(info));
        CHECK(info.name == "alpha");
        CHECK(info.origin == gui::PresetKind::User);
        CHECK_FALSE(info.modified);
        CHECK(info.target == "EXAMPLE SYNTH");
        CHECK(items[0].current);
        CHECK(rig.bus->undoLabel() == "SAVE PRESET");
    }
    CHECK(items[0].kind == Kind::User);
    CHECK(items[1].name == "Zed");
    CHECK(items[2].name == "Init");
    CHECK(items[2].kind == Kind::Factory);

    // A plug-in without bundled presets (the behaviour fixture, no preset folder set): INIT. (The page's source
    // follows the selected track, track 1 without a shell: track 2's slot directly.)
    makePlugin(*rig.bus, rig.engine, 1, kTestSynth);
    host->frame(16, 0, -1);
    {
        auto slot = host->presetSlot(0, 1);
        REQUIRE(slot != nullptr);
        auto entries = host->presets().entries(*slot);
        REQUIRE(entries.size() == 1);
        CHECK(entries[0].kind == app::PluginPresets::Entry::Kind::Init);
        CHECK(entries[0].name == "INIT (parameter defaults)");
    }
    // …and its FILE presets when it has some: listed, no INIT.
    const fs::path files = rig.dir / "tsyp";
    fs::create_directories(files);
    std::ofstream(files / "loud.tsyp") << "name=Loud\nplugin=test.synth.clap\ngain=1.75\n";
    ::setenv("FIXTURE_PRESET_DIR", files.c_str(), 1);
    {
        auto slot = host->presetSlot(0, 1);
        auto entries = host->presets().entries(*slot);
        ::unsetenv("FIXTURE_PRESET_DIR");
        REQUIRE(entries.size() == 1);
        CHECK(entries[0].kind == app::PluginPresets::Entry::Kind::Factory);
        CHECK(entries[0].name == "Loud");
        CHECK(entries[0].ref == "file:" + (files / "loud.tsyp").string() + "#");
    }
    fs::remove_all(rig.dir);
}

TEST_CASE("plugin presets: a bundled preset loads on a fresh instance as one undo step; undo brings the turn back",
          "[app][plugin][presets][undo]")
{
    Rig rig;
    auto host = rig.host();
    Page page(*rig.bus, *host);
    makePlugin(*rig.bus, rig.engine, 0, kSynth);
    std::uint32_t now = 0;
    host->frame(now, 0, -1);
    auto* before = host->tracks().node(0, 0);
    REQUIRE(before != nullptr);
    before->retain(); // looked at after it is replaced
    // A knob turn still queued (no block) when the preset is chosen: it is in the state undo brings back.
    REQUIRE(page.command("plugin.turn", 1, 10, 0)); // Cutoff
    const double turned = live(*host).value(sp16example::Cutoff);
    CHECK(turned == Catch::Approx(4000.0 + 10 * 159.0));
    std::uint64_t token = 0;
    auto items = listOf(page.source(), token);
    const int pad = indexOf(items, "Soft Pad");
    REQUIRE(pad >= 0);
    const auto undoDepth = rig.bus->history().undoDepth();
    std::string why;
    REQUIRE(page.source().load(token, static_cast<std::size_t>(pad), why));
    CHECK(rig.bus->history().undoDepth() == undoDepth + 1); // one step
    CHECK(rig.bus->undoLabel() == "LOAD PRESET");
    CHECK(rig.slot().preset == "plugin:pad");
    const std::string padState = rig.slot().state;
    CHECK(padState.rfind("sha256:", 0) == 0);
    settle(rig, *host, now);
    auto* after = host->tracks().node(0, 0);
    REQUIRE(after != nullptr);
    REQUIRE(host->tracks().live(0, 0));
    CHECK(after != before); // the fresh instance it was tried on; the old one never got the preset
    CHECK(before->instance().value(sp16example::Attack) == 5.0);
    before->release();
    CHECK(after->instance().value(sp16example::Attack) == 600.0);
    CHECK(after->instance().value(sp16example::Wave) == 2.0);
    CHECK(host->tracks().ref(0, 0)->presetRef == "plugin:pad");
    CHECK(host->tracks().ref(0, 0)->stateFile == padState); // in the store already
    host->frame(now += 16, 0, -1);
    CHECK(host->tracks().node(0, 0) == after); // the project change does not mount it again
    CHECK(rig.slot().mark.name == "Soft Pad"); // the PRESET card's name, origin and snapshot
    CHECK(rig.slot().mark.origin == model::PresetOrigin::Factory);
    CHECK(rig.slot().mark.snapshot == padState);
    gui::PresetInfo info;
    REQUIRE(page.source().info(info));
    CHECK(info.name == "Soft Pad");
    CHECK_FALSE(info.modified);
    items = listOf(page.source(), token);
    CHECK(items[static_cast<std::size_t>(indexOf(items, "Soft Pad"))].current);
    CHECK_FALSE(items[static_cast<std::size_t>(indexOf(items, "Init"))].current);

    // Undo: the state from before (with the queued turn), mounted again; redo: the preset.
    REQUIRE(rig.bus->undo());
    CHECK(rig.slot().preset.empty());
    CHECK(rig.slot().state != padState);
    CHECK_FALSE(rig.slot().state.empty());
    settle(rig, *host, now);
    REQUIRE(host->tracks().live(0, 0));
    CHECK(live(*host).value(sp16example::Cutoff) == Catch::Approx(turned));
    CHECK(live(*host).value(sp16example::Attack) == 5.0);
    REQUIRE(rig.bus->redo());
    settle(rig, *host, now);
    CHECK(rig.slot().preset == "plugin:pad");
    CHECK(rig.slot().state == padState);
    CHECK(live(*host).value(sp16example::Attack) == 600.0);
    CHECK(host->tracks().ref(0, 0)->presetRef == "plugin:pad");
    // A turn after it: the card says modified ("*").
    REQUIRE(page.command("plugin.turn", 1, 3, 0));
    settle(rig, *host, now);
    REQUIRE(page.source().info(info));
    CHECK(info.name == "Soft Pad");
    CHECK(info.modified);
    fs::remove_all(rig.dir);
}

TEST_CASE("plugin presets: a user preset keeps a queued turn; other tracks and projects find it; REPLACE; undo",
          "[app][plugin][presets][user]")
{
    {
        Rig rig;
        auto host = rig.host();
        Page page(*rig.bus, *host);
        makePlugin(*rig.bus, rig.engine, 0, kSynth);
        makePlugin(*rig.bus, rig.engine, 1, kSynth);
        host->frame(0, 0, -1);
        std::uint64_t token = 0;
        listOf(page.source(), token);
        // Saved right after a turn, no block in between: the file has the turn.
        REQUIRE(live(*host).setValue(sp16example::Release, 3210.0));
        std::string why;
        REQUIRE(page.source().save(token, "Long Tail", false, why) == Saved::Done);
        const auto& users = host->presets().users();
        auto st = users.read(kSynth, "Long Tail");
        REQUIRE(st);
        CHECK(valueIn(rig.libraries, (rig.clapDir / "example.clap").string(), kSynth, st.value(),
                      sp16example::Release) == 3210.0);
        CHECK(fs::is_regular_file(rig.presets / "af5c8c3c9f03d12fad0947f007b1f1a5c35b3e62209a2e08fb745b3aba419cb7" /
                                  "p-Long Tail.preset"));
        // Another name case is the same preset: REPLACE PRESET first, then replaced.
        REQUIRE(live(*host).setValue(sp16example::Release, 2500.0));
        CHECK(page.source().save(token, "long tail", false, why) == Saved::Exists);
        REQUIRE(page.source().save(token, "long tail", true, why) == Saved::Done);
        CHECK(valueIn(rig.libraries, (rig.clapDir / "example.clap").string(), kSynth,
                      users.read(kSynth, "Long Tail").value(), sp16example::Release) == 2500.0);
        CHECK(users.names(kSynth) == std::vector<std::string>{"Long Tail"});
        CHECK_FALSE(page.source().validateName("../escape").empty());
        CHECK(page.source().save(token, "../escape", false, why) == Saved::Failed);
        CHECK_FALSE(why.empty());

        // Track 2's copy of the plug-in lists it and loads it: one undo step, no preset reference.
        auto slot = host->presetSlot(0, 1);
        REQUIRE(slot != nullptr);
        auto entries = host->presets().entries(*slot);
        REQUIRE(entries.size() == 4);
        CHECK(entries[0].name == "Long Tail");
        REQUIRE(host->presets().load(*slot, entries[0]));
        std::uint32_t now = 0;
        settle(rig, *host, now);
        CHECK(live(*host, 1).value(sp16example::Release) == 2500.0);
        CHECK(rig.slot(1).preset.empty());
        CHECK_FALSE(rig.slot(1).state.empty());
        REQUIRE(rig.bus->undo());
        settle(rig, *host, now);
        CHECK(live(*host, 1).value(sp16example::Release) == 200.0);
        CHECK(live(*host, 0).value(sp16example::Release) == 2500.0); // track 1 untouched
    }
    {
        // Another project (its own bus and bundle), the same library.
        Rig other(false);
        other.bundle = other.dir / "Other.sixteen";
        fs::create_directories(other.bundle);
        auto host = other.host();
        Page page(*other.bus, *host);
        makePlugin(*other.bus, other.engine, 0, kSynth);
        host->frame(0, 0, -1);
        std::uint64_t token = 0;
        auto items = listOf(page.source(), token);
        REQUIRE(indexOf(items, "Long Tail") == 0);
        CHECK(items[0].kind == Kind::User);
        std::string why;
        REQUIRE(page.source().load(token, 0, why));
        std::uint32_t now = 0;
        settle(other, *host, now);
        CHECK(live(*host).value(sp16example::Release) == 2500.0);
        fs::remove_all(other.dir);
    }
}

TEST_CASE("plugin presets: INIT gives the parameters' defaults as one undo step", "[app][plugin][presets][init]")
{
    Rig rig;
    auto host = rig.host();
    Page page(*rig.bus, *host);
    makePlugin(*rig.bus, rig.engine, 0, kTestSynth);
    host->frame(0, 0, -1);
    REQUIRE(live(*host).setValue(1, 1.7)); // Gain
    rig.blocks();
    std::uint64_t token = 0;
    auto items = listOf(page.source(), token);
    REQUIRE(items.size() == 1);
    CHECK(items[0].kind == Kind::Init);
    std::string why;
    REQUIRE(page.source().load(token, 0, why));
    CHECK(rig.bus->undoLabel() == "INIT PRESET");
    std::uint32_t now = 0;
    settle(rig, *host, now); // (it was processing: it lets go at the next block)
    CHECK(live(*host).value(1) == 1.0);
    CHECK(rig.slot().preset.empty());
    REQUIRE(rig.bus->undo());
    settle(rig, *host, now);
    CHECK(live(*host).value(1) == Catch::Approx(1.7));
    REQUIRE(rig.bus->redo());
    settle(rig, *host, now);
    CHECK(live(*host).value(1) == 1.0);
    fs::remove_all(rig.dir);
}

TEST_CASE("plugin presets: a list made for one plug-in does not act on another", "[app][plugin][presets]")
{
    Rig rig;
    auto host = rig.host();
    Page page(*rig.bus, *host);
    makePlugin(*rig.bus, rig.engine, 0, kSynth);
    host->frame(0, 0, -1);
    std::uint64_t token = 0;
    auto items = listOf(page.source(), token);
    REQUIRE(domain::plugins::setTrackPlugin(*rig.bus, 0, 0, kTestSynth, kTestSynth));
    host->frame(16, 0, -1);
    std::string why;
    CHECK_FALSE(page.source().load(token, 1, why));
    CHECK(why == "Plugin selection changed");
    CHECK(page.source().save(token, "Mine", false, why) == Saved::Failed);
    CHECK(why == "Plugin selection changed");
    CHECK(host->presets().users().names(kTestSynth).empty());
    // A newer list of the same plug-in makes the old token stale too.
    std::uint64_t again = 0;
    listOf(page.source(), again);
    CHECK(again != token);
    CHECK_FALSE(page.source().load(token, 0, why));
    fs::remove_all(rig.dir);
}

TEST_CASE("plugin presets: a project without a bundle keeps the states in the session; undo works, also after its "
          "first SAVE",
          "[app][plugin][presets][unsaved]")
{
    Rig rig;
    app::Document::Config dc;
    dc.dataDir = rig.dir / "data";
    dc.resume = false;
    app::Document doc(dc);
    doc.start(0);
    REQUIRE(doc.bundle().empty()); // never saved
    rig.bus = &doc.bus();
    rig.where = [&doc] { return doc.bundle(); };
    auto host = rig.host();
    host->attach(doc);
    Page page(*rig.bus, *host);
    makePlugin(*rig.bus, rig.engine, 0, kSynth);
    host->frame(0, 0, -1);
    REQUIRE(live(*host).setValue(sp16example::Cutoff, 777.0));
    std::uint64_t token = 0;
    auto items = listOf(page.source(), token);
    std::string why;
    REQUIRE(page.source().load(token, static_cast<std::size_t>(indexOf(items, "Bright Lead")), why));
    std::uint32_t now = 0;
    settle(rig, *host, now);
    CHECK(live(*host).value(sp16example::Cutoff) == 9000.0);
    const std::string lead = rig.slot().state;
    REQUIRE(rig.bus->undo());
    const std::string mine = rig.slot().state;
    settle(rig, *host, now);
    REQUIRE(host->tracks().live(0, 0));
    CHECK(live(*host).value(sp16example::Cutoff) == 777.0); // from the session store
    REQUIRE(rig.bus->redo());
    settle(rig, *host, now);
    CHECK(live(*host).value(sp16example::Cutoff) == 9000.0);

    // The first SAVE: the bundle gets the state the project names; the one undo brings back stays in the session
    // store, so undo works after it too.
    REQUIRE(doc.save().ok());
    const plugin::clap::StateStore bundle((doc.bundle() / "plugins").string());
    CHECK(bundle.get(lead));
    CHECK_FALSE(bundle.get(mine));
    CHECK(host->store().get(mine));
    REQUIRE(rig.bus->undo());
    settle(rig, *host, now);
    CHECK(live(*host).value(sp16example::Cutoff) == 777.0);
    host->detach(doc);
    fs::remove_all(rig.dir);
}
TEST_CASE("plugin presets: after SAVE AS, undo of a preset load and a plug-in kept under another type find their "
          "states in the new bundle",
          "[app][plugin][presets][undo][save]")
{
    Rig rig;
    app::Document::Config dc;
    dc.dataDir = rig.dir / "data";
    dc.resume = false;
    app::Document doc(dc);
    doc.start(0);
    rig.bus = &doc.bus();
    rig.where = [&doc] { return doc.bundle(); };
    auto host = rig.host();
    host->attach(doc);
    Page page(*rig.bus, *host);
    makePlugin(*rig.bus, rig.engine, 0, kSynth);
    makePlugin(*rig.bus, rig.engine, 1, kSynth);
    std::uint32_t now = 0;
    host->frame(now, 0, -1);
    REQUIRE(doc.save().ok()); // a bundle
    // Track 1: a turn, then a bundled preset (the project names the preset's state; undo the turn's).
    REQUIRE(live(*host).setValue(sp16example::Cutoff, 777.0));
    std::uint64_t token = 0;
    auto items = listOf(page.source(), token);
    std::string why;
    REQUIRE(page.source().load(token, static_cast<std::size_t>(indexOf(items, "Bright Lead")), why));
    settle(rig, *host, now);
    // Track 2: a turn saved, then the track made a SAMPLE track (its plug-in kept under that type).
    REQUIRE(live(*host, 1).setValue(sp16example::Cutoff, 555.0));
    settle(rig, *host, now);
    REQUIRE(doc.save().ok());
    rig.bus->execute(std::make_unique<edit::SetParam>(params::ParamId::TrackType,
                                                      base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{1}),
                                                      static_cast<double>(model::TrackType::Sample)));
    settle(rig, *host, now);
    REQUIRE_FALSE(host->tracks().mounted(0, 1));

    REQUIRE(doc.saveAs(doc.projectsDir() / "Copy.sixteen").ok());
    REQUIRE(rig.bus->undo()); // track 2: PLUGIN again, its state from the copy's store
    settle(rig, *host, now);
    REQUIRE(host->tracks().live(0, 1));
    CHECK(live(*host, 1).value(sp16example::Cutoff) == 555.0);
    REQUIRE(rig.bus->undo()); // track 1: the preset load undone, the turn back
    settle(rig, *host, now);
    REQUIRE(host->tracks().live(0, 0));
    CHECK(live(*host).value(sp16example::Cutoff) == 777.0);
    host->detach(doc);
    fs::remove_all(rig.dir);
}
TEST_CASE("plugin presets: CREATE NEW takes none of the project before's states into the new bundle",
          "[app][plugin][presets][unsaved][save]")
{
    Rig rig;
    app::Document::Config dc;
    dc.dataDir = rig.dir / "data";
    dc.resume = false;
    app::Document doc(dc);
    doc.start(0);
    rig.bus = &doc.bus();
    rig.where = [&doc] { return doc.bundle(); };
    auto host = rig.host();
    host->attach(doc);
    Page page(*rig.bus, *host);
    makePlugin(*rig.bus, rig.engine, 0, kSynth);
    std::uint32_t now = 0;
    host->frame(now, 0, -1);
    // A project never saved: a preset load holds two states in memory, and a turn after it is not saved yet.
    REQUIRE(live(*host).setValue(sp16example::Cutoff, 777.0));
    std::uint64_t token = 0;
    auto items = listOf(page.source(), token);
    std::string why;
    REQUIRE(page.source().load(token, static_cast<std::size_t>(indexOf(items, "Bright Lead")), why));
    settle(rig, *host, now);
    REQUIRE(live(*host).setValue(sp16example::Cutoff, 999.0));
    rig.blocks();

    // CREATE NEW (the project before is let go): its first save runs before any UI frame saw the new project.
    const auto fresh = doc.projectsDir() / "New.sixteen";
    REQUIRE(doc.create(fresh).ok());
    const auto states = [&]
    {
        int n = 0;
        std::error_code ec;
        for (fs::directory_iterator it(fresh / "plugins", ec), end; ! ec && it != end; it.increment(ec))
            ++n;
        return n;
    };
    CHECK(states() == 0);
    settle(rig, *host, now);
    CHECK_FALSE(host->tracks().mounted(0, 0));
    REQUIRE(doc.save().ok()); // nor later: what it held went with it
    CHECK(states() == 0);
    host->detach(doc);
    fs::remove_all(rig.dir);
}
#endif
