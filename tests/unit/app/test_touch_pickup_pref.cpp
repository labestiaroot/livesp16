// PR-B4A: TOUCH PICKUP preference (SettingId::TouchPickupMode) — metadata, machine-store
// resolution/clamping and the SettingsValues facade. Default 0 = RELATIVE, 1 = CATCH.
#include "app/MachinePrefsStore.h"
#include "app/SettingsValues.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "params/Ids.h"

#include <catch_amalgamated.hpp>

#include <filesystem>
#include <fstream>
#include <string>

namespace
{
// RAII scratch directory under APP_ARTIFACT_DIR: created on construction, removed on destruction
// so no test artifacts leak into the working tree.
class ScopedTempDir
{
public:
    explicit ScopedTempDir(const char* tag) : path_(std::filesystem::path(APP_ARTIFACT_DIR) / "touch_pickup_pref" / tag)
    {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
        std::filesystem::create_directories(path_);
    }
    ~ScopedTempDir()
    {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }
    ScopedTempDir(const ScopedTempDir&) = delete;
    ScopedTempDir& operator=(const ScopedTempDir&) = delete;

    std::filesystem::path file(const char* name) const { return path_ / name; }

private:
    std::filesystem::path path_;
};

std::string formatted(const gui::ColumnSpec& column, float value)
{
    char buf[32]{};
    const int len = column.formatValue(value, buf, static_cast<int>(sizeof buf));
    return len > 0 ? std::string(buf, static_cast<std::size_t>(len)) : std::string{};
}
} // namespace

TEST_CASE("touch pickup pref: SettingId::TouchPickupMode metadata", "[app][touch][pickup][pref]")
{
    using params::SettingId;
    CHECK(params::toString(SettingId::TouchPickupMode) == "touch.pickupMode");
    CHECK(params::settingLabel(SettingId::TouchPickupMode) == "TOUCH PICKUP");
    const auto parsed = params::settingIdFromString("touch.pickupMode");
    REQUIRE(parsed.has_value());
    CHECK(*parsed == SettingId::TouchPickupMode);
    CHECK_FALSE(params::settingIdFromString("touch.unknown").has_value());
    CHECK_FALSE(params::settingIdFromString("").has_value());
}

TEST_CASE("touch pickup pref: MachinePrefsStore::resolveSetting metadata and RELATIVE default",
          "[app][touch][pickup][pref]")
{
    const auto* setting = app::MachinePrefsStore::resolveSetting(params::SettingId::TouchPickupMode);
    REQUIRE(setting != nullptr);
    CHECK(setting->id == params::SettingId::TouchPickupMode);
    CHECK(setting->key == "touch.pickupMode");
    CHECK(setting->column.label == "TOUCH PICKUP");
    CHECK(setting->column.kind == gui::ColumnSpec::Kind::Enum);
    CHECK(setting->column.minValue == 0.0f);
    CHECK(setting->column.maxValue == 1.0f);
    CHECK(setting->defaultValue == 0.0f);
    CHECK(setting->defaultAt(0) == 0.0f);
    CHECK(setting->column.clamp(9.0f) == 1.0f);
    CHECK(setting->column.clamp(-3.0f) == 0.0f);
    CHECK(formatted(setting->column, 0.0f) == "RELATIVE");
    CHECK(formatted(setting->column, 1.0f) == "CATCH");

    // The utility table and the typed store resolution agree on the same setting.
    const auto* viaTable = gui::screens::utility::findSetting(params::SettingId::TouchPickupMode);
    REQUIRE(viaTable == setting);
    const auto* viaKey = gui::screens::utility::findSetting("touch.pickupMode");
    REQUIRE(viaKey == setting);
}

TEST_CASE("touch pickup pref: MachinePrefsStore setClamped(1) CATCH round-trips through disk",
          "[app][touch][pickup][pref]")
{
    ScopedTempDir tmp("machine_roundtrip");
    const auto file = tmp.file("prefs.txt");

    {
        app::MachinePrefsStore store(file);
        // Unset: the caller-supplied default wins (the store itself holds nothing yet).
        CHECK(store.get(params::SettingId::TouchPickupMode, 0, -1.0f) == -1.0f);
        CHECK(store.size() == 0u);
        store.setClamped(params::SettingId::TouchPickupMode, 0, 1.0f);
        CHECK(store.get(params::SettingId::TouchPickupMode, 0, -1.0f) == 1.0f);
        CHECK(store.size() == 1u);
        REQUIRE(store.save());
    }
    {
        app::MachinePrefsStore reloaded(file);
        CHECK(reloaded.get(params::SettingId::TouchPickupMode, 0, -1.0f) == 1.0f);
        const auto* setting = app::MachinePrefsStore::resolveSetting(params::SettingId::TouchPickupMode);
        REQUIRE(setting != nullptr);
        CHECK(formatted(setting->column, reloaded.get(params::SettingId::TouchPickupMode, 0, 0.0f)) == "CATCH");
    }
}

TEST_CASE("touch pickup pref: MachinePrefsStore disk clamp for 9 and -3", "[app][touch][pickup][pref]")
{
    ScopedTempDir tmp("machine_disk_clamp");
    const auto file = tmp.file("prefs.txt");

    {
        std::ofstream out(file);
        out << "touch.pickupMode 0 9\n";
    }
    {
        app::MachinePrefsStore store(file);
        // Load clamps through the resolved spec: 9 -> 1 (CATCH).
        CHECK(store.get(params::SettingId::TouchPickupMode, 0, -1.0f) == 1.0f);
    }
    {
        std::ofstream out(file);
        out << "touch.pickupMode 0 -3\n";
    }
    {
        app::MachinePrefsStore store(file);
        // Load clamps through the resolved spec: -3 -> 0 (RELATIVE).
        CHECK(store.get(params::SettingId::TouchPickupMode, 0, -1.0f) == 0.0f);
    }
}

TEST_CASE("touch pickup pref: SettingsValues default, clamp and round-trip", "[app][touch][pickup][pref]")
{
    ScopedTempDir tmp("settings_values");
    const auto file = tmp.file("settings.txt");

    {
        app::SettingsValues values(file);
        CHECK(values.touchPickupMode() == 0); // RELATIVE by default
        CHECK(values.get(params::SettingId::TouchPickupMode, 0) == 0.0f);

        values.setTouchPickupMode(1);
        CHECK(values.touchPickupMode() == 1); // CATCH
        CHECK(values.get(params::SettingId::TouchPickupMode, 0) == 1.0f);
        CHECK(values.get("touch.pickupMode", 0) == 1.0f);

        values.setTouchPickupMode(9);
        CHECK(values.touchPickupMode() == 1);
        values.setTouchPickupMode(-3);
        CHECK(values.touchPickupMode() == 0);
        CHECK(values.get(params::SettingId::TouchPickupMode, 0) == 0.0f);

        values.setTouchPickupMode(1);
        REQUIRE(values.save());
    }
    {
        app::SettingsValues reloaded(file);
        CHECK(reloaded.touchPickupMode() == 1);
        CHECK(reloaded.get(params::SettingId::TouchPickupMode, 0) == 1.0f);
    }
}

TEST_CASE("touch pickup pref: SettingsValues disk clamp for 9 and -3", "[app][touch][pickup][pref]")
{
    ScopedTempDir tmp("settings_disk_clamp");
    const auto file = tmp.file("settings.txt");

    {
        std::ofstream out(file);
        out << "touch.pickupMode 0 9\n";
    }
    {
        app::SettingsValues values(file);
        CHECK(values.touchPickupMode() == 1);
    }
    {
        std::ofstream out(file);
        out << "touch.pickupMode 0 -3\n";
    }
    {
        app::SettingsValues values(file);
        CHECK(values.touchPickupMode() == 0);
    }
}
