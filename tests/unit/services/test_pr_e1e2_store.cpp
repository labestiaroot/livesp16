// PR-E1E2 SoD QA (P1-2A / P2-6, P1-2D): Autosave FAT32 hardening and Resume atomic swaps. Every case
// drives the compiled production APIs (Autosave, Resume) and asserts on-disk effects; no source file is
// read as text.
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "model/Project.h"
#include "services/store/Autosave.h"
#include "services/store/Bundle.h"
#include "services/store/Resume.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <string>

using namespace services::store;
namespace fs = std::filesystem;
using params::ParamId;

namespace
{
fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "services" / ("pr-e1e2-" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

base::Scope at(int s, int t) { return base::Scope::ofTrack(base::SceneIndex{s}, base::TrackIndex{t}); }

void volume(edit::CommandBus& bus, int scene, int track, double v)
{
    bus.execute(std::make_unique<edit::SetParam>(ParamId::TrackVolume, at(scene, track), v));
    bus.flush();
}

// Leftover staging/swap files: anything carrying the unique-tmp markers of an interrupted operation.
int tempCount(const fs::path& dir)
{
    int n = 0;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; ! ec && it != end; it.increment(ec))
    {
        const std::string leaf = it->path().filename().string();
        if (leaf.find(".tmp-") != std::string::npos || leaf.find(".aside-") != std::string::npos ||
            leaf.find(".rename") != std::string::npos)
            ++n;
    }
    return n;
}
} // namespace

TEST_CASE("pr-e1e2 autosave: fileFor is FAT32-safe (64-char cap, no trailing dots/spaces)", "[pr-e1e2][autosave]")
{
    const fs::path dir = scratch("names") / "autosave";

    const std::string capped = Autosave::fileFor(dir, std::string(100, 'a')).filename().string();
    CHECK(capped == std::string(64, 'a') + ".sixteen");

    CHECK(Autosave::fileFor(dir, "take...   ").filename().string() == "take.sixteen");
    CHECK(Autosave::fileFor(dir, "trailing. .").filename().string() == "trailing.sixteen");
    CHECK(Autosave::fileFor(dir, "").filename().string() == "untitled.sixteen");
    CHECK(Autosave::fileFor(dir, ".").filename().string() == "untitled.sixteen");
    CHECK(Autosave::fileFor(dir, "..").filename().string() == "untitled.sixteen");
    CHECK(Autosave::fileFor(dir, ".hidden").filename().string() == "_hidden.sixteen");
    CHECK(Autosave::fileFor(dir, "a/b:c").filename().string() == "a_b_c.sixteen");
    CHECK(Autosave::fileFor(dir, "Song").filename().string() == "Song.sixteen");
}

TEST_CASE("pr-e1e2 autosave: repeated setTarget/writeBlocking/onSaved and destruction never throw",
          "[pr-e1e2][autosave]")
{
    const auto dir = scratch("double");
    edit::CommandBus bus;
    const auto project = dir / "Projects" / "Song.sixteen";
    REQUIRE(saveBundle(bus.project(), project).ok());

    Autosave autosave(bus, {.folder = dir / "System" / "autosave"});
    CHECK_NOTHROW(autosave.setTarget("Song", project));
    CHECK_NOTHROW(autosave.setTarget("Song", project)); // double setTarget without work in flight
    CHECK_NOTHROW(static_cast<void>(autosave.writeBlocking())); // nothing unsaved: no-op
    CHECK_NOTHROW(static_cast<void>(autosave.writeBlocking()));
    CHECK_NOTHROW(autosave.onSaved());
    CHECK_NOTHROW(autosave.onSaved());

    volume(bus, 0, 0, 5);
    REQUIRE(autosave.writeBlocking().ok()); // a real copy exists now
    CHECK(fs::is_directory(autosave.file()));
    CHECK_NOTHROW(autosave.setTarget("Other", project)); // setTarget while idle
    CHECK_NOTHROW(autosave.setTarget("Song", project));
    volume(bus, 1, 1, 9);
    CHECK_NOTHROW(static_cast<void>(autosave.writeBlocking()));
    CHECK_NOTHROW(autosave.onSaved()); // discards the copy
    CHECK_FALSE(fs::exists(autosave.file()));
    CHECK(tempCount(dir) == 0);
}

TEST_CASE("pr-e1e2 autosave: destruction with a write in flight joins cleanly", "[pr-e1e2][autosave]")
{
    const auto dir = scratch("inflight");
    edit::CommandBus bus;
    const auto project = dir / "Projects" / "Song.sixteen";
    REQUIRE(saveBundle(bus.project(), project).ok());

    {
        Autosave autosave(bus, {.folder = dir / "System" / "autosave"});
        autosave.setTarget("Song", project);
        volume(bus, 2, 2, 4);
        static_cast<void>(autosave.writeNow()); // background job, if there is anything unsaved
    } // destructor joins the worker (joinable-guarded): must not crash, hang, or throw
    SUCCEED("destroyed with a possible write in flight");

    // And the store is still usable afterwards: a fresh Autosave writes the same edits.
    {
        edit::CommandBus bus2;
        Autosave again(bus2, {.folder = dir / "System" / "autosave2"});
        again.setTarget("Song", project);
        volume(bus2, 0, 0, 1);
        CHECK_NOTHROW(static_cast<void>(again.writeBlocking()));
    }
    CHECK(tempCount(dir) == 0);
}

TEST_CASE("pr-e1e2 resume: forget/setAside are idempotent and leave no .aside temps", "[pr-e1e2][resume]")
{
    const auto dir = scratch("resume-idem");
    const auto project = dir / "Projects" / "Song.sixteen";
    REQUIRE(saveBundle(*model::newProject(), project).ok());
    Resume resume({.systemDir = dir / "System", .autosaveDir = dir / "System" / "autosave"});

    REQUIRE(resume.markLoaded(project, {}).ok());
    CHECK_NOTHROW(resume.forget());
    CHECK_NOTHROW(resume.forget()); // double forget
    CHECK_NOTHROW(resume.setAside()); // nothing to quarantine: no-op
    CHECK_NOTHROW(resume.setAside());
    CHECK_FALSE(fs::exists(resume.resumeFile()));
    CHECK(tempCount(dir) == 0);

    // A failing load quarantines without losing the record and without orphan swap files.
    REQUIRE(resume.markLoaded(project, {}).ok());
    REQUIRE(resume.beginLoad().ok());
    CHECK_NOTHROW(resume.setAside());
    CHECK(fs::exists(resume.crashedDir() / "resume.cbor"));
    CHECK(tempCount(dir) == 0);
}

TEST_CASE("pr-e1e2 resume: a missing source keeps the quarantined destination (no loss, no orphans)",
          "[pr-e1e2][resume]")
{
    const auto dir = scratch("resume-keep");
    const auto project = dir / "Projects" / "Song.sixteen";
    REQUIRE(saveBundle(*model::newProject(), project).ok());
    Resume resume({.systemDir = dir / "System", .autosaveDir = dir / "System" / "autosave"});
    REQUIRE(resume.markLoaded(project, {}).ok());
    REQUIRE(resume.beginLoad().ok());
    resume.setAside(); // crash path: resume.cbor + copy move to crashed/
    REQUIRE(fs::exists(resume.crashedDir() / "resume.cbor"));

    // Sentinel destination: a second quarantine with no live source must preserve it.
    std::error_code ec;
    const auto staged = fs::file_size(resume.crashedDir() / "resume.cbor", ec);
    REQUIRE(! ec);
    CHECK_NOTHROW(resume.setAside()); // sources are gone: destinations must be kept
    CHECK(fs::file_size(resume.crashedDir() / "resume.cbor", ec) == staged);
    CHECK(tempCount(dir) == 0);

    // The crash-at-boot path also converges: guard + quarantine, then a clean settle.
    REQUIRE(resume.markLoaded(project, {}).ok());
    REQUIRE(resume.beginLoad().ok());
    const auto d = resume.atStartup(true);
    CHECK(d.crashed);
    CHECK(tempCount(dir) == 0);
    CHECK_NOTHROW(resume.settle());
    CHECK_NOTHROW(resume.forget());
    CHECK(tempCount(dir) == 0);
}
