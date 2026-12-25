// PR-B7A Pass 2 Forensic GUI QA (app::gui — tests_gui):
//   - P0-4: All 24 *.ducker.type1 popups open "SOURCE · R%02d" across R01..R16 with "R%02d T%02d" rows and write the
//     scoped parameter value; DuckEnvelope renders "SC R02>T01", "SC R03", "SC SND A", "SC SND B", "SC MST", and legacy
//     "SRC R04 T01", and suppresses focused-rack triggerMask flash on cross-rack, bus, and off-rack legacy SC.
//   - P1-3: MotionScreen refreshes lanes and exits zoom on rack switch (same track number) and labels non-editable
//     RACK/SEND empty layers with "RACK / SEND MOTION: TRACK LAYER ONLY"; LfoScreen, MixerScreen, XyFxScreen,
//     SequenceScreen, and SettingsListRows render exact R%02d prefixes (plus LFO rack-switch dirty & double-tap toast).
//   - Bonus P1 (ShellPopups.cpp:77-85): modal-owns-strip touch::kDown resets dragStartX_ and stripDragged_ so a clean
//     tap (with or without micro-jitter < kDragThresholdLpx) still cycles lock mode after an unfinished distant drag.
//
// Headless: no sleeps, no hardware, no static source string checks.
#include "base/Limits.h"
#include "gui/core/Columns.h"
#include "gui/core/CommandIds.h"
#include "gui/core/Layout.h"
#include "gui/core/Popup.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/render/DrawList.h"
#include "gui/screens/Screens.h"
#include "gui/screens/effects/EffectScreensGeometry.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/effects/visuals/VisualDraw.h"
#include "gui/screens/lfo/LfoView.h"
#include "gui/screens/mixer/MixerView.h"
#include "gui/screens/motion/MotionView.h"
#include "gui/screens/utility/SettingsBody.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "gui/screens/utility/SettingsList.h"
#include "gui/screens/utility/UtilityView.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/ListPopup.h"
#include "gui/widgets/Modal.h"
#include "hal/Controls.h"
#include "params/Params.h"
#include "viewmodel/XyFxView.h"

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
#include <utility>
#include <vector>

namespace
{
namespace L = gui::layout;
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

bool rectNear(const gui::RectF& a, const gui::RectF& b) noexcept
{
    return std::fabs(a.x - b.x) < 0.5f && std::fabs(a.y - b.y) < 0.5f && std::fabs(a.w - b.w) < 0.5f &&
           std::fabs(a.h - b.h) < 0.5f;
}

bool inZone(const gui::DrawCmd& c, const gui::RectF& zone) noexcept
{
    return c.rect.x >= zone.x - 1.0f && c.rect.x <= zone.right() + 1.0f && c.rect.y >= zone.y - 1.0f &&
           c.rect.y <= zone.bottom() + 1.0f;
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

bool hasTextInZone(const gui::DrawList& dl, const gui::RectF& zone, std::string_view needle)
{
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text && inZone(c, zone) && dl.textOf(c) == needle)
            return true;
    return false;
}

const gui::DrawCmd* findStrokeNear(const gui::DrawList& dl, const gui::RectF& target)
{
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Stroke && rectNear(c.rect, target))
            return &c;
    return nullptr;
}

int countToastLog(const std::vector<std::string>& log, std::string_view text)
{
    const std::string want = "TOAST " + std::string(text);
    int n = 0;
    for (const auto& line : log)
        if (line == want)
            ++n;
    return n;
}

struct CycleCall
{
    std::string key;
    std::uint16_t scope = 0;
    std::uint64_t stepMask = 0;
    bool allowRing = false;
    std::uint8_t outMode = 0;
};

class B7aParamSource final : public gui::ParamSource
{
public:
    std::vector<CycleCall> cycleCalls;

    B7aParamSource()
    {
        auto makeLockable = [](std::string_view label)
        {
            return gui::ColumnSpec{
                .label = label,
                .kind = gui::ColumnSpec::Kind::Continuous,
                .minValue = 0.0f,
                .maxValue = 100.0f,
                .lockable = true,
                .coarseStep = 5.0f,
                .fineStep = 0.5f,
                .format = &formatIntSpec,
                .defaultValue = 50.0f,
                .hasDefault = true,
            };
        };
        extraSpecs_["filter.cutoff"] = makeLockable("CUTOFF");
        extraSpecs_["filter.reso"] = makeLockable("RESO");
    }

    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        if (const auto it = extraSpecs_.find(std::string(key)); it != extraSpecs_.end())
            return &it->second;
        if (const auto* c = gui::columns::find(key))
            return c;
        if (const auto* s = gui::screens::utility::findSetting(key))
            return &s->column;
        return nullptr;
    }

    static std::uint16_t normalizeScope(std::string_view key, std::uint16_t scope) noexcept
    {
        if (const auto* p = params::find(key))
            if (p->scope == params::ParamScope::Project)
                return 0u;
        return scope;
    }

    float get(std::string_view key, std::uint16_t scope) const override
    {
        const auto sc = normalizeScope(key, scope);
        if (const auto it = vals_.find({std::string(key), sc}); it != vals_.end())
            return it->second;
        if (const auto* p = params::find(key))
            return static_cast<float>(p->defaultValue);
        if (const auto* s = gui::screens::utility::findSetting(key))
            return s->defaultAt(sc);
        if (const auto it = extraSpecs_.find(std::string(key)); it != extraSpecs_.end())
            return it->second.hasDefault ? it->second.defaultValue : 0.0f;
        return 0.0f;
    }

    void set(std::string_view key, std::uint16_t scope, float value) override
    {
        const auto sc = normalizeScope(key, scope);
        if (const auto* p = params::find(key))
            vals_[{std::string(key), sc}] = static_cast<float>(p->clamp(static_cast<double>(value)));
        else if (const auto* c = spec(key))
            vals_[{std::string(key), sc}] = c->clamp(value);
        else
            vals_[{std::string(key), sc}] = value;
    }

    void setLock(std::string_view key, std::uint16_t scope, int step, float value) override
    {
        if (step < 1 || step > base::kStepsPerPattern)
            return;
        const auto sc = normalizeScope(key, scope);
        if (const auto* c = spec(key))
            value = c->clamp(value);
        auto& slot = locks_[{std::string(key), sc}][static_cast<std::size_t>(step - 1)];
        if (! slot.has_value())
            slot = LockEntry{value, 0u};
        else
            slot->value = value;
    }

    bool setLockMulti(std::string_view key, std::uint16_t scope, std::uint64_t stepMask, float value) override
    {
        const auto sc = normalizeScope(key, scope);
        if (const auto* c = spec(key))
            value = c->clamp(value);
        auto& slots = locks_[{std::string(key), sc}];
        for (int i = 0; i < base::kStepsPerPattern; ++i)
        {
            if (((stepMask >> i) & std::uint64_t{1}) == 0u)
                continue;
            auto& slot = slots[static_cast<std::size_t>(i)];
            if (! slot.has_value())
                slot = LockEntry{value, 0u};
            else
                slot->value = value;
        }
        return true;
    }

    bool lockOf(std::string_view key, std::uint16_t scope, int step, float& out) const override
    {
        if (step < 1 || step > base::kStepsPerPattern)
            return false;
        const auto sc = normalizeScope(key, scope);
        const auto it = locks_.find({std::string(key), sc});
        if (it == locks_.end())
            return false;
        const auto& slot = it->second[static_cast<std::size_t>(step - 1)];
        if (! slot.has_value())
            return false;
        out = slot->value;
        return true;
    }

    std::uint8_t lockModeOf(std::string_view key, std::uint16_t scope, int step) const override
    {
        if (step < 1 || step > base::kStepsPerPattern)
            return 0u;
        const auto sc = normalizeScope(key, scope);
        const auto it = locks_.find({std::string(key), sc});
        if (it == locks_.end())
            return 0u;
        const auto& slot = it->second[static_cast<std::size_t>(step - 1)];
        return slot.has_value() ? slot->mode : 0u;
    }

    bool cycleLockMode(std::string_view key, std::uint16_t scope, std::uint64_t stepMask, bool allowRing,
                       std::uint8_t* outMode = nullptr) override
    {
        CycleCall call{};
        call.key = std::string(key);
        call.scope = scope;
        call.stepMask = stepMask;
        call.allowRing = allowRing;

        const auto sc = normalizeScope(key, scope);
        const auto it = locks_.find({std::string(key), sc});
        if (it == locks_.end() || stepMask == 0u)
        {
            cycleCalls.push_back(call);
            return false;
        }
        auto& slots = it->second;
        bool found = false;
        std::uint8_t firstMode = 0u;
        for (int i = 0; i < base::kStepsPerPattern; ++i)
        {
            if (((stepMask >> i) & std::uint64_t{1}) == 0u)
                continue;
            const auto& slot = slots[static_cast<std::size_t>(i)];
            if (! slot.has_value())
                continue;
            if (! found)
            {
                firstMode = slot->mode;
                found = true;
            }
        }
        if (! found)
        {
            cycleCalls.push_back(call);
            return false;
        }
        std::uint8_t next = 0u;
        if (firstMode == 0u)
            next = 1u;
        else if (firstMode == 1u)
            next = allowRing ? 3u : 0u;
        else
            next = 0u;
        for (int i = 0; i < base::kStepsPerPattern; ++i)
        {
            if (((stepMask >> i) & std::uint64_t{1}) == 0u)
                continue;
            auto& slot = slots[static_cast<std::size_t>(i)];
            if (slot.has_value())
                slot->mode = next;
        }
        call.outMode = next;
        cycleCalls.push_back(call);
        if (outMode != nullptr)
            *outMode = next;
        return true;
    }

private:
    struct LockEntry
    {
        float value = 0.0f;
        std::uint8_t mode = 0u;
    };
    using Key = std::pair<std::string, std::uint16_t>;
    using StepLocks = std::array<std::optional<LockEntry>, base::kStepsPerPattern>;
    std::map<std::string, gui::ColumnSpec> extraSpecs_;
    std::map<Key, float> vals_;
    std::map<Key, StepLocks> locks_;
};

struct B7aRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    B7aParamSource values;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<gui::UiCommand> cmds;
    std::vector<std::string> log;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000.0;

    explicit B7aRig(bool registerBonusModal = false)
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        if (registerBonusModal)
        {
            screens.add(gui::ScreenSpec{.id = "b7a.strip",
                                        .title = "STRIP",
                                        .parent = "home",
                                        .body = gui::BodyTemplate::Full,
                                        .contextBar = gui::ContextBarKind::Menu,
                                        .rail = {},
                                        .bodyComponent = {},
                                        .strip = {"STRIP", {"track.volume", {}, {}, {}, {}, "track.pan"}, 0}});
            static constexpr std::array<gui::PopupBinding, 1> kModalBind{{{0, "track.volume"}}};
            popups.add(gui::PopupSpec{
                .kind = gui::PopupSpec::Kind::Modal,
                .id = "b7a.boundModal",
                .title = "BOUND MODAL",
                .list = nullptr,
                .bindings = kModalBind,
                .bodyComponent = {},
                .autoDismissMs = 0.0,
                .featureFlag = {},
                .create = [](const gui::PopupSpec& spec, gui::ScreenHost&) -> std::unique_ptr<gui::PopupWidget>
                { return std::make_unique<gui::Modal>(spec.title, nullptr, spec.bindings); },
            });
        }
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &fixedMeasure;
        cfg.log = [this](const std::string& line) { log.push_back(line); };
        cfg.views = [this](std::string_view name) -> const void*
        {
            const auto it = views.find(name);
            return it == views.end() ? nullptr : it->second;
        };
        cfg.commands = [this](const gui::UiCommand& c)
        {
            cmds.push_back(c);
            if (c.id == "mixer.toggleLayer" && shell)
                shell->state().mixerLayer = (c.a != 0) ? 1 : 0;
            return true;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
    }

    void frame(int count = 1, double dtMs = 16.0)
    {
        for (int i = 0; i < count; ++i)
        {
            now += dtMs;
            dl.clear();
            shell->frame(dl, now);
        }
    }

    void press(hal::Control ctrl, int val = 100)
    {
        shell->dispatch({Kind::Press, ctrl, static_cast<std::int16_t>(val)}, now);
    }

    void release(hal::Control ctrl) { shell->dispatch({Kind::Release, ctrl, 0}, now); }

    void turn(hal::Control ctrl, int detents)
    {
        shell->dispatch({Kind::Turn, ctrl, static_cast<std::int16_t>(detents)}, now);
    }

    void touch(float cx, float cy, std::int16_t phase)
    {
        hal::ControlEvent e{};
        e.kind = Kind::Touch;
        e.control = hal::Control::Screen;
        e.value = phase;
        e.x = static_cast<std::int16_t>(std::lround(cx / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(cy / gui::touch::kToCanvas));
        shell->dispatch(e, now);
    }

    void tap(float cx, float cy)
    {
        touch(cx, cy, gui::touch::kDown);
        touch(cx, cy, gui::touch::kUp);
        frame(1, 0.0);
    }
};
} // namespace

// =====================================================================================================================
// P0-4: Ducker all-scope SOURCE popups & DuckEnvelope universal SC label / trigger flash suppression
// =====================================================================================================================

TEST_CASE("b7a gui p0-4: all 24 ducker source popups open SOURCE Rxx with Rxx Tyy rows and write scoped value",
          "[gui][b7a][p0-4][ducker]")
{
    static constexpr std::array<std::string_view, 24> kDuckerKeys{{
        "fx1.ducker.type1",    "fx2.ducker.type1",    "trk2.ducker.type1",   "trk3.ducker.type1",
        "trk4.ducker.type1",   "trk5.ducker.type1",   "rack0.ducker.type1",  "rack1.ducker.type1",
        "rack2.ducker.type1",  "rack3.ducker.type1",  "send.ducker.type1",   "senda1.ducker.type1",
        "senda2.ducker.type1", "senda3.ducker.type1", "sendb0.ducker.type1", "sendb1.ducker.type1",
        "sendb2.ducker.type1", "sendb3.ducker.type1", "master.ducker.type1", "mst1.ducker.type1",
        "mst2.ducker.type1",   "mst3.ducker.type1",   "mst4.ducker.type1",   "mst5.ducker.type1",
    }};

    for (std::size_t i = 0; i < kDuckerKeys.size(); ++i)
    {
        const std::string_view key = kDuckerKeys[i];
        const int rack0 = static_cast<int>(i % base::kRacks);
        CAPTURE(key, rack0);

        B7aRig rig;
        rig.shell->state().focusedScene = rack0;
        rig.shell->selectTrack(3);
        rig.shell->state().tracks[0].name = "Kick";
        rig.shell->state().tracks[1].name = "";
        const auto scope = rig.shell->state().trackScope();
        rig.values.set(key, scope, 1.0f);

        REQUIRE(rig.shell->open("home"));
        rig.frame(1, 0.0);
        REQUIRE(rig.shell->open(key));
        rig.frame(1, 300.0);
        REQUIRE(rig.shell->popupDepth() == 1);

        char wantTitle[32]{};
        char wantRow0[32]{};
        char wantRow1[24]{};
        std::snprintf(wantTitle, sizeof wantTitle, "SOURCE \xC2\xB7 R%02d", rack0 + 1);
        std::snprintf(wantRow0, sizeof wantRow0, "R%02d T01 Kick", rack0 + 1);
        std::snprintf(wantRow1, sizeof wantRow1, "R%02d T02", rack0 + 1);

        CHECK(rig.shell->topPopup()->stripTitle() == wantTitle);
        auto* list = dynamic_cast<gui::ListPopup*>(rig.shell->topPopup());
        REQUIRE(list != nullptr);
        CHECK(list->rowCount() == base::kTracks);
        CHECK(list->focusedItem() == 1);
        CHECK(hasText(rig.dl, wantRow0));
        CHECK(hasText(rig.dl, wantRow1));

        // Selecting row 4 (index 1 + 3 = 4) writes the scoped parameter and dismisses the popup.
        rig.turn(hal::Control::Selector, 3);
        rig.press(hal::Control::SelectorPush);
        rig.frame(1, 0.0);
        CHECK(rig.shell->popupDepth() == 0);
        CHECK(rig.values.get(key, scope) == Catch::Approx(4.0f));
    }
}

TEST_CASE("b7a gui p0-4: DuckEnvelope renders universal SC labels and suppresses cross-rack/bus trigger flash",
          "[gui][b7a][p0-4][ducker][visuals]")
{
    constexpr gui::RectF kZone = gui::screens::effects_detail::kDevVisualZone;
    const gui::RectF tr = gui::screens::fxvis::layout::dynamicsTransferRect(kZone);
    const gui::RectF chipBorder{tr.x + 6.0f, tr.y + 4.0f, 28.0f, 28.0f};
    const auto& pal = gui::theme::palette();

    struct ScCase
    {
        std::string_view name;
        int focusedRack;
        int hostRack;
        int scKind;
        int scIndex;
        int scRack;
        std::uint32_t triggerMask;
        std::string_view wantChip;
        std::string_view wantLabel;
        bool expectFlash;
    };

    constexpr std::array<ScCase, 8> cases{{
        {"cross-rack track SC suppresses flash", 0, 0, 1, 0, 1, 1u, "SC", "SC R02>T01", false},
        {"same-rack track SC flashes", 1, 1, 1, 0, 1, 1u, "SC", "SC R02>T01", true},
        {"rack bus SC suppresses flash", 0, 0, 2, 2, -1, 0xFFFFu, "SC", "SC R03", false},
        {"send A bus SC suppresses flash", 0, 0, 3, 0, -1, 0xFFFFu, "SC", "SC SND A", false},
        {"send B bus SC suppresses flash", 0, 0, 3, 1, -1, 0xFFFFu, "SC", "SC SND B", false},
        {"master bus SC suppresses flash", 0, 0, 4, 0, -1, 0xFFFFu, "SC", "SC MST", false},
        {"legacy off-rack host suppresses flash", 0, 2, 0, 0, -1, 1u, "1", "SRC R03 T01", false},
        {"legacy same-rack host renders R04", 3, 3, 0, 0, -1, 1u, "1", "SRC R04 T01", true},
    }};

    for (const auto& sc : cases)
    {
        CAPTURE(sc.name);
        B7aRig rig;
        rig.shell->state().focusedScene = sc.focusedRack;
        rig.shell->selectTrack(1);

        gui::screens::DeviceSlotView dv{};
        dv.scope = 2; // Track
        dv.rack = sc.hostRack;
        dv.bus = 0;
        dv.unit = 0;
        dv.capacity = base::kTrackChainMax;
        dv.activeInMode = true;
        dv.sidechainKind = sc.scKind;
        dv.sidechainIndex = sc.scIndex;
        dv.sidechainRack = sc.scRack;
        dv.slot.effect = "ducker";
        dv.slot.name = "ducker";
        dv.slot.visual = "duckEnvelope";
        dv.changes = 1;

        gui::screens::FxLiveView live{};
        live.valid = true;
        live.triggerMask = sc.triggerMask;

        rig.views["fx.deviceSlot"] = &dv;
        rig.views["fx.live"] = &live;

        REQUIRE(rig.shell->open("device.fx"));
        rig.frame(2, 300.0);

        CHECK(hasTextInZone(rig.dl, kZone, sc.wantChip));
        CHECK(hasTextInZone(rig.dl, kZone, sc.wantLabel));
        const auto* border = findStrokeNear(rig.dl, chipBorder);
        REQUIRE(border != nullptr);
        CHECK(border->strokeWidth == Catch::Approx(sc.expectFlash ? 2.0f : 1.0f));
        CHECK((border->argb == pal.text1) == sc.expectFlash);
    }
}

// =====================================================================================================================
// P1-3: MotionScreen rack switch & empty layer labels; LFO/Mixer/XyFx/Sequence/SettingsListRows R%02d prefixes
// =====================================================================================================================

TEST_CASE("b7a gui p1-3: MotionScreen refreshes lanes on rack switch with same track and labels non-editable layers",
          "[gui][b7a][p1-3][motion]")
{
    const std::array<gui::screens::MotionSlot, 2> trackSlots{{
        {0, "filter.cutoff", "FILTER", true, {}},
        {1, "filter.reso", "FILTER", true, {}},
    }};
    gui::screens::MotionView mv{};
    mv.length = 16;
    mv.layer = 0;
    mv.lanes = 0b11u;
    mv.slots = trackSlots;

    B7aRig rig;
    rig.views["motion"] = &mv;
    rig.shell->state().focusedScene = 0; // R01
    rig.shell->selectTrack(1);           // T01

    REQUIRE(rig.shell->open("track.motion"));
    rig.frame(2, 0.0);
    CHECK(hasText(rig.dl, "R01 T01 MOT"));
    CHECK(hasText(rig.dl, "CUTOFF"));
    CHECK_FALSE(rig.shell->body()->dirty(rig.now));

    // Enter zoom on lane 0.
    rig.press(hal::Control::SelectorPush);
    rig.frame(1, 0.0);
    CHECK(hasText(rig.dl, "BACK: ALL PARAMETERS"));

    // Switch rack R01 -> R05 while keeping selectedTrack == 1: marks dirty, exits zoom, refreshes badge.
    rig.shell->state().focusedScene = 4;
    CHECK(rig.shell->body()->dirty(rig.now));
    rig.frame(1, 0.0);
    CHECK(hasText(rig.dl, "R05 T01 MOT"));
    CHECK_FALSE(hasText(rig.dl, "BACK: ALL PARAMETERS"));
    CHECK_FALSE(rig.shell->body()->dirty(rig.now));

    // Non-editable empty RACK and SEND layers explain that editing is Track-layer only.
    mv.lanes = 0u;
    mv.layer = 1;
    rig.frame(1, 0.0);
    CHECK(hasText(rig.dl, "R05 MOT"));
    CHECK(hasText(rig.dl, "RACK / SEND MOTION: TRACK LAYER ONLY"));
    CHECK(hasText(rig.dl, "Switch to TRK layer to record or draw per-track motion lanes"));

    mv.layer = 2;
    rig.frame(1, 0.0);
    CHECK(hasText(rig.dl, "SND MOT"));
    CHECK(hasText(rig.dl, "RACK / SEND MOTION: TRACK LAYER ONLY"));
    CHECK(hasText(rig.dl, "Switch to TRK layer to record or draw per-track motion lanes"));
}

TEST_CASE("b7a gui p1-3: LfoScreen, MixerScreen, XyFxScreen, SequenceScreen & SettingsListRows render Rxx prefixes",
          "[gui][b7a][p1-3][rack-prefix]")
{
    // 1. LfoScreen: header prefix, armed learn banner, rack-switch dirty, double-tap depth reset toast.
    {
        B7aRig rig;
        rig.shell->state().focusedScene = 3; // R04
        rig.shell->selectTrack(7);           // T07
        gui::screens::LfoTargetsView tv{};
        tv.slots[0] = {"playback.pitch", "PITCH", 50, 1, true, false, false};
        rig.views["lfo.targets"] = &tv;

        REQUIRE(rig.shell->open("track.lfo"));
        rig.frame(2, 500.0);
        CHECK(hasText(rig.dl, "MOD MATRIX \xC2\xB7 R04 T07"));

        tv.learnActive = true;
        tv.learnSlot = 2;
        rig.frame(1, 16.0);
        CHECK(hasText(rig.dl, "R04 T07 \xC2\xB7 ARMED ON T3"));

        tv.learnActive = false;
        rig.shell->state().focusedScene = 6; // R07, same track T07
        CHECK(rig.shell->body()->dirty(rig.now));
        rig.frame(1, 16.0);
        CHECK(hasText(rig.dl, "MOD MATRIX \xC2\xB7 R07 T07"));

        // Double-tap slot 0 depth bar center (912, 314) within 350 ms -> R07 T07 T1 DEPTH RESET toast.
        rig.cmds.clear();
        rig.tap(912.0f, 314.0f);
        rig.frame(1, 50.0);
        rig.tap(912.0f, 314.0f);
        CHECK(countToastLog(rig.log, "R07 T07 T1 DEPTH RESET") == 1);
    }

    // 2. MixerScreen: Rxx SND A/B on Rack layer and Tyy SND A/B on Track layer.
    {
        B7aRig rig;
        gui::screens::MixerView mv{};
        rig.views["mixer"] = &mv;
        rig.shell->state().mixerLayer = 0;
        rig.shell->state().focusedScene = 5; // R06
        REQUIRE(rig.shell->open("mixer"));
        rig.frame(2, 16.0);
        CHECK(hasText(rig.dl, "R06 SND A: POST"));
        CHECK(hasText(rig.dl, "R06 SND B: POST"));

        const auto r6Scope = gui::UiState::packTrackScope(5, 0);
        rig.values.set("rack.sendAPreFader", r6Scope, 1.0f);
        rig.values.set("rack.sendBPreFader", r6Scope, 1.0f);
        rig.frame(1, 16.0);
        CHECK(hasText(rig.dl, "R06 SND A: PRE"));
        CHECK(hasText(rig.dl, "R06 SND B: PRE"));

        rig.tap(260.0f, 150.0f); // TRACKS tab
        rig.shell->selectTrack(11);
        rig.frame(1, 16.0);
        CHECK(hasText(rig.dl, "T11 SND A: POST"));
        CHECK(hasText(rig.dl, "T11 SND B: POST"));
    }

    // 3. XyFxScreen: ADVANCED page shows INPUT TRACKS (Rxx) and TRACKS (Rxx) when targeting a rack, plain on MASTER.
    {
        B7aRig rig;
        viewmodel::XyFxView xv{};
        xv.effectName = "LOW PASS";
        xv.targetRack = 8; // R09
        rig.views["xyfx"] = &xv;
        REQUIRE(rig.shell->open("xyfx"));
        rig.frame(1, 16.0);
        rig.tap(864.0f, 616.0f); // ADVANCED page
        CHECK(hasText(rig.dl, "TARGET: R09"));
        CHECK(hasText(rig.dl, "INPUT TRACKS (R09)"));
        CHECK(hasTextContaining(rig.dl, "TRACKS (R09)  "));

        xv.targetRack = -1; // MASTER
        rig.frame(1, 16.0);
        CHECK(hasText(rig.dl, "TARGET: MASTER"));
        CHECK(hasText(rig.dl, "INPUT TRACKS"));
        CHECK_FALSE(hasTextContaining(rig.dl, "INPUT TRACKS (R"));
        CHECK(hasTextContaining(rig.dl, "TRACKS  "));
        CHECK_FALSE(hasTextContaining(rig.dl, "TRACKS (R"));
    }

    // 4. SequenceScreen: MUTE Rxx Tyy and SOLO Rxx Tyy chips.
    {
        B7aRig rig;
        rig.shell->state().focusedScene = 11; // R12
        rig.shell->selectTrack(9);            // T09
        REQUIRE(rig.shell->open("track.sequence"));
        rig.frame(2, 16.0);

        rig.shell->state().padMuteView = gui::UiState::PadMuteView::Mute;
        rig.frame(1, 16.0);
        CHECK(hasText(rig.dl, "MUTE R12 T09"));

        rig.shell->state().padMuteView = gui::UiState::PadMuteView::Solo;
        rig.frame(1, 16.0);
        CHECK(hasText(rig.dl, "SOLO R12 T09"));
    }

    // 5. SettingsListRows: MIDI IN & OUT BY TRACK labels carry R%02d T%02d for selected rackIdx.
    {
        B7aRig rig;
        gui::screens::utility::forgetUtilityFocus();
        gui::screens::utility::UtilityView uv{};
        auto rowsIn = gui::screens::utility::buildRows("utility.channelMapIn", rig.values, &uv, false, 15);
        REQUIRE(rowsIn.size() == 19u);
        CHECK(rowsIn[2].label == "R16 T01");
        CHECK(rowsIn[17].label == "R16 T16");
        CHECK(rowsIn[18].info == "=R16");

        auto rowsOut = gui::screens::utility::buildRows("utility.channelMapOut", rig.values, &uv, false, 7);
        REQUIRE(rowsOut.size() == 19u);
        CHECK(rowsOut[2].label == "R08 T01");
        CHECK(rowsOut[17].label == "R08 T16");
        CHECK(rowsOut[18].info == "=R08");
    }
}

// =====================================================================================================================
// Bonus P1 (ShellPopups.cpp:77-85): modal-owns-strip kDown resets dragStartX_ and stripDragged_
// =====================================================================================================================

TEST_CASE("b7a gui bonus p1: ShellPopups modal-owns-strip kDown resets dragStartX_ and stripDragged_",
          "[gui][b7a][bonus][shell]")
{
    B7aRig rig(/*registerBonusModal=*/true);
    REQUIRE(rig.shell->open("b7a.strip"));
    rig.frame(2, 16.0);
    const auto scope = rig.shell->state().trackScope();

    // Hold Step1 and turn Knob1 to create a STEP (0) lock on track.volume at step 1.
    rig.press(hal::Control::Step1);
    rig.turn(hal::Control::Knob1, 1);
    rig.frame(1, 16.0);
    REQUIRE(rig.values.lockModeOf("track.volume", scope, 1) == 0u);

    const gui::RectF col0 = L::column(0);
    const gui::RectF col5 = L::column(5);
    const float cx0 = col0.x + col0.w * 0.5f;
    const float cx5 = col5.x + col5.w * 0.5f;
    const float cy = L::stripY + 40.0f;

    // Scenario A: leave dragStartX_ at distant column 5 and stripDragged_ == true (no kUp), then open bound modal.
    rig.touch(cx5, cy, gui::touch::kDown);
    rig.touch(cx5 + 20.0f, cy, gui::touch::kDrag);
    REQUIRE(rig.shell->open("b7a.boundModal"));
    rig.frame(1, 16.0);
    REQUIRE(rig.shell->popupDepth() == 1);

    // kDown on column 0 resets dragStartX_ to cx0 and stripDragged_ to false; +2 lpx micro-jitter stays < 10 lpx.
    rig.values.cycleCalls.clear();
    rig.touch(cx0, cy, gui::touch::kDown);
    rig.touch(cx0 + 2.0f, cy, gui::touch::kDrag);
    rig.touch(cx0, cy, gui::touch::kUp);
    rig.frame(1, 16.0);
    REQUIRE(rig.values.cycleCalls.size() == 1u);
    CHECK(rig.values.cycleCalls[0].key == "track.volume");
    CHECK(rig.values.lockModeOf("track.volume", scope, 1) == 1u); // STEP -> LATCH

    // Scenario B: repeat unfinished distant drag, then a pure clean tap (kDown + kUp) cycles LATCH -> STEP.
    rig.shell->back();
    rig.frame(1, 16.0);
    REQUIRE(rig.shell->popupDepth() == 0);
    rig.touch(cx5, cy, gui::touch::kDown);
    rig.touch(cx5 + 20.0f, cy, gui::touch::kDrag);
    REQUIRE(rig.shell->open("b7a.boundModal"));
    rig.frame(1, 16.0);
    REQUIRE(rig.shell->popupDepth() == 1);

    rig.values.cycleCalls.clear();
    rig.touch(cx0, cy, gui::touch::kDown);
    rig.touch(cx0, cy, gui::touch::kUp);
    rig.frame(1, 16.0);
    REQUIRE(rig.values.cycleCalls.size() == 1u);
    CHECK(rig.values.cycleCalls[0].key == "track.volume");
    CHECK(rig.values.lockModeOf("track.volume", scope, 1) == 0u); // LATCH -> STEP

    rig.release(hal::Control::Step1);
}
