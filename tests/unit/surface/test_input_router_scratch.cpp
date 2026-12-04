// C28 (surface::InputRouter): SHIFT + StripMode toggles perf.stripScratch() and updates Engine::ribbon(),
// while plain StripMode preserves the 4-mode wrap (Pitch -> Repeat -> User1 -> User2 -> Pitch).
#include "surface/InputRouter.h"

#include "base/rt/RealtimeContract.h"
#include "edit/CommandBus.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "model/RibbonLaw.h"
#include "surface/ShellPort.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <memory>
#include <vector>

using hal::Control;
using Kind = hal::ControlEvent::Kind;

namespace
{
struct MinimalShell final : surface::ShellPort
{
    void forward(const hal::ControlEvent&, double) override {}
    int selectedTrack() const override { return 0; }
    void selectTrack(int) override {}
    int shownBar() const override { return 0; }
    void showBar(int) override {}
    int stepEntry() const override { return 0; }
    void trackHit(int, double) override {}
    bool showing(surface::Destination) const override { return false; }
    void open(surface::Destination) override {}
    void back() override {}
    std::uint32_t captures() const override { return 0; }
    long long knobSteps(int) const override { return 0; }
    bool knobLockable(int) const override { return false; }
    void safeEject() override {}
    void exitToBootmenu() override {}
};

void processOneBlock(engine::Engine& e)
{
    std::vector<std::vector<float>> bufs(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames, 0.0f));
    std::array<float*, engine::Engine::kOutputs> out {};
    for (int c = 0; c < engine::Engine::kOutputs; ++c)
        out[static_cast<std::size_t>(c)] = bufs[static_cast<std::size_t>(c)].data();
    engine::AudioIO io;
    io.out = out.data();
    io.numOut = engine::Engine::kOutputs;
    io.frames = engine::kBlockFrames;
    base::rt::ScopedRealtimeThread rt;
    e.process(io);
}
} // namespace

TEST_CASE("InputRouter: SHIFT + StripMode toggles perf.stripScratch(), plain StripMode keeps 4-mode wrap",
          "[surface][ribbon][scratch]")
{
    auto engine = std::make_unique<engine::Engine>();
    engine->prepare(engine::EngineConfig {});
    engine::bridge::EngineBridge bridge(*engine);
    edit::CommandBus bus;
    domain::Performer perf(bus, &bridge);
    MinimalShell shell;
    surface::InputRouter router(perf, shell);

    double now = 1000.0;
    auto send = [&](Kind k, Control c) {
        hal::ControlEvent e;
        e.kind = k;
        e.control = c;
        router.handle(e, now += 10.0);
    };
    auto tap = [&](Control c) {
        send(Kind::Press, c);
        send(Kind::Release, c);
    };

    // Plain StripMode cycles Pitch -> Repeat -> User1 -> User2 -> Pitch without entering Scratch.
    REQUIRE(perf.stripMode() == static_cast<int>(model::ribbon::Mode::Pitch));
    REQUIRE_FALSE(perf.stripScratch());

    tap(Control::StripMode);
    CHECK(perf.stripMode() == static_cast<int>(model::ribbon::Mode::Repeat));
    CHECK_FALSE(perf.stripScratch());
    tap(Control::StripMode);
    CHECK(perf.stripMode() == static_cast<int>(model::ribbon::Mode::User1));
    CHECK_FALSE(perf.stripScratch());
    tap(Control::StripMode);
    CHECK(perf.stripMode() == static_cast<int>(model::ribbon::Mode::User2));
    CHECK_FALSE(perf.stripScratch());
    tap(Control::StripMode);
    CHECK(perf.stripMode() == static_cast<int>(model::ribbon::Mode::Pitch));
    CHECK_FALSE(perf.stripScratch());

    // SHIFT + StripMode enters Scratch and posts ControlId::RibbonMode to the engine.
    send(Kind::Press, Control::Shift);
    tap(Control::StripMode);
    send(Kind::Release, Control::Shift);
    CHECK(perf.stripScratch());
    CHECK(perf.stripMode() == static_cast<int>(model::ribbon::Mode::Scratch));
    processOneBlock(*engine);
    CHECK(engine->ribbon().mode() == engine::mod::RibbonMode::Scratch);

    // Plain StripMode while in Scratch returns to Pitch (4-mode wrap preserved).
    tap(Control::StripMode);
    CHECK_FALSE(perf.stripScratch());
    CHECK(perf.stripMode() == static_cast<int>(model::ribbon::Mode::Pitch));

    // SHIFT + StripMode toggles Scratch on then off back to Pitch.
    send(Kind::Press, Control::Shift);
    tap(Control::StripMode);
    CHECK(perf.stripScratch());
    tap(Control::StripMode);
    send(Kind::Release, Control::Shift);
    CHECK_FALSE(perf.stripScratch());
    CHECK(perf.stripMode() == static_cast<int>(model::ribbon::Mode::Pitch));
    processOneBlock(*engine);
    CHECK(engine->ribbon().mode() == engine::mod::RibbonMode::Pitch);
}
