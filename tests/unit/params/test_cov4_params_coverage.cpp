// PR-COV-4 Pass 2 QA: params/ full-catalogue, ParamSpec, Ids and Formatters coverage.
#include "base/Types.h"
#include "model/Project.h"
#include "params/Formatters.h"
#include "params/Ids.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <string>
#include <string_view>

namespace
{
using params::ParamId;
using params::ParamScope;
using params::ParamSpec;
using params::ParamType;

base::Scope scopeFor(const ParamSpec& s)
{
    switch (s.scope)
    {
    case ParamScope::Project:
        return base::Scope::project();
    case ParamScope::Scene:
        return base::Scope::ofScene(base::SceneIndex{0});
    case ParamScope::Track:
        return base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{0});
    }
    return base::Scope::project();
}

base::Scope wrongScopeFor(const ParamSpec& s)
{
    switch (s.scope)
    {
    case ParamScope::Project:
        return base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{0});
    case ParamScope::Scene:
        return base::Scope::project();
    case ParamScope::Track:
        return base::Scope::project();
    }
    return base::Scope::project();
}

const ParamSpec& mustFind(std::string_view key)
{
    const auto* s = params::find(key);
    REQUIRE(s != nullptr);
    return *s;
}

bool approx(double a, double b, double eps = 1e-9)
{
    return std::fabs(a - b) <= eps;
}
} // namespace

TEST_CASE("cov4 params: full catalogue sweep and lookups", "[cov4][params]")
{
    const auto cat = params::catalogue();
    CHECK(params::kParamCount == 197);
    CHECK(static_cast<int>(cat.size()) == params::kParamCount);

    CHECK(params::forMidiCc(-1) == nullptr);
    CHECK(params::forMidiCc(128) == nullptr);
    CHECK(params::forLock(model::LockSlot::Count_) == nullptr);

    std::array<bool, model::kLockSlotCount> lockSeen{};
    const auto nanValue = std::numeric_limits<double>::quiet_NaN();
    const auto posInf = std::numeric_limits<double>::infinity();
    const auto negInf = -posInf;

    for (int i = 0; i < params::kParamCount; ++i)
    {
        const auto id = static_cast<ParamId>(i);
        const auto& s = params::spec(id);
        CAPTURE(s.key);
        CHECK(static_cast<int>(s.id) == i);

        const auto* byKey = params::find(s.key);
        REQUIRE(byKey != nullptr);
        CHECK(byKey == &s);
        CHECK(&cat[static_cast<std::size_t>(i)] == &s);

        if (s.lockSlot.has_value())
        {
            const auto* byLock = params::forLock(*s.lockSlot);
            REQUIRE(byLock != nullptr);
            CHECK(byLock == &s);
            lockSeen[static_cast<std::size_t>(*s.lockSlot)] = true;
        }
        if (s.midiCc >= 0)
        {
            const auto* byCc = params::forMidiCc(s.midiCc);
            REQUIRE(byCc != nullptr);
            CHECK(byCc == &s);
        }

        const double clampedMin = s.clamp(s.minValue);
        const double clampedMax = s.clamp(s.maxValue);
        CHECK(clampedMin >= s.minValue - 1e-9);
        CHECK(clampedMax <= s.maxValue + 1e-9);
        CHECK(approx(s.clamp(nanValue), s.defaultValue));
        CHECK(approx(s.clamp(negInf), clampedMin));
        CHECK(approx(s.clamp(posInf), clampedMax));

        const double mid = s.minValue + (s.maxValue - s.minValue) * 0.5;
        const double clampedMid = s.clamp(mid);
        CHECK(clampedMid >= s.minValue - 1e-9);
        CHECK(clampedMid <= s.maxValue + 1e-9);

        const double nMin = s.normalised(s.minValue);
        const double nMax = s.normalised(s.maxValue);
        const double nMid = s.normalised(mid);
        CHECK(nMin >= -1e-9);
        CHECK(nMin <= 1.0 + 1e-9);
        CHECK(nMax >= -1e-9);
        CHECK(nMax <= 1.0 + 1e-9);
        CHECK(nMid >= -1e-9);
        CHECK(nMid <= 1.0 + 1e-9);
        CHECK(approx(s.fromNormalised(0.0), clampedMin, 1e-6));
        CHECK(approx(s.fromNormalised(1.0), clampedMax, 1e-6));
        CHECK(s.fromNormalised(-1.0) >= s.minValue - 1e-9);
        CHECK(s.fromNormalised(2.0) <= s.maxValue + 1e-9);

        const double steppedUp = s.step(s.minValue, 1, false);
        const double steppedDown = s.step(s.maxValue, -1, false);
        CHECK(steppedUp >= s.minValue - 1e-9);
        CHECK(steppedUp <= s.maxValue + 1e-9);
        CHECK(steppedDown >= s.minValue - 1e-9);
        CHECK(steppedDown <= s.maxValue + 1e-9);
        const double fineUp = s.step(s.minValue, 1, true);
        CHECK(fineUp >= s.minValue - 1e-9);
        CHECK(fineUp <= s.maxValue + 1e-9);

        CHECK(s.toMidi(s.minValue) == 0);
        CHECK(s.toMidi(s.maxValue) == 127);
        const int midiDef = s.toMidi(s.defaultValue);
        CHECK(midiDef >= 0);
        CHECK(midiDef <= 127);
        CHECK(s.toMidi(nanValue) >= 0);
        CHECK(s.toMidi(posInf) == 127);
        CHECK(s.toMidi(negInf) == 0);
        CHECK(s.fromMidi(0) >= s.minValue - 1e-9);
        CHECK(s.fromMidi(64) >= s.minValue - 1e-9);
        CHECK(s.fromMidi(64) <= s.maxValue + 1e-9);
        CHECK(s.fromMidi(127) <= s.maxValue + 1e-9);
        CHECK(approx(s.fromMidi(-10), s.fromMidi(0)));
        CHECK(approx(s.fromMidi(999), s.fromMidi(127)));

        char buf[128]{};
        const int nMinFmt = s.format(s.minValue, buf, static_cast<int>(sizeof(buf)));
        CHECK(nMinFmt >= 0);
        CHECK(std::strlen(buf) == static_cast<std::size_t>(nMinFmt));
        CHECK(s.format(s.defaultValue, buf, static_cast<int>(sizeof(buf))) >= 0);
        CHECK(s.format(s.maxValue, buf, static_cast<int>(sizeof(buf))) >= 0);
        CHECK(s.format(mid, buf, static_cast<int>(sizeof(buf))) >= 0);
        CHECK(s.format(nanValue, buf, static_cast<int>(sizeof(buf))) >= 0);
        CHECK(s.format(posInf, buf, static_cast<int>(sizeof(buf))) >= 0);
        CHECK(s.format(negInf, buf, static_cast<int>(sizeof(buf))) >= 0);
        CHECK(s.format(s.minValue - 1000.0, buf, static_cast<int>(sizeof(buf))) >= 0);
        CHECK(s.format(s.maxValue + 1000.0, buf, static_cast<int>(sizeof(buf))) >= 0);
        CHECK(s.format(s.defaultValue, buf, 0) >= 0);
        CHECK(s.format(s.defaultValue, buf, 1) >= 0);
        char tiny[2] = {'X', 'X'};
        CHECK(s.format(s.defaultValue, tiny, 2) >= 0);
        CHECK(tiny[1] == '\0');
        CHECK(s.format(s.defaultValue, nullptr, 0) >= 0);

        auto project = model::newProject();
        REQUIRE(project != nullptr);
        const auto scope = scopeFor(s);
        const auto wrong = wrongScopeFor(s);
        auto& scene = project->scenes[0];
        auto& track = scene.tracks[0];

        if (! s.bind.bound())
        {
            CHECK(s.has(params::kLockOnly));
            CHECK_FALSE(params::get(*project, id, scope).has_value());
            CHECK_FALSE(params::set(*project, id, scope, s.defaultValue));
            CHECK_FALSE(params::getRaw(*project, id, scope).has_value());
            CHECK_FALSE(params::setRaw(*project, id, scope, 0.0));
            CHECK_FALSE(params::get(track, id).has_value());
            CHECK_FALSE(params::set(track, id, s.defaultValue));
            CHECK_FALSE(params::get(scene, id).has_value());
            CHECK_FALSE(params::set(scene, id, s.defaultValue));
            continue;
        }

        if (s.scope != ParamScope::Project)
        {
            CHECK_FALSE(params::get(*project, id, wrong).has_value());
            CHECK_FALSE(params::set(*project, id, wrong, s.defaultValue));
            CHECK_FALSE(params::getRaw(*project, id, wrong).has_value());
            CHECK_FALSE(params::setRaw(*project, id, wrong, 0.0));
        }

        if (s.scope == ParamScope::Track)
        {
            CHECK_FALSE(params::get(scene, id).has_value());
            CHECK_FALSE(params::set(scene, id, s.defaultValue));
            const auto v = params::get(track, id);
            REQUIRE(v.has_value());
            const double directTarget = approx(*v, clampedMax) ? clampedMin : clampedMax;
            CHECK(params::set(track, id, directTarget));
            CHECK_FALSE(params::set(track, id, directTarget));
            const auto after = params::get(track, id);
            REQUIRE(after.has_value());
            CHECK(approx(*after, directTarget, s.integral() ? 0.0 : 1e-6));
        }
        else if (s.scope == ParamScope::Scene)
        {
            CHECK_FALSE(params::get(track, id).has_value());
            CHECK_FALSE(params::set(track, id, s.defaultValue));
            const auto v = params::get(scene, id);
            REQUIRE(v.has_value());
            const double directTarget = approx(*v, clampedMax) ? clampedMin : clampedMax;
            CHECK(params::set(scene, id, directTarget));
            CHECK_FALSE(params::set(scene, id, directTarget));
            const auto after = params::get(scene, id);
            REQUIRE(after.has_value());
            CHECK(approx(*after, directTarget, s.integral() ? 0.0 : 1e-6));
        }
        else
        {
            CHECK_FALSE(params::get(track, id).has_value());
            CHECK_FALSE(params::set(track, id, s.defaultValue));
            CHECK_FALSE(params::get(scene, id).has_value());
            CHECK_FALSE(params::set(scene, id, s.defaultValue));
        }

        auto p2 = model::newProject();
        REQUIRE(p2 != nullptr);
        const auto before = params::get(*p2, id, scope);
        REQUIRE(before.has_value());
        const auto rawBefore = params::getRaw(*p2, id, scope);
        REQUIRE(rawBefore.has_value());

        CHECK_FALSE(params::set(*p2, id, scope, *before));
        CHECK_FALSE(params::setRaw(*p2, id, scope, *rawBefore));

        const double target = approx(*before, clampedMax) ? clampedMin : clampedMax;
        CHECK(params::set(*p2, id, scope, target));
        const auto after = params::get(*p2, id, scope);
        REQUIRE(after.has_value());
        CHECK(approx(*after, target, s.integral() ? 0.0 : 1e-6));

        CHECK(params::setRaw(*p2, id, scope, *rawBefore));
        const auto rawRestored = params::getRaw(*p2, id, scope);
        REQUIRE(rawRestored.has_value());
        CHECK(approx(*rawRestored, *rawBefore, 1e-9));
    }

    for (std::size_t i = 0; i < lockSeen.size(); ++i)
    {
        CHECK(lockSeen[i]);
        const auto* p = params::forLock(static_cast<model::LockSlot>(i));
        REQUIRE(p != nullptr);
        CHECK(p->lockSlot.has_value());
    }

    CHECK(params::find("") == nullptr);
    CHECK(params::find("not.a.real.param.key") == nullptr);
    CHECK(params::find("TRACK.VOLUME") == nullptr);
    CHECK(&params::spec(ParamId::Count_) == &cat.front());
}

TEST_CASE("cov4 params: explicit bipolar/enum/note/special/unit/boundary cases", "[cov4][params]")
{
    const auto& pan = mustFind("track.pan");
    CHECK(pan.has(params::kBipolar));
    CHECK(pan.minValue < 0.0);
    CHECK(pan.maxValue > 0.0);
    CHECK(pan.toMidi(0.0) == 64);
    CHECK(pan.toMidi(pan.minValue) == 0);
    CHECK(pan.toMidi(pan.maxValue) == 127);
    CHECK(approx(pan.fromMidi(64), 0.0, 1e-6));
    CHECK(pan.fromMidi(0) == Catch::Approx(pan.minValue));
    CHECK(pan.fromMidi(127) == Catch::Approx(pan.maxValue));

    const auto& pitch = mustFind("playback.pitch");
    CHECK(pitch.has(params::kBipolar));
    CHECK(pitch.toMidi(0.0) == 64);
    CHECK(pitch.fromMidi(64) == Catch::Approx(0.0));

    const auto& scaleWindow = mustFind("scale.window");
    CHECK(scaleWindow.has(params::kBipolar));
    CHECK(scaleWindow.toMidi(0.0) == 64);
    CHECK(scaleWindow.fromMidi(64) == Catch::Approx(0.0));
    CHECK(scaleWindow.fromMidi(0) == Catch::Approx(-24.0));
    CHECK(scaleWindow.fromMidi(127) == Catch::Approx(12.0));

    const auto& bend = mustFind("midi.pitchBend");
    CHECK(bend.has(params::kBipolar));
    CHECK(bend.toMidi(0.0) == 64);
    CHECK(bend.fromMidi(64) == Catch::Approx(0.0));
    CHECK(bend.fromMidi(0) == Catch::Approx(-8192.0));
    CHECK(bend.fromMidi(127) == Catch::Approx(8191.0));

    const auto& ribbonTop = mustFind("ribbon.pitchTop");
    const auto& ribbonBottom = mustFind("ribbon.pitchBottom");
    CHECK(ribbonTop.has(params::kBipolar));
    CHECK(ribbonBottom.has(params::kBipolar));
    CHECK(ribbonTop.fromMidi(0) == Catch::Approx(ribbonTop.minValue));
    CHECK(ribbonTop.fromMidi(127) == Catch::Approx(ribbonTop.maxValue));
    CHECK(ribbonBottom.fromMidi(0) == Catch::Approx(ribbonBottom.minValue));
    CHECK(ribbonBottom.fromMidi(127) == Catch::Approx(ribbonBottom.maxValue));

    const auto& trackType = mustFind("track.type");
    CHECK(trackType.type == ParamType::Enum);
    REQUIRE(! trackType.enumLabels.empty());
    {
        char buf[64]{};
        trackType.format(trackType.minValue, buf, static_cast<int>(sizeof(buf)));
        CHECK(std::string_view(buf) == trackType.enumLabels[0]);
        trackType.format(trackType.maxValue + 99.0, buf, static_cast<int>(sizeof(buf)));
        CHECK(std::string_view(buf) == trackType.enumLabels[static_cast<std::size_t>(trackType.enumCount() - 1)]);
    }

    // Enum with empty enumLabels falls back to integer formatting.
    {
        ParamSpec bareEnum{};
        bareEnum.type = ParamType::Enum;
        bareEnum.minValue = 0.0;
        bareEnum.maxValue = 3.0;
        char buf[32]{};
        bareEnum.format(2.0, buf, static_cast<int>(sizeof(buf)));
        CHECK(std::string_view(buf) == "2");
    }

    bool sawPercent = false;
    bool sawSt = false;
    bool sawCt = false;
    bool sawStep = false;
    bool sawSpecial = false;
    bool sawBool = false;
    bool sawNote = false;
    for (const auto& s : params::catalogue())
    {
        char buf[64]{};
        if (s.type == ParamType::Bool)
        {
            sawBool = true;
            s.format(0.0, buf, static_cast<int>(sizeof(buf)));
            CHECK(std::string_view(buf) == "OFF");
            s.format(1.0, buf, static_cast<int>(sizeof(buf)));
            CHECK(std::string_view(buf) == "ON");
        }
        if (s.type == ParamType::Note)
        {
            sawNote = true;
            s.format(60.0, buf, static_cast<int>(sizeof(buf)));
            CHECK(std::string_view(buf) == "C5");
            s.format(0.0, buf, static_cast<int>(sizeof(buf)));
            CHECK(std::string_view(buf) == "C0");
            s.format(119.0, buf, static_cast<int>(sizeof(buf)));
            CHECK(std::string_view(buf) == "B9");
        }
        if (s.unit == "%")
        {
            sawPercent = true;
            s.format(54.0, buf, static_cast<int>(sizeof(buf)));
            CHECK(std::string_view(buf) == "54%");
        }
        if (s.unit == "st")
        {
            sawSt = true;
            s.format(1.5, buf, static_cast<int>(sizeof(buf)));
            CHECK(std::string_view(buf) == "+1.5 st");
        }
        if (s.unit == "ct")
        {
            sawCt = true;
            s.format(200.0, buf, static_cast<int>(sizeof(buf)));
            CHECK(std::string_view(buf) == "+200 ct");
        }
        if (s.unit == "STEP")
        {
            sawStep = true;
            s.format(0.25, buf, static_cast<int>(sizeof(buf)));
            CHECK(std::string_view(buf) == "0.25 STEP");
        }
        if (s.specialValue.has_value())
        {
            sawSpecial = true;
            s.format(*s.specialValue, buf, static_cast<int>(sizeof(buf)));
            CHECK(std::string_view(buf) == s.specialLabel);
            if (! approx(s.defaultValue, *s.specialValue))
            {
                s.format(s.defaultValue, buf, static_cast<int>(sizeof(buf)));
                CHECK(std::string_view(buf) != s.specialLabel);
            }
        }
    }
    CHECK(sawBool);
    CHECK(sawNote);
    CHECK(sawPercent);
    CHECK(sawSt);
    CHECK(sawCt);
    CHECK(sawStep);
    CHECK(sawSpecial);

    auto project = model::newProject();
    REQUIRE(project != nullptr);
    const auto sceneScope = base::Scope::ofScene(base::SceneIndex{0});
    const auto trackScope = base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{0});
    const auto nanValue = std::numeric_limits<double>::quiet_NaN();
    const auto posInf = std::numeric_limits<double>::infinity();
    const auto negInf = -posInf;

    // Optional SceneBpm
    const auto& sceneBpm = mustFind("scene.bpm");
    CHECK(params::set(*project, sceneBpm.id, sceneScope, 120.0));
    REQUIRE(project->scenes[0].bpm.has_value());
    CHECK(*project->scenes[0].bpm == Catch::Approx(120.0));
    CHECK(params::set(*project, sceneBpm.id, sceneScope, 0.0));
    CHECK_FALSE(project->scenes[0].bpm.has_value());
    CHECK(params::set(*project, sceneBpm.id, sceneScope, 120.0));
    CHECK(params::set(*project, sceneBpm.id, sceneScope, nanValue)); // clamps to default 0 -> clears optional
    CHECK_FALSE(project->scenes[0].bpm.has_value());
    CHECK(params::setRaw(*project, sceneBpm.id, sceneScope, 120.0));
    CHECK(params::setRaw(*project, sceneBpm.id, sceneScope, posInf));
    CHECK_FALSE(project->scenes[0].bpm.has_value());
    CHECK(params::setRaw(*project, sceneBpm.id, sceneScope, 120.0));
    CHECK(params::setRaw(*project, sceneBpm.id, sceneScope, negInf));
    CHECK_FALSE(project->scenes[0].bpm.has_value());

    // Bool boundaries
    CHECK(params::set(*project, ParamId::TrackMute, trackScope, 1.0));
    CHECK(project->scenes[0].tracks[0].mute);
    CHECK(params::setRaw(*project, ParamId::TrackMute, trackScope, nanValue));
    CHECK_FALSE(project->scenes[0].tracks[0].mute);

    // Enum: set() clamps NaN to defaultValue (4 for PatternQuantize); setRaw() maps NaN to 0.
    const auto& q = mustFind("project.patternQuantize");
    CHECK(params::set(*project, q.id, base::Scope::project(), 1.0));
    CHECK(params::set(*project, q.id, base::Scope::project(), nanValue));
    auto qv = params::get(*project, q.id, base::Scope::project());
    REQUIRE(qv.has_value());
    CHECK(*qv == Catch::Approx(q.defaultValue));
    CHECK(params::setRaw(*project, q.id, base::Scope::project(), nanValue));
    qv = params::get(*project, q.id, base::Scope::project());
    REQUIRE(qv.has_value());
    CHECK(*qv == Catch::Approx(0.0));

    // Signed int boundaries
    CHECK(params::setRaw(*project, ParamId::TrackVolume, trackScope,
                         static_cast<double>(std::numeric_limits<int>::max())));
    CHECK(project->scenes[0].tracks[0].volume == std::numeric_limits<int>::max());
    CHECK(params::setRaw(*project, ParamId::TrackVolume, trackScope,
                         static_cast<double>(std::numeric_limits<int>::min())));
    CHECK(project->scenes[0].tracks[0].volume == std::numeric_limits<int>::min());
    CHECK(params::setRaw(*project, ParamId::TrackVolume, trackScope, nanValue));
    CHECK(project->scenes[0].tracks[0].volume == 0);

    // Signed int64_t boundaries on PlaybackStart
    CHECK(params::setRaw(*project, ParamId::PlaybackStart, trackScope, 9223372036854774784.0));
    CHECK(project->scenes[0].tracks[0].playback.start == std::numeric_limits<std::int64_t>::max());
    CHECK(params::setRaw(*project, ParamId::PlaybackStart, trackScope, -9223372036854775808.0));
    CHECK(project->scenes[0].tracks[0].playback.start == std::numeric_limits<std::int64_t>::min());
    CHECK(params::setRaw(*project, ParamId::PlaybackStart, trackScope, posInf));
    CHECK(project->scenes[0].tracks[0].playback.start == 0);

    // Double boundaries on ProjectTempo (reset before each call so setRaw observes a real change to 0.0)
    project->settings.tempo = 120.0;
    CHECK(params::setRaw(*project, ParamId::ProjectTempo, base::Scope::project(), nanValue));
    CHECK(project->settings.tempo == Catch::Approx(0.0).margin(0.0));
    project->settings.tempo = 120.0;
    CHECK(params::setRaw(*project, ParamId::ProjectTempo, base::Scope::project(), posInf));
    CHECK(project->settings.tempo == Catch::Approx(0.0).margin(0.0));
    project->settings.tempo = 120.0;
    CHECK(params::setRaw(*project, ParamId::ProjectTempo, base::Scope::project(), negInf));
    CHECK(project->settings.tempo == Catch::Approx(0.0).margin(0.0));
}

TEST_CASE("cov4 params: Ids round-trips and labels", "[cov4][params][ids]")
{
    for (std::size_t i = 0; i < params::kSettingCount; ++i)
    {
        const auto id = static_cast<params::SettingId>(i);
        const auto key = params::toString(id);
        CHECK_FALSE(key.empty());
        const auto round = params::settingIdFromString(key);
        REQUIRE(round.has_value());
        CHECK(*round == id);
        CHECK(params::fromString<params::SettingId>(key).has_value());
        CHECK_FALSE(params::settingLabel(id).empty());
    }
    for (std::size_t i = 0; i < params::kRouteCount; ++i)
    {
        const auto id = static_cast<params::RouteId>(i);
        const auto key = params::toString(id);
        CHECK_FALSE(key.empty());
        const auto round = params::routeIdFromString(key);
        REQUIRE(round.has_value());
        CHECK(*round == id);
        CHECK(params::fromString<params::RouteId>(key).has_value());
        CHECK(params::routeName(id) == key);
    }
    for (std::size_t i = 0; i < params::kMeterBusCount; ++i)
    {
        const auto id = static_cast<params::MeterBusId>(i);
        const auto key = params::toString(id);
        CHECK_FALSE(key.empty());
        const auto round = params::meterBusIdFromString(key);
        REQUIRE(round.has_value());
        CHECK(*round == id);
        CHECK(params::fromString<params::MeterBusId>(key).has_value());
    }

    const auto theme = params::settingIdFromString("theme");
    REQUIRE(theme.has_value());
    CHECK(*theme == params::SettingId::UiTheme);

    CHECK_FALSE(params::settingIdFromString("not.a.setting").has_value());
    CHECK_FALSE(params::routeIdFromString("not.a.route").has_value());
    CHECK_FALSE(params::meterBusIdFromString("not.a.bus").has_value());
    CHECK_FALSE(params::fromString<params::SettingId>("").has_value());
    CHECK_FALSE(params::fromString<params::RouteId>("").has_value());
    CHECK_FALSE(params::fromString<params::MeterBusId>("").has_value());

    CHECK(params::toString(static_cast<params::SettingId>(params::kSettingCount)).empty());
    CHECK(params::toString(static_cast<params::RouteId>(params::kRouteCount)).empty());
    CHECK(params::toString(static_cast<params::MeterBusId>(params::kMeterBusCount)).empty());
    CHECK(params::settingLabel(static_cast<params::SettingId>(params::kSettingCount)).empty());
}

TEST_CASE("cov4 params: Formatters", "[cov4][params][formatters]")
{
    static constexpr std::string_view kLabels[] = {"ZERO", "ONE", "TWO"};
    static constexpr params::EnumLabels kEnum{kLabels, 3};

    char buf[32]{};
    CHECK(params::formatLabel(&kEnum, 0.0f, buf, static_cast<int>(sizeof(buf))) == 4);
    CHECK(std::string_view(buf) == "ZERO");
    CHECK(params::formatLabel(&kEnum, 2.0f, buf, static_cast<int>(sizeof(buf))) == 3);
    CHECK(std::string_view(buf) == "TWO");

    CHECK(params::formatLabel(&kEnum, 5.0f, buf, static_cast<int>(sizeof(buf))) == 1);
    CHECK(std::string_view(buf) == "5");
    CHECK(params::formatLabel(&kEnum, -1.0f, buf, static_cast<int>(sizeof(buf))) == 2);
    CHECK(std::string_view(buf) == "-1");

    CHECK(params::formatLabel(&kEnum, 1.0f, buf, 0) == 3);
    CHECK(params::formatLabel(&kEnum, 1.0f, nullptr, 0) == 3);
    CHECK(params::formatLabel(&kEnum, 1.0f, nullptr, -5) == 3);

    char truncBuf[16]{};
    truncBuf[0] = 'X';
    truncBuf[1] = 'X';
    truncBuf[2] = 'X';
    const std::string zeroText = "ZERO";
    volatile std::size_t cap = 2;
    const std::size_t n = cap;
    const std::string_view runtimeLabels[] = {zeroText};
    const params::EnumLabels runtimeEnum{runtimeLabels, 1};
    CHECK(params::formatLabel(&runtimeEnum, 0.0f, truncBuf, static_cast<int>(n)) == 4);
    CHECK(truncBuf[0] == 'Z');
    CHECK(truncBuf[1] == '\0');
    CHECK(truncBuf[2] == 'X');

    static constexpr params::EnumLabels kEmpty{kLabels, 0};
    CHECK(params::formatLabel(&kEmpty, 0.0f, buf, static_cast<int>(sizeof(buf))) == 1);
    CHECK(std::string_view(buf) == "0");

    CHECK(params::formatOffOn(nullptr, 0.0f, buf, static_cast<int>(sizeof(buf))) == 3);
    CHECK(std::string_view(buf) == "OFF");
    CHECK(params::formatOffOn(nullptr, 1.0f, buf, static_cast<int>(sizeof(buf))) == 2);
    CHECK(std::string_view(buf) == "ON");

    CHECK(params::formatInteger(nullptr, 42.4f, buf, static_cast<int>(sizeof(buf))) == 2);
    CHECK(std::string_view(buf) == "42");
    CHECK(params::formatInteger(nullptr, -3.6f, buf, static_cast<int>(sizeof(buf))) == 2);
    CHECK(std::string_view(buf) == "-4");

    CHECK(params::formatNudgePercent(nullptr, 10.0f, buf, static_cast<int>(sizeof(buf))) == 3);
    CHECK(std::string_view(buf) == "10%");
}

TEST_CASE("cov4 params: seq.stepProb and seq.stepMute specs and bindings", "[cov4][params][b6a]")
{
    const auto& stepProb = mustFind("seq.stepProb");
    CHECK(stepProb.id == ParamId::SeqStepProb);
    CHECK(stepProb.label == "STEP PROB");
    CHECK(stepProb.shortLabel == "STEPPROB");
    CHECK(stepProb.group == "SEQUENCE");
    CHECK(stepProb.type == ParamType::Integer);
    CHECK(stepProb.minValue == Catch::Approx(0.0));
    CHECK(stepProb.maxValue == Catch::Approx(100.0));
    CHECK(stepProb.defaultValue == Catch::Approx(100.0));
    CHECK(stepProb.unit == "%");
    CHECK(stepProb.flags == params::kLfoTarget);
    CHECK(stepProb.has(params::kLfoTarget));
    CHECK_FALSE(stepProb.has(params::kLockable));
    CHECK_FALSE(stepProb.has(params::kStripTarget));
    CHECK_FALSE(stepProb.has(params::kBipolar));
    CHECK_FALSE(stepProb.has(params::kLockOnly));
    CHECK(stepProb.midiCc == -1);
    CHECK(stepProb.scope == ParamScope::Track);
    CHECK_FALSE(stepProb.lockSlot.has_value());
    CHECK(stepProb.enumLabels.empty());
    CHECK(stepProb.bind.bound());

    const auto& stepMute = mustFind("seq.stepMute");
    CHECK(stepMute.id == ParamId::SeqStepMute);
    CHECK(stepMute.label == "STEP MUTE");
    CHECK(stepMute.shortLabel == "STEPMUTE");
    CHECK(stepMute.group == "SEQUENCE");
    CHECK(stepMute.type == ParamType::Bool);
    CHECK(stepMute.minValue == Catch::Approx(0.0));
    CHECK(stepMute.maxValue == Catch::Approx(1.0));
    CHECK(stepMute.defaultValue == Catch::Approx(0.0));
    CHECK(stepMute.unit.empty());
    CHECK(stepMute.flags == params::kLfoTarget);
    CHECK(stepMute.has(params::kLfoTarget));
    CHECK_FALSE(stepMute.has(params::kLockable));
    CHECK_FALSE(stepMute.has(params::kStripTarget));
    CHECK_FALSE(stepMute.has(params::kBipolar));
    CHECK_FALSE(stepMute.has(params::kLockOnly));
    CHECK(stepMute.midiCc == -1);
    CHECK(stepMute.scope == ParamScope::Track);
    CHECK_FALSE(stepMute.lockSlot.has_value());
    REQUIRE(stepMute.enumLabels.size() == 2);
    CHECK(stepMute.enumLabels[0] == "OFF");
    CHECK(stepMute.enumLabels[1] == "ON");
    CHECK(stepMute.bind.bound());

    char buf[32]{};
    CHECK(stepProb.format(0.0, buf, static_cast<int>(sizeof(buf))) == 2);
    CHECK(std::string_view(buf) == "0%");
    CHECK(stepProb.format(50.0, buf, static_cast<int>(sizeof(buf))) == 3);
    CHECK(std::string_view(buf) == "50%");
    CHECK(stepProb.format(100.0, buf, static_cast<int>(sizeof(buf))) == 4);
    CHECK(std::string_view(buf) == "100%");

    CHECK(stepMute.format(0.0, buf, static_cast<int>(sizeof(buf))) == 3);
    CHECK(std::string_view(buf) == "OFF");
    CHECK(stepMute.format(1.0, buf, static_cast<int>(sizeof(buf))) == 2);
    CHECK(std::string_view(buf) == "ON");

    auto project = model::newProject();
    REQUIRE(project != nullptr);
    const auto scope = base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{0});
    auto& track = project->scenes[0].tracks[0];
    const auto nanValue = std::numeric_limits<double>::quiet_NaN();

    CHECK(track.seq.stepProb == 100);
    CHECK_FALSE(track.seq.stepMute);
    CHECK(params::get(*project, ParamId::SeqStepProb, scope) == 100.0);
    CHECK(params::get(*project, ParamId::SeqStepMute, scope) == 0.0);

    CHECK(params::set(*project, ParamId::SeqStepProb, scope, -15.0));
    CHECK(track.seq.stepProb == 0);
    CHECK(params::set(*project, ParamId::SeqStepProb, scope, 150.0));
    CHECK(track.seq.stepProb == 100);
    CHECK(params::set(*project, ParamId::SeqStepProb, scope, 37.6));
    CHECK(track.seq.stepProb == 38);
    CHECK(params::set(*project, ParamId::SeqStepProb, scope, nanValue));
    CHECK(track.seq.stepProb == 100);
    CHECK(params::set(track, ParamId::SeqStepProb, 42.0));
    CHECK(params::get(track, ParamId::SeqStepProb) == 42.0);

    CHECK(params::set(*project, ParamId::SeqStepMute, scope, 1.0));
    CHECK(track.seq.stepMute);
    CHECK_FALSE(params::set(*project, ParamId::SeqStepMute, scope, 5.0));
    CHECK(track.seq.stepMute);
    CHECK(params::set(*project, ParamId::SeqStepMute, scope, nanValue));
    CHECK_FALSE(track.seq.stepMute);
    CHECK(params::set(track, ParamId::SeqStepMute, 1.0));
    CHECK(params::get(track, ParamId::SeqStepMute) == 1.0);
    CHECK(params::set(track, ParamId::SeqStepMute, -3.0));
    CHECK_FALSE(track.seq.stepMute);
}

TEST_CASE("cov4 params: env.decay and env.sustain", "[cov4][params][b6e]")
{
    const auto& decay = mustFind("env.decay");
    CHECK(decay.id == ParamId::EnvDecay);
    CHECK(decay.label == "DECAY");
    CHECK(decay.shortLabel == "DECAY");
    CHECK(decay.group == "AMP ENV");
    CHECK(decay.type == ParamType::Integer);
    CHECK(decay.minValue == Catch::Approx(0.0));
    CHECK(decay.maxValue == Catch::Approx(127.0));
    CHECK(decay.defaultValue == Catch::Approx(0.0));
    CHECK(decay.unit.empty());
    CHECK(decay.flags == params::kLfoTarget);
    CHECK(decay.has(params::kLfoTarget));
    CHECK_FALSE(decay.has(params::kLockable));
    CHECK_FALSE(decay.has(params::kStripTarget));
    CHECK_FALSE(decay.has(params::kBipolar));
    CHECK_FALSE(decay.has(params::kLockOnly));
    CHECK(decay.midiCc == -1);
    CHECK(decay.scope == ParamScope::Track);
    CHECK_FALSE(decay.lockSlot.has_value());
    CHECK(decay.enumLabels.empty());
    CHECK(decay.modelScale == Catch::Approx(1.0 / 127.0).margin(1e-12));
    CHECK(decay.bind.bound());

    const auto& sustain = mustFind("env.sustain");
    CHECK(sustain.id == ParamId::EnvSustain);
    CHECK(sustain.label == "SUSTAIN");
    CHECK(sustain.shortLabel == "SUSTAIN");
    CHECK(sustain.group == "AMP ENV");
    CHECK(sustain.type == ParamType::Integer);
    CHECK(sustain.minValue == Catch::Approx(0.0));
    CHECK(sustain.maxValue == Catch::Approx(127.0));
    CHECK(sustain.defaultValue == Catch::Approx(127.0));
    CHECK(sustain.unit.empty());
    CHECK(sustain.flags == params::kLfoTarget);
    CHECK(sustain.has(params::kLfoTarget));
    CHECK_FALSE(sustain.has(params::kLockable));
    CHECK_FALSE(sustain.has(params::kStripTarget));
    CHECK_FALSE(sustain.has(params::kBipolar));
    CHECK_FALSE(sustain.has(params::kLockOnly));
    CHECK(sustain.midiCc == -1);
    CHECK(sustain.scope == ParamScope::Track);
    CHECK_FALSE(sustain.lockSlot.has_value());
    CHECK(sustain.enumLabels.empty());
    CHECK(sustain.modelScale == Catch::Approx(1.0 / 127.0).margin(1e-12));
    CHECK(sustain.bind.bound());

    CHECK(decay.step(0.0, 1, false) == Catch::Approx(1.0));
    CHECK(decay.step(0.0, -1, false) == Catch::Approx(0.0));
    CHECK(decay.step(127.0, 1, false) == Catch::Approx(127.0));
    CHECK(decay.step(64.0, 2, true) == Catch::Approx(66.0));
    CHECK(sustain.step(127.0, 1, false) == Catch::Approx(127.0));
    CHECK(sustain.step(127.0, -1, false) == Catch::Approx(126.0));
    CHECK(sustain.step(0.0, -1, false) == Catch::Approx(0.0));
    CHECK(sustain.step(64.0, -3, true) == Catch::Approx(61.0));

    char buf[32]{};
    CHECK(decay.format(0.0, buf, static_cast<int>(sizeof(buf))) == 1);
    CHECK(std::string_view(buf) == "0");
    CHECK(decay.format(64.0, buf, static_cast<int>(sizeof(buf))) == 2);
    CHECK(std::string_view(buf) == "64");
    CHECK(decay.format(127.0, buf, static_cast<int>(sizeof(buf))) == 3);
    CHECK(std::string_view(buf) == "127");

    CHECK(sustain.format(0.0, buf, static_cast<int>(sizeof(buf))) == 1);
    CHECK(std::string_view(buf) == "0");
    CHECK(sustain.format(64.0, buf, static_cast<int>(sizeof(buf))) == 2);
    CHECK(std::string_view(buf) == "64");
    CHECK(sustain.format(127.0, buf, static_cast<int>(sizeof(buf))) == 3);
    CHECK(std::string_view(buf) == "127");

    auto project = model::newProject();
    REQUIRE(project != nullptr);
    const auto scope = base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{0});
    auto& track = project->scenes[0].tracks[0];
    const auto nanValue = std::numeric_limits<double>::quiet_NaN();

    CHECK(track.ampEnv.decay == Catch::Approx(0.0));
    CHECK(track.ampEnv.sustain == Catch::Approx(1.0));
    CHECK(params::get(*project, ParamId::EnvDecay, scope) == Catch::Approx(0.0));
    CHECK(params::get(*project, ParamId::EnvSustain, scope) == Catch::Approx(127.0));
    CHECK_FALSE(params::set(*project, ParamId::EnvDecay, base::Scope::project(), 50.0));
    CHECK_FALSE(params::set(*project, ParamId::EnvSustain, base::Scope::project(), 50.0));

    CHECK(params::set(*project, ParamId::EnvDecay, scope, 200.0));
    CHECK(track.ampEnv.decay == Catch::Approx(1.0).margin(1e-12));
    CHECK(params::get(*project, ParamId::EnvDecay, scope) == Catch::Approx(127.0).margin(1e-9));
    CHECK(params::set(*project, ParamId::EnvDecay, scope, -15.0));
    CHECK(track.ampEnv.decay == Catch::Approx(0.0).margin(1e-12));
    CHECK(params::set(*project, ParamId::EnvDecay, scope, 63.6));
    CHECK(track.ampEnv.decay == Catch::Approx(64.0 / 127.0).margin(1e-12));
    CHECK(params::get(*project, ParamId::EnvDecay, scope) == Catch::Approx(64.0).margin(1e-9));
    CHECK(params::set(*project, ParamId::EnvDecay, scope, nanValue));
    CHECK(track.ampEnv.decay == Catch::Approx(0.0).margin(1e-12));
    CHECK(params::setRaw(*project, ParamId::EnvDecay, scope, 0.25));
    CHECK(params::getRaw(*project, ParamId::EnvDecay, scope) == Catch::Approx(0.25).margin(1e-12));
    CHECK(params::get(*project, ParamId::EnvDecay, scope) == Catch::Approx(32.0).margin(1e-9));
    CHECK(params::set(track, ParamId::EnvDecay, 33.0));
    CHECK(params::get(track, ParamId::EnvDecay) == Catch::Approx(33.0).margin(1e-9));

    CHECK(params::set(*project, ParamId::EnvSustain, scope, -15.0));
    CHECK(track.ampEnv.sustain == Catch::Approx(0.0).margin(1e-12));
    CHECK(params::get(*project, ParamId::EnvSustain, scope) == Catch::Approx(0.0).margin(1e-9));
    CHECK(params::set(*project, ParamId::EnvSustain, scope, 200.0));
    CHECK(track.ampEnv.sustain == Catch::Approx(1.0).margin(1e-12));
    CHECK(params::set(*project, ParamId::EnvSustain, scope, 63.6));
    CHECK(track.ampEnv.sustain == Catch::Approx(64.0 / 127.0).margin(1e-12));
    CHECK(params::get(*project, ParamId::EnvSustain, scope) == Catch::Approx(64.0).margin(1e-9));
    CHECK(params::set(*project, ParamId::EnvSustain, scope, nanValue));
    CHECK(track.ampEnv.sustain == Catch::Approx(1.0).margin(1e-12));
    CHECK(params::setRaw(*project, ParamId::EnvSustain, scope, 0.375));
    CHECK(params::getRaw(*project, ParamId::EnvSustain, scope) == Catch::Approx(0.375).margin(1e-12));
    CHECK(params::get(*project, ParamId::EnvSustain, scope) == Catch::Approx(48.0).margin(1e-9));
    CHECK(params::set(track, ParamId::EnvSustain, 91.0));
    CHECK(params::get(track, ParamId::EnvSustain) == Catch::Approx(91.0).margin(1e-9));
}
