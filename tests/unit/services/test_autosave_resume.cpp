#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "model/Project.h"
#include "services/store/Autosave.h"
#include "services/store/Bundle.h"
#include "services/store/Resume.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <fstream>
#include <map>

using namespace services::store;
namespace fs = std::filesystem;
using params::ParamId;

namespace
{
fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "services" / ("resume-" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

base::Scope at(int s, int t) { return base::Scope::ofTrack(base::SceneIndex {s}, base::TrackIndex {t}); }

void volume(edit::CommandBus& bus, int scene, int track, double v)
{
    bus.execute(std::make_unique<edit::SetParam>(ParamId::TrackVolume, at(scene, track), v));
    bus.flush();
}

// Modification times: a carried (hard-linked) chunk keeps its time, a rewritten one gets a new one.
std::map<std::string, fs::file_time_type> times(const fs::path& bundle)
{
    std::map<std::string, fs::file_time_type> out;
    for (const auto& e : fs::directory_iterator(bundle))
        out[e.path().filename().string()] = fs::last_write_time(e.path());
    return out;
}

std::unique_ptr<model::Project> load(const fs::path& bundle)
{
    auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    return std::move(opened.value().project);
}
} // namespace

TEST_CASE("autosave: written after the idle interval, then only the dirty chunks", "[services][autosave]")
{
    const auto dir = scratch("autosave");
    edit::CommandBus bus;
    const auto project = dir / "Projects" / "Song.sixteen";
    REQUIRE(saveBundle(bus.project(), project).ok());
    Autosave autosave(bus, {.folder = dir / "System" / "autosave"});
    autosave.setTarget("Song", project);

    autosave.tick(0, false);
    CHECK_FALSE(autosave.busy()); // nothing unsaved
    volume(bus, 3, 1, 7);
    autosave.tick(1000, false);
    autosave.tick(30000, false);
    CHECK_FALSE(autosave.busy());
    autosave.tick(61001, false);
    REQUIRE(autosave.busy());
    while (autosave.busy())
        autosave.tick(61002, false);
    CHECK(autosave.writes() == 1);
    const auto copy = autosave.file();
    CHECK(load(copy)->scenes[3].tracks[1].volume == 7);
    REQUIRE(Autosave::newerThan(dir / "System" / "autosave", "Song", project));
    CHECK(Autosave::readHeader(copy)->project == project);

    // The next copy rewrites scene 5 only.
    const auto before = times(copy);
    fs::last_write_time(copy / "scene-04.cbor", fs::last_write_time(copy / "scene-04.cbor") - std::chrono::hours(1));
    const auto scene04 = fs::last_write_time(copy / "scene-04.cbor");
    volume(bus, 5, 0, 9);
    REQUIRE(autosave.writeBlocking().ok());
    CHECK(fs::last_write_time(copy / "scene-04.cbor") == scene04); // carried (a hard link keeps its time)
    CHECK(fs::last_write_time(copy / "scene-06.cbor") != before.at("scene-06.cbor"));
    const auto restored = load(copy);
    CHECK(restored->scenes[5].tracks[0].volume == 9);
    CHECK(restored->scenes[3].tracks[1].volume == 7);
    CHECK(autosave.writes() == 2);

    // Playing: the longer interval.
    volume(bus, 0, 0, 1);
    autosave.tick(100000, true);
    autosave.tick(100000 + 61000, true);
    CHECK_FALSE(autosave.busy());
    autosave.tick(100000 + 300001, true);
    CHECK(autosave.busy());
    REQUIRE(autosave.writeBlocking().ok());

    // A user save makes the copy stale.
    REQUIRE(saveBundle(bus.project(), project).ok());
    bus.checkpoint();
    autosave.onSaved();
    CHECK_FALSE(fs::exists(copy));
    CHECK_FALSE(Autosave::newerThan(dir / "System" / "autosave", "Song", project));
}

TEST_CASE("autosave: a copy of edits on an older save is not offered", "[services][autosave]")
{
    const auto dir = scratch("stale");
    edit::CommandBus bus;
    const auto project = dir / "Song.sixteen";
    REQUIRE(saveBundle(bus.project(), project).ok());
    Autosave autosave(bus, {.folder = dir / "autosave"});
    autosave.setTarget("Song", project);
    volume(bus, 0, 0, 3);
    REQUIRE(autosave.writeBlocking().ok());
    CHECK(Autosave::newerThan(dir / "autosave", "Song", project));
    // The bundle was saved since (by another session): the copy describes another state.
    auto other = model::newProject();
    other->settings.tempo = 99;
    REQUIRE(saveBundle(*other, project).ok());
    CHECK_FALSE(Autosave::newerThan(dir / "autosave", "Song", project));
    // Undoing back to the saved state discards the copy.
    edit::CommandBus bus2;
    Autosave a2(bus2, {.folder = dir / "autosave2"});
    a2.setTarget("Song", project);
    volume(bus2, 0, 0, 3);
    REQUIRE(a2.writeBlocking().ok());
    REQUIRE(fs::exists(a2.file()));
    bus2.undo();
    bus2.flush();
    a2.tick(0, false);
    CHECK_FALSE(fs::exists(a2.file()));
}

TEST_CASE("resume: the last project reopens with its selection, from its copy when gone", "[services][resume]")
{
    const auto dir = scratch("resume");
    const auto project = dir / "Projects" / "Song.sixteen";
    auto p = model::newProject();
    p->settings.tempo = 133;
    REQUIRE(saveBundle(*p, project).ok());
    Resume resume({.systemDir = dir / "System", .autosaveDir = dir / "System" / "autosave"});
    CHECK(resume.atStartup(true).kind == StartupDecision::Kind::NewProject); // nothing yet
    REQUIRE(resume.markLoaded(project, {2, 5, 9, "seq"}).ok());

    auto d = resume.atStartup(true);
    CHECK(d.kind == StartupDecision::Kind::Resume);
    CHECK(d.source == project);
    CHECK(d.identity == project);
    CHECK(d.selection == Selection {2, 5, 9, "seq"});
    CHECK(d.message.empty());
    CHECK_FALSE(resume.atStartup(false).kind == StartupDecision::Kind::Resume);

    fs::remove_all(project);
    d = resume.atStartup(true);
    CHECK(d.kind == StartupDecision::Kind::Resume);
    CHECK(d.source == resume.copyBundle());
    CHECK(d.identity == project);
    CHECK_FALSE(d.message.empty());
    CHECK(load(d.source)->settings.tempo == 133);
}

TEST_CASE("resume: a load that never finished, or two early exits, quarantine the project", "[services][resume]")
{
    const auto dir = scratch("crash");
    const auto project = dir / "Song.sixteen";
    REQUIRE(saveBundle(*model::newProject(), project).ok());
    Resume resume({.systemDir = dir / "System", .autosaveDir = dir / "System" / "autosave"});
    REQUIRE(resume.markLoaded(project, {}).ok());

    // The boot load crashed.
    REQUIRE(resume.beginLoad().ok());
    auto d = resume.atStartup(true);
    CHECK(d.crashed);
    CHECK(d.kind == StartupDecision::Kind::NewProject);
    CHECK(fs::exists(resume.crashedDir() / "resume.cbor"));
    CHECK_FALSE(fs::exists(resume.guardDir()));
    CHECK_FALSE(resume.read());

    // Early exits: one is forgiven, two quarantine.
    REQUIRE(resume.markLoaded(project, {}).ok());
    REQUIRE(resume.beginLoad().ok());
    resume.endLoad(true);
    d = resume.atStartup(true);
    CHECK_FALSE(d.crashed);
    CHECK(d.kind == StartupDecision::Kind::Resume);
    CHECK(resume.read()->earlyExits == 1);
    REQUIRE(resume.beginLoad().ok());
    resume.endLoad(true);
    d = resume.atStartup(true);
    CHECK(d.crashed);
    CHECK(d.kind == StartupDecision::Kind::NewProject);

    // A session that settles resets the count.
    REQUIRE(resume.markLoaded(project, {}).ok());
    REQUIRE(resume.beginLoad().ok());
    resume.endLoad(true);
    resume.atStartup(true);
    CHECK(resume.read()->earlyExits == 1);
    REQUIRE(resume.beginLoad().ok());
    resume.endLoad(true);
    resume.settle();
    CHECK(resume.read()->earlyExits == 0);
    CHECK(resume.atStartup(true).kind == StartupDecision::Kind::Resume);
}

TEST_CASE("resume: a newer autosave of the resumed project is offered", "[services][resume][autosave]")
{
    const auto dir = scratch("offer");
    const auto project = dir / "Projects" / "Song.sixteen";
    edit::CommandBus bus;
    REQUIRE(saveBundle(bus.project(), project).ok());
    Resume resume({.systemDir = dir / "System", .autosaveDir = dir / "System" / "autosave"});
    REQUIRE(resume.markLoaded(project, {}).ok());
    Autosave autosave(bus, {.folder = dir / "System" / "autosave"});
    autosave.setTarget("Song", project);
    volume(bus, 1, 1, 11);
    REQUIRE(autosave.writeBlocking().ok()); // the POWER key
    const auto d = resume.atStartup(true);
    REQUIRE(d.newerAutosave);
    CHECK(load(*d.newerAutosave)->scenes[1].tracks[1].volume == 11);
}

TEST_CASE("Autosave: failed create_directories backs off instead of spinning at 60 Hz", "[services][autosave]")
{
    const auto dir = scratch("backoff");
    const auto blocker = dir / "blocker";
    {
        std::ofstream out(blocker, std::ios::binary);
        out << "block";
        REQUIRE(out.good());
    }
    REQUIRE(fs::is_regular_file(blocker));

    edit::CommandBus bus;
    Autosave autosave(bus, {.folder = blocker / "autosave", .idleIntervalMs = 1000.0, .playingIntervalMs = 5000.0});
    int failCount = 0;
    autosave.onWritten = [&failCount](const base::Result<void>& r)
    {
        if (! r)
            ++failCount;
    };

    volume(bus, 0, 0, 5);
    REQUIRE(bus.dirty());

    autosave.tick(0.0, false);
    REQUIRE(failCount == 0);

    autosave.tick(1000.0, false);
    REQUIRE(failCount == 1);

    for (int f = 1; f <= 60; ++f)
        autosave.tick(1000.0 + f * 15.0, false);
    REQUIRE(failCount == 1);

    autosave.tick(2050.0, false);
    REQUIRE(failCount == 2);
}
