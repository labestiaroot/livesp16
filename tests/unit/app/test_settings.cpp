#include "app/Settings.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <string>
#include <utility>
#include <vector>

TEST_CASE("command line keys")
{
    const std::array<const char*, 4> args{"--audio_device=null", "run_seconds=2", "--list_audio", "--x=a=b"};
    auto s = app::parseCommandLine(args);
    REQUIRE(s.ok());
    REQUIRE(s.value().at("audio_device") == "null");
    REQUIRE(s.value().at("run_seconds") == "2");
    REQUIRE(s.value().at("list_audio") == "1");
    REQUIRE(s.value().at("x") == "a=b");
    const std::array<const char*, 1> bad{"oops"};
    REQUIRE_FALSE(app::parseCommandLine(bad).ok());
    const std::array<const char*, 1> help{"-h"};
    REQUIRE(app::parseCommandLine(help).value().contains("help"));
}

TEST_CASE("config text merges under the command line")
{
    hal::PlatformSettings s{{"audio_rate", "48000"}};
    app::mergeConfigText("# comment\n audio_rate = 44100\naudio_period=128 # trailing\n\nnoequals\n=x\r\n", s);
    REQUIRE(s.at("audio_rate") == "48000");
    REQUIRE(s.at("audio_period") == "128");
    REQUIRE(s.size() == 2);
}

TEST_CASE("environment prefix follows the boot menu's rule")
{
    REQUIRE(app::environmentPrefix("livesp16") == "LIVESP16_");
    REQUIRE(app::environmentPrefix("livesp16-v2") == "LIVESP16_V2_");
    REQUIRE(app::environmentPrefix("My App.2") == "MY_APP_2_");
}

TEST_CASE("environment merges under the command line and over the config file")
{
    hal::PlatformSettings s{{"audio_rate", "48000"}};
    const std::vector<std::pair<std::string, std::string>> env{{"LIVESP16_AUDIO_RATE", "44100"},
                                                               {"LIVESP16_AUDIO_DEVICE", "null"},
                                                               {"LIVESP16_", "empty"},
                                                               {"LIVESP16_V2_SCALE", "2"},
                                                               {"OTHER_KEY", "x"}};
    app::mergeEnvironment(env, "LIVESP16_", s);
    REQUIRE(s.at("audio_rate") == "48000");
    REQUIRE(s.at("audio_device") == "null");
    REQUIRE(s.at("v2_scale") == "2"); // an unknown key, ignored like any other
    REQUIRE(s.size() == 3);
    app::mergeConfigText("audio_device=default\nresume=0\n", s);
    REQUIRE(s.at("audio_device") == "null");
    REQUIRE(s.at("resume") == "0");

    hal::PlatformSettings v2;
    app::mergeEnvironment(env, "LIVESP16_V2_", v2);
    REQUIRE(v2 == hal::PlatformSettings{{"scale", "2"}});
}

#include "app/DevConsole.h"

TEST_CASE("dev console dispatches commands")
{
    app::DevConsole c;
    int calls = 0;
    c.add("echo", "say it back",
          [&](std::string_view a)
          {
              ++calls;
              return std::string(a) + "\n";
          });
    REQUIRE(c.run("  echo hello world ") == "hello world\n");
    REQUIRE(calls == 1);
    REQUIRE(c.run("").empty());
    REQUIRE(c.run("nope").starts_with("unknown command: nope"));
    const auto help = c.run("help");
    REQUIRE(help.find("echo") != std::string::npos);
    REQUIRE(help.find("say it back") != std::string::npos);
    REQUIRE(c.poll() == 0);
}

TEST_CASE("H-3: LIVESP16_DEV_MODE=0 fail-closed overrides devMode, dev_mode, app_dev_mode and console")
{
    for (const char* offVal : {"0", "false", "FALSE", "off", "no"})
    {
        CAPTURE(offVal);
        hal::PlatformSettings s{{"devMode", "1"}, {"settings.devMode", "1"}, {"app_dev_mode", "1"}, {"console", "1"}};
        const std::vector<std::pair<std::string, std::string>> env{{"LIVESP16_DEV_MODE", offVal}};
        app::mergeEnvironment(env, "LIVESP16_", s);
        CHECK(app::isDevModeDisabled(s));
        CHECK_FALSE(app::devModeEnabled(s));
        CHECK(s.at("dev_mode") == "0");
        CHECK(s.at("devMode") == "0");
        CHECK(s.at("settings.devMode") == "0");
        CHECK(s.at("app_dev_mode") == "0");
        CHECK(s.at("console") == "0");

        app::mergeConfigText("dev_mode=1\ndevMode=true\nsettings.devMode=on\napp_dev_mode=yes\nconsole=1\n", s);
        CHECK(app::isDevModeDisabled(s));
        CHECK_FALSE(app::devModeEnabled(s));
        CHECK(s.at("dev_mode") == "0");
        CHECK(s.at("console") == "0");
    }

    // LIVESP16_APP_DEV_MODE=0 also locks off dev mode and console.
    {
        hal::PlatformSettings s{{"console", "1"}};
        const std::vector<std::pair<std::string, std::string>> env{{"LIVESP16_APP_DEV_MODE", "0"}};
        app::mergeEnvironment(env, "LIVESP16_", s);
        CHECK(app::isDevModeDisabled(s));
        CHECK_FALSE(app::devModeEnabled(s));
        CHECK(s.at("console") == "0");
    }

    // Command-line --dev_mode=0 also neutralizes --console=1 / --devMode=1.
    {
        const std::array<const char*, 3> args{"--devMode=1", "--console=1", "--dev_mode=0"};
        auto parsed = app::parseCommandLine(args);
        REQUIRE(parsed.ok());
        CHECK(app::isDevModeDisabled(parsed.value()));
        CHECK_FALSE(app::devModeEnabled(parsed.value()));
        CHECK(parsed.value().at("console") == "0");
    }

    // Positive control: LIVESP16_DEV_MODE=1 enables dev mode when nothing locks it off.
    {
        hal::PlatformSettings s;
        const std::vector<std::pair<std::string, std::string>> env{{"LIVESP16_DEV_MODE", "1"}};
        app::mergeEnvironment(env, "LIVESP16_", s);
        CHECK_FALSE(app::isDevModeDisabled(s));
        CHECK(app::devModeEnabled(s));
    }
}

#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/SettingsValues.h"
#include "edit/CommandBus.h"
#include "gui/screens/utility/SettingsList.h"
#include "gui/screens/utility/UtilityView.h"

#include <algorithm>
#include <filesystem>

TEST_CASE(
    "SPEC-D2-16, SPEC-D2-17 & SPEC-D2-25: SettingsValues persistence, fail-closed developerMode & Utility 2-pane UI",
    "[app][prd2][spec-d2-16][spec-d2-17][spec-d2-25]")
{
    namespace fs = std::filesystem;
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "prd2-settings";
    std::error_code ec;
    fs::remove_all(dir, ec);
    fs::create_directories(dir);
    const auto file = dir / "settings.txt";

    // 1. Fresh SettingsValues defaults both developerMode and sequenceFollow to false (fail-closed).
    {
        app::SettingsValues sv(file);
        REQUIRE_FALSE(sv.developerMode());
        REQUIRE_FALSE(sv.sequenceFollow());

        sv.setSequenceFollow(true);
        sv.setDeveloperMode(true);
        REQUIRE(sv.sequenceFollow());
        REQUIRE(sv.developerMode());
        REQUIRE(sv.save());
    }

    // 2. Reload from disk confirms round-trip persistence for sequenceFollow & developerMode.
    {
        app::SettingsValues sv(file);
        CHECK(sv.sequenceFollow());
        CHECK(sv.developerMode());

        // Fail-closed lock-off (LIVESP16_DEV_MODE=0) overrides persisted developerMode = true -> false.
        sv.setDevModeLockedOff(true);
        CHECK_FALSE(sv.developerMode());
        sv.setDeveloperMode(true);
        CHECK_FALSE(sv.developerMode());
    }

    // 3. Utility 2-pane modal UI checks: AUDIO Plug-and-Play when developerMode == false (PR-C0b: ENGINE +
    //    LIMITERS + ROUTING always shown, ANALOG INPUT LIMITER with this analog-loop view, MAIN..HEADPHONES
    //    visible but disabled -- rowLabels lists rows regardless of availability),
    //    DISPLAY zero Light option, DEVELOPER MODE: ON reveals dev controls, touchCalibration modal == false.
    {
        app::SettingsValues sv;
        gui::screens::utility::UtilityView view;
        view.backlight = view.standby = view.touchCalibration = true;
        view.filter = "ANALOG (filter loop)";

        const auto audioPlugAndPlay = gui::screens::utility::rowLabels("utility.audio", sv, &view);
        REQUIRE(audioPlugAndPlay == std::vector<std::string>{"BUFFER SIZE", "AUDIO INTERFACE", "STRETCH ENGINE",
                                                             "INPUT LATENCY", "MASTER LIMITER", "SOFT LIMITER",
                                                             "ANALOG INPUT LIMITER", "AFS SEND", "AFS RETURN",
                                                             "OUTPUTS MATRIX"});

        const auto sysOff = gui::screens::utility::rowLabels("utility.system", sv, &view);
        CHECK(std::find(sysOff.begin(), sysOff.end(), "DEVELOPER MODE") != sysOff.end());
        CHECK(std::find(sysOff.begin(), sysOff.end(), "KEYBOARD MAP") == sysOff.end());

        // Flip DEVELOPER MODE -> ON: reveals dev/desktop rows in AUDIO & SYSTEM.
        sv.setDeveloperMode(true);
        const auto audioDev = gui::screens::utility::rowLabels("utility.audio", sv, &view);
        CHECK(audioDev.size() > 4u);
        CHECK(std::find(audioDev.begin(), audioDev.end(), "PARITY MODE") != audioDev.end());
        const auto sysOn = gui::screens::utility::rowLabels("utility.system", sv, &view);
        CHECK(std::find(sysOn.begin(), sysOn.end(), "KEYBOARD MAP") != sysOn.end());

        // ui.theme has zero "LIGHT" option (single TORAIZ PRO STUDIO dark theme).
        const auto* themeSpec = sv.spec("ui.theme");
        REQUIRE(themeSpec != nullptr);
        CHECK(themeSpec->maxValue == themeSpec->minValue);
        char themeBuf[32];
        themeSpec->formatValue(0.0f, themeBuf, sizeof themeBuf);
        CHECK(std::string_view(themeBuf).find("LIGHT") == std::string_view::npos);
    }

    // 4. Live Shell check: utility is modal == true, utility.touchCalibration is modal == false (full-screen).
    {
        app::EngineHost engine(2, 0, 44100.0);
        edit::CommandBus bus;
        app::GuiHost gui(bus, &engine, "");
        gui::DrawList dl;
        gui.shell().frame(dl, 1000.0);
        REQUIRE(gui.shell().open("utility"));
        gui.shell().frame(dl, 1500.0);
        CHECK(gui.shell().current().modal);

        REQUIRE(gui.shell().open("utility.touchCalibration"));
        gui.shell().frame(dl, 2000.0);
        CHECK_FALSE(gui.shell().current().modal);
    }

    fs::remove_all(dir, ec);
}
