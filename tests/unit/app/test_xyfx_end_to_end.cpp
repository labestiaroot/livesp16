// PR-HF4 end-to-end XY FX: commands, ContextBar navigation, project persistence and Touch Strip dispatch.
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"

#include "domain/EngineSync.h"
#include "domain/Performer.h"
#include "edit/CommandBus.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/widgets/ContextBar.h"
#include "model/Project.h"
#include "services/store/Bundle.h"
#include "viewmodel/XyFxView.h"

#include "base/rt/RealtimeContract.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <filesystem>
#include <memory>
#include <vector>

using namespace services::store;
namespace fs = std::filesystem;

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

    explicit Rig(std::unique_ptr<model::Project> p = nullptr)
    {
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& pr) { host.sync().apply(c, pr); });
        if (p)
            bus.replaceProject(std::move(p));
        else
            host.sync().installProject(bus.project());
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
            out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
        for (auto& i : in)
            i = silence.data();
        context.bus = &bus;
        context.engine = &host;
        app::registerFrameArea(router, context);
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
            if (k % 16 == 15)
                frame();
        }
        frame();
    }
    void frame()
    {
        host.collect();
        bus.flush();
        router.frame(now += 16);
    }
    bool cmd(std::string_view id, int a = 0, int b = 0, int c = 0) { return router.command({id, a, b, c}); }
    template <class T>
    const T& view(std::string_view name)
    {
        const auto* v = static_cast<const T*>(router.view(name));
        REQUIRE(v != nullptr);
        return *v;
    }
    const model::Project& p() const { return bus.project(); }
};

fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / ("xyfx-" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}
} // namespace

TEST_CASE("XY FX end-to-end: xyfx.* commands reach Engine::xyFx() and XyFxView", "[app][xyfx][endtoend]")
{
    Rig r;
    r.run(4);

    REQUIRE(r.cmd("xyfx.effect", 5));
    r.run(4);
    CHECK(r.host.engine().xyFx().effect() == 5);
    CHECK(r.view<viewmodel::XyFxView>("xyfx").effect == 5);

    REQUIRE(r.cmd("xyfx.x", 25));
    r.run(4);
    CHECK(r.host.engine().xyFx().x() == Catch::Approx(0.25f));
    CHECK(r.view<viewmodel::XyFxView>("xyfx").x == Catch::Approx(0.25f));

    REQUIRE(r.cmd("xyfx.y", 75));
    r.run(4);
    CHECK(r.host.engine().xyFx().y() == Catch::Approx(0.75f));
    CHECK(r.view<viewmodel::XyFxView>("xyfx").y == Catch::Approx(0.75f));

    REQUIRE(r.cmd("xyfx.touch", 1));
    r.run(4);
    CHECK((r.host.engine().xyFx().running() || r.host.engine().xyFx().engaged()));

    REQUIRE(r.cmd("xyfx.hold", 1));
    r.run(4);
    CHECK(r.host.engine().xyFx().hold());
    CHECK(r.p().xyFx.hold);

    REQUIRE(r.cmd("xyfx.latch", 1));
    r.run(4);
    CHECK(r.p().xyFx.latch);

    REQUIRE(r.cmd("xyfx.mix", 40));
    r.run(4);
    CHECK(r.host.engine().xyFx().mix() == Catch::Approx(0.40f));
    CHECK(r.p().xyFx.mix == Catch::Approx(0.40f));

    REQUIRE(r.cmd("xyfx.strip", 1));
    r.run(4);
    CHECK(r.host.engine().xyFx().stripEnabled());
    CHECK(r.p().xyFx.stripEnabled);

    REQUIRE(r.cmd("xyfx.output", 3));
    r.run(4);
    CHECK(r.host.engine().xyFx().output() == 3);
    CHECK(r.p().xyFx.output == 3);

    REQUIRE(r.cmd("xyfx.bypass", 1));
    r.run(4);
    CHECK(r.p().xyFx.bypassed);
    CHECK_FALSE(r.p().xyFx.active);
}

TEST_CASE("XY FX end-to-end: ContextBar::Item::XyFx navigates to xyfx screen", "[app][xyfx][endtoend]")
{
    Rig r;
    app::GuiHost gui(r.bus, &r.host, "");
    double nowMs = 0.0;
    hal::ControlEvent tap {};
    tap.kind = hal::ControlEvent::Kind::Touch;
    tap.control = hal::Control::Screen;
    tap.x = static_cast<std::int16_t>((gui::layout::xyFxReserved.x + gui::layout::xyFxReserved.w / 2.0f) / gui::touch::kToCanvas + 0.5f);
    tap.y = static_cast<std::int16_t>((gui::layout::xyFxReserved.y + gui::layout::xyFxReserved.h / 2.0f) / gui::touch::kToCanvas + 0.5f);
    tap.value = gui::touch::kDown;
    gui.control(tap, nowMs);
    tap.value = gui::touch::kUp;
    gui.control(tap, nowMs);
    CHECK(gui.shell().current().id == "xyfx");
}

TEST_CASE("XY FX end-to-end: Project::xyFx serialization round-trip and EngineSync replay", "[app][xyfx][endtoend]")
{
    const auto dir = scratch("serialization");
    const auto bundle = dir / "Xy.sixteen";

    auto p = model::newProject();
    p->xyFx.effect = 2;
    p->xyFx.x = 0.25f;
    p->xyFx.y = 0.75f;
    p->xyFx.mix = 0.40f;
    p->xyFx.hold = true;
    p->xyFx.latch = true;
    p->xyFx.output = 5;
    p->xyFx.stripEnabled = true;
    p->xyFx.active = true;
    p->xyFx.bypassed = false;

    REQUIRE(saveBundle(*p, bundle).ok());
    auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    CHECK(*opened.value().project == *p);

    Rig rig2(std::move(opened.value().project));
    rig2.run(8);

    CHECK(rig2.host.engine().xyFx().effect() == 2);
    CHECK(rig2.host.engine().xyFx().x() == Catch::Approx(0.25f));
    CHECK(rig2.host.engine().xyFx().y() == Catch::Approx(0.75f));
    CHECK(rig2.host.engine().xyFx().mix() == Catch::Approx(0.40f));
    CHECK(rig2.host.engine().xyFx().hold());
    CHECK(rig2.host.engine().xyFx().output() == 5);
    CHECK(rig2.host.engine().xyFx().stripEnabled());
}

TEST_CASE("XY FX end-to-end: Touch Strip dispatches XyField::Strip when binding active", "[app][xyfx][endtoend]")
{
    app::EngineHost host {2, 0, 44100.0};
    edit::CommandBus bus;
    bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project& pr) { host.sync().apply(c, pr); });
    host.sync().installProject(bus.project());

    std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames));
    std::array<float*, engine::Engine::kOutputs> out {};
    std::vector<float> silence(engine::kBlockFrames);
    std::array<const float*, engine::Engine::kInputs> in {};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    for (auto& i : in)
        i = silence.data();

    auto run = [&](int blocks) {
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
    };

    domain::Performer perf(bus, &host.bridge());
    perf.setXyFxStripActive(true);

    perf.strip(100, true);
    run(4);
    CHECK(host.engine().xyFx().x() == Catch::Approx(100.0f / 127.0f));
    CHECK(host.engine().xyFx().y() == Catch::Approx(100.0f / 127.0f));

    perf.strip(0, false);
    run(4);
}
