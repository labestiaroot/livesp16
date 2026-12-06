#include "model/Project.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <cmath>
#include <set>
#include <string>

using params::ParamId;
using params::ParamScope;

namespace
{
std::string text(params::ParamId id, double v)
{
    char buffer[64];
    params::spec(id).format(v, buffer, sizeof buffer);
    return buffer;
}

base::Scope trackScope(int s, int t) { return base::Scope::ofTrack(base::SceneIndex {s}, base::TrackIndex {t}); }
} // namespace

TEST_CASE("every parameter is found by its key, ids are indices", "[params]")
{
    std::set<std::string_view> keys;
    for (const auto& s : params::catalogue())
    {
        CHECK(params::find(s.key) == &s);
        CHECK(&params::spec(s.id) == &s);
        keys.insert(s.key);
    }
    CHECK(static_cast<int>(keys.size()) == params::kParamCount);
    CHECK(params::find("no.such") == nullptr);
    CHECK(params::find("") == nullptr);
    CHECK(params::find("track.volume")->id == ParamId::TrackVolume);
    CHECK(params::find("fx2.p6")->id == ParamId::Fx2P6);
    CHECK(params::find("midi.cc2.p1.cc")->id == ParamId::Cc2P1Number);
}

TEST_CASE("every lock slot has its parameter, the stock CCs theirs", "[params]")
{
    for (int i = 0; i < model::kLockSlotCount; ++i)
    {
        const auto slot = static_cast<model::LockSlot>(i);
        const auto* s = params::forLock(slot);
        REQUIRE(s != nullptr);
        CHECK(s->lockSlot == slot);
        CHECK(s->has(params::kLockable));
    }
    CHECK(params::forLock(model::LockSlot::Count_) == nullptr);
    CHECK(params::forLock(model::LockSlot::Slice)->id == ParamId::SliceNumber);
    CHECK(params::forLock(model::LockSlot::Velocity)->id == ParamId::EnvVelocity);
    CHECK(params::forMidiCc(7)->id == ParamId::TrackVolume);
    CHECK(params::forMidiCc(10)->id == ParamId::TrackPan);
    CHECK(params::forMidiCc(0) == nullptr);
    CHECK(params::forMidiCc(-1) == nullptr);
    CHECK(params::forMidiCc(128) == nullptr);
}

TEST_CASE("defaults are the model's defaults", "[params]")
{
    const model::Project project {};
    for (const auto& s : params::catalogue())
    {
        if (s.has(params::kLockOnly))
            continue;
        const auto scope = trackScope(0, 0);
        const auto v = params::get(project, s.id, scope);
        INFO(s.key);
        REQUIRE(v);
        CHECK(*v == Catch::Approx(s.defaultValue));
    }
}

TEST_CASE("get and set round-trip every bound parameter at its ends", "[params]")
{
    auto project = model::newProject();
    const auto fresh = model::newProject();
    for (const auto& s : params::catalogue())
    {
        if (s.has(params::kLockOnly))
            continue;
        INFO(s.key);
        const auto scope = trackScope(3, 11);
        for (const double v : {s.minValue, s.maxValue, s.fromNormalised(0.37)})
        {
            params::set(*project, s.id, scope, v);
            const auto back = params::get(*project, s.id, scope);
            REQUIRE(back);
            // Scene BPM 0…: 0 is "none"; envelope times go through 0–1.
            CHECK(*back == Catch::Approx(s.clamp(v)).margin(s.integral() ? 0.0 : 1e-6));
        }
        // Writing the value it holds changes nothing.
        CHECK_FALSE(params::set(*project, s.id, scope, *params::get(*project, s.id, scope)));
        // Other tracks and scenes keep theirs.
        if (s.scope == ParamScope::Track)
            CHECK(params::get(*project, s.id, trackScope(3, 10)) == params::get(*fresh, s.id, trackScope(3, 10)));
    }
}

TEST_CASE("set clamps, rounds, scales to the model's unit", "[params]")
{
    model::Track t;
    CHECK(params::set(t, ParamId::TrackVolume, 200));
    CHECK(t.volume == 127);
    CHECK(params::set(t, ParamId::TrackPan, -12.6));
    CHECK(t.pan == -13);
    CHECK(params::set(t, ParamId::PlaybackPitch, -1.5));
    CHECK(t.playback.pitchCents == -150);
    CHECK(params::set(t, ParamId::EnvHold, 64));
    CHECK(t.ampEnv.hold == Catch::Approx(0.5));
    CHECK(*params::get(t, ParamId::EnvHold) == 64);
    CHECK(params::set(t, ParamId::EnvAttack, 127));
    CHECK(t.ampEnv.attack == Catch::Approx(1.0));
    CHECK(params::set(t, ParamId::Fx2P3, 0.25));
    CHECK(t.insertFx[1].params[2] == Catch::Approx(0.25));
    CHECK(params::set(t, ParamId::MidiNote3, 7));
    CHECK(t.midi.notes[2] == 7);
    CHECK(params::set(t, ParamId::Cc1P5Number, 33));
    CHECK(t.midi.cc1[2].cc == 33);
    CHECK(params::set(t, ParamId::TrackType, 3));
    CHECK(t.type == model::TrackType::As1);
    CHECK(params::set(t, ParamId::PlaybackLoop, 1));
    CHECK(t.playback.loop);
    CHECK_FALSE(params::set(t, ParamId::PlaybackLoop, 0.9)); // already on
    // Frames are exact far beyond float precision.
    CHECK(params::set(t, ParamId::PlaybackLength, 1'234'567'891));
    CHECK(t.playback.length == 1'234'567'891);
    // NaN reads as the default.
    CHECK(params::set(t, ParamId::TrackVolume, std::nan("")));
    CHECK(t.volume == 100);
}

TEST_CASE("scopes: a parameter needs its own scope", "[params]")
{
    auto project = model::newProject();
    CHECK_FALSE(params::get(*project, ParamId::TrackVolume, base::Scope::project()));
    CHECK_FALSE(params::set(*project, ParamId::TrackVolume, base::Scope::ofScene(base::SceneIndex {2}), 3));
    CHECK_FALSE(params::get(*project, ParamId::SliceNumber, trackScope(0, 0)));
    CHECK_FALSE(params::get(model::Track {}, ParamId::SceneBpm));
    CHECK_FALSE(params::get(model::Scene {}, ParamId::TrackVolume));

    CHECK(params::set(*project, ParamId::ProjectTempo, trackScope(1, 1), 133.3));
    CHECK(project->settings.tempo == Catch::Approx(133.3));
    const auto scene2 = base::Scope::ofScene(base::SceneIndex {2});
    CHECK(params::set(*project, ParamId::SceneBpm, scene2, 90));
    CHECK(project->scenes[2].bpm == 90.0);
    CHECK_FALSE(project->scenes[1].bpm);
    CHECK(params::set(*project, ParamId::SceneBpm, scene2, 0)); // back to the project tempo
    CHECK_FALSE(project->scenes[2].bpm);
    CHECK(params::set(*project, ParamId::RoutingFxMode, base::Scope::project(), 2));
    CHECK(project->routing.fxMode == model::FxMode::Master);
    CHECK_FALSE(params::get(model::Scene {}, ParamId::RoutingFxMode));
}

TEST_CASE("encoder steps, MIDI and normalised positions", "[params]")
{
    const auto& volume = params::spec(ParamId::TrackVolume);
    CHECK(volume.step(100, 3, false) == 103);
    CHECK(volume.step(126, 5, false) == 127);
    const auto& pitch = params::spec(ParamId::PlaybackPitch);
    CHECK(pitch.step(0, -1, false) == -1);
    CHECK(pitch.step(0, 3, true) == Catch::Approx(0.3));

    for (int cc = 0; cc < 128; ++cc)
        CHECK(volume.fromMidi(cc) == cc);
    const auto& pan = params::spec(ParamId::TrackPan);
    CHECK(pan.fromMidi(0) == -64);
    CHECK(pan.fromMidi(64) == 0);
    CHECK(pan.fromMidi(127) == 64);
    for (int cc = 0; cc < 128; ++cc)
    {
        CHECK(pan.toMidi(pan.fromMidi(cc)) == cc);
        CHECK(volume.toMidi(volume.fromMidi(cc)) == cc);
    }
    const auto& loop = params::spec(ParamId::PlaybackLoop);
    CHECK(loop.fromMidi(63) == 0);
    CHECK(loop.fromMidi(64) == 1);
    CHECK(volume.normalised(127) == 1);
    CHECK(volume.fromNormalised(0.5) == 64);
}

TEST_CASE("values format as the screen shows them", "[params]")
{
    CHECK(text(ParamId::TrackVolume, 100) == "100");
    CHECK(text(ParamId::TrackPan, 12) == "+12");
    CHECK(text(ParamId::TrackPan, -12) == "-12");
    CHECK(text(ParamId::TrackPan, 0) == "0");
    CHECK(text(ParamId::PlaybackPitch, 1.5) == "+1.5 st");
    CHECK(text(ParamId::PlaybackStretch, 2) == "MASTER TEMPO");
    CHECK(text(ParamId::PlaybackLoop, 1) == "ON");
    CHECK(text(ParamId::EnvHold, 128) == "INF");
    CHECK(text(ParamId::EnvHold, 127) == "127");
    CHECK(text(ParamId::MidiNote, 60) == "C5");
    CHECK(text(ParamId::MidiNote, 61) == "C#5");
    CHECK(text(ParamId::MidiNote2, 0) == "OFF");
    CHECK(text(ParamId::MidiVelocity, 0) == "OFF");
    CHECK(text(ParamId::MidiLength, 0.25) == "0.25 STEP");
    CHECK(text(ParamId::ProjectSwing, 54) == "54%");
    CHECK(text(ParamId::ProjectTempo, 120) == "120.0");
    CHECK(text(ParamId::SceneBpm, 0) == "--");
    CHECK(text(ParamId::TrackChoke, 0) == "--");
    CHECK(text(ParamId::TrackOutput, 0) == "--");
    CHECK(text(ParamId::RoutingHeadphone, 0) == "MASTER");
    CHECK(text(ParamId::SeqRetriggerSpeed, 2) == "1/64");
    CHECK(text(ParamId::ScaleType, 21) == "MIYAKOBUSHI");
    CHECK(text(ParamId::Fx1P1, 0.5) == "0.500");
    // Cut to the buffer, the whole length returned.
    char small[4];
    CHECK(params::spec(ParamId::PlaybackStretch).format(2, small, sizeof small) == 12);
    CHECK(std::string(small) == "MAS");
}

TEST_CASE("labels and ranges are sane", "[params]")
{
    for (const auto& s : params::catalogue())
    {
        INFO(s.key);
        CHECK(s.shortLabel.size() <= 8);
        if (s.has(params::kLockOnly))
            CHECK_FALSE(s.bind.bound());
        // Every value of an enum formats to its label.
        if (s.type == params::ParamType::Enum)
            for (int i = 0; i < s.enumCount(); ++i)
            {
                char b[32];
                s.format(s.minValue + i, b, sizeof b);
                CHECK(std::string_view(b) == s.enumLabels[static_cast<std::size_t>(i)]);
            }
    }
}
