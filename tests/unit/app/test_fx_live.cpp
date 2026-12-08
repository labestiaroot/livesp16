// The effect panel's live feed with a running engine: command fx.meter makes the engine meter the slot the panel
// shows (FxMeteredSlot) and view "fx.live" reads its peaks and telemetry back from the UiFeed (the visual zone's
// IN / OUT / GR bars, the duck dot, the LIMIT LED). Without an engine there is no live view.
#include "app/EngineHost.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"

#include "base/rt/RealtimeContract.h"
#include "edit/CommandBus.h"
#include "engine/fx/FxSlotState.h"
#include "gui/popups/FxSelectView.h"
#include "gui/screens/effects/FxView.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <vector>

namespace
{
struct Rig
{
    app::EngineHost host {2, 0, 44100.0};
    edit::CommandBus bus;
    app::AppContext context;
    app::UiRouter router;
    std::vector<std::vector<float>> bufs = std::vector<std::vector<float>>(engine::Engine::kOutputs,
                                                                           std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    std::vector<float> silence = std::vector<float>(engine::kBlockFrames);
    std::array<const float*, engine::Engine::kInputs> in {};
    double now = 0;

    Rig()
    {
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& pr) { host.sync().apply(c, pr); });
        host.sync().installProject(bus.project());
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        for (auto& i : in)
            i = silence.data();
        context.bus = &bus;
        context.engine = &host;
        app::registerTrackArea(router, context);
    }
    void run(int blocks, float inputAmp = 0.0f)
    {
        std::vector<float> line(engine::kBlockFrames, inputAmp);
        if (inputAmp != 0.0f)
            for (auto& i : in)
                i = line.data();
        else
            for (auto& i : in)
                i = silence.data();
        for (int k = 0; k < blocks; ++k)
        {
            engine::AudioIO io;
            io.in = in.data();
            io.numIn = engine::Engine::kInputs;
            io.out = out.data();
            io.numOut = engine::Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            {
                base::rt::ScopedRealtimeThread rt;
                host.engine().process(io);
            }
        }
        host.collect();
        bus.flush();
        router.frame(now += 16);
    }
    bool cmd(std::string_view id, int a = 0, int b = 0, int c = 0) { return router.command({id, a, b, c}); }
    const gui::screens::FxLiveView* live() const
    {
        return static_cast<const gui::screens::FxLiveView*>(router.view("fx.live"));
    }
};

int choiceOf(const gui::popups::FxSelectView& v, std::string_view icon)
{
    for (std::size_t i = 0; i < v.insert.size(); ++i)
        if (v.insert[i].icon == icon)
            return static_cast<int>(i);
    return -1;
}
} // namespace

TEST_CASE("fx live: fx.meter meters the panel's slot and fx.live reads it back from the engine", "[app][fx]")
{
    Rig r;
    CHECK(r.live() == nullptr); // nothing metered yet

    const auto* sel = static_cast<const gui::popups::FxSelectView*>(r.router.view("fx.select"));
    REQUIRE(sel != nullptr);
    const int comp = choiceOf(*sel, "compressor");
    REQUIRE(comp > 0);
    REQUIRE(r.cmd("fx.select", 0, 2, comp)); // FX1 of track 3 (scene 1)
    const auto* slots = static_cast<const gui::screens::FxSlotsView*>(r.router.view("fx.slots"));
    REQUIRE(slots != nullptr);

    REQUIRE(r.cmd("fx.meter", 0, 0, 2));
    r.run(8);
    const auto* live = r.live();
    REQUIRE(live != nullptr);
    CHECK(live->valid);
    CHECK(r.host.feed().fx.meteredSlot == engine::fxbank::insertSlot(2, 0));
    CHECK(live->in[0] == 0.0f); // silence in

    // The bus page: the send slot.
    REQUIRE(r.cmd("fx.meter", 2, 0, 2));
    r.run(8);
    CHECK(r.host.feed().fx.meteredSlot == engine::fxbank::kSendSlot);
    REQUIRE(r.live() != nullptr);
    CHECK(r.live()->valid);
}

TEST_CASE("fx live: no engine, no live view", "[app][fx]")
{
    edit::CommandBus bus;
    app::AppContext ctx;
    ctx.bus = &bus;
    app::UiRouter router;
    app::registerTrackArea(router, ctx);
    CHECK_FALSE(router.command({"fx.meter", 0, 0, 0}));
    CHECK(router.view("fx.live") == nullptr);
}

TEST_CASE("fx live: BUG-02 non-focused rack fx.meter waits for meteredSlot AND meteredRack match and drains stale SpectrumTap",
          "[app][fx][metering][bug-02]")
{
    Rig r;
    auto proj = model::newProject();
    const auto setupThruComp = [&](int scene, int track)
    {
        auto& tr = proj->scenes[static_cast<std::size_t>(scene)].tracks[static_cast<std::size_t>(track)];
        tr.type = model::TrackType::Thru;
        tr.inputSource = model::input::kCodeLine;
        tr.volume = 100;
        auto& fx = tr.insertFx[0];
        fx.type = model::EffectType::StudioComp;
        fx.params = {0.0, 1.0, 0.0, 0.2, 0.5, 1.0};
    };
    setupThruComp(0, 2);
    setupThruComp(3, 2);
    r.bus.replaceProject(std::move(proj));
    r.host.sync().installProject(r.bus.project());
    r.run(8, 0.5f);

    REQUIRE(r.host.engine().focusedRack() == 0);
    const int logicalSlot = engine::fxbank::insertSlot(2, 0);

    // 1. Meter focused Rack 0 Track 2 first.
    REQUIRE(r.cmd("fx.meter", 0, 0, 2));
    r.run(8, 0.5f);
    const auto* live0 = r.live();
    REQUIRE(live0 != nullptr);
    REQUIRE(live0->valid);
    CHECK(r.host.feed().fx.meteredSlot == logicalSlot);
    CHECK(r.host.feed().fx.meteredRack == 0);

    // Push additional blocks on Rack 0 into SpectrumTap without reading fx.live yet.
    std::vector<float> line(engine::kBlockFrames, 0.5f);
    for (auto& i : r.in)
        i = line.data();
    for (int k = 0; k < 4; ++k)
    {
        engine::AudioIO io;
        io.in = r.in.data();
        io.numIn = engine::Engine::kInputs;
        io.out = r.out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        base::rt::ScopedRealtimeThread rt;
        r.host.engine().process(io);
    }
    r.host.collect();
    REQUIRE(r.host.engine().spectrumTap().sizeApprox() > 0);

    // 2. Switch fx.meter to non-focused Rack 3 Track 2 (same logicalSlot, different rack).
    REQUIRE(r.cmd("fx.meter", 0, 3, 2));
    // Before engine drains ControlId::FxMeteredSlot(flag=true, a=3): feed still has meteredRack == 0.
    // FxLiveView must stay non-valid and drain all stale SpectrumTap blocks from Rack 0.
    const auto* pending = r.live();
    REQUIRE(pending != nullptr);
    CHECK_FALSE(pending->valid);
    CHECK(r.host.engine().spectrumTap().sizeApprox() == 0);

    // 3. Process audio blocks so EngineBridge applies ControlId::FxMeteredSlot(flag=true, a=3).
    r.run(8, 0.5f);
    const auto feed = r.host.feed();
    CHECK(feed.fx.meteredSlot == logicalSlot);
    CHECK(feed.fx.meteredRack == 3);
    CHECK(feed.fx.meteredPhysical == r.host.engine().fx().insertSlotForRack(3, 2, 0));

    const auto* matched = r.live();
    REQUIRE(matched != nullptr);
    CHECK(matched->valid);
    CHECK(matched->in[0] > 0.1f);
    CHECK(matched->out[0] > 0.005f);
    CHECK(matched->telemetry[0] > 0.0f);
    CHECK(matched->telemetry[1] > 0.0f);

    // 4. Direct EngineBridge control check with flag=true, a=5 routes explicitly to rack 5.
    REQUIRE(r.host.bridge().control(engine::bridge::ControlId::FxMeteredSlot, static_cast<float>(logicalSlot), true, 5));
    r.run(4, 0.0f);
    CHECK(r.host.feed().fx.meteredSlot == logicalSlot);
    CHECK(r.host.feed().fx.meteredRack == 5);
}

TEST_CASE("fx live: BUG-06 fx.meter disambiguates globalSlot 2..3 (c.c < 0) from legacy Send/Master (c.c >= 0)",
          "[app][fx][metering][bug-06]")
{
    Rig r;
    auto proj = model::newProject();
    auto& tr0 = proj->scenes[0].tracks[0];
    tr0.type = model::TrackType::Thru;
    tr0.inputSource = model::input::kCodeLine;
    tr0.volume = 100;
    tr0.chainSlot(2).type = model::EffectType::StudioComp;
    tr0.chainSlot(2).params = {0.0, 1.0, 0.0, 0.2, 0.5, 1.0};
    tr0.chainSlot(3).type = model::EffectType::StudioEq;
    tr0.chainSlot(3).params = {0.5, 0.5, 0.5, 0.7, 0.5, 0.5};
    proj->sendChainSlot(0).type = model::EffectType::Chorus;
    proj->masterChainSlot(0).type = model::EffectType::MasterLimiter;
    r.bus.replaceProject(std::move(proj));
    r.host.sync().installProject(r.bus.project());
    r.run(8, 0.4f);

    // globalSlot 2 = Track 0 (UI Track 1) Unit 3, globalSlot 3 = Track 0 Unit 4.
    // With c.c = -1, fx.meter MUST meter globalSlot 2 and 3, NOT Send A (160) or Master (168)!
    REQUIRE(r.cmd("fx.meter", 2, 0, -1));
    r.run(8, 0.4f);
    CHECK(r.host.feed().fx.meteredSlot == 2);
    CHECK(r.host.feed().fx.meteredSlot != engine::fxbank::kSendASlotBase);
    REQUIRE(r.live() != nullptr);
    CHECK(r.live()->valid);
    CHECK(r.live()->in[0] > 0.05f);

    REQUIRE(r.cmd("fx.meter", 3, 0, -1));
    r.run(8, 0.4f);
    CHECK(r.host.feed().fx.meteredSlot == 3);
    CHECK(r.host.feed().fx.meteredSlot != engine::fxbank::kMasterSlotBase);
    REQUIRE(r.live() != nullptr);
    CHECK(r.live()->valid);

    // Legacy backward compatibility: c.c >= 0 still maps a == 2 -> Send A (160) and a == 3 -> Master (168).
    REQUIRE(r.cmd("fx.meter", 2, 0, 0));
    r.run(8, 0.0f);
    CHECK(r.host.feed().fx.meteredSlot == engine::fxbank::kSendASlotBase);
    REQUIRE(r.live() != nullptr);
    CHECK(r.live()->valid);

    REQUIRE(r.cmd("fx.meter", 3, 0, 0));
    r.run(8, 0.0f);
    CHECK(r.host.feed().fx.meteredSlot == engine::fxbank::kMasterSlotBase);
    REQUIRE(r.live() != nullptr);
    CHECK(r.live()->valid);

    // Clearing meter (a = -1) resets meteredSlot to -1 and invalidates fx.live.
    REQUIRE(r.cmd("fx.meter", -1, 0, 0));
    r.run(4, 0.0f);
    CHECK(r.host.feed().fx.meteredSlot == -1);
    CHECK(r.live() == nullptr);
}
