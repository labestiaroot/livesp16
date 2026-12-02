#include "app/Settings.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <string>
#include <utility>
#include <vector>

TEST_CASE("command line keys")
{
    const std::array<const char*, 4> args {"--audio_device=null", "run_seconds=2", "--list_audio", "--x=a=b"};
    auto s = app::parseCommandLine(args);
    REQUIRE(s.ok());
    REQUIRE(s.value().at("audio_device") == "null");
    REQUIRE(s.value().at("run_seconds") == "2");
    REQUIRE(s.value().at("list_audio") == "1");
    REQUIRE(s.value().at("x") == "a=b");
    const std::array<const char*, 1> bad {"oops"};
    REQUIRE_FALSE(app::parseCommandLine(bad).ok());
    const std::array<const char*, 1> help {"-h"};
    REQUIRE(app::parseCommandLine(help).value().contains("help"));
}

TEST_CASE("config text merges under the command line")
{
    hal::PlatformSettings s {{"audio_rate", "48000"}};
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
    hal::PlatformSettings s {{"audio_rate", "48000"}};
    const std::vector<std::pair<std::string, std::string>> env {
        {"LIVESP16_AUDIO_RATE", "44100"}, {"LIVESP16_AUDIO_DEVICE", "null"}, {"LIVESP16_", "empty"},
        {"LIVESP16_V2_SCALE", "2"}, {"OTHER_KEY", "x"}};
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
    REQUIRE(v2 == hal::PlatformSettings {{"scale", "2"}});
}

#include "app/DevConsole.h"

TEST_CASE("dev console dispatches commands")
{
    app::DevConsole c;
    int calls = 0;
    c.add("echo", "say it back", [&](std::string_view a) {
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
        hal::PlatformSettings s {{"devMode", "1"}, {"settings.devMode", "1"}, {"app_dev_mode", "1"}, {"console", "1"}};
        const std::vector<std::pair<std::string, std::string>> env {{"LIVESP16_DEV_MODE", offVal}};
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
        hal::PlatformSettings s {{"console", "1"}};
        const std::vector<std::pair<std::string, std::string>> env {{"LIVESP16_APP_DEV_MODE", "0"}};
        app::mergeEnvironment(env, "LIVESP16_", s);
        CHECK(app::isDevModeDisabled(s));
        CHECK_FALSE(app::devModeEnabled(s));
        CHECK(s.at("console") == "0");
    }

    // Command-line --dev_mode=0 also neutralizes --console=1 / --devMode=1.
    {
        const std::array<const char*, 3> args {"--devMode=1", "--console=1", "--dev_mode=0"};
        auto parsed = app::parseCommandLine(args);
        REQUIRE(parsed.ok());
        CHECK(app::isDevModeDisabled(parsed.value()));
        CHECK_FALSE(app::devModeEnabled(parsed.value()));
        CHECK(parsed.value().at("console") == "0");
    }

    // Positive control: LIVESP16_DEV_MODE=1 enables dev mode when nothing locks it off.
    {
        hal::PlatformSettings s;
        const std::vector<std::pair<std::string, std::string>> env {{"LIVESP16_DEV_MODE", "1"}};
        app::mergeEnvironment(env, "LIVESP16_", s);
        CHECK_FALSE(app::isDevModeDisabled(s));
        CHECK(app::devModeEnabled(s));
    }
}
