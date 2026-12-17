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

// The XyFxScreen body layout (src/gui/screens/xyfx/XyFxScreen.cpp): canvas lpx rectangles.
constexpr gui::RectF kXyPad {32.0f, 160.0f, 560.0f, 464.0f};
constexpr gui::RectF kXyHold {624.0f, 252.0f, 136.0f, 48.0f};
constexpr gui::RectF kXyLatch {772.0f, 252.0f, 136.0f, 48.0f};
constexpr gui::RectF kXyStrip {920.0f, 252.0f, 136.0f, 48.0f};
constexpr gui::RectF kXyBypass {1068.0f, 252.0f, 172.0f, 48.0f};
constexpr gui::RectF kXyFxNext {1184.0f, 176.0f, 56.0f, 44.0f};

float centreX(const gui::RectF& r) { return r.x + r.w * 0.5f; }
float centreY(const gui::RectF& r) { return r.y + r.h * 0.5f; }

// A touch at a canvas point: the control vocabulary carries the logical 800 x 480 point.
hal::ControlEvent canvasTouch(float x, float y, std::int16_t value)
{
    hal::ControlEvent e {};
    e.kind = hal::ControlEvent::Kind::Touch;
    e.control = hal::Control::Screen;
    e.x = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
    e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
    e.value = value;
    return e;
}

bool hasText(const gui::DrawList& dl, std::string_view text)
{
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == text)
            return true;
    return false;
}

bool hasRect(const gui::DrawList& dl, gui::DrawCmd::Op op, const gui::RectF& rect)
{
    for (const auto& c : dl.commands())
        if (c.op == op && c.rect.x == rect.x && c.rect.y == rect.y && c.rect.w == rect.w && c.rect.h == rect.h)
            return true;
    return false;
}

// A tap on a body control: press outside the pad is passed through, release runs the tap action.
bool tap(gui::Widget& body, gui::UiContext& ctx, const gui::RectF& rect)
{
    const float x = centreX(rect), y = centreY(rect);
    body.handle(canvasTouch(x, y, gui::touch::kDown), ctx);
    return body.handle(canvasTouch(x, y, gui::touch::kUp), ctx);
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

TEST_CASE("XY FX screen: build() draws the 2D pad and controls; handle() drives the pad and the toggles",
          "[app][xyfx][endtoend][screen]")
{
    Rig r;
    r.run(4);

    app::GuiHost gui(r.bus, &r.host, "");
    REQUIRE(gui.shell().open("xyfx"));
    gui::DrawList shellDl;
    double now = 1000.0;
    gui.shell().frame(shellDl, now);
    REQUIRE(gui.shell().current().id == "xyfx");
    gui::Widget* body = gui.shell().body();
    REQUIRE(body != nullptr);

    const gui::TextMeasure measure {};
    gui::FocusState focus {};
    const gui::UiContext drawCtx {gui::tokens::dark, measure, now, focus};
    gui::UiContext inputCtx {gui::tokens::dark, measure, now, focus};

    // build(): a non-empty frame with the 2D pad and every control of the screen.
    gui::DrawList dl;
    body->build(dl, drawCtx);
    CHECK(! dl.commands().empty());
    CHECK(hasRect(dl, gui::DrawCmd::Op::Fill, kXyPad));
    CHECK(hasRect(dl, gui::DrawCmd::Op::Stroke, kXyPad));
    CHECK(hasText(dl, "X/Y PAD"));
    CHECK(hasText(dl, "X 50%   Y 50%"));
    CHECK(hasText(dl, "HOLD"));
    CHECK(hasText(dl, "LATCH"));
    CHECK(hasText(dl, "STRIP"));
    CHECK(hasText(dl, "BYPASS"));
    CHECK(hasText(dl, "01/22  FILTER"));

    // Touch down at the pad centre: xyfx.x / xyfx.y / xyfx.touch reach model, engine and view.
    CHECK(body->handle(canvasTouch(centreX(kXyPad), centreY(kXyPad), gui::touch::kDown), inputCtx));
    r.run(4);
    CHECK(r.p().xyFx.x == Catch::Approx(0.5f));
    CHECK(r.p().xyFx.y == Catch::Approx(0.5f));
    CHECK(r.host.engine().xyFx().x() == Catch::Approx(0.5f));
    CHECK(r.host.engine().xyFx().y() == Catch::Approx(0.5f));
    CHECK((r.host.engine().xyFx().engaged() || r.host.engine().xyFx().running()));
    CHECK(r.view<viewmodel::XyFxView>("xyfx").x == Catch::Approx(0.5f));
    CHECK(r.view<viewmodel::XyFxView>("xyfx").y == Catch::Approx(0.5f));
    CHECK(r.view<viewmodel::XyFxView>("xyfx").active);

    // Drag to the lower-left quarter of the pad: 25 % / 25 %.
    CHECK(body->handle(canvasTouch(172.0f, 508.0f, gui::touch::kDrag), inputCtx));
    r.run(4);
    CHECK(r.p().xyFx.x == Catch::Approx(0.25f));
    CHECK(r.p().xyFx.y == Catch::Approx(0.25f));
    CHECK(r.host.engine().xyFx().x() == Catch::Approx(0.25f));
    CHECK(r.host.engine().xyFx().y() == Catch::Approx(0.25f));
    gui::DrawList dlAfterDrag;
    body->build(dlAfterDrag, drawCtx);
    CHECK(hasText(dlAfterDrag, "X 25%   Y 25%"));

    // Release: xyfx.touch 0, the wet path ramps out.
    CHECK(body->handle(canvasTouch(172.0f, 508.0f, gui::touch::kUp), inputCtx));
    r.run(40);
    CHECK_FALSE(r.host.engine().xyFx().running());

    // Tapping the controls updates the model and Engine::xyFx(), and XyFxView shows it.
    CHECK(tap(*body, inputCtx, kXyBypass));
    r.run(4);
    CHECK(r.p().xyFx.bypassed);
    CHECK_FALSE(r.p().xyFx.active);
    CHECK(r.host.engine().xyFx().bypassed());
    CHECK(r.view<viewmodel::XyFxView>("xyfx").bypass);

    CHECK(tap(*body, inputCtx, kXyLatch));
    r.run(4);
    CHECK(r.p().xyFx.latch);
    CHECK(r.host.engine().xyFx().latch());
    CHECK(r.view<viewmodel::XyFxView>("xyfx").latch);

    CHECK(tap(*body, inputCtx, kXyHold));
    r.run(4);
    CHECK(r.p().xyFx.hold);
    CHECK(r.host.engine().xyFx().hold());
    CHECK(r.view<viewmodel::XyFxView>("xyfx").hold);

    CHECK(tap(*body, inputCtx, kXyStrip));
    r.run(4);
    CHECK(r.p().xyFx.stripEnabled);
    CHECK(r.host.engine().xyFx().stripEnabled());
    CHECK(r.view<viewmodel::XyFxView>("xyfx").strip);

    CHECK(tap(*body, inputCtx, kXyFxNext));
    r.run(4);
    CHECK(r.p().xyFx.effect == 1);
    CHECK(r.host.engine().xyFx().effect() == 1);
    CHECK(r.view<viewmodel::XyFxView>("xyfx").effect == 1);
    gui::DrawList dlAfterEffect;
    body->build(dlAfterEffect, drawCtx);
    CHECK(hasText(dlAfterEffect, "02/22  DELAY"));
}

TEST_CASE("XY FX end-to-end: Touch Strip at position 0 never disables Strip (Strip/StripTouch collision)",
          "[app][xyfx][endtoend][strip]")
{
    Rig r;
    r.run(4);
    REQUIRE(r.cmd("xyfx.strip", 1));
    r.run(4);
    REQUIRE(r.host.engine().xyFx().stripEnabled());
    REQUIRE(r.p().xyFx.stripEnabled);

    domain::Performer perf(r.bus, &r.host.bridge());
    perf.setXyFxStripActive(true);

    // Contact at position 0 used to arrive as XyField::Strip with value 0, turning Strip off.
    perf.strip(0, true);
    r.run(4);
    CHECK(r.host.engine().xyFx().stripEnabled());
    CHECK(r.p().xyFx.stripEnabled);
    CHECK(r.host.engine().xyFx().x() == Catch::Approx(0.0f));
    CHECK(r.host.engine().xyFx().y() == Catch::Approx(0.0f));

    perf.strip(0, false);
    r.run(4);
    CHECK(r.host.engine().xyFx().stripEnabled());
    CHECK(r.p().xyFx.stripEnabled);

    // An explicit Strip off still disables it: StripTouch must not have swallowed the toggle.
    REQUIRE(r.cmd("xyfx.strip", 0));
    r.run(4);
    CHECK_FALSE(r.host.engine().xyFx().stripEnabled());
    CHECK_FALSE(r.p().xyFx.stripEnabled);
}

TEST_CASE("XY FX end-to-end: bypass and latch replay through EngineSync::installProject into XyFxView",
          "[app][xyfx][endtoend][replay]")
{
    Rig r;
    r.run(4);
    REQUIRE(r.cmd("xyfx.bypass", 1));
    REQUIRE(r.cmd("xyfx.latch", 1));
    r.run(4);
    REQUIRE(r.p().xyFx.bypassed);
    REQUIRE(r.p().xyFx.latch);
    REQUIRE(r.host.engine().xyFx().bypassed());
    REQUIRE(r.host.engine().xyFx().latch());

    // Clear the live engine state behind the model's back, then replay the project.
    r.host.bridge().control(engine::bridge::ControlId::Xy, 0.0f, false,
                            static_cast<int>(engine::fxbank::XyField::Bypass));
    r.host.bridge().control(engine::bridge::ControlId::Xy, 0.0f, false,
                            static_cast<int>(engine::fxbank::XyField::Latch));
    r.run(4);
    REQUIRE_FALSE(r.host.engine().xyFx().bypassed());
    REQUIRE_FALSE(r.host.engine().xyFx().latch());

    r.host.sync().installProject(r.p());
    r.run(8);
    CHECK(r.host.engine().xyFx().bypassed());
    CHECK(r.host.engine().xyFx().latch());
    const auto& v = r.view<viewmodel::XyFxView>("xyfx");
    CHECK(v.bypass);
    CHECK(v.latch);
}
