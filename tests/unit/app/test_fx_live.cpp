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
    void run(int blocks)
    {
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
