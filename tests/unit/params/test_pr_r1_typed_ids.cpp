// PR-R1 forensic: typed IDs (SettingId/RouteId/MeterBusId) round-trip & boundary fuzzing, Formatters helpers.
#include "params/Ids.h"
#include "params/Formatters.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>

using params::SettingId;
using params::RouteId;
using params::MeterBusId;

TEST_CASE("pr_r1: SettingId/RouteId/MeterBusId round-trip for every enum value", "[params][pr_r1]")
{
    // SettingId
    for (std::size_t i = 0; i < params::kSettingCount; ++i)
    {
        const auto id = static_cast<SettingId>(i);
        const auto s = params::toString(id);
        INFO("SettingId index " << i);
        CHECK_FALSE(s.empty());
        const auto back = params::settingIdFromString(s);
        REQUIRE(back.has_value());
        CHECK(*back == id);
        // template fromString
        const auto back2 = params::fromString<SettingId>(s);
        REQUIRE(back2.has_value());
        CHECK(*back2 == id);
    }
    // RouteId
    for (std::size_t i = 0; i < params::kRouteCount; ++i)
    {
        const auto id = static_cast<RouteId>(i);
        const auto s = params::toString(id);
        INFO("RouteId index " << i);
        CHECK_FALSE(s.empty());
        const auto back = params::routeIdFromString(s);
        REQUIRE(back.has_value());
        CHECK(*back == id);
        const auto back2 = params::fromString<RouteId>(s);
        REQUIRE(back2.has_value());
        CHECK(*back2 == id);
    }
    // MeterBusId
    for (std::size_t i = 0; i < params::kMeterBusCount; ++i)
    {
        const auto id = static_cast<MeterBusId>(i);
        const auto s = params::toString(id);
        INFO("MeterBusId index " << i);
        CHECK_FALSE(s.empty());
        const auto back = params::meterBusIdFromString(s);
        REQUIRE(back.has_value());
        CHECK(*back == id);
        const auto back2 = params::fromString<MeterBusId>(s);
        REQUIRE(back2.has_value());
        CHECK(*back2 == id);
    }
}

TEST_CASE("pr_r1: legacy alias 'theme' resolves to canonical SettingId::UiTheme", "[params][pr_r1]")
{
    const auto a = params::settingIdFromString("theme");
    REQUIRE(a.has_value());
    CHECK(*a == SettingId::UiTheme);
    const auto b = params::fromString<SettingId>("theme");
    REQUIRE(b.has_value());
    CHECK(*b == SettingId::UiTheme);
    // canonical key still works
    CHECK(params::toString(SettingId::UiTheme) == std::string_view("ui.theme"));
}

TEST_CASE("pr_r1: invalid/empty/malformed/case-mismatched/unknown strings return nullopt", "[params][pr_r1]")
{
    // SettingId
    for (const char* bad : {"", " ", "Theme", "THEME", "ui.Theme", "ui.theme ", " ui.theme", "no.such.key",
                            "theme ", "midi.in.clockx", "audio.hwlimiter"})
    {
        INFO(bad);
        CHECK_FALSE(params::settingIdFromString(bad).has_value());
        CHECK_FALSE(params::fromString<SettingId>(bad).has_value());
    }
    // RouteId
    for (const char* bad : {"", " ", "Arranger", "ARRANGER", "arranger ", " nope", "fx.slotsx"})
    {
        INFO(bad);
        CHECK_FALSE(params::routeIdFromString(bad).has_value());
        CHECK_FALSE(params::fromString<RouteId>(bad).has_value());
    }
    // MeterBusId
    for (const char* bad : {"", " ", "Master", "MASTER", "master ", "sendb", "SendB"})
    {
        INFO(bad);
        CHECK_FALSE(params::meterBusIdFromString(bad).has_value());
        CHECK_FALSE(params::fromString<MeterBusId>(bad).has_value());
    }
    // out-of-range enum cast toString returns empty (boundary)
    CHECK(params::toString(static_cast<SettingId>(params::kSettingCount)).empty());
    CHECK(params::toString(static_cast<RouteId>(params::kRouteCount)).empty());
    CHECK(params::toString(static_cast<MeterBusId>(params::kMeterBusCount)).empty());
}

TEST_CASE("pr_r1: every SettingId has non-empty canonical settingLabel", "[params][pr_r1]")
{
    for (std::size_t i = 0; i < params::kSettingCount; ++i)
    {
        const auto id = static_cast<SettingId>(i);
        const auto lbl = params::settingLabel(id);
        INFO(i);
        CHECK_FALSE(lbl.empty());
    }
    // boundary
    CHECK(params::settingLabel(static_cast<SettingId>(params::kSettingCount)).empty());

    // 6 previously shadowed keys return consistent canonical labels.
    CHECK(params::settingLabel(SettingId::AudioHwLimiter) == std::string_view("ANALOG INPUT LIMITER"));
    CHECK(params::settingLabel(SettingId::MidiCcResend) == std::string_view("CC RESEND"));
    CHECK(params::settingLabel(SettingId::SystemDeveloperMode) == std::string_view("DEVELOPER MODE"));
    CHECK(params::settingLabel(SettingId::AudioMasterLimiter) == std::string_view("MASTER LIMITER"));
    CHECK(params::settingLabel(SettingId::PlaybackSequenceFollow) == std::string_view("SEQUENCE FOLLOW"));
    CHECK(params::settingLabel(SettingId::PdjlAllowAllPlayers) == std::string_view("ALLOW ALL PLAYERS"));
}

TEST_CASE("pr_r1: Formatters boundary values", "[params][pr_r1]")
{
    char buf[64];

    // formatInteger
    CHECK(params::formatInteger(nullptr, 0.0f, buf, sizeof buf) > 0);
    CHECK(std::string(buf) == "0");
    CHECK(params::formatInteger(nullptr, -3.6f, buf, sizeof buf) > 0);
    CHECK(std::string(buf) == "-4");
    CHECK(params::formatInteger(nullptr, 127.0f, buf, sizeof buf) > 0);
    CHECK(std::string(buf) == "127");

    // formatNudgePercent
    CHECK(params::formatNudgePercent(nullptr, 0.0f, buf, sizeof buf) > 0);
    CHECK(std::string(buf) == "0%");
    CHECK(params::formatNudgePercent(nullptr, -5.0f, buf, sizeof buf) > 0);
    CHECK(std::string(buf) == "-5%");
    CHECK(params::formatNudgePercent(nullptr, 10.0f, buf, sizeof buf) > 0);
    CHECK(std::string(buf) == "10%");

    // formatOffOn
    CHECK(params::formatOffOn(nullptr, 0.0f, buf, sizeof buf) > 0);
    CHECK(std::string(buf) == "OFF");
    CHECK(params::formatOffOn(nullptr, 1.0f, buf, sizeof buf) > 0);
    CHECK(std::string(buf) == "ON");
    // out of range -> numeric
    CHECK(params::formatOffOn(nullptr, 2.0f, buf, sizeof buf) > 0);
    CHECK(std::string(buf) == "2");
    CHECK(params::formatOffOn(nullptr, -1.0f, buf, sizeof buf) > 0);
    CHECK(std::string(buf) == "-1");

    // formatLabel with custom labels
    {
        static constexpr std::string_view labs[] = {"LOW", "MID", "HIGH"};
        params::EnumLabels L {labs, 3};
        CHECK(params::formatLabel(&L, 0.0f, buf, sizeof buf) > 0);
        CHECK(std::string(buf) == "LOW");
        CHECK(params::formatLabel(&L, 1.4f, buf, sizeof buf) > 0);
        CHECK(std::string(buf) == "MID");
        CHECK(params::formatLabel(&L, 2.0f, buf, sizeof buf) > 0);
        CHECK(std::string(buf) == "HIGH");
        // out of range -> numeric
        CHECK(params::formatLabel(&L, 99.0f, buf, sizeof buf) > 0);
        CHECK(std::string(buf) == "99");
        CHECK(params::formatLabel(&L, -1.0f, buf, sizeof buf) > 0);
        CHECK(std::string(buf) == "-1");
    }

    // null/zero buffer safety (no crash)
    CHECK(params::formatInteger(nullptr, 5.0f, buf, 0) >= 0);
}
