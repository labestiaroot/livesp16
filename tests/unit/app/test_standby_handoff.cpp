// app::StandbyHandoff (the boot menu's standby handoff): the receipt in BOOTMENU_STANDBY_READY appears only after
// every write succeeded, never without a launcher that offers the handoff, and a refused request can be made again.
#include "app/StandbyHandoff.h"

#include <catch_amalgamated.hpp>

#include <filesystem>

namespace fs = std::filesystem;

namespace
{
fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / ("standby-" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}
} // namespace

TEST_CASE("standby handoff: the receipt only after every write succeeded", "[app][launcher]")
{
    const auto receipt = scratch("checked") / "ready";
    app::StandbyHandoff standby(receipt.string());
    REQUIRE(standby.offered());
    CHECK(app::StandbyHandoff::kExitCode == 76);

    int writes = 0;
    const auto failed = standby.prepare(
        [&]
        {
            ++writes;
            return base::Result<void>::failure("Could not write the unsaved changes", "disk full");
        });
    REQUIRE_FALSE(failed.ok());
    CHECK(failed.error().message == "Could not write the unsaved changes"); // what the screen shows
    CHECK(writes == 1);
    CHECK_FALSE(fs::exists(receipt)); // the launcher must not switch off: the unit stays on
    CHECK_FALSE(standby.ready());

    const auto ok = standby.prepare(
        [&]
        {
            ++writes;
            CHECK_FALSE(fs::exists(receipt)); // the writes come first
            return base::Result<void> {};
        });
    REQUIRE(ok.ok());
    CHECK(writes == 2);
    CHECK(fs::is_regular_file(receipt));
    CHECK(standby.ready());
}

TEST_CASE("standby handoff: refused without a launcher that offers it, or when the receipt cannot be made",
          "[app][launcher]")
{
    for (const std::string value : {"", "ready", "./power/ready"})
    {
        app::StandbyHandoff none(value);
        CHECK_FALSE(none.offered());
        int writes = 0;
        const auto r = none.prepare(
            [&]
            {
                ++writes;
                return base::Result<void> {};
            });
        REQUIRE_FALSE(r.ok());
        CHECK(r.error().message.find("Boot menu") != std::string::npos);
        CHECK(writes == 0); // nothing would release the stick: no switch-off, so nothing to prepare
        CHECK_FALSE(none.ready());
    }

    const auto dir = scratch("missing");
    app::StandbyHandoff missing((dir / "gone" / "ready").string());
    REQUIRE(missing.offered());
    const auto r = missing.prepare([] { return base::Result<void> {}; });
    REQUIRE_FALSE(r.ok());
    CHECK(r.error().message.find("Boot menu") != std::string::npos);
    CHECK_FALSE(missing.ready());
    CHECK_FALSE(fs::exists(dir / "gone"));
}

TEST_CASE("standby handoff: requests wait for the next frame and are taken once", "[app][launcher]")
{
    app::StandbyHandoff standby("/nonexistent/ready");
    CHECK_FALSE(standby.takeRequest());
    standby.request();
    standby.request(); // POWER pressed twice before the frame ran: one standby
    CHECK(standby.takeRequest());
    CHECK_FALSE(standby.takeRequest());
}

TEST_CASE("standby handoff: prepareStandalone uses receipt when offered, else persists before standaloneShutdown",
          "[app][launcher]")
{
    // Offered launcher path delegates to prepare() and ignores standaloneShutdown.
    {
        const auto receipt = scratch("standalone-offered") / "ready";
        app::StandbyHandoff standby(receipt.string());
        REQUIRE(standby.offered());
        int writes = 0, shutdowns = 0;
        const auto r = standby.prepareStandalone(
            [&] { ++writes; return base::Result<void> {}; },
            [&] { ++shutdowns; return base::Result<void> {}; });
        REQUIRE(r.ok());
        CHECK(writes == 1);
        CHECK(shutdowns == 0);
        CHECK(fs::is_regular_file(receipt));
        CHECK(standby.ready());
    }

    // Standalone path (not offered): persists first, then runs standaloneShutdown.
    {
        app::StandbyHandoff standby("");
        REQUIRE_FALSE(standby.offered());
        int step = 0, persistAt = 0, shutdownAt = 0;
        const auto r = standby.prepareStandalone(
            [&] { persistAt = ++step; return base::Result<void> {}; },
            [&] { shutdownAt = ++step; return base::Result<void> {}; });
        REQUIRE(r.ok());
        CHECK(persistAt == 1);
        CHECK(shutdownAt == 2);
        CHECK(standby.ready());

        // Persist failure prevents standaloneShutdown and leaves ready() false.
        int shutdownAfterFail = 0;
        const auto failPersist = standby.prepareStandalone(
            [] { return base::Result<void>::failure("Could not write", "io"); },
            [&] { ++shutdownAfterFail; return base::Result<void> {}; });
        REQUIRE_FALSE(failPersist.ok());
        CHECK(shutdownAfterFail == 0);
        CHECK_FALSE(standby.ready());

        // Missing or failing standalone handler fails cleanly.
        CHECK_FALSE(standby.prepareStandalone([] { return base::Result<void> {}; }, {}).ok());
        CHECK_FALSE(standby.ready());
        CHECK_FALSE(
            standby.prepareStandalone([] { return base::Result<void> {}; },
                                      [] { return base::Result<void>::failure("Shutdown failed", "busy"); })
                .ok());
        CHECK_FALSE(standby.ready());
    }
}

TEST_CASE("standby handoff: after a read-only/full persist failure, Persist{} switches off cleanly without writing",
          "[app][launcher][d1.3]")
{
    const auto receipt = scratch("readonly-fallback") / "ready";
    app::StandbyHandoff standby(receipt.string());
    REQUIRE(standby.offered());

    // First attempt fails (e.g. stick remounted EROFS or full): receipt is NOT written, unit stays on.
    int writeAttempts = 0;
    const auto first = standby.prepare(
        [&]
        {
            ++writeAttempts;
            return base::Result<void>::failure("Could not write the unsaved changes", "Read-only file system");
        });
    REQUIRE_FALSE(first.ok());
    CHECK(first.error().message == "Could not write the unsaved changes");
    CHECK(writeAttempts == 1);
    CHECK_FALSE(standby.ready());
    CHECK_FALSE(fs::exists(receipt));

    // User chooses SWITCH OFF anyway: standby.prepare(StandbyHandoff::Persist {}) skips writes and arms handoff.
    const auto force = standby.prepare(app::StandbyHandoff::Persist {});
    REQUIRE(force.ok());
    CHECK(writeAttempts == 1); // zero additional disk writes attempted
    CHECK(standby.ready());
    CHECK(fs::is_regular_file(receipt));
}
