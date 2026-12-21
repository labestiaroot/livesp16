// PR-COV-1 QA (params): ParamSpec::format buffer/precision regressions, fromParam boundaries through setRaw,
// invalid-id fallback, and full-catalogue sweeps over scopes, lookups, normalised/MIDI mapping and formatting.
#include "model/Project.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <string_view>
#include <utility>

using params::ParamId;
using params::ParamScope;

namespace
{
std::string formattedText(const params::ParamSpec& spec, double value)
{
    char buffer[128]{};
    const int len = spec.format(value, buffer, static_cast<int>(sizeof(buffer)));
    REQUIRE(len >= 0);
    REQUIRE(len < static_cast<int>(sizeof(buffer)));
    return std::string(buffer, static_cast<std::size_t>(len));
}

base::Scope projectScope()
{
    return base::Scope::project();
}

base::Scope sceneScope(int scene)
{
    return base::Scope::ofScene(base::SceneIndex{scene});
}

base::Scope trackScope2(int scene, int track)
{
    return base::Scope::ofTrack(base::SceneIndex{scene}, base::TrackIndex{track});
}

// Whether a Project-level lookup/write with this scope object reaches the bound root. Project parameters ignore the
// scope object entirely; scene parameters need a valid scene; track parameters need both. Unbound (lock-only)
// parameters fit nowhere.
bool fitsScope(const params::ParamSpec& spec, const base::Scope& scope)
{
    if (! spec.bind.bound())
        return false;
    switch (spec.scope)
    {
    case ParamScope::Project:
        return true;
    case ParamScope::Scene:
        return scope.scene.valid();
    case ParamScope::Track:
        return scope.scene.valid() && scope.track.valid();
    }
    return false;
}

double otherEnd(const params::ParamSpec& spec, double currentParamValue)
{
    return currentParamValue == spec.clamp(spec.maxValue) ? spec.minValue : spec.maxValue;
}

double otherRawEnd(const params::ParamSpec& spec, double currentRawValue)
{
    return currentRawValue == spec.maxValue ? spec.minValue : spec.maxValue;
}
} // namespace

TEST_CASE("cov1.params.format: tiny buffers, canaries, null/zero sizes and full-length returns", "[cov1][params]")
{
    const auto& stretch = params::spec(ParamId::PlaybackStretch); // "MASTER TEMPO", length 12
    constexpr int kFullLen = 12;

    SECTION("sizes 1, 2, 4 and 8 truncate, NUL-terminate and never touch bytes past the buffer")
    {
        const std::array<int, 4> sizes{1, 2, 4, 8};
        for (const int size : sizes)
        {
            CAPTURE(size);
            std::array<char, 16> storage{};
            storage.fill('Z');
            const int len = stretch.format(2.0, storage.data(), size);
            CHECK(len == kFullLen);
            REQUIRE(size >= 1);
            CHECK(storage[static_cast<std::size_t>(size - 1)] == '\0');
            CHECK(std::string(storage.data()) ==
                  std::string("MASTER TEMPO").substr(0, static_cast<std::size_t>(size - 1)));
            for (int i = size; i < 16; ++i)
                CHECK(storage[static_cast<std::size_t>(i)] == 'Z');
        }
    }

    SECTION("a null buffer returns the full length at size 0 and at size 16")
    {
        CHECK(stretch.format(2.0, nullptr, 0) == kFullLen);
        CHECK(stretch.format(2.0, nullptr, 16) == kFullLen);
    }

    SECTION("size 0 and negative sizes with a real buffer leave every byte untouched")
    {
        for (const int size : {0, -5})
        {
            CAPTURE(size);
            std::array<char, 16> storage{};
            storage.fill('Z');
            CHECK(stretch.format(2.0, storage.data(), size) == kFullLen);
            for (const char c : storage)
                CHECK(c == 'Z');
        }
    }

    SECTION("full-length returns agree with the large-buffer text")
    {
        char buffer[64]{};
        const auto& pitch = params::spec(ParamId::PlaybackPitch);
        CHECK(pitch.format(1.5, buffer, static_cast<int>(sizeof(buffer))) == 7);
        CHECK(std::string(buffer) == "+1.5 st");
        CHECK(params::spec(ParamId::ProjectSwing).format(54.0, buffer, static_cast<int>(sizeof(buffer))) == 3);
        CHECK(std::string(buffer) == "54%");
        CHECK(params::spec(ParamId::MidiLength).format(0.25, buffer, static_cast<int>(sizeof(buffer))) == 9);
        CHECK(std::string(buffer) == "0.25 STEP");
    }
}

TEST_CASE("cov1.params.format: long unit/label clamping, negative notes, precision, signs and enum fallback",
          "[cov1][params]")
{
    SECTION("a 120-char unit clamps cleanly to 95 bytes of the 96-byte scratch buffer")
    {
        const std::string longUnit(120, 'u');
        params::ParamSpec spec{};
        spec.type = params::ParamType::Integer;
        spec.minValue = 0.0;
        spec.maxValue = 1000.0;
        spec.defaultValue = 0.0;
        spec.coarseStep = 1.0;
        spec.fineStep = 1.0;
        spec.unit = longUnit;
        char buffer[128]{};
        const int len = spec.format(5.0, buffer, static_cast<int>(sizeof(buffer)));
        CHECK(len == 95);
        CHECK(std::string(buffer, static_cast<std::size_t>(len)) == std::string("5 ") + std::string(93, 'u'));
        CHECK(buffer[95] == '\0');
    }

    SECTION("a 120-char specialLabel clamps to 95 bytes and omits the unit")
    {
        const std::string longLabel(120, 's');
        params::ParamSpec spec{};
        spec.type = params::ParamType::Integer;
        spec.minValue = 0.0;
        spec.maxValue = 10.0;
        spec.defaultValue = 0.0;
        spec.coarseStep = 1.0;
        spec.fineStep = 1.0;
        spec.unit = "STEP";
        spec.specialValue = 10.0;
        spec.specialLabel = longLabel;
        char buffer[128]{};
        const int len = spec.format(10.0, buffer, static_cast<int>(sizeof(buffer)));
        CHECK(len == 95);
        CHECK(std::string(buffer, static_cast<std::size_t>(len)) == std::string(95, 's'));
        // The non-special value still carries its unit with a single space.
        CHECK(formattedText(spec, 9.0) == "9 STEP");
        // A short special label omits the unit outright.
        spec.specialLabel = "MAXED";
        CHECK(formattedText(spec, 10.0) == "MAXED");
    }

    SECTION("negative Note pitch classes wrap: C-2 .. B9")
    {
        params::ParamSpec spec{};
        spec.type = params::ParamType::Note;
        spec.minValue = -24.0;
        spec.maxValue = 119.0;
        spec.defaultValue = 0.0;
        spec.coarseStep = 1.0;
        spec.fineStep = 1.0;
        CHECK(formattedText(spec, -1.0) == "B0");
        CHECK(formattedText(spec, -12.0) == "C-1");
        CHECK(formattedText(spec, -13.0) == "B-1");
        CHECK(formattedText(spec, -24.0) == "C-2");
        CHECK(formattedText(spec, 0.0) == "C0");
        CHECK(formattedText(spec, 11.0) == "B0");
        CHECK(formattedText(spec, 60.0) == "C5");
        CHECK(formattedText(spec, 119.0) == "B9");
    }

    SECTION("Continuous precision follows fineStep: 0..4 decimals")
    {
        const std::array<std::pair<double, const char*>, 5> cases{
            {{1.0, "1"}, {0.1, "1.3"}, {0.01, "1.26"}, {0.001, "1.260"}, {0.0001, "1.2600"}}};
        for (const auto& [fineStep, expected] : cases)
        {
            CAPTURE(fineStep);
            params::ParamSpec spec{};
            spec.type = params::ParamType::Continuous;
            spec.minValue = -100.0;
            spec.maxValue = 100.0;
            spec.defaultValue = 0.0;
            spec.coarseStep = 1.0;
            spec.fineStep = fineStep;
            spec.unit = {};
            CHECK(formattedText(spec, 1.26) == expected);
        }
    }

    SECTION("bipolar Integer sign prefix: '+' only for a positive value")
    {
        params::ParamSpec spec{};
        spec.type = params::ParamType::Integer;
        spec.minValue = -10.0;
        spec.maxValue = 10.0;
        spec.defaultValue = 0.0;
        spec.coarseStep = 1.0;
        spec.fineStep = 1.0;
        spec.flags = params::kBipolar;
        CHECK(formattedText(spec, 5.0) == "+5");
        CHECK(formattedText(spec, -5.0) == "-5");
        CHECK(formattedText(spec, 0.0) == "0");
        // Non-bipolar integers never gain a sign.
        spec.flags = 0;
        CHECK(formattedText(spec, 5.0) == "5");
        // The catalogue's bipolar pan agrees.
        CHECK(formattedText(params::spec(ParamId::TrackPan), 12.0) == "+12");
        CHECK(formattedText(params::spec(ParamId::TrackPan), -12.0) == "-12");
        CHECK(formattedText(params::spec(ParamId::TrackPan), 0.0) == "0");
    }

    SECTION("Enum and Bool with empty enumLabels fall back to the integer spelling")
    {
        params::ParamSpec spec{};
        spec.type = params::ParamType::Enum;
        spec.minValue = 0.0;
        spec.maxValue = 5.0;
        spec.defaultValue = 0.0;
        spec.coarseStep = 1.0;
        spec.fineStep = 1.0;
        spec.enumLabels = {};
        CHECK(formattedText(spec, 2.0) == "2");
        CHECK(formattedText(spec, 5.0) == "5");

        params::ParamSpec boolean{};
        boolean.type = params::ParamType::Bool;
        boolean.minValue = 0.0;
        boolean.maxValue = 1.0;
        boolean.defaultValue = 0.0;
        boolean.coarseStep = 1.0;
        boolean.fineStep = 1.0;
        boolean.enumLabels = {};
        CHECK(formattedText(boolean, 1.0) == "1");
        CHECK(formattedText(boolean, 0.0) == "0");
    }
}

TEST_CASE("cov1.params.fromParam: setRaw boundaries for optional, bool, enum, int, int64 and double fields",
          "[cov1][params]")
{
    const double nanValue = std::numeric_limits<double>::quiet_NaN();
    const double posInf = std::numeric_limits<double>::infinity();
    const double negInf = -posInf;
    const double huge = 1.0e300;

    auto project = model::newProject();
    REQUIRE(project != nullptr);
    auto& track = project->scenes[0].tracks[0];
    const auto trackScope0 = trackScope2(0, 0);
    const auto sceneScope0 = sceneScope(0);
    const auto projectScope0 = projectScope();

    SECTION("SceneBpm optional<double>: 0, -0.0 and every non-finite become nullopt; finite values persist")
    {
        const auto resetBpm = [&] { project->scenes[0].bpm = 42.0; };

        resetBpm();
        CHECK(params::setRaw(*project, ParamId::SceneBpm, sceneScope0, 0.0));
        CHECK_FALSE(project->scenes[0].bpm.has_value());

        resetBpm();
        CHECK(params::setRaw(*project, ParamId::SceneBpm, sceneScope0, -0.0));
        CHECK_FALSE(project->scenes[0].bpm.has_value());
        const auto rawBpm = params::getRaw(*project, ParamId::SceneBpm, sceneScope0);
        REQUIRE(rawBpm);
        CHECK(*rawBpm == 0.0);

        for (const double v : {nanValue, posInf, negInf})
        {
            CAPTURE(v);
            resetBpm();
            CHECK(params::setRaw(*project, ParamId::SceneBpm, sceneScope0, v));
            CHECK_FALSE(project->scenes[0].bpm.has_value());
        }

        project->scenes[0].bpm.reset();
        CHECK(params::setRaw(*project, ParamId::SceneBpm, sceneScope0, 125.5));
        REQUIRE(project->scenes[0].bpm.has_value());
        CHECK(*project->scenes[0].bpm == Catch::Approx(125.5).margin(0.0));

        resetBpm();
        CHECK(params::setRaw(*project, ParamId::SceneBpm, sceneScope0, huge));
        REQUIRE(project->scenes[0].bpm.has_value());
        CHECK(*project->scenes[0].bpm == huge);
    }

    SECTION("bool TrackMute: non-finite is false; finite follows the >= 0.5 threshold")
    {
        track.mute = true;
        CHECK(params::setRaw(*project, ParamId::TrackMute, trackScope0, nanValue));
        CHECK_FALSE(track.mute);

        track.mute = true;
        CHECK(params::setRaw(*project, ParamId::TrackMute, trackScope0, posInf));
        CHECK_FALSE(track.mute);

        track.mute = true;
        CHECK(params::setRaw(*project, ParamId::TrackMute, trackScope0, negInf));
        CHECK_FALSE(track.mute);

        track.mute = false;
        CHECK(params::setRaw(*project, ParamId::TrackMute, trackScope0, 0.5));
        CHECK(track.mute);

        track.mute = true;
        CHECK(params::setRaw(*project, ParamId::TrackMute, trackScope0, 0.4999));
        CHECK_FALSE(track.mute);

        track.mute = true;
        CHECK(params::setRaw(*project, ParamId::TrackMute, trackScope0, -huge));
        CHECK_FALSE(track.mute);

        track.mute = false;
        CHECK(params::setRaw(*project, ParamId::TrackMute, trackScope0, huge));
        CHECK(track.mute);
    }

    SECTION("enum TrackType: non-finite is 0, huge clamps to the uint8_t range, fractions round")
    {
        track.type = model::TrackType::As1;
        CHECK(params::setRaw(*project, ParamId::TrackType, trackScope0, nanValue));
        CHECK(track.type == model::TrackType::Sample);

        track.type = model::TrackType::As1;
        CHECK(params::setRaw(*project, ParamId::TrackType, trackScope0, posInf));
        CHECK(track.type == model::TrackType::Sample);

        track.type = model::TrackType::As1;
        CHECK(params::setRaw(*project, ParamId::TrackType, trackScope0, negInf));
        CHECK(track.type == model::TrackType::Sample);

        track.type = model::TrackType::Sample;
        CHECK(params::setRaw(*project, ParamId::TrackType, trackScope0, huge));
        CHECK(static_cast<std::uint8_t>(track.type) == 255);

        track.type = model::TrackType::As1;
        CHECK(params::setRaw(*project, ParamId::TrackType, trackScope0, -huge));
        CHECK(static_cast<std::uint8_t>(track.type) == 0);

        track.type = model::TrackType::Sample;
        CHECK(params::setRaw(*project, ParamId::TrackType, trackScope0, 2.4));
        CHECK(track.type == model::TrackType::Midi);

        track.type = model::TrackType::Sample;
        CHECK(params::setRaw(*project, ParamId::TrackType, trackScope0, 2.5));
        CHECK(track.type == model::TrackType::As1);

        track.type = model::TrackType::Plugin;
        CHECK(params::setRaw(*project, ParamId::TrackType, trackScope0, 254.6));
        CHECK(static_cast<std::uint8_t>(track.type) == 255);
    }

    SECTION("int TrackVolume and raw PlaybackPitch cents: non-finite 0, huge to int limits, llround")
    {
        track.volume = 50;
        CHECK(params::setRaw(*project, ParamId::TrackVolume, trackScope0, nanValue));
        CHECK(track.volume == 0);

        track.volume = 50;
        CHECK(params::setRaw(*project, ParamId::TrackVolume, trackScope0, posInf));
        CHECK(track.volume == 0);

        track.volume = 50;
        CHECK(params::setRaw(*project, ParamId::TrackVolume, trackScope0, negInf));
        CHECK(track.volume == 0);

        track.volume = 50;
        CHECK(params::setRaw(*project, ParamId::TrackVolume, trackScope0, huge));
        CHECK(track.volume == std::numeric_limits<int>::max());

        track.volume = 50;
        CHECK(params::setRaw(*project, ParamId::TrackVolume, trackScope0, -huge));
        CHECK(track.volume == std::numeric_limits<int>::min());

        track.volume = 50;
        CHECK(params::setRaw(*project, ParamId::TrackVolume, trackScope0, 2147483647.0));
        CHECK(track.volume == std::numeric_limits<int>::max());

        track.volume = 50;
        CHECK(params::setRaw(*project, ParamId::TrackVolume, trackScope0, -2147483648.0));
        CHECK(track.volume == std::numeric_limits<int>::min());

        track.volume = 0;
        CHECK(params::setRaw(*project, ParamId::TrackVolume, trackScope0, 12.5));
        CHECK(track.volume == 13);

        track.volume = 0;
        CHECK(params::setRaw(*project, ParamId::TrackVolume, trackScope0, -12.5));
        CHECK(track.volume == -13);

        // PlaybackPitch stores cents: a raw 153.4 rounds into the int field as 153.
        track.playback.pitchCents = 0;
        CHECK(params::setRaw(*project, ParamId::PlaybackPitch, trackScope0, 153.4));
        CHECK(track.playback.pitchCents == 153);

        track.playback.pitchCents = 100;
        CHECK(params::setRaw(*project, ParamId::PlaybackPitch, trackScope0, nanValue));
        CHECK(track.playback.pitchCents == 0);

        track.playback.pitchCents = 100;
        CHECK(params::setRaw(*project, ParamId::PlaybackPitch, trackScope0, huge));
        CHECK(track.playback.pitchCents == std::numeric_limits<int>::max());

        track.playback.pitchCents = 100;
        CHECK(params::setRaw(*project, ParamId::PlaybackPitch, trackScope0, -huge));
        CHECK(track.playback.pitchCents == std::numeric_limits<int>::min());

        track.playback.pitchCents = 0;
        CHECK(params::setRaw(*project, ParamId::PlaybackPitch, trackScope0, -153.6));
        CHECK(track.playback.pitchCents == -154);
    }

    SECTION("int64 PlaybackStart: exact 2^63 boundaries, huge clamping and an exact mid-range value")
    {
        track.playback.start = 123;
        CHECK(params::setRaw(*project, ParamId::PlaybackStart, trackScope0, nanValue));
        CHECK(track.playback.start == 0);

        track.playback.start = 123;
        CHECK(params::setRaw(*project, ParamId::PlaybackStart, trackScope0, posInf));
        CHECK(track.playback.start == 0);

        track.playback.start = 123;
        CHECK(params::setRaw(*project, ParamId::PlaybackStart, trackScope0, negInf));
        CHECK(track.playback.start == 0);

        track.playback.start = 123;
        CHECK(params::setRaw(*project, ParamId::PlaybackStart, trackScope0, -9223372036854775808.0));
        CHECK(track.playback.start == std::numeric_limits<std::int64_t>::min());

        track.playback.start = 123;
        CHECK(params::setRaw(*project, ParamId::PlaybackStart, trackScope0, 9223372036854774784.0));
        CHECK(track.playback.start == std::numeric_limits<std::int64_t>::max());

        track.playback.start = 123;
        CHECK(params::setRaw(*project, ParamId::PlaybackStart, trackScope0, huge));
        CHECK(track.playback.start == std::numeric_limits<std::int64_t>::max());

        track.playback.start = 123;
        CHECK(params::setRaw(*project, ParamId::PlaybackStart, trackScope0, -huge));
        CHECK(track.playback.start == std::numeric_limits<std::int64_t>::min());

        track.playback.start = 0;
        CHECK(params::setRaw(*project, ParamId::PlaybackStart, trackScope0, 1234567890123.0));
        CHECK(track.playback.start == static_cast<std::int64_t>(1234567890123LL));
    }

    SECTION("double ProjectTempo and EnvHold: non-finite raw is 0.0, raw is unclamped, set() clamps")
    {
        project->settings.tempo = 120.0;
        CHECK(params::setRaw(*project, ParamId::ProjectTempo, projectScope0, nanValue));
        CHECK(project->settings.tempo == 0.0);

        project->settings.tempo = 120.0;
        CHECK(params::setRaw(*project, ParamId::ProjectTempo, projectScope0, posInf));
        CHECK(project->settings.tempo == 0.0);

        project->settings.tempo = 120.0;
        CHECK(params::setRaw(*project, ParamId::ProjectTempo, projectScope0, negInf));
        CHECK(project->settings.tempo == 0.0);

        project->settings.tempo = 0.0;
        CHECK(params::setRaw(*project, ParamId::ProjectTempo, projectScope0, 999.75));
        CHECK(project->settings.tempo == Catch::Approx(999.75).margin(0.0));
        const auto rawTempo = params::getRaw(*project, ParamId::ProjectTempo, projectScope0);
        REQUIRE(rawTempo);
        CHECK(*rawTempo == Catch::Approx(999.75).margin(0.0));

        // set() clamps NaN to the default and the infinities to the bounds.
        project->settings.tempo = 999.0;
        CHECK(params::set(*project, ParamId::ProjectTempo, projectScope0, nanValue));
        CHECK(project->settings.tempo == Catch::Approx(120.0).margin(0.0));

        project->settings.tempo = 999.0;
        CHECK(params::set(*project, ParamId::ProjectTempo, projectScope0, posInf));
        CHECK(project->settings.tempo == Catch::Approx(300.0).margin(0.0));

        project->settings.tempo = 999.0;
        CHECK(params::set(*project, ParamId::ProjectTempo, projectScope0, negInf));
        CHECK(project->settings.tempo == Catch::Approx(40.0).margin(0.0));

        project->settings.tempo = 120.0;
        CHECK(params::set(*project, ParamId::ProjectTempo, projectScope0, 999.75));
        CHECK(project->settings.tempo == Catch::Approx(300.0).margin(0.0));

        track.ampEnv.hold = 0.5;
        CHECK(params::setRaw(*project, ParamId::EnvHold, trackScope0, nanValue));
        CHECK(track.ampEnv.hold == 0.0);

        track.ampEnv.hold = 0.5;
        CHECK(params::setRaw(*project, ParamId::EnvHold, trackScope0, posInf));
        CHECK(track.ampEnv.hold == 0.0);

        track.ampEnv.hold = 0.5;
        CHECK(params::setRaw(*project, ParamId::EnvHold, trackScope0, negInf));
        CHECK(track.ampEnv.hold == 0.0);

        track.ampEnv.hold = 0.0;
        CHECK(params::setRaw(*project, ParamId::EnvHold, trackScope0, 999.75));
        CHECK(track.ampEnv.hold == Catch::Approx(999.75).margin(0.0));

        track.ampEnv.hold = 0.0;
        CHECK(params::set(*project, ParamId::EnvHold, trackScope0, nanValue));
        CHECK(track.ampEnv.hold == Catch::Approx(1.0).margin(1e-9));

        track.ampEnv.hold = 0.0;
        CHECK(params::set(*project, ParamId::EnvHold, trackScope0, posInf));
        CHECK(track.ampEnv.hold == Catch::Approx(1.0).margin(1e-9));

        track.ampEnv.hold = 0.5;
        CHECK(params::set(*project, ParamId::EnvHold, trackScope0, negInf));
        CHECK(track.ampEnv.hold == 0.0);
    }
}

TEST_CASE("cov1.params.spec: out-of-range ids fall back to catalogue().front()", "[cov1][params]")
{
    const params::ParamSpec& front = params::catalogue().front();
    CHECK(&params::spec(ParamId::Count_) == &front);
    CHECK(&params::spec(static_cast<ParamId>(params::kParamCount + 10)) == &front);
    CHECK(&params::spec(static_cast<ParamId>(0xFFFF)) == &front);
    CHECK(params::spec(ParamId::Count_).key == front.key);
    CHECK(params::spec(static_cast<ParamId>(0xFFFF)).id == front.id);
    // In-range ids are the catalogue rows themselves, in order.
    int index = 0;
    for (const auto& entry : params::catalogue())
    {
        CHECK(&params::spec(entry.id) == &entry);
        CHECK(static_cast<int>(entry.id) == index);
        ++index;
    }
    CHECK(index == params::kParamCount);
}

TEST_CASE("cov1.params.scopes: catalogue sweep of get/set/getRaw/setRaw, overloads and lock-only rejection",
          "[cov1][params]")
{
    struct ScopeCase
    {
        const char* name;
        base::Scope scope;
    };
    const std::array<ScopeCase, 5> cases{{
        {"project", projectScope()},
        {"scene", sceneScope(1)},
        {"track", trackScope2(2, 3)},
        {"invalid scene -1", base::Scope::ofTrack(base::SceneIndex{-1}, base::TrackIndex{0})},
        {"invalid track -1", base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{-1})},
    }};

    for (const auto& entry : params::catalogue())
    {
        CAPTURE(entry.key);
        for (const auto& scopeCase : cases)
        {
            CAPTURE(scopeCase.name);
            const bool fit = fitsScope(entry, scopeCase.scope);
            {
                auto project = model::newProject();
                REQUIRE(project != nullptr);
                const auto got = params::get(*project, entry.id, scopeCase.scope);
                CHECK(got.has_value() == fit);
                if (fit)
                {
                    REQUIRE(got);
                    CHECK(std::isfinite(*got));
                }
                const auto rawGot = params::getRaw(*project, entry.id, scopeCase.scope);
                CHECK(rawGot.has_value() == fit);
                if (fit)
                {
                    REQUIRE(rawGot);
                    CHECK(std::isfinite(*rawGot));
                }
                const double candidate = got ? otherEnd(entry, *got) : entry.maxValue;
                CHECK(params::set(*project, entry.id, scopeCase.scope, candidate) == fit);
                if (fit)
                {
                    const auto back = params::get(*project, entry.id, scopeCase.scope);
                    REQUIRE(back);
                    CHECK(*back == Catch::Approx(entry.clamp(candidate)).margin(entry.integral() ? 0.0 : 1e-6));
                }
            }
            {
                auto project = model::newProject();
                REQUIRE(project != nullptr);
                const auto rawBefore = params::getRaw(*project, entry.id, scopeCase.scope);
                CHECK(rawBefore.has_value() == fit);
                const double rawCandidate = rawBefore ? otherRawEnd(entry, *rawBefore) : entry.maxValue;
                CHECK(params::setRaw(*project, entry.id, scopeCase.scope, rawCandidate) == fit);
                if (fit)
                {
                    REQUIRE(rawBefore);
                    const auto rawBack = params::getRaw(*project, entry.id, scopeCase.scope);
                    REQUIRE(rawBack);
                    CHECK(*rawBack != *rawBefore);
                }
            }
        }

        // Direct Track / Scene overloads accept only their own scope's bound parameters.
        {
            model::Track track{};
            const bool trackFit = entry.bind.bound() && entry.scope == ParamScope::Track;
            const auto got = params::get(track, entry.id);
            CHECK(got.has_value() == trackFit);
            const double candidate = got ? otherEnd(entry, *got) : entry.maxValue;
            CHECK(params::set(track, entry.id, candidate) == trackFit);
            if (trackFit)
            {
                const auto back = params::get(track, entry.id);
                REQUIRE(back);
                CHECK(*back == Catch::Approx(entry.clamp(candidate)).margin(entry.integral() ? 0.0 : 1e-6));
            }
        }
        {
            model::Scene scene{};
            const bool sceneFit = entry.bind.bound() && entry.scope == ParamScope::Scene;
            const auto got = params::get(scene, entry.id);
            CHECK(got.has_value() == sceneFit);
            const double candidate = got ? otherEnd(entry, *got) : entry.maxValue;
            CHECK(params::set(scene, entry.id, candidate) == sceneFit);
            if (sceneFit)
            {
                const auto back = params::get(scene, entry.id);
                REQUIRE(back);
                CHECK(*back == Catch::Approx(entry.clamp(candidate)).margin(entry.integral() ? 0.0 : 1e-6));
            }
        }

        // Lock-only parameters exist as step locks only: every model accessor refuses them.
        if (entry.has(params::kLockOnly))
        {
            CHECK_FALSE(entry.bind.bound());
            auto project = model::newProject();
            REQUIRE(project != nullptr);
            for (const auto& scopeCase : cases)
            {
                CAPTURE(scopeCase.name);
                CHECK_FALSE(params::get(*project, entry.id, scopeCase.scope).has_value());
                CHECK_FALSE(params::getRaw(*project, entry.id, scopeCase.scope).has_value());
                CHECK_FALSE(params::set(*project, entry.id, scopeCase.scope, entry.maxValue));
                CHECK_FALSE(params::setRaw(*project, entry.id, scopeCase.scope, entry.maxValue));
            }
            model::Track track{};
            model::Scene scene{};
            CHECK_FALSE(params::get(track, entry.id).has_value());
            CHECK_FALSE(params::set(track, entry.id, entry.maxValue));
            CHECK_FALSE(params::get(scene, entry.id).has_value());
            CHECK_FALSE(params::set(scene, entry.id, entry.maxValue));
        }
    }
}

TEST_CASE("cov1.params.find: key, lock-slot and MIDI-CC lookups across the whole catalogue", "[cov1][params]")
{
    CHECK(params::find("") == nullptr);
    CHECK(params::find("track.volum") == nullptr);
    CHECK(params::find("track.volumeX") == nullptr);
    CHECK(params::find("TRACK.VOLUME") == nullptr);

    for (const auto& entry : params::catalogue())
    {
        CAPTURE(entry.key);
        CHECK(params::find(entry.key) == &entry);

        // An embedded NUL makes it a different (unknown) key.
        std::string embedded(entry.key);
        embedded.push_back('\0');
        embedded.append("tail");
        CHECK(params::find(std::string_view(embedded.data(), embedded.size())) == nullptr);

        // Case mismatch is a miss.
        std::string upper;
        upper.reserve(entry.key.size());
        for (const char ch : entry.key)
        {
            char mapped = ch;
            if (ch >= 'a' && ch <= 'z')
                mapped = static_cast<char>(ch - 'a' + 'A');
            upper.push_back(mapped);
        }
        if (upper != entry.key)
            CHECK(params::find(upper) == nullptr);

        // A one-character truncation is a miss unless it happens to be another key.
        const std::string_view truncated = entry.key.substr(0, entry.key.size() - 1);
        bool truncatedIsKey = false;
        for (const auto& other : params::catalogue())
            truncatedIsKey = truncatedIsKey || other.key == truncated;
        if (! truncatedIsKey)
            CHECK(params::find(truncated) == nullptr);

        if (entry.lockSlot)
            CHECK(params::forLock(*entry.lockSlot) == &entry);
    }

    for (int slot = 0; slot < model::kLockSlotCount; ++slot)
    {
        const auto lockSlot = static_cast<model::LockSlot>(slot);
        const params::ParamSpec* found = params::forLock(lockSlot);
        REQUIRE(found != nullptr);
        REQUIRE(found->lockSlot.has_value());
        CHECK(*found->lockSlot == lockSlot);
        CHECK(found->has(params::kLockable));
    }
    CHECK(params::forLock(model::LockSlot::Count_) == nullptr);
    CHECK(params::forLock(static_cast<model::LockSlot>(255)) == nullptr);

    for (int cc = -2; cc <= 129; ++cc)
    {
        CAPTURE(cc);
        const params::ParamSpec* expected = nullptr;
        if (cc >= 0 && cc < 128)
        {
            for (const auto& entry : params::catalogue())
                if (entry.midiCc == cc)
                    expected = &entry;
        }
        CHECK(params::forMidiCc(cc) == expected);
    }
    CHECK(params::forMidiCc(std::numeric_limits<int>::min()) == nullptr);
    CHECK(params::forMidiCc(std::numeric_limits<int>::max()) == nullptr);
}

TEST_CASE("cov1.params.mapping: normalised, step and MIDI bounds and monotonicity across the catalogue",
          "[cov1][params]")
{
    const double nanValue = std::numeric_limits<double>::quiet_NaN();
    const double posInf = std::numeric_limits<double>::infinity();
    const double negInf = -posInf;

    for (const auto& entry : params::catalogue())
    {
        CAPTURE(entry.key);
        const std::array<double, 6> probes{entry.minValue, entry.defaultValue, entry.maxValue, nanValue, posInf,
                                           negInf};

        for (const double v : probes)
        {
            CAPTURE(v);
            const double clamped = entry.clamp(v);
            CHECK(clamped >= entry.minValue);
            CHECK(clamped <= entry.maxValue);
            const double normalised = entry.normalised(v);
            CHECK(normalised >= 0.0);
            CHECK(normalised <= 1.0);
            const int midi = entry.toMidi(v);
            CHECK(midi >= 0);
            CHECK(midi <= 127);
            // Encoder steps stay clamped (and are a fixed point of clamp) for either detent kind.
            for (const bool fine : {false, true})
            {
                for (const int detents : {-1000, -1, 0, 1, 1000})
                {
                    const double stepped = entry.step(v, detents, fine);
                    CHECK(stepped >= entry.minValue);
                    CHECK(stepped <= entry.maxValue);
                    CHECK(stepped == entry.clamp(stepped));
                }
            }
            CHECK(entry.step(v, 0, false) == Catch::Approx(clamped).margin(0.0));
        }

        CHECK(entry.normalised(entry.minValue) == Catch::Approx(0.0).margin(0.0));
        CHECK(entry.normalised(entry.maxValue) == Catch::Approx(1.0).margin(0.0));
        CHECK(entry.normalised(negInf) == Catch::Approx(0.0).margin(0.0));
        CHECK(entry.normalised(posInf) == Catch::Approx(1.0).margin(0.0));
        CHECK(entry.normalised(nanValue) == Catch::Approx(entry.normalised(entry.defaultValue)).margin(0.0));

        for (const double n : {-1000.0, -1.0, 0.0, 0.25, 0.5, 1.0, 2.0, nanValue, negInf, posInf})
        {
            CAPTURE(n);
            const double mapped = entry.fromNormalised(n);
            CHECK(mapped >= entry.minValue);
            CHECK(mapped <= entry.maxValue);
        }
        CHECK(entry.fromNormalised(0.0) == Catch::Approx(entry.clamp(entry.minValue)).margin(0.0));
        CHECK(entry.fromNormalised(1.0) == Catch::Approx(entry.clamp(entry.maxValue)).margin(0.0));
        CHECK(entry.fromNormalised(-1.0) == Catch::Approx(entry.clamp(entry.minValue)).margin(0.0));
        CHECK(entry.fromNormalised(2.0) == Catch::Approx(entry.clamp(entry.maxValue)).margin(0.0));
        CHECK(entry.fromNormalised(negInf) == Catch::Approx(entry.clamp(entry.minValue)).margin(0.0));
        CHECK(entry.fromNormalised(posInf) == Catch::Approx(entry.clamp(entry.maxValue)).margin(0.0));

        // MIDI: out-of-range CCs clamp to the ends, the mapping is non-decreasing, bipolar centre 64 -> 0.
        CHECK(entry.fromMidi(-1000) == Catch::Approx(entry.fromMidi(0)).margin(0.0));
        CHECK(entry.fromMidi(1000) == Catch::Approx(entry.fromMidi(127)).margin(0.0));
        double previous = entry.fromMidi(0);
        CHECK(previous >= entry.minValue);
        CHECK(previous <= entry.maxValue);
        for (int cc = 1; cc < 128; ++cc)
        {
            const double current = entry.fromMidi(cc);
            CHECK(current >= previous);
            CHECK(current >= entry.minValue);
            CHECK(current <= entry.maxValue);
            previous = current;
        }
        if (entry.has(params::kBipolar) && entry.minValue < 0.0 && entry.maxValue > 0.0)
        {
            CHECK(entry.fromMidi(64) == Catch::Approx(0.0).margin(0.0));
            CHECK(entry.toMidi(0.0) == 64);
        }
        CHECK(entry.toMidi(entry.minValue) == 0);
        CHECK(entry.toMidi(entry.maxValue) == 127);
        CHECK(entry.toMidi(negInf) == 0);
        CHECK(entry.toMidi(posInf) == 127);

        int previousMidi = -1;
        for (int k = 0; k <= 8; ++k)
        {
            const double v = entry.minValue + (entry.maxValue - entry.minValue) * static_cast<double>(k) / 8.0;
            const int midi = entry.toMidi(v);
            CHECK(midi >= previousMidi);
            previousMidi = midi;
        }
    }
}

TEST_CASE("cov1.params.format-sweep: every parameter at min/default/max/NaN/+-Inf, units and labels", "[cov1][params]")
{
    const double nanValue = std::numeric_limits<double>::quiet_NaN();
    const double posInf = std::numeric_limits<double>::infinity();
    const double negInf = -posInf;

    for (const auto& entry : params::catalogue())
    {
        CAPTURE(entry.key);
        const std::array<double, 6> probes{entry.minValue, entry.defaultValue, entry.maxValue, nanValue, posInf,
                                           negInf};
        for (const double v : probes)
        {
            CAPTURE(v);
            char full[128]{};
            const int fullLen = entry.format(v, full, static_cast<int>(sizeof(full)));
            CHECK(fullLen >= 0);
            REQUIRE(fullLen < static_cast<int>(sizeof(full)));
            CHECK(fullLen == static_cast<int>(std::strlen(full)));
            CHECK(entry.format(v, nullptr, 0) == fullLen);
            CHECK(entry.format(v, nullptr, 16) == fullLen);
            const std::string text(full, static_cast<std::size_t>(fullLen));

            // The mapping the format applies: NaN is the default, the infinities clamp to the bounds.
            if (std::isnan(v))
                CHECK(text == formattedText(entry, entry.defaultValue));
            else if (v == posInf)
                CHECK(text == formattedText(entry, entry.maxValue));
            else if (v == negInf)
                CHECK(text == formattedText(entry, entry.minValue));

            // A 4-byte buffer truncates to at most 3 visible chars, NUL-terminates at copied, and leaves trailing
            // bytes untouched.
            char tiny[8];
            for (char& c : tiny)
                c = 'X';
            CHECK(entry.format(v, tiny, 4) == fullLen);
            const std::size_t expectedLen = std::min<std::size_t>(text.size(), 3);
            CHECK(tiny[expectedLen] == '\0');
            CHECK(std::string(tiny) == text.substr(0, 3));
            for (std::size_t i = expectedLen + 1; i < 8; ++i)
                CHECK(tiny[i] == 'X');

            const double clamped = entry.clamp(v);
            const bool special = entry.specialValue.has_value() && clamped == *entry.specialValue;
            if (special)
            {
                CHECK(text == std::string(entry.specialLabel));
            }
            else if (! entry.unit.empty())
            {
                if (entry.unit == "%")
                {
                    REQUIRE(text.size() >= 2);
                    CHECK(text.back() == '%');
                    CHECK(text[text.size() - 2] != ' ');
                }
                else
                {
                    std::string suffix = " ";
                    suffix.append(entry.unit);
                    CHECK(text.ends_with(suffix));
                    CHECK(text.find("  ") == std::string::npos);
                }
            }
        }

        // Every Enum/Bool value formats to its label (a special label, if any, wins).
        if (entry.type == params::ParamType::Enum || entry.type == params::ParamType::Bool)
        {
            CHECK(static_cast<int>(entry.enumLabels.size()) == entry.enumCount());
            for (int i = 0; i < entry.enumCount(); ++i)
            {
                CAPTURE(i);
                const double v = entry.minValue + static_cast<double>(i);
                std::string_view expected = entry.enumLabels[static_cast<std::size_t>(i)];
                if (entry.specialValue.has_value() && entry.clamp(v) == *entry.specialValue)
                    expected = entry.specialLabel;
                CHECK(formattedText(entry, v) == expected);
            }
        }
    }

    // The catalogue's percent unit has no space; "st" and the other units carry exactly one.
    CHECK(formattedText(params::spec(ParamId::ProjectSwing), 54.0) == "54%");
    CHECK(formattedText(params::spec(ParamId::PlaybackPitch), 1.5) == "+1.5 st");
    CHECK(formattedText(params::spec(ParamId::MidiLength), 0.25) == "0.25 STEP");
    CHECK(formattedText(params::spec(ParamId::RibbonPitchTop), 200.0) == "+200 ct");
}
