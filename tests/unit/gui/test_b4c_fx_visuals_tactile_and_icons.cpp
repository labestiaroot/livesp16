// PR-B4C Pass 2 (Sub-wave 2A) forensic unit tests for:
//   1. All 24 built-in FX visual mappings (fxvis::resolveVisualKind) and all 6 renderer families driven by silent vs
//      richly populated viewmodel::FxTelemetrySnapshot (plus CLAP plugin 6 macro faders and NaN/Inf sanitization).
//   2. EffectPanel::dirty() 60fps contract: triggers redraw on active seq bumps and returns cleanly to idle rest when
//      active drops to 0.
//   3. Tactile interaction via Shell::dispatch across all 6 families: zero-jump on kDown, Relative drag, Catch mode
//      (ghost/arrow before crossing, updates on cross), SHIFT+Tap Direct Set, floating TouchOverlay lifecycle, safe
//      double-tap resets (EQ Gain -> 0.0 dB, Utility Pan -> C), and SC / filter-mode badge taps.
//   4. TouchReorder horizontal drag (> 12 lpx emits device.move; clean tap <= 12 lpx selects without device.move) on
//      both EffectPanel (device.fx) and TrackMenu (track.menu).
//   5. EffectIcon 24/24 unique vector icons (0 fallbacks to "ext", non-empty finite draw streams, SVG output, pairwise
//      distinct DrawList signatures across sizes 24, 40 and 48 lpx).
#include "base/Limits.h"
#include "gui/core/Layout.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/core/TouchGesture.h"
#include "gui/screens/Screens.h"
#include "gui/screens/effects/EffectScreensGeometry.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/effects/visuals/VisualDraw.h"
#include "gui/screens/effects/visuals/VisualModel.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/screens/trackmenu/TrackMenuInternal.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/EffectIcon.h"
#include "hal/Controls.h"
#include "params/Ids.h"
#include "viewmodel/FeedsView.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
namespace fxvis = gui::screens::fxvis;
namespace fx_geom = gui::screens::effects_detail;
namespace tm_geom = gui::screens::trackmenu_detail;

constexpr std::array<std::string_view, 24> kBuiltinEffectIds{{
    "autoFilter", "chorus",        "compressor", "distortion", "ducker",      "flanger",  "gainTest", "delay",
    "lofi",       "masterLimiter", "multiDelay", "filter",     "multiReverb", "none",     "eq2",      "phaser",
    "plugin",     "reverb",        "saturator",  "delayBus",   "studioComp",  "studioEq", "utility",  "vpitch",
}};

float monospaceMeasure(gui::TextStyleId, std::string_view text) noexcept
{
    return 8.0f * static_cast<float>(text.size());
}

int formatBipolarDb(const void*, float v, char* buf, int size) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(std::max(size, 0)), "%+.1fdB", static_cast<double>(v));
}

int formatFilterMode(const void*, float v, char* buf, int size) noexcept
{
    static constexpr const char* kModes[5] = {"LP 12", "HP 12", "BP 12", "NOTCH", "LAD 24"};
    const int idx = std::clamp(static_cast<int>(std::lround(v)), 0, 4);
    return std::snprintf(buf, static_cast<std::size_t>(std::max(size, 0)), "%s", kModes[idx]);
}

int formatPan(const void*, float v, char* buf, int size) noexcept
{
    const int iv = static_cast<int>(std::lround(v));
    if (iv == 0)
        return std::snprintf(buf, static_cast<std::size_t>(std::max(size, 0)), "C");
    return std::snprintf(buf, static_cast<std::size_t>(std::max(size, 0)), "%c%d", iv < 0 ? 'L' : 'R', std::abs(iv));
}

int formatPct(const void*, float v, char* buf, int size) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(std::max(size, 0)), "%d%%",
                         static_cast<int>(std::lround(v * 100.0f)));
}

gui::ColumnSpec makeContSpec(std::string_view label, float lo, float hi, bool bipolar = false,
                             int (*fmt)(const void*, float, char*, int) noexcept = &formatPct) noexcept
{
    gui::ColumnSpec s{};
    s.label = label;
    s.kind = gui::ColumnSpec::Kind::Continuous;
    s.minValue = lo;
    s.maxValue = hi;
    s.bipolar = bipolar;
    s.coarseStep = (hi - lo) / 20.0f;
    s.fineStep = (hi - lo) / 100.0f;
    s.format = fmt;
    return s;
}

gui::ColumnSpec makeEnumSpec(std::string_view label, float maxIdx,
                             int (*fmt)(const void*, float, char*, int) noexcept = &formatFilterMode) noexcept
{
    gui::ColumnSpec s{};
    s.label = label;
    s.kind = gui::ColumnSpec::Kind::Enum;
    s.minValue = 0.0f;
    s.maxValue = maxIdx;
    s.coarseStep = 1.0f;
    s.fineStep = 1.0f;
    s.format = fmt;
    return s;
}

struct RecordedCmd
{
    std::string id;
    int a = 0;
    int b = 0;
    int c = 0;
};

class FxParamSource final : public gui::ParamSource
{
public:
    void registerSpec(std::string_view key, gui::ColumnSpec s, float defaultValue)
    {
        const std::string k(key);
        specs_[k] = s;
        defaults_[k] = defaultValue;
    }

    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        const auto it = specs_.find(std::string(key));
        return it == specs_.end() ? nullptr : &it->second;
    }

    float get(std::string_view key, std::uint16_t scope) const override
    {
        const std::string k(key);
        if (const auto it = vals_.find({k, scope}); it != vals_.end())
            return it->second;
        if (const auto it = defaults_.find(k); it != defaults_.end())
            return it->second;
        return 0.0f;
    }

    void set(std::string_view key, std::uint16_t scope, float value) override
    {
        const std::string k(key);
        if (const auto* s = spec(key))
            value = s->clamp(value);
        vals_[{k, scope}] = value;
        ++setCount_;
        ++rev_;
    }

    void setRaw(std::string_view key, std::uint16_t scope, float value)
    {
        vals_[{std::string(key), scope}] = value;
        ++rev_;
    }

    void setGlobal(std::string_view key, float value)
    {
        vals_[{std::string(key), 0}] = value;
        ++rev_;
    }

    void resetCounts() noexcept { setCount_ = 0; }
    int setCount() const noexcept { return setCount_; }
    std::uint64_t revision() const noexcept override { return rev_; }

private:
    std::map<std::string, gui::ColumnSpec> specs_;
    std::map<std::string, float> defaults_;
    std::map<std::pair<std::string, std::uint16_t>, float> vals_;
    std::uint64_t rev_ = 0;
    int setCount_ = 0;
};

struct FxRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    FxParamSource values;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<RecordedCmd> cmds;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000.0;

    FxRig()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        values.registerSpec(params::toString(params::SettingId::TouchPickupMode), makeEnumSpec("PICKUP", 1.0f), 0.0f);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &monospaceMeasure;
        cfg.views = [this](std::string_view name) -> const void*
        {
            const auto it = views.find(name);
            return it == views.end() ? nullptr : it->second;
        };
        cfg.commands = [this](const gui::UiCommand& c)
        {
            cmds.push_back({std::string(c.id), c.a, c.b, c.c});
            return true;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
    }

    ~FxRig() { shell.reset(); }
    FxRig(const FxRig&) = delete;
    FxRig& operator=(const FxRig&) = delete;

    void frame(int count = 1, double dtMs = 16.0)
    {
        for (int i = 0; i < count; ++i)
        {
            now += dtMs;
            dl.clear();
            shell->frame(dl, now);
        }
    }

    void touch(float x, float y, std::int16_t phase, double dtMs = 10.0)
    {
        hal::ControlEvent e{};
        e.kind = hal::ControlEvent::Kind::Touch;
        e.control = hal::Control::Screen;
        e.value = phase;
        e.x = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        now += dtMs;
        shell->dispatch(e, now);
    }

    void tap(float x, float y, double dtMs = 10.0)
    {
        touch(x, y, gui::touch::kDown, dtMs);
        touch(x, y, gui::touch::kUp, 10.0);
    }

    void setPickupMode(gui::touch::PickupMode m)
    {
        values.setGlobal(params::toString(params::SettingId::TouchPickupMode),
                         m == gui::touch::PickupMode::Catch ? 1.0f : 0.0f);
    }

    int countCmd(std::string_view id) const
    {
        int n = 0;
        for (const auto& c : cmds)
            if (c.id == id)
                ++n;
        return n;
    }

    const RecordedCmd& lastCmd(std::string_view id) const
    {
        for (std::size_t i = cmds.size(); i > 0; --i)
            if (cmds[i - 1].id == id)
                return cmds[i - 1];
        FAIL("expected command not found: " << std::string(id));
        return cmds.back();
    }

    bool hasOverlayPill() const
    {
        const auto& pal = gui::theme::palette();
        const auto& cmdsList = dl.commands();
        for (std::size_t i = 0; i + 1 < cmdsList.size(); ++i)
        {
            const auto& f = cmdsList[i];
            const auto& s = cmdsList[i + 1];
            const bool isBorder = s.op == gui::DrawCmd::Op::Stroke && (s.argb == pal.accent || s.argb == pal.warn) &&
                                  std::abs(s.strokeWidth - 1.5f) < 0.02f;
            if (f.op == gui::DrawCmd::Op::Fill && f.argb == pal.surface3 && f.rect.h == Catch::Approx(44.0f) &&
                f.rect.y >= 240.0f && isBorder)
                return true;
        }
        return false;
    }

    bool hasText(std::string_view needle) const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == needle)
                return true;
        return false;
    }

    int countCrosshairLines(gui::RectF target) const
    {
        const std::uint32_t guide = gui::theme::withOpacity(gui::theme::palette().accent, 0.55f);
        int n = 0;
        for (const auto& c : dl.commands())
        {
            if (c.op != gui::DrawCmd::Op::Fill || c.argb != guide)
                continue;
            const bool horiz = std::abs(c.rect.h - 1.0f) < 0.02f && std::abs(c.rect.w - target.w) < 1.5f;
            const bool vert = std::abs(c.rect.w - 1.0f) < 0.02f && std::abs(c.rect.h - target.h) < 1.5f;
            if (horiz || vert)
                ++n;
        }
        return n;
    }
};

std::string serializeDrawList(const gui::DrawList& dl)
{
    std::string out;
    out.reserve(dl.commands().size() * 48);
    char buf[160]{};
    for (const auto& c : dl.commands())
    {
        const int n = std::snprintf(buf, sizeof buf, "%d:%.3f:%.3f:%.3f:%.3f:%.3f:%.3f:%08x:", static_cast<int>(c.op),
                                    static_cast<double>(c.rect.x), static_cast<double>(c.rect.y),
                                    static_cast<double>(c.rect.w), static_cast<double>(c.rect.h),
                                    static_cast<double>(c.radius), static_cast<double>(c.strokeWidth), c.argb);
        if (n > 0)
            out.append(buf, static_cast<std::size_t>(std::min(n, static_cast<int>(sizeof buf) - 1)));
        if (c.op == gui::DrawCmd::Op::Text)
            out.append(dl.textOf(c));
        out.push_back('\n');
    }
    return out;
}

bool allCommandsFinite(const gui::DrawList& dl) noexcept
{
    for (const auto& c : dl.commands())
    {
        if (! std::isfinite(c.rect.x) || ! std::isfinite(c.rect.y) || ! std::isfinite(c.rect.w) ||
            ! std::isfinite(c.rect.h) || ! std::isfinite(c.radius) || ! std::isfinite(c.strokeWidth))
            return false;
    }
    return true;
}

viewmodel::FxTelemetrySnapshot makeActiveTelemetry() noexcept
{
    viewmodel::FxTelemetrySnapshot tel{};
    tel.valid = 1;
    tel.active = 1;
    tel.scActive = 1;
    tel.historyHead = 37;
    tel.inDb = {{-8.0f, -10.5f}};
    tel.outDb = {{-11.5f, -13.0f}};
    tel.grDb = -9.5f;
    tel.scDb = -14.0f;
    tel.lfoPhase01 = 0.37f;
    tel.envFollow01 = 0.68f;
    tel.correlation = 0.42f;
    tel.seq = 1;
    for (std::size_t i = 0; i < tel.rtaBands.size(); ++i)
        tel.rtaBands[i] = 0.15f + 0.70f * std::abs(std::sin(static_cast<float>(i) * 0.25f));
    for (std::size_t i = 0; i < tel.grHistory.size(); ++i)
        tel.grHistory[i] = -1.5f - 12.0f * (0.5f + 0.5f * std::sin(static_cast<float>(i) * 0.18f));
    for (std::size_t i = 0; i < tel.inHistory.size(); ++i)
        tel.inHistory[i] = -36.0f + 26.0f * (0.5f + 0.5f * std::cos(static_cast<float>(i) * 0.15f));
    for (std::size_t i = 0; i < tel.delayTapLevels.size(); ++i)
        tel.delayTapLevels[i] = 0.88f - 0.08f * static_cast<float>(i);
    for (std::size_t i = 0; i < tel.wavePre.size(); ++i)
    {
        const float t = static_cast<float>(i) / static_cast<float>(tel.wavePre.size() - 1);
        tel.wavePre[i] = 0.82f * std::sin(6.2831853f * 2.0f * t);
        tel.wavePost[i] = std::clamp(tel.wavePre[i] * 1.9f, -0.95f, 0.95f);
    }
    return tel;
}

viewmodel::FxTelemetrySnapshot makeNanTelemetry() noexcept
{
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    const float pinf = std::numeric_limits<float>::infinity();
    viewmodel::FxTelemetrySnapshot tel{};
    tel.valid = 1;
    tel.active = 1;
    tel.scActive = 1;
    tel.inDb = {{qnan, pinf}};
    tel.outDb = {{-pinf, qnan}};
    tel.grDb = qnan;
    tel.scDb = pinf;
    tel.lfoPhase01 = qnan;
    tel.envFollow01 = pinf;
    tel.correlation = qnan;
    tel.rtaBands.fill(qnan);
    tel.grHistory.fill(pinf);
    tel.inHistory.fill(-pinf);
    tel.delayTapLevels.fill(qnan);
    tel.wavePre.fill(pinf);
    tel.wavePost.fill(qnan);
    tel.seq = 9;
    return tel;
}

gui::screens::DeviceSlotView makeDeviceSlot(std::string_view effect, std::string_view descVisual,
                                            std::array<std::string_view, base::kKnobs> cols,
                                            std::array<gui::screens::FxOptionView, base::kKnobs> opts = {})
{
    gui::screens::DeviceSlotView dv{};
    dv.scope = static_cast<int>(gui::screens::DeviceScope::Track);
    dv.rack = 0;
    dv.bus = 0;
    dv.unit = 0;
    dv.capacity = base::kTrackChainMax;
    dv.activeInMode = true;
    dv.slot.effect = effect;
    dv.slot.name = effect;
    dv.slot.icon = effect;
    dv.slot.visual = descVisual;
    dv.slot.columns = cols;
    dv.slot.options = opts;
    dv.changes = 1;
    return dv;
}

void registerSixKnobs(FxParamSource& values, std::array<std::string_view, base::kKnobs> keys,
                      std::array<float, base::kKnobs> lo, std::array<float, base::kKnobs> hi,
                      std::array<float, base::kKnobs> init, std::array<bool, base::kKnobs> bipolar = {})
{
    static constexpr std::array<std::string_view, base::kKnobs> kLabels{{"K1", "K2", "K3", "K4", "K5", "K6"}};
    for (std::size_t i = 0; i < base::kKnobs; ++i)
    {
        if (keys[i].empty())
            continue;
        const bool bp = bipolar[i];
        values.registerSpec(keys[i], makeContSpec(kLabels[i], lo[i], hi[i], bp, bp ? &formatBipolarDb : &formatPct),
                            init[i]);
    }
}

void verifyTactilePickupFamily(FxRig& rig, std::string_view label, int colIdx, std::string_view paramKey,
                               gui::RectF targetZone, bool horizontal, float dragDeltaLpx, bool expectCrosshair,
                               std::string_view paramKeyY = {}, float directFracX = 0.78f, float directFracY = 0.22f)
{
    INFO("family=" << label << " col=" << colIdx << " key=" << paramKey);
    const std::uint16_t scope = rig.shell->state().trackScope();
    const bool is2D = ! paramKeyY.empty();
    const auto set01 = [&](std::string_view key, float v01)
    {
        if (const auto* s = rig.values.spec(key))
            rig.values.setRaw(key, scope, s->minValue + v01 * (s->maxValue - s->minValue));
        else
            rig.values.setRaw(key, scope, v01);
    };
    const auto get01 = [&](std::string_view key) -> float
    {
        const float raw = rig.values.get(key, scope);
        if (const auto* s = rig.values.spec(key))
            return s->normalised(raw);
        return raw;
    };
    const float startX = targetZone.x + targetZone.w * 0.25f;
    const float startY = targetZone.y + targetZone.h * 0.72f;
    const float dx = horizontal ? dragDeltaLpx : 0.0f;
    const float dy = horizontal ? 0.0f : dragDeltaLpx;

    // 1. Relative: ZERO-JUMP on kDown, floating TouchOverlay during drag, value moves on drag, overlay cleared on kUp.
    rig.setPickupMode(gui::touch::PickupMode::Relative);
    set01(paramKey, 0.5f);
    if (is2D)
        set01(paramKeyY, 0.5f);
    rig.values.resetCounts();
    const float vBefore = rig.values.get(paramKey, scope);

    rig.touch(startX, startY, gui::touch::kDown);
    CHECK(rig.values.setCount() == 0);
    CHECK(rig.values.get(paramKey, scope) == Catch::Approx(vBefore));
    rig.frame(1, 16.0);
    CHECK(rig.hasOverlayPill());
    if (expectCrosshair)
        CHECK(rig.countCrosshairLines(targetZone) == 2);

    rig.touch(startX + dx, startY + dy, gui::touch::kDrag);
    CHECK(rig.values.get(paramKey, scope) != Catch::Approx(vBefore));
    rig.frame(1, 16.0);
    CHECK(rig.hasOverlayPill());

    rig.touch(startX + dx, startY + dy, gui::touch::kUp);
    rig.frame(1, 16.0);
    CHECK_FALSE(rig.hasOverlayPill());

    // 2. Catch mode: far below current value (0.85), small drag stays Catching (no jump); crossing catches.
    rig.setPickupMode(gui::touch::PickupMode::Catch);
    set01(paramKey, 0.85f);
    if (is2D)
        set01(paramKeyY, 0.85f);
    rig.values.resetCounts();
    rig.touch(startX, startY, gui::touch::kDown);
    CHECK(rig.values.setCount() == 0);

    const float smallDx = (horizontal || is2D) ? 14.0f : 0.0f;
    const float smallDy = (horizontal && ! is2D) ? 0.0f : -14.0f;
    rig.touch(startX + smallDx, startY + smallDy, gui::touch::kDrag);
    CHECK(rig.values.setCount() == 0);
    CHECK(get01(paramKey) == Catch::Approx(0.85f));
    if (is2D)
        CHECK(get01(paramKeyY) == Catch::Approx(0.85f));
    rig.frame(1, 16.0);
    CHECK(rig.hasOverlayPill());

    // Cross past 0.85 (towards right edge for horizontal, top edge for inverted vertical, top-right for 2D).
    const float crossX = (horizontal || is2D) ? (targetZone.x + targetZone.w * 0.94f) : (startX + smallDx);
    const float crossY = (horizontal && ! is2D) ? (startY + smallDy) : (targetZone.y + targetZone.h * 0.06f);
    rig.touch(crossX, crossY, gui::touch::kDrag);
    CHECK(rig.values.setCount() >= 1);
    CHECK(get01(paramKey) > 0.85f);
    if (is2D)
        CHECK(get01(paramKeyY) > 0.85f);
    rig.touch(crossX, crossY, gui::touch::kUp);

    // 3. SHIFT + Tap: Direct Set jumps straight to finger position inside targetZone.
    rig.setPickupMode(gui::touch::PickupMode::Relative);
    set01(paramKey, 0.15f);
    if (is2D)
        set01(paramKeyY, 0.15f);
    rig.values.resetCounts();
    const float directX = (horizontal || is2D) ? (targetZone.x + targetZone.w * directFracX) : startX;
    const float directY = targetZone.y + targetZone.h * directFracY;
    rig.shell->state().shift = true;
    rig.touch(directX, directY, gui::touch::kDown);
    CHECK(rig.values.setCount() >= 1);
    CHECK(get01(paramKey) == Catch::Approx(horizontal ? directFracX : (1.0f - directFracY)).margin(0.03f));
    if (is2D)
        CHECK(get01(paramKeyY) == Catch::Approx(1.0f - directFracY).margin(0.03f));
    rig.touch(directX, directY, gui::touch::kUp);
    rig.shell->state().shift = false;
    rig.frame(1, 16.0);
    CHECK_FALSE(rig.hasOverlayPill());
}
} // namespace

TEST_CASE("PR-B4C: all 24 FX resolve non-empty visuals (except none) and render active telemetry cleanly",
          "[gui][b4c][fx][visual]")
{
    struct EffectKindPair
    {
        std::string_view effect;
        std::string_view descVisual;
        std::string_view wantKind;
    };
    static constexpr std::array<EffectKindPair, 24> kPairs{{
        {"autoFilter", "autoFilterCurve", "autoFilterCurve"},
        {"chorus", "lfoCurve", "lfoCurve"},
        {"compressor", "meters", "meters"},
        {"distortion", "none", "distortion"},
        {"ducker", "duckEnvelope", "duckEnvelope"},
        {"flanger", "lfoCurve", "lfoCurve"},
        {"gainTest", "meters", "gainTest"},
        {"delay", "delayTaps", "delayTaps"},
        {"lofi", "none", "lofi"},
        {"masterLimiter", "meters", "meters"},
        {"multiDelay", "delayTaps", "delayTaps"},
        {"filter", "filterCurve", "filterCurve"},
        {"multiReverb", "multiDecayCurve", "multiDecayCurve"},
        {"none", "meters", ""},
        {"eq2", "eqCurve", "eqCurve"},
        {"phaser", "lfoCurve", "lfoCurve"},
        {"plugin", "meters", "plugin"},
        {"reverb", "decayCurve", "decayCurve"},
        {"saturator", "meters", "distortion"},
        {"delayBus", "delayTaps", "delayTaps"},
        {"studioComp", "meters", "meters"},
        {"studioEq", "eqCurve", "eqCurve"},
        {"utility", "meters", "utility"},
        {"vpitch", "pitchSplice", "pitchSplice"},
    }};

    const gui::TextMeasure measure = &monospaceMeasure;
    gui::FocusState focus{};
    const gui::UiContext ctx{gui::tokens::dark, measure, 1250.0, focus};
    const auto activeTel = makeActiveTelemetry();
    const auto nanTel = makeNanTelemetry();

    for (const auto& pair : kPairs)
    {
        INFO("effect=" << pair.effect << " desc=" << pair.descVisual);
        const auto resolved = fxvis::resolveVisualKind(pair.effect, pair.descVisual);
        CHECK(resolved == pair.wantKind);

        if (pair.effect == "none")
        {
            CHECK(resolved.empty());
            CHECK(fxvis::makeFxVisual(resolved) == nullptr);
            continue;
        }
        REQUIRE_FALSE(resolved.empty());
        REQUIRE(resolved != "none");

        const auto adapter = fxvis::visualAdapter(resolved);
        REQUIRE(adapter != nullptr);

        for (const gui::RectF zone : {fxvis::kZone, fx_geom::kDevVisualZone})
        {
            auto vis = fxvis::makeFxVisual(resolved, zone);
            REQUIRE(vis != nullptr);

            fxvis::VisualInputs in{};
            in.effect = pair.effect;
            in.slotColour = 0xFF33AAFFu;
            in.sync = true;
            in.bpm = 124.0;
            in.knob01 = {{0.35f, 0.65f, 0.45f, 0.72f, 0.55f, 0.80f}};
            in.options = {{1, 1, 0, -1}};
            in.sidechainEnabled = true;
            in.selectedBand = 1;
            in.activeMacro = 2;
            if (pair.effect == "plugin")
                in.knobLabels = {{"CUT", "RES", "DRV", "DEC", "MOD", "MIX"}};

            // Silent / inactive render.
            fxvis::VisualModel silentModel{};
            in.fxTelemetry = nullptr;
            adapter(in, silentModel);
            vis->setModel(silentModel);
            gui::DrawList silentDl;
            vis->build(silentDl, ctx);
            REQUIRE(silentDl.commands().size() >= 6u);
            CHECK(allCommandsFinite(silentDl));

            // Active telemetry render.
            fxvis::VisualModel activeModel{};
            in.fxTelemetry = &activeTel;
            adapter(in, activeModel);
            vis->setModel(activeModel);
            gui::DrawList activeDl;
            vis->build(activeDl, ctx);
            REQUIRE(activeDl.commands().size() >= 6u);
            CHECK(allCommandsFinite(activeDl));
            CHECK(serializeDrawList(activeDl) != serializeDrawList(silentDl));

            if (pair.effect == "plugin")
            {
                for (const std::string_view lbl : in.knobLabels)
                {
                    bool found = false;
                    for (const auto& cmd : activeDl.commands())
                        if (cmd.op == gui::DrawCmd::Op::Text && activeDl.textOf(cmd) == lbl)
                            found = true;
                    CHECK(found);
                }
            }

            // NaN / Inf telemetry sanitization: zero non-finite draw commands.
            fxvis::VisualModel nanModel{};
            in.fxTelemetry = &nanTel;
            adapter(in, nanModel);
            vis->setModel(nanModel);
            gui::DrawList nanDl;
            vis->build(nanDl, ctx);
            CHECK(allCommandsFinite(nanDl));
        }
    }
}

TEST_CASE("PR-B4C: EffectPanel::dirty() 60fps contract tracks active seq bumps and rests when inactive",
          "[gui][b4c][fx][dirty]")
{
    static constexpr std::array<std::string_view, 5> kEffects{{
        "studioEq",
        "studioComp",
        "phaser",
        "distortion",
        "utility",
    }};
    static constexpr std::array<std::string_view, 5> kDescVisuals{{
        "eqCurve",
        "meters",
        "lfoCurve",
        "none",
        "meters",
    }};

    for (std::size_t i = 0; i < kEffects.size(); ++i)
    {
        INFO("effect=" << kEffects[i]);
        FxRig rig;
        auto dv = makeDeviceSlot(kEffects[i], kDescVisuals[i], {{}});
        auto tel = makeActiveTelemetry();
        tel.valid = 1;
        tel.active = 0;
        tel.seq = 1;

        rig.views["fx.deviceSlot"] = &dv;
        rig.views[std::string(viewmodel::kFxTelemetryView)] = &tel;
        REQUIRE(rig.shell->open("device.fx"));
        rig.frame(3, 200.0); // settle screen open transition
        CHECK_FALSE(rig.shell->dirty(rig.now + 16.0));

        // Active with new seq triggers redraw.
        tel.active = 1;
        tel.seq = 2;
        CHECK(rig.shell->dirty(rig.now + 16.0));
        rig.frame(1, 16.0);

        // Next seq bump keeps redrawing.
        tel.seq = 3;
        CHECK(rig.shell->dirty(rig.now + 16.0));
        rig.frame(1, 16.0);

        // eqCurve specifically gates idle redraws on seq changes (not spinning blindly when seq is unchanged).
        if (kEffects[i] == "studioEq")
        {
            CHECK_FALSE(rig.shell->dirty(rig.now + 16.0));
            tel.seq = 4;
            CHECK(rig.shell->dirty(rig.now + 16.0));
            rig.frame(1, 16.0);
        }

        // Dropping active back to 0 triggers ONE repaint to idle, then stays resting (dirty() == false).
        tel.active = 0;
        CHECK(rig.shell->dirty(rig.now + 16.0));
        rig.frame(1, 16.0);
        CHECK_FALSE(rig.shell->dirty(rig.now + 16.0));
        CHECK_FALSE(rig.shell->dirty(rig.now + 500.0));
    }
}

TEST_CASE("PR-B4C: tactile pickup, Catch, SHIFT+Tap, double-tap reset and badge taps across all 6 FX families",
          "[gui][b4c][fx][tactile]")
{
    const gui::RectF z = fx_geom::kDevVisualZone;

    SECTION("Family 1: Dynamics (studioComp, compressor, masterLimiter, ducker) + SC badge")
    {
        FxRig rig;
        const std::array<std::string_view, base::kKnobs> cols{
            {"sc.thr", "sc.ratio", "sc.atk", "sc.rel", "sc.makeup", "sc.mix"}};
        registerSixKnobs(rig.values, cols, {{0, 0, 0, 0, 0, 0}}, {{1, 1, 1, 1, 1, 1}},
                         {{0.5f, 0.5f, 0.2f, 0.3f, 0.5f, 1.0f}});
        auto dv = makeDeviceSlot("studioComp", "meters", cols);
        rig.views["fx.deviceSlot"] = &dv;
        REQUIRE(rig.shell->open("device.fx"));
        rig.frame(3, 200.0);

        verifyTactilePickupFamily(rig, "studioComp.transfer", 0, "sc.thr", fxvis::layout::dynamicsTransferRect(z),
                                  false, -36.0f, false);
        verifyTactilePickupFamily(rig, "studioComp.ratio", 1, "sc.ratio", fxvis::layout::dynamicsRatioZoneRect(z),
                                  false, -36.0f, false);
        verifyTactilePickupFamily(rig, "studioComp.out", 4, "sc.makeup", fxvis::layout::dynamicsOutMeterRect(z), false,
                                  -36.0f, false);

        // SC badge tap opens SIDECHAIN SOURCE list popup.
        const gui::RectF scBadge = fxvis::layout::dynamicsScBadgeRect(z);
        rig.tap(scBadge.x + scBadge.w * 0.5f, scBadge.y + scBadge.h * 0.5f);
        rig.frame(2, 200.0);
        CHECK(rig.shell->popupDepth() == 1);
        CHECK(rig.hasText("SIDECHAIN SOURCE"));
    }

    SECTION("Family 1B: compressor, masterLimiter and ducker route their main visual columns")
    {
        FxRig rig;
        const std::array<std::string_view, base::kKnobs> cols{
            {"dyn.k0", "dyn.k1", "dyn.k2", "dyn.k3", "dyn.k4", "dyn.k5"}};
        registerSixKnobs(rig.values, cols, {{0, 0, 0, 0, 0, 0}}, {{1, 1, 1, 1, 1, 1}},
                         {{0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f}});

        struct Case
        {
            std::string_view effect;
            std::string_view vis;
            std::string_view mainKey;
        };
        const Case cases[] = {
            {"compressor", "meters", "dyn.k3"},
            {"masterLimiter", "meters", "dyn.k1"},
            {"ducker", "duckEnvelope", "dyn.k5"},
        };
        for (const auto& c : cases)
        {
            auto dv = makeDeviceSlot(c.effect, c.vis, cols);
            rig.views["fx.deviceSlot"] = &dv;
            if (! rig.shell->open("device.fx"))
                FAIL("failed to open device.fx");
            rig.frame(3, 200.0);
            verifyTactilePickupFamily(rig, c.effect, 0, c.mainKey, fxvis::layout::dynamicsHistoryRect(z), false, -36.0f,
                                      false);
        }
    }

    SECTION("Family 2: EQ & Filter (studioEq double-tap reset -> 0 dB, autoFilter badge tap)")
    {
        FxRig rig;
        const std::array<std::string_view, base::kKnobs> eqCols{
            {"eq.loG", "eq.loF", "eq.midF", "eq.midG", "eq.midQ", "eq.hiG"}};
        rig.values.registerSpec("eq.loG", makeContSpec("LOW G", -18.0f, 18.0f, true, &formatBipolarDb), 9.0f);
        rig.values.registerSpec("eq.loF", makeContSpec("LOW F", 0.0f, 1.0f), 0.35f);
        rig.values.registerSpec("eq.midF", makeContSpec("MID F", 0.0f, 1.0f), 0.5f);
        rig.values.registerSpec("eq.midG", makeContSpec("MID G", -18.0f, 18.0f, true, &formatBipolarDb), -10.0f);
        rig.values.registerSpec("eq.midQ", makeContSpec("MID Q", 0.0f, 1.0f), 0.5f);
        rig.values.registerSpec("eq.hiG", makeContSpec("HIGH G", -18.0f, 18.0f, true, &formatBipolarDb), 12.0f);

        auto dvEq = makeDeviceSlot("studioEq", "eqCurve", eqCols);
        rig.views["fx.deviceSlot"] = &dvEq;
        REQUIRE(rig.shell->open("device.fx"));
        rig.frame(3, 200.0);

        const std::uint16_t scope = rig.shell->state().trackScope();
        rig.values.setRaw("eq.midF", scope, 0.95f);
        rig.values.setRaw("eq.hiG", scope, -18.0f);
        const gui::RectF g = fxvis::layout::responseGraphRect(z);
        verifyTactilePickupFamily(rig, "studioEq.band", 1, "eq.loF", g, true, 48.0f, true, "eq.loG", 0.38f, 0.22f);

        // Single tap on mid-band handle (1 kHz) must NOT reset gain; double-tap within 320 ms resets to 0.0 dB.
        rig.values.setRaw("eq.midF", scope, 0.5f);
        rig.values.setRaw("eq.midG", scope, 12.0f);
        rig.values.setRaw("eq.loF", scope, 0.05f);
        const float midX = fxvis::logX(150.0f * std::pow(8000.0f / 150.0f, 0.5f), g.x, g.right());
        const float midY = g.y + g.h * 0.5f - 12.0f * std::max(1.0f, g.h / 40.0f);

        rig.tap(midX, midY, 20.0);
        CHECK(rig.values.get("eq.midG", scope) == Catch::Approx(12.0f));
        rig.tap(midX, midY, 120.0);
        CHECK(rig.values.get("eq.midG", scope) == Catch::Approx(0.0f).margin(0.01f));

        // Taps separated by > 320 ms do NOT trigger reset.
        rig.values.setRaw("eq.midG", scope, -9.0f);
        const float zeroMidY = g.y + g.h * 0.5f;
        rig.tap(midX, zeroMidY, 500.0);
        rig.tap(midX, zeroMidY, 400.0);
        CHECK(rig.values.get("eq.midG", scope) == Catch::Approx(-9.0f));

        // AutoFilter: filter-mode badge tap cycles topology enum option 0.
        const std::array<std::string_view, base::kKnobs> afCols{
            {"af.cut", "af.res", "af.drv", "af.env", "af.lfo", "af.mix"}};
        registerSixKnobs(rig.values, afCols, {{0, 0, 0, 0, 0, 0}}, {{1, 1, 1, 1, 1, 1}},
                         {{0.5f, 0.5f, 0.2f, 0.5f, 0.4f, 1.0f}});
        rig.values.registerSpec("af.mode", makeEnumSpec("MODE", 4.0f, &formatFilterMode), 0.0f);
        std::array<gui::screens::FxOptionView, base::kKnobs> afOpts{};
        afOpts[0] = {"af.mode", gui::screens::FxOptionView::Control::Segmented, 0};
        auto dvAf = makeDeviceSlot("autoFilter", "autoFilterCurve", afCols, afOpts);
        dvAf.changes = 2;
        rig.views["fx.deviceSlot"] = &dvAf;
        rig.frame(2, 16.0);

        verifyTactilePickupFamily(rig, "autoFilter.cutoff", 0, "af.cut", g, true, 48.0f, true, "af.res");
        const gui::RectF modeBadge = fxvis::layout::filterModeBadgeRect(z);
        CHECK(rig.values.get("af.mode", scope) == Catch::Approx(0.0f));
        rig.tap(modeBadge.x + modeBadge.w * 0.5f, modeBadge.y + modeBadge.h * 0.5f);
        CHECK(rig.values.get("af.mode", scope) == Catch::Approx(1.0f));
        rig.tap(modeBadge.x + modeBadge.w * 0.5f, modeBadge.y + modeBadge.h * 0.5f);
        CHECK(rig.values.get("af.mode", scope) == Catch::Approx(2.0f));
    }

    SECTION("Family 3: MultiDelay timeline, tone strip and right mix strip")
    {
        FxRig rig;
        const std::array<std::string_view, base::kKnobs> cols{
            {"md.time", "md.fb", "md.tone", "md.mod", "md.spr", "md.mix"}};
        registerSixKnobs(rig.values, cols, {{0, 0, 0, 0, 0, 0}}, {{1, 1, 1, 1, 1, 1}},
                         {{0.5f, 0.5f, 0.5f, 0.2f, 0.5f, 0.5f}});
        auto dv = makeDeviceSlot("multiDelay", "delayTaps", cols);
        rig.views["fx.deviceSlot"] = &dv;
        REQUIRE(rig.shell->open("device.fx"));
        rig.frame(3, 200.0);

        verifyTactilePickupFamily(rig, "multiDelay.timeline", 0, "md.time", fxvis::layout::delayTimelineRect(z), true,
                                  56.0f, true, "md.fb");
        verifyTactilePickupFamily(rig, "multiDelay.tone", 2, "md.tone", fxvis::layout::delayToneZoneRect(z), false,
                                  -24.0f, false);
        verifyTactilePickupFamily(rig, "multiDelay.mix", 5, "md.mix", fxvis::layout::rightMixStripRect(z), false,
                                  -36.0f, false);
    }

    SECTION("Family 4: Distortion and LoFi 2D waveshaper / bitcrush surfaces")
    {
        FxRig rig;
        const std::array<std::string_view, base::kKnobs> dCols{
            {"ds.drv", "ds.lo", "ds.hi", "ds.dyn", "ds.tone", "ds.mix"}};
        registerSixKnobs(rig.values, dCols, {{0, 0, 0, 0, 0, 0}}, {{1, 1, 1, 1, 1, 1}},
                         {{0.5f, 0.2f, 0.8f, 0.5f, 0.5f, 0.8f}});
        auto dvD = makeDeviceSlot("distortion", "none", dCols);
        rig.views["fx.deviceSlot"] = &dvD;
        REQUIRE(rig.shell->open("device.fx"));
        rig.frame(3, 200.0);
        verifyTactilePickupFamily(rig, "distortion.xy", 4, "ds.tone", z, true, 60.0f, true, "ds.drv");

        const std::array<std::string_view, base::kKnobs> lCols{
            {"lf.pre", "lf.sr", "lf.bits", "lf.cut", "lf.res", "lf.mix"}};
        registerSixKnobs(rig.values, lCols, {{0, 0, 0, 0, 0, 0}}, {{1, 1, 1, 1, 1, 1}},
                         {{0.5f, 0.5f, 0.5f, 0.7f, 0.2f, 1.0f}});
        auto dvL = makeDeviceSlot("lofi", "none", lCols);
        dvL.changes = 2;
        rig.views["fx.deviceSlot"] = &dvL;
        rig.frame(2, 16.0);
        verifyTactilePickupFamily(rig, "lofi.xy", 1, "lf.sr", fxvis::layout::lofiMainRect(z), true, 60.0f, true,
                                  "lf.bits");
    }

    SECTION("Family 5: Phaser main LFO plane and bottom feedback bar")
    {
        FxRig rig;
        const std::array<std::string_view, base::kKnobs> cols{
            {"ph.rate", "ph.width", "ph.phase", "ph.dly", "ph.fb", "ph.mix"}};
        registerSixKnobs(rig.values, cols, {{0, 0, 0, 0, 0, 0}}, {{1, 1, 1, 1, 1, 1}},
                         {{0.5f, 0.5f, 0.25f, 0.2f, 0.5f, 0.7f}});
        auto dv = makeDeviceSlot("phaser", "lfoCurve", cols);
        rig.views["fx.deviceSlot"] = &dv;
        REQUIRE(rig.shell->open("device.fx"));
        rig.frame(3, 200.0);

        verifyTactilePickupFamily(rig, "phaser.main", 0, "ph.rate", fxvis::layout::modMainRect(z), true, 60.0f, true,
                                  "ph.width");
        verifyTactilePickupFamily(rig, "phaser.feedback", 4, "ph.fb", fxvis::layout::modBottomBarRect(z), true, 60.0f,
                                  false);
    }

    SECTION("Family 6: Reverb, Utility (double-tap Pan -> C) and Plugin (6 macro faders)")
    {
        FxRig rig;
        // Reverb
        const std::array<std::string_view, base::kKnobs> rCols{
            {"rv.pre", "rv.size", "rv.time", "rv.damp", "rv.spr", "rv.mix"}};
        registerSixKnobs(rig.values, rCols, {{0, 0, 0, 0, 0, 0}}, {{1, 1, 1, 1, 1, 1}},
                         {{0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f}});
        auto dvR = makeDeviceSlot("reverb", "decayCurve", rCols);
        rig.views["fx.deviceSlot"] = &dvR;
        REQUIRE(rig.shell->open("device.fx"));
        rig.frame(3, 200.0);

        const gui::RectF rMain = fxvis::layout::reverbMainRect(z);
        const float splitX = fxvis::layout::reverbPreDelaySplitX(z);
        verifyTactilePickupFamily(rig, "reverb.predelay", 0, "rv.pre", {rMain.x, rMain.y, splitX - rMain.x, rMain.h},
                                  true, 40.0f, false);
        verifyTactilePickupFamily(rig, "reverb.tail", 2, "rv.time", {splitX, rMain.y, rMain.right() - splitX, rMain.h},
                                  true, 56.0f, true, "rv.damp");
        verifyTactilePickupFamily(rig, "reverb.mix", 5, "rv.mix", fxvis::layout::rightMixStripRect(z), false, -36.0f,
                                  false);

        // Utility
        const std::array<std::string_view, base::kKnobs> uCols{
            {"ut.gain", "ut.width", "ut.bass", "ut.pan", "ut.dc", "ut.trim"}};
        registerSixKnobs(rig.values, uCols, {{0, 0, 0, -50.0f, 0, 0}}, {{1, 1, 1, 50.0f, 1, 1}},
                         {{0.5f, 0.5f, 0.2f, 32.0f, 0.0f, 0.5f}});
        rig.values.registerSpec("ut.pan", makeContSpec("PAN", -50.0f, 50.0f, true, &formatPan), 32.0f);
        auto dvU = makeDeviceSlot("utility", "meters", uCols);
        dvU.changes = 2;
        rig.views["fx.deviceSlot"] = &dvU;
        rig.frame(2, 16.0);

        verifyTactilePickupFamily(rig, "utility.pad", 1, "ut.width", fxvis::layout::utilityPadRect(z), true, 48.0f,
                                  true, "ut.gain");
        const gui::RectF panBar = fxvis::layout::utilityPanBarRect(z);
        const float px = panBar.x + panBar.w * 0.5f;
        const float py = panBar.y + panBar.h * 0.5f;
        const std::uint16_t scope = rig.shell->state().trackScope();
        rig.values.setRaw("ut.pan", scope, 32.0f);
        rig.tap(px, py, 20.0);
        CHECK(rig.values.get("ut.pan", scope) == Catch::Approx(32.0f));
        rig.tap(px, py, 120.0);
        CHECK(rig.values.get("ut.pan", scope) == Catch::Approx(0.0f).margin(0.01f)); // C center

        // Plugin: all 6 macro fader columns respond independently.
        const std::array<std::string_view, base::kKnobs> pCols{{"pl.m0", "pl.m1", "pl.m2", "pl.m3", "pl.m4", "pl.m5"}};
        registerSixKnobs(rig.values, pCols, {{0, 0, 0, 0, 0, 0}}, {{1, 1, 1, 1, 1, 1}},
                         {{0.5f, 0.5f, 0.5f, 0.5f, 0.5f, 0.5f}});
        auto dvP = makeDeviceSlot("plugin", "meters", pCols);
        dvP.changes = 3;
        rig.views["fx.deviceSlot"] = &dvP;
        rig.frame(2, 16.0);

        for (int m = 0; m < base::kKnobs; ++m)
        {
            const gui::RectF mr = fxvis::layout::pluginMacroRect(z, m);
            rig.setPickupMode(gui::touch::PickupMode::Relative);
            rig.values.setRaw(pCols[static_cast<std::size_t>(m)], scope, 0.5f);
            rig.values.resetCounts();
            const float mx = mr.x + mr.w * 0.5f;
            const float my = mr.y + mr.h * 0.65f;
            rig.touch(mx, my, gui::touch::kDown);
            CHECK(rig.values.setCount() == 0);
            rig.touch(mx, my - 40.0f, gui::touch::kDrag);
            CHECK(rig.values.get(pCols[static_cast<std::size_t>(m)], scope) > 0.5f);
            rig.frame(1, 16.0);
            CHECK(rig.hasOverlayPill());
            rig.touch(mx, my - 40.0f, gui::touch::kUp);
        }
    }
}

TEST_CASE("PR-B4C: TouchReorder horizontal drag emits device.move on EffectPanel and TrackMenu",
          "[gui][b4c][fx][reorder]")
{
    gui::screens::DeviceChainView chain{};
    auto& trkScope = chain.scopes[2];
    trkScope.capacity = base::kTrackChainMax;
    trkScope.slots[0] = {"compressor", "COMP", false, true, 1, {}, {}, "compressor", false};
    trkScope.slots[1] = {"studioEq", "EQ", false, true, 1, {}, {}, "studioEq", false};
    trkScope.slots[2] = {"reverb", "REV", false, true, 1, {}, {}, "reverb", false};
    chain.changes = 1;

    SECTION("EffectPanel (device.fx): clean tap selects unit; drag > 12 lpx across card emits device.move")
    {
        FxRig rig;
        auto dv = makeDeviceSlot("compressor", "meters", {{}});
        rig.views["fx.deviceSlot"] = &dv;
        rig.views["device.chain"] = &chain;
        REQUIRE(rig.shell->open("device.fx"));
        rig.frame(3, 200.0);

        const gui::RectF c0 = fx_geom::devCardRect(base::kTrackChainMax, 0);
        const gui::RectF c2 = fx_geom::devCardRect(base::kTrackChainMax, 2);
        const float y = c0.y + c0.h * 0.5f;

        // Clean tap (dx = 8 lpx <= 12 lpx): NO device.move, emits device.selectUnit.
        rig.cmds.clear();
        rig.touch(c0.x + 80.0f, y, gui::touch::kDown);
        rig.touch(c0.x + 88.0f, y, gui::touch::kDrag);
        rig.touch(c0.x + 88.0f, y, gui::touch::kUp);
        CHECK(rig.countCmd("device.move") == 0);
        CHECK(rig.countCmd("device.selectUnit") == 1);

        // Small drag past 12 lpx but < half pitch: neither clean tap nor device.move.
        rig.cmds.clear();
        rig.touch(c0.x + 80.0f, y, gui::touch::kDown);
        rig.touch(c0.x + 104.0f, y, gui::touch::kDrag);
        rig.frame(1, 16.0);
        rig.touch(c0.x + 104.0f, y, gui::touch::kUp);
        CHECK(rig.countCmd("device.move") == 0);
        CHECK(rig.countCmd("device.selectUnit") == 0);

        // Forward drag across one card pitch (312 lpx): emits device.move(Track, 0, 1).
        rig.cmds.clear();
        rig.touch(c0.x + 80.0f, y, gui::touch::kDown);
        rig.touch(c0.x + 80.0f + 312.0f, y, gui::touch::kDrag);
        rig.frame(1, 16.0);
        rig.touch(c0.x + 80.0f + 312.0f, y, gui::touch::kUp);
        REQUIRE(rig.countCmd("device.move") == 1);
        const auto fwd = rig.lastCmd("device.move");
        CHECK(fwd.a == static_cast<int>(gui::screens::DeviceScope::Track));
        CHECK(fwd.b == 0);
        CHECK(fwd.c == 1);

        // Reverse drag from slot 2 -> slot 1.
        rig.cmds.clear();
        rig.touch(c2.x + 80.0f, y, gui::touch::kDown);
        rig.touch(c2.x + 80.0f - 312.0f, y, gui::touch::kDrag);
        rig.touch(c2.x + 80.0f - 312.0f, y, gui::touch::kUp);
        REQUIRE(rig.countCmd("device.move") == 1);
        const auto rev = rig.lastCmd("device.move");
        CHECK(rev.a == static_cast<int>(gui::screens::DeviceScope::Track));
        CHECK(rev.b == 2);
        CHECK(rev.c == 1);
    }

    SECTION("TrackMenu (track.menu): clean tap opens slot; drag > 12 lpx across card emits device.move")
    {
        FxRig rig;
        rig.views["device.chain"] = &chain;
        REQUIRE(rig.shell->open("track.menu"));
        rig.frame(3, 200.0);

        const gui::RectF s0 = tm_geom::fxSlotRect(0);
        const gui::RectF s1 = tm_geom::fxSlotRect(1);
        const float y = s0.y + s0.h * 0.5f;

        // Clean tap (dx = 8 lpx <= 12 lpx): NO device.move, opens FX editor via device.matrix.open.
        rig.cmds.clear();
        rig.touch(s0.x + 80.0f, y, gui::touch::kDown);
        rig.touch(s0.x + 88.0f, y, gui::touch::kDrag);
        rig.touch(s0.x + 88.0f, y, gui::touch::kUp);
        CHECK(rig.countCmd("device.move") == 0);
        CHECK(rig.countCmd("device.matrix.open") == 1);

        // Small drag past 12 lpx but < half pitch (98 lpx): neither device.move nor device.matrix.open.
        rig.cmds.clear();
        rig.touch(s0.x + 80.0f, y, gui::touch::kDown);
        rig.touch(s0.x + 104.0f, y, gui::touch::kDrag);
        rig.frame(1, 16.0);
        rig.touch(s0.x + 104.0f, y, gui::touch::kUp);
        CHECK(rig.countCmd("device.move") == 0);
        CHECK(rig.countCmd("device.matrix.open") == 0);

        // Horizontal drag across one slot pitch (196 lpx): emits device.move(Track, 0, 1).
        rig.cmds.clear();
        rig.touch(s0.x + 80.0f, y, gui::touch::kDown);
        rig.touch(s0.x + 80.0f + 196.0f, y, gui::touch::kDrag);
        rig.frame(1, 16.0);
        rig.touch(s0.x + 80.0f + 196.0f, y, gui::touch::kUp);
        REQUIRE(rig.countCmd("device.move") == 1);
        const auto fwd = rig.lastCmd("device.move");
        CHECK(fwd.a == static_cast<int>(gui::screens::DeviceScope::Track));
        CHECK(fwd.b == 0);
        CHECK(fwd.c == 1);

        // Reverse drag from slot 1 -> slot 0.
        rig.cmds.clear();
        rig.touch(s1.x + 80.0f, y, gui::touch::kDown);
        rig.touch(s1.x + 80.0f - 196.0f, y, gui::touch::kDrag);
        rig.touch(s1.x + 80.0f - 196.0f, y, gui::touch::kUp);
        REQUIRE(rig.countCmd("device.move") == 1);
        const auto rev = rig.lastCmd("device.move");
        CHECK(rev.a == static_cast<int>(gui::screens::DeviceScope::Track));
        CHECK(rev.b == 1);
        CHECK(rev.c == 0);

        // Clamp far right: slot 0 dragged past slot 2 clamps target to slot 2.
        rig.cmds.clear();
        rig.touch(s0.x + 80.0f, y, gui::touch::kDown);
        rig.touch(s0.x + 80.0f + 1000.0f, y, gui::touch::kDrag);
        rig.touch(s0.x + 80.0f + 1000.0f, y, gui::touch::kUp);
        REQUIRE(rig.countCmd("device.move") == 1);
        const auto clamped = rig.lastCmd("device.move");
        CHECK(clamped.b == 0);
        CHECK(clamped.c == 2);
    }
}

TEST_CASE("PR-B4C: EffectIcon provides 24/24 unique vector icons with zero ext fallbacks", "[gui][b4c][fx][icons]")
{
    gui::EffectIcon::warm();
    const auto icons = gui::effectIcons();
    REQUIRE(icons.size() == 25u); // 24 built-in descriptors + "ext" fallback

    // Unknown id still resolves to "ext".
    CHECK(gui::iconIdFor("future_unknown_fx") == "ext");
    CHECK(gui::resolveEffectIconId("future_unknown_fx") == "ext");

    static constexpr std::array<float, 3> kSizes{{24.0f, 40.0f, 48.0f}};
    for (const float sz : kSizes)
    {
        INFO("size=" << sz);
        std::vector<std::pair<std::string_view, std::string>> builtinSigs;
        builtinSigs.reserve(kBuiltinEffectIds.size());
        for (const std::string_view id : kBuiltinEffectIds)
        {
            INFO("effect=" << id);
            CHECK(gui::iconIdFor(id) == id);
            CHECK(gui::resolveEffectIconId(id) == id);
            CHECK(gui::iconIdFor(id) != "ext");

            const auto* def = gui::findEffectIcon(id);
            REQUIRE(def != nullptr);
            CHECK(gui::EffectIcon::primitives(id, sz) > 0u);

            gui::DrawList dl;
            gui::EffectIcon::draw(dl, id, 0.0f, 0.0f, sz, 0xFFE8ECF2u);
            REQUIRE(! dl.commands().empty());
            CHECK(allCommandsFinite(dl));

            const std::string svg = gui::effectIconSvg(*def);
            CHECK(svg.starts_with("<svg "));
            CHECK(svg.find("</svg>") != std::string::npos);

            builtinSigs.emplace_back(id, serializeDrawList(dl));
        }

        // Assert all 24 built-in icons are pairwise distinct (24/24 unique).
        for (std::size_t i = 0; i < builtinSigs.size(); ++i)
            for (std::size_t j = i + 1; j < builtinSigs.size(); ++j)
            {
                INFO("collision between " << builtinSigs[i].first << " and " << builtinSigs[j].first);
                CHECK(builtinSigs[i].second != builtinSigs[j].second);
            }

        // Also ensure "ext" differs from every single built-in icon.
        gui::DrawList extDl;
        gui::EffectIcon::draw(extDl, "ext", 0.0f, 0.0f, sz, 0xFFE8ECF2u);
        const std::string extSig = serializeDrawList(extDl);
        for (const auto& [id, sig] : builtinSigs)
        {
            INFO("collision between " << id << " and ext");
            CHECK(sig != extSig);
        }
    }
}
