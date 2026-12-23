// PR-B6A Pass 2 Forensic App Integration Suite (app::app — tests_app):
//   - Lfo.cpp Auto-Discover exposes and allows selecting/learning seq.stepProb and seq.stepMute on Sample, MIDI,
//     and AS-1 tracks.
//   - Contrast: midi.* LFO targets are exposed and learnable ONLY on MIDI/AS-1 tracks (hidden/rejected on Sample
//     tracks), and non-seq.* sample-side targets (e.g. playback.pitch, env.attack, track.volume, send.amountB) plus
//     insert FX groups remain hidden/rejected on MIDI/AS-1 tracks.
//   - Switching track type between Sample and MIDI marks sample-only targets stale while keeping seq.stepProb active.
#include "app/GuiHost.h"
#include "app/UiRouter.h"
#include "domain/FxEdits.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "gui/core/CommandIds.h"
#include "gui/core/UiState.h"
#include "gui/screens/lfo/LfoView.h"
#include "model/Project.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <string_view>

namespace
{
bool hasTargetKey(const gui::screens::LfoTargetsView& v, std::string_view key, std::string_view group = {})
{
    for (const auto& t : v.targets)
        if (t.key == key && (group.empty() || t.group == group))
            return true;
    return false;
}

bool hasTargetGroup(const gui::screens::LfoTargetsView& v, std::string_view group)
{
    for (const auto& t : v.targets)
        if (t.group == group)
            return true;
    return false;
}

int findTargetIndex(const gui::screens::LfoTargetsView& v, std::string_view key)
{
    for (std::size_t i = 0; i < v.targets.size(); ++i)
        if (v.targets[i].key == key)
            return static_cast<int>(i);
    return -1;
}

const gui::screens::LfoTargetsView& lfoView(app::GuiHost& gui)
{
    const auto* v = static_cast<const gui::screens::LfoTargetsView*>(gui.router().view("lfo.targets"));
    REQUIRE(v != nullptr);
    return *v;
}

void setTrackType(edit::CommandBus& bus, int scene, int track, model::TrackType type)
{
    REQUIRE(bus.execute(std::make_unique<edit::SetParam>(
        params::ParamId::TrackType, base::Scope::ofTrack(base::SceneIndex{scene}, base::TrackIndex{track}),
        static_cast<double>(type))));
}
} // namespace

TEST_CASE("b6a app: Lfo auto-discover exposes and selects seq.stepProb & seq.stepMute on Sample, MIDI, and AS-1",
          "[app][lfo][autodiscover][b6a]")
{
    const std::array<model::TrackType, 3> trackTypes{
        model::TrackType::Sample,
        model::TrackType::Midi,
        model::TrackType::As1,
    };

    for (const auto type : trackTypes)
    {
        edit::CommandBus bus;
        app::GuiHost gui{bus, nullptr, ""};
        gui.shell().state().selectedTrack = 1;
        if (type != model::TrackType::Sample)
            setTrackType(bus, 0, 0, type);

        const auto& v0 = lfoView(gui);
        const int probIdx = findTargetIndex(v0, "seq.stepProb");
        const int muteIdx = findTargetIndex(v0, "seq.stepMute");
        REQUIRE(probIdx > 0);
        REQUIRE(muteIdx > 0);
        CHECK(hasTargetKey(v0, "seq.stepProb", "SEQUENCE"));
        CHECK(hasTargetKey(v0, "seq.stepMute", "SEQUENCE"));

        // Select both targets via kLfoSetTarget into slots 0 and 1.
        REQUIRE(gui.router().command({gui::cmd::kLfoSetTarget, 0, 0, probIdx}));
        REQUIRE(gui.router().command({gui::cmd::kLfoSetTarget, 0, 1, muteIdx}));

        const auto& lfo = bus.project().scenes[0].tracks[0].lfo;
        CHECK(lfo.targets[0].destination == "seq.stepProb");
        CHECK(lfo.targets[1].destination == "seq.stepMute");

        const auto& v1 = lfoView(gui);
        CHECK(v1.slots[0].active);
        CHECK_FALSE(v1.slots[0].stale);
        CHECK(v1.slots[0].targetIndex == probIdx);
        CHECK(v1.slots[1].active);
        CHECK_FALSE(v1.slots[1].stale);
        CHECK(v1.slots[1].targetIndex == muteIdx);
    }
}

TEST_CASE("b6a app: Touch-to-Learn resolves seq.stepProb & seq.stepMute without mutating model on all track types",
          "[app][lfo][learn][b6a]")
{
    const std::array<model::TrackType, 3> trackTypes{
        model::TrackType::Sample,
        model::TrackType::Midi,
        model::TrackType::As1,
    };

    for (const auto type : trackTypes)
    {
        edit::CommandBus bus;
        app::GuiHost gui{bus, nullptr, ""};
        gui.shell().state().selectedTrack = 1;
        const std::uint16_t scope = gui.shell().state().trackScope(1);
        if (type != model::TrackType::Sample)
            setTrackType(bus, 0, 0, type);

        REQUIRE(gui.shell().open("track.lfo"));
        gui::DrawList dl;
        gui.shell().frame(dl, 1000.0);

        const int beforeProb = bus.project().scenes[0].tracks[0].seq.stepProb;
        const bool beforeMute = bus.project().scenes[0].tracks[0].seq.stepMute;

        REQUIRE(gui.router().command({gui::cmd::kLfoToggleLearn, 0, 2, 1}));
        gui.shell().values().set("seq.stepProb", scope, 37.0f);
        CHECK(bus.project().scenes[0].tracks[0].seq.stepProb == beforeProb);
        CHECK(bus.project().scenes[0].tracks[0].lfo.targets[2].destination == "seq.stepProb");
        CHECK_FALSE(lfoView(gui).learnActive);

        REQUIRE(gui.router().command({gui::cmd::kLfoToggleLearn, 0, 3, 1}));
        gui.shell().values().set("seq.stepMute", scope, 1.0f);
        CHECK(bus.project().scenes[0].tracks[0].seq.stepMute == beforeMute);
        CHECK(bus.project().scenes[0].tracks[0].lfo.targets[3].destination == "seq.stepMute");
        CHECK_FALSE(lfoView(gui).learnActive);
    }
}

TEST_CASE("b6a app: midi.* targets restricted to MIDI/AS-1; non-seq.* sample targets hidden/rejected on MIDI/AS-1",
          "[app][lfo][autodiscover][contrast][b6a]")
{
    edit::CommandBus bus;
    app::GuiHost gui{bus, nullptr, ""};
    gui.shell().state().selectedTrack = 1;
    const std::uint16_t scope = gui.shell().state().trackScope(1);

    // Load an insert FX on track 0 so we also confirm FX groups stay hidden on MIDI/AS-1 tracks.
    REQUIRE(domain::selectChainFxType(bus, 0, {domain::ChainTarget::Track, 0, 0}, model::EffectType::Compressor));

    // --- Sample track ---
    {
        const auto& vs = lfoView(gui);
        CHECK(hasTargetKey(vs, "playback.pitch", "PLAYBACK"));
        CHECK(hasTargetKey(vs, "env.attack", "AMP ENV"));
        CHECK(hasTargetKey(vs, "track.volume", "MIXER"));
        CHECK(hasTargetKey(vs, "send.amountB", "MIXER"));
        CHECK(hasTargetKey(vs, "fx1.p1", "FX1"));
        CHECK(hasTargetKey(vs, "seq.stepProb", "SEQUENCE"));
        CHECK(hasTargetKey(vs, "seq.stepMute", "SEQUENCE"));

        for (const auto& t : vs.targets)
            CHECK_FALSE(t.key.starts_with("midi."));

        // Assign seq.stepProb (slot 0) and playback.pitch (slot 1) before switching to MIDI.
        const int probIdx = findTargetIndex(vs, "seq.stepProb");
        const int pitchIdx = findTargetIndex(vs, "playback.pitch");
        REQUIRE(probIdx > 0);
        REQUIRE(pitchIdx > 0);
        REQUIRE(gui.router().command({gui::cmd::kLfoSetTarget, 0, 0, probIdx}));
        REQUIRE(gui.router().command({gui::cmd::kLfoSetTarget, 0, 1, pitchIdx}));

        // Touch-to-Learn on Sample track ignores midi.* keys (mutates model, learn stays armed).
        REQUIRE(gui.shell().open("track.lfo"));
        gui::DrawList dl;
        gui.shell().frame(dl, 1000.0);
        REQUIRE(gui.router().command({gui::cmd::kLfoToggleLearn, 0, 2, 1}));
        gui.shell().values().set("midi.note", scope, 72.0f);
        CHECK(bus.project().scenes[0].tracks[0].midi.notes[0] == 72);
        CHECK(lfoView(gui).learnActive);
        CHECK(bus.project().scenes[0].tracks[0].lfo.targets[2].destination.empty());
        REQUIRE(gui.router().command({gui::cmd::kLfoToggleLearn, 0, 2, 0}));
    }

    // --- MIDI and AS-1 tracks ---
    for (const auto type : {model::TrackType::Midi, model::TrackType::As1})
    {
        setTrackType(bus, 0, 0, type);
        const auto& vm = lfoView(gui);

        CHECK(hasTargetKey(vm, "midi.note", "MIDI NOTE"));
        CHECK(hasTargetKey(vm, "midi.velocity", "MIDI NOTE"));
        CHECK(hasTargetKey(vm, "midi.length", "MIDI NOTE"));
        CHECK(hasTargetKey(vm, "midi.pitchBend", "MIDI CC1"));
        CHECK(hasTargetKey(vm, "midi.cc1.p3", "MIDI"));
        CHECK(hasTargetKey(vm, "seq.stepProb", "SEQUENCE"));
        CHECK(hasTargetKey(vm, "seq.stepMute", "SEQUENCE"));

        CHECK_FALSE(hasTargetKey(vm, "playback.pitch"));
        CHECK_FALSE(hasTargetKey(vm, "env.attack"));
        CHECK_FALSE(hasTargetKey(vm, "track.volume"));
        CHECK_FALSE(hasTargetKey(vm, "send.amountB"));
        CHECK_FALSE(hasTargetGroup(vm, "FX1"));

        for (std::size_t i = 1; i < vm.targets.size(); ++i)
            CHECK((vm.targets[i].key.starts_with("midi.") || vm.targets[i].key.starts_with("seq.")));

        // Slot 0 (seq.stepProb) stays valid; slot 1 (playback.pitch) becomes stale.
        CHECK(vm.slots[0].active);
        CHECK_FALSE(vm.slots[0].stale);
        CHECK(vm.slots[1].active);
        CHECK(vm.slots[1].stale);

        // Touch-to-Learn on MIDI/AS-1 ignores non-seq.* sample-side targets.
        REQUIRE(gui.router().command({gui::cmd::kLfoToggleLearn, 0, 2, 1}));
        gui.shell().values().set("playback.pitch", scope, 5.0f);
        gui.shell().values().set("track.volume", scope, 55.0f);
        gui.shell().values().set("send.amountB", scope, 33.0f);
        CHECK(bus.project().scenes[0].tracks[0].playback.pitchCents == 500);
        CHECK(bus.project().scenes[0].tracks[0].volume == 55);
        CHECK(bus.project().scenes[0].tracks[0].send.amountB == 33);
        CHECK(lfoView(gui).learnActive);
        CHECK(bus.project().scenes[0].tracks[0].lfo.targets[2].destination.empty());

        // Switching to midi.note IS accepted on MIDI/AS-1 without mutating midi.notes[0].
        const int beforeNote = bus.project().scenes[0].tracks[0].midi.notes[0];
        gui.shell().values().set("midi.note", scope, 48.0f);
        CHECK(bus.project().scenes[0].tracks[0].midi.notes[0] == beforeNote);
        CHECK(bus.project().scenes[0].tracks[0].lfo.targets[2].destination == "midi.note");
        CHECK_FALSE(lfoView(gui).learnActive);

        // Clear slot 2 and reset mutated sample-side fields before next iteration.
        REQUIRE(gui.router().command({gui::cmd::kLfoClearTarget, 0, 2, 0}));
        gui.shell().values().set("playback.pitch", scope, 0.0f);
        gui.shell().values().set("track.volume", scope, 100.0f);
        gui.shell().values().set("send.amountB", scope, 0.0f);
    }

    // Returning to Sample restores playback.pitch slot validity.
    setTrackType(bus, 0, 0, model::TrackType::Sample);
    const auto& vBack = lfoView(gui);
    CHECK(vBack.slots[0].active);
    CHECK_FALSE(vBack.slots[0].stale);
    CHECK(vBack.slots[1].active);
    CHECK_FALSE(vBack.slots[1].stale);
}
