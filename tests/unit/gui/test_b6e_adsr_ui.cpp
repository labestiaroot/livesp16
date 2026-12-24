// PR-B6E Pass 2 Forensic GUI QA (app::gui — tests_gui):
//   - EnvelopeEditor 4 handles (0=A, 1=D, 2=S, 3=R): handleHitRect >= 44x44 aligned to 4-lpx grid,
//     visual 28x28 rects contained in plot, zero pairwise overlaps across default/extreme A/D/S/R/H
//     values and full sustain sweep (0..127) on kModalGraph (1280x768 canvas), kPanel, and 800x480
//     panel bounds.
//   - AHR compat polyline (decay=0, sustain=127) vs active ADSR (hold=INF) and AHDSR (finite hold >
//     attack) polylines, thumbnails, infinity sub-captions, GATE release marker, and playhead dot.
//   - AmpEnvelopeScreen: 6-knob ADSR strip order, SETTING popup kEnvSetting[] rows including editable
//     env.hold, rotary 0..3 selection clamping across A/D/S/R, TouchPickup2D drags on all 4 handles
//     in both Relative and Catch modes, live overlay A/D/S/R/H formatting, past-end INF drag on R
//     (and AHR H), and P1-2 16x16 rack-keyed window refit (fitScene_, fitTrack_) + R%02d T%02d badge.
//
// Headless: no sleeps, no hardware, no static source string checks.
#include "base/Limits.h"
#include "gui/core/Columns.h"
#include "gui/core/Layout.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/core/TouchGesture.h"
#include "gui/render/DrawList.h"
#include "gui/screens/Screens.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/EnvelopeEditor.h"
#include "gui/widgets/SettingPopup.h"
#include "hal/Controls.h"
#include "params/Display.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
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
namespace ampenv = ::params::display::ampenv;
using Kind = hal::ControlEvent::Kind;

constexpr gui::RectF kModalGraph{280.0f, 188.0f, 896.0f, 464.0f};
constexpr gui::RectF kPanel800x480{0.0f, 0.0f, 800.0f, 480.0f};
constexpr gui::RectF kSettingRail{104.0f, 308.0f, 160.0f, 104.0f};
constexpr std::uint32_t kEnvColour = 0xFFFF7E72u;

bool rectsOverlap(const gui::RectF& a, const gui::RectF& b) noexcept
{
    return a.x < b.right() - 1e-3f && b.x < a.right() - 1e-3f && a.y < b.bottom() - 1e-3f && b.y < a.bottom() - 1e-3f;
}

float monospaceMeasure(gui::TextStyleId, std::string_view text) noexcept
{
    return 8.0f * static_cast<float>(text.size());
}

std::int16_t toLogicalX(float cx) noexcept
{
    return static_cast<std::int16_t>(std::lround(cx / gui::touch::kToCanvas));
}

std::int16_t toLogicalY(float cy) noexcept
{
    return static_cast<std::int16_t>(std::lround(cy / gui::touch::kToCanvas));
}

hal::ControlEvent makeTouch(std::int16_t phase, float cx, float cy) noexcept
{
    hal::ControlEvent e{};
    e.kind = Kind::Touch;
    e.control = hal::Control::Screen;
    e.value = phase;
    e.x = toLogicalX(cx);
    e.y = toLogicalY(cy);
    return e;
}

gui::EnvelopeModel makeModel(int ia, int ih, int id, int is, int ir, int vel = 127, bool sync = false,
                             double bpm = 120.0) noexcept
{
    gui::EnvelopeModel m;
    const auto a = ampenv::clampIndex(ampenv::EnvStage::Attack, static_cast<float>(ia));
    const auto h = ampenv::clampIndex(ampenv::EnvStage::Hold, static_cast<float>(ih));
    const auto d = ampenv::clampIndex(ampenv::EnvStage::Attack, static_cast<float>(id));
    const auto s = ampenv::clampIndex(ampenv::EnvStage::Attack, static_cast<float>(is));
    const auto r = ampenv::clampIndex(ampenv::EnvStage::Release, static_cast<float>(ir));
    m.sync = sync;
    m.bpm = static_cast<float>(bpm);
    m.attackS = ampenv::envSeconds(ampenv::EnvStage::Attack, a, sync, bpm);
    m.holdInf = ampenv::isInfinite(ampenv::EnvStage::Hold, h);
    m.releaseInf = ampenv::isInfinite(ampenv::EnvStage::Release, r);
    m.holdS = m.holdInf ? 0.0f : ampenv::envSeconds(ampenv::EnvStage::Hold, h, sync, bpm);
    m.decayS = d == 0 ? 0.0 : ampenv::envSecondsExact(ampenv::EnvStage::Release, d, sync, bpm);
    m.sustain01 = static_cast<float>(s) / 127.0f;
    m.releaseS = m.releaseInf ? 0.0f : ampenv::envSeconds(ampenv::EnvStage::Release, r, sync, bpm);
    m.velocity = vel;
    m.colour = kEnvColour;
    m.windowS = gui::EnvelopeEditor::fitWindow(m);
    return m;
}

struct FillCol
{
    float x = 0.0f;
    float y = 0.0f;
};

std::vector<FillCol> collectFillColumns(const gui::DrawList& dl, std::uint32_t envColour)
{
    const std::uint32_t fillArgb = gui::theme::withOpacity(envColour, 0.12f);
    std::vector<FillCol> cols;
    cols.reserve(512);
    for (const auto& c : dl.commands())
    {
        if (c.op == gui::DrawCmd::Op::Fill && c.argb == fillArgb && std::fabs(c.rect.w - 2.0f) < 1e-3f)
            cols.push_back({c.rect.x, c.rect.y});
    }
    return cols;
}

std::optional<float> fillYAt(const std::vector<FillCol>& cols, float targetX) noexcept
{
    const FillCol* best = nullptr;
    float bestDist = 1e9f;
    for (const auto& col : cols)
    {
        const float d = std::fabs(col.x - targetX);
        if (d < bestDist)
        {
            bestDist = d;
            best = &col;
        }
    }
    if (best == nullptr || bestDist > 4.0f)
        return std::nullopt;
    return best->y;
}

bool hasTextExact(const gui::DrawList& dl, std::string_view needle)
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

bool hasInfCaptionIn(const gui::DrawList& dl, const gui::RectF& r)
{
    for (const auto& c : dl.commands())
    {
        if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == "\xE2\x88\x9E")
        {
            if (c.rect.x >= r.x && c.rect.x <= r.right() && c.rect.y >= r.y && c.rect.y <= r.bottom())
                return true;
        }
    }
    return false;
}

bool hasFocusRingAt(const gui::DrawList& dl, const gui::RectF& handleR, std::uint32_t accent)
{
    for (const auto& c : dl.commands())
    {
        if (c.op == gui::DrawCmd::Op::Stroke && c.argb == accent && std::fabs(c.rect.w - 36.0f) < 0.5f &&
            std::fabs(c.rect.h - 36.0f) < 0.5f && std::fabs(c.rect.x - (handleR.x - 4.0f)) < 0.5f &&
            std::fabs(c.rect.y - (handleR.y - 4.0f)) < 0.5f)
        {
            return true;
        }
    }
    return false;
}

bool hasStrokeColour(const gui::DrawList& dl, std::uint32_t argb)
{
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Stroke && c.argb == argb)
            return true;
    return false;
}

std::optional<float> maxTimeTickSeconds(const gui::DrawList& dl, const gui::RectF& plot)
{
    for (const auto& c : dl.commands())
    {
        if (c.op == gui::DrawCmd::Op::Text && std::fabs(c.rect.x - plot.right()) < 2.0f &&
            std::fabs(c.rect.y - (plot.bottom() + 24.0f)) < 2.0f)
        {
            const std::string text(dl.textOf(c));
            char* end = nullptr;
            const double val = std::strtod(text.c_str(), &end);
            if (end == text.c_str())
                return std::nullopt;
            if (text.find("ms") != std::string::npos)
                return static_cast<float>(val / 1000.0);
            if (text.find('s') != std::string::npos)
                return static_cast<float>(val);
        }
    }
    return std::nullopt;
}

void checkHandleGeometry(const gui::EnvelopeModel& m, const gui::RectF& panel)
{
    const auto plot = gui::EnvelopeEditor::plotOf(panel);
    std::array<gui::RectF, gui::EnvelopeEditor::kHandleCount> vis{};
    std::array<gui::RectF, gui::EnvelopeEditor::kHandleCount> hit{};
    for (int h = 0; h < gui::EnvelopeEditor::kHandleCount; ++h)
    {
        const auto idx = static_cast<std::size_t>(h);
        vis[idx] = gui::EnvelopeEditor::handleRect(m, h, panel);
        hit[idx] = gui::EnvelopeEditor::handleHitRect(m, h, panel);
        CHECK(vis[idx].w == Catch::Approx(28.0f));
        CHECK(vis[idx].h == Catch::Approx(28.0f));
        CHECK(hit[idx].w >= 44.0f);
        CHECK(hit[idx].h >= 44.0f);
        CHECK(L::onGrid(hit[idx]));
        CHECK(hit[idx].x >= plot.x - 1e-3f);
        CHECK(hit[idx].y >= plot.y - 1e-3f);
        CHECK(hit[idx].right() <= plot.right() + 1e-3f);
        CHECK(hit[idx].bottom() <= plot.bottom() + 1e-3f);
        CHECK(vis[idx].x >= plot.x - 1e-3f);
        CHECK(vis[idx].y >= plot.y - 1e-3f);
        CHECK(vis[idx].right() <= plot.right() + 1e-3f);
        CHECK(vis[idx].bottom() <= plot.bottom() + 1e-3f);
        // Visual 28x28 rect must stay within its 44x44 4-lpx-snapped hit rect.
        CHECK(vis[idx].x >= hit[idx].x - 1e-3f);
        CHECK(vis[idx].y >= hit[idx].y - 1e-3f);
        CHECK(vis[idx].right() <= hit[idx].right() + 1e-3f);
        CHECK(vis[idx].bottom() <= hit[idx].bottom() + 1e-3f);
    }
    for (int i = 0; i < gui::EnvelopeEditor::kHandleCount; ++i)
    {
        for (int j = i + 1; j < gui::EnvelopeEditor::kHandleCount; ++j)
        {
            const auto ii = static_cast<std::size_t>(i);
            const auto jj = static_cast<std::size_t>(j);
            CHECK_FALSE(rectsOverlap(hit[ii], hit[jj]));
            CHECK_FALSE(rectsOverlap(vis[ii], vis[jj]));
        }
    }
}

class AdsrParamSource final : public gui::ParamSource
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
            value = static_cast<float>(p->clamp(static_cast<double>(value)));
        else if (const auto* c = spec(key))
            value = c->clamp(value);
        vals_[{std::string(key), sc}] = value;
        ++setCount_;
        ++rev_;
    }

    bool lockOf(std::string_view, std::uint16_t, int, float&) const override { return false; }
    void setLock(std::string_view, std::uint16_t, int, float) override {}
    std::uint64_t revision() const noexcept override { return rev_; }

    int setCount() const noexcept { return setCount_; }
    void resetCounters() noexcept { setCount_ = 0; }

private:
    static std::uint16_t normalizeScope(std::string_view key, std::uint16_t scope) noexcept
    {
        if (key.starts_with("ui."))
            return 0;
        if (const auto* p = params::find(key))
        {
            if (p->scope == params::ParamScope::Project)
                return 0;
        }
        return scope;
    }

    using Key = std::pair<std::string, std::uint16_t>;
    std::map<Key, float> vals_;
    int setCount_ = 0;
    std::uint64_t rev_ = 1;
};

struct AdsrRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    AdsrParamSource values;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000.0;

    AdsrRig()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.measure = &monospaceMeasure;
        shell = std::make_unique<gui::Shell>(std::move(cfg));
    }
    ~AdsrRig() { shell.reset(); }
    AdsrRig(const AdsrRig&) = delete;
    AdsrRig& operator=(const AdsrRig&) = delete;

    void frame(int count = 1, double dtMs = 500.0)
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
        hal::ControlEvent e{};
        e.kind = Kind::Press;
        e.control = ctrl;
        e.value = val;
        shell->dispatch(e, now += 20.0);
    }

    void release(hal::Control ctrl)
    {
        hal::ControlEvent e{};
        e.kind = Kind::Release;
        e.control = ctrl;
        e.value = 0;
        shell->dispatch(e, now += 20.0);
    }

    void turn(hal::Control ctrl, int detents)
    {
        hal::ControlEvent e{};
        e.kind = Kind::Turn;
        e.control = ctrl;
        e.value = detents;
        shell->dispatch(e, now += 20.0);
    }

    void touch(float cx, float cy, std::int16_t phase) { shell->dispatch(makeTouch(phase, cx, cy), now += 20.0); }

    void tapRect(const gui::RectF& r)
    {
        const float cx = r.x + r.w * 0.5f;
        const float cy = r.y + r.h * 0.5f;
        touch(cx, cy, gui::touch::kDown);
        touch(cx, cy, gui::touch::kUp);
        frame();
    }

    gui::EnvelopeModel currentModel() const
    {
        const auto sc = shell->state().trackScope();
        const bool sync = values.get("env.sync", sc) >= 0.5f;
        const int ia = static_cast<int>(std::lround(values.get("env.attack", sc)));
        const int ih = static_cast<int>(std::lround(values.get("env.hold", sc)));
        const int id = static_cast<int>(std::lround(values.get("env.decay", sc)));
        const int is = static_cast<int>(std::lround(values.get("env.sustain", sc)));
        const int ir = static_cast<int>(std::lround(values.get("env.release", sc)));
        const int vel = static_cast<int>(std::lround(values.get("env.velocity", sc)));
        return makeModel(ia, ih, id, is, ir, vel, sync, 120.0);
    }

    std::pair<float, float> handleCentre(int h) const
    {
        const auto r = gui::EnvelopeEditor::handleRect(currentModel(), h, kModalGraph);
        return {r.x + r.w * 0.5f, r.y + r.h * 0.5f};
    }

    void reopenWith(int ia, int ih, int id, int is, int ir, int vel = 64, int pickupMode = 0)
    {
        shell->home();
        frame();
        const auto sc = shell->state().trackScope();
        values.set("env.attack", sc, static_cast<float>(ia));
        values.set("env.hold", sc, static_cast<float>(ih));
        values.set("env.decay", sc, static_cast<float>(id));
        values.set("env.sustain", sc, static_cast<float>(is));
        values.set("env.release", sc, static_cast<float>(ir));
        values.set("env.velocity", sc, static_cast<float>(vel));
        values.set("env.attackCurve", sc, 0.0f);
        values.set("env.releaseCurve", sc, 0.0f);
        values.set("env.sync", sc, 0.0f);
        values.set("ui.envAutoZoom", 0, 0.0f);
        values.set("touch.pickupMode", 0, static_cast<float>(pickupMode));
        REQUIRE(shell->open("track.ampEnvelope"));
        frame(2);
        values.resetCounters();
    }
};
} // namespace

TEST_CASE("B6E EnvelopeEditor: 4 handles >=44x44 on 4-lpx grid and zero overlap across extremes", "[gui][b6e][adsr]")
{
    static_assert(gui::EnvelopeEditor::kHandleCount == 4);

    struct Case
    {
        int ia, ih, id, is, ir;
    };
    constexpr std::array<Case, 12> kExtremes{{
        {0, 128, 0, 127, 0},       // default AHR hold=INF
        {0, 0, 0, 0, 0},           // all zero ADSR
        {127, 127, 127, 127, 127}, // all max finite
        {127, 128, 0, 127, 128},   // A=127, D=0, S=127, H=INF, R=INF
        {0, 0, 127, 0, 127},       // A=0, D=127, S=0, H=0, R=127
        {0, 128, 127, 0, 127},     // A=0, D=127, S=0, H=INF, R=127
        {0, 0, 1, 0, 1},           // tight bottom-left cluster
        {127, 127, 1, 126, 1},     // tight top-right cluster
        {64, 128, 64, 64, 128},    // mid ADSR hold=INF release=INF
        {64, 100, 64, 64, 64},     // mid AHDSR finite hold
        {127, 0, 0, 127, 0},       // AHR A=127 H=0 R=0
        {32, 20, 0, 127, 30},      // AHR finite classic
    }};

    const std::array<gui::RectF, 3> kPanels{{kModalGraph, gui::EnvelopeEditor::kPanel, kPanel800x480}};

    for (const auto& panel : kPanels)
    {
        for (const auto& tc : kExtremes)
        {
            const auto m = makeModel(tc.ia, tc.ih, tc.id, tc.is, tc.ir);
            checkHandleGeometry(m, panel);
        }
        // Dense sustain sweep catches vertical proximity transitions across the kMinSep boundary.
        for (int sus = 0; sus <= 127; ++sus)
        {
            checkHandleGeometry(makeModel(0, 0, 0, sus, 0), panel);
            checkHandleGeometry(makeModel(0, 20, 10, sus, 10), panel);
            checkHandleGeometry(makeModel(0, 128, 10, sus, 128), panel);
        }
        // Forced tiny window clamps all four handles into the right/left bounds without overlapping.
        gui::EnvelopeModel clamped = makeModel(127, 127, 127, 64, 127);
        clamped.windowS = 0.1f;
        checkHandleGeometry(clamped, panel);
        clamped.sustain01 = 0.0f;
        checkHandleGeometry(clamped, panel);
        clamped.sustain01 = 1.0f;
        clamped.decayS = 0.0;
        checkHandleGeometry(clamped, panel);
    }

    // Handle index ordering 0=A, 1=D, 2=S, 3=R on well-separated ADSR envelope.
    const auto m = makeModel(32, 0, 40, 64, 40);
    const auto rA = gui::EnvelopeEditor::handleRect(m, 0, kModalGraph);
    const auto rD = gui::EnvelopeEditor::handleRect(m, 1, kModalGraph);
    const auto rS = gui::EnvelopeEditor::handleRect(m, 2, kModalGraph);
    const auto rR = gui::EnvelopeEditor::handleRect(m, 3, kModalGraph);
    CHECK(rA.x < rD.x);
    CHECK(rD.x < rS.x);
    CHECK(rS.x < rR.x);
    CHECK(rA.y < rD.y);
    CHECK(rD.y == Catch::Approx(rS.y));
    CHECK(rS.y < rR.y);
}

TEST_CASE("B6E EnvelopeEditor: AHR compat vs ADSR (hold=INF) vs AHDSR (finite hold) polylines", "[gui][b6e][adsr]")
{
    const auto& pal = gui::theme::palette(true);
    const gui::TextMeasure measure = &monospaceMeasure;
    gui::FocusState focus{};
    const gui::UiContext ctx{pal, measure, 1000.0, focus};
    const auto plot = gui::EnvelopeEditor::plotOf(kModalGraph);
    const gui::RectF thumb{0.0f, 0.0f, 160.0f, 64.0f};

    // 1. AHR compatibility (decay=0, sustain=127, hold=INF): flat at top, INF badge on S handle only.
    {
        auto m = makeModel(20, 128, 0, 127, 30);
        REQUIRE_FALSE(m.isAdsrActive());
        gui::DrawList dl;
        gui::EnvelopeEditor::draw(dl, ctx, m, kModalGraph);
        const auto cols = collectFillColumns(dl, m.colour);
        REQUIRE_FALSE(cols.empty());
        const auto yMid = fillYAt(cols, plot.x + plot.w * 0.5f);
        const auto yEnd = fillYAt(cols, plot.right() - 4.0f);
        REQUIRE(yMid.has_value());
        REQUIRE(yEnd.has_value());
        CHECK(*yMid == Catch::Approx(plot.y).margin(1.0f));
        CHECK(*yEnd == Catch::Approx(plot.y).margin(1.0f));
        CHECK(hasTextExact(dl, "A"));
        CHECK(hasTextExact(dl, "D"));
        CHECK(hasTextExact(dl, "S"));
        CHECK(hasTextExact(dl, "R"));
        CHECK(hasInfCaptionIn(dl, gui::EnvelopeEditor::handleRect(m, 2, kModalGraph)));
        CHECK_FALSE(hasInfCaptionIn(dl, gui::EnvelopeEditor::handleRect(m, 3, kModalGraph)));

        gui::DrawList tdl;
        gui::EnvelopeEditor::drawThumb(tdl, ctx, thumb, m);
        CHECK_FALSE(collectFillColumns(tdl, m.colour).empty());
    }

    // 2. Active ADSR with hold=INF: immediate decay after attack, sustain plateau at ySus, release to bottom.
    {
        auto m = makeModel(20, 128, 30, 51, 30); // decay=0.3s, sustain≈0.40, release=0.3s
        REQUIRE(m.isAdsrActive());
        m.gate = true;
        m.playheadS = gui::EnvelopeEditor::sustainStartS(m) + 0.05f;
        gui::DrawList dl;
        gui::EnvelopeEditor::draw(dl, ctx, m, kModalGraph);
        const auto cols = collectFillColumns(dl, m.colour);
        REQUIRE_FALSE(cols.empty());

        const float ySus = gui::EnvelopeEditor::yOf(m.sustain01, kModalGraph);
        const float xDecayMid =
            gui::EnvelopeEditor::xOf(m, m.attackS + static_cast<float>(m.decayS) * 0.5f, kModalGraph);
        const float xSusStart = gui::EnvelopeEditor::xOf(m, gui::EnvelopeEditor::sustainStartS(m), kModalGraph);
        const float xSusMid = gui::EnvelopeEditor::xOf(
            m, (gui::EnvelopeEditor::sustainStartS(m) + gui::EnvelopeEditor::sustainEndS(m)) * 0.5f, kModalGraph);
        const float xRelMid = gui::EnvelopeEditor::xOf(
            m, (gui::EnvelopeEditor::sustainEndS(m) + gui::EnvelopeEditor::releaseEndS(m)) * 0.5f, kModalGraph);
        const auto yDecayMid = fillYAt(cols, xDecayMid);
        const auto ySusAtStart = fillYAt(cols, xSusStart + 2.0f);
        const auto ySusAtMid = fillYAt(cols, xSusMid);
        const auto yRelAtMid = fillYAt(cols, xRelMid);
        REQUIRE(yDecayMid.has_value());
        REQUIRE(ySusAtStart.has_value());
        REQUIRE(ySusAtMid.has_value());
        REQUIRE(yRelAtMid.has_value());
        // No hold plateau when hold=INF in ADSR mode.
        CHECK(*yDecayMid > plot.y + 10.0f);
        CHECK(*yDecayMid < ySus - 10.0f);
        CHECK(*ySusAtStart == Catch::Approx(ySus).margin(4.0f));
        CHECK(*ySusAtMid == Catch::Approx(ySus).margin(2.0f));
        CHECK(*yRelAtMid > ySus + 10.0f);
        CHECK(*yRelAtMid < plot.bottom() - 10.0f);
        CHECK_FALSE(hasInfCaptionIn(dl, gui::EnvelopeEditor::handleRect(m, 2, kModalGraph)));
        CHECK_FALSE(hasInfCaptionIn(dl, gui::EnvelopeEditor::handleRect(m, 3, kModalGraph)));
        // Playhead dot rendered at 14x14 in palette playhead colour.
        bool foundPlayhead = false;
        for (const auto& c : dl.commands())
        {
            if (c.op == gui::DrawCmd::Op::Fill && c.argb == pal.playhead && std::fabs(c.rect.w - 14.0f) < 0.5f &&
                std::fabs(c.rect.h - 14.0f) < 0.5f)
            {
                foundPlayhead = true;
            }
        }
        CHECK(foundPlayhead);
        // GATE dashed marker present at sustainEndS when release is finite.
        const float xg = gui::EnvelopeEditor::xOf(m, gui::EnvelopeEditor::sustainEndS(m), kModalGraph);
        bool foundGate = false;
        for (const auto& c : dl.commands())
        {
            if (c.op == gui::DrawCmd::Op::Fill && c.argb == pal.text3 && std::fabs(c.rect.x - xg) < 2.0f &&
                c.rect.y >= plot.y && c.rect.y <= plot.bottom())
            {
                foundGate = true;
            }
        }
        CHECK(foundGate);

        // releaseInf holds sustain plateau to plot.right() and puts INF caption on R.
        auto mInf = m;
        mInf.releaseInf = true;
        mInf.windowS = gui::EnvelopeEditor::fitWindow(mInf);
        gui::DrawList dlInf;
        gui::EnvelopeEditor::draw(dlInf, ctx, mInf, kModalGraph);
        const auto colsInf = collectFillColumns(dlInf, mInf.colour);
        const auto yInfEnd = fillYAt(colsInf, plot.right() - 4.0f);
        REQUIRE(yInfEnd.has_value());
        CHECK(*yInfEnd == Catch::Approx(ySus).margin(2.0f));
        CHECK(hasInfCaptionIn(dlInf, gui::EnvelopeEditor::handleRect(mInf, 3, kModalGraph)));
    }

    // 3. Active AHDSR with finite hold > attack: peak plateau [A, H], then decay to sustain, then release.
    {
        auto m = makeModel(16, 36, 30, 64, 30); // hold=0.4s > attack=0.1s
        REQUIRE(m.isAdsrActive());
        REQUIRE_FALSE(m.holdInf);
        REQUIRE(m.holdS > m.attackS);
        gui::DrawList dl;
        gui::EnvelopeEditor::draw(dl, ctx, m, kModalGraph);
        const auto cols = collectFillColumns(dl, m.colour);
        const float xHoldMid = gui::EnvelopeEditor::xOf(m, (m.attackS + m.holdS) * 0.5f, kModalGraph);
        const float xDecayMid = gui::EnvelopeEditor::xOf(m, m.holdS + static_cast<float>(m.decayS) * 0.5f, kModalGraph);
        const float xSusMid = gui::EnvelopeEditor::xOf(
            m, (gui::EnvelopeEditor::sustainStartS(m) + gui::EnvelopeEditor::sustainEndS(m)) * 0.5f, kModalGraph);
        const auto yHoldMid = fillYAt(cols, xHoldMid);
        const auto yDecayMid = fillYAt(cols, xDecayMid);
        const auto ySusMid = fillYAt(cols, xSusMid);
        const float ySus = gui::EnvelopeEditor::yOf(m.sustain01, kModalGraph);
        REQUIRE(yHoldMid.has_value());
        REQUIRE(yDecayMid.has_value());
        REQUIRE(ySusMid.has_value());
        CHECK(*yHoldMid == Catch::Approx(plot.y).margin(1.0f));
        CHECK(*yDecayMid > plot.y + 10.0f);
        CHECK(*yDecayMid < ySus - 10.0f);
        CHECK(*ySusMid == Catch::Approx(ySus).margin(2.0f));

        gui::DrawList tdl;
        gui::EnvelopeEditor::drawThumb(tdl, ctx, thumb, m);
        const auto tcols = collectFillColumns(tdl, m.colour);
        REQUIRE_FALSE(tcols.empty());
        const float tx0 = thumb.x + 14.0f;
        const float tw = thumb.w - 28.0f;
        const float ty0 = thumb.y + 12.0f;
        const float ty1 = thumb.bottom() - 10.0f;
        const float tHoldMidX = tx0 + tw * ((m.attackS + m.holdS) * 0.5f / m.windowS);
        const float tSusMidX =
            tx0 +
            tw * ((gui::EnvelopeEditor::sustainStartS(m) + gui::EnvelopeEditor::sustainEndS(m)) * 0.5f / m.windowS);
        const auto tyHold = fillYAt(tcols, tHoldMidX);
        const auto tySus = fillYAt(tcols, tSusMidX);
        REQUIRE(tyHold.has_value());
        REQUIRE(tySus.has_value());
        CHECK(*tyHold == Catch::Approx(ty0).margin(2.0f));
        const float expectedTySus = ty1 - (ty1 - ty0) * m.sustain01;
        CHECK(*tySus == Catch::Approx(expectedTySus).margin(3.0f));
    }
}

TEST_CASE("B6E AmpEnvelopeScreen: 6-knob ADSR strip, SETTING HOLD popup and rotary 0..3", "[gui][b6e][adsr]")
{
    AdsrRig rig;
    const auto scope = rig.shell->state().trackScope();
    REQUIRE(rig.shell->open("track.ampEnvelope"));
    rig.frame(2);

    // Exact 6-knob strip order and labels.
    constexpr std::array<std::string_view, 6> kExpectedLabels{"ATTACK",  "DECAY",    "SUSTAIN",
                                                              "RELEASE", "VELOCITY", "TRIGGER MODE"};
    const auto& cols = rig.shell->strip().model().columns;
    for (std::size_t i = 0; i < kExpectedLabels.size(); ++i)
    {
        REQUIRE(cols[i].spec != nullptr);
        CHECK(cols[i].spec->label == kExpectedLabels[i]);
    }
    constexpr std::array<std::string_view, 6> kExpectedKeys{"env.attack",  "env.decay",    "env.sustain",
                                                            "env.release", "env.velocity", "track.triggerMode"};
    for (std::size_t i = 0; i < kExpectedKeys.size(); ++i)
        CHECK(cols[i].spec == gui::columns::find(kExpectedKeys[i]));

    // Rotary selects handles 0..3 (default active_ = 1 [D], clamps at 0 and 3).
    const auto& pal = gui::theme::palette(true);
    auto activeIndex = [&]() -> int
    {
        const auto m = rig.currentModel();
        for (int h = 0; h < gui::EnvelopeEditor::kHandleCount; ++h)
            if (hasFocusRingAt(rig.dl, gui::EnvelopeEditor::handleRect(m, h, kModalGraph), pal.accent))
                return h;
        return -1;
    };
    rig.shell->focus().focused = -1;
    rig.frame();
    CHECK(activeIndex() == 1);
    rig.turn(hal::Control::Selector, 1);
    rig.frame();
    CHECK(activeIndex() == 2);
    rig.turn(hal::Control::Selector, 1);
    rig.frame();
    CHECK(activeIndex() == 3);
    rig.turn(hal::Control::Selector, 1); // clamped at 3
    rig.frame();
    CHECK(activeIndex() == 3);
    rig.turn(hal::Control::Selector, -1);
    rig.frame();
    CHECK(activeIndex() == 2);
    rig.turn(hal::Control::Selector, -1);
    rig.frame();
    CHECK(activeIndex() == 1);
    rig.turn(hal::Control::Selector, -1);
    rig.frame();
    CHECK(activeIndex() == 0);
    rig.turn(hal::Control::Selector, -1); // clamped at 0
    rig.frame();
    CHECK(activeIndex() == 0);

    // SETTING popup contains kEnvSetting[] rows including HOLD (env.hold), editable end-to-end.
    rig.tapRect(kSettingRail);
    REQUIRE(rig.shell->popupDepth() == 1);
    auto* popup = dynamic_cast<gui::SettingPopup*>(rig.shell->topPopup());
    REQUIRE(popup != nullptr);
    constexpr std::array<std::string_view, 7> kSettingLabels{"HOLD",      "ATTACK CURVE",  "RELEASE CURVE", "SYNC",
                                                             "RETRIGGER", "VELOCITY SENS", "BYPASS"};
    for (std::size_t i = 0; i < kSettingLabels.size(); ++i)
        CHECK(popup->row(static_cast<int>(i)).label == kSettingLabels[i]);
    CHECK(popup->row(0).spec == gui::columns::find("env.hold"));
    CHECK(popup->row(0).value == Catch::Approx(128.0f));

    // Edit HOLD down from INF, verify BACK cancels without writing.
    rig.press(hal::Control::SelectorPush);
    CHECK(popup->editing());
    rig.turn(hal::Control::Selector, -1);
    rig.press(hal::Control::Back);
    CHECK_FALSE(popup->editing());
    CHECK(rig.values.get("env.hold", scope) == Catch::Approx(128.0f));

    // Edit HOLD down from INF and commit with SelectorPush.
    rig.press(hal::Control::SelectorPush);
    rig.turn(hal::Control::Selector, -2);
    rig.press(hal::Control::SelectorPush);
    CHECK_FALSE(popup->editing());
    CHECK(rig.values.get("env.hold", scope) == Catch::Approx(126.0f));
    rig.press(hal::Control::Back);
    rig.frame();
    CHECK(rig.shell->popupDepth() == 0);
}

TEST_CASE("B6E AmpEnvelopeScreen: TouchPickup2D Relative/Catch on all 4 handles, overlay A/D/S/R/H and INF",
          "[gui][b6e][adsr]")
{
    AdsrRig rig;
    const auto scope = rig.shell->state().trackScope();
    const auto plot = gui::EnvelopeEditor::plotOf(kModalGraph);
    const auto& pal = gui::theme::palette(true);

    // Relative mode drags on all 4 handles (0=A, 1=D, 2=S, 3=R) + live overlay readout assertions.
    // Attack=32 (0.3s), Hold=0, Decay=40 (0.5s), Sustain=64 (0.504), Release=40 (0.5s), Velocity=64 -> window=2.0s.
    rig.reopenWith(32, 0, 40, 64, 40, 64, 0);
    {
        const auto [hx, hy] = rig.handleCentre(0);
        rig.touch(hx, hy, gui::touch::kDown);
        rig.touch(hx + 60.0f, hy - 40.0f, gui::touch::kDrag);
        rig.frame();
        CHECK(hasTextExact(rig.dl, "ATTACK"));
        CHECK(hasTextContaining(rig.dl, "ms  V:"));
        rig.touch(hx + 60.0f, hy - 40.0f, gui::touch::kUp);
        rig.frame();
        CHECK(rig.values.get("env.attack", scope) > 32.0f);
        CHECK(rig.values.get("env.velocity", scope) > 64.0f);
    }

    rig.reopenWith(32, 0, 40, 64, 40, 64, 0);
    {
        const auto [hx, hy] = rig.handleCentre(1);
        rig.touch(hx, hy, gui::touch::kDown);
        rig.touch(hx + 60.0f, hy - 40.0f, gui::touch::kDrag);
        rig.frame();
        CHECK(hasTextExact(rig.dl, "DECAY"));
        CHECK(hasTextContaining(rig.dl, "ms  S:"));
        rig.touch(hx + 60.0f, hy - 40.0f, gui::touch::kUp);
        rig.frame();
        CHECK(rig.values.get("env.decay", scope) > 40.0f);
        CHECK(rig.values.get("env.sustain", scope) > 64.0f);
    }

    rig.reopenWith(32, 0, 40, 64, 40, 64, 0);
    {
        const auto [hx, hy] = rig.handleCentre(2);
        rig.touch(hx, hy, gui::touch::kDown);
        rig.touch(hx, hy - 60.0f, gui::touch::kDrag);
        rig.frame();
        CHECK(hasTextExact(rig.dl, "SUSTAIN"));
        CHECK(hasTextContaining(rig.dl, "%"));
        rig.touch(hx, hy - 60.0f, gui::touch::kUp);
        rig.frame();
        CHECK(rig.values.get("env.sustain", scope) > 64.0f);
    }

    rig.reopenWith(32, 0, 40, 64, 40, 64, 0);
    {
        const auto [hx, hy] = rig.handleCentre(3);
        rig.touch(hx, hy, gui::touch::kDown);
        rig.touch(hx + 40.0f, hy, gui::touch::kDrag);
        rig.frame();
        CHECK(hasTextExact(rig.dl, "RELEASE"));
        CHECK(hasTextContaining(rig.dl, "ms"));
        rig.touch(hx + 40.0f, hy, gui::touch::kUp);
        rig.frame();
        CHECK(rig.values.get("env.release", scope) > 40.0f);
    }

    // Handle R dragged past plot.right() sets INF (128) and overlay displays "INF".
    rig.reopenWith(32, 0, 40, 64, 40, 64, 0);
    {
        const auto [hx, hy] = rig.handleCentre(3);
        rig.touch(hx, hy, gui::touch::kDown);
        rig.touch(plot.right() + 60.0f, hy, gui::touch::kDrag);
        rig.frame();
        CHECK(hasTextExact(rig.dl, "RELEASE"));
        CHECK(hasTextExact(rig.dl, "INF"));
        rig.touch(plot.right() + 60.0f, hy, gui::touch::kUp);
        rig.frame();
        CHECK(rig.values.get("env.release", scope) == Catch::Approx(static_cast<float>(ampenv::kInfinityIndex)));
    }

    // Catch mode on all 4 handles: dragging away writes nothing and paints warn overlay; crossing writes.
    for (int h = 0; h < gui::EnvelopeEditor::kHandleCount; ++h)
    {
        rig.reopenWith(32, 0, 40, 64, 40, 64, 1);
        const auto [hx, hy] = rig.handleCentre(h);
        rig.touch(hx - 12.0f, hy, gui::touch::kDown);
        rig.touch(hx - 48.0f, hy, gui::touch::kDrag);
        rig.frame();
        CHECK(rig.values.setCount() == 0);
        CHECK(hasStrokeColour(rig.dl, pal.warn));
        const float targetY = (h == 2) ? (hy - 48.0f) : hy;
        rig.touch(hx + 48.0f, targetY, gui::touch::kDrag);
        rig.frame();
        CHECK(rig.values.setCount() > 0);
        rig.touch(hx + 48.0f, targetY, gui::touch::kUp);
        rig.frame();
    }

    // Long-time & hold overlay variants: A >= 1s, D >= 1s, AHDSR S+H, AHR H:INF / H:ms, R >= 1s.
    rig.reopenWith(80, 0, 80, 64, 80, 64, 0);
    {
        const auto [hx, hy] = rig.handleCentre(0);
        rig.touch(hx, hy, gui::touch::kDown);
        rig.touch(hx + 24.0f, hy, gui::touch::kDrag);
        rig.frame();
        CHECK(hasTextContaining(rig.dl, "s  V:"));
        rig.touch(hx + 24.0f, hy, gui::touch::kUp);
        rig.frame();
    }
    rig.reopenWith(80, 0, 80, 64, 80, 64, 0);
    {
        const auto [hx, hy] = rig.handleCentre(1);
        rig.touch(hx, hy, gui::touch::kDown);
        rig.touch(hx + 24.0f, hy, gui::touch::kDrag);
        rig.frame();
        CHECK(hasTextContaining(rig.dl, "s  S:"));
        rig.touch(hx + 24.0f, hy, gui::touch::kUp);
        rig.frame();
    }
    rig.reopenWith(16, 36, 30, 64, 30, 64, 0);
    {
        const auto [hx, hy] = rig.handleCentre(2);
        rig.touch(hx, hy, gui::touch::kDown);
        rig.touch(hx, hy - 28.0f, gui::touch::kDrag);
        rig.frame();
        CHECK(hasTextExact(rig.dl, "SUSTAIN"));
        CHECK(hasTextContaining(rig.dl, "H:"));
        CHECK(hasTextContaining(rig.dl, "S:"));
        rig.touch(hx, hy - 28.0f, gui::touch::kUp);
        rig.frame();
    }
    rig.reopenWith(0, 20, 0, 127, 30, 64, 0);
    {
        const auto [hx, hy] = rig.handleCentre(2);
        rig.touch(hx, hy, gui::touch::kDown);
        rig.touch(plot.right() + 60.0f, hy, gui::touch::kDrag);
        rig.frame();
        CHECK(hasTextExact(rig.dl, "SUSTAIN"));
        CHECK(hasTextContaining(rig.dl, "H:INF  S:100%"));
        rig.touch(plot.right() + 60.0f, hy, gui::touch::kUp);
        rig.frame();
        CHECK(rig.values.get("env.hold", scope) == Catch::Approx(static_cast<float>(ampenv::kInfinityIndex)));
    }
    rig.reopenWith(80, 0, 80, 64, 80, 64, 0);
    {
        const auto [hx, hy] = rig.handleCentre(3);
        rig.touch(hx, hy, gui::touch::kDown);
        rig.touch(hx + 24.0f, hy, gui::touch::kDrag);
        rig.frame();
        CHECK(hasTextExact(rig.dl, "RELEASE"));
        CHECK(hasTextContaining(rig.dl, " s"));
        rig.touch(hx + 24.0f, hy, gui::touch::kUp);
        rig.frame();
    }
}

TEST_CASE("B6E AmpEnvelopeScreen: P1-2 16x16 rack-keyed window refit and R%02d T%02d badge", "[gui][b6e][adsr]")
{
    AdsrRig rig;
    const auto plot = gui::EnvelopeEditor::plotOf(kModalGraph);
    rig.values.set("ui.envAutoZoom", 0, 0.0f);

    const std::uint16_t rack0Track0 = gui::UiState::packTrackScope(0, 0);
    const std::uint16_t rack15Track0 = gui::UiState::packTrackScope(15, 0);
    const std::uint16_t rack15Track1 = gui::UiState::packTrackScope(15, 1);

    // Rack 0 Track 0: long ADSR envelope (window >= 10 s).
    rig.values.set("env.attack", rack0Track0, 80.0f);
    rig.values.set("env.decay", rack0Track0, 80.0f);
    rig.values.set("env.sustain", rack0Track0, 64.0f);
    rig.values.set("env.release", rack0Track0, 80.0f);
    rig.values.set("env.hold", rack0Track0, 128.0f);

    // Rack 15 Track 0: short ADSR envelope (window < 2 s) — same selectedTrack index (1)!
    rig.values.set("env.attack", rack15Track0, 0.0f);
    rig.values.set("env.decay", rack15Track0, 10.0f);
    rig.values.set("env.sustain", rack15Track0, 64.0f);
    rig.values.set("env.release", rack15Track0, 10.0f);
    rig.values.set("env.hold", rack15Track0, 128.0f);

    // Rack 15 Track 1: long ADSR envelope (window >= 10 s).
    rig.values.set("env.attack", rack15Track1, 80.0f);
    rig.values.set("env.decay", rack15Track1, 80.0f);
    rig.values.set("env.sustain", rack15Track1, 64.0f);
    rig.values.set("env.release", rack15Track1, 80.0f);
    rig.values.set("env.hold", rack15Track1, 128.0f);

    rig.shell->state().scene = 1;
    rig.shell->state().focusedScene = -1;
    rig.shell->state().selectedTrack = 1;
    REQUIRE(rig.shell->open("track.ampEnvelope"));
    rig.frame(2);

    CHECK(hasTextExact(rig.dl, "R01 T01"));
    const auto wRack0 = maxTimeTickSeconds(rig.dl, plot);
    REQUIRE(wRack0.has_value());
    CHECK(*wRack0 >= 5.0f);

    // Staying on the same (fitScene_, fitTrack_) with auto-zoom OFF must NOT shrink the window immediately.
    rig.values.set("env.attack", rack0Track0, 0.0f);
    rig.values.set("env.decay", rack0Track0, 10.0f);
    rig.values.set("env.release", rack0Track0, 10.0f);
    rig.frame(2);
    const auto wSameKey = maxTimeTickSeconds(rig.dl, plot);
    REQUIRE(wSameKey.has_value());
    CHECK(*wSameKey == Catch::Approx(*wRack0));

    // Restore Rack 0 Track 0 long envelope, then switch ONLY Rack (0 -> 15) keeping selectedTrack == 1.
    rig.values.set("env.attack", rack0Track0, 80.0f);
    rig.values.set("env.decay", rack0Track0, 80.0f);
    rig.values.set("env.release", rack0Track0, 80.0f);
    rig.frame();
    rig.shell->state().focusedScene = 15;
    rig.frame(2);

    CHECK(hasTextExact(rig.dl, "R16 T01"));
    CHECK_FALSE(hasTextExact(rig.dl, "R01 T01"));
    const auto wRack15 = maxTimeTickSeconds(rig.dl, plot);
    REQUIRE(wRack15.has_value());
    CHECK(*wRack15 < 2.0f);

    // Switch Track (1 -> 2) on Rack 15: badge updates to R16 T02 and window widens immediately.
    rig.shell->selectTrack(2);
    rig.frame(2);
    CHECK(hasTextExact(rig.dl, "R16 T02"));
    const auto wRack15T2 = maxTimeTickSeconds(rig.dl, plot);
    REQUIRE(wRack15T2.has_value());
    CHECK(*wRack15T2 >= 5.0f);

    // Switch via scene (focusedScene cleared, scene=16) back to Track 1: badge R16 T01, window shrinks again.
    rig.shell->state().focusedScene = -1;
    rig.shell->state().scene = 16;
    rig.shell->selectTrack(1);
    rig.frame(2);
    CHECK(hasTextExact(rig.dl, "R16 T01"));
    const auto wBack = maxTimeTickSeconds(rig.dl, plot);
    REQUIRE(wBack.has_value());
    CHECK(*wBack < 2.0f);
}
