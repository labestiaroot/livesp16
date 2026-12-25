// PR-B7A Round 2 Pass 2 Forensic GUI QA (app::gui — tests_gui):
//   - W4 P0 #1: EffectPanel StripOwner + ShellStrip::activeStripScope() routes knobLockable, turnEncoder,
//     resetEncoder (SHIFT+Push), cycleColumnLockMode (step-held strip tap), and updateStripModel to the viewed
//     device's rack/track scope (R04 T05.1), falls back to state_.trackScope() when popupStrip_ is active,
//     when StripOwner returns std::nullopt, or when stripOwner_ is null, and handles negative dv->rack and all
//     five DeviceScope tab captions.
//   - W4 P0 #2, P1 #4, P2 #9: deviceMatrixRack, previewRack, and mixerLayer single-owner SSOT — no local
//     pre-mutation when command handler returns true, clean fallback when handler returns false, zero mutation
//     inside TrackGrid::build(), and coverage of all five HomeScreenInput scene.focus sites plus ShellCore::back().
//   - W4 P2 #7, #8: SourcePopup ("THRU SOURCE · R%02d T%02d"), TrackPopups ("SELECT CH · R%02d T%02d"),
//     SourcePopup textKey / scrollbar / Sampling label paths, and FxSelect::shownSlot() across fx.fx2, fx.send,
//     fx.master, fx.bus, fx.masterSend, mixer, and home (both fx.select and fx.pluginSelect).
//   - ContextBar / ShellInput / ShellRender: clean rendering and BPM action after dead patternScope purge.
//
// Headless: no sleeps, no hardware, no static source string checks.
#include "base/Limits.h"
#include "gui/core/Columns.h"
#include "gui/core/CommandIds.h"
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Popup.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/popups/FxSelectView.h"
#include "gui/popups/InputSourcesView.h"
#include "gui/popups/MidiChannelsView.h"
#include "gui/render/DrawList.h"
#include "gui/screens/Screens.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/ContextBar.h"
#include "hal/Controls.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace
{
namespace L = gui::layout;
namespace pp = gui::popups;
using Kind = hal::ControlEvent::Kind;

float fixedMeasure(gui::TextStyleId style, std::string_view s)
{
    const float charW = style == gui::TextStyleId::Title ? 10.0f : (style == gui::TextStyleId::Caption ? 6.5f : 8.0f);
    return charW * static_cast<float>(s.size());
}

int formatIntSpec(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%ld", std::lround(v));
}

bool hasText(const gui::DrawList& dl, std::string_view needle)
{
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == needle)
            return true;
    return false;
}

bool hasTextContaining(const gui::DrawList& dl, std::string_view needle)
{
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c).find(needle) != std::string_view::npos)
            return true;
    return false;
}

struct RecordingParamSource final : gui::ParamSource
{
    gui::ColumnSpec delayTimeSpec{"TIME",         gui::ColumnSpec::Kind::Continuous,
                                  0.0f,           100.0f,
                                  true,           false,
                                  5.0f,           1.0f,
                                  &formatIntSpec, nullptr,
                                  50.0f,          true};

    std::map<std::pair<std::string, std::uint16_t>, float> vals;
    std::map<std::tuple<std::string, std::uint16_t, int>, float> locks;
    std::map<std::tuple<std::string, std::uint16_t, int>, std::uint8_t> lockModes;
    mutable std::vector<std::uint16_t> disabledScopes;
    std::vector<std::uint16_t> setScopes;
    std::vector<std::uint16_t> cycleScopes;

    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        if (key == "trk2.delay.time")
            return &delayTimeSpec;
        if (const auto* c = gui::columns::find(key))
            return c;
        if (const auto* s = gui::screens::utility::findSetting(key))
            return &s->column;
        return nullptr;
    }

    float get(std::string_view key, std::uint16_t scope) const override
    {
        if (const auto it = vals.find({std::string(key), scope}); it != vals.end())
            return it->second;
        if (key == "trk2.delay.time")
            return delayTimeSpec.defaultValue;
        if (const auto* p = params::find(key))
            return static_cast<float>(p->defaultValue);
        return 0.0f;
    }

    void set(std::string_view key, std::uint16_t scope, float v) override
    {
        if (key == "trk2.delay.time")
        {
            vals[{std::string(key), scope}] = delayTimeSpec.clamp(v);
            setScopes.push_back(scope);
            return;
        }
        if (const auto* p = params::find(key))
            vals[{std::string(key), scope}] = static_cast<float>(p->clamp(static_cast<double>(v)));
        else
            vals[{std::string(key), scope}] = v;
    }

    bool lockOf(std::string_view key, std::uint16_t scope, int step, float& value) const override
    {
        const auto it = locks.find({std::string(key), scope, step});
        if (it == locks.end())
            return false;
        value = it->second;
        return true;
    }

    void setLock(std::string_view key, std::uint16_t scope, int step, float value) override
    {
        locks[{std::string(key), scope, step}] = value;
        setScopes.push_back(scope);
    }

    std::uint8_t lockModeOf(std::string_view key, std::uint16_t scope, int step) const override
    {
        const auto it = lockModes.find({std::string(key), scope, step});
        return it == lockModes.end() ? 0 : it->second;
    }

    bool cycleLockMode(std::string_view key, std::uint16_t scope, std::uint64_t, bool, std::uint8_t* outMode) override
    {
        cycleScopes.push_back(scope);
        const auto k = std::make_tuple(std::string(key), scope, 1);
        const std::uint8_t next = static_cast<std::uint8_t>((lockModes[k] + 1) % 3);
        lockModes[k] = next;
        if (outMode != nullptr)
            *outMode = next;
        return true;
    }

    bool columnDisabled(std::string_view key, std::uint16_t scope) const override
    {
        if (key == "trk2.delay.time")
            disabledScopes.push_back(scope);
        return false;
    }
};

class StripClaimPopup final : public gui::PopupWidget
{
public:
    StripClaimPopup() : gui::PopupWidget(gui::PopupSpec::Kind::Modal)
    {
        bindings_.reserve(1);
        bindings_.push_back({0, "trk2.delay.time"});
    }

    gui::RectF bounds() const noexcept override { return {320.0f, 180.0f, 640.0f, 240.0f}; }
    std::span<const gui::PopupBinding> bindings() const override { return bindings_; }
    std::string_view stripTitle() const override { return "POPUP STRIP"; }
    void build(gui::DrawList&, const gui::UiContext&) const override {}
    bool handle(const hal::ControlEvent& e, gui::UiContext&) override
    {
        if (e.control == hal::Control::Back && e.kind == Kind::Press)
        {
            cancel();
            return true;
        }
        return false;
    }

private:
    std::vector<gui::PopupBinding> bindings_;
};

std::unique_ptr<gui::PopupWidget> makeStripClaimPopup(const gui::PopupSpec&, gui::ScreenHost&)
{
    return std::make_unique<StripClaimPopup>();
}

class DefaultStripOwnerBody final : public gui::Widget, public gui::StripOwner
{
public:
    explicit DefaultStripOwnerBody(const gui::BodyArgs& a) noexcept : host_(a.host) {}
    gui::RectF bounds() const noexcept override { return L::body; }
    void build(gui::DrawList&, const gui::UiContext&) const override
    {
        if (host_ != nullptr)
            host_->bindStrip(&strip_);
    }

private:
    gui::ScreenHost* host_;
    gui::StripSpec strip_{"DEFAULT OWNER", {"trk2.delay.time"}};
};

class NoStripOwnerBody final : public gui::Widget
{
public:
    gui::RectF bounds() const noexcept override { return L::body; }
    void build(gui::DrawList&, const gui::UiContext&) const override {}
};

std::unique_ptr<gui::Widget> makeDefaultStripOwner(const gui::ScreenSpec&, const gui::BodyArgs& a)
{
    return std::make_unique<DefaultStripOwnerBody>(a);
}

std::unique_ptr<gui::Widget> makeNoStripOwner(const gui::ScreenSpec&, const gui::BodyArgs&)
{
    return std::make_unique<NoStripOwnerBody>();
}

struct SsotGuiRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    RecordingParamSource values;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<gui::UiCommand> cmds;
    bool cmdResult = true;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000.0;

    SsotGuiRig()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        bodies.add("TestDefaultStripOwner", &makeDefaultStripOwner);
        bodies.add("TestNoStripOwner", &makeNoStripOwner);
        popups.add({.kind = gui::PopupSpec::Kind::Modal,
                    .id = "test.stripPopup",
                    .title = "POPUP STRIP",
                    .create = &makeStripClaimPopup});

        auto addStub = [&](std::string_view id, std::string_view bodyComp = "TestNoStripOwner")
        {
            screens.add(gui::ScreenSpec{.id = id,
                                        .title = id,
                                        .parent = "home",
                                        .body = gui::BodyTemplate::Full,
                                        .contextBar = gui::ContextBarKind::Menu,
                                        .rail = {},
                                        .bodyComponent = bodyComp,
                                        .strip = {"STUB", {"trk2.delay.time"}}});
        };
        addStub("test.defaultStripOwner", "TestDefaultStripOwner");
        addStub("test.noStripOwner", "TestNoStripOwner");
        addStub("fx.fx2");
        addStub("fx.send");
        addStub("fx.master");
        addStub("fx.bus");
        addStub("fx.masterSend");

        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &fixedMeasure;
        cfg.views = [this](std::string_view n) -> const void*
        {
            const auto it = views.find(n);
            return it == views.end() ? nullptr : it->second;
        };
        cfg.commands = [this](const gui::UiCommand& c)
        {
            cmds.push_back(c);
            return cmdResult;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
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

    void send(hal::ControlEvent e)
    {
        now += 10.0;
        shell->dispatch(e, now);
        frame(1);
    }

    void tap(float cx, float cy)
    {
        hal::ControlEvent e;
        e.kind = Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround(cx / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(cy / gui::touch::kToCanvas));
        e.value = gui::touch::kDown;
        send(e);
        e.value = gui::touch::kUp;
        send(e);
    }

    void tapDownRect(const gui::RectF& r)
    {
        hal::ControlEvent e;
        e.kind = Kind::Touch;
        e.control = hal::Control::Screen;
        e.x = static_cast<std::int16_t>(std::lround((r.x + r.w * 0.5f) / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround((r.y + r.h * 0.5f) / gui::touch::kToCanvas));
        e.value = gui::touch::kDown;
        send(e);
    }

    void tapRect(const gui::RectF& r) { tap(r.x + r.w * 0.5f, r.y + r.h * 0.5f); }
    void turnKnob(int detents) { send({Kind::Turn, hal::Control::Knob1, static_cast<std::int16_t>(detents)}); }
    void pushKnob() { send({Kind::Press, hal::Control::Knob1, 100}); }
    void turnSelector(int detents) { send({Kind::Turn, hal::Control::Selector, static_cast<std::int16_t>(detents)}); }
    void pushSelector() { send({Kind::Press, hal::Control::SelectorPush, 100}); }
    void back() { send({Kind::Press, hal::Control::Back, 100}); }

    bool hasCmd(std::string_view id, int a, int b = 0, int c = 0) const
    {
        for (const auto& cmd : cmds)
            if (cmd.id == id && cmd.a == a && cmd.b == b && cmd.c == c)
                return true;
        return false;
    }
};
} // namespace

TEST_CASE("b7a-r2 ssot gui: EffectPanel StripOwner scopes turn, reset, lock cycle, and knobLockable to viewed device "
          "while popup/default/null fall back to trackScope",
          "[gui][b7a-r2][ssot]")
{
    SsotGuiRig rig;
    gui::screens::DeviceSlotView dv{};
    dv.scope = static_cast<int>(gui::screens::DeviceScope::Track);
    dv.rack = 3; // Rack 4
    dv.bus = 4;  // Track 5
    dv.unit = 0;
    dv.capacity = base::kTrackChainMax;
    dv.globalSlot = 3 * 16 + 4;
    dv.activeInMode = true;
    dv.slot.effect = "delay";
    dv.slot.name = "DELAY";
    dv.slot.columns[0] = "trk2.delay.time";
    dv.changes = 1;
    rig.views["fx.deviceSlot"] = &dv;

    const std::uint16_t scopeR1T1 = gui::UiState::packTrackScope(0, 0);
    const std::uint16_t scopeR4T5 = gui::UiState::packTrackScope(3, 4);
    rig.values.vals[{"trk2.delay.time", scopeR1T1}] = 10.0f;
    rig.values.vals[{"trk2.delay.time", scopeR4T5}] = 20.0f;
    rig.shell->state().focusedScene = 0;
    rig.shell->state().selectedTrack = 1;
    rig.frame();

    // Open device.fx and hit knobLockable's pendingNav == true branch before first frame rebinds strip.
    REQUIRE(rig.shell->open("device.fx"));
    (void)rig.shell->knobLockable(0);
    rig.frame();
    CHECK(hasText(rig.dl, "R04 T05.1"));

    // knobLockable after frame queries activeStripScope() == Rack 4 Track 5.
    rig.values.disabledScopes.clear();
    CHECK(rig.shell->knobLockable(0));
    REQUIRE_FALSE(rig.values.disabledScopes.empty());
    CHECK(rig.values.disabledScopes.back() == scopeR4T5);

    // Turning bottom encoder 1 writes Rack 4 Track 5 (NOT Rack 1 Track 1).
    rig.values.setScopes.clear();
    rig.turnKnob(2);
    CHECK(rig.values.get("trk2.delay.time", scopeR4T5) == Catch::Approx(30.0f));
    CHECK(rig.values.get("trk2.delay.time", scopeR1T1) == Catch::Approx(10.0f));
    REQUIRE_FALSE(rig.values.setScopes.empty());
    CHECK(rig.values.setScopes.back() == scopeR4T5);

    // SHIFT + Push resets Rack 4 Track 5 to defaultValue (50.0f), leaving Rack 1 Track 1 intact.
    rig.shell->state().shift = true;
    rig.pushKnob();
    rig.shell->state().shift = false;
    CHECK(rig.values.get("trk2.delay.time", scopeR4T5) == Catch::Approx(50.0f));
    CHECK(rig.values.get("trk2.delay.time", scopeR1T1) == Catch::Approx(10.0f));

    // Step-held clean tap on knob column 0 cycles lock mode on Rack 4 Track 5 (NOT Rack 1 Track 1).
    rig.values.locks[{"trk2.delay.time", scopeR4T5, 1}] = 77.0f;
    rig.values.locks[{"trk2.delay.time", scopeR1T1, 1}] = 11.0f;
    rig.shell->state().stepHeld = 1;
    rig.shell->state().stepHeldMask = 1;
    rig.frame();
    rig.values.cycleScopes.clear();
    rig.tapRect(L::column(0));
    REQUIRE_FALSE(rig.values.cycleScopes.empty());
    CHECK(rig.values.cycleScopes.back() == scopeR4T5);
    CHECK(rig.values.lockModeOf("trk2.delay.time", scopeR4T5, 1) == 1);
    CHECK(rig.values.lockModeOf("trk2.delay.time", scopeR1T1, 1) == 0);
    rig.shell->state().stepHeld = 0;
    rig.shell->state().stepHeldMask = 0;
    rig.frame();

    // When a popup owns the strip (popupStrip_ == true), activeStripScope() falls back to state_.trackScope().
    REQUIRE(rig.shell->open("test.stripPopup"));
    rig.frame();
    rig.values.disabledScopes.clear();
    CHECK(rig.shell->knobLockable(0));
    REQUIRE_FALSE(rig.values.disabledScopes.empty());
    CHECK(rig.values.disabledScopes.back() == scopeR1T1);
    rig.turnKnob(2);
    CHECK(rig.values.get("trk2.delay.time", scopeR1T1) == Catch::Approx(20.0f));
    CHECK(rig.values.get("trk2.delay.time", scopeR4T5) == Catch::Approx(50.0f));
    rig.back();
    rig.frame();

    // Negative dv->rack falls back to host_->state().activeScene() (Rack 7 -> R07 T03.2).
    rig.shell->state().focusedScene = 6;
    dv.rack = -1;
    dv.bus = 2;
    dv.unit = 1;
    ++dv.changes;
    rig.frame();
    CHECK(hasText(rig.dl, "R07 T03.2"));

    // Non-Track scopes render exact tab captions and still route through stripScope().
    dv.rack = 3;
    dv.unit = 0;
    dv.scope = static_cast<int>(gui::screens::DeviceScope::Scene);
    ++dv.changes;
    rig.frame();
    CHECK(hasText(rig.dl, "RACK 04.1"));

    dv.scope = static_cast<int>(gui::screens::DeviceScope::SendA);
    ++dv.changes;
    rig.frame();
    CHECK(hasText(rig.dl, "SEND A 1"));

    dv.scope = static_cast<int>(gui::screens::DeviceScope::SendB);
    ++dv.changes;
    rig.frame();
    CHECK(hasText(rig.dl, "SEND B 1"));

    dv.scope = static_cast<int>(gui::screens::DeviceScope::Master);
    ++dv.changes;
    rig.frame();
    CHECK(hasText(rig.dl, "MASTER 1"));

    // Default StripOwner::stripScope() (Owners.h returns std::nullopt) falls back to state_.trackScope().
    rig.shell->state().focusedScene = 2;
    rig.shell->state().selectedTrack = 4;
    const std::uint16_t scopeR3T4 = gui::UiState::packTrackScope(2, 3);
    REQUIRE(rig.shell->open("test.defaultStripOwner"));
    rig.frame();
    rig.values.disabledScopes.clear();
    CHECK(rig.shell->knobLockable(0));
    REQUIRE_FALSE(rig.values.disabledScopes.empty());
    CHECK(rig.values.disabledScopes.back() == scopeR3T4);

    // Null stripOwner_ falls back to state_.trackScope().
    REQUIRE(rig.shell->open("test.noStripOwner"));
    rig.frame();
    rig.values.disabledScopes.clear();
    CHECK(rig.shell->knobLockable(0));
    REQUIRE_FALSE(rig.values.disabledScopes.empty());
    CHECK(rig.values.disabledScopes.back() == scopeR3T4);
}

TEST_CASE("b7a-r2 ssot gui: deviceMatrixRack, previewRack, and mixerLayer delegate solely to command handlers with "
          "stub fallback and zero build mutation",
          "[gui][b7a-r2][ssot]")
{
    SsotGuiRig rig;

    // 1. DeviceMatrixInput::selectRack (tab 0 right-slot prev/next + clamp bounds).
    gui::screens::DeviceMatrixView mv{};
    mv.selectedRack = 2;
    mv.changes = 1;
    rig.views["device.matrix"] = &mv;
    rig.shell->state().deviceMatrixTab = 0;
    rig.shell->state().deviceMatrixRack = -1;
    REQUIRE(rig.shell->open("device.matrix"));
    rig.frame();

    constexpr gui::RectF kRackPrevBtn{748.0f, L::contentTop, 44.0f, 40.0f};
    constexpr gui::RectF kRackNextBtn{1024.0f, L::contentTop, 44.0f, 40.0f};

    rig.cmds.clear();
    rig.cmdResult = true;
    rig.tapRect(kRackNextBtn);
    CHECK(rig.hasCmd("device.matrix.setRack", 3));
    CHECK(rig.shell->state().deviceMatrixRack == -1); // no optimistic pre-mutation when handled

    rig.cmds.clear();
    rig.cmdResult = false;
    rig.tapRect(kRackPrevBtn);
    CHECK(rig.hasCmd("device.matrix.setRack", 1));
    CHECK(rig.shell->state().deviceMatrixRack == 1); // stub fallback

    // Bounds: r0 == 0 and r0 == kRacks - 1 emit no command (effectiveRack prefers mv->selectedRack when view != null).
    mv.selectedRack = 0;
    ++mv.changes;
    rig.shell->state().deviceMatrixRack = 0;
    rig.frame();
    rig.cmds.clear();
    rig.tapRect(kRackPrevBtn);
    CHECK(rig.cmds.empty());

    mv.selectedRack = base::kRacks - 1;
    ++mv.changes;
    rig.shell->state().deviceMatrixRack = base::kRacks - 1;
    rig.frame();
    rig.cmds.clear();
    rig.tapRect(kRackNextBtn);
    CHECK(rig.cmds.empty());

    // 2. HomeScreenRender::build() never mutates state.previewRack.
    rig.shell->home();
    rig.shell->state().focusedScene = 2;
    rig.shell->state().previewRack = 5;
    rig.frame();
    CHECK(rig.shell->state().previewRack == 5);
    rig.shell->state().focusedScene = -1;
    rig.shell->state().previewRack = 3;
    rig.frame();
    CHECK(rig.shell->state().previewRack == 3);

    // 3. HomeScreenInput all 5 scene.focus delegation sites (handler true vs false fallback).
    constexpr gui::RectF kRacksHeader{16.0f, L::contentTop, 544.0f, 36.0f};
    constexpr gui::RectF kRack1Tile{28.0f, 532.0f, 124.0f, 112.0f};
    constexpr gui::RectF kTrack1Tile{588.0f, 532.0f, 160.0f, 112.0f};

    // Site 1: SHIFT + Selector Turn while focusedScene >= 0 (pre-existing entry guard at HomeScreenInput.cpp:25-29
    // resets previewRack to -1 before reaching line 62; verify both handler outcomes still emit scene.focus).
    rig.shell->state().focusedScene = 2;
    rig.shell->state().previewRack = 5;
    rig.shell->state().shift = true;
    rig.cmds.clear();
    rig.cmdResult = true;
    rig.turnSelector(1);
    CHECK(rig.hasCmd("scene.focus", 3));
    CHECK(rig.shell->state().previewRack == -1);
    rig.shell->state().previewRack = 5;
    rig.cmds.clear();
    rig.cmdResult = false;
    rig.turnSelector(1);
    CHECK(rig.hasCmd("scene.focus", 3));
    CHECK(rig.shell->state().previewRack == -1);
    rig.shell->state().shift = false;

    // Site 2: SelectorPush while focusedScene < 0.
    rig.shell->state().focusedScene = -1;
    rig.shell->state().previewRack = 4;
    rig.frame();
    rig.cmds.clear();
    rig.cmdResult = true;
    rig.pushSelector();
    CHECK(rig.hasCmd("scene.focus", 4));
    CHECK(rig.shell->state().previewRack == 4);
    rig.cmds.clear();
    rig.cmdResult = false;
    rig.pushSelector();
    CHECK(rig.hasCmd("scene.focus", 4));
    CHECK(rig.shell->state().previewRack == -1);

    // Site 3: Tap RACKS header while focusedScene >= 0 (send kDown only so a subsequent kUp does not re-enter the
    // HomeScreenInput.cpp:25-29 entry reset before inspecting line 174's fallback value).
    rig.shell->state().focusedScene = 2;
    rig.shell->state().previewRack = 5;
    rig.cmds.clear();
    rig.cmdResult = true;
    rig.tapDownRect(kRacksHeader);
    CHECK(rig.hasCmd("scene.focus", -1, 2));
    CHECK(rig.shell->state().previewRack == -1); // entry reset only; line 174 did NOT run
    rig.shell->state().previewRack = 5;
    rig.cmds.clear();
    rig.cmdResult = false;
    rig.tapDownRect(kRacksHeader);
    CHECK(rig.hasCmd("scene.focus", -1, 2));
    CHECK(rig.shell->state().previewRack == 2); // stub fallback executed line 174

    // Site 4: Tap rack tile.
    rig.shell->state().focusedScene = -1;
    rig.shell->state().previewRack = 5;
    rig.cmds.clear();
    rig.cmdResult = true;
    rig.tapRect(kRack1Tile);
    CHECK(rig.hasCmd("scene.focus", 0));
    CHECK(rig.shell->state().previewRack == 5);
    rig.cmds.clear();
    rig.cmdResult = false;
    rig.tapRect(kRack1Tile);
    CHECK(rig.hasCmd("scene.focus", 0));
    CHECK(rig.shell->state().previewRack == -1);

    // Site 5: Tap track tile while focusedScene < 0.
    rig.shell->state().focusedScene = -1;
    rig.shell->state().previewRack = 6;
    rig.frame();
    rig.cmds.clear();
    rig.cmdResult = true;
    rig.tapRect(kTrack1Tile);
    CHECK(rig.hasCmd("scene.focus", 6));
    CHECK(rig.shell->state().previewRack == 6);
    rig.cmds.clear();
    rig.cmdResult = false;
    rig.tapRect(kTrack1Tile);
    CHECK(rig.hasCmd("scene.focus", 6));
    CHECK(rig.shell->state().previewRack == -1);

    // 4. ShellCore::back() at home with focusedScene >= 0.
    rig.shell->state().focusedScene = 3;
    rig.shell->state().previewRack = 5;
    rig.cmds.clear();
    rig.cmdResult = true;
    rig.back();
    CHECK(rig.hasCmd("scene.focus", -1, 3));
    CHECK(rig.shell->state().focusedScene == 3);
    CHECK(rig.shell->state().previewRack == 5);
    rig.cmds.clear();
    rig.cmdResult = false;
    rig.back();
    CHECK(rig.hasCmd("scene.focus", -1, 3));
    CHECK(rig.shell->state().focusedScene == -1);
    CHECK(rig.shell->state().previewRack == -1);

    // 5. MixerScreen::setLayer() and ShellCore::back() on mixerLayer.
    REQUIRE(rig.shell->open("mixer"));
    rig.shell->state().mixerLayer = 0;
    rig.frame();
    constexpr gui::RectF kMixerRacksTab{16.0f, L::contentTop, 160.0f, 44.0f};
    constexpr gui::RectF kMixerTracksTab{180.0f, L::contentTop, 160.0f, 44.0f};

    rig.cmds.clear();
    rig.cmdResult = true;
    rig.tapRect(kMixerTracksTab);
    CHECK(rig.hasCmd(gui::cmd::kMixerToggleLayer, 1));
    CHECK(rig.shell->state().mixerLayer == 0);

    rig.cmds.clear();
    rig.cmdResult = false;
    rig.tapRect(kMixerTracksTab);
    CHECK(rig.hasCmd(gui::cmd::kMixerToggleLayer, 1));
    CHECK(rig.shell->state().mixerLayer == 1);

    rig.cmds.clear();
    rig.cmdResult = true;
    rig.tapRect(kMixerRacksTab);
    CHECK(rig.hasCmd(gui::cmd::kMixerToggleLayer, 0));
    CHECK(rig.shell->state().mixerLayer == 1);

    rig.cmds.clear();
    rig.cmdResult = false;
    rig.tapRect(kMixerRacksTab);
    CHECK(rig.hasCmd(gui::cmd::kMixerToggleLayer, 0));
    CHECK(rig.shell->state().mixerLayer == 0);

    // ShellCore::back() on mixer when mixerLayer != 0.
    rig.shell->state().mixerLayer = 1;
    rig.cmds.clear();
    rig.cmdResult = true;
    rig.back();
    CHECK(rig.hasCmd(gui::cmd::kMixerToggleLayer, 0));
    CHECK(rig.shell->state().mixerLayer == 1);

    rig.cmds.clear();
    rig.cmdResult = false;
    rig.back();
    CHECK(rig.hasCmd(gui::cmd::kMixerToggleLayer, 0));
    CHECK(rig.shell->state().mixerLayer == 0);
}

TEST_CASE("b7a-r2 ssot gui: SourcePopup and TrackPopups format R%02d T%02d titles across racks and exercise "
          "keyboard, scrollbar, and Sampling paths",
          "[gui][b7a-r2][ssot]")
{
    SsotGuiRig rig;
    pp::InputSourcesView inputs;
    inputs.interfaceName = "AudioBox 12";
    inputs.state = pp::InputSourcesView::State::Running;
    inputs.usbInputs = 12;
    rig.views[std::string(pp::kInputSourcesView)] = &inputs;

    // SourcePopup: Rack 1, Rack 7, and focusedScene < 0 fallback to Rack 16.
    rig.shell->state().focusedScene = 0;
    rig.shell->state().selectedTrack = 11;
    REQUIRE(rig.shell->open(pp::kSourcePopup));
    rig.frame();
    CHECK(hasText(rig.dl, "THRU SOURCE \xC2\xB7 R01 T11"));
    rig.back();
    rig.frame();

    rig.shell->state().focusedScene = 6;
    rig.shell->state().selectedTrack = 3;
    REQUIRE(rig.shell->open(pp::kSourcePopup));
    rig.frame();
    CHECK(hasText(rig.dl, "THRU SOURCE \xC2\xB7 R07 T03"));
    // Exercise SourcePopup textKey branches and scrollbar (> kVisibleRows USB rows).
    auto* top = rig.shell->topPopup();
    REQUIRE(top != nullptr);
    CHECK_FALSE(top->textKey(gui::TextKey::Backspace));
    CHECK(top->textKey(gui::TextKey::Down));
    CHECK(top->textKey(gui::TextKey::Up));
    CHECK(top->textKey(gui::TextKey::PageDown));
    CHECK(top->textKey(gui::TextKey::PageUp));
    CHECK(top->textKey(gui::TextKey::Tab)); // switches to EXTERNAL (12 USB inputs -> scrollbar)
    rig.frame();
    CHECK(top->textKey(gui::TextKey::Right)); // enters EXTERNAL channels
    rig.frame();
    CHECK(top->textKey(gui::TextKey::Left));
    CHECK(top->textKey(gui::TextKey::Escape));
    rig.frame();
    CHECK(rig.shell->popupDepth() == 0);

    // Return key selects the focused item cleanly.
    rig.shell->state().focusedScene = -1;
    rig.shell->state().scene = 16;
    rig.shell->state().selectedTrack = 4;
    REQUIRE(rig.shell->open(pp::kSourcePopup));
    rig.frame();
    CHECK(hasText(rig.dl, "THRU SOURCE \xC2\xB7 R16 T04"));
    auto* retTop = rig.shell->topPopup();
    REQUIRE(retTop != nullptr);
    CHECK(retTop->textKey(gui::TextKey::Down));
    CHECK(retTop->textKey(gui::TextKey::Return));
    rig.frame();
    CHECK(rig.shell->popupDepth() == 0);

    // Sampling source path exercises "LINE IN · MASTER" device name branch.
    REQUIRE(rig.shell->open(pp::kSamplingSourcePopup));
    rig.frame();
    CHECK(hasText(rig.dl, "LINE IN \xC2\xB7 MASTER"));
    rig.back();
    rig.frame();

    // TrackPopups ("track.midiChannel"): Rack 1, Rack 7, and Rack 16 (with and without midi.outChannels view).
    rig.shell->state().focusedScene = 0;
    rig.shell->state().selectedTrack = 1;
    REQUIRE(rig.shell->open("track.midiChannel"));
    rig.frame();
    CHECK(hasText(rig.dl, "SELECT CH \xC2\xB7 R01 T01"));
    rig.back();
    rig.frame();

    pp::MidiChannelsView midiView{};
    midiView.out[11] = 5;
    rig.views["midi.outChannels"] = &midiView;
    rig.shell->state().focusedScene = 6;
    rig.shell->state().selectedTrack = 12;
    REQUIRE(rig.shell->open("track.midiChannel"));
    rig.frame();
    CHECK(hasText(rig.dl, "SELECT CH \xC2\xB7 R07 T12"));
    rig.back();
    rig.frame();

    rig.shell->state().focusedScene = 15;
    rig.shell->state().selectedTrack = 16;
    REQUIRE(rig.shell->open("track.midiChannel"));
    rig.frame();
    CHECK(hasText(rig.dl, "SELECT CH \xC2\xB7 R16 T16"));
    rig.back();
    rig.frame();
}

TEST_CASE("b7a-r2 ssot gui: FxSelect::shownSlot resolves fx.fx2, fx.send, fx.master, busPage, sessionMemory fallback, "
          "and default Fx1",
          "[gui][b7a-r2][ssot]")
{
    SsotGuiRig rig;
    static constexpr std::array<pp::FxChoice, 2> kChoices{{
        {"NONE", "none", false, false, pp::FxGroup::Stock},
        {"CHORUS", "chorus", false, false, pp::FxGroup::Stock},
    }};
    static constexpr std::array<pp::FxPluginChoice, 1> kPlugins{{
        {"org.test.echo", "Echo", "Test"},
    }};
    pp::FxSelectView fxView{};
    fxView.insert = kChoices;
    fxView.send = kChoices;
    fxView.master = kChoices;
    fxView.insertGroupCounts = {2, 0, 0};
    fxView.sendGroupCounts = {2, 0, 0};
    fxView.masterGroupCounts = {2, 0, 0};
    pp::FxPluginSelectView pluginView{};
    pluginView.plugins = kPlugins;
    rig.views["fx.pluginSelect"] = &pluginView;

    const auto verifySlot = [&](std::string_view screenId, bool provideView, pp::FxSlot viewBusPage,
                                gui::screens::FxSlot memBusPage, pp::FxSlot expected, std::string_view noteWant)
    {
        if (provideView)
        {
            fxView.busPage = viewBusPage;
            rig.views["fx.select"] = &fxView;
        }
        else
        {
            rig.views.erase("fx.select");
        }
        rig.shell->state().sessionMemory.effects.busPage = memBusPage;
        rig.shell->state().focusedScene = 0;
        rig.shell->state().selectedTrack = 1;
        if (screenId == "home")
            rig.shell->home();
        else
            REQUIRE(rig.shell->open(screenId));
        rig.frame();

        rig.cmds.clear();
        REQUIRE(rig.shell->open("fx.select"));
        rig.frame();
        CHECK(hasText(rig.dl, noteWant));
        rig.pushSelector();
        CHECK(rig.hasCmd("fx.select", static_cast<int>(expected), 0, 0));

        rig.cmds.clear();
        REQUIRE(rig.shell->open("fx.pluginSelect"));
        rig.frame();
        rig.pushSelector();
        CHECK(rig.hasCmd("fx.pluginSelect", static_cast<int>(expected), 0, -1));
    };

    verifySlot("fx.fx2", true, pp::FxSlot::Send, gui::screens::FxSlot::Send, pp::FxSlot::Fx2, "FX2 \xC2\xB7 R01 T01");
    verifySlot("fx.send", true, pp::FxSlot::Master, gui::screens::FxSlot::Master, pp::FxSlot::Send, "SEND FX");
    verifySlot("fx.master", true, pp::FxSlot::Send, gui::screens::FxSlot::Send, pp::FxSlot::Master, "MASTER FX");
    verifySlot("fx.bus", true, pp::FxSlot::Send, gui::screens::FxSlot::Master, pp::FxSlot::Send, "SEND FX");
    verifySlot("fx.bus", true, pp::FxSlot::Master, gui::screens::FxSlot::Send, pp::FxSlot::Master, "MASTER FX");
    verifySlot("fx.masterSend", true, pp::FxSlot::Fx1, gui::screens::FxSlot::Master, pp::FxSlot::Master, "MASTER FX");
    verifySlot("fx.masterSend", true, pp::FxSlot::Fx1, gui::screens::FxSlot::Send, pp::FxSlot::Send, "SEND FX");
    verifySlot("mixer", false, pp::FxSlot::Send, gui::screens::FxSlot::Master, pp::FxSlot::Master, "MASTER FX");
    verifySlot("mixer", false, pp::FxSlot::Send, gui::screens::FxSlot::Send, pp::FxSlot::Send, "SEND FX");
    verifySlot("home", true, pp::FxSlot::Master, gui::screens::FxSlot::Master, pp::FxSlot::Fx1, "FX1 \xC2\xB7 R01 T01");
}

TEST_CASE("b7a-r2 ssot gui: ContextBar, ShellInput Bpm action, and ShellRender run cleanly without patternScope",
          "[gui][b7a-r2][ssot]")
{
    SsotGuiRig rig;
    rig.shell->state().activeDeviceCount = 2;
    rig.shell->state().xyFxActive = true;
    rig.shell->state().playing = true;
    rig.frame();

    CHECK(hasText(rig.dl, "BUSES (2)"));
    CHECK_FALSE(hasText(rig.dl, "QUANTIZE"));
    CHECK_FALSE(hasTextContaining(rig.dl, "SCOPE"));

    rig.tapRect(L::slotB);
    REQUIRE(rig.shell->popupDepth() == 1);
    CHECK(rig.shell->current().id == "home");
    CHECK(hasText(rig.dl, "BPM"));
    CHECK(hasText(rig.dl, "RACK LAUNCH"));
    rig.back();
    CHECK(rig.shell->popupDepth() == 0);
}
