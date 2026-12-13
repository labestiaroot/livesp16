// PR-E1E-1 P1-1B: the boot-menu standby handoff (rc=76) stays intact next to the
// standalone Trap C fallback.
//
// StandbyHandoff::prepare is the boot-menu path (persist, receipt, exit 76);
// prepareStandalone uses it when the launcher offers BOOTMENU_STANDBY_READY and
// otherwise runs the standalone shutdown (Imx6Power::enterStandbyStandalone:
// mute, ALSA drain, fb0 restore, FAT32 remount ro, Trap C hold + 4 Hz resend).
#include "app/StandbyHandoff.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <string>

namespace
{
namespace fs = std::filesystem;

fs::path scratchDir()
{
    return fs::path(APP_ARTIFACT_DIR) / "app_standby_e1e1";
}

app::StandbyHandoff::Persist succeed()
{
    return [] { return base::Result<void> {}; };
}

app::StandbyHandoff::Persist fail(std::string message)
{
    return [m = std::move(message)] { return base::Result<void>::failure("persist failed", m); };
}
} // namespace

TEST_CASE("standby: the boot-menu handoff is receipt-gated with exit code 76", "[app][standby]")
{
    CHECK(app::StandbyHandoff::kExitCode == 76);
    CHECK(std::string(app::StandbyHandoff::kVariable) == "BOOTMENU_STANDBY_READY");
    CHECK_FALSE(app::StandbyHandoff("").offered());
    CHECK_FALSE(app::StandbyHandoff("relative/receipt").offered());
    CHECK(app::StandbyHandoff("/run/bootmenu/standby").offered());
}

TEST_CASE("standby: prepare refuses without a handoff and leaves no receipt", "[app][standby]")
{
    const fs::path receipt = scratchDir() / "no-handoff-receipt";
    std::error_code ec;
    fs::remove(receipt, ec);
    app::StandbyHandoff h("");
    const auto r = h.prepare(succeed());
    CHECK_FALSE(r.ok());
    CHECK_FALSE(h.ready());
    CHECK_FALSE(fs::exists(receipt, ec));
}

TEST_CASE("standby: prepare reports a failing persist and leaves no receipt", "[app][standby]")
{
    const fs::path dir = scratchDir();
    std::error_code dirEc;
    fs::create_directories(dir, dirEc);
    const fs::path receipt = dir / "failed-persist-receipt";
    std::error_code ec;
    fs::remove(receipt, ec);
    app::StandbyHandoff h(receipt.string());
    REQUIRE(h.offered());
    const auto r = h.prepare(fail("disk full"));
    CHECK_FALSE(r.ok());
    CHECK_FALSE(h.ready());
    CHECK_FALSE(fs::exists(receipt, ec));
}

TEST_CASE("standby: standalone runs the Trap C shutdown when no handoff is offered", "[app][standby]")
{
    app::StandbyHandoff h("");
    int shutdowns = 0;
    const auto r = h.prepareStandalone(succeed(), [&] {
        ++shutdowns;
        return base::Result<void> {};
    });
    CHECK(r.ok());
    CHECK(h.ready());
    CHECK(shutdowns == 1);

    // A failing persist never reaches the shutdown.
    app::StandbyHandoff h2("");
    int untouched = 0;
    const auto r2 = h2.prepareStandalone(fail("disk full"), [&] {
        ++untouched;
        return base::Result<void> {};
    });
    CHECK_FALSE(r2.ok());
    CHECK_FALSE(h2.ready());
    CHECK(untouched == 0);
}

TEST_CASE("standby: standalone with a handoff uses the boot-menu receipt, not the fallback", "[app][standby]")
{
    const fs::path dir = scratchDir();
    std::error_code dirEc;
    fs::create_directories(dir, dirEc);
    const fs::path receipt = dir / "handoff-receipt";
    std::error_code ec;
    fs::remove(receipt, ec);
    app::StandbyHandoff h(receipt.string());
    REQUIRE(h.offered());
    int fallbacks = 0;
    const auto r = h.prepareStandalone(succeed(), [&] {
        ++fallbacks;
        return base::Result<void> {};
    });
    CHECK(r.ok());
    CHECK(h.ready());
    CHECK(fallbacks == 0);
    CHECK(fs::exists(receipt, ec));
    fs::remove_all(dir, ec);
    CHECK_FALSE(fs::exists(dir, ec));
}
