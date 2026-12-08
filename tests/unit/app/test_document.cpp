// The open document across sessions: a new project at first start, save into Projects/, resume at the next start,
// unsaved changes autosaved at shutdown and restored at the next start, resume=0 starting fresh, a standby's checked
// write that keeps the project unsaved when it fails, and a failed save that leaves no new bundle behind.
#include "app/Document.h"

#include "edit/Commands.h"
#include "model/Project.h"
#include "params/Params.h"
#include "services/store/Bundle.h"

#include <catch_amalgamated.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <thread>

namespace fs = std::filesystem;
using params::ParamId;

namespace
{
fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / ("document-" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

app::Document::Config config(const fs::path& dir, bool resume = true)
{
    app::Document::Config c;
    c.dataDir = dir;
    c.resume = resume;
    return c;
}

void setTempo(app::Document& d, double bpm)
{
    d.bus().execute(std::make_unique<edit::SetParam>(ParamId::ProjectTempo, base::Scope::project(), bpm));
}

double tempo(app::Document& d) { return d.bus().project().settings.tempo; }
} // namespace

TEST_CASE("document: new, save, resume at the next start", "[app][document]")
{
    const auto dir = scratch("resume");
    {
        app::Document d(config(dir));
        d.start(0);
        CHECK(d.bundle().empty());
        CHECK(d.name() == "Untitled");
        setTempo(d, 133);
        REQUIRE(d.save().ok());
        CHECK(d.bundle() == dir / "Projects" / "Untitled.sixteen");
        CHECK(fs::is_regular_file(d.bundle() / "manifest.cbor"));
        CHECK_FALSE(d.bus().dirty());
        d.shutdown();
    }
    app::Document d(config(dir));
    const auto log = d.start(0);
    CHECK(d.bundle() == dir / "Projects" / "Untitled.sixteen");
    CHECK(tempo(d) == 133);
    CHECK_FALSE(d.bus().dirty());
    bool resumed = false;
    for (const auto& l : log)
        resumed = resumed || l.find("resumed") != std::string::npos;
    CHECK(resumed);

    // A second new project does not overwrite the first.
    d.newProject();
    REQUIRE(d.save().ok());
    CHECK(d.bundle() == dir / "Projects" / "Untitled 2.sixteen");
}

TEST_CASE("document: unsaved changes at shutdown come back at the next start", "[app][document]")
{
    const auto dir = scratch("autosave");
    {
        app::Document d(config(dir));
        d.start(0);
        setTempo(d, 101);
        REQUIRE(d.save().ok());
        setTempo(d, 150); // not saved
        d.shutdown();
        CHECK(fs::exists(dir / "System" / "autosave" / "Untitled.sixteen"));
    }
    {
        app::Document d(config(dir));
        d.start(0);
        CHECK(tempo(d) == 150);
        CHECK(d.bus().dirty()); // restored, not saved
        REQUIRE(d.save().ok());
        d.shutdown();
    }
    app::Document d(config(dir));
    d.start(0);
    CHECK(tempo(d) == 150);
    CHECK_FALSE(d.bus().dirty());
}

TEST_CASE("document: resume=0 starts a new project, frame() settles the resume watch", "[app][document]")
{
    const auto dir = scratch("fresh");
    {
        app::Document d(config(dir));
        d.start(0);
        setTempo(d, 90);
        REQUIRE(d.save().ok());
        d.frame(services::store::Resume::kSettleMs + 1, false);
        d.shutdown();
    }
    app::Document d(config(dir, false));
    d.start(0);
    CHECK(d.bundle().empty());
    CHECK(tempo(d) == model::Project {}.settings.tempo);
}

TEST_CASE("document: a standby writes the unsaved changes and checks it; a failed write keeps them for the next try",
          "[app][document]")
{
    const auto dir = scratch("standby");
    {
        app::Document d(config(dir));
        d.start(0);
        setTempo(d, 101);
        REQUIRE(d.save().ok());
        setTempo(d, 157); // unsaved, younger than the autosave interval
        const auto folder = dir / "System" / "autosave";
        fs::remove_all(folder);
        std::ofstream(folder) << "a file where the autosave folder goes";
        const auto failed = d.prepareStandby();
        REQUIRE_FALSE(failed.ok());
        CHECK(failed.error().message == "Could not write the unsaved changes"); // the screen's text
        CHECK(d.bus().dirty());
        CHECK(tempo(d) == 157);

        REQUIRE(fs::remove(folder));
        REQUIRE(d.prepareStandby().ok());
        CHECK(fs::exists(folder / "Untitled.sixteen"));
        d.shutdown(); // nothing left to write
    }
    app::Document d(config(dir));
    d.start(0);
    CHECK(tempo(d) == 157);
    CHECK(d.bus().dirty()); // restored, still unsaved
}

TEST_CASE("document: a save that fails leaves no new bundle behind, whatever the before-save hook wrote into it",
          "[app][document]")
{
    const auto dir = scratch("failed-save");
    app::Document d(config(dir, false));
    d.start(0);
    bool hookFails = false;
    d.setBeforeSave(
        [&hookFails](const fs::path& bundle) -> base::Result<void>
        {
            // As the plug-in host does: its states beside the project, in the bundle the save writes.
            std::error_code ec;
            fs::create_directories(bundle / "plugins", ec);
            std::ofstream(bundle / "plugins" / "state") << "x";
            if (hookFails)
                return base::Result<void>::failure("The plug-in state could not be written");
            return {};
        });
    SECTION("the hook fails a first SAVE")
    {
        hookFails = true;
        CHECK_FALSE(d.save().ok());
        CHECK_FALSE(fs::exists(dir / "Projects" / "Untitled.sixteen"));
    }
    SECTION("the hook fails a SAVE AS")
    {
        hookFails = true;
        CHECK_FALSE(d.saveAs(d.projectsDir() / "Other.sixteen").ok());
        CHECK_FALSE(fs::exists(d.projectsDir() / "Other.sixteen"));
        CHECK(d.bundle().empty()); // still the open file
    }
    SECTION("the project cannot be written (a name the save's staging folder cannot have)")
    {
        const auto bundle = d.projectsDir() / (std::string(240, 'a') + ".sixteen");
        CHECK_FALSE(d.saveAs(bundle).ok());
        CHECK_FALSE(fs::exists(bundle));
    }
    SECTION("an existing bundle keeps what it has")
    {
        REQUIRE(d.saveAs(d.projectsDir() / "Kept.sixteen").ok());
        hookFails = true;
        CHECK_FALSE(d.save().ok());
        CHECK(fs::is_regular_file(d.projectsDir() / "Kept.sixteen" / "manifest.cbor"));
    }
    d.setBeforeSave({});
}

TEST_CASE("document: a save rebuilds the companions' folder from exactly the files the hook names",
          "[app][document][d1.1]")
{
    const auto dir = scratch("companions");
    app::Document d(config(dir, false));
    d.start(0);
    const auto session = dir / "session";
    fs::create_directories(session);
    for (const char* f : {"a.clapstate", "b.clapstate"})
        std::ofstream(session / f) << f;
    std::vector<std::string> named {"a.clapstate"};
    d.setCompanions(
        [&](const model::Project&)
        {
            services::store::Folder f {"plugins", {}};
            for (const auto& n : named)
                f.files.emplace_back(n, session / n);
            return f;
        });
    REQUIRE(d.saveAs(d.projectsDir() / "Song.sixteen").ok());
    const auto store = d.bundle() / "plugins";
    CHECK(fs::is_regular_file(store / "a.clapstate"));
    CHECK_FALSE(fs::exists(store / "b.clapstate"));
    std::ofstream(store / "stray.clapstate") << "left by an older version";

    named = {"a.clapstate", "b.clapstate"}; // the project names another one now
    setTempo(d, 101);
    REQUIRE(d.save().ok());
    CHECK(fs::is_regular_file(store / "a.clapstate"));
    CHECK(fs::is_regular_file(store / "b.clapstate"));
    CHECK_FALSE(fs::exists(store / "stray.clapstate")); // named by nothing: not carried over

    named.clear();
    setTempo(d, 102);
    REQUIRE(d.save().ok());
    CHECK_FALSE(fs::exists(store / "a.clapstate"));
    d.setCompanions({});
}

TEST_CASE("document: a background save finishes in frame(); edits made meanwhile stay unsaved and reach autosave",
          "[app][document][d1.2]")
{
    const auto dir = scratch("background");
    app::Document d(config(dir, true));
    d.start(0);
    setTempo(d, 121);
    int calls = 0;
    base::Result<void> got;
    d.saveInBackground(d.projectsDir() / "Bg.sixteen",
                       [&](base::Result<void> r)
                       {
                           ++calls;
                           got = std::move(r);
                       });
    CHECK(d.saving());
    CHECK(d.bundle() == d.projectsDir() / "Bg.sixteen"); // the document's file at once
    setTempo(d, 140);                                     // edit while the worker writes the snapshot
    for (int i = 0; i < 2000 && d.saving(); ++i)
    {
        d.frame(0, false);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    REQUIRE_FALSE(d.saving());
    CHECK(calls == 1);
    CHECK(got.ok());
    CHECK(d.bus().dirty()); // checkpointAt() keeps post-snapshot edits dirty
    auto opened = services::store::openBundle(d.bundle());
    REQUIRE(opened);
    CHECK(opened.value().project->settings.tempo == 121);

    // Autosave::onSaved(since) kept the post-snapshot edit pending so shutdown writes it into the autosave copy.
    d.shutdown();
    CHECK(fs::exists(dir / "System" / "autosave" / "Bg.sixteen"));
    {
        app::Document resumed(config(dir, true));
        resumed.start(0);
        CHECK(tempo(resumed) == 140);
        CHECK(resumed.bus().dirty());
    }

    SECTION("waitForSave() finishes it on the caller and cleans state when no concurrent edit occurred")
    {
        app::Document d2(config(scratch("background-wait"), false));
        d2.start(0);
        setTempo(d2, 130);
        int c2 = 0;
        base::Result<void> g2;
        d2.saveInBackground(d2.projectsDir() / "Wait.sixteen", [&](base::Result<void> r) { ++c2, g2 = std::move(r); });
        d2.waitForSave();
        CHECK_FALSE(d2.saving());
        CHECK(c2 == 1);
        CHECK(g2.ok());
        CHECK_FALSE(d2.bus().dirty());
    }
    SECTION("a save that cannot start (the before-save hook refuses it) answers at once")
    {
        app::Document ro(config(scratch("background-refused"), false));
        ro.start(0);
        bool answered = false;
        ro.setBeforeSave([](const fs::path&) -> base::Result<void> { return base::Result<void>::failure("no"); });
        ro.saveInBackground(ro.projectsDir() / "X.sixteen", [&](base::Result<void> r) { answered = ! r.ok(); });
        CHECK(answered);
        CHECK_FALSE(ro.saving());
        ro.setBeforeSave({});
    }
}
