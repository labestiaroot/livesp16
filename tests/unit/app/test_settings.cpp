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
