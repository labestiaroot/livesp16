// Forensic E2E & layout tests for DeviceView ("device.fx", PR-TWL-04D):
//   - Layout invariants: 4 lpx grid, >= 44 lpx touch height, BodyTemplate::Full containment, above fxvis::kKnobTop,
//     pairwise zero overlap across toolbar, cards (cap 4 & cap 6), bypass dots, option cells, and visual zone.
//   - Offscreen 800x480 MemorySurface rendering across all 5 scopes (populated, bypassed, empty) + clean GuiHost::idle().
//   - Full wire-to-glass E2E flow via GuiHost + EngineHost + CommandBus: DEVICES button -> device.fx -> 5 scope tabs ->
//     card select -> 1-tap bypass -> move left/right with focus follow -> DEL -> sidechain picker -> AFS -> mixer.afs.
//   - Live SpectrumTap flow (1 kHz tone -> FxLiveView::spectrumValid == true & peak bin > 0.1f -> silence -> idle()).
//   - Visual adapters: autoFilterCurve (options[1] isolation & LADDER24 24 dB slope) & multiDecayCurve.
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "domain/FxEdits.h"
#include "edit/CommandBus.h"
#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/effects/visuals/VisualModel.h"
#include "model/InputCodes.h"
#include "model/Project.h"
#include "platform/shared/display/MemorySurface.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <string>
#include <vector>

namespace
{
bool overlaps(const gui::RectF& a, const gui::RectF& b) noexcept
{
    return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}

void tapRect(app::GuiHost& gui, const gui::RectF& r, double& nowMs)
{
    const int ptX = static_cast<int>(std::lround((r.x + r.w * 0.5f) / gui::touch::kToCanvas));
    const int ptY = static_cast<int>(std::lround((r.y + r.h * 0.5f) / gui::touch::kToCanvas));
    hal::TouchEvent down{.kind = hal::TouchEvent::Kind::Down, .x = ptX, .y = ptY, .finger = 0, .timeNs = 0};
    gui.touch(down, nowMs);
    nowMs += 10.0;
    hal::TouchEvent up{.kind = hal::TouchEvent::Kind::Up, .x = ptX, .y = ptY, .finger = 0, .timeNs = 0};
    gui.touch(up, nowMs);
    nowMs += 10.0;
}

void tapControl(app::GuiHost& gui, hal::Control c, double& nowMs, std::int16_t value = 127)
{
    hal::ControlEvent ev{};
    ev.kind = hal::ControlEvent::Kind::Press;
    ev.control = c;
    ev.value = value;
    ev.source = hal::kSourceKeyboard;
    gui.control(ev, nowMs);
    nowMs += 10.0;
    ev.kind = hal::ControlEvent::Kind::Release;
    ev.value = 0;
    gui.control(ev, nowMs);
    nowMs += 10.0;
}

void turnSelector(app::GuiHost& gui, int delta, double& nowMs)
{
    hal::ControlEvent ev{};
    ev.kind = hal::ControlEvent::Kind::Turn;
    ev.control = hal::Control::Selector;
    ev.value = static_cast<std::int16_t>(delta);
    ev.source = hal::kSourceKeyboard;
    gui.control(ev, nowMs);
    nowMs += 10.0;
}

std::uint64_t pixelSum(const platform::shared::MemorySurface& s) noexcept
{
    std::uint64_t sum = 0;
    const auto sz = s.size();
    for (int y = 0; y < sz.height; ++y)
        for (int x = 0; x < sz.width; ++x)
            sum += static_cast<std::uint64_t>(s.pixel(x, y));
    return sum;
}

void pumpEngine(app::EngineHost& engine, int blocks, float freqHz = 0.0f, float amp = 0.0f, int* samplePhase = nullptr)
{
    std::array<float, engine::kBlockFrames> inL{}, inR{};
    std::array<float, engine::kBlockFrames> outL{}, outR{};
    std::array<const float*, 2> ins{inL.data(), inR.data()};
    std::array<float*, 2> outs{outL.data(), outR.data()};
    hal::AudioIO io;
    io.inputs = ins;
    io.outputs = outs;
    io.frames = engine::kBlockFrames;
    const double sr = engine.engine().sampleRate() > 0.0 ? engine.engine().sampleRate() : 44100.0;
    const double w = 2.0 * std::numbers::pi * static_cast<double>(freqHz) / sr;
    int ph = samplePhase != nullptr ? *samplePhase : 0;
    for (int b = 0; b < blocks; ++b)
    {
        if (amp > 0.0f && freqHz > 0.0f)
        {
            for (int i = 0; i < engine::kBlockFrames; ++i, ++ph)
            {
                const float s = amp * static_cast<float>(std::sin(w * static_cast<double>(ph)));
                inL[static_cast<std::size_t>(i)] = s;
                inR[static_cast<std::size_t>(i)] = s;
            }
        }
        else
        {
            inL.fill(0.0f);
            inR.fill(0.0f);
        }
        engine.process(io);
    }
    if (samplePhase != nullptr)
        *samplePhase = ph;
    engine.collect();
}

void settleIdle(app::GuiHost& gui, app::EngineHost& engine, platform::shared::MemorySurface& surface, double& nowMs)
{
    for (int step = 0; step < 30; ++step)
    {
        pumpEngine(engine, 2);
        nowMs += 40.0;
        gui.frame(surface, nowMs);
        if (gui.idle())
            break;
    }
}
} // namespace

TEST_CASE("deviceView: layout geometry is 4 lpx aligned, >= 44 touch height, above kKnobTop, and non-overlapping",
          "[app][gui][deviceView][layout]")
{
    namespace L = gui::layout;
    namespace fxvis = gui::screens::fxvis;

    std::vector<gui::RectF> toolbarAndBody;
    for (int i = 0; i < 5; ++i)
        toolbarAndBody.push_back(L::deviceScopeBtnRect(i));
    toolbarAndBody.push_back(L::deviceMoveLeftRect);
    toolbarAndBody.push_back(L::deviceMoveRightRect);
    toolbarAndBody.push_back(L::deviceAddRect);
    toolbarAndBody.push_back(L::deviceDelRect);
    toolbarAndBody.push_back(L::deviceScRect);
    toolbarAndBody.push_back(L::deviceAfsRect);

    for (int col = 0; col < 6; ++col)
        toolbarAndBody.push_back(L::deviceOptionCellRect(col));
    toolbarAndBody.push_back(L::deviceVisualZone);

    for (const auto& r : toolbarAndBody)
    {
        CHECK(L::onGrid(r));
        CHECK(L::insideTemplate(gui::BodyTemplate::Full, r));
        CHECK(r.h >= 44.0f);
        CHECK(r.bottom() <= fxvis::kKnobTop);
    }

    for (int cap : {4, 6})
    {
        CAPTURE(cap);
        std::vector<gui::RectF> all = toolbarAndBody;
        for (int slot = 0; slot < cap; ++slot)
        {
            const auto card = L::deviceCardRect(cap, slot);
            const auto byp = L::deviceCardBypassRect(cap, slot);
            CHECK(L::onGrid(card));
            CHECK(L::onGrid(byp));
            CHECK(L::insideTemplate(gui::BodyTemplate::Full, card));
            CHECK(L::inside(card, byp));
            CHECK(card.h >= 44.0f);
            CHECK(byp.h >= 44.0f);
            CHECK(card.bottom() <= fxvis::kKnobTop);
            all.push_back(card);
        }
        for (std::size_t i = 0; i < all.size(); ++i)
            for (std::size_t j = i + 1; j < all.size(); ++j)
                CHECK_FALSE(overlaps(all[i], all[j]));
    }
}

TEST_CASE("deviceView: offscreen 800x480 rendering across all 5 scopes (populated, bypassed, empty) settles to idle()",
          "[app][gui][deviceView][idle]")
{
    app::EngineHost engine(2, 2, 44100.0);
    edit::CommandBus bus;
    bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });

    {
        auto p = model::newProject();
        p->scenes[0].tracks[0].insertFx[0].type = model::EffectType::StudioEq;
        p->scenes[0].tracks[0].insertFx[1].type = model::EffectType::StudioEq;
        p->scenes[0].tracks[0].insertFx[1].bypass = true; // bypassed slot
        p->scenes[0].bus.deviceChain[0].type = model::EffectType::MultiReverb;
        p->sendFx.type = model::EffectType::MultiDelay;
        p->sendBFx.type = model::EffectType::StudioEq;
        p->masterFx.type = model::EffectType::MasterLimiter;
        bus.replaceProject(std::move(p));
    }
    engine.sync().installProject(bus.project());
    pumpEngine(engine, 16);

    app::GuiHost gui{bus, &engine, std::string(APP_SOURCE_DIR) + "/resources/atlas"};
    platform::shared::MemorySurface surface({800, 480});
    double nowMs = 1000.0;

    REQUIRE(gui.frame(surface, nowMs));
    nowMs += 300.0;
    settleIdle(gui, engine, surface, nowMs);
    REQUIRE(gui.idle());

    // Open DeviceView via DEVICES (N) button in ContextBar v2.
    tapRect(gui, gui::layout::devicesBtn, nowMs);
    REQUIRE(gui.frame(surface, nowMs));
    REQUIRE(gui.shell().current().id == "device.fx");
    CHECK(pixelSum(surface) > 0u);

    // Populated unit 0 (Track StudioEq) settles cleanly to idle().
    settleIdle(gui, engine, surface, nowMs);
    CHECK(gui.idle());
    const auto drawnPop = gui.framesDrawn();
    pumpEngine(engine, 2);
    CHECK_FALSE(gui.frame(surface, nowMs + 20.0));
    CHECK(gui.idle());
    CHECK(gui.framesDrawn() == drawnPop);

    // Bypassed unit 1 (Track StudioEq bypassed) renders and settles to idle().
    tapRect(gui, gui::layout::deviceCardRect(6, 1), nowMs);
    REQUIRE(gui.frame(surface, nowMs));
    CHECK(pixelSum(surface) > 0u);
    settleIdle(gui, engine, surface, nowMs);
    CHECK(gui.idle());

    // Empty unit 2 (Track empty slot): tap opens SELECT FX grid, cancel back to device.fx on empty unit 2, idle().
    tapRect(gui, gui::layout::deviceCardRect(6, 2), nowMs);
    REQUIRE(gui.frame(surface, nowMs));
    CHECK(gui.shell().popupDepth() == 1);
    tapControl(gui, hal::Control::Back, nowMs);
    REQUIRE(gui.frame(surface, nowMs));
    CHECK(gui.shell().popupDepth() == 0);
    settleIdle(gui, engine, surface, nowMs);
    CHECK(gui.idle());

    // Cycle remaining 4 scopes (RCK, SND A, SND B, MST) at 800x480 and confirm clean idle() on each.
    for (int tabIdx : {1, 2, 3, 4})
    {
        CAPTURE(tabIdx);
        tapRect(gui, gui::layout::deviceScopeBtnRect(tabIdx), nowMs);
        REQUIRE(gui.frame(surface, nowMs));
        CHECK(gui.shell().current().id == "device.fx");
        CHECK(pixelSum(surface) > 0u);
        settleIdle(gui, engine, surface, nowMs);
        CHECK(gui.idle());
        const auto drawn = gui.framesDrawn();
        pumpEngine(engine, 2);
        CHECK_FALSE(gui.frame(surface, nowMs + 20.0));
        CHECK(gui.idle());
        CHECK(gui.framesDrawn() == drawn);
    }
}

TEST_CASE("deviceView: wire-to-glass E2E flow across scopes, card select, bypass, move, del, sidechain & AFS",
          "[app][gui][deviceView][e2e]")
{
    app::EngineHost engine(2, 2, 44100.0);
    edit::CommandBus bus;
    bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });

    {
        auto p = model::newProject();
        p->scenes[0].tracks[0].insertFx[0].type = model::EffectType::StudioEq;
        p->scenes[0].tracks[0].insertFx[1].type = model::EffectType::AutoFilter;
        p->scenes[0].bus.deviceChain[0].type = model::EffectType::Chorus;
        p->sendFx.type = model::EffectType::MultiDelay;
        p->sendBFx.type = model::EffectType::MultiReverb;
        p->masterFx.type = model::EffectType::MasterLimiter;
        bus.replaceProject(std::move(p));
    }
    engine.sync().installProject(bus.project());
    pumpEngine(engine, 8);

    app::GuiHost gui{bus, &engine, std::string(APP_SOURCE_DIR) + "/resources/atlas"};
    platform::shared::MemorySurface surface({800, 480});
    double nowMs = 1000.0;

    REQUIRE(gui.frame(surface, nowMs));
    nowMs += 300.0;
    gui.frame(surface, nowMs);

    // 1. Tap DEVICES (N) -> opens "device.fx".
    tapRect(gui, gui::layout::devicesBtn, nowMs);
    REQUIRE(gui.frame(surface, nowMs));
    REQUIRE(gui.shell().current().id == "device.fx");

    const auto readDv = [&]() {
        return static_cast<const gui::screens::DeviceSlotView*>(gui.router().view("fx.deviceSlot"));
    };

    // 2. Tap all 5 scope pills: TRK(2), RCK(1), SND A(3), SND B(4), MST(0).
    struct ScopeExpect
    {
        int btnIdx;
        int expectedScope;
    };
    for (const auto& se : {ScopeExpect{0, 2}, ScopeExpect{1, 1}, ScopeExpect{2, 3}, ScopeExpect{3, 4}, ScopeExpect{4, 0}})
    {
        tapRect(gui, gui::layout::deviceScopeBtnRect(se.btnIdx), nowMs);
        gui.frame(surface, nowMs);
        nowMs += 20.0;
        const auto* dv = readDv();
        REQUIRE(dv != nullptr);
        CHECK(dv->scope == se.expectedScope);
        CHECK(gui.shell().current().id == "device.fx");
    }

    // Return to Track scope (btn 0 -> scope 2) for chain interactions.
    tapRect(gui, gui::layout::deviceScopeBtnRect(0), nowMs);
    gui.frame(surface, nowMs);
    nowMs += 20.0;
    REQUIRE(readDv()->scope == 2);
    REQUIRE(readDv()->unit == 0);
    REQUIRE(readDv()->slot.effect == "studioEq");

    // 3. Tap populated card 1 (AutoFilter) -> device.selectUnit staying on device.fx.
    tapRect(gui, gui::layout::deviceCardRect(6, 1), nowMs);
    gui.frame(surface, nowMs);
    nowMs += 20.0;
    REQUIRE(gui.shell().current().id == "device.fx");
    REQUIRE(readDv() != nullptr);
    CHECK(readDv()->unit == 1);
    CHECK(readDv()->slot.effect == "autoFilter");
    CHECK_FALSE(readDv()->slot.bypass);

    // 4. Tap 1-tap bypass dot on card 1 -> toggles bypass without leaving device.fx.
    tapRect(gui, gui::layout::deviceCardBypassRect(6, 1), nowMs);
    gui.frame(surface, nowMs);
    nowMs += 20.0;
    CHECK(gui.shell().current().id == "device.fx");
    CHECK(readDv()->slot.bypass);
    CHECK(bus.project().scenes[0].tracks[0].insertFx[1].bypass);

    tapRect(gui, gui::layout::deviceCardBypassRect(6, 1), nowMs);
    gui.frame(surface, nowMs);
    nowMs += 20.0;
    CHECK_FALSE(readDv()->slot.bypass);

    // 5. Tap move-left (<) -> moves AutoFilter 1 -> 0 and dv->unit follows to 0; then move-right (>) -> 0 -> 1.
    tapRect(gui, gui::layout::deviceMoveLeftRect, nowMs);
    gui.frame(surface, nowMs);
    nowMs += 20.0;
    CHECK(readDv()->unit == 0);
    CHECK(readDv()->slot.effect == "autoFilter");
    CHECK(bus.project().scenes[0].tracks[0].insertFx[0].type == model::EffectType::AutoFilter);
    CHECK(bus.project().scenes[0].tracks[0].insertFx[1].type == model::EffectType::StudioEq);

    tapRect(gui, gui::layout::deviceMoveRightRect, nowMs);
    gui.frame(surface, nowMs);
    nowMs += 20.0;
    CHECK(readDv()->unit == 1);
    CHECK(readDv()->slot.effect == "autoFilter");
    CHECK(bus.project().scenes[0].tracks[0].insertFx[0].type == model::EffectType::StudioEq);
    CHECK(bus.project().scenes[0].tracks[0].insertFx[1].type == model::EffectType::AutoFilter);

    // 6. Sidechain picker button -> opens SIDECHAIN SOURCE list popup; self-sidechain (TRACK 1) is cleanly refused,
    // then selecting TRACK 2 sets dv->sidechainKind == 1 && dv->sidechainIndex == 1.
    tapRect(gui, gui::layout::deviceScRect, nowMs);
    gui.frame(surface, nowMs);
    nowMs += 20.0;
    REQUIRE(gui.shell().popupDepth() == 1);
    turnSelector(gui, 1, nowMs); // move from NONE (0) to TRACK 1 (1, self-sidechain)
    tapControl(gui, hal::Control::SelectorPush, nowMs);
    gui.frame(surface, nowMs);
    nowMs += 20.0;
    CHECK(gui.shell().popupDepth() == 0);
    CHECK(readDv()->sidechainKind == 0); // self-sidechain refused without mutating model

    tapRect(gui, gui::layout::deviceScRect, nowMs);
    gui.frame(surface, nowMs);
    nowMs += 20.0;
    REQUIRE(gui.shell().popupDepth() == 1);
    turnSelector(gui, 1, nowMs); // NONE (0) -> TRACK 1 (1)
    turnSelector(gui, 1, nowMs); // TRACK 1 (1) -> TRACK 2 (2)
    tapControl(gui, hal::Control::SelectorPush, nowMs);
    gui.frame(surface, nowMs);
    nowMs += 20.0;
    CHECK(gui.shell().popupDepth() == 0);
    CHECK(readDv()->sidechainKind == 1);
    CHECK(readDv()->sidechainIndex == 1);

    // 7. Tap DEL -> removes AutoFilter at unit 1.
    tapRect(gui, gui::layout::deviceDelRect, nowMs);
    gui.frame(surface, nowMs);
    nowMs += 20.0;
    CHECK(bus.project().scenes[0].tracks[0].insertFx[1].type == model::EffectType::Off);
    CHECK(gui::screens::fxIsNone(readDv()->slot.effect));

    // 8. Tap AFS -> opens "mixer.afs".
    tapRect(gui, gui::layout::deviceAfsRect, nowMs);
    gui.frame(surface, nowMs);
    nowMs += 20.0;
    CHECK(gui.shell().current().id == "mixer.afs");
}

TEST_CASE("deviceView: live SpectrumTap feeds StudioEq spectrum bars on 1 kHz tone and returns idle on silence",
          "[app][gui][deviceView][spectrum]")
{
    app::EngineHost engine(2, 2, 44100.0);
    edit::CommandBus bus;
    bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });

    {
        auto p = model::newProject();
        p->scenes[0].tracks[0].type = model::TrackType::Thru;
        p->scenes[0].tracks[0].inputSource = model::input::kCodeLine;
        p->scenes[0].tracks[0].volume = 100;
        p->scenes[0].tracks[0].insertFx[0].type = model::EffectType::StudioEq;
        bus.replaceProject(std::move(p));
    }
    engine.sync().installProject(bus.project());
    pumpEngine(engine, 16); // install SceneImage & adopt OnDemand StudioEq instance

    app::GuiHost gui{bus, &engine, std::string(APP_SOURCE_DIR) + "/resources/atlas"};
    platform::shared::MemorySurface surface({800, 480});
    double nowMs = 1000.0;

    REQUIRE(gui.frame(surface, nowMs));
    nowMs += 300.0;
    gui.frame(surface, nowMs);

    // Open DeviceView on Track 0 unit 0 (StudioEq) so EffectPanel issues fx.meter for globalSlot 0.
    tapRect(gui, gui::layout::devicesBtn, nowMs);
    REQUIRE(gui.frame(surface, nowMs));
    REQUIRE(gui.shell().current().id == "device.fx");
    nowMs += 300.0;
    pumpEngine(engine, 4);
    gui.frame(surface, nowMs);

    // Pump 1 kHz audio through EngineHost while stepping GuiHost frames.
    int samplePhase = 0;
    const gui::screens::FxLiveView* live = nullptr;
    for (int f = 0; f < 6; ++f)
    {
        pumpEngine(engine, 8, 1000.0f, 0.5f, &samplePhase);
        nowMs += 20.0;
        gui.frame(surface, nowMs);
        live = static_cast<const gui::screens::FxLiveView*>(gui.router().view("fx.live"));
    }
    REQUIRE(live != nullptr);
    REQUIRE(live->valid);
    CHECK(live->spectrumValid);
    float peakBin = 0.0f;
    for (float v : live->spectrum)
        peakBin = std::max(peakBin, v);
    CHECK(peakBin > 0.1f);

    // Return input to silence: smoothed spectrum decays to silence, spectrumValid drops to false, GuiHost settles idle().
    for (int f = 0; f < 45; ++f)
    {
        pumpEngine(engine, 4, 0.0f, 0.0f);
        nowMs += 40.0;
        gui.frame(surface, nowMs);
    }
    live = static_cast<const gui::screens::FxLiveView*>(gui.router().view("fx.live"));
    REQUIRE(live != nullptr);
    CHECK_FALSE(live->spectrumValid);

    settleIdle(gui, engine, surface, nowMs);
    CHECK(gui.idle());
    const auto drawnAtIdle = gui.framesDrawn();
    pumpEngine(engine, 2, 0.0f, 0.0f);
    CHECK_FALSE(gui.frame(surface, nowMs + 20.0));
    CHECK(gui.idle());
    CHECK(gui.framesDrawn() == drawnAtIdle);
}

TEST_CASE("deviceView: autoFilterCurve and multiDecayCurve adapters and visual renderers",
          "[app][gui][deviceView][visual]")
{
    namespace fxvis = gui::screens::fxvis;

    // autoFilterCurve: LFO option (options[1]) must not corrupt slopeDb; LADDER24 (options[0] == 4) sets 24 dB/oct.
    const auto afAdapter = fxvis::visualAdapter("autoFilterCurve");
    REQUIRE(afAdapter != nullptr);
    auto afVis = fxvis::makeFxVisual("autoFilterCurve", gui::layout::deviceVisualZone);
    REQUIRE(afVis != nullptr);
    CHECK(afVis->kind() == "filterCurve");

    fxvis::VisualInputs in{};
    in.knob01 = {0.5f, 0.4f, 0.25f, 0.0f, 0.3f, 1.0f};
    in.options = {0, 1, 0, -1}; // LP12 + LFO Triangle (options[1] == 1 must NOT become 24 dB slope!)
    fxvis::VisualModel m{};
    afAdapter(in, m);
    CHECK(m.filterType == 0);
    CHECK(m.slopeDb == 12);

    in.options = {1, 2, 0, -1}; // HP12
    afAdapter(in, m);
    CHECK(m.filterType == 1);
    CHECK(m.slopeDb == 12);

    in.options = {2, 0, 0, -1}; // BP12
    afAdapter(in, m);
    CHECK(m.filterType == 2);
    CHECK(m.slopeDb == 12);

    in.options = {3, 0, 0, -1}; // NOTCH
    afAdapter(in, m);
    CHECK(m.filterType == 2);
    CHECK(m.slopeDb == 12);

    in.options = {4, 3, 1, -1}; // LADDER24 -> 24 dB low-pass
    afAdapter(in, m);
    CHECK(m.filterType == 0);
    CHECK(m.slopeDb == 24);
    CHECK(afVis->setModel(m));

    // multiDecayCurve: decay -> lengthFraction, preDelay -> preDelayFraction, damping -> damping.
    const auto mdAdapter = fxvis::visualAdapter("multiDecayCurve");
    REQUIRE(mdAdapter != nullptr);
    auto mdVis = fxvis::makeFxVisual("multiDecayCurve", gui::layout::deviceVisualZone);
    REQUIRE(mdVis != nullptr);
    CHECK(mdVis->kind() == "decayCurve");

    fxvis::VisualInputs mdIn{};
    mdIn.knob01 = {0.8f, 0.5f, 0.4f, 0.5f, 0.3f, 0.5f};
    fxvis::VisualModel mdModel{};
    mdAdapter(mdIn, mdModel);
    CHECK(mdModel.lengthFraction == Catch::Approx(0.1f + 0.9f * 0.8f));
    CHECK(mdModel.preDelayFraction == Catch::Approx(0.5f * 0.2f));
    CHECK(mdModel.damping == Catch::Approx(0.4f));
    CHECK(mdVis->setModel(mdModel));
}
