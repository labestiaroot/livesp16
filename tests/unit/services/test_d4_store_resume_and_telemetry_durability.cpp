// PR-D4 Pass 1 QA: Resume atomic durability (replaceMove + guard lifecycle).
// Drives compiled production APIs (Resume, Bundle); asserts on-disk effects only.
// Telemetry JSON durability lives in tests/unit/app/test_d4_telemetry_durability.cpp
// (services must not include app/ headers: app DEPENDS on services).
#include "base/os/File.h"
#include "model/Project.h"
#include "services/store/Bundle.h"
#include "services/store/Resume.h"

#include <catch_amalgamated.hpp>

#include <unistd.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

using namespace services::store;
namespace fs = std::filesystem;

namespace
{
struct TempDir
{
    fs::path path;
    explicit TempDir(const char* tag)
    {
        const auto ns = std::chrono::steady_clock::now().time_since_epoch().count();
        path = fs::path(APP_ARTIFACT_DIR) / "services" / (std::string("d4-") + tag + "-" + std::to_string(ns));
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
    }
    ~TempDir()
    {
        std::error_code ec;
        // Restore write perms first so read-only staging dirs remove cleanly.
        fs::permissions(path,
                        fs::perms::owner_all | fs::perms::group_all | fs::perms::others_all,
                        fs::perm_options::replace,
                        ec);
        // Recurse: any 0555 subdir (unwritable-parent test) must be writable to remove.
        for (fs::recursive_directory_iterator it(path, ec), end; !ec && it != end; it.increment(ec))
        {
            fs::permissions(it->path(), fs::perms::owner_all, fs::perm_options::replace, ec);
            ec.clear();
        }
        fs::remove_all(path, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

int tempResiduals(const fs::path& dir)
{
    int n = 0;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec))
    {
        const std::string leaf = it->path().filename().string();
        if (leaf.find(".tmp") != std::string::npos || leaf.find(".aside") != std::string::npos ||
            leaf.find(".rename") != std::string::npos)
            ++n;
    }
    return n;
}

std::vector<std::byte> readBytes(const fs::path& p)
{
    auto r = base::os::readFile(p.string(), 64u << 20);
    REQUIRE(r.ok());
    return r.value();
}
} // namespace

TEST_CASE("d4 resume replaceMove: missing source keeps quarantined destination (zero loss, no orphans)",
          "[d4][services][resume]")
{
    TempDir tmp("resume-keep");
    const auto dir = tmp.path;
    const auto project = dir / "Projects" / "Song.sixteen";
    auto proj = model::newProject();
    proj->settings.tempo = 133.0;
    REQUIRE(saveBundle(*proj, project).ok());

    Resume resume({.systemDir = dir / "System", .autosaveDir = dir / "System" / "autosave"});
    REQUIRE(resume.markLoaded(project, {}).ok());
    REQUIRE(resume.beginLoad().ok());
    resume.setAside(); // crash path: resume.cbor + copy move to crashed/
    REQUIRE(fs::exists(resume.crashedDir() / "resume.cbor"));
    REQUIRE(tempResiduals(dir) == 0);

    const auto stagedBytes = readBytes(resume.crashedDir() / "resume.cbor");
    const auto stagedCopy = resume.crashedDir() / "resume.sixteen";
    REQUIRE(fs::exists(stagedCopy));
    // Copy bundle stays openable with the saved tempo (directory destination preserved).
    {
        const auto opened = openBundle(stagedCopy);
        REQUIRE(opened.ok());
        CHECK(opened.value().project->settings.tempo == Catch::Approx(133.0));
    }

    CHECK_NOTHROW(resume.setAside()); // sources gone: destinations must be kept
    CHECK(readBytes(resume.crashedDir() / "resume.cbor") == stagedBytes);
    CHECK(fs::exists(resume.crashedDir() / "resume.sixteen"));
    {
        const auto reopened = openBundle(resume.crashedDir() / "resume.sixteen");
        REQUIRE(reopened.ok());
        CHECK(reopened.value().project->settings.tempo == Catch::Approx(133.0));
    }
    CHECK(tempResiduals(dir) == 0);
}

TEST_CASE("d4 resume replaceMove: unwritable crashed parent preserves live and quarantined records",
          "[d4][services][resume]")
{
    if (::geteuid() == 0)
        SKIP("running as root bypasses 0555 directory write restrictions");
    TempDir tmp("resume-unwritable");
    const auto dir = tmp.path;
    const auto project = dir / "Projects" / "Song.sixteen";
    auto proj = model::newProject();
    proj->settings.tempo = 121.0;
    REQUIRE(saveBundle(*proj, project).ok());

    Resume resume({.systemDir = dir / "System", .autosaveDir = dir / "System" / "autosave"});
    REQUIRE(resume.markLoaded(project, {}).ok());
    REQUIRE(resume.beginLoad().ok());
    resume.setAside();
    REQUIRE(fs::exists(resume.crashedDir() / "resume.cbor"));

    // A new live record while a quarantined destination already exists.
    REQUIRE(resume.markLoaded(project, {}).ok());
    const auto liveBytes = readBytes(resume.resumeFile());
    const auto destBytes = readBytes(resume.crashedDir() / "resume.cbor");
    REQUIRE(tempResiduals(dir) == 0);

    std::error_code ec;
    fs::permissions(resume.crashedDir(),
                    fs::perms::owner_read | fs::perms::owner_exec | fs::perms::group_read | fs::perms::group_exec |
                        fs::perms::others_read | fs::perms::others_exec,
                    fs::perm_options::replace, ec);
    REQUIRE(!ec);
    CHECK_NOTHROW(resume.setAside()); // rename(to, aside) cannot create aside in 0555 dir
    fs::permissions(resume.crashedDir(), fs::perms::owner_all, fs::perm_options::replace, ec);

    // ZERO data loss: both the live source and the quarantined destination survive byte-identical.
    CHECK(readBytes(resume.resumeFile()) == liveBytes);
    CHECK(readBytes(resume.crashedDir() / "resume.cbor") == destBytes);
    CHECK(tempResiduals(dir) == 0);
}

TEST_CASE("d4 resume guard lifecycle: beginLoad/endLoad/settle leave clean state with zero false crash replay",
          "[d4][services][resume]")
{
    TempDir tmp("resume-guard");
    const auto dir = tmp.path;
    const auto project = dir / "Song.sixteen";
    REQUIRE(saveBundle(*model::newProject(), project).ok());
    Resume resume({.systemDir = dir / "System", .autosaveDir = dir / "System" / "autosave"});
    REQUIRE(resume.markLoaded(project, {}).ok());

    // endLoad(false): guard created then removed, no watch marker, no crash replay.
    REQUIRE(resume.beginLoad().ok());
    CHECK(fs::exists(resume.guardDir()));
    resume.endLoad(false);
    CHECK_FALSE(fs::exists(resume.guardDir()));
    CHECK_FALSE(fs::exists(resume.watchMarker()));
    {
        const auto d = resume.atStartup(true);
        CHECK_FALSE(d.crashed);
        CHECK(d.kind == StartupDecision::Kind::Resume);
        const auto rec = resume.read();
        REQUIRE(rec.has_value());
        CHECK(rec->earlyExits == 0);
    }
    CHECK(tempResiduals(dir) == 0);

    // endLoad(true): guard removed, watch created; first atStartup consumes it as one early exit (no crash).
    REQUIRE(resume.beginLoad().ok());
    CHECK(fs::exists(resume.guardDir()));
    resume.endLoad(true);
    CHECK_FALSE(fs::exists(resume.guardDir()));
    CHECK(fs::exists(resume.watchMarker()));
    {
        const auto d = resume.atStartup(true);
        CHECK_FALSE(d.crashed);
        CHECK(d.kind == StartupDecision::Kind::Resume);
        REQUIRE(resume.read().has_value());
        CHECK(resume.read()->earlyExits == 1);
        CHECK_FALSE(fs::exists(resume.watchMarker()));
    }

    // settle(): watch removed, count reset; subsequent startup resumes cleanly with zero false crash.
    REQUIRE(resume.beginLoad().ok());
    resume.endLoad(true);
    CHECK(fs::exists(resume.watchMarker()));
    resume.settle();
    CHECK_FALSE(fs::exists(resume.guardDir()));
    CHECK_FALSE(fs::exists(resume.watchMarker()));
    REQUIRE(resume.read().has_value());
    CHECK(resume.read()->earlyExits == 0);
    {
        const auto d = resume.atStartup(true);
        CHECK_FALSE(d.crashed);
        CHECK(d.kind == StartupDecision::Kind::Resume);
        CHECK(d.message.empty());
    }
    CHECK_FALSE(fs::exists(resume.guardDir()));
    CHECK_FALSE(fs::exists(resume.watchMarker()));
    CHECK(tempResiduals(dir) == 0);
}
