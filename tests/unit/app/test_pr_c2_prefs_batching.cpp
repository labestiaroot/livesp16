#include "app/MachinePrefsStore.h"
#include "app/SettingsValues.h"
#include "params/Ids.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;

namespace
{
fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / ("pr-c2-" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}

bool fileExists(const fs::path& p)
{
    std::error_code ec;
    return fs::exists(p, ec) && ! ec;
}
} // namespace

TEST_CASE("MachinePrefsStore: batched mutations defer disk writes until flush window (DD-A-04)", "[app][settings][pr_c2]")
{
    const auto file = scratch("prefs-batch") / "settings.txt";
    app::MachinePrefsStore s(file, /*deferWrites=*/true);

    s.setClamped(params::SettingId::UiScale, 0, 110.0f);
    s.setClamped(params::SettingId::UiScale, 0, 120.0f);
    s.setClamped(params::SettingId::UiScale, 0, 130.0f);

    CHECK(s.dirty());
    CHECK_FALSE(fileExists(file));

    CHECK(s.flushIfDue(100.0)); // arms the 1s window
    CHECK_FALSE(fileExists(file));
    CHECK(s.dirty());

    CHECK(s.flushIfDue(500.0));
    CHECK_FALSE(fileExists(file));

    CHECK(s.flushIfDue(1101.0));
    CHECK(fileExists(file));
    CHECK_FALSE(s.dirty());

    // explicit save() remains immediate
    s.setClamped(params::SettingId::UiScale, 0, 140.0f);
    CHECK(s.dirty());
    fs::remove(file);
    CHECK(s.save());
    CHECK(fileExists(file));
    CHECK_FALSE(s.dirty());

    // explicit flush() remains immediate
    s.setClamped(params::SettingId::UiScale, 0, 150.0f);
    CHECK(s.dirty());
    fs::remove(file);
    CHECK(s.flush());
    CHECK(fileExists(file));
    CHECK_FALSE(s.dirty());
}

TEST_CASE("MachinePrefsStore: destructor flushes pending dirty state (DD-A-04)", "[app][settings][pr_c2]")
{
    const auto file = scratch("prefs-dtor") / "settings.txt";
    {
        app::MachinePrefsStore s(file, /*deferWrites=*/true);
        s.setClamped(params::SettingId::UiScale, 0, 160.0f);
        CHECK(s.dirty());
        CHECK_FALSE(fileExists(file));
    }
    CHECK(fileExists(file));

    app::MachinePrefsStore loaded(file, /*deferWrites=*/true);
    CHECK(loaded.get(params::SettingId::UiScale, 0, -1.0f) == 160.0f);
}

TEST_CASE("SettingsValues: deferred writes batch through flushIfDue (DD-A-04)", "[app][settings][pr_c2]")
{
    const auto file = scratch("settings-values-batch") / "settings.txt";
    app::SettingsValues sv(file, /*deferWrites=*/true);

    sv.set(params::SettingId::UiScale, 0, 125.0f);
    sv.set(params::SettingId::UiScale, 0, 150.0f);
    CHECK(sv.dirty());
    CHECK_FALSE(fileExists(file));

    CHECK(sv.flushIfDue(0.0));
    CHECK_FALSE(fileExists(file));
    CHECK(sv.flushIfDue(999.0));
    CHECK_FALSE(fileExists(file));
    CHECK(sv.flushIfDue(1000.0));
    CHECK(fileExists(file));
    CHECK_FALSE(sv.dirty());
}
