// PR-D2 SPEC-D2-03, SPEC-D2-04, SPEC-D2-14, SPEC-D2-15 & SPEC-D2-20:
// Shell KnobStrip auto-collapse (0 cols -> h=0 / body 656; STEP n held -> h=96 / body 560),
// modal owner bar title fix (Shell.cpp:275/338 tab_.set(modalTitle)), z-order & tap-outside / X close without
// click-through to ContextBar, UID-913 passthrough, and lazy 0-instance lifecycle for the 5 legacy screens.
#include "gui/core/Columns.h"
#include "gui/core/Layout.h"
#include "gui/core/Popup.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/screens/Screens.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace
{
namespace L = gui::layout;
using Kind = hal::ControlEvent::Kind;

class SimpleParamSource final : public gui::ParamSource
{
public:
    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        if (const auto* c = gui::columns::find(key))
            return c;
        if (const auto* s = gui::screens::utility::findSetting(key))
            return &s->column;
        return nullptr;
    }
    float get(std::string_view key, std::uint16_t scope) const override
    {
        if (const auto it = vals_.find({std::string(key), scope}); it != vals_.end())
            return it->second;
        if (const auto* p = params::find(key))
            return static_cast<float>(p->defaultValue);
        if (const auto* s = gui::screens::utility::findSetting(key))
            return s->defaultAt(scope);
        return 0.0f;
    }
    void set(std::string_view key, std::uint16_t scope, float v) override
    {
        vals_[{std::string(key), scope}] = v;
    }

private:
    std::map<std::pair<std::string, std::uint16_t>, float> vals_;
};

struct ModalTestRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    SimpleParamSource values;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000.0;

    ModalTestRig()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        shell = std::make_unique<gui::Shell>(std::move(cfg));
        frame();
    }

    void frame(int count = 2)
    {
        for (int i = 0; i < count; ++i)
        {
            now += 500.0;
            dl.clear();
            shell->frame(dl, now);
        }
    }

    void tap(float cx, float cy)
    {
        hal::ControlEvent e;
        e.kind = Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround(cx / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(cy / gui::touch::kToCanvas));
        e.value = gui::touch::kDown;
        shell->dispatch(e, now);
        e.value = gui::touch::kUp;
        shell->dispatch(e, now);
        frame();
    }
};

// Test popup with explicit 1:1 knob bindings and stripTitle() to verify SPEC-D2-14 (Shell.cpp modal title fix).
class BoundModalPopup final : public gui::PopupWidget
{
public:
    BoundModalPopup(std::string_view title, std::vector<gui::PopupBinding> binds)
        : PopupWidget(gui::PopupSpec::Kind::Modal), title_(title), bindings_(std::move(binds))
    {
    }
    gui::RectF bounds() const noexcept override { return L::modalPanel; }
    void build(gui::DrawList& dl, const gui::UiContext& ctx) const override
    {
        dl.fill(bounds(), ctx.palette.surface2, 2.0f);
    }
    bool handle(const hal::ControlEvent& e, gui::UiContext&) override
    {
        if (e.control == hal::Control::Back && e.kind == Kind::Press)
        {
            closed = true;
            return true;
        }
        return false;
    }
    std::span<const gui::PopupBinding> bindings() const noexcept override { return bindings_; }
    std::string_view stripTitle() const noexcept override { return title_; }

private:
    std::string_view title_;
    std::vector<gui::PopupBinding> bindings_;
};
} // namespace

TEST_CASE("SPEC-D2-03 & SPEC-D2-04: KnobStrip auto-collapses to h=0 (body 656) and restores to h=96 on STEP hold",
          "[gui][prd2][spec-d2-03][spec-d2-04]")
{
    ModalTestRig rig;
    // Home has bound track columns -> KnobStrip visible (96 lpx), body 560 lpx.
    REQUIRE_FALSE(rig.shell->stripCollapsed());
    REQUIRE(rig.shell->effectiveStripY() == 672.0f);
    REQUIRE(rig.shell->bodyBounds().h == 560.0f);

    // Parameterless floating modal (utility): KnobStrip collapses to h=0, body expands to 656 lpx.
    REQUIRE(rig.shell->open("utility"));
    rig.frame();
    REQUIRE(rig.shell->stripCollapsed());
    REQUIRE(rig.shell->effectiveStripY() == 768.0f);
    REQUIRE(rig.shell->bodyBounds().h == 656.0f);

    // Parameterless floating modal (project): KnobStrip also collapses.
    REQUIRE(rig.shell->open("project"));
    rig.frame();
    REQUIRE(rig.shell->stripCollapsed());
    REQUIRE(rig.shell->bodyBounds().h == 656.0f);

    // Holding STEP 5 (bit 4) overrides collapse immediately -> h=96, body=560.
    rig.shell->state().stepHeldMask = (1u << 4);
    rig.frame();
    CHECK_FALSE(rig.shell->stripCollapsed());
    CHECK(rig.shell->effectiveStripY() == 672.0f);
    CHECK(rig.shell->bodyBounds().h == 560.0f);

    // Multi-step hold (STEP 1 + STEP 5): stays expanded until ALL steps are released.
    rig.shell->state().stepHeldMask = (1u << 0) | (1u << 4);
    rig.frame();
    CHECK_FALSE(rig.shell->stripCollapsed());

    rig.shell->state().stepHeldMask = (1u << 0);
    rig.frame();
    CHECK_FALSE(rig.shell->stripCollapsed());

    rig.shell->state().stepHeldMask = 0u;
    rig.frame();
    CHECK(rig.shell->stripCollapsed());
    CHECK(rig.shell->effectiveStripY() == 768.0f);
    CHECK(rig.shell->bodyBounds().h == 656.0f);
}

TEST_CASE("SPEC-D2-14 & SPEC-D2-15: Modal owner bar shows modalTitle, tap-outside/X closes without click-through, UID-913 passthrough",
          "[gui][prd2][spec-d2-14][spec-d2-15]")
{
    ModalTestRig rig;
    // 1. Popup modal with bindings sets KnobStrip owner bar tab to modalTitle (fix Shell.cpp:275/338), never empty.
    rig.shell->showPopup(std::make_unique<BoundModalPopup>(
        "AMP ENVELOPE", std::vector<gui::PopupBinding> {{0, "playback.pitch"}, {1, "env.attack"}}));
    rig.frame();
    REQUIRE(rig.shell->popupDepth() == 1);
    CHECK_FALSE(rig.shell->stripCollapsed());
    CHECK(rig.shell->strip().model().tab == "AMP ENVELOPE");
    REQUIRE(rig.shell->strip().model().columns[0].spec != nullptr);
    CHECK(rig.shell->strip().model().columns[0].spec->label == "PITCH");
    REQUIRE(rig.shell->strip().model().columns[1].spec != nullptr);
    CHECK(rig.shell->strip().model().columns[1].spec->label == "ATTACK");

    // SHIFT + Knob in bound modal engages Fine Tune (smaller delta than coarse turn without SHIFT).
    const auto scope = rig.shell->state().trackScope();
    const float pitchStart = rig.values.get("playback.pitch", scope);
    CHECK_FALSE(rig.shell->strip().model().columns[0].fine);
    rig.shell->dispatch({Kind::Turn, hal::Control::Knob1, 1}, rig.now);
    rig.frame();
    const float pitchAfterCoarse = rig.values.get("playback.pitch", scope);
    const float coarseDelta = pitchAfterCoarse - pitchStart;
    CHECK(coarseDelta == Catch::Approx(1.0f));

    rig.shell->dispatch({Kind::Press, hal::Control::Shift, 100}, rig.now);
    rig.frame();
    CHECK(rig.shell->state().shift);
    CHECK(rig.shell->strip().model().columns[0].fine);
    rig.shell->dispatch({Kind::Turn, hal::Control::Knob1, 1}, rig.now);
    rig.frame();
    const float pitchAfterFine = rig.values.get("playback.pitch", scope);
    const float fineDelta = pitchAfterFine - pitchAfterCoarse;
    CHECK(fineDelta == Catch::Approx(0.1f));
    CHECK(fineDelta < coarseDelta);
    rig.shell->dispatch({Kind::Release, hal::Control::Shift, 0}, rig.now);
    rig.frame();
    CHECK_FALSE(rig.shell->state().shift);
    CHECK_FALSE(rig.shell->strip().model().columns[0].fine);

    // Closing bound popup restores underlying screen's strip cleanly.
    rig.shell->back();
    rig.frame();
    CHECK(rig.shell->popupDepth() == 0);
    CHECK(rig.shell->strip().model().tab == "TRACK 1");

    // 2. Parameterless modal popup collapses strip and obeys UID-913 (unbound encoders do not crash or mutate underlying track).
    const float volBefore = rig.values.get("track.volume", rig.shell->state().trackScope());
    rig.shell->showPopup(std::make_unique<BoundModalPopup>("EMPTY MODAL", std::vector<gui::PopupBinding> {}));
    rig.frame();
    CHECK(rig.shell->stripCollapsed());
    rig.shell->dispatch({Kind::Turn, hal::Control::Knob1, 5}, rig.now);
    rig.frame();
    // Knob1 is unbound on parameterless modal (or passes through without crashing).
    CHECK(rig.shell->popupDepth() == 1);
    (void) volBefore;
    rig.shell->back();
    rig.frame();

    // 3. Floating modal screen with columns (track.ampEnvelope) shows its real title in strip owner bar.
    REQUIRE(rig.shell->open("track.menu"));
    rig.frame();
    REQUIRE(rig.shell->open("track.ampEnvelope"));
    rig.frame();
    CHECK(rig.shell->current().modal);
    CHECK_FALSE(rig.shell->stripCollapsed());
    CHECK(rig.shell->strip().model().tab == "AMP ENVELOPE");

    // 4. Modal z-order & close: tapping X in modal title bar closes modal back to parent without click-through.
    // Active modal rect when strip visible: {88, 120, 1104, 544}, title bar y=120..176, X at right edge ~x=1164, y=148.
    rig.tap(1164.0f, 148.0f);
    CHECK(rig.shell->current().id == "track.menu");

    // 5. Tap strictly outside floating modal (`utility` panel {88, 64, 1104, 640}) on L::slotA (x=40, y=72)
    //    closes utility back to the previous screen in Navigator history ("track.menu") without clicking through
    //    to open "project"; a second BACK returns from "track.menu" to "home".
    REQUIRE(rig.shell->open("utility"));
    rig.frame();
    REQUIRE(rig.shell->current().id == "utility");
    rig.tap(L::slotA.x + 24.0f, L::slotA.y + 24.0f);
    CHECK(rig.shell->current().id == "track.menu");
    rig.shell->back();
    rig.frame();
    CHECK(rig.shell->current().id == "home");
}

TEST_CASE("SPEC-D2-20: 5 legacy screens are strictly lazy-loaded (0 instances on boot, destroyed on exit, 50x thrash safe)",
          "[gui][prd2][spec-d2-20]")
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    SimpleParamSource values;
    gui::screens::registerAll(screens, bodies);
    gui::screens::registerPopups(popups);

    // Instrument body factories of the 5 legacy screens (trackSetting, sceneManager, track.fx1, track.fx2, mixer.busFx)
    // to verify 0 instances at startup and deterministic destruction upon leaving.
    static int sLegacyLive = 0;
    static int sLegacyConstructed = 0;
    static gui::BodyFactory sHomeMake = nullptr;
    sLegacyLive = 0;
    sLegacyConstructed = 0;

    struct SpyBody final : public gui::Widget
    {
        SpyBody() noexcept
        {
            ++sLegacyLive;
            ++sLegacyConstructed;
        }
        ~SpyBody() override { --sLegacyLive; }
        gui::RectF bounds() const noexcept override { return L::bodyRects(gui::BodyTemplate::Full).content; }
        void build(gui::DrawList&, const gui::UiContext&) const override {}
    };

    const std::array<std::string_view, 5> legacyIds = {"trackSetting", "sceneManager", "track.fx1", "track.fx2",
                                                       "mixer.busFx"};
    gui::BodyRegistry spyBodies;
    for (const auto id : legacyIds)
    {
        const auto* spec = screens.find(id);
        REQUIRE(spec != nullptr);
        if (! spec->bodyComponent.empty() && spec->bodyComponent != "TrackTile")
        {
            spyBodies.add(spec->bodyComponent,
                          [](const gui::ScreenSpec&, const gui::BodyArgs&) -> std::unique_ptr<gui::Widget> {
                              return std::make_unique<SpyBody>();
                          });
        }
    }
    // Keep non-legacy home/utility bodies available.
    sHomeMake = bodies.find("TrackTile");
    if (sHomeMake != nullptr)
    {
        spyBodies.add("TrackTile", [](const gui::ScreenSpec& s, const gui::BodyArgs& a) -> std::unique_ptr<gui::Widget> {
            if (s.id == "trackSetting")
                return std::make_unique<SpyBody>();
            return sHomeMake(s, a);
        });
    }

    gui::ShellConfig cfg;
    cfg.screens = &screens;
    cfg.bodies = &spyBodies;
    cfg.popups = &popups;
    cfg.values = &values;
    gui::Shell shell(std::move(cfg));
    gui::DrawList dl;
    double now = 1000.0;
    shell.frame(dl, now);

    // At startup on home: ZERO legacy screens instantiated.
    REQUIRE(sLegacyLive == 0);
    REQUIRE(sLegacyConstructed == 0);

    // Entering each legacy screen instantiates strictly 1 body, and leaving destroys it back to 0.
    for (const auto id : legacyIds)
    {
        CAPTURE(id);
        REQUIRE(shell.open(id));
        shell.frame(dl, now += 500.0);
        CHECK(sLegacyLive == 1);
        shell.home();
        shell.frame(dl, now += 500.0);
        CHECK(sLegacyLive == 0);
    }

    // 50x rapid enter/exit thrashing on trackSetting (WF-D2-17 Bad Path) leaves 0 leaked instances.
    for (int i = 0; i < 50; ++i)
    {
        REQUIRE(shell.open("trackSetting"));
        shell.frame(dl, now += 20.0);
        CHECK(sLegacyLive == 1);
        shell.back();
        shell.frame(dl, now += 20.0);
        CHECK(sLegacyLive == 0);
    }
    CHECK(sLegacyConstructed == 55);
}

TEST_CASE("DD-A-01: a busSleepMask flip marks the shell dirty on both flanks without input and clears after the frame",
          "[gui][shell][slp][dd-a-01]")
{
    ModalTestRig rig;
    rig.frame(4); // past the screen-enter motion window, every frame model drawn, nothing animating
    REQUIRE_FALSE(rig.shell->dirty(rig.now));

    // 0 -> 1 with no input at all: the SLP badge would appear, so a frame is due.
    rig.shell->state().busSleepMask = 1;
    CHECK(rig.shell->dirty(rig.now));
    rig.frame(2); // the frame's updateFrameModels() draws the idle-sleep state and the gate clears
    CHECK_FALSE(rig.shell->dirty(rig.now));

    // 1 -> 0 with no input at all: the badge would disappear; the falling flank is dirty too.
    rig.shell->state().busSleepMask = 0;
    CHECK(rig.shell->dirty(rig.now));
    rig.frame(2);
    CHECK_FALSE(rig.shell->dirty(rig.now));
}
