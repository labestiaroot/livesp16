// PR-B6E Pass 2 Forensic App Integration Suite (app::app — tests_app):
//   - Lfo.cpp Auto-Discover exposes exactly 6 AMP ENV kLfoTarget entries in catalogue order:
//     [env.attack, env.hold, env.release, env.velocity, env.decay, env.sustain], with DECAY/SUSTAIN metadata.
//   - On MIDI and AS-1 tracks, env.decay/env.sustain are hidden, ignored by Touch-to-Learn (mutating ampEnv),
//     and mark existing LFO slots stale=true; returning to Sample restores stale=false.
//   - gui.shell().values() (ParamSource) get/set round-trip (1/127 scaling) and clamp (250 -> 1.0, -20 -> 0.0).
#include "app/GuiHost.h"
#include "app/UiRouter.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "gui/core/CommandIds.h"
#include "gui/core/UiState.h"
#include "gui/screens/lfo/LfoView.h"
#include "model/Project.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace
{
bool hasTargetKey(const gui::screens::LfoTargetsView& v, std::string_view key, std::string_view group = {})
{
    for (const auto& t : v.targets)
        if (t.key == key && (group.empty() || t.group == group))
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

TEST_CASE("b6e app: AMP ENV exposes exactly 6 LFO targets in order with DECAY/SUSTAIN metadata",
          "[app][lfo][autodiscover][b6e]")
{
    edit::CommandBus bus;
    app::GuiHost gui{bus, nullptr, ""};
    gui.shell().state().selectedTrack = 1;
    const std::uint16_t scope = gui.shell().state().trackScope(1);

    const auto& v0 = lfoView(gui);
    std::vector<std::string> ampEnvKeys;
    for (const auto& t : v0.targets)
    {
        if (t.group == "AMP ENV")
            ampEnvKeys.push_back(std::string(t.key));
    }
    const std::vector<std::string> expected{
        "env.attack", "env.hold", "env.release", "env.velocity", "env.decay", "env.sustain",
    };
    REQUIRE(ampEnvKeys == expected);

    const int decayIdx = findTargetIndex(v0, "env.decay");
    const int sustainIdx = findTargetIndex(v0, "env.sustain");
    REQUIRE(decayIdx > 0);
    REQUIRE(sustainIdx > 0);

    CHECK(v0.targets[static_cast<std::size_t>(decayIdx)].name == "DECAY");
    CHECK(v0.targets[static_cast<std::size_t>(decayIdx)].group == "AMP ENV");
    CHECK(v0.targets[static_cast<std::size_t>(decayIdx)].fxUnit == 0);
    CHECK(v0.targets[static_cast<std::size_t>(decayIdx)].clapParamId == 0u);

    CHECK(v0.targets[static_cast<std::size_t>(sustainIdx)].name == "SUSTAIN");
    CHECK(v0.targets[static_cast<std::size_t>(sustainIdx)].group == "AMP ENV");
    CHECK(v0.targets[static_cast<std::size_t>(sustainIdx)].fxUnit == 0);
    CHECK(v0.targets[static_cast<std::size_t>(sustainIdx)].clapParamId == 0u);

    // Select both into slots 0 and 1 via kLfoSetTarget.
    REQUIRE(gui.router().command({gui::cmd::kLfoSetTarget, 0, 0, decayIdx}));
    REQUIRE(gui.router().command({gui::cmd::kLfoSetTarget, 0, 1, sustainIdx}));

    const auto& lfo = bus.project().scenes[0].tracks[0].lfo;
    CHECK(lfo.targets[0].destination == "env.decay");
    CHECK(lfo.targets[1].destination == "env.sustain");

    const auto& v1 = lfoView(gui);
    CHECK(v1.slots[0].active);
    CHECK_FALSE(v1.slots[0].stale);
    CHECK(v1.slots[0].targetIndex == decayIdx);
    CHECK(v1.slots[1].active);
    CHECK_FALSE(v1.slots[1].stale);
    CHECK(v1.slots[1].targetIndex == sustainIdx);

    // Touch-to-Learn accepts env.decay and env.sustain on Sample without mutating ampEnv.
    REQUIRE(gui.shell().open("track.lfo"));
    gui::DrawList dl;
    gui.shell().frame(dl, 1000.0);

    const double beforeDecay = bus.project().scenes[0].tracks[0].ampEnv.decay;
    const double beforeSustain = bus.project().scenes[0].tracks[0].ampEnv.sustain;

    REQUIRE(gui.router().command({gui::cmd::kLfoToggleLearn, 0, 2, 1}));
    gui.shell().values().set("env.decay", scope, 48.0f);
    CHECK(bus.project().scenes[0].tracks[0].ampEnv.decay == Catch::Approx(beforeDecay).margin(1e-12));
    CHECK(bus.project().scenes[0].tracks[0].lfo.targets[2].destination == "env.decay");
    CHECK_FALSE(lfoView(gui).learnActive);

    REQUIRE(gui.router().command({gui::cmd::kLfoToggleLearn, 0, 3, 1}));
    gui.shell().values().set("env.sustain", scope, 32.0f);
    CHECK(bus.project().scenes[0].tracks[0].ampEnv.sustain == Catch::Approx(beforeSustain).margin(1e-12));
    CHECK(bus.project().scenes[0].tracks[0].lfo.targets[3].destination == "env.sustain");
    CHECK_FALSE(lfoView(gui).learnActive);
}

TEST_CASE("b6e app: MIDI/AS-1 hide env.decay/env.sustain, ignore Touch-to-Learn, mark stale and restore on Sample",
          "[app][lfo][autodiscover][b6e]")
{
    edit::CommandBus bus;
    app::GuiHost gui{bus, nullptr, ""};
    gui.shell().state().selectedTrack = 1;
    const std::uint16_t scope = gui.shell().state().trackScope(1);

    const auto& vs = lfoView(gui);
    const int decayIdx = findTargetIndex(vs, "env.decay");
    const int sustainIdx = findTargetIndex(vs, "env.sustain");
    REQUIRE(decayIdx > 0);
    REQUIRE(sustainIdx > 0);
    REQUIRE(gui.router().command({gui::cmd::kLfoSetTarget, 0, 0, decayIdx}));
    REQUIRE(gui.router().command({gui::cmd::kLfoSetTarget, 0, 1, sustainIdx}));

    REQUIRE(gui.shell().open("track.lfo"));
    gui::DrawList dl;
    gui.shell().frame(dl, 1000.0);

    for (const auto type : {model::TrackType::Midi, model::TrackType::As1})
    {
        setTrackType(bus, 0, 0, type);
        const auto& vm = lfoView(gui);
        CHECK_FALSE(hasTargetKey(vm, "env.decay"));
        CHECK_FALSE(hasTargetKey(vm, "env.sustain"));
        CHECK(vm.slots[0].active);
        CHECK(vm.slots[0].stale);
        CHECK(vm.slots[1].active);
        CHECK(vm.slots[1].stale);

        REQUIRE(gui.router().command({gui::cmd::kLfoToggleLearn, 0, 2, 1}));
        gui.shell().values().set("env.decay", scope, 64.0f);
        gui.shell().values().set("env.sustain", scope, 32.0f);
        CHECK(bus.project().scenes[0].tracks[0].ampEnv.decay == Catch::Approx(64.0 / 127.0).margin(1e-12));
        CHECK(bus.project().scenes[0].tracks[0].ampEnv.sustain == Catch::Approx(32.0 / 127.0).margin(1e-12));
        CHECK(lfoView(gui).learnActive);
        CHECK(bus.project().scenes[0].tracks[0].lfo.targets[2].destination.empty());
        REQUIRE(gui.router().command({gui::cmd::kLfoToggleLearn, 0, 2, 0}));

        // Reset values before the next track type iteration.
        gui.shell().values().set("env.decay", scope, 0.0f);
        gui.shell().values().set("env.sustain", scope, 127.0f);
    }

    setTrackType(bus, 0, 0, model::TrackType::Sample);
    const auto& vBack = lfoView(gui);
    CHECK(hasTargetKey(vBack, "env.decay", "AMP ENV"));
    CHECK(hasTargetKey(vBack, "env.sustain", "AMP ENV"));
    CHECK(vBack.slots[0].active);
    CHECK_FALSE(vBack.slots[0].stale);
    CHECK(vBack.slots[1].active);
    CHECK_FALSE(vBack.slots[1].stale);
}

TEST_CASE("b6e app: ParamSource values() get/set round-trip and clamping for env.decay/env.sustain",
          "[app][params][b6e]")
{
    edit::CommandBus bus;
    app::GuiHost gui{bus, nullptr, ""};
    auto& values = gui.shell().values();
    const std::uint16_t scope00 = gui.shell().state().trackScope(1);
    const std::uint16_t scope01 = gui.shell().state().trackScope(2);

    const std::array<int, 5> points{0, 1, 64, 126, 127};
    for (const int idx : points)
    {
        values.set("env.decay", scope00, static_cast<float>(idx));
        values.set("env.sustain", scope00, static_cast<float>(idx));
        CHECK(values.get("env.decay", scope00) == Catch::Approx(static_cast<float>(idx)).margin(1e-4));
        CHECK(values.get("env.sustain", scope00) == Catch::Approx(static_cast<float>(idx)).margin(1e-4));
        CHECK(bus.project().scenes[0].tracks[0].ampEnv.decay == Catch::Approx(idx / 127.0).margin(1e-12));
        CHECK(bus.project().scenes[0].tracks[0].ampEnv.sustain == Catch::Approx(idx / 127.0).margin(1e-12));
    }

    // Track isolation: track 2 remains at defaults.
    CHECK(values.get("env.decay", scope01) == Catch::Approx(0.0f));
    CHECK(values.get("env.sustain", scope01) == Catch::Approx(127.0f));

    // Clamp upper/lower bounds.
    values.set("env.decay", scope00, 250.0f);
    values.set("env.sustain", scope00, 250.0f);
    CHECK(values.get("env.decay", scope00) == Catch::Approx(127.0f));
    CHECK(values.get("env.sustain", scope00) == Catch::Approx(127.0f));
    CHECK(bus.project().scenes[0].tracks[0].ampEnv.decay == Catch::Approx(1.0).margin(1e-12));
    CHECK(bus.project().scenes[0].tracks[0].ampEnv.sustain == Catch::Approx(1.0).margin(1e-12));

    values.set("env.decay", scope00, -20.0f);
    values.set("env.sustain", scope00, -20.0f);
    CHECK(values.get("env.decay", scope00) == Catch::Approx(0.0f));
    CHECK(values.get("env.sustain", scope00) == Catch::Approx(0.0f));
    CHECK(bus.project().scenes[0].tracks[0].ampEnv.decay == Catch::Approx(0.0).margin(1e-12));
    CHECK(bus.project().scenes[0].tracks[0].ampEnv.sustain == Catch::Approx(0.0).margin(1e-12));
}
