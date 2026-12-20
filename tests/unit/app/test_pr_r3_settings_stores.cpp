// PR-R3 forensic: ProjectSettingsStore / MachinePrefsStore isolation, round-trip load/save,
// legacy alias keys, invalid/unknown key tolerance, boundary clamping and reset/clear isolation.
#include "app/MachinePrefsStore.h"
#include "app/ProjectSettingsStore.h"
#include "app/SettingsValues.h"
#include "base/Limits.h"
#include "edit/CommandBus.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "model/Project.h"
#include "params/Ids.h"

#include <catch_amalgamated.hpp>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace
{
// Each call gets its own leaf directory under the shared parent so parallel CTest cases never
// delete each other's files; the parent is created but never removed here.
std::filesystem::path scratchRoot(const char* tag)
{
    static std::atomic<uint64_t> counter {0};
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    const auto unique = std::string(tag) + "-" + std::to_string(counter.fetch_add(1)) + "-" + std::to_string(stamp);
    const std::filesystem::path dir = std::filesystem::path(APP_ARTIFACT_DIR) / "pr_r3_settings_stores" / unique;
    std::error_code ec;
    std::filesystem::create_directories(dir, ec);
    return dir;
}

// A prefs file with valid lines plus every invalid/unknown/legacy shape: unknown keys, missing
// fields, non-numeric values, NaN, out-of-range scope, "theme"-alias lines and a legacy text line.
std::string legacyPrefsFileContent()
{
    return "midi.in.clock 0 1\n"
           "ui.theme 0 light\n"
           "theme = light\n"
           "theme light\n"
           "@theme dark\n"
           "@ui.theme dark\n"
           "unknown.key 0 1\n"
           "midi.in.clock 0\n"
           "midi.in.clock abc 1\n"
           "midi.in.clock 0 abc\n"
           "midi.in.clock 0 nan\n"
           "midi.in.clock 70000 1\n"
           "system.lcdBrightness 0 99\n"
           "system.lcdBrightness 0 abc\n"
           "@library.locations a\tb\n"
           "midi.in.clock 0 5\n";
}
} // namespace

TEST_CASE("ProjectSettingsStore: unattached store is inert", "[app][pr-r3]")
{
    app::ProjectSettingsStore ps;
    REQUIRE_FALSE(ps.attached());
    REQUIRE(ps.bus() == nullptr);
    REQUIRE_FALSE(ps.get(params::SettingId::MidiInClock, 0).has_value());
    REQUIRE_FALSE(ps.set(params::SettingId::MidiInClock, 0, 1.0f));
    REQUIRE_FALSE(ps.get(params::SettingId::UiTheme, 0).has_value());
    REQUIRE_FALSE(ps.set(params::SettingId::UiTheme, 0, 1.0f));
}

TEST_CASE("ProjectSettingsStore: attach routes project keys; non-project keys are rejected", "[app][pr-r3]")
{
    edit::CommandBus bus;
    app::ProjectSettingsStore ps;
    ps.attach(&bus);
    REQUIRE(ps.attached());
    REQUIRE(ps.bus() == &bus);

    // Not a project key: the set fails and the get has no value.
    REQUIRE_FALSE(ps.set(params::SettingId::UiScale, 0, 150.0f));
    REQUIRE_FALSE(ps.get(params::SettingId::UiScale, 0).has_value());

    // MIDI clock switch: non-zero writes turn it ON (domain clamps), 0 turns it OFF.
    REQUIRE(ps.set(params::SettingId::MidiInClock, 0, 1.0f));
    {
        const auto v = ps.get(params::SettingId::MidiInClock, 0);
        REQUIRE(v.has_value());
        REQUIRE(v.value() == 1.0f);
    }
    REQUIRE(ps.set(params::SettingId::MidiInClock, 0, 0.0f));
    REQUIRE(ps.get(params::SettingId::MidiInClock, 0).value() == 0.0f);

    // Channel map: an out-of-range write clamps to kMidiChannels; the scope picks the track.
    REQUIRE(ps.set(params::SettingId::MidiInChannel, 0, 99.0f));
    REQUIRE(ps.get(params::SettingId::MidiInChannel, 0).value() == base::kMidiChannels);
    REQUIRE(ps.set(params::SettingId::MidiInChannel, 0, -5.0f));
    REQUIRE(ps.get(params::SettingId::MidiInChannel, 0).value() == 0.0f);
    REQUIRE(ps.set(params::SettingId::MidiInChannel, 5, 3.0f));
    REQUIRE(ps.get(params::SettingId::MidiInChannel, 5).value() == 3.0f);
    REQUIRE(ps.get(params::SettingId::MidiInChannel, 0).value() == 0.0f);
}

TEST_CASE("ProjectSettingsStore: each store sees only its bus's project", "[app][pr-r3]")
{
    edit::CommandBus busA;
    edit::CommandBus busB;
    app::ProjectSettingsStore psA;
    app::ProjectSettingsStore psB;
    psA.attach(&busA);
    psB.attach(&busB);

    // A value set on psA is not visible through psB's project (same scope, same bus-independent default).
    const auto before = psB.get(params::SettingId::MidiInChannel, 5);
    REQUIRE(before.has_value());
    REQUIRE(psA.set(params::SettingId::MidiInChannel, 5, 7.0f));
    REQUIRE(psA.get(params::SettingId::MidiInChannel, 5).value() == 7.0f);
    const auto after = psB.get(params::SettingId::MidiInChannel, 5);
    REQUIRE(after.has_value());
    REQUIRE(after.value() == before.value());
}

TEST_CASE("SettingsValues: spec clamping, non-finite rejection and the legacy theme alias", "[app][pr-r3]")
{
    app::SettingsValues sv;
    const auto* spec = sv.spec(params::SettingId::SystemLcdBrightness);
    REQUIRE(spec != nullptr);
    REQUIRE(spec->minValue == 1.0f);
    REQUIRE(spec->maxValue == 5.0f);

    sv.set(params::SettingId::SystemLcdBrightness, 0, 99.0f);
    REQUIRE(sv.get(params::SettingId::SystemLcdBrightness, 0) == 5.0f);
    sv.set(params::SettingId::SystemLcdBrightness, 0, 0.5f);
    REQUIRE(sv.get(params::SettingId::SystemLcdBrightness, 0) == 1.0f);
    sv.set(params::SettingId::SystemLcdBrightness, 0, std::nanf(""));
    REQUIRE(sv.get(params::SettingId::SystemLcdBrightness, 0) == 1.0f);
    sv.set(params::SettingId::SystemLcdBrightness, 0, -10.0f);
    REQUIRE(sv.get(params::SettingId::SystemLcdBrightness, 0) == 1.0f);

    // UiTheme is canonical dark regardless of the written value, typed or legacy "theme" key.
    sv.set(params::SettingId::UiTheme, 0, 3.0f);
    REQUIRE(sv.get(params::SettingId::UiTheme, 0) == 0.0f);
    sv.set("theme", 0, 3.0f);
    REQUIRE(sv.get("theme", 0) == 0.0f);
}

TEST_CASE("SettingsValues: project routing via attachProject; machine keys stay in the machine store", "[app][pr-r3]")
{
    edit::CommandBus bus;
    app::SettingsValues sv;
    sv.attachProject(&bus);

    sv.set(params::SettingId::MidiInClock, 0, 1.0f);
    REQUIRE(sv.projectSettings().get(params::SettingId::MidiInClock, 0).value() == 1.0f);
    REQUIRE(sv.machinePrefs().get(params::SettingId::MidiInClock, 0, -1.0f) == -1.0f);
    REQUIRE(sv.get(params::SettingId::MidiInClock, 0) == 1.0f);

    sv.set(params::SettingId::UiScale, 0, 500.0f);
    REQUIRE(sv.machinePrefs().get(params::SettingId::UiScale, 0, -1.0f) == 200.0f);
    REQUIRE_FALSE(sv.projectSettings().get(params::SettingId::UiScale, 0).has_value());

    // Without attachProject the project-stored key falls back into the machine store (0 differs from the default 1).
    app::SettingsValues sv2;
    sv2.set(params::SettingId::MidiInClock, 0, 0.0f);
    REQUIRE_FALSE(sv2.projectSettings().get(params::SettingId::MidiInClock, 0).has_value());
    REQUIRE(sv2.machinePrefs().get(params::SettingId::MidiInClock, 0, -1.0f) == 0.0f);
}

TEST_CASE("MachinePrefsStore: defaults, setClamped is un-clamped, text/list, revision", "[app][pr-r3]")
{
    app::MachinePrefsStore m;
    REQUIRE(m.get(params::SettingId::UiScale, 0, 123.0f) == 123.0f);
    REQUIRE(m.size() == 0u);
    m.setClamped(params::SettingId::UiScale, 0, 150.0f);
    REQUIRE(m.get(params::SettingId::UiScale, 0, -1.0f) == 150.0f);
    REQUIRE(m.size() == 1u);
    REQUIRE(m.revision() == 1u);
    REQUIRE(m.save() == true); // no file: nothing to write
    // setClamped stores the value as given; clamping happens on load/spec paths
    m.setClamped(params::SettingId::SystemLcdBrightness, 0, 99.0f);
    REQUIRE(m.get(params::SettingId::SystemLcdBrightness, 0, -1.0f) == 99.0f);

    m.setText("library.locations", "C:\\x");
    REQUIRE(m.text("library.locations") == "C:\\x");
    m.setText("library.locations", "");
    REQUIRE(m.text("library.locations").empty());
    m.setList("chords", {"A", "B", "C"});
    REQUIRE(m.list("chords") == std::vector<std::string> {"A", "B", "C"});
    m.setList("chords", {"A"});
    REQUIRE(m.list("chords") == std::vector<std::string> {"A"});
    // items with a tab or an empty entry are dropped from a list
    m.setList("bad", {"x", "a\tb", ""});
    REQUIRE(m.text("bad") == "x");
    REQUIRE(m.list("bad") == std::vector<std::string> {"x"});
    // text newlines are stripped
    m.setText("k", "a\nb\rc");
    REQUIRE(m.text("k") == "abc");
}

TEST_CASE("MachinePrefsStore: file load maps legacy aliases, ignores invalid/unknown lines and clamps", "[app][pr-r3]")
{
    const auto dir = scratchRoot("prefs_file_load");
    const auto file = dir / "prefs.txt";
    {
        std::ofstream out(file);
        out << legacyPrefsFileContent();
    }
    {
        app::MachinePrefsStore m(file);
        // legacy "theme" / "ui.theme" lines all map to the canonical dark theme (0)
        REQUIRE(m.get(params::SettingId::UiTheme, 0, 9.0f) == 0.0f);
        // the valid lines load, with values clamped by the setting's spec
        REQUIRE(m.get(params::SettingId::MidiInClock, 0, -1.0f) == 1.0f);
        REQUIRE(m.get(params::SettingId::SystemLcdBrightness, 0, -1.0f) == 5.0f);
        // only the three valid value entries exist
        REQUIRE(m.size() == 3u);
        // skipped keys have no entry
        REQUIRE(m.get(params::SettingId::MidiInClock, 1, -1.0f) == -1.0f);
        REQUIRE(m.get(params::SettingId::SystemLcdBrightness, 1, -1.0f) == -1.0f);
        // legacy text line
        REQUIRE(m.text("library.locations") == "a\tb");
        REQUIRE(m.list("library.locations") == std::vector<std::string> {"a", "b"});
        // "@theme" / "@ui.theme" lines are dropped
        REQUIRE(m.text("theme").empty());
        REQUIRE(m.text("ui.theme").empty());
    }
}

TEST_CASE("MachinePrefsStore: save round-trip, per-store isolation and text clear", "[app][pr-r3]")
{
    const auto dir = scratchRoot("prefs_save_roundtrip");
    const auto file = dir / "rt.txt";
    {
        app::MachinePrefsStore m(file);
        m.setClamped(params::SettingId::SystemLcdBrightness, 0, 2);
        m.setText("library.locations", "a\tb");
        m.setList("chords", {"x", "y"});
        REQUIRE(m.save());
    }
    {
        app::MachinePrefsStore m2(file);
        REQUIRE(m2.get(params::SettingId::SystemLcdBrightness, 0, -1.0f) == 2.0f);
        REQUIRE(m2.text("library.locations") == "a\tb");
        REQUIRE(m2.list("chords") == std::vector<std::string> {"x", "y"});
    }
    // stores on the same file are isolated in memory
    {
        app::MachinePrefsStore a(file);
        app::MachinePrefsStore b(file);
        REQUIRE(a.get(params::SettingId::UiScale, 0, -1.0f) == -1.0f);
        a.setClamped(params::SettingId::UiScale, 0, 150.0f);
        REQUIRE(a.get(params::SettingId::UiScale, 0, -1.0f) == 150.0f);
        REQUIRE(b.get(params::SettingId::UiScale, 0, -1.0f) == -1.0f);
        b.setText("z", "1");
        a.setText("z", "2");
        REQUIRE(b.text("z") == "1");
        // clear in a does not clear b
        a.setText("z", "");
        REQUIRE(b.text("z") == "1");
        REQUIRE(a.text("z").empty());
    }
}
