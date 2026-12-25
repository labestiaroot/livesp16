// Forensic E2E & layout tests for DeviceView ("device.fx", PR-TWL-04D):
//   - Layout invariants: 4 lpx grid, >= 44 lpx touch height, BodyTemplate::Full containment, above fxvis::kKnobTop,
//     pairwise zero overlap across toolbar, cards (cap 4 & cap 6), bypass dots, option cells, and visual zone.
//   - Offscreen 800x480 MemorySurface rendering across all 5 scopes (populated, bypassed, empty) + clean
//   GuiHost::idle().
//   - Full wire-to-glass E2E flow via GuiHost + EngineHost + CommandBus: DEVICES button -> device.fx -> 5 scope tabs ->
//     card select -> 1-tap bypass -> move left/right with focus follow -> DEL -> sidechain picker -> AFS -> mixer.afs.
//   - Live SpectrumTap flow (1 kHz tone -> FxLiveView::spectrumValid == true & peak bin > 0.1f -> silence -> idle()).
//   - Visual adapters: autoFilterCurve (options[1] isolation & LADDER24 24 dB slope) & multiDecayCurve.
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "domain/FxEdits.h"
#include "edit/CommandBus.h"
#include "engine/fx/FxSlotState.h"
#include "gui/core/Layout.h"
#include "gui/core/Touch.h"
#include "gui/popups/FxSelectView.h"
#include "gui/render/DrawList.h"
#include "gui/screens/Screens.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/effects/visuals/VisualDraw.h"
#include "gui/screens/effects/visuals/VisualModel.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/theme/Theme.h"
#include "model/InputCodes.h"
#include "model/Project.h"
#include "platform/shared/display/MemorySurface.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>
#include <numbers>
#include <string>
#include <string_view>
#include <vector>

namespace
{
bool overlaps(const gui::RectF& a, const gui::RectF& b) noexcept
{
    return a.x < b.x + b.w && b.x < a.x + a.w && a.y < b.y + b.h && b.y < a.y + a.h;
}

constexpr gui::RectF kD2DevScopeTab(int i) noexcept
{
    return {16.0f + 112.0f * static_cast<float>(i), 128.0f, 108.0f, 40.0f};
}
constexpr gui::RectF kD2DevMoveLeft{584.0f, 128.0f, 44.0f, 36.0f};
constexpr gui::RectF kD2DevMoveRight{632.0f, 128.0f, 44.0f, 36.0f};
constexpr gui::RectF kD2DevAdd{684.0f, 128.0f, 88.0f, 36.0f};
constexpr gui::RectF kD2DevDel{780.0f, 128.0f, 64.0f, 36.0f};
constexpr gui::RectF kD2DevSc{852.0f, 128.0f, 212.0f, 36.0f};
constexpr gui::RectF kD2DevScTap{1068.0f, 128.0f, 84.0f, 36.0f};
constexpr gui::RectF kD2DevAfs{1160.0f, 128.0f, 104.0f, 36.0f};
constexpr gui::RectF kD2DevCard(int capacity, int slot) noexcept
{
    if (capacity <= 4)
        return {24.0f + 312.0f * static_cast<float>(slot), 176.0f, 296.0f, 52.0f};
    return {24.0f + 208.0f * static_cast<float>(slot), 176.0f, 192.0f, 52.0f};
}
constexpr gui::RectF kD2DevCardBypass(int capacity, int slot) noexcept
{
    const auto card = kD2DevCard(capacity, slot);
    return {card.x + card.w - 48.0f, 180.0f, 44.0f, 44.0f};
}
constexpr gui::RectF kD2DevOption(int col) noexcept
{
    return {24.0f + 208.0f * static_cast<float>(col), 240.0f, 192.0f, 60.0f};
}

constexpr gui::RectF kD2MatrixTrack0Slot0{208.0f, 208.0f, 168.0f, 44.0f};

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

    // PR-D2 D-03/D-06: BUSES (N) button in ContextBar opens device.matrix; tapping Track 1 Slot 0 opens device.fx.
    tapRect(gui, gui::layout::busesBtn, nowMs);
    REQUIRE(gui.frame(surface, nowMs));
    REQUIRE(gui.shell().current().id == "device.matrix");
    tapRect(gui, kD2MatrixTrack0Slot0, nowMs);
    REQUIRE(gui.frame(surface, nowMs += 20.0));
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
    tapRect(gui, kD2DevCard(base::kTrackChainMax, 1), nowMs);
    REQUIRE(gui.frame(surface, nowMs));
    CHECK(pixelSum(surface) > 0u);
    settleIdle(gui, engine, surface, nowMs);
    CHECK(gui.idle());

    // Empty unit 2 (Track empty slot): tap opens SELECT FX grid, cancel back to device.fx on empty unit 2, idle().
    tapRect(gui, kD2DevCard(base::kTrackChainMax, 2), nowMs);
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
        tapRect(gui, kD2DevScopeTab(tabIdx), nowMs);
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

    // 1. Tap BUSES (N) -> opens "device.matrix"; tap Track 1 Slot 0 -> opens "device.fx".
    tapRect(gui, gui::layout::busesBtn, nowMs);
    REQUIRE(gui.frame(surface, nowMs));
    REQUIRE(gui.shell().current().id == "device.matrix");
    tapRect(gui, kD2MatrixTrack0Slot0, nowMs);
    REQUIRE(gui.frame(surface, nowMs += 20.0));
    REQUIRE(gui.shell().current().id == "device.fx");

    const auto readDv = [&]()
    { return static_cast<const gui::screens::DeviceSlotView*>(gui.router().view("fx.deviceSlot")); };

    // 2. Tap all 5 FolderTabs scope tabs: TRK(2), RCK(1), SND A(3), SND B(4), MST(0).
    struct ScopeExpect
    {
        int btnIdx;
        int expectedScope;
    };
    for (const auto& se :
         {ScopeExpect{0, 2}, ScopeExpect{1, 1}, ScopeExpect{2, 3}, ScopeExpect{3, 4}, ScopeExpect{4, 0}})
    {
        tapRect(gui, kD2DevScopeTab(se.btnIdx), nowMs);
        gui.frame(surface, nowMs);
        nowMs += 20.0;
        const auto* dv = readDv();
        REQUIRE(dv != nullptr);
        CHECK(dv->scope == se.expectedScope);
        CHECK(gui.shell().current().id == "device.fx");
    }

    // Return to Track scope (btn 0 -> scope 2) for chain interactions.
    tapRect(gui, kD2DevScopeTab(0), nowMs);
    gui.frame(surface, nowMs);
    nowMs += 20.0;
    REQUIRE(readDv()->scope == 2);
    REQUIRE(readDv()->unit == 0);
    REQUIRE(readDv()->slot.effect == "studioEq");

    // 3. Tap populated card 1 (AutoFilter) -> device.selectUnit staying on device.fx.
    tapRect(gui, kD2DevCard(base::kTrackChainMax, 1), nowMs);
    gui.frame(surface, nowMs);
    nowMs += 20.0;
    REQUIRE(gui.shell().current().id == "device.fx");
    REQUIRE(readDv() != nullptr);
    CHECK(readDv()->unit == 1);
    CHECK(readDv()->slot.effect == "autoFilter");
    CHECK_FALSE(readDv()->slot.bypass);

    // 4. Tap 1-tap bypass dot on card 1 -> toggles bypass without leaving device.fx.
    tapRect(gui, kD2DevCardBypass(base::kTrackChainMax, 1), nowMs);
    gui.frame(surface, nowMs);
    nowMs += 20.0;
    CHECK(gui.shell().current().id == "device.fx");
    CHECK(readDv()->slot.bypass);
    CHECK(bus.project().scenes[0].tracks[0].insertFx[1].bypass);

    tapRect(gui, kD2DevCardBypass(base::kTrackChainMax, 1), nowMs);
    gui.frame(surface, nowMs);
    nowMs += 20.0;
    CHECK_FALSE(readDv()->slot.bypass);

    // 5. Tap move-left (<) -> moves AutoFilter 1 -> 0 and dv->unit follows to 0; then move-right (>) -> 0 -> 1.
    tapRect(gui, kD2DevMoveLeft, nowMs);
    gui.frame(surface, nowMs);
    nowMs += 20.0;
    CHECK(readDv()->unit == 0);
    CHECK(readDv()->slot.effect == "autoFilter");
    CHECK(bus.project().scenes[0].tracks[0].insertFx[0].type == model::EffectType::AutoFilter);
    CHECK(bus.project().scenes[0].tracks[0].insertFx[1].type == model::EffectType::StudioEq);

    tapRect(gui, kD2DevMoveRight, nowMs);
    gui.frame(surface, nowMs);
    nowMs += 20.0;
    CHECK(readDv()->unit == 1);
    CHECK(readDv()->slot.effect == "autoFilter");
    CHECK(bus.project().scenes[0].tracks[0].insertFx[0].type == model::EffectType::StudioEq);
    CHECK(bus.project().scenes[0].tracks[0].insertFx[1].type == model::EffectType::AutoFilter);

    // 6. Sidechain picker button -> opens SIDECHAIN SOURCE list popup; self-sidechain (TRACK T01) is cleanly refused,
    // then selecting TRACK T02 sets dv->sidechainKind == 1 && dv->sidechainIndex == 1, and SC TAP cycles
    // POST (0) -> PRE (1) -> POST-FX (2) -> POST (0) preserving kind/index/rack.
    tapRect(gui, kD2DevSc, nowMs);
    gui.frame(surface, nowMs);
    nowMs += 20.0;
    REQUIRE(gui.shell().popupDepth() == 1);
    turnSelector(gui, 1, nowMs); // move from OFF (0) to TRACK T01 (1, self-sidechain)
    tapControl(gui, hal::Control::SelectorPush, nowMs);
    gui.frame(surface, nowMs);
    nowMs += 20.0;
    CHECK(gui.shell().popupDepth() == 0);
    CHECK(readDv()->sidechainKind == 0); // self-sidechain refused without mutating model

    tapRect(gui, kD2DevSc, nowMs);
    gui.frame(surface, nowMs);
    nowMs += 20.0;
    REQUIRE(gui.shell().popupDepth() == 1);
    turnSelector(gui, 1, nowMs); // OFF (0) -> TRACK T01 (1)
    turnSelector(gui, 1, nowMs); // TRACK T01 (1) -> TRACK T02 (2)
    tapControl(gui, hal::Control::SelectorPush, nowMs);
    gui.frame(surface, nowMs);
    nowMs += 20.0;
    CHECK(gui.shell().popupDepth() == 0);
    CHECK(readDv()->sidechainKind == 1);
    CHECK(readDv()->sidechainIndex == 1);
    CHECK(readDv()->sidechainTap == 0);

    tapRect(gui, kD2DevScTap, nowMs);
    gui.frame(surface, nowMs);
    nowMs += 20.0;
    CHECK(readDv()->sidechainKind == 1);
    CHECK(readDv()->sidechainIndex == 1);
    CHECK(readDv()->sidechainRack == -1);
    CHECK(readDv()->sidechainTap == 1);

    tapRect(gui, kD2DevScTap, nowMs);
    gui.frame(surface, nowMs);
    nowMs += 20.0;
    CHECK(readDv()->sidechainTap == 2);

    tapRect(gui, kD2DevScTap, nowMs);
    gui.frame(surface, nowMs);
    nowMs += 20.0;
    CHECK(readDv()->sidechainKind == 1);
    CHECK(readDv()->sidechainIndex == 1);
    CHECK(readDv()->sidechainTap == 0);

    // 7. Tap DEL -> removes AutoFilter at unit 1.
    tapRect(gui, kD2DevDel, nowMs);
    gui.frame(surface, nowMs);
    nowMs += 20.0;
    CHECK(bus.project().scenes[0].tracks[0].insertFx[1].type == model::EffectType::Off);
    CHECK(gui::screens::fxIsNone(readDv()->slot.effect));

    // 8. Tap AFS -> opens "mixer.afs".
    tapRect(gui, kD2DevAfs, nowMs);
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

    // Open DeviceView via BUSES -> device.matrix -> Track 1 Slot 0 (StudioEq) so EffectPanel issues fx.meter for
    // globalSlot 0.
    tapRect(gui, gui::layout::busesBtn, nowMs);
    REQUIRE(gui.frame(surface, nowMs));
    REQUIRE(gui.shell().current().id == "device.matrix");
    tapRect(gui, kD2MatrixTrack0Slot0, nowMs);
    REQUIRE(gui.frame(surface, nowMs += 20.0));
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

    // Return input to silence: smoothed spectrum decays to silence, spectrumValid drops to false, GuiHost settles
    // idle().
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
    REQUIRE(afVis->setModel(m));
    const gui::TextMeasure visMeasure{};
    gui::FocusState visFocus{};
    const gui::UiContext visCtx{gui::tokens::dark, visMeasure, 0.0, visFocus};
    const auto filterYAtFreq = [&](const fxvis::VisualModel& vm, float freqHz)
    {
        gui::DrawList vdl;
        afVis->build(vdl, visCtx);
        const auto graph = fxvis::layout::responseGraphRect(gui::layout::deviceVisualZone);
        const float x0 = graph.x;
        const float x1 = graph.right();
        const float targetX = fxvis::logX(freqHz, x0, x1);
        const std::uint32_t fillArgb = fxvis::ink(vm, visCtx.palette, 0.14f);
        float bestDist = std::numeric_limits<float>::max();
        float bestY = std::numeric_limits<float>::quiet_NaN();
        for (const auto& c : vdl.commands())
        {
            if (c.op != gui::DrawCmd::Op::Fill || c.argb != fillArgb)
                continue;
            if (c.rect.x < x0 - 1.0f || c.rect.right() > x1 + 1.0f || c.rect.w <= 0.0f)
                continue;
            const float d = std::abs((c.rect.x + c.rect.w * 0.5f) - targetX);
            if (d < bestDist)
            {
                bestDist = d;
                bestY = c.rect.y;
            }
        }
        REQUIRE(std::isfinite(bestY));
        return bestY;
    };
    const float bpfLowY = filterYAtFreq(m, 40.0f);
    const float bpfCutY = filterYAtFreq(m, m.cutoffHz);
    const float bpfHighY = filterYAtFreq(m, 12000.0f);
    CHECK(bpfCutY < bpfLowY - 25.0f);
    CHECK(bpfCutY < bpfHighY - 25.0f);

    in.options = {3, 0, 0, -1}; // NOTCH -> filterType == 4 (BUG-12)
    afAdapter(in, m);
    CHECK(m.filterType == 4);
    CHECK(m.slopeDb == 12);
    REQUIRE(afVis->setModel(m));
    const float notchLowY = filterYAtFreq(m, 40.0f);
    const float notchCutY = filterYAtFreq(m, m.cutoffHz);
    const float notchHighY = filterYAtFreq(m, 12000.0f);
    CHECK(notchCutY > notchLowY + 25.0f);
    CHECK(notchCutY > notchHighY + 25.0f);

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

TEST_CASE(
    "deviceView: BUG-05 focused track state, device.openDefault reset, and all chain commands operate on focused track",
    "[app][gui][deviceView][bug-05]")
{
    app::EngineHost engine(2, 2, 44100.0);
    edit::CommandBus bus;
    bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });

    {
        auto p = model::newProject();
        p->scenes[0].tracks[0].chainSlot(0).type = model::EffectType::Reverb;
        p->scenes[0].tracks[2].chainSlot(0).type = model::EffectType::MultiDelay;
        p->scenes[0].tracks[4].chainSlot(0).type = model::EffectType::StudioEq;
        p->scenes[0].tracks[4].chainSlot(1).type = model::EffectType::AutoFilter;
        p->scenes[0].tracks[4].chainSlot(2).type = model::EffectType::Chorus;
        p->sendFx.type = model::EffectType::MultiDelay;
        bus.replaceProject(std::move(p));
    }
    engine.sync().installProject(bus.project());

    app::GuiHost gui{bus, &engine, std::string(APP_SOURCE_DIR) + "/resources/atlas"};
    platform::shared::MemorySurface surface({800, 480});
    double nowMs = 1000.0;
    REQUIRE(gui.frame(surface, nowMs));

    const auto readChain = [&]()
    { return static_cast<const gui::screens::DeviceChainView*>(gui.router().view("device.chain")); };
    const auto readDv = [&]()
    { return static_cast<const gui::screens::DeviceSlotView*>(gui.router().view("fx.deviceSlot")); };
    const auto* sel = static_cast<const gui::popups::FxSelectView*>(gui.router().view("fx.select"));
    REQUIRE(sel != nullptr);
    int phaserChoice = -1, flangerChoice = -1;
    for (std::size_t i = 0; i < sel->insert.size(); ++i)
    {
        if (sel->insert[i].icon == "phaser")
            phaserChoice = static_cast<int>(i);
        else if (sel->insert[i].icon == "flanger")
            flangerChoice = static_cast<int>(i);
    }
    REQUIRE(phaserChoice > 0);
    REQUIRE(flangerChoice > 0);

    // Focus Track 4 (1-based 5) and open DeviceView via devices.open (which invokes device.openDefault).
    gui.shell().selectTrack(5);
    REQUIRE(gui.router().command({"devices.open", 0, 0, 0}));
    REQUIRE(gui.shell().current().id == "device.fx");
    REQUIRE(gui.frame(surface, nowMs += 20.0));

    const auto* chain = readChain();
    REQUIRE(chain != nullptr);
    CHECK(chain->scopes[2].slots[0].effect == "studioEq");
    CHECK(chain->scopes[2].slots[1].effect == "autoFilter");
    CHECK(chain->scopes[2].slots[2].effect == "chorus");

    const auto* dv = readDv();
    REQUIRE(dv != nullptr);
    CHECK(dv->scope == 2);
    CHECK(dv->bus == 4);
    CHECK(dv->unit == 0);
    CHECK(dv->slot.effect == "studioEq");

    // 1. toggleDeviceBypass operates on Track 4, leaving Track 0 untouched.
    REQUIRE(gui.router().command({"device.toggleBypass", 2, 0, 0}));
    CHECK(bus.project().scenes[0].tracks[4].chainSlot(0).bypass);
    CHECK_FALSE(bus.project().scenes[0].tracks[0].chainSlot(0).bypass);

    // 2. selectDeviceFx operates on Track 4 unit 2 (replacing Chorus with Phaser).
    REQUIRE(gui.router().command({"device.select", 2, 2, phaserChoice}));
    CHECK(bus.project().scenes[0].tracks[4].chainSlot(2).type == model::EffectType::Phaser);
    CHECK(bus.project().scenes[0].tracks[0].chainSlot(2).type == model::EffectType::Off);

    // Free unit 2 before inserting into the 3-slot Track chain.
    REQUIRE(gui.router().command({"device.remove", 2, 2, 0}));
    CHECK(bus.project().scenes[0].tracks[4].chainSlot(2).type == model::EffectType::Off);

    // 3. insertDeviceFx inserts at Track 4 unit 1 (shifting AutoFilter -> 2).
    REQUIRE(gui.router().command({"device.insert", 2, 1, flangerChoice}));
    CHECK(bus.project().scenes[0].tracks[4].chainSlot(1).type == model::EffectType::Flanger);
    CHECK(bus.project().scenes[0].tracks[4].chainSlot(2).type == model::EffectType::AutoFilter);
    CHECK(bus.project().scenes[0].tracks[0].chainSlot(1).type == model::EffectType::Off);

    // 4. device.move operates on Track 4 (unit 1 -> unit 2).
    REQUIRE(gui.router().command({"device.move", 2, 1, 2}));
    CHECK(bus.project().scenes[0].tracks[4].chainSlot(1).type == model::EffectType::AutoFilter);
    CHECK(bus.project().scenes[0].tracks[4].chainSlot(2).type == model::EffectType::Flanger);
    CHECK(readDv()->unit == 2);

    // 5. setDeviceSidechain operates on Track 4 unit 0 (sidechain from Track 1: kind=1, idx=0, rackPlusOne=1).
    const int scPacked = 1 + (0 * base::kTracks) + (1 * 4096);
    REQUIRE(gui.router().command({"device.setSidechain", 2, 0, scPacked}));
    CHECK(bus.project().scenes[0].tracks[4].chainSlot(0).sidechain.kind == model::BusKind::Track);
    CHECK(bus.project().scenes[0].tracks[4].chainSlot(0).sidechain.index == 0);
    CHECK(bus.project().scenes[0].tracks[0].chainSlot(0).sidechain.kind == model::BusKind::None);

    // 6. device.stepUnit wraps within Track 4 (2 -> 0) and preserves bus == 4.
    REQUIRE(gui.router().command({"device.stepUnit", 1, 0, 0}));
    CHECK(readDv()->unit == 0);
    CHECK(readDv()->bus == 4);

    // 7. device.remove removes from Track 4 unit 2 (Flanger), leaving Track 0 untouched.
    REQUIRE(gui.router().command({"device.remove", 2, 2, 0}));
    CHECK(bus.project().scenes[0].tracks[4].chainSlot(2).type == model::EffectType::Off);
    CHECK(bus.project().scenes[0].tracks[0].chainSlot(0).type == model::EffectType::Reverb);

    // Switch explicitly to Send A (scope 3), then switch to Track 2 (1-based 3) and re-open via devices.open.
    REQUIRE(gui.router().command({"device.setScope", 3, 0, 0}));
    REQUIRE(readDv()->scope == 3);
    REQUIRE(readDv()->bus == 0);

    gui.shell().selectTrack(3); // 0-based Track 2
    REQUIRE(gui.router().command({"devices.open", 0, 0, 0}));
    dv = readDv();
    REQUIRE(dv != nullptr);
    CHECK(dv->scope == 2);
    CHECK(dv->bus == 2);
    CHECK(dv->unit == 0);
    CHECK(dv->slot.effect == "multiDelay");
    chain = readChain();
    REQUIRE(chain != nullptr);
    CHECK(chain->scopes[2].slots[0].effect == "multiDelay");
}

TEST_CASE(
    "deviceView: BUG-06 rebind clears meter on non-visual slot & BUG-07 afsActive updates while fx.live == nullptr",
    "[app][gui][deviceView][bug-06][bug-07]")
{
    app::EngineHost engine(2, 2, 44100.0);
    edit::CommandBus bus;
    bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });

    {
        auto p = model::newProject();
        p->scenes[0].tracks[0].chainSlot(0).type = model::EffectType::StudioEq;   // visual_ != nullptr
        p->scenes[0].tracks[0].chainSlot(1).type = model::EffectType::Distortion; // PR-B4C live visual distortion
        p->scenes[0].tracks[0].chainSlot(2).type = model::EffectType::Off;        // effect none
        p->settings.afs.enabled = false;
        bus.replaceProject(std::move(p));
    }
    engine.sync().installProject(bus.project());
    pumpEngine(engine, 8);

    app::GuiHost gui{bus, &engine, std::string(APP_SOURCE_DIR) + "/resources/atlas"};
    platform::shared::MemorySurface surface({800, 480});
    double nowMs = 1000.0;
    REQUIRE(gui.frame(surface, nowMs));

    // Open DeviceView via BUSES -> device.matrix -> Track 1 Slot 0 -> engine meters globalSlot 0.
    tapRect(gui, gui::layout::busesBtn, nowMs);
    REQUIRE(gui.frame(surface, nowMs += 20.0));
    REQUIRE(gui.shell().current().id == "device.matrix");
    tapRect(gui, kD2MatrixTrack0Slot0, nowMs);
    REQUIRE(gui.frame(surface, nowMs += 20.0));
    REQUIRE(gui.shell().current().id == "device.fx");
    pumpEngine(engine, 6);
    (void)gui.frame(surface, nowMs += 20.0);
    CHECK(engine.feed().fx.meteredSlot == 0);
    REQUIRE(gui.router().view("fx.live") != nullptr);

    // PR-B4C live visual distortion: unit 1 (Distortion) is metered and keeps fx.live.
    REQUIRE(gui.router().command({"device.selectUnit", 2, 1, 1}));
    REQUIRE(gui.frame(surface, nowMs += 20.0));
    pumpEngine(engine, 6);
    CHECK(engine.feed().fx.meteredSlot == 1);
    CHECK(gui.router().view("fx.live") != nullptr);

    // BUG-06: Switch to non-visualized unit 2 (Off/none): EffectPanel::rebind() emits fx.meter(-1, 0, 0).
    REQUIRE(gui.router().command({"device.selectUnit", 2, 2, 1}));
    REQUIRE(gui.frame(surface, nowMs += 20.0));
    pumpEngine(engine, 6);
    CHECK(engine.feed().fx.meteredSlot == -1);
    CHECK(gui.router().view("fx.live") == nullptr);

    namespace fxvis = gui::screens::fxvis;
    // resolveVisualKind: distortion, lofi, none.
    CHECK(fxvis::resolveVisualKind("distortion", "none") == "distortion");
    CHECK(fxvis::resolveVisualKind("lofi", "none") == "lofi");
    CHECK(fxvis::resolveVisualKind("none", "meters").empty());

    // Settle idle before BUG-07 AFS toggle checks.
    settleIdle(gui, engine, surface, nowMs);
    REQUIRE(gui.idle());

    const auto readDv = [&]()
    { return static_cast<const gui::screens::DeviceSlotView*>(gui.router().view("fx.deviceSlot")); };
    const auto hasText = [](const gui::DrawList& dl, std::string_view text)
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == text)
                return true;
        return false;
    };

    // BUG-07: With metered < 0 (fx.live == nullptr), toggling project.settings.afs.enabled updates
    // DeviceSlotView::afsActive, bumps deviceSlot.changes, triggers dirty(), and repaints AFS ON / AFS cleanly.
    const auto* dv0 = readDv();
    REQUIRE(dv0 != nullptr);
    CHECK_FALSE(dv0->afsActive);
    const auto changes0 = dv0->changes;

    gui.router().values().set("afs.active", 0, 1.0f);
    REQUIRE(bus.project().settings.afs.enabled);
    const auto* dv1 = readDv();
    REQUIRE(dv1 != nullptr);
    CHECK(dv1->afsActive);
    CHECK(dv1->changes != changes0);
    CHECK(gui.router().view("fx.live") == nullptr);
    CHECK(gui.frame(surface, nowMs += 20.0));
    gui::DrawList dlOn;
    gui.shell().frame(dlOn, nowMs += 20.0);
    CHECK(hasText(dlOn, "AFS ON"));

    const auto changes1 = dv1->changes;
    gui.router().values().set("afs.active", 0, 0.0f);
    REQUIRE_FALSE(bus.project().settings.afs.enabled);
    const auto* dv2 = readDv();
    REQUIRE(dv2 != nullptr);
    CHECK_FALSE(dv2->afsActive);
    CHECK(dv2->changes != changes1);
    CHECK(gui.frame(surface, nowMs += 20.0));
    gui::DrawList dlOff;
    gui.shell().frame(dlOff, nowMs += 20.0);
    CHECK(hasText(dlOff, "AFS"));
    CHECK_FALSE(hasText(dlOff, "AFS ON"));
}

TEST_CASE("deviceView: BUG-16 hardware rotary Selector focus traversal and SelectorPush activation without touch",
          "[app][gui][deviceView][bug-16]")
{
    app::EngineHost engine(2, 2, 44100.0);
    edit::CommandBus bus;
    bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });

    {
        auto p = model::newProject();
        p->scenes[0].tracks[0].chainSlot(0).type = model::EffectType::StudioEq;
        p->scenes[0].tracks[0].chainSlot(1).type = model::EffectType::AutoFilter;
        p->scenes[0].bus.chainSlot(0).type = model::EffectType::Distortion;
        bus.replaceProject(std::move(p));
    }
    engine.sync().installProject(bus.project());

    app::GuiHost gui{bus, &engine, std::string(APP_SOURCE_DIR) + "/resources/atlas"};
    platform::shared::MemorySurface surface({800, 480});
    double nowMs = 1000.0;
    REQUIRE(gui.frame(surface, nowMs));

    // Enter device.fx via command (zero touch events).
    REQUIRE(gui.router().command({"devices.open", 0, 0, 0}));
    REQUIRE(gui.shell().current().id == "device.fx");
    REQUIRE(gui.shell().body() != nullptr);

    const auto hasFocusRingOn = [&](const gui::RectF& r)
    {
        gui::DrawList dl;
        gui.shell().frame(dl, nowMs += 20.0);
        const float o = gui::tokens::sizeFocusRingOffset + gui::tokens::borderFocus * 0.5f + 1.0f;
        const float cx = r.x + r.w * 0.5f;
        const float cy = r.y + r.h * 0.5f;
        for (const auto& c : dl.commands())
        {
            if (c.op != gui::DrawCmd::Op::Stroke || c.argb != gui::tokens::dark.accent ||
                c.strokeWidth != gui::tokens::borderFocus)
                continue;
            const float ccx = c.rect.x + c.rect.w * 0.5f;
            const float ccy = c.rect.y + c.rect.h * 0.5f;
            if (std::abs(ccx - cx) < 0.75f && std::abs(ccy - cy) < 0.75f &&
                std::abs(c.rect.w - (r.w + 2.0f * o)) < 0.75f && std::abs(c.rect.h - (r.h + 2.0f * o)) < 0.75f)
                return true;
        }
        return false;
    };
    const auto readDv = [&]()
    { return static_cast<const gui::screens::DeviceSlotView*>(gui.router().view("fx.deviceSlot")); };

    // Verify exact focusCount() on Track (5 scope tabs + 6 actions + 3 cards + 2 StudioEq option cells = 16):
    // Focus 0..4: Scope FolderTabs TRK, RCK, SND A, SND B, MST.
    turnSelector(gui, 1, nowMs);
    CHECK(hasFocusRingOn(kD2DevScopeTab(0)));
    turnSelector(gui, 1, nowMs);
    CHECK(hasFocusRingOn(kD2DevScopeTab(1))); // RCK
    tapControl(gui, hal::Control::SelectorPush, nowMs);
    REQUIRE(readDv()->scope == 1);
    // On RCK (cap = 3, Distortion has 1 option cell OVERSAMPLE 1X/2X -> 5 + 7 + 3 + 1 = 16 focus stops): card 2 is
    // index 14, option chip is index 15; +13 from RCK tab (index 1) lands exactly on card 2.
    turnSelector(gui, 13, nowMs);
    CHECK(hasFocusRingOn(kD2DevCard(base::kRackChainMax, base::kRackChainMax - 1)));
    turnSelector(gui, -30, nowMs); // clamps cleanly back to 0 (TRK tab)
    CHECK(hasFocusRingOn(kD2DevScopeTab(0)));
    turnSelector(gui, 1, nowMs); // RCK tab again

    turnSelector(gui, 1, nowMs);
    CHECK(hasFocusRingOn(kD2DevScopeTab(2))); // SND A
    turnSelector(gui, 1, nowMs);
    CHECK(hasFocusRingOn(kD2DevScopeTab(3))); // SND B
    turnSelector(gui, 1, nowMs);
    CHECK(hasFocusRingOn(kD2DevScopeTab(4))); // MST

    // Return to focus 0 (TRK) and activate.
    turnSelector(gui, -10, nowMs); // clamps cleanly to 0
    CHECK(hasFocusRingOn(kD2DevScopeTab(0)));
    tapControl(gui, hal::Control::SelectorPush, nowMs);
    REQUIRE(readDv()->scope == 2);

    // Focus 5..11: Action buttons (<, >, + FX, DEL, SC, SC TAP, AFS).
    turnSelector(gui, 5, nowMs);
    CHECK(hasFocusRingOn(kD2DevMoveLeft));
    turnSelector(gui, 1, nowMs);
    CHECK(hasFocusRingOn(kD2DevMoveRight));
    turnSelector(gui, 1, nowMs);
    CHECK(hasFocusRingOn(kD2DevAdd));
    tapControl(gui, hal::Control::SelectorPush, nowMs);
    CHECK(gui.shell().popupDepth() == 1); // SELECT FX grid opened via rotary
    tapControl(gui, hal::Control::Back, nowMs);
    CHECK(gui.shell().popupDepth() == 0);

    turnSelector(gui, 1, nowMs);
    CHECK(hasFocusRingOn(kD2DevDel));
    turnSelector(gui, 1, nowMs);
    CHECK(hasFocusRingOn(kD2DevSc));
    tapControl(gui, hal::Control::SelectorPush, nowMs);
    CHECK(gui.shell().popupDepth() == 1); // SIDECHAIN SOURCE list opened via rotary
    tapControl(gui, hal::Control::Back, nowMs);
    CHECK(gui.shell().popupDepth() == 0);

    turnSelector(gui, 1, nowMs);
    CHECK(hasFocusRingOn(kD2DevScTap));
    turnSelector(gui, 1, nowMs);
    CHECK(hasFocusRingOn(kD2DevAfs));

    // Focus 12..14: Chain cards 0..2, then StudioEq option cells 15..16 (clamped at 16).
    for (int card = 0; card < base::kTrackChainMax; ++card)
    {
        turnSelector(gui, 1, nowMs);
        CHECK(hasFocusRingOn(kD2DevCard(base::kTrackChainMax, card)));
    }
    const auto opt0Rect = kD2DevOption(0);
    const auto opt1Rect = kD2DevOption(1);
    turnSelector(gui, 1, nowMs);
    CHECK(hasFocusRingOn({opt0Rect.x, opt0Rect.y + 20.0f, opt0Rect.w, opt0Rect.h - 20.0f}));
    turnSelector(gui, 1, nowMs);
    CHECK(hasFocusRingOn({opt1Rect.x, opt1Rect.y + 20.0f, opt1Rect.w, opt1Rect.h - 20.0f}));
    turnSelector(gui, 5, nowMs); // clamps cleanly at last option cell (focusCount() == 17)
    CHECK(hasFocusRingOn({opt1Rect.x, opt1Rect.y + 20.0f, opt1Rect.w, opt1Rect.h - 20.0f}));

    // Step back to card 1 (index 13 from index 16 -> -3), SelectorPush selects unit 1, second SelectorPush toggles
    // bypass.
    turnSelector(gui, -3, nowMs);
    CHECK(hasFocusRingOn(kD2DevCard(base::kTrackChainMax, 1)));
    tapControl(gui, hal::Control::SelectorPush, nowMs);
    CHECK(readDv()->unit == 1);
    CHECK_FALSE(readDv()->slot.bypass);
    tapControl(gui, hal::Control::SelectorPush, nowMs);
    CHECK(readDv()->slot.bypass);

    // Move unit 1 -> 0 via rotary on "<" (index 5 from 13 -> -8), then back 0 -> 1 via ">" (index 6), then DEL (8).
    turnSelector(gui, -8, nowMs);
    CHECK(hasFocusRingOn(kD2DevMoveLeft));
    tapControl(gui, hal::Control::SelectorPush, nowMs);
    CHECK(readDv()->unit == 0);
    CHECK(bus.project().scenes[0].tracks[0].chainSlot(0).type == model::EffectType::AutoFilter);

    turnSelector(gui, 1, nowMs);
    CHECK(hasFocusRingOn(kD2DevMoveRight));
    tapControl(gui, hal::Control::SelectorPush, nowMs);
    CHECK(readDv()->unit == 1);
    CHECK(bus.project().scenes[0].tracks[0].chainSlot(1).type == model::EffectType::AutoFilter);

    turnSelector(gui, 2, nowMs);
    CHECK(hasFocusRingOn(kD2DevDel));
    tapControl(gui, hal::Control::SelectorPush, nowMs);
    CHECK(bus.project().scenes[0].tracks[0].chainSlot(1).type == model::EffectType::Off);

    // Activate AFS button (index 11) via rotary SelectorPush -> opens mixer.afs.
    turnSelector(gui, 3, nowMs);
    CHECK(hasFocusRingOn(kD2DevAfs));
    tapControl(gui, hal::Control::SelectorPush, nowMs);
    CHECK(gui.shell().current().id == "mixer.afs");
}

TEST_CASE("deviceView: BUG-17 tabBufs_ double-buffering, sidechain popup lifetime & quantized mix changes hash",
          "[app][gui][deviceView][bug-17]")
{
    app::EngineHost engine(2, 2, 44100.0);
    edit::CommandBus bus;
    bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });

    {
        auto p = model::newProject();
        p->scenes[0].tracks[0].insertFx[0].type = model::EffectType::Chorus; // default mix = 0 -> mixHint = true
        p->scenes[0].tracks[0].chainSlot(2).type = model::EffectType::Chorus;
        p->scenes[0].bus.chainSlot(0).type = model::EffectType::StudioEq;
        p->sendChainSlot(0).type = model::EffectType::MultiDelay;
        bus.replaceProject(std::move(p));
    }
    engine.sync().installProject(bus.project());

    app::GuiHost gui{bus, &engine, std::string(APP_SOURCE_DIR) + "/resources/atlas"};
    platform::shared::MemorySurface surface({800, 480});
    double nowMs = 1000.0;
    REQUIRE(gui.frame(surface, nowMs));

    // 1. Double-buffered tabBufs_[2]: verify the two StripSpec* pointers handed to bindStrip hold distinct
    // non-clobbered string_views.
    {
        struct StripCaptureHost final : gui::ScreenHost
        {
            explicit StripCaptureHost(app::UiRouter& r, gui::ParamSource& v) : router(r), vals(v)
            {
                spec.id = "device.fx";
            }
            using gui::ScreenHost::showToast;
            app::UiRouter& router;
            gui::ParamSource& vals;
            gui::ScreenSpec spec{};
            gui::UiState st;
            gui::EngineFeeds fds;
            std::vector<const gui::StripSpec*> bound;
            bool open(std::string_view) override { return true; }
            void back() override {}
            void home() override {}
            void selectTrack(int) override {}
            void bindStrip(const gui::StripSpec* s) override
            {
                if (s != nullptr)
                    bound.push_back(s);
            }
            void showToast(std::string_view) override {}
            void dragColumn(int) override {}
            bool command(const gui::UiCommand& c) override { return router.command(c); }
            const void* view(std::string_view n) const override { return router.view(n); }
            gui::UiState& state() override { return st; }
            const gui::EngineFeeds& feeds() const override { return fds; }
            gui::ParamSource& values() override { return vals; }
            const gui::ScreenSpec& current() const override { return spec; }
        };
        gui::ScreenRegistry screens;
        gui::BodyRegistry bodies;
        gui::screens::registerAll(screens, bodies);
        const auto* devSpec = screens.find("device.fx");
        REQUIRE(devSpec != nullptr);
        const auto makeBody = bodies.find(devSpec->bodyComponent);
        REQUIRE(makeBody != nullptr);

        StripCaptureHost capHost(gui.router(), gui.router().values());
        auto panel =
            makeBody(*devSpec, gui::BodyArgs{gui::layout::bodyRects(gui::BodyTemplate::Full).content, {}, &capHost});
        REQUIRE(panel != nullptr);
        const gui::TextMeasure tm{};
        gui::FocusState fs{};
        const gui::UiContext uctx{gui::tokens::dark, tm, 1000.0, fs};

        REQUIRE(gui.router().command({"device.setScope", 2, 0, 0})); // Track
        gui::DrawList dl1;
        panel->build(dl1, uctx);
        REQUIRE(capHost.bound.size() == 1);
        const gui::StripSpec* sTrack = capHost.bound.back();
        CHECK(sTrack->tab == "R01 T01.1");

        REQUIRE(gui.router().command({"device.setScope", 1, 0, 0})); // Rack
        gui::DrawList dl2;
        panel->build(dl2, uctx);
        REQUIRE(capHost.bound.size() == 2);
        const gui::StripSpec* sRack = capHost.bound.back();
        CHECK(sRack->tab == "RACK 01.1");
        CHECK(sTrack != sRack);
        CHECK(sTrack->tab.data() != sRack->tab.data());
        CHECK(sTrack->tab == "R01 T01.1"); // prior frame's string_view NOT overwritten in tabBufs_[2]!

        REQUIRE(gui.router().command({"device.setScope", 3, 0, 0})); // Send A
        gui::DrawList dl3;
        panel->build(dl3, uctx);
        REQUIRE(capHost.bound.size() == 3);
        const gui::StripSpec* sSendA = capHost.bound.back();
        CHECK(sSendA->tab == "SEND A 1");
        CHECK(sRack->tab == "RACK 01.1"); // prior frame's string_view NOT overwritten!
    }

    // Open DeviceView via BUSES -> device.matrix -> Track 1 Slot 0 on GuiHost for sidechain popup lifetime & quantized
    // mix tests.
    tapRect(gui, gui::layout::busesBtn, nowMs);
    REQUIRE(gui.frame(surface, nowMs += 20.0));
    REQUIRE(gui.shell().current().id == "device.matrix");
    tapRect(gui, kD2MatrixTrack0Slot0, nowMs);
    REQUIRE(gui.frame(surface, nowMs += 20.0));
    REQUIRE(gui.shell().current().id == "device.fx");

    // 2. Sidechain ListPopup labels remain valid across EffectsPart chain mutations under ASan.
    tapRect(gui, kD2DevSc, nowMs);
    REQUIRE(gui.frame(surface, nowMs += 20.0));
    REQUIRE(gui.shell().popupDepth() == 1);

    // Mutate project & refresh EffectsPart views while popup is open.
    REQUIRE(domain::selectChainFxType(bus, 0, {domain::ChainTarget::Track, 1, 0}, model::EffectType::MultiDelay));
    (void)gui.router().view("device.chain");
    (void)gui.router().view("fx.deviceSlot");
    gui::DrawList popupDl;
    gui.shell().frame(popupDl, nowMs += 20.0);
    auto hasLabel = [&](const gui::DrawList& dl, std::string_view text)
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == text)
                return true;
        return false;
    };
    CHECK(hasLabel(popupDl, "OFF"));
    CHECK(hasLabel(popupDl, "TRACK T01"));
    CHECK(hasLabel(popupDl, "TRACK T02"));

    // Scroll down to RACK 01 (index 18, after OTHER RACK TRACK... at index 17) and confirm RACK labels remain valid
    // under ASan after EffectsPart mutations.
    turnSelector(gui, 18, nowMs);
    gui::DrawList rackDl;
    gui.shell().frame(rackDl, nowMs += 20.0);
    CHECK(hasLabel(rackDl, "OTHER RACK TRACK..."));
    CHECK(hasLabel(rackDl, "RACK 01"));

    // Scroll back up to TRACK T02 (index 2) and choose it.
    turnSelector(gui, -16, nowMs);
    tapControl(gui, hal::Control::SelectorPush, nowMs);
    REQUIRE(gui.frame(surface, nowMs += 20.0));
    CHECK(gui.shell().popupDepth() == 0);
    const auto* dvAfterSc = static_cast<const gui::screens::DeviceSlotView*>(gui.router().view("fx.deviceSlot"));
    REQUIRE(dvAfterSc != nullptr);
    CHECK(dvAfterSc->sidechainKind == 1);
    CHECK(dvAfterSc->sidechainIndex == 1);

    // 3. Quantized Mix (m.params[5]) immediately increments slots.changes & deviceSlot.changes and clears mixHint.
    const auto* slotsBefore = static_cast<const gui::screens::FxSlotsView*>(gui.router().view("fx.slots"));
    REQUIRE(slotsBefore != nullptr);
    CHECK(slotsBefore->slots[0].mixHint);
    const auto legacyChangesBefore = slotsBefore->changes;

    REQUIRE(domain::setFxKnob(bus, 0, 0, 0, 5, 0.25));
    const auto* slotsAfter = static_cast<const gui::screens::FxSlotsView*>(gui.router().view("fx.slots"));
    REQUIRE(slotsAfter != nullptr);
    CHECK(slotsAfter->changes != legacyChangesBefore);
    CHECK_FALSE(slotsAfter->slots[0].mixHint);

    REQUIRE(gui.router().command({"device.selectUnit", 2, 2, 1}));
    const auto* dvMixBefore = static_cast<const gui::screens::DeviceSlotView*>(gui.router().view("fx.deviceSlot"));
    REQUIRE(dvMixBefore != nullptr);
    CHECK(dvMixBefore->slot.mixHint);
    const auto dvChangesBefore = dvMixBefore->changes;

    REQUIRE(domain::setChainFxKnob(bus, 0, {domain::ChainTarget::Track, 0, 2}, 5, 0.30));
    const auto* dvMixAfter = static_cast<const gui::screens::DeviceSlotView*>(gui.router().view("fx.deviceSlot"));
    REQUIRE(dvMixAfter != nullptr);
    CHECK(dvMixAfter->changes != dvChangesBefore);
    CHECK_FALSE(dvMixAfter->slot.mixHint);
}

TEST_CASE("deviceView: PR-B3C EffectsDevice sidechainTap hash, EffectsMatrix SC/icon propagation and cycle toast",
          "[app][gui][deviceView][b3c]")
{
    app::EngineHost engine(2, 2, 44100.0);
    edit::CommandBus bus;
    bus.setApplyHook([&](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });

    {
        auto p = model::newProject();
        p->scenes[0].tracks[0].chainSlot(0).type = model::EffectType::Compressor;
        p->scenes[0].tracks[1].chainSlot(0).type = model::EffectType::Ducker;
        p->scenes[1].tracks[2].chainSlot(0).type = model::EffectType::StudioEq;
        p->scenes[0].bus.chainSlot(0).type = model::EffectType::Compressor;
        p->sendChainSlot(0).type = model::EffectType::Compressor;
        p->masterChainSlot(0).type = model::EffectType::Compressor;
        bus.replaceProject(std::move(p));
    }
    engine.sync().installProject(bus.project());

    app::GuiHost gui{bus, &engine, std::string(APP_SOURCE_DIR) + "/resources/atlas"};
    platform::shared::MemorySurface surface({800, 480});
    double nowMs = 1000.0;
    REQUIRE(gui.frame(surface, nowMs));

    auto packPayload = [](int kind, int index, int tap, int rackPlusOne) noexcept {
        return (kind & 0x7) + ((index & (base::kTracks - 1)) * 16) + ((tap & 0x3) * 256) +
               ((rackPlusOne & 0x1F) * 4096);
    };
    auto readDv = [&] { return static_cast<const gui::screens::DeviceSlotView*>(gui.router().view("fx.deviceSlot")); };
    auto readChain = [&]
    { return static_cast<const gui::screens::DeviceChainView*>(gui.router().view("device.chain")); };
    auto readMatrix = [&]
    { return static_cast<const gui::screens::DeviceMatrixView*>(gui.router().view("device.matrix")); };
    auto hasLabel = [](const gui::DrawList& dl, std::string_view text)
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == text)
                return true;
        return false;
    };

    REQUIRE(gui.router().command({"device.setScope", 2, 0, 0})); // Track 0 unit 0
    const auto* chain0 = readChain();
    const auto* matrix0 = readMatrix();
    const auto* dv0 = readDv();
    REQUIRE(chain0 != nullptr);
    REQUIRE(matrix0 != nullptr);
    REQUIRE(dv0 != nullptr);
    const std::uint32_t chainHash0 = chain0->changes;
    const std::uint32_t matrixHash0 = matrix0->changes;
    const std::uint32_t dvHash0 = dv0->changes;
    CHECK_FALSE(chain0->scopes[2].slots[0].sidechain);
    CHECK_FALSE(chain0->scopes[2].slots[0].icon.empty());
    CHECK_FALSE(matrix0->tracks[0][0].sidechain);

    // 1. Cross-rack Two-Layer payload decodes kind=1, index=2 (T03), tap=1 (PRE), rack=1 (R02 -> rackPlusOne=2).
    REQUIRE(gui.router().command({"device.setSidechain", 2, 0, packPayload(1, 2, 1, 2)}));
    const auto* dv1 = readDv();
    const auto* chain1 = readChain();
    const auto* matrix1 = readMatrix();
    CHECK(dv1->sidechainKind == 1);
    CHECK(dv1->sidechainIndex == 2);
    CHECK(dv1->sidechainRack == 1);
    CHECK(dv1->sidechainTap == 1);
    CHECK(dv1->changes != dvHash0);
    CHECK(chain1->scopes[2].slots[0].sidechain);
    CHECK(chain1->changes != chainHash0);
    CHECK(matrix1->tracks[0][0].sidechain);
    CHECK(matrix1->changes != matrixHash0);

    // 2. Identical source is a no-op returning false.
    CHECK_FALSE(gui.router().command({"device.setSidechain", 2, 0, packPayload(1, 2, 1, 2)}));

    // 3. Changing tap (PRE -> POST-FX) updates dv->changes without changing kind/index/rack.
    const std::uint32_t dvHash1 = dv1->changes;
    REQUIRE(gui.router().command({"device.setSidechain", 2, 0, packPayload(1, 2, 2, 2)}));
    const auto* dv2 = readDv();
    CHECK(dv2->sidechainTap == 2);
    CHECK(dv2->sidechainRack == 1);
    CHECK(dv2->changes != dvHash1);

    // 4. Transitive cycle (T01 -> T02, then T02 -> T01) is rejected and emits "Sidechain cycle detected" toast.
    REQUIRE(gui.router().command({"device.setSidechain", 2, 0, packPayload(1, 1, 0, 0)})); // T01 <- T02 (host rack)
    gui.shell().selectTrack(2);                                                            // T02 (1-based 2)
    REQUIRE(gui.router().command({"device.selectUnit", 2, 0, 0}));
    CHECK_FALSE(gui.router().command({"device.setSidechain", 2, 0, packPayload(1, 0, 0, 0)})); // T02 <- T01 cycle
    gui::DrawList toastDl;
    gui.shell().frame(toastDl, nowMs += 20.0);
    CHECK(hasLabel(toastDl, "Sidechain cycle detected"));
    CHECK(bus.project().scenes[0].tracks[1].chainSlot(0).sidechain.kind == model::BusKind::None);

    // 5. Removing an FX slot resets DeviceChainScopeView slot.sidechain to false.
    gui.shell().selectTrack(1); // back to T01
    REQUIRE(gui.router().command({"device.remove", 2, 0, 0}));
    const auto* chainAfterRemove = readChain();
    CHECK_FALSE(chainAfterRemove->scopes[2].slots[0].sidechain);
}
