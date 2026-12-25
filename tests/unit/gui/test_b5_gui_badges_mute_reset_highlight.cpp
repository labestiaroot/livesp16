// Bloque 5 Pass 2 Forensic QA (GUI):
//   - G1/G9/G12/G15/G16: StatusRow PAD/STRIP badges, Shell::dirty() on HardwareSurfaceState,
//     rt-toast-long clipping left of PAD badge, and boundary fuzzing (NaN/+Inf/-Inf/-0.5/>max).
//   - G2: universal padMuteView on Mixer (Racks & Tracks), DeviceMatrix (TRACKS & RACKS 1-16
//     with M/S micro-badges), Sequence (header band & BAR readout), SamplingEdit, LiveSampling.
//   - G5/G14: StepGrid multi-step heldMask halo + 3 lpx top bar and SequenceScreen::dirty().
//   - G17: SHIFT+Encoder Push parameter reset (normal, bound modal, multi-step heldMask,
//     non-lockable refusal, toast format, touchedMs_, preserving SHIFT+SelectorPush).
//   - G18: ParamColumn / KnobStrip encoder highlight on turn and press (touched=false vs true).
#include "gui/core/Columns.h"
#include "gui/core/Layout.h"
#include "gui/core/Popup.h"
#include "gui/core/Shell.h"
#include "gui/core/Timing.h"
#include "gui/core/Touch.h"
#include "gui/render/DrawList.h"
#include "gui/screens/Screens.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/ChannelStrip.h"
#include "gui/widgets/FolderTabs.h"
#include "gui/widgets/KnobStrip.h"
#include "gui/widgets/ParamColumn.h"
#include "gui/widgets/RingView.h"
#include "gui/widgets/StatusRow.h"
#include "gui/widgets/StepGrid.h"
#include "hal/Controls.h"
#include "params/Params.h"
#include "viewmodel/FeedsView.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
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
namespace tk = gui::tokens;
using Kind = hal::ControlEvent::Kind;

float fixedMeasure(gui::TextStyleId style, std::string_view text) noexcept
{
    const float perChar = (style == gui::TextStyleId::Caption) ? 7.0f : 8.0f;
    return perChar * static_cast<float>(text.size());
}

class B5ParamSource final : public gui::ParamSource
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

    static std::uint16_t normalizeScope(std::string_view key, std::uint16_t scope) noexcept
    {
        if (key.starts_with("ui.") || key.starts_with("sampling.") || key.starts_with("live."))
            return 0u;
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
        return 0.0f;
    }

    void set(std::string_view key, std::uint16_t scope, float value) override
    {
        const auto sc = normalizeScope(key, scope);
        if (const auto* p = params::find(key))
        {
            vals_[{std::string(key), sc}] = static_cast<float>(p->clamp(static_cast<double>(value)));
            return;
        }
        if (const auto* c = spec(key))
        {
            vals_[{std::string(key), sc}] = c->clamp(value);
            return;
        }
        vals_[{std::string(key), sc}] = value;
    }

    void setLock(std::string_view key, std::uint16_t scope, int step, float value) override
    {
        if (step < 1 || step > base::kStepsPerPattern)
            return;
        const auto sc = normalizeScope(key, scope);
        if (const auto* c = spec(key))
            value = c->clamp(value);
        locks_[{std::string(key), sc}][static_cast<std::size_t>(step - 1)] = value;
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
        out = *slot;
        return true;
    }

private:
    using Key = std::pair<std::string, std::uint16_t>;
    using StepLocks = std::array<std::optional<float>, base::kStepsPerPattern>;
    std::map<Key, float> vals_;
    std::map<Key, StepLocks> locks_;
};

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

struct B5Rig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    B5ParamSource values;
    viewmodel::HardwareSurfaceState hw{};
    bool hwPresent = false;
    gui::screens::DeviceMatrixView matrixView{};
    bool matrixPresent = false;
    std::vector<gui::UiCommand> cmds;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 5000.0;

    B5Rig()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);

        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &fixedMeasure;
        cfg.views = [this](std::string_view name) -> const void*
        {
            if (name == viewmodel::kSurfaceStateView)
                return hwPresent ? static_cast<const void*>(&hw) : nullptr;
            if (name == "device.matrix")
                return matrixPresent ? static_cast<const void*>(&matrixView) : nullptr;
            return nullptr;
        };
        cfg.commands = [this](const gui::UiCommand& c)
        {
            cmds.push_back(c);
            if (c.id == "mixer.toggleLayer" && shell)
                shell->state().mixerLayer = (c.a != 0) ? 1 : 0;
            return true;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
        frame(2);
    }

    void frame(int count = 1, double dtMs = 500.0)
    {
        for (int i = 0; i < count; ++i)
        {
            now += dtMs;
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

    void press(hal::Control c, std::int16_t value = 127) { shell->dispatch({Kind::Press, c, value}, now); }
    void release(hal::Control c) { shell->dispatch({Kind::Release, c, 0}, now); }
    void turn(hal::Control c, std::int16_t detents) { shell->dispatch({Kind::Turn, c, detents}, now); }
};

bool approx(float a, float b, float eps = 0.05f) noexcept
{
    return std::fabs(a - b) <= eps;
}

bool rectEq(const gui::RectF& a, const gui::RectF& b, float eps = 0.05f) noexcept
{
    return approx(a.x, b.x, eps) && approx(a.y, b.y, eps) && approx(a.w, b.w, eps) && approx(a.h, b.h, eps);
}

bool allCmdsFinite(const gui::DrawList& dl) noexcept
{
    for (const auto& c : dl.commands())
    {
        if (! std::isfinite(c.rect.x) || ! std::isfinite(c.rect.y) || ! std::isfinite(c.rect.w) ||
            ! std::isfinite(c.rect.h) || c.rect.w < 0.0f || c.rect.h < 0.0f)
            return false;
    }
    return true;
}

const gui::DrawCmd* findTextInBand(const gui::DrawList& dl, std::string_view text, float yMin, float yMax) noexcept
{
    for (const auto& c : dl.commands())
    {
        if (c.op == gui::DrawCmd::Op::Text && c.rect.y >= yMin && c.rect.y <= yMax && dl.textOf(c) == text)
            return &c;
    }
    return nullptr;
}

const gui::DrawCmd* findBadgeRectForText(const gui::DrawList& dl, const gui::DrawCmd& textCmd, float expectedH,
                                         gui::DrawCmd::Op op) noexcept
{
    for (const auto& c : dl.commands())
    {
        if (c.op != op || ! approx(c.rect.h, expectedH))
            continue;
        if (textCmd.rect.x >= c.rect.x && textCmd.rect.x <= c.rect.right() && textCmd.rect.y >= c.rect.y &&
            textCmd.rect.y <= c.rect.bottom())
            return &c;
    }
    return nullptr;
}

const gui::DrawCmd* findFillInRect(const gui::DrawList& dl, const gui::RectF& r, std::uint32_t argb) noexcept
{
    for (const auto& c : dl.commands())
    {
        if (c.op == gui::DrawCmd::Op::Fill && c.argb == argb && rectEq(c.rect, r))
            return &c;
    }
    return nullptr;
}

const gui::DrawCmd* findBarInside(const gui::DrawList& dl, const gui::RectF& parent, float barH,
                                  std::uint32_t argb) noexcept
{
    for (const auto& c : dl.commands())
    {
        if (c.op == gui::DrawCmd::Op::Fill && c.argb == argb && approx(c.rect.h, barH) && c.rect.x >= parent.x &&
            c.rect.right() <= parent.right() + 0.05f && c.rect.y >= parent.y &&
            c.rect.bottom() <= parent.bottom() + 0.05f)
            return &c;
    }
    return nullptr;
}

const gui::DrawCmd* findStrokeExact(const gui::DrawList& dl, const gui::RectF& r, float width,
                                    std::uint32_t argb) noexcept
{
    for (const auto& c : dl.commands())
    {
        if (c.op == gui::DrawCmd::Op::Stroke && c.argb == argb && approx(c.strokeWidth, width) && rectEq(c.rect, r))
            return &c;
    }
    return nullptr;
}

const gui::DrawCmd* findFillExact(const gui::DrawList& dl, const gui::RectF& r, std::uint32_t argb) noexcept
{
    return findFillInRect(dl, r, argb);
}

bool hasLastCommand(const std::vector<gui::UiCommand>& cmds, std::string_view id, int a) noexcept
{
    return ! cmds.empty() && cmds.back().id == id && cmds.back().a == a;
}

std::string expectedResetToast(const gui::ColumnSpec& spec, float val)
{
    char buf[32]{};
    const int len = std::clamp(spec.formatValue(val, buf, sizeof buf), 0, static_cast<int>(sizeof buf) - 1);
    gui::FixedText<48> msg{};
    msg.format("%.*s reset (%.*s)", static_cast<int>(spec.label.size()), spec.label.data(), len, buf);
    return std::string(msg.view());
}

gui::StatusRowModel baseStatusModel() noexcept
{
    static constexpr std::array<std::string_view, 1> kCrumbs{{"HOME"}};
    gui::StatusRowModel m{};
    m.breadcrumb = kCrumbs;
    return m;
}
} // namespace

// =====================================================================================================================
// 1. G1, G9, G12, G15, G16 — StatusRow PAD/STRIP badges, Shell::dirty(), toast clipping, and boundary fuzzing
// =====================================================================================================================

TEST_CASE("B5 G1/G9/G12/G15/G16: StatusRow PAD and STRIP badges render all modes, rack prefix, CAP and bars",
          "[gui][b5][statusrow]")
{
    B5Rig rig;
    const auto& p = gui::theme::palette();

    // Absent surface.state -> both PAD and STRIP badges are hidden.
    rig.hwPresent = false;
    rig.frame();
    const std::array<std::string_view, 16> kAllBadgeLabels{
        {"PLAY", "TRK", "MUTE", "SLICE", "SCALE", "CAP", "R\xC2\xB7PLAY", "R\xC2\xB7TRK", "R\xC2\xB7MUTE",
         "R\xC2\xB7SLICE", "R\xC2\xB7SCALE", "PIT", "RPT", "U1", "U2", "SCR"}};
    for (const auto lbl : kAllBadgeLabels)
        CHECK(findTextInBand(rig.dl, lbl, 0.0f, L::statusH) == nullptr);

    // Measure rightIndicatorsLeftX delta when hasSurfaceState toggles on.
    gui::StatusRow srWidget;
    auto mBase = baseStatusModel();
    srWidget.set(mBase);
    const float rightWithout = srWidget.rightIndicatorsLeftX(&fixedMeasure);
    mBase.hasSurfaceState = true;
    srWidget.set(mBase);
    const float rightWith = srWidget.rightIndicatorsLeftX(&fixedMeasure);
    CHECK(rightWith < rightWithout);

    // All 5 PAD modes without global rack prefix.
    rig.hwPresent = true;
    const std::array<std::string_view, 5> kPadLabels{{"PLAY", "TRK", "MUTE", "SLICE", "SCALE"}};
    for (std::uint8_t mode = 0; mode < 5; ++mode)
    {
        rig.hw = {};
        rig.hw.padMode = mode;
        rig.hw.stripMode = 0;
        rig.frame();
        REQUIRE(allCmdsFinite(rig.dl));
        const auto* padTxt = findTextInBand(rig.dl, kPadLabels[mode], 0.0f, L::statusH);
        REQUIRE(padTxt != nullptr);
        const auto* padStroke = findBadgeRectForText(rig.dl, *padTxt, 20.0f, gui::DrawCmd::Op::Stroke);
        const auto* padFill = findBadgeRectForText(rig.dl, *padTxt, 20.0f, gui::DrawCmd::Op::Fill);
        REQUIRE(padStroke != nullptr);
        REQUIRE(padFill != nullptr);
        CHECK(padStroke->rect.w >= 46.0f);
        CHECK(padStroke->rect.x >= 0.0f);
        CHECK(padStroke->rect.right() <= L::canvasW);
        if (mode == 2)
        {
            CHECK(padStroke->argb == p.accent);
            CHECK(padFill->argb == gui::theme::withOpacity(p.accent, 0.16f));
        }
        else
        {
            CHECK(padStroke->argb == p.borderStrong);
            CHECK(padFill->argb == p.surface2);
        }

        const auto* stripTxt = findTextInBand(rig.dl, "PIT", 0.0f, L::statusH);
        REQUIRE(stripTxt != nullptr);
        const auto* stripStroke = findBadgeRectForText(rig.dl, *stripTxt, 20.0f, gui::DrawCmd::Op::Stroke);
        REQUIRE(stripStroke != nullptr);
        CHECK(stripStroke->rect.w >= 38.0f);
        CHECK(padStroke->rect.right() < stripStroke->rect.x);
    }

    // All 5 PAD modes with globalRackPads = 1.
    const std::array<std::string_view, 5> kRackLabels{
        {"R\xC2\xB7PLAY", "R\xC2\xB7TRK", "R\xC2\xB7MUTE", "R\xC2\xB7SLICE", "R\xC2\xB7SCALE"}};
    for (std::uint8_t mode = 0; mode < 5; ++mode)
    {
        rig.hw = {};
        rig.hw.padMode = mode;
        rig.hw.globalRackPads = 1;
        rig.frame();
        CHECK(findTextInBand(rig.dl, kRackLabels[mode], 0.0f, L::statusH) != nullptr);
    }

    // padsCaptured overrides padMode, heldPadMode, modeHoldActive, and globalRackPads.
    rig.hw = {};
    rig.hw.padMode = 2;
    rig.hw.heldPadMode = 4;
    rig.hw.modeHoldActive = 1;
    rig.hw.globalRackPads = 1;
    rig.hw.padsCaptured = 1;
    rig.frame();
    {
        const auto* capTxt = findTextInBand(rig.dl, "CAP", 0.0f, L::statusH);
        REQUIRE(capTxt != nullptr);
        CHECK(capTxt->argb == p.warn);
        const auto* capStroke = findBadgeRectForText(rig.dl, *capTxt, 20.0f, gui::DrawCmd::Op::Stroke);
        const auto* capFill = findBadgeRectForText(rig.dl, *capTxt, 20.0f, gui::DrawCmd::Op::Fill);
        REQUIRE(capStroke != nullptr);
        REQUIRE(capFill != nullptr);
        CHECK(capStroke->argb == p.warn);
        CHECK(capFill->argb == gui::theme::withOpacity(p.warn, 0.18f));
    }

    // modeHoldActive shows heldPadMode and draws progress bar iff modeHoldProgress > 0.
    rig.hw = {};
    rig.hw.padMode = 0;
    rig.hw.heldPadMode = 2;
    rig.hw.modeHoldActive = 1;
    rig.hw.modeHoldProgress = 0.0f;
    rig.frame();
    {
        const auto* holdTxt = findTextInBand(rig.dl, "MUTE", 0.0f, L::statusH);
        REQUIRE(holdTxt != nullptr);
        CHECK(holdTxt->argb == p.accent);
        const auto* pr = findBadgeRectForText(rig.dl, *holdTxt, 20.0f, gui::DrawCmd::Op::Stroke);
        REQUIRE(pr != nullptr);
        CHECK(findBarInside(rig.dl, pr->rect, 2.0f, p.accent) == nullptr);
    }

    rig.hw.modeHoldProgress = 0.5f;
    rig.frame();
    {
        const auto* holdTxt = findTextInBand(rig.dl, "MUTE", 0.0f, L::statusH);
        REQUIRE(holdTxt != nullptr);
        const auto* pr = findBadgeRectForText(rig.dl, *holdTxt, 20.0f, gui::DrawCmd::Op::Stroke);
        REQUIRE(pr != nullptr);
        const auto* bgBar = findBarInside(rig.dl, pr->rect, 2.0f, p.border);
        const auto* fgBar = findBarInside(rig.dl, pr->rect, 2.0f, p.accent);
        REQUIRE(bgBar != nullptr);
        REQUIRE(fgBar != nullptr);
        CHECK(approx(bgBar->rect.w, pr->rect.w - 6.0f));
        CHECK(approx(fgBar->rect.w, std::max(2.0f, (pr->rect.w - 6.0f) * 0.5f)));
    }

    // Invalid heldPadMode (> 4) while modeHoldActive falls back to padMode.
    rig.hw.padMode = 1;
    rig.hw.heldPadMode = 255;
    rig.hw.modeHoldActive = 1;
    rig.hw.modeHoldProgress = 0.25f;
    rig.frame();
    CHECK(findTextInBand(rig.dl, "TRK", 0.0f, L::statusH) != nullptr);

    // All 5 STRIP modes + idle vs touched micro-bar.
    const std::array<std::string_view, 5> kStripLabels{{"PIT", "RPT", "U1", "U2", "SCR"}};
    for (std::uint8_t sm = 0; sm < 5; ++sm)
    {
        rig.hw = {};
        rig.hw.stripMode = sm;
        rig.hw.stripTouched = 0;
        rig.hw.stripPosition = 64.0f;
        rig.frame();
        const auto* sTxt = findTextInBand(rig.dl, kStripLabels[sm], 0.0f, L::statusH);
        REQUIRE(sTxt != nullptr);
        CHECK(sTxt->argb == p.text2);
        const auto* sr = findBadgeRectForText(rig.dl, *sTxt, 20.0f, gui::DrawCmd::Op::Stroke);
        REQUIRE(sr != nullptr);
        CHECK(sr->argb == p.borderStrong);
        CHECK(findBarInside(rig.dl, sr->rect, 2.0f, p.accent) == nullptr);
    }

    rig.hw = {};
    rig.hw.stripMode = 4;
    rig.hw.stripTouched = 1;
    rig.hw.stripPosition = 63.5f;
    rig.frame();
    {
        const auto* sTxt = findTextInBand(rig.dl, "SCR", 0.0f, L::statusH);
        REQUIRE(sTxt != nullptr);
        CHECK(sTxt->argb == p.accent);
        const auto* sr = findBadgeRectForText(rig.dl, *sTxt, 20.0f, gui::DrawCmd::Op::Stroke);
        REQUIRE(sr != nullptr);
        CHECK(sr->argb == p.accent);
        const auto* bgBar = findBarInside(rig.dl, sr->rect, 2.0f, p.border);
        const auto* fgBar = findBarInside(rig.dl, sr->rect, 2.0f, p.accent);
        REQUIRE(bgBar != nullptr);
        REQUIRE(fgBar != nullptr);
        CHECK(approx(fgBar->rect.w, std::max(2.0f, (sr->rect.w - 6.0f) * (63.5f / 127.0f))));
    }
}

TEST_CASE("B5 G1/G9/G15/G16: StatusRow boundary fuzzing for modeHoldProgress and stripPosition",
          "[gui][b5][statusrow][fuzz]")
{
    const auto& p = gui::theme::palette();
    gui::FocusState focus;
    gui::UiContext ctx{p, &fixedMeasure, 1000.0, focus};
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float pinf = std::numeric_limits<float>::infinity();
    const float ninf = -std::numeric_limits<float>::infinity();

    struct HoldCase
    {
        float progress;
        bool expectBar;
        float expectedFrac;
    };
    const std::array<HoldCase, 8> kHoldCases{{
        {0.0f, false, 0.0f},
        {0.5f, true, 0.5f},
        {1.0f, true, 1.0f},
        {qnan, false, 0.0f},
        {pinf, true, 1.0f},
        {ninf, false, 0.0f},
        {-0.5f, false, 0.0f},
        {2.5f, true, 1.0f},
    }};
    for (const auto& tc : kHoldCases)
    {
        CAPTURE(tc.progress);
        gui::StatusRow sr;
        auto m = baseStatusModel();
        m.hasSurfaceState = true;
        m.modeHoldActive = true;
        m.heldPadMode = 3;
        m.modeHoldProgress = tc.progress;
        sr.set(m);
        gui::DrawList dl;
        sr.build(dl, ctx);
        REQUIRE(allCmdsFinite(dl));
        const auto* txt = findTextInBand(dl, "SLICE", 0.0f, L::statusH);
        REQUIRE(txt != nullptr);
        const auto* badge = findBadgeRectForText(dl, *txt, 20.0f, gui::DrawCmd::Op::Stroke);
        REQUIRE(badge != nullptr);
        const auto* fg = findBarInside(dl, badge->rect, 2.0f, p.accent);
        if (! tc.expectBar)
        {
            CHECK(fg == nullptr);
        }
        else
        {
            REQUIRE(fg != nullptr);
            const float maxW = badge->rect.w - 6.0f;
            CHECK(fg->rect.w >= 2.0f);
            CHECK(fg->rect.w <= maxW + 0.05f);
            CHECK(approx(fg->rect.w, std::max(2.0f, maxW * tc.expectedFrac)));
        }
    }

    struct StripCase
    {
        float pos;
        bool expectBar;
        float expectedFrac;
    };
    const std::array<StripCase, 10> kStripCases{{
        {-1.0f, false, 0.0f},
        {-0.5f, false, 0.0f},
        {qnan, false, 0.0f},
        {ninf, false, 0.0f},
        {0.0f, true, 0.0f},
        {1.5f, true, 1.5f / 127.0f},
        {63.5f, true, 63.5f / 127.0f},
        {127.0f, true, 1.0f},
        {200.0f, true, 1.0f},
        {pinf, true, 1.0f},
    }};
    for (const auto& tc : kStripCases)
    {
        CAPTURE(tc.pos);
        gui::StatusRow sr;
        auto m = baseStatusModel();
        m.hasSurfaceState = true;
        m.stripMode = 2;
        m.stripTouched = true;
        m.stripPosition = tc.pos;
        sr.set(m);
        gui::DrawList dl;
        sr.build(dl, ctx);
        REQUIRE(allCmdsFinite(dl));
        const auto* txt = findTextInBand(dl, "U1", 0.0f, L::statusH);
        REQUIRE(txt != nullptr);
        const auto* badge = findBadgeRectForText(dl, *txt, 20.0f, gui::DrawCmd::Op::Stroke);
        REQUIRE(badge != nullptr);
        const auto* fg = findBarInside(dl, badge->rect, 2.0f, p.accent);
        if (! tc.expectBar)
        {
            CHECK(fg == nullptr);
        }
        else
        {
            REQUIRE(fg != nullptr);
            const float maxW = badge->rect.w - 6.0f;
            CHECK(fg->rect.w >= 2.0f);
            CHECK(fg->rect.w <= maxW + 0.05f);
            CHECK(approx(fg->rect.w, std::max(2.0f, maxW * tc.expectedFrac)));
        }
    }

    // Out-of-range mode indices clamp safely.
    {
        gui::StatusRow sr;
        auto m = baseStatusModel();
        m.hasSurfaceState = true;
        m.padMode = 255;
        m.globalRackPads = true;
        m.stripMode = 255;
        sr.set(m);
        gui::DrawList dl;
        sr.build(dl, ctx);
        CHECK(findTextInBand(dl, "R\xC2\xB7SCALE", 0.0f, L::statusH) != nullptr);
        CHECK(findTextInBand(dl, "SCR", 0.0f, L::statusH) != nullptr);
    }
}

TEST_CASE("B5 G12: Shell::dirty() fires on every HardwareSurfaceState field transition", "[gui][b5][shell]")
{
    B5Rig rig;
    REQUIRE(rig.shell->open("home"));
    rig.frame(3, 500.0);
    REQUIRE_FALSE(rig.shell->dirty(rig.now));

    auto expectDirtyThenClean = [&](const char* label, auto mutate)
    {
        CAPTURE(label);
        mutate();
        CHECK(rig.shell->dirty(rig.now));
        rig.frame(1, 50.0);
        CHECK_FALSE(rig.shell->dirty(rig.now));
    };

    expectDirtyThenClean("hwPresent false->true", [&] { rig.hwPresent = true; });
    expectDirtyThenClean("padMode", [&] { rig.hw.padMode = 2; });
    expectDirtyThenClean("heldPadMode", [&] { rig.hw.heldPadMode = 3; });
    expectDirtyThenClean("modeHoldActive", [&] { rig.hw.modeHoldActive = 1; });
    expectDirtyThenClean("stripMode", [&] { rig.hw.stripMode = 4; });
    expectDirtyThenClean("stripTouched", [&] { rig.hw.stripTouched = 1; });
    expectDirtyThenClean("padsCaptured", [&] { rig.hw.padsCaptured = 1; });
    expectDirtyThenClean("globalRackPads", [&] { rig.hw.globalRackPads = 1; });
    expectDirtyThenClean("stripPosition", [&] { rig.hw.stripPosition = 42.0f; });
    expectDirtyThenClean("modeHoldProgress", [&] { rig.hw.modeHoldProgress = 0.75f; });
    expectDirtyThenClean("hwPresent true->false", [&] { rig.hwPresent = false; });
}

TEST_CASE("B5 G16: rt-toast-long clips strictly to the left of StatusRow PAD badge with zero overlap",
          "[gui][b5][statusrow][toast]")
{
    B5Rig rig;
    rig.hwPresent = true;
    rig.hw = {};
    rig.hw.padMode = 3;
    rig.hw.heldPadMode = 3;
    rig.hw.modeHoldActive = 1;
    rig.hw.modeHoldProgress = 0.5f;
    rig.hw.globalRackPads = 1;
    rig.hw.stripMode = 4;
    rig.hw.stripTouched = 1;
    rig.hw.stripPosition = 90.0f;
    rig.shell->state().padMuteView = gui::UiState::PadMuteView::Mute;
    rig.shell->state().cpu.set("DSP 37%");
    rig.frame(2);

    rig.shell->showToast(
        "rt-toast-long: Real-time audio buffer notification message deliberately exceeding StatusRow slot width");
    rig.frame(1, 50.0);
    REQUIRE(allCmdsFinite(rig.dl));

    const auto* padTxt = findTextInBand(rig.dl, "R\xC2\xB7SLICE", 0.0f, L::statusH);
    REQUIRE(padTxt != nullptr);
    const auto* padBadge = findBadgeRectForText(rig.dl, *padTxt, 20.0f, gui::DrawCmd::Op::Stroke);
    REQUIRE(padBadge != nullptr);

    const gui::DrawCmd* toastPill = nullptr;
    const gui::DrawCmd* toastText = nullptr;
    for (const auto& c : rig.dl.commands())
    {
        if (c.op == gui::DrawCmd::Op::Fill && approx(c.rect.y, L::toastY) && approx(c.rect.h, L::toastH))
            toastPill = &c;
        if (c.op == gui::DrawCmd::Op::Text && c.rect.y >= L::toastY && c.rect.y <= L::toastY + L::toastH)
        {
            const auto sv = rig.dl.textOf(c);
            if (sv.find("rt-toast-long") != std::string_view::npos)
                toastText = &c;
        }
    }
    REQUIRE(toastPill != nullptr);
    REQUIRE(toastText != nullptr);
    CHECK(toastPill->rect.w > 0.0f);
    CHECK(toastPill->rect.right() <= padBadge->rect.x);
    CHECK(toastPill->rect.right() <= padBadge->rect.x - L::toastMinPad + 0.05f);
    const std::string_view shown = rig.dl.textOf(*toastText);
    CHECK(shown.ends_with("..."));
    const float textEnd = toastText->rect.x + fixedMeasure(toastText->style, shown);
    CHECK(textEnd <= padBadge->rect.x);
}

// =====================================================================================================================
// 2. G2 — Universal padMuteView across 5 screens
// =====================================================================================================================

TEST_CASE("B5 G2: MixerScreen RACKS and TRACKS layers handle padMuteView Mute/Solo and mark dirty",
          "[gui][b5][g2][mixer]")
{
    B5Rig rig;
    const auto& p = gui::theme::palette();
    REQUIRE(rig.shell->open("mixer"));
    rig.frame(2);
    REQUIRE(rig.shell->body() != nullptr);
    CHECK_FALSE(rig.shell->body()->dirty(rig.now));

    constexpr float kStripTop = L::contentTop + 44.0f + 8.0f;
    constexpr float kStripH = L::contentBottom - 8.0f - kStripTop;
    const gui::RectF bodyBox{16.0f, L::contentTop + 44.0f, 1248.0f, L::contentH - 44.0f};

    // Layer 0 (RACKS): Mute
    rig.shell->state().padMuteView = gui::UiState::PadMuteView::Mute;
    CHECK(rig.shell->body()->dirty(rig.now));
    rig.frame();
    CHECK(findStrokeExact(rig.dl, bodyBox, 2.0f, p.accent) != nullptr);
    rig.cmds.clear();
    const auto ch3 = gui::ChannelStrip::d2Rect(3, kStripTop, kStripH);
    rig.tap(ch3.x + ch3.w * 0.5f, ch3.y + ch3.h * 0.5f);
    REQUIRE(hasLastCommand(rig.cmds, "rack.toggleMute", 2));

    // Layer 0 (RACKS): Solo
    rig.shell->state().padMuteView = gui::UiState::PadMuteView::Solo;
    CHECK(rig.shell->body()->dirty(rig.now));
    rig.frame();
    CHECK(findStrokeExact(rig.dl, bodyBox, 2.0f, p.warn) != nullptr);
    rig.cmds.clear();
    const auto ch5 = gui::ChannelStrip::d2Rect(5, kStripTop, kStripH);
    rig.tap(ch5.x + ch5.w * 0.5f, ch5.y + ch5.h * 0.5f);
    REQUIRE(hasLastCommand(rig.cmds, "rack.toggleSolo", 4));

    // Switch to Layer 1 (TRACKS) via tab tap with padMuteView off.
    rig.shell->state().padMuteView = gui::UiState::PadMuteView::None;
    rig.frame();
    rig.tap(16.0f + 160.0f + 4.0f + 80.0f, L::contentTop + 22.0f);
    REQUIRE(rig.shell->state().mixerLayer == 1);

    // Layer 1 (TRACKS): Mute & Solo
    rig.shell->state().padMuteView = gui::UiState::PadMuteView::Mute;
    rig.frame();
    rig.cmds.clear();
    const auto ch4 = gui::ChannelStrip::d2Rect(4, kStripTop, kStripH);
    rig.tap(ch4.x + ch4.w * 0.5f, ch4.y + ch4.h * 0.5f);
    REQUIRE(hasLastCommand(rig.cmds, "track.toggleMute", 3));

    rig.shell->state().padMuteView = gui::UiState::PadMuteView::Solo;
    rig.frame();
    rig.cmds.clear();
    const auto ch16 = gui::ChannelStrip::d2Rect(16, kStripTop, kStripH);
    rig.tap(ch16.x + ch16.w * 0.5f, ch16.y + ch16.h * 0.5f);
    REQUIRE(hasLastCommand(rig.cmds, "track.toggleSolo", 15));
}

TEST_CASE("B5 G2: DeviceMatrix TRACKS and RACKS 1-16 handle padMuteView, draw M/S micro-badges and mark dirty",
          "[gui][b5][g2][matrix]")
{
    B5Rig rig;
    const auto& p = gui::theme::palette();
    rig.matrixPresent = true;
    rig.matrixView.changes = 1;
    rig.shell->state().tracks[1].muted = true;
    rig.shell->state().tracks[2].soloed = true;
    rig.shell->state().racks[0].mute = true;
    rig.shell->state().racks[3].solo = true;

    REQUIRE(rig.shell->open("device.matrix"));
    rig.frame(2);
    REQUIRE(rig.shell->body() != nullptr);
    CHECK_FALSE(rig.shell->body()->dirty(rig.now));

    // Tab 0 (TRACKS): Mute view, top accent bar, M/S micro-badges, tap row 2 -> track.toggleMute(2)
    rig.shell->state().padMuteView = gui::UiState::PadMuteView::Mute;
    CHECK(rig.shell->body()->dirty(rig.now));
    rig.frame();
    CHECK(findFillExact(rig.dl, {24.0f, 206.0f, 1224.0f, 2.0f}, p.accent) != nullptr);
    const auto* trkM = findTextInBand(rig.dl, "M", 256.0f, 300.0f);
    const auto* trkS = findTextInBand(rig.dl, "S", 304.0f, 348.0f);
    REQUIRE(trkM != nullptr);
    REQUIRE(trkS != nullptr);
    CHECK(trkM->argb == p.accent);
    CHECK(trkS->argb == p.warn);
    CHECK(findBadgeRectForText(rig.dl, *trkM, 18.0f, gui::DrawCmd::Op::Stroke) != nullptr);
    CHECK(findBadgeRectForText(rig.dl, *trkS, 18.0f, gui::DrawCmd::Op::Stroke) != nullptr);

    rig.cmds.clear();
    rig.tap(100.0f, 208.0f + 2.0f * 48.0f + 22.0f);
    REQUIRE_FALSE(rig.cmds.empty());
    CHECK(rig.cmds.back().id == "track.toggleMuteInRack");
    CHECK(rig.cmds.back().a == 0);
    CHECK(rig.cmds.back().b == 2);

    // Tab 0 (TRACKS): Solo view -> warn bar + track.toggleSoloInRack(0, 0)
    rig.shell->state().padMuteView = gui::UiState::PadMuteView::Solo;
    CHECK(rig.shell->body()->dirty(rig.now));
    rig.frame();
    CHECK(findFillExact(rig.dl, {24.0f, 206.0f, 1224.0f, 2.0f}, p.warn) != nullptr);
    rig.cmds.clear();
    rig.tap(100.0f, 208.0f + 22.0f);
    REQUIRE_FALSE(rig.cmds.empty());
    CHECK(rig.cmds.back().id == "track.toggleSoloInRack");
    CHECK(rig.cmds.back().a == 0);
    CHECK(rig.cmds.back().b == 0);

    // Tab 1 (RACKS 1-16): collapsed strip means body.h >= 540 -> rowH=28, pitch=32
    rig.shell->state().deviceMatrixTab = 1;
    rig.shell->state().padMuteView = gui::UiState::PadMuteView::Mute;
    rig.frame();
    CHECK(findFillExact(rig.dl, {24.0f, 198.0f, 968.0f, 2.0f}, p.accent) != nullptr);
    const float pitch = rig.shell->stripCollapsed() ? 32.0f : 28.0f;
    const float rowH = rig.shell->stripCollapsed() ? 28.0f : 24.0f;
    const auto* rkM = findTextInBand(rig.dl, "M", 200.0f, 200.0f + rowH);
    const auto* rkS = findTextInBand(rig.dl, "S", 200.0f + 3.0f * pitch, 200.0f + 3.0f * pitch + rowH);
    REQUIRE(rkM != nullptr);
    REQUIRE(rkS != nullptr);
    CHECK(rkM->argb == p.accent);
    CHECK(rkS->argb == p.warn);
    CHECK(findBadgeRectForText(rig.dl, *rkM, 18.0f, gui::DrawCmd::Op::Stroke) != nullptr);
    CHECK(findBadgeRectForText(rig.dl, *rkS, 18.0f, gui::DrawCmd::Op::Stroke) != nullptr);

    rig.cmds.clear();
    rig.tap(100.0f, 200.0f + 1.0f * pitch + rowH * 0.5f);
    REQUIRE(hasLastCommand(rig.cmds, "rack.toggleMute", 1));

    rig.shell->state().padMuteView = gui::UiState::PadMuteView::Solo;
    rig.frame();
    rig.cmds.clear();
    rig.tap(100.0f, 200.0f + 4.0f * pitch + rowH * 0.5f);
    REQUIRE(hasLastCommand(rig.cmds, "rack.toggleSolo", 4));
}

TEST_CASE("B5 G2: SequenceScreen header band and BAR readout handle padMuteView, draw chip and mark dirty",
          "[gui][b5][g2][sequence]")
{
    B5Rig rig;
    const auto& p = gui::theme::palette();
    REQUIRE(rig.shell->open("track.sequence"));
    rig.shell->state().selectedTrack = 6;
    rig.frame(2);
    REQUIRE(rig.shell->body() != nullptr);
    CHECK_FALSE(rig.shell->body()->dirty(rig.now));

    const float headerY = gui::StepGrid::kPanel.y + 20.0f;
    const float barX = 512.0f + 112.0f;
    const float barY = (L::contentBottom - 64.0f) + 32.0f;

    rig.shell->state().padMuteView = gui::UiState::PadMuteView::Mute;
    CHECK(rig.shell->body()->dirty(rig.now));
    rig.frame();
    CHECK(findFillExact(rig.dl, {gui::StepGrid::kPanel.x, gui::StepGrid::kPanel.y, gui::StepGrid::kPanel.w, 2.0f},
                        p.accent) != nullptr);
    const auto* muteChip = findTextInBand(rig.dl, "MUTE R01 T06", gui::StepGrid::kPanel.y, gui::StepGrid::kCellY);
    REQUIRE(muteChip != nullptr);
    CHECK(muteChip->argb == p.accent);

    rig.cmds.clear();
    rig.tap(200.0f, headerY);
    REQUIRE(hasLastCommand(rig.cmds, "track.toggleMute", 5));
    rig.cmds.clear();
    rig.tap(barX, barY);
    REQUIRE(hasLastCommand(rig.cmds, "track.toggleMute", 5));

    // Tapping a step cell does NOT emit track.toggleMute.
    const auto c1 = gui::StepGrid::cell(1);
    rig.cmds.clear();
    rig.tap(c1.x + c1.w * 0.5f, c1.y + c1.h * 0.5f);
    CHECK(rig.cmds.empty());

    // Solo view
    rig.shell->state().padMuteView = gui::UiState::PadMuteView::Solo;
    CHECK(rig.shell->body()->dirty(rig.now));
    rig.frame();
    const auto* soloChip = findTextInBand(rig.dl, "SOLO R01 T06", gui::StepGrid::kPanel.y, gui::StepGrid::kCellY);
    REQUIRE(soloChip != nullptr);
    CHECK(soloChip->argb == p.warn);

    rig.cmds.clear();
    rig.tap(200.0f, headerY);
    REQUIRE(hasLastCommand(rig.cmds, "track.toggleSolo", 5));
    rig.cmds.clear();
    rig.tap(barX, barY);
    REQUIRE(hasLastCommand(rig.cmds, "track.toggleSolo", 5));
}

TEST_CASE("B5 G2: SamplingEditScreen handles padMuteView via editor tap and pads, marks dirty",
          "[gui][b5][g2][sampling-edit]")
{
    B5Rig rig;
    const auto& p = gui::theme::palette();
    REQUIRE(rig.shell->open("sampling.edit"));
    rig.shell->state().selectedTrack = 4;
    rig.frame(2);
    REQUIRE(rig.shell->body() != nullptr);
    CHECK_FALSE(rig.shell->body()->dirty(rig.now));

    const gui::RectF kEditor{296.0f, L::editorY, 916.0f, L::editorH};

    rig.shell->state().padMuteView = gui::UiState::PadMuteView::Mute;
    CHECK(rig.shell->body()->dirty(rig.now));
    rig.frame();
    CHECK(findStrokeExact(rig.dl, kEditor, 2.0f, p.accent) != nullptr);

    rig.cmds.clear();
    rig.tap(kEditor.x + kEditor.w * 0.5f, kEditor.y + kEditor.h * 0.5f);
    REQUIRE(hasLastCommand(rig.cmds, "track.toggleMute", 3));

    rig.cmds.clear();
    rig.press(hal::Control::Pad9);
    REQUIRE(hasLastCommand(rig.cmds, "track.toggleMute", 8));

    rig.shell->state().padMuteView = gui::UiState::PadMuteView::Solo;
    CHECK(rig.shell->body()->dirty(rig.now));
    rig.frame();
    CHECK(findStrokeExact(rig.dl, kEditor, 2.0f, p.warn) != nullptr);

    rig.cmds.clear();
    rig.tap(kEditor.x + kEditor.w * 0.5f, kEditor.y + kEditor.h * 0.5f);
    REQUIRE(hasLastCommand(rig.cmds, "track.toggleSolo", 3));

    rig.cmds.clear();
    rig.press(hal::Control::Pad2);
    REQUIRE(hasLastCommand(rig.cmds, "track.toggleSolo", 1));
}

TEST_CASE("B5 G2: LiveSamplingScreen handles padMuteView via RingView tap and pads, marks dirty",
          "[gui][b5][g2][live-sampling]")
{
    B5Rig rig;
    const auto& p = gui::theme::palette();
    rig.shell->state().selectedTrack = 7;
    REQUIRE(rig.shell->open("sampling.live"));
    rig.frame(2);
    REQUIRE(rig.shell->body() != nullptr);
    CHECK_FALSE(rig.shell->body()->dirty(rig.now));

    rig.shell->state().padMuteView = gui::UiState::PadMuteView::Mute;
    CHECK(rig.shell->body()->dirty(rig.now));
    rig.frame();
    CHECK(findStrokeExact(rig.dl, gui::RingView::kRect, 2.0f, p.accent) != nullptr);

    rig.cmds.clear();
    rig.tap(gui::RingView::kRect.x + gui::RingView::kRect.w * 0.5f,
            gui::RingView::kRect.y + gui::RingView::kRect.h * 0.5f);
    REQUIRE(hasLastCommand(rig.cmds, "track.toggleMute", 6));

    rig.cmds.clear();
    rig.press(hal::Control::Pad10);
    REQUIRE(hasLastCommand(rig.cmds, "track.toggleMute", 9));

    rig.shell->state().padMuteView = gui::UiState::PadMuteView::Solo;
    CHECK(rig.shell->body()->dirty(rig.now));
    rig.frame();
    CHECK(findStrokeExact(rig.dl, gui::RingView::kRect, 2.0f, p.warn) != nullptr);

    rig.cmds.clear();
    rig.tap(gui::RingView::kRect.x + gui::RingView::kRect.w * 0.5f,
            gui::RingView::kRect.y + gui::RingView::kRect.h * 0.5f);
    REQUIRE(hasLastCommand(rig.cmds, "track.toggleSolo", 6));

    rig.cmds.clear();
    rig.press(hal::Control::Pad3);
    REQUIRE(hasLastCommand(rig.cmds, "track.toggleSolo", 2));
}

// =====================================================================================================================
// 3. G5, G14 — StepGrid multi-step heldMask and SequenceScreen::dirty()
// =====================================================================================================================

TEST_CASE("B5 G5/G14: StepGrid draws halo and 3 lpx top bar for all heldMask bits and SequenceScreen::dirty reacts",
          "[gui][b5][stepgrid]")
{
    const auto& p = gui::theme::palette();
    const auto haloCol = gui::theme::withOpacity(p.mod, 0.22f);
    gui::FocusState focus;
    gui::UiContext ctx{p, &fixedMeasure, 1000.0, focus};

    auto checkHeldSteps = [&](const gui::DrawList& dl, std::uint16_t expectedMask)
    {
        for (int n = 1; n <= gui::kStepsPerBar; ++n)
        {
            const auto r = gui::StepGrid::cell(n);
            const gui::RectF halo{r.x - 2.0f, r.y - 2.0f, r.w + 4.0f, r.h + 4.0f};
            const gui::RectF topBar{r.x, r.y, r.w, 3.0f};
            const bool expect = ((expectedMask >> (n - 1)) & 1u) != 0;
            CAPTURE(n, expect);
            CHECK((findFillExact(dl, halo, haloCol) != nullptr) == expect);
            CHECK((findFillExact(dl, topBar, p.mod) != nullptr) == expect);
        }
    };

    // Direct StepGrid: 0 bits -> no halo/top bar.
    {
        gui::StepGridModel m{};
        m.colour = p.accent;
        gui::DrawList dl;
        gui::StepGrid::draw(dl, ctx, m);
        checkHeldSteps(dl, 0u);
    }

    // Direct StepGrid: multi-step bits 0, 3, 15 (steps 1, 4, 16).
    {
        constexpr std::uint16_t kMask = static_cast<std::uint16_t>((1u << 0) | (1u << 3) | (1u << 15));
        gui::StepGridModel m{};
        m.colour = p.accent;
        m.heldMask = kMask;
        gui::DrawList dl;
        gui::StepGrid::draw(dl, ctx, m);
        checkHeldSteps(dl, kMask);
    }

    // Direct StepGrid: legacy single heldStep = 7.
    {
        gui::StepGridModel m{};
        m.colour = p.accent;
        m.heldStep = 7;
        gui::DrawList dl;
        gui::StepGrid::draw(dl, ctx, m);
        checkHeldSteps(dl, static_cast<std::uint16_t>(1u << 6));
    }

    // SequenceScreen::dirty() reacts immediately to stepHeldMask transitions.
    B5Rig rig;
    REQUIRE(rig.shell->open("track.sequence"));
    rig.frame(2);
    REQUIRE(rig.shell->body() != nullptr);
    CHECK_FALSE(rig.shell->body()->dirty(rig.now));

    constexpr std::uint16_t kMulti = static_cast<std::uint16_t>((1u << 0) | (1u << 3) | (1u << 15));
    rig.shell->state().stepHeldMask = kMulti;
    CHECK(rig.shell->body()->dirty(rig.now));
    rig.frame();
    checkHeldSteps(rig.dl, kMulti);
    CHECK_FALSE(rig.shell->body()->dirty(rig.now));

    constexpr std::uint16_t kTwo = static_cast<std::uint16_t>((1u << 0) | (1u << 15));
    rig.shell->state().stepHeldMask = kTwo;
    CHECK(rig.shell->body()->dirty(rig.now));
    rig.frame();
    checkHeldSteps(rig.dl, kTwo);

    rig.shell->state().stepHeldMask = 0u;
    CHECK(rig.shell->body()->dirty(rig.now));
    rig.frame();
    checkHeldSteps(rig.dl, 0u);
    CHECK_FALSE(rig.shell->body()->dirty(rig.now));
}

// =====================================================================================================================
// 4. G17 — SHIFT + Encoder Push parameter reset
// =====================================================================================================================

TEST_CASE("B5 G17: SHIFT+Encoder Push resets normal, modal, and multi-step params and preserves SHIFT+SelectorPush",
          "[gui][b5][g17][reset]")
{
    B5Rig rig;
    REQUIRE(rig.shell->open("home"));
    rig.frame(2);

    const auto scope = rig.shell->state().trackScope();
    const auto* pitchSpec = gui::columns::find("playback.pitch");
    const auto* volSpec = gui::columns::find("track.volume");
    const auto* atkSpec = gui::columns::find("env.attack");
    REQUIRE(pitchSpec != nullptr);
    REQUIRE(volSpec != nullptr);
    REQUIRE(atkSpec != nullptr);
    REQUIRE(pitchSpec->hasDefault);
    REQUIRE(volSpec->hasDefault);
    REQUIRE(atkSpec->hasDefault);

    // 1. Normal screen: SHIFT + Knob3 (playback.pitch) resets to defaultValue, sets touched, emits exact toast.
    rig.values.set("playback.pitch", scope, 7.0f);
    rig.press(hal::Control::Shift);
    rig.press(hal::Control::Knob3);
    rig.release(hal::Control::Knob3);
    rig.release(hal::Control::Shift);
    CHECK(rig.values.get("playback.pitch", scope) == Catch::Approx(pitchSpec->defaultValue));
    rig.frame(1, 50.0);
    CHECK(rig.shell->strip().model().columns[2].touched);
    const std::string pitchToast = expectedResetToast(*pitchSpec, pitchSpec->defaultValue);
    CHECK(findTextInBand(rig.dl, pitchToast, 0.0f, L::statusH) != nullptr);

    // Touched highlight expires after timing::recentlyTouchedMs.
    rig.frame(1, gui::timing::recentlyTouchedMs + 50.0);
    CHECK_FALSE(rig.shell->strip().model().columns[2].touched);

    // Pressing Knob3 WITHOUT SHIFT does not reset.
    rig.values.set("playback.pitch", scope, 5.0f);
    rig.press(hal::Control::Knob3);
    rig.release(hal::Control::Knob3);
    CHECK(rig.values.get("playback.pitch", scope) == Catch::Approx(5.0f));

    // 2. Bound modal: SHIFT + Knob2 resets modal's bound column; unbound Knob4 leaves background intact.
    rig.values.set("env.attack", scope, 88.0f);
    rig.values.set("playback.stretch", scope, 2.0f);
    rig.shell->showPopup(std::make_unique<BoundModalPopup>(
        "MODAL RESET", std::vector<gui::PopupBinding>{{0, "playback.pitch"}, {1, "env.attack"}}));
    rig.frame(2);
    rig.press(hal::Control::Shift);
    rig.press(hal::Control::Knob2);
    rig.release(hal::Control::Knob2);
    rig.press(hal::Control::Knob4);
    rig.release(hal::Control::Knob4);
    rig.release(hal::Control::Shift);
    CHECK(rig.values.get("env.attack", scope) == Catch::Approx(atkSpec->defaultValue));
    CHECK(rig.values.get("playback.stretch", scope) == Catch::Approx(2.0f));
    rig.frame(1, 50.0);
    CHECK(rig.shell->strip().model().columns[1].touched);
    const std::string atkToast = expectedResetToast(*atkSpec, atkSpec->defaultValue);
    CHECK(findTextInBand(rig.dl, atkToast, 0.0f, L::statusH) != nullptr);

    // Dismiss modal with Back.
    rig.press(hal::Control::Back);
    rig.release(hal::Control::Back);
    rig.frame(2);

    // 3. Multi-step stepHeldMask active on SequenceScreen:
    //    - Knob1 (seq.offset, lockable) resets BOTH held step locks without altering base value.
    //    - Knob6 (seq.transpose, non-lockable) is left untouched.
    REQUIRE(rig.shell->open("track.sequence"));
    rig.shell->state().shownBar = 0;
    rig.shell->state().stepHeldMask = static_cast<std::uint16_t>((1u << 1) | (1u << 5));
    const auto* offsetSpec = gui::columns::find("seq.offset");
    const auto* transpSpec = gui::columns::find("seq.transpose");
    REQUIRE(offsetSpec != nullptr);
    REQUIRE(transpSpec != nullptr);
    REQUIRE(offsetSpec->lockable);
    REQUIRE_FALSE(transpSpec->lockable);

    rig.values.set("seq.offset", scope, 6.0f);
    rig.values.setLock("seq.offset", scope, 2, 12.0f);
    rig.values.setLock("seq.offset", scope, 6, -9.0f);
    rig.values.set("seq.transpose", scope, 4.0f);
    rig.frame(2);

    rig.press(hal::Control::Shift);
    rig.press(hal::Control::Knob1);
    rig.release(hal::Control::Knob1);
    rig.press(hal::Control::Knob6);
    rig.release(hal::Control::Knob6);
    rig.release(hal::Control::Shift);

    float lock2 = 999.0f;
    float lock6 = 999.0f;
    REQUIRE(rig.values.lockOf("seq.offset", scope, 2, lock2));
    REQUIRE(rig.values.lockOf("seq.offset", scope, 6, lock6));
    CHECK(lock2 == Catch::Approx(offsetSpec->defaultValue));
    CHECK(lock6 == Catch::Approx(offsetSpec->defaultValue));
    CHECK(rig.values.get("seq.offset", scope) == Catch::Approx(6.0f));
    CHECK(rig.values.get("seq.transpose", scope) == Catch::Approx(4.0f));

    rig.frame(1, 50.0);
    CHECK(rig.shell->strip().model().columns[0].touched);
    const std::string offsetToast = expectedResetToast(*offsetSpec, offsetSpec->defaultValue);
    CHECK(findTextInBand(rig.dl, offsetToast, 0.0f, L::statusH) != nullptr);

    // Clear stepHeldMask before rail check.
    rig.shell->state().stepHeldMask = 0u;

    // 4. Preserve SHIFT + SelectorPush (toggleRailFocus) on a screen with a rail (sampling.edit).
    REQUIRE(rig.shell->open("sampling.edit"));
    rig.frame(2);
    REQUIRE(rig.shell->focus().focused == -1);
    rig.press(hal::Control::Shift);
    rig.press(hal::Control::SelectorPush);
    rig.release(hal::Control::SelectorPush);
    CHECK(rig.shell->focus().focused >= 0);
    rig.press(hal::Control::SelectorPush);
    rig.release(hal::Control::SelectorPush);
    rig.release(hal::Control::Shift);
    CHECK(rig.shell->focus().focused == -1);
}

// =====================================================================================================================
// 5. G18 — Encoder highlight on ParamColumn / KnobStrip
// =====================================================================================================================

TEST_CASE("B5 G18: Turning or pressing encoder highlights ParamColumn and KnobStrip with fill, bars and accent value",
          "[gui][b5][g18][highlight]")
{
    const auto& p = gui::theme::palette();
    const auto* pitchSpec = gui::columns::find("playback.pitch");
    REQUIRE(pitchSpec != nullptr);

    constexpr int kCol = 2;
    const float x = L::columnX(kCol);
    const gui::RectF bodyTint{x + 2.0f, L::columnTop + 2.0f, L::columnW - 4.0f, L::columnH - 4.0f};
    const gui::RectF topBar{x + 2.0f, L::columnTop, L::columnW - 4.0f, 2.0f};
    const gui::RectF botBar{x + 2.0f, L::canvasH - 3.0f, L::columnW - 4.0f, 3.0f};
    const gui::RectF underline{x + 56.0f, L::columnUnderlineY, 96.0f, 2.0f};
    const gui::RectF leftEdge{x + 1.0f, L::columnTop, 2.0f, L::columnH};
    const gui::RectF rightEdge{x + L::columnW - 2.0f, L::columnTop, 2.0f, L::columnH};
    const auto tintCol = gui::theme::withOpacity(p.accent, 0.10f);
    const auto edgeCol = gui::theme::withOpacity(p.accent, 0.35f);
    const auto valTouchedCol = gui::theme::mix(p.text1, p.accent, 0.45f);

    // Direct ParamColumn & KnobStrip comparison: touched=false vs touched=true vs touched+disabled.
    gui::FocusState focus;
    gui::UiContext ctx{p, &fixedMeasure, 1000.0, focus};

    gui::KnobStrip strip;
    strip.model().tab = "TEST";
    auto& col = strip.model().columns[static_cast<std::size_t>(kCol)];
    col.spec = pitchSpec;
    col.value = 6.0f;

    auto findValueText = [&](const gui::DrawList& dl) -> const gui::DrawCmd*
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && approx(c.rect.y, L::columnValueY))
                return &c;
        return nullptr;
    };

    col.touched = false;
    col.disabled = false;
    gui::DrawList dlIdle;
    strip.build(dlIdle, ctx);
    CHECK(findFillExact(dlIdle, bodyTint, tintCol) == nullptr);
    CHECK(findFillExact(dlIdle, topBar, p.accent) == nullptr);
    CHECK(findFillExact(dlIdle, botBar, p.accent) == nullptr);
    CHECK(findFillExact(dlIdle, underline, p.accent) == nullptr);
    CHECK(findFillExact(dlIdle, leftEdge, edgeCol) == nullptr);
    CHECK(findFillExact(dlIdle, rightEdge, edgeCol) == nullptr);
    const auto* idleVal = findValueText(dlIdle);
    REQUIRE(idleVal != nullptr);
    CHECK(idleVal->argb == p.text1);

    col.touched = true;
    col.disabled = false;
    gui::DrawList dlTouched;
    strip.build(dlTouched, ctx);
    CHECK(findFillExact(dlTouched, bodyTint, tintCol) != nullptr);
    CHECK(findFillExact(dlTouched, topBar, p.accent) != nullptr);
    CHECK(findFillExact(dlTouched, botBar, p.accent) != nullptr);
    CHECK(findFillExact(dlTouched, underline, p.accent) != nullptr);
    CHECK(findFillExact(dlTouched, leftEdge, edgeCol) != nullptr);
    CHECK(findFillExact(dlTouched, rightEdge, edgeCol) != nullptr);
    const auto* touchedVal = findValueText(dlTouched);
    REQUIRE(touchedVal != nullptr);
    CHECK(touchedVal->argb == valTouchedCol);
    CHECK(touchedVal->argb != p.text1);

    col.touched = true;
    col.disabled = true;
    gui::DrawList dlDisabled;
    strip.build(dlDisabled, ctx);
    CHECK(findFillExact(dlDisabled, bodyTint, tintCol) == nullptr);
    CHECK(findFillExact(dlDisabled, topBar, p.accent) == nullptr);
    CHECK(findFillExact(dlDisabled, botBar, p.accent) == nullptr);
    CHECK(findFillExact(dlDisabled, leftEdge, edgeCol) == nullptr);
    CHECK(findFillExact(dlDisabled, rightEdge, edgeCol) == nullptr);

    // End-to-end via Shell: turning Knob3 activates highlight; expiring clears it; SHIFT+Knob3 press reactivates it.
    B5Rig rig;
    REQUIRE(rig.shell->open("home"));
    rig.frame(2);
    CHECK_FALSE(rig.shell->strip().model().columns[kCol].touched);
    CHECK(findFillExact(rig.dl, bodyTint, tintCol) == nullptr);

    rig.turn(hal::Control::Knob3, 1);
    rig.frame(1, 50.0);
    CHECK(rig.shell->strip().model().columns[kCol].touched);
    CHECK(findFillExact(rig.dl, bodyTint, tintCol) != nullptr);
    CHECK(findFillExact(rig.dl, topBar, p.accent) != nullptr);
    CHECK(findFillExact(rig.dl, botBar, p.accent) != nullptr);
    CHECK(findFillExact(rig.dl, leftEdge, edgeCol) != nullptr);
    CHECK(findFillExact(rig.dl, rightEdge, edgeCol) != nullptr);

    rig.frame(1, gui::timing::recentlyTouchedMs + 50.0);
    CHECK_FALSE(rig.shell->strip().model().columns[kCol].touched);
    CHECK(findFillExact(rig.dl, bodyTint, tintCol) == nullptr);

    rig.press(hal::Control::Shift);
    rig.press(hal::Control::Knob3);
    rig.release(hal::Control::Knob3);
    rig.release(hal::Control::Shift);
    rig.frame(1, 50.0);
    CHECK(rig.shell->strip().model().columns[kCol].touched);
    CHECK(findFillExact(rig.dl, bodyTint, tintCol) != nullptr);
    CHECK(findFillExact(rig.dl, topBar, p.accent) != nullptr);
    CHECK(findFillExact(rig.dl, botBar, p.accent) != nullptr);
    CHECK(findFillExact(rig.dl, leftEdge, edgeCol) != nullptr);
    CHECK(findFillExact(rig.dl, rightEdge, edgeCol) != nullptr);
}
