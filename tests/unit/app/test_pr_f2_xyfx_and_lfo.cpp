// PR-F2 behavioral forensic tests: XyFx 8 advanced fields end-to-end and LFO SyncTable::Musical.
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"

#include "domain/EngineSync.h"
#include "domain/Performer.h"
#include "edit/CommandBus.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "model/Project.h"
#include "services/store/Bundle.h"
#include "viewmodel/XyFxView.h"

#include "base/rt/RealtimeContract.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

using namespace services::store;
namespace fs = std::filesystem;

namespace
{
struct XyRig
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

    explicit XyRig(std::unique_ptr<model::Project> p = nullptr)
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
    edit::CommandBus& b() { return bus; }
};

struct LfoRig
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

    explicit LfoRig(std::unique_ptr<model::Project> p = nullptr)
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
    const model::Project& p() const { return bus.project(); }
    edit::CommandBus& b() { return bus; }
};

fs::path scratch(const std::string& name)
{
    const auto dir = fs::path(APP_ARTIFACT_DIR) / "app" / ("prf2-" + name);
    fs::remove_all(dir);
    fs::create_directories(dir);
    return dir;
}
} // namespace

TEST_CASE("PR-F2: XyFx xParam/yParam/release/option/reverse/limiter/tracks/looperSpeed dispatch", "[app][xyfx][pr-f2]")
{
    XyRig r;
    r.run(4);

    // xParam
    REQUIRE(r.cmd("xyfx.xParam", 3));
    r.run(4);
    CHECK(r.p().xyFx.xParam == 3);
    CHECK(r.host.engine().xyFx().xParam() == 3);
    CHECK(r.view<viewmodel::XyFxView>("xyfx").xParam == 3);

    // yParam
    REQUIRE(r.cmd("xyfx.yParam", 5));
    r.run(4);
    CHECK(r.p().xyFx.yParam == 5);
    CHECK(r.host.engine().xyFx().yParam() == 5);
    CHECK(r.view<viewmodel::XyFxView>("xyfx").yParam == 5);

    // release
    REQUIRE(r.cmd("xyfx.release", 1234));
    r.run(4);
    CHECK(r.p().xyFx.release == Catch::Approx(1234.0f));
    CHECK(r.host.engine().xyFx().releaseMs() == Catch::Approx(1234.0f));
    CHECK(r.view<viewmodel::XyFxView>("xyfx").release == Catch::Approx(1234.0f));

    // option
    REQUIRE(r.cmd("xyfx.option", 7, 2));
    r.run(4);
    CHECK(r.p().xyFx.option == 7);
    CHECK(r.p().xyFx.optionIndex == 2);

    // reverse
    REQUIRE(r.cmd("xyfx.reverse", 1));
    r.run(4);
    CHECK(r.p().xyFx.reverse);
    CHECK(r.host.engine().xyFx().reversed());

    // limiter
    REQUIRE(r.cmd("xyfx.limiter", 0));
    r.run(4);
    CHECK_FALSE(r.p().xyFx.limiter);
    CHECK_FALSE(r.host.engine().xyFx().limiter());

    // tracks
    REQUIRE(r.cmd("xyfx.tracks", 7));
    r.run(4);
    CHECK(r.p().xyFx.tracks == 7);
    CHECK(r.host.engine().xyFx().tracks() == 7);

    // looperSpeed
    REQUIRE(r.cmd("xyfx.looperSpeed", 50));
    r.run(4);
    CHECK(r.p().xyFx.yParam == engine::fxbank::kLooperSpeed);
    CHECK(r.p().xyFx.y == Catch::Approx(0.5f));
    CHECK(r.host.engine().xyFx().yParam() == engine::fxbank::kLooperSpeed);
}

TEST_CASE("PR-F2: XyFx outputName is human-readable", "[app][xyfx][pr-f2]")
{
    XyRig r;
    r.run(4);
    REQUIRE(r.cmd("xyfx.output", 3));
    r.run(4);
    CHECK(r.view<viewmodel::XyFxView>("xyfx").output == 3);
    CHECK(r.view<viewmodel::XyFxView>("xyfx").outputName == viewmodel::xyOutputName(3));
}

TEST_CASE("PR-F2: XyFx advanced serialization round-trip and EngineSync replay", "[app][xyfx][pr-f2]")
{
    const auto dir = scratch("xyfx-adv");
    const auto bundle = dir / "XyAdv.sixteen";

    auto p = model::newProject();
    p->xyFx.xParam = 4;
    p->xyFx.yParam = engine::fxbank::kLooperSpeed;
    p->xyFx.release = 250.0f;
    p->xyFx.option = 9;
    p->xyFx.optionIndex = 1;
    p->xyFx.reverse = true;
    p->xyFx.limiter = false;
    p->xyFx.tracks = 11;
    p->xyFx.y = 0.25f;

    REQUIRE(saveBundle(*p, bundle).ok());
    auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    CHECK(*opened.value().project == *p);

    XyRig rig2(std::move(opened.value().project));
    rig2.run(8);

    CHECK(rig2.host.engine().xyFx().xParam() == 4);
    CHECK(rig2.host.engine().xyFx().yParam() == engine::fxbank::kLooperSpeed);
    CHECK(rig2.host.engine().xyFx().releaseMs() == Catch::Approx(250.0f));
    CHECK(rig2.host.engine().xyFx().reversed());
    CHECK_FALSE(rig2.host.engine().xyFx().limiter());
    CHECK(rig2.host.engine().xyFx().tracks() == 11);
    CHECK(rig2.view<viewmodel::XyFxView>("xyfx").xParam == 4);
    CHECK(rig2.view<viewmodel::XyFxView>("xyfx").yParam == engine::fxbank::kLooperSpeed);
}

TEST_CASE("PR-F2: UiSessionMemory xyFx instances stay isolated", "[app][xyfx][pr-f2]")
{
    gui::UiState a, b;
    a.sessionMemory.xyFx.advanced = true;
    a.sessionMemory.xyFx.optionIndex = 3;
    CHECK(a.sessionMemory.xyFx.advanced);
    CHECK_FALSE(b.sessionMemory.xyFx.advanced);
    CHECK(b.sessionMemory.xyFx.optionIndex == 0);
}

TEST_CASE("PR-F2: XyFx advanced encoder detent moves multiple steps", "[app][xyfx][pr-f2]")
{
    XyRig r;
    r.run(4);
    REQUIRE(r.cmd("xyfx.xParam", 0));
    r.run(4);

    app::GuiHost gui(r.b(), &r.host, "");
    REQUIRE(gui.shell().open("xyfx"));
    double now = 1000.0;
    gui::DrawList dl;
    gui.shell().frame(dl, now);
    gui.shell().state().sessionMemory.xyFx.advanced = true;

    auto* owner = dynamic_cast<gui::StripOwner*>(gui.shell().body());
    REQUIRE(owner != nullptr);
    const auto* spec = owner->stripSpec("xyfx.xParam");
    REQUIRE(spec != nullptr);

    REQUIRE(owner->stripTurn(0, *spec, 3, false));
    r.run(4);
    CHECK(r.host.engine().xyFx().xParam() == 3);

    REQUIRE(owner->stripTurn(0, *spec, 1, false));
    r.run(4);
    CHECK(r.host.engine().xyFx().xParam() == 4);
}

TEST_CASE("PR-F2: LFO setSyncTable dispatch updates model and engine", "[app][lfo][pr-f2]")
{
    LfoRig r;
    r.run(4);

    REQUIRE(r.cmd("lfo.setSyncTable", 1));
    r.run(4);

    CHECK(r.p().scenes[0].tracks[0].lfo.syncTable == model::lfo::SyncTable::Musical);
    CHECK(r.host.engine().lfos().params(0, 0).syncTable == model::lfo::SyncTable::Musical);
    CHECK(r.p().scenes[1].tracks[0].lfo.syncTable == model::lfo::SyncTable::Steps);
    CHECK(r.host.engine().lfos().params(1, 0).syncTable == model::lfo::SyncTable::Steps);

    // undo/redo
    REQUIRE(r.b().undo());
    r.run(4);
    CHECK(r.p().scenes[0].tracks[0].lfo.syncTable == model::lfo::SyncTable::Steps);
    CHECK(r.host.engine().lfos().params(0, 0).syncTable == model::lfo::SyncTable::Steps);
    CHECK(r.p().scenes[1].tracks[0].lfo.syncTable == model::lfo::SyncTable::Steps);
    CHECK(r.host.engine().lfos().params(1, 0).syncTable == model::lfo::SyncTable::Steps);

    REQUIRE(r.b().redo());
    r.run(4);
    CHECK(r.p().scenes[0].tracks[0].lfo.syncTable == model::lfo::SyncTable::Musical);
    CHECK(r.host.engine().lfos().params(0, 0).syncTable == model::lfo::SyncTable::Musical);
    CHECK(r.p().scenes[1].tracks[0].lfo.syncTable == model::lfo::SyncTable::Steps);
    CHECK(r.host.engine().lfos().params(1, 0).syncTable == model::lfo::SyncTable::Steps);
}

TEST_CASE("PR-F2: XyFx looperSpeed encoder steps across [-2.0x..+2.0x] without wedging and respects xParam",
          "[app][xyfx][pr-f2]")
{
    const int looperFx = engine::fxbank::xyIndexOf("LOOPER");
    REQUIRE(looperFx >= 0);

    XyRig r;
    r.run(4);
    REQUIRE(r.cmd("xyfx.effect", looperFx));
    REQUIRE(r.cmd("xyfx.looperSpeed", 50));
    r.run(4);

    app::GuiHost gui(r.b(), &r.host, "");
    REQUIRE(gui.shell().open("xyfx"));
    double now = 1000.0;
    gui::DrawList dl;
    gui.shell().frame(dl, now);
    gui.shell().state().sessionMemory.xyFx.advanced = true;

    auto* owner = dynamic_cast<gui::StripOwner*>(gui.shell().body());
    REQUIRE(owner != nullptr);
    const auto* spec = owner->stripSpec("xyfx.looperSpeed");
    REQUIRE(spec != nullptr);

    auto refresh = [&] {
        r.run(4);
        gui.shell().frame(dl, now += 16.0);
    };

    // Step up from 1.0x (50%) to +2.0x (100%).
    float prevRate = r.host.engine().xyFx().looperRate();
    CHECK(prevRate == Catch::Approx(1.0f));
    for (int step = 0; step < 5; ++step)
    {
        REQUIRE(owner->stripTurn(5, *spec, 10, false));
        refresh();
        const float rate = r.host.engine().xyFx().looperRate();
        CHECK(rate > prevRate);
        prevRate = rate;
    }
    CHECK(r.p().xyFx.y == Catch::Approx(1.0f));
    CHECK(prevRate == Catch::Approx(2.0f));

    // Must unwedge cleanly downward from +2.00x.
    REQUIRE(owner->stripTurn(5, *spec, -1, false));
    refresh();
    CHECK(r.p().xyFx.y == Catch::Approx(0.99f));
    CHECK(r.host.engine().xyFx().looperRate() < 2.0f);

    // Step down across the full range to -2.0x (0%).
    prevRate = r.host.engine().xyFx().looperRate();
    for (int step = 0; step < 9; ++step)
    {
        REQUIRE(owner->stripTurn(5, *spec, -10, false));
        refresh();
        const float rate = r.host.engine().xyFx().looperRate();
        CHECK(rate < prevRate);
        prevRate = rate;
    }
    REQUIRE(owner->stripTurn(5, *spec, -9, false));
    refresh();
    CHECK(r.p().xyFx.y == Catch::Approx(0.0f));
    CHECK(r.host.engine().xyFx().looperRate() == Catch::Approx(-2.0f));

    // Must unwedge cleanly upward from -2.00x.
    REQUIRE(owner->stripTurn(5, *spec, 1, false));
    refresh();
    CHECK(r.p().xyFx.y == Catch::Approx(0.01f));
    CHECK(r.host.engine().xyFx().looperRate() > -2.0f);

    // When xParam == kLooperSpeed, xyfx.looperSpeed updates p.xyFx.x instead of overwriting yParam/y.
    XyRig rx;
    rx.run(4);
    REQUIRE(rx.cmd("xyfx.effect", looperFx));
    REQUIRE(rx.cmd("xyfx.yParam", 5));
    REQUIRE(rx.cmd("xyfx.y", 25));
    REQUIRE(rx.cmd("xyfx.xParam", engine::fxbank::kLooperSpeed));
    rx.run(4);
    REQUIRE(rx.cmd("xyfx.looperSpeed", 75));
    rx.run(4);
    CHECK(rx.p().xyFx.xParam == engine::fxbank::kLooperSpeed);
    CHECK(rx.p().xyFx.x == Catch::Approx(0.75f));
    CHECK(rx.host.engine().xyFx().x() == Catch::Approx(0.75f));
    CHECK(rx.p().xyFx.yParam == 5);
    CHECK(rx.p().xyFx.y == Catch::Approx(0.25f));

    app::GuiHost guiX(rx.b(), &rx.host, "");
    REQUIRE(guiX.shell().open("xyfx"));
    double nowX = 2000.0;
    gui::DrawList dlX;
    guiX.shell().frame(dlX, nowX);
    guiX.shell().state().sessionMemory.xyFx.advanced = true;
    auto* ownerX = dynamic_cast<gui::StripOwner*>(guiX.shell().body());
    REQUIRE(ownerX != nullptr);
    const auto* specX = ownerX->stripSpec("xyfx.looperSpeed");
    REQUIRE(specX != nullptr);
    REQUIRE(ownerX->stripTurn(5, *specX, -5, false));
    rx.run(4);
    CHECK(rx.p().xyFx.x == Catch::Approx(0.70f));
    CHECK(rx.host.engine().xyFx().x() == Catch::Approx(0.70f));
    CHECK(rx.p().xyFx.yParam == 5);
    CHECK(rx.p().xyFx.y == Catch::Approx(0.25f));
}

TEST_CASE("PR-F2: LFO syncTable serialization round-trip and EngineSync replay", "[app][lfo][pr-f2]")
{
    const auto dir = scratch("lfo-sync");
    const auto bundle = dir / "LfoSync.sixteen";

    auto p = model::newProject();
    p->scenes[0].tracks[0].lfo.syncTable = model::lfo::SyncTable::Musical;

    REQUIRE(saveBundle(*p, bundle).ok());
    auto opened = openBundle(bundle);
    REQUIRE(opened.ok());
    CHECK(*opened.value().project == *p);

    LfoRig rig2(std::move(opened.value().project));
    rig2.run(8);
    CHECK(rig2.p().scenes[0].tracks[0].lfo.syncTable == model::lfo::SyncTable::Musical);
    CHECK(rig2.host.engine().lfos().params(0, 0).syncTable == model::lfo::SyncTable::Musical);
}
