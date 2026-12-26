// PR-B4A: executable touch-gesture coverage for the zero-jump pickup primitives
// (TouchPickup1D / TouchPickup2D / TouchScroll / TouchReorder / buildTouchOverlay) and for every
// screen body that routes through them (Mixer, UTILITY PADS, LFO, Amp Envelope, XY FX, Motion,
// SetSlice / Playback / SamplingEdit markers, Sequence ruler, MIDI CC + Piano, SettingsBody,
// StatusRow breadcrumb/DSP and Toast). All assertions are runtime state rendered through the
// real Shell dispatch path; no source-text matching.
#include "gui/core/Columns.h"
#include "gui/core/CommandIds.h"
#include "gui/core/Layout.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/core/TouchGesture.h"
#include "gui/screens/Screens.h"
#include "gui/screens/lfo/LfoView.h"
#include "gui/screens/motion/MotionView.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/screens/sampling/SamplingView.h"
#include "gui/screens/sequence/SequenceView.h"
#include "gui/screens/setslice/SliceView.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/CcCard.h"
#include "gui/widgets/ChannelStrip.h"
#include "gui/widgets/EnvelopeEditor.h"
#include "gui/widgets/Meter.h"
#include "gui/widgets/PianoKeyboard.h"
#include "gui/widgets/StatusRow.h"
#include "gui/widgets/StepGrid.h"
#include "gui/widgets/StepRuler.h"
#include "gui/widgets/Toast.h"
#include "gui/widgets/WaveformEditor.h"
#include "hal/Controls.h"
#include "params/Display.h"
#include "params/Params.h"
#include "viewmodel/XyFxView.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
namespace ampenv = ::params::display::ampenv;

float monospaceMeasure(gui::TextStyleId, std::string_view text) noexcept
{
    return 8.0f * static_cast<float>(text.size());
}

struct RecordedCmd
{
    std::string id;
    int a = 0;
    int b = 0;
    int c = 0;
};

// A ParamSource over the real catalogue / settings tables, with per-step locks and write counters
// so screens can be asserted on the exact values (and write counts) their touch paths produce.
class TouchParamSource final : public gui::ParamSource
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
        lastSetKey_ = std::string(key);
    }

    bool lockOf(std::string_view key, std::uint16_t scope, int step, float& out) const override
    {
        if (step < 1 || step > 64)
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

    void setLock(std::string_view key, std::uint16_t scope, int step, float value) override
    {
        if (step < 1 || step > 64)
            return;
        const auto sc = normalizeScope(key, scope);
        if (const auto* c = spec(key))
            value = c->clamp(value);
        locks_[{std::string(key), sc}][static_cast<std::size_t>(step - 1)] = value;
        ++setLockCount_;
        ++rev_;
    }

    std::uint64_t revision() const noexcept override { return rev_; }

    void resetCounters() noexcept
    {
        setCount_ = 0;
        setLockCount_ = 0;
        lastSetKey_.clear();
    }
    void clearLocks()
    {
        locks_.clear();
        ++rev_;
    }
    int setCount() const noexcept { return setCount_; }
    int setLockCount() const noexcept { return setLockCount_; }
    const std::string& lastSetKey() const noexcept { return lastSetKey_; }

private:
    static std::uint16_t normalizeScope(std::string_view key, std::uint16_t scope) noexcept
    {
        if (key.starts_with("ui.") || key.starts_with("sampling."))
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
    std::map<Key, std::array<std::optional<float>, 64>> locks_;
    std::uint64_t rev_ = 0;
    int setCount_ = 0;
    int setLockCount_ = 0;
    std::string lastSetKey_;
};

struct TouchRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    TouchParamSource values;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<RecordedCmd> cmds;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000.0;

    TouchRig()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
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
            if (c.id == gui::cmd::kSceneFocus && shell != nullptr)
                shell->state().focusedScene = c.a;
            else if (c.id == gui::cmd::kRackSetVolume && shell != nullptr && c.a >= 0 &&
                     c.a < static_cast<int>(shell->state().racks.size()))
                shell->state().racks[static_cast<std::size_t>(c.a)].volume = std::clamp(c.b, 0, 127);
            return true;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
    }
    ~TouchRig() { shell.reset(); }
    TouchRig(const TouchRig&) = delete;
    TouchRig& operator=(const TouchRig&) = delete;

    void frame(int count = 1, double dtMs = 100.0)
    {
        for (int i = 0; i < count; ++i)
        {
            now += dtMs;
            dl.clear();
            shell->frame(dl, now);
        }
    }

    void touchEvent(float x, float y, std::int16_t phase)
    {
        hal::ControlEvent e{};
        e.kind = hal::ControlEvent::Kind::Touch;
        e.control = hal::Control::Screen;
        e.value = phase;
        e.x = static_cast<std::int16_t>(std::lround(x / gui::touch::kToCanvas));
        e.y = static_cast<std::int16_t>(std::lround(y / gui::touch::kToCanvas));
        shell->dispatch(e, now += 10.0);
    }

    void tap(float x, float y)
    {
        touchEvent(x, y, gui::touch::kDown);
        touchEvent(x, y, gui::touch::kUp);
    }

    void drag(float x0, float y0, float x1, float y1)
    {
        touchEvent(x0, y0, gui::touch::kDown);
        touchEvent(x1, y1, gui::touch::kDrag);
        touchEvent(x1, y1, gui::touch::kUp);
    }

    void setShift(bool on) { shell->state().shift = on; }

    bool hasText(std::string_view needle) const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == needle)
                return true;
        return false;
    }

    bool hasTextContaining(std::string_view needle) const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c).find(needle) != std::string_view::npos)
                return true;
        return false;
    }

    int countCmd(std::string_view id) const
    {
        int n = 0;
        for (const auto& c : cmds)
            if (std::string_view(c.id) == id)
                ++n;
        return n;
    }

    const RecordedCmd& lastCmd(std::string_view id) const
    {
        for (std::size_t i = cmds.size(); i > 0; --i)
            if (std::string_view(cmds[i - 1].id) == id)
                return cmds[i - 1];
        FAIL("command not found: " << std::string(id));
        return cmds.back();
    }
};

const gui::DrawCmd* findText(const gui::DrawList& dl, std::string_view needle)
{
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c) == needle)
            return &c;
    return nullptr;
}

std::vector<gui::RectF> fillRects(const gui::DrawList& dl)
{
    std::vector<gui::RectF> out;
    for (const auto& c : dl.commands())
        if (c.op == gui::DrawCmd::Op::Fill)
            out.push_back(c.rect);
    return out;
}

bool rectsDiffer(const std::vector<gui::RectF>& a, const std::vector<gui::RectF>& b)
{
    if (a.size() != b.size())
        return true;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (a[i].x != b[i].x || a[i].y != b[i].y || a[i].w != b[i].w || a[i].h != b[i].h)
            return true;
    return false;
}

// A tiny deterministic waveform (8 min/max bins over 8820 frames) for the editor screens.
struct DummyWave
{
    std::array<float, 8> mins{-1.0f, -0.8f, -0.6f, -0.4f, -0.6f, -0.8f, -0.4f, -0.2f};
    std::array<float, 8> maxs{1.0f, 0.8f, 0.6f, 0.4f, 0.6f, 0.8f, 0.4f, 0.2f};
    std::array<gui::WaveOverview::Level, 1> levels{};
    gui::WaveOverview overview{};
    gui::screens::SampleViews samples{};

    DummyWave()
    {
        levels[0] = {mins.data(), maxs.data(), 8, 1102.5};
        overview.levels = levels;
        overview.frames = 8820;
        samples.tracks[0].overview = &overview;
        samples.tracks[0].frames = 8820;
        samples.tracks[0].sampleRate = 44100.0;
        samples.tracks[0].name = "T1";
    }
};
} // namespace

TEST_CASE("touch gesture 1: TouchPickup1D zero-jump, precision, clamp, catch and SHIFT", "[touch][pickup1d]")
{
    using namespace gui::touch;
    TouchPickup1D p;

    // Relative clean tap far from the value position: zero jump, clean tap on release.
    auto r = p.begin(300.0f, 0.5f, 100.0f, 300.0f, false, PickupMode::Relative, false);
    CHECK(r.phase == GesturePhase::Armed);
    CHECK_FALSE(r.valueChanged);
    CHECK(r.value01 == Catch::Approx(0.5f));
    r = p.move(305.0f, false); // < 10 lpx drag threshold
    CHECK(r.phase == GesturePhase::Armed);
    CHECK_FALSE(r.valueChanged);
    CHECK(r.value01 == Catch::Approx(0.5f));
    r = p.end();
    CHECK(r.wasCleanTap);
    CHECK_FALSE(r.valueChanged);
    CHECK(r.value01 == Catch::Approx(0.5f));

    // Catch clean tap far from the value position: also zero jump.
    TouchPickup1D pc;
    r = pc.begin(300.0f, 0.5f, 100.0f, 300.0f, false, PickupMode::Catch, false);
    CHECK(r.phase == GesturePhase::Armed);
    CHECK_FALSE(r.valueChanged);
    r = pc.move(306.0f, false);
    CHECK_FALSE(r.valueChanged);
    CHECK(pc.end().wasCleanTap);

    // Relative precision: a slow 2 lpx step past the threshold is halved; SHIFT fine is 0.2x.
    r = p.begin(200.0f, 0.5f, 100.0f, 300.0f, false, PickupMode::Relative, false);
    CHECK_FALSE(r.valueChanged);
    r = p.move(209.0f, false); // still armed, last finger position advances
    CHECK(r.phase == GesturePhase::Armed);
    r = p.move(211.0f, false); // 11 lpx from start, 2 lpx step -> 0.5 * (2/200)
    CHECK(r.phase == GesturePhase::Dragging);
    CHECK(r.value01 == Catch::Approx(0.505f).margin(0.0001f));
    r = p.move(300.0f, false); // +89/200
    CHECK(r.value01 == Catch::Approx(0.95f).margin(0.0001f));
    r = p.move(280.0f, true); // SHIFT fine: -20/200 * 0.2
    CHECK(r.phase == GesturePhase::Dragging);
    CHECK(r.value01 == Catch::Approx(0.93f).margin(0.0001f));

    // Relative clamp at both ends.
    r = p.move(1200.0f, false);
    CHECK(r.value01 == Catch::Approx(1.0f));
    r = p.move(-500.0f, false);
    CHECK(r.value01 == Catch::Approx(0.0f));

    // Cancel returns to Idle and ignores further moves.
    p.cancel();
    CHECK(p.phase() == GesturePhase::Idle);
    CHECK_FALSE(p.active());
    r = p.move(250.0f, false);
    CHECK(r.phase == GesturePhase::Idle);
    CHECK_FALSE(r.valueChanged);

    // Catch, non-inverted: approaching from below reports +1, crossing catches.
    TouchPickup1D caught;
    r = caught.begin(140.0f, 0.5f, 100.0f, 300.0f, false, PickupMode::Catch, false); // finger at 0.2
    CHECK(r.phase == GesturePhase::Armed);
    r = caught.move(180.0f, false); // finger at 0.4, still short of 0.5
    CHECK(r.phase == GesturePhase::Catching);
    CHECK_FALSE(r.valueChanged);
    CHECK_FALSE(r.justCaught);
    CHECK(r.value01 == Catch::Approx(0.5f));
    CHECK(caught.catchDirection() == 1);
    r = caught.move(230.0f, false); // finger at 0.65: crossed 0.5
    CHECK(r.phase == GesturePhase::Dragging);
    CHECK(r.justCaught);
    CHECK(r.valueChanged);
    CHECK(r.value01 == Catch::Approx(0.65f));
    CHECK(caught.catchDirection() == 0); // no longer catching

    // Catch, non-inverted from above: reports -1 while moving away.
    TouchPickup1D above;
    above.begin(260.0f, 0.5f, 100.0f, 300.0f, false, PickupMode::Catch, false); // finger at 0.8
    r = above.move(272.0f, false);                                              // finger at 0.86
    CHECK(r.phase == GesturePhase::Catching);
    CHECK(above.catchDirection() == -1);

    // Catch, inverted track: finger positions flip, direction follows value space.
    TouchPickup1D inv;
    inv.begin(240.0f, 0.5f, 100.0f, 300.0f, true, PickupMode::Catch, false); // finger value 0.3
    r = inv.move(220.0f, false);                                             // finger value 0.4
    CHECK(r.phase == GesturePhase::Catching);
    CHECK(inv.catchDirection() == 1);
    r = inv.move(160.0f, false); // finger value 0.7: crossed
    CHECK(r.justCaught);
    CHECK(r.value01 == Catch::Approx(0.7f));
    TouchPickup1D invAbove;
    invAbove.begin(160.0f, 0.5f, 100.0f, 300.0f, true, PickupMode::Catch, false); // finger value 0.7
    r = invAbove.move(148.0f, false);                                             // finger value 0.76
    CHECK(r.phase == GesturePhase::Catching);
    CHECK(invAbove.catchDirection() == -1);

    // SHIFT direct at begin, and SHIFT arriving during an armed move.
    TouchPickup1D direct;
    r = direct.begin(300.0f, 0.5f, 100.0f, 300.0f, false, PickupMode::Relative, true);
    CHECK(r.phase == GesturePhase::DirectSet);
    CHECK(r.valueChanged);
    CHECK(r.value01 == Catch::Approx(1.0f));
    r = direct.move(200.0f, true);
    CHECK(r.value01 == Catch::Approx(0.5f));

    TouchPickup1D shiftLate;
    shiftLate.begin(200.0f, 0.5f, 100.0f, 300.0f, false, PickupMode::Catch, false);
    r = shiftLate.move(250.0f, true); // past threshold with SHIFT: direct set, no catch needed
    CHECK(r.phase == GesturePhase::DirectSet);
    CHECK(r.value01 == Catch::Approx(0.75f));
}

TEST_CASE("touch gesture 2: TouchPickup2D zero-jump, invertY, catch axes and SHIFT", "[touch][pickup2d]")
{
    using namespace gui::touch;
    const gui::RectF rect{100.0f, 100.0f, 200.0f, 200.0f};
    TouchPickup2D p;

    // Relative clean tap far away: zero jump.
    auto r = p.begin(100.0f, 100.0f, 0.5f, 0.5f, rect, true, PickupMode::Relative, false);
    CHECK(r.phase == GesturePhase::Armed);
    CHECK_FALSE(r.valueChanged);
    CHECK(r.x01 == Catch::Approx(0.5f));
    CHECK(r.y01 == Catch::Approx(0.5f));
    r = p.move(104.0f, 103.0f, false); // 5 lpx hypot < threshold
    CHECK(r.phase == GesturePhase::Armed);
    CHECK_FALSE(r.valueChanged);
    r = p.end();
    CHECK(r.wasCleanTap);
    CHECK(r.x01 == Catch::Approx(0.5f));
    CHECK(r.y01 == Catch::Approx(0.5f));

    // Relative with invertY: up on screen raises Y, down lowers it.
    r = p.begin(200.0f, 200.0f, 0.5f, 0.5f, rect, true, PickupMode::Relative, false);
    r = p.move(210.0f, 190.0f, false); // dx +10, dy -10
    CHECK(r.phase == GesturePhase::Dragging);
    CHECK(r.x01 == Catch::Approx(0.55f));
    CHECK(r.y01 == Catch::Approx(0.55f));
    r = p.move(200.0f, 210.0f, false); // dx -10, dy +20
    CHECK(r.x01 == Catch::Approx(0.5f));
    CHECK(r.y01 == Catch::Approx(0.45f));

    // Relative without invertY: down on screen raises Y.
    TouchPickup2D plain;
    plain.begin(200.0f, 200.0f, 0.5f, 0.5f, rect, false, PickupMode::Relative, false);
    r = plain.move(210.0f, 220.0f, false);
    CHECK(r.x01 == Catch::Approx(0.55f));
    CHECK(r.y01 == Catch::Approx(0.6f));

    // Catch needs both axes: crossing X and Y together catches at the finger position.
    TouchPickup2D both;
    both.begin(100.0f, 100.0f, 0.5f, 0.5f, rect, true, PickupMode::Catch, false); // finger (0, 1)
    r = both.move(210.0f, 220.0f, false); // finger (0.55, 0.4): both crossed 0.5
    CHECK(r.phase == GesturePhase::Dragging);
    CHECK(r.justCaught);
    CHECK(r.x01 == Catch::Approx(0.55f));
    CHECK(r.y01 == Catch::Approx(0.4f));

    // One axis crossed, the other still away: catching, with per-axis directions.
    TouchPickup2D oneAxis;
    oneAxis.begin(280.0f, 280.0f, 0.5f, 0.5f, rect, true, PickupMode::Catch, false); // finger (0.9, 0.1)
    r = oneAxis.move(180.0f, 260.0f, false); // finger (0.4, 0.2): X crossed, Y short
    CHECK(r.phase == GesturePhase::Catching);
    CHECK_FALSE(r.valueChanged);
    CHECK(r.x01 == Catch::Approx(0.5f));
    CHECK(r.y01 == Catch::Approx(0.5f));
    CHECK(oneAxis.catchDirX() == 1);
    CHECK(oneAxis.catchDirY() == 1);
    r = oneAxis.move(200.0f, 200.0f, false); // finger (0.5, 0.5): Y crosses now
    CHECK(r.justCaught);
    CHECK(r.x01 == Catch::Approx(0.5f));
    CHECK(r.y01 == Catch::Approx(0.5f));

    // SHIFT direct at begin.
    TouchPickup2D direct;
    r = direct.begin(300.0f, 100.0f, 0.5f, 0.5f, rect, true, PickupMode::Relative, true);
    CHECK(r.phase == GesturePhase::DirectSet);
    CHECK(r.valueChanged);
    CHECK(r.x01 == Catch::Approx(1.0f));
    CHECK(r.y01 == Catch::Approx(1.0f));
    r = direct.move(100.0f, 300.0f, false);
    CHECK(r.x01 == Catch::Approx(0.0f));
    CHECK(r.y01 == Catch::Approx(0.0f));

    // Cancel idles the gesture.
    direct.cancel();
    CHECK_FALSE(direct.active());
    r = direct.move(200.0f, 200.0f, false);
    CHECK(r.phase == GesturePhase::Idle);
    CHECK_FALSE(r.valueChanged);
}

TEST_CASE("touch gesture 3: TouchScroll clean tap, signed rows and SHIFT 4x", "[touch][scroll]")
{
    using namespace gui::touch;
    TouchScroll s;

    // 11.5 lpx drift stays a clean tap.
    s.begin(100.0f, 40.0f);
    auto r = s.move(111.5f, false);
    CHECK_FALSE(r.dragging);
    CHECK(r.deltaRows == 0);
    CHECK(s.active());
    CHECK_FALSE(s.isDragging());
    r = s.end();
    CHECK(r.wasCleanTap);
    CHECK_FALSE(s.active());

    // Upward drag over one row height: positive signed rows; downward: negative.
    s.begin(200.0f, 40.0f);
    r = s.move(120.0f, false); // 80 lpx up -> +2 rows
    CHECK(r.dragging);
    CHECK(r.deltaRows == 2);
    r = s.move(160.0f, false); // 40 lpx down -> -1 row
    CHECK(r.deltaRows == -1);
    r = s.end();
    CHECK_FALSE(r.wasCleanTap); // a drag cancels the tap

    // Past the 12 lpx scroll threshold but under one row: dragging with zero rows yet.
    s.begin(200.0f, 40.0f);
    r = s.move(185.0f, false);
    CHECK(r.dragging);
    CHECK(r.deltaRows == 0);

    // SHIFT multiplies the accumulated distance by 4.
    TouchScroll fast;
    fast.begin(200.0f, 40.0f);
    r = fast.move(180.0f, true); // 20 lpx * 4 = 80 -> +2 rows (without SHIFT: 0 rows)
    CHECK(r.dragging);
    CHECK(r.deltaRows == 2);
    TouchScroll slow;
    slow.begin(200.0f, 40.0f);
    r = slow.move(180.0f, false);
    CHECK(r.deltaRows == 0);

    // Cancel drops the gesture entirely.
    fast.cancel();
    CHECK_FALSE(fast.active());
    CHECK_FALSE(fast.isDragging());
    r = fast.move(100.0f, false);
    CHECK_FALSE(r.dragging);
    CHECK(fast.end().wasCleanTap == false);
}

TEST_CASE("touch gesture 4: TouchReorder invalid, tap, drag commit, return and clamp", "[touch][reorder]")
{
    using namespace gui::touch;
    TouchReorder ro;

    // Invalid begins never activate.
    ro.begin(100.0f, -1, 50.0f, 5);
    auto r = ro.move(200.0f);
    CHECK_FALSE(r.dragging);
    CHECK(r.sourceSlot == -1);
    CHECK(r.targetSlot == -1);
    auto e = ro.end();
    CHECK_FALSE(e.committed);
    CHECK_FALSE(e.wasCleanTap);
    ro.begin(100.0f, 5, 50.0f, 5); // index == count
    CHECK(ro.move(200.0f).sourceSlot == -1);
    ro.begin(100.0f, 0, 50.0f, 0); // zero slots
    CHECK(ro.move(200.0f).targetSlot == -1);

    // 11.5 lpx drift: clean tap on the source slot.
    ro.begin(100.0f, 2, 50.0f, 5);
    r = ro.move(111.5f);
    CHECK_FALSE(r.dragging);
    CHECK(r.sourceSlot == 2);
    CHECK(r.targetSlot == 2);
    e = ro.end();
    CHECK(e.wasCleanTap);
    CHECK_FALSE(e.committed);
    CHECK(e.sourceSlot == 2);
    CHECK(e.targetSlot == 2);

    // Drag one pitch right and commit.
    ro.begin(100.0f, 2, 50.0f, 5);
    r = ro.move(160.0f); // dx 60 -> one slot
    CHECK(r.dragging);
    CHECK(r.targetSlot == 3);
    CHECK_FALSE(r.committed); // commits only on end
    e = ro.end();
    CHECK(e.committed);
    CHECK(e.sourceSlot == 2);
    CHECK(e.targetSlot == 3);
    CHECK_FALSE(e.wasCleanTap);

    // Drag out and back to the source: no commit.
    ro.begin(100.0f, 2, 50.0f, 5);
    r = ro.move(170.0f);
    CHECK(r.targetSlot == 3);
    r = ro.move(110.0f); // dx 10 -> rounds back to the source
    CHECK(r.dragging);
    CHECK(r.targetSlot == 2);
    e = ro.end();
    CHECK_FALSE(e.committed);
    CHECK_FALSE(e.wasCleanTap);

    // Clamp to [0, slotCount-1] at both ends.
    ro.begin(100.0f, 2, 50.0f, 5);
    r = ro.move(100.0f + 5000.0f);
    CHECK(r.targetSlot == 4);
    r = ro.move(100.0f - 5000.0f);
    CHECK(r.targetSlot == 0);
    ro.cancel();
    CHECK_FALSE(ro.isDragging());
    r = ro.move(300.0f);
    CHECK(r.sourceSlot == -1);
    CHECK_FALSE(ro.end().committed);
}

TEST_CASE("touch gesture 5: buildTouchOverlay pill, clamp, ghost, arrow, crosshair, truncation", "[touch][overlay]")
{
    using namespace gui::touch;
    const auto& pal = gui::theme::palette();
    const gui::TextMeasure measure = &monospaceMeasure;

    auto pillOf = [&pal](const gui::DrawList& dl) -> const gui::DrawCmd*
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Fill && c.argb == pal.surface3)
                return &c;
        return nullptr;
    };

    // Inactive state draws nothing.
    {
        gui::DrawList dl;
        TouchOverlayState st{};
        st.active = false;
        st.setText("LBL", "123");
        buildTouchOverlay(dl, pal, st, measure);
        CHECK(dl.commands().empty());
    }

    // Active two-line pill sits 44 lpx above the finger (centre to centre).
    {
        gui::DrawList dl;
        TouchOverlayState st{};
        st.active = true;
        st.fingerX = 640.0f;
        st.fingerY = 400.0f;
        st.phase = GesturePhase::Dragging;
        st.setText("LBL", "123");
        buildTouchOverlay(dl, pal, st, measure);
        const auto* pill = pillOf(dl);
        REQUIRE(pill != nullptr);
        CHECK(pill->rect.y + pill->rect.h * 0.5f == Catch::Approx(400.0f - 44.0f));
        CHECK(pill->rect.h == Catch::Approx(44.0f)); // two lines
        CHECK(findText(dl, "LBL") != nullptr);
        CHECK(findText(dl, "123") != nullptr);
    }

    // Top edge: the pill flips below the finger instead of leaving the canvas.
    {
        gui::DrawList dl;
        TouchOverlayState st{};
        st.active = true;
        st.fingerX = 640.0f;
        st.fingerY = 20.0f;
        st.phase = GesturePhase::Dragging;
        st.setText("LBL", "123");
        buildTouchOverlay(dl, pal, st, measure);
        const auto* pill = pillOf(dl);
        REQUIRE(pill != nullptr);
        CHECK(pill->rect.y == Catch::Approx(42.0f)); // 20 + 44 - 22
        CHECK(pill->rect.y >= 4.0f);
    }

    // Left and right edges clamp the whole pill inside 1280x768.
    {
        gui::DrawList dl;
        TouchOverlayState st{};
        st.active = true;
        st.fingerX = 8.0f;
        st.fingerY = 400.0f;
        st.phase = GesturePhase::Dragging;
        st.setText("LBL", "123");
        buildTouchOverlay(dl, pal, st, measure);
        const auto* pill = pillOf(dl);
        REQUIRE(pill != nullptr);
        CHECK(pill->rect.x == Catch::Approx(0.0f));

        gui::DrawList dl2;
        st.fingerX = 1272.0f;
        buildTouchOverlay(dl2, pal, st, measure);
        const auto* pill2 = pillOf(dl2);
        REQUIRE(pill2 != nullptr);
        CHECK(pill2->rect.right() == Catch::Approx(1280.0f));
        CHECK(pill2->rect.x + pill2->rect.w <= 1280.0f);
    }

    // Catching ghost bar: vertical target -> horizontal bar at the ghost position.
    {
        gui::DrawList dl;
        TouchOverlayState st{};
        st.active = true;
        st.fingerX = 120.0f;
        st.fingerY = 200.0f;
        st.phase = GesturePhase::Catching;
        st.ghostValue01 = 0.25f;
        st.catchDir = 1;
        st.targetRect = {100.0f, 100.0f, 40.0f, 200.0f};
        st.setText("VEL", "42");
        buildTouchOverlay(dl, pal, st, measure);
        bool ghost = false;
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Fill && c.rect.h == Catch::Approx(3.0f) && c.rect.w == Catch::Approx(40.0f) &&
                c.rect.y == Catch::Approx(248.5f))
                ghost = true;
        CHECK(ghost);
        CHECK(findText(dl, "\xE2\x96\xB2") != nullptr); // up arrow for catchDir +1
    }

    // Catching ghost bar: horizontal target -> vertical bar; down arrow for catchDir -1.
    {
        gui::DrawList dl;
        TouchOverlayState st{};
        st.active = true;
        st.fingerX = 200.0f;
        st.fingerY = 120.0f;
        st.phase = GesturePhase::Catching;
        st.ghostValue01 = 0.25f;
        st.catchDir = -1;
        st.targetRect = {100.0f, 100.0f, 200.0f, 40.0f};
        st.setText("VEL", "42");
        buildTouchOverlay(dl, pal, st, measure);
        bool ghost = false;
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Fill && c.rect.w == Catch::Approx(3.0f) && c.rect.h == Catch::Approx(40.0f) &&
                c.rect.x == Catch::Approx(148.5f))
                ghost = true;
        CHECK(ghost);
        CHECK(findText(dl, "\xE2\x96\xBC") != nullptr); // down arrow for catchDir -1
    }

    // Crosshair: exactly two 1 lpx guide lines spanning the target rect.
    {
        gui::DrawList dl;
        TouchOverlayState st{};
        st.active = true;
        st.fingerX = 150.0f;
        st.fingerY = 180.0f;
        st.phase = GesturePhase::Dragging;
        st.showCrosshair = true;
        st.targetRect = {100.0f, 100.0f, 200.0f, 200.0f};
        st.setText("VEL", "42");
        buildTouchOverlay(dl, pal, st, measure);
        int guides = 0;
        for (const auto& c : dl.commands())
        {
            if (c.op != gui::DrawCmd::Op::Fill)
                continue;
            if ((c.rect.h == Catch::Approx(1.0f) && c.rect.w == Catch::Approx(200.0f)) ||
                (c.rect.w == Catch::Approx(1.0f) && c.rect.h == Catch::Approx(200.0f)))
                ++guides;
        }
        CHECK(guides == 2);
    }

    // setText truncates both buffers to 31 chars (32-byte buffers).
    {
        TouchOverlayState st{};
        st.setText(std::string(40, 'A'), std::string(40, 'B'));
        CHECK(std::string_view(st.label).size() == 31u);
        CHECK(std::string_view(st.valueText).size() == 31u);
        CHECK(std::string_view(st.label) == std::string_view("AAAAAAAAAAAAAAAAAAAAAAAAAAAAAAA"));
        CHECK(std::string_view(st.valueText) == std::string_view("BBBBBBBBBBBBBBBBBBBBBBBBBBBBBBB"));
    }
}

TEST_CASE("touch gesture 6: MixerScreen zero-jump taps, no double-tap reset, relative/catch/SHIFT drags",
          "[touch][mixer]")
{
    TouchRig rig;
    REQUIRE(rig.shell->open("mixer"));
    rig.frame(2);

    const auto chanMeter = [](int ch)
    { return gui::ChannelStrip::d2MeterRect(gui::ChannelStrip::d2Rect(ch, 180.0f, 468.0f)); };
    const auto busMeter = [](int bus)
    { return gui::Meter::busStripMeterRect(gui::ChannelStrip::d2BusRect(bus, 180.0f, 468.0f)); };

    // Rack strip (layer 0): clean tap and double tap leave the volume untouched.
    {
        const auto mr = chanMeter(1);
        const float cx = mr.x + mr.w * 0.5f;
        const float cy = mr.y + mr.h * 0.5f;
        rig.shell->state().racks[0].volume = 100;
        rig.cmds.clear();
        rig.tap(cx, cy);
        rig.tap(cx, cy); // double tap: no reset either
        rig.frame();
        CHECK(rig.shell->state().racks[0].volume == 100);
        CHECK(rig.countCmd(gui::cmd::kRackSetVolume) == 0);
    }

    // Track strip (layer 1): clean tap writes nothing.
    rig.shell->state().mixerLayer = 1;
    rig.frame();
    {
        const auto mr = chanMeter(1);
        const float cx = mr.x + mr.w * 0.5f;
        const float cy = mr.y + mr.h * 0.5f;
        const auto scope = rig.shell->state().trackScope(1);
        rig.values.set("track.volume", scope, 90.0f);
        rig.values.resetCounters();
        rig.tap(cx, cy);
        rig.frame();
        CHECK(rig.values.get("track.volume", scope) == Catch::Approx(90.0f));
        CHECK(rig.values.setCount() == 0);
    }

    // Send A / Send B / Master bus taps: clean taps write nothing.
    rig.shell->state().mixerLayer = 0;
    rig.frame();
    const std::array<std::string_view, 3> busKeys = {"project.sendVolume", "project.sendBVolume",
                                                     "project.masterVolume"};
    for (int b = 0; b < 3; ++b)
    {
        CAPTURE(b);
        const auto mr = busMeter(b);
        const float cx = mr.x + mr.w * 0.5f;
        const float cy = mr.y + mr.h * 0.5f;
        rig.values.set(busKeys[static_cast<std::size_t>(b)], 0, 80.0f);
        rig.values.resetCounters();
        rig.tap(cx, cy);
        rig.frame();
        CHECK(rig.values.get(busKeys[static_cast<std::size_t>(b)], 0) == Catch::Approx(80.0f));
        CHECK(rig.values.setCount() == 0);
    }

    // Relative drag upward raises the rack volume from its own position (never jumps).
    rig.values.set("touch.pickupMode", 0, 0.0f);
    {
        const auto mr = chanMeter(1);
        const float cx = mr.x + mr.w * 0.5f;
        const float mid = mr.y + mr.h * 0.5f;
        rig.shell->state().racks[0].volume = 100;
        rig.cmds.clear();
        rig.drag(cx, mid, cx, mid - 100.0f);
        rig.frame();
        CHECK(rig.countCmd(gui::cmd::kRackSetVolume) >= 1);
        CHECK(rig.shell->state().racks[0].volume > 100);
        CHECK(rig.shell->state().racks[0].volume <= 127);
    }

    // Catch drag from far below the fader position: no write while catching (warn pill
    // border), then the crossing catches and the volume follows.
    rig.values.set("touch.pickupMode", 0, 1.0f);
    {
        const auto mr = chanMeter(1);
        const float cx = mr.x + mr.w * 0.5f;
        rig.shell->state().racks[0].volume = 100;
        rig.cmds.clear();
        rig.touchEvent(cx, mr.bottom() - 44.0f, gui::touch::kDown);
        rig.touchEvent(cx, mr.bottom() - 64.0f, gui::touch::kDrag); // still catching
        rig.frame();
        CHECK(rig.shell->state().racks[0].volume == 100);
        CHECK(rig.countCmd(gui::cmd::kRackSetVolume) == 0);
        bool warnPill = false;
        for (const auto& c : rig.dl.commands())
            if (c.op == gui::DrawCmd::Op::Stroke && c.argb == gui::theme::palette().warn &&
                c.strokeWidth == Catch::Approx(1.5f))
                warnPill = true;
        CHECK(warnPill);
        rig.touchEvent(cx, mr.y + 8.0f, gui::touch::kDrag); // crosses the fader position
        rig.touchEvent(cx, mr.y + 8.0f, gui::touch::kUp);
        rig.frame();
        CHECK(rig.countCmd(gui::cmd::kRackSetVolume) >= 1);
        CHECK(rig.shell->state().racks[0].volume > 100);
    }

    // SHIFT direct: touching near the top sets the volume from the finger immediately.
    rig.values.set("touch.pickupMode", 0, 0.0f);
    {
        const auto mr = chanMeter(1);
        const float cx = mr.x + mr.w * 0.5f;
        rig.shell->state().racks[0].volume = 100;
        rig.cmds.clear();
        rig.setShift(true);
        rig.touchEvent(cx, mr.y + 6.0f, gui::touch::kDown);
        CHECK(rig.countCmd(gui::cmd::kRackSetVolume) >= 1);
        CHECK(rig.shell->state().racks[0].volume > 100);
        rig.touchEvent(cx, mr.y + 6.0f, gui::touch::kUp);
        rig.setShift(false);
        rig.frame();
    }
}

TEST_CASE("touch gesture 7: utility.pads TOUCH PICKUP defaults RELATIVE and switches to CATCH", "[touch][utility]")
{
    TouchRig rig;
    REQUIRE(rig.shell->open("utility.pads"));
    rig.frame(2);
    CHECK(rig.hasText("TOUCH PICKUP"));
    CHECK(rig.values.get("touch.pickupMode", 0) == Catch::Approx(0.0f));
    CHECK(rig.shell->touchPickupMode() == gui::touch::PickupMode::Relative);

    // Focus the row (row 8, y centre 550) so its value text is drawn.
    rig.tap(500.0f, 550.0f);
    rig.frame();
    CHECK(rig.hasText("RELATIVE"));

    // Horizontal drag on its value cell switches RELATIVE -> CATCH.
    rig.drag(820.0f, 550.0f, 1120.0f, 550.0f);
    rig.frame();
    CHECK(rig.values.get("touch.pickupMode", 0) == Catch::Approx(1.0f));
    CHECK(rig.shell->touchPickupMode() == gui::touch::PickupMode::Catch);
    CHECK(rig.hasText("CATCH"));
}

TEST_CASE("touch gesture 8: LfoScreen graph zero-jump/relative/catch/SHIFT and depth bars incl. double-tap reset",
          "[touch][lfo]")
{
    TouchRig rig;
    rig.shell->selectTrack(1);
    const std::array<gui::screens::LfoTarget, 5> targets{{
        {"NONE", -1, {}, {}, 0, 0},
        {"PITCH", 7, "PLAYBACK", "playback.pitch", 0, 0},
        {"SEND B", 30, "MIXER", "send.amountB", 0, 0},
        {"FX3: FILTER CUTOFF", 90, "FX3", "fx3.p1", 2, 0},
        {"INST: Gain", -1, "INST", "clap.inst:1", 0, 1},
    }};
    gui::screens::LfoTargetsView tv{};
    tv.targets = targets;
    tv.current = 1;
    tv.name = "PITCH";
    tv.none = false;
    tv.slots[0] = {"playback.pitch", "PITCH", 63, 1, true, false, false};
    tv.slots[1] = {"send.amountB", "SEND B", -50, 2, true, false, false};
    tv.slots[2] = {"fx2.p1", "FX2 P1", 25, 0, true, true, false};
    tv.slots[3] = {"fx3.p1", "FX3 P1", 10, 0, true, false, false};
    rig.views["lfo.targets"] = &tv;

    const auto scope = rig.shell->state().trackScope();
    auto resetGraph = [&]()
    {
        rig.values.set("lfo.speed", scope, 63.5f);
        rig.values.set("lfo.depth", scope, 64.0f);
        rig.values.set("lfo.sync", scope, 0.0f);
        rig.values.resetCounters();
    };
    resetGraph();
    REQUIRE(rig.shell->open("track.lfo"));
    rig.frame(2);
    rig.values.set("touch.pickupMode", 0, 0.0f); // RELATIVE

    // Graph rect is {280,188,432,344}; centre maps to (0.5, 0.5) = speed 63.5 / depth 64.
    // Zero-jump tap at a far corner writes nothing.
    resetGraph();
    rig.tap(320.0f, 220.0f);
    rig.frame();
    CHECK(rig.values.setCount() == 0);
    CHECK(rig.values.get("lfo.speed", scope) == Catch::Approx(63.5f));
    CHECK(rig.values.get("lfo.depth", scope) == Catch::Approx(64.0f));

    // Relative drag from the centre moves both values by the finger delta.
    resetGraph();
    rig.drag(496.0f, 360.0f, 546.0f, 310.0f);
    rig.frame();
    CHECK(rig.values.get("lfo.speed", scope) > 63.5f);
    CHECK(rig.values.get("lfo.depth", scope) > 63.5f);

    // Catch: approaching from a corner writes nothing until the finger crosses the value.
    resetGraph();
    rig.values.set("touch.pickupMode", 0, 1.0f);
    rig.values.resetCounters();
    rig.touchEvent(300.0f, 200.0f, gui::touch::kDown);
    rig.touchEvent(400.0f, 300.0f, gui::touch::kDrag); // still catching
    CHECK(rig.values.setCount() == 0);
    rig.touchEvent(496.0f, 360.0f, gui::touch::kDrag); // crossed both axes
    CHECK(rig.values.setCount() > 0);
    rig.touchEvent(496.0f, 360.0f, gui::touch::kUp);
    rig.frame();
    CHECK(rig.values.get("lfo.speed", scope) == Catch::Approx(63.5f).margin(0.2f));

    // SHIFT direct on the graph sets from the finger position on touch-down.
    resetGraph();
    rig.values.set("touch.pickupMode", 0, 0.0f);
    rig.values.resetCounters();
    rig.setShift(true);
    rig.touchEvent(600.0f, 250.0f, gui::touch::kDown);
    CHECK(rig.values.get("lfo.speed", scope) == Catch::Approx(94.1f).margin(0.2f));
    CHECK(rig.values.get("lfo.depth", scope) == Catch::Approx(104.0f).margin(0.2f));
    rig.touchEvent(600.0f, 250.0f, gui::touch::kUp);
    rig.setShift(false);
    rig.frame();

    // Four bipolar depth bars {724, 292+104*slot, 376, 44}: drag raises the depth,
    // a clean tap writes nothing, a second quick tap resets that slot to 0.
    for (int slot = 0; slot < 4; ++slot)
    {
        CAPTURE(slot);
        const float barY = 292.0f + 104.0f * static_cast<float>(slot) + 22.0f;
        const int initial = tv.slots[static_cast<std::size_t>(slot)].depth;

        rig.cmds.clear();
        rig.drag(912.0f, barY, 1012.0f, barY);
        rig.frame();
        REQUIRE(rig.countCmd(gui::cmd::kLfoSetTargetDepth) >= 1);
        CHECK(rig.lastCmd(gui::cmd::kLfoSetTargetDepth).b == slot);
        CHECK(rig.lastCmd(gui::cmd::kLfoSetTargetDepth).c > initial);

        rig.cmds.clear();
        rig.tap(734.0f, barY); // clean tap: zero jump, no depth write
        CHECK(rig.countCmd(gui::cmd::kLfoSetTargetDepth) == 0);
        rig.tap(734.0f, barY); // double tap: reset to 0
        REQUIRE(rig.countCmd(gui::cmd::kLfoSetTargetDepth) == 1);
        CHECK(rig.lastCmd(gui::cmd::kLfoSetTargetDepth).b == slot);
        CHECK(rig.lastCmd(gui::cmd::kLfoSetTargetDepth).c == 0);
        rig.frame();
    }
}

TEST_CASE("touch gesture 9: AmpEnvelopeScreen handle A modes and handle R past-end INF", "[touch][ampenv]")
{
    TouchRig rig;
    const auto scope = rig.shell->state().trackScope();
    auto resetEnv = [&]()
    {
        rig.values.set("env.attack", scope, 32.0f);
        rig.values.set("env.hold", scope, 20.0f);
        rig.values.set("env.release", scope, 30.0f);
        rig.values.set("env.velocity", scope, 64.0f);
        rig.values.set("env.attackCurve", scope, 0.0f);
        rig.values.set("env.releaseCurve", scope, 0.0f);
        rig.values.set("env.sync", 0, 0.0f);
        rig.values.set("ui.envAutoZoom", 0, 0.0f);
        rig.values.resetCounters();
    };
    resetEnv();
    REQUIRE(rig.shell->open("track.ampEnvelope"));
    rig.frame(2);

    const gui::RectF graph{280.0f, 188.0f, 896.0f, 464.0f};
    const auto plot = gui::EnvelopeEditor::plotOf(graph);
    auto ampModel = [&]()
    {
        gui::EnvelopeModel m;
        const bool sync = rig.values.get("env.sync", 0) >= 0.5f;
        const auto ia = ampenv::clampIndex(ampenv::EnvStage::Attack, rig.values.get("env.attack", scope));
        const auto ih = ampenv::clampIndex(ampenv::EnvStage::Hold, rig.values.get("env.hold", scope));
        const auto ir = ampenv::clampIndex(ampenv::EnvStage::Release, rig.values.get("env.release", scope));
        m.sync = sync;
        m.attackS = ampenv::envSeconds(ampenv::EnvStage::Attack, ia, sync, 120.0);
        m.holdInf = ampenv::isInfinite(ampenv::EnvStage::Hold, ih);
        m.releaseInf = ampenv::isInfinite(ampenv::EnvStage::Release, ir);
        m.holdS = m.holdInf ? 0.0f : ampenv::envSeconds(ampenv::EnvStage::Hold, ih, sync, 120.0);
        m.releaseS = m.releaseInf ? 0.0f : ampenv::envSeconds(ampenv::EnvStage::Release, ir, sync, 120.0);
        m.velocity = static_cast<int>(std::lround(rig.values.get("env.velocity", scope)));
        m.windowS = gui::EnvelopeEditor::fitWindow(m);
        return m;
    };
    auto handleCentre = [&](int handle)
    {
        const auto r = gui::EnvelopeEditor::handleRect(ampModel(), handle, graph);
        return std::pair<float, float>{r.x + r.w * 0.5f, r.y + r.h * 0.5f};
    };

    // Zero-jump tap on handle A: no writes at all.
    resetEnv();
    {
        const auto [hx, hy] = handleCentre(0);
        rig.tap(hx, hy);
        rig.frame();
        CHECK(rig.values.setCount() == 0);
        CHECK(rig.values.get("env.attack", scope) == Catch::Approx(32.0f));
        CHECK(rig.values.get("env.velocity", scope) == Catch::Approx(64.0f));
    }

    // Relative drag right/up on A: attack time and velocity both rise.
    resetEnv();
    {
        const auto [hx, hy] = handleCentre(0);
        rig.drag(hx, hy, hx + 80.0f, hy - 40.0f);
        rig.frame();
        CHECK(rig.values.setCount() > 0);
        CHECK(rig.values.get("env.attack", scope) > 32.0f);
        CHECK(rig.values.get("env.velocity", scope) > 64.0f);
    }

    // Reopen screen so window_ refits immediately to the reset envelope.
    auto reopenEnv = [&]()
    {
        rig.shell->home();
        rig.frame();
        resetEnv();
        REQUIRE(rig.shell->open("track.ampEnvelope"));
        rig.frame(2);
        rig.values.resetCounters();
    };

    // Catch on A: dragging away from the handle writes nothing until the crossing.
    rig.values.set("touch.pickupMode", 0, 1.0f);
    reopenEnv();
    {
        const auto [hx, hy] = handleCentre(0);
        rig.touchEvent(hx - 12.0f, hy, gui::touch::kDown);
        rig.touchEvent(hx - 36.0f, hy, gui::touch::kDrag); // away: still catching
        CHECK(rig.values.setCount() == 0);
        rig.touchEvent(hx + 30.0f, hy, gui::touch::kDrag); // crossed the handle position
        CHECK(rig.values.setCount() > 0);
        rig.touchEvent(hx + 30.0f, hy, gui::touch::kUp);
        rig.frame();
    }

    // SHIFT direct on A writes on touch-down.
    rig.values.set("touch.pickupMode", 0, 0.0f);
    reopenEnv();
    {
        const auto [hx, hy] = handleCentre(0);
        rig.setShift(true);
        rig.touchEvent(hx + 10.0f, hy, gui::touch::kDown);
        CHECK(rig.values.setCount() > 0);
        rig.touchEvent(hx + 10.0f, hy, gui::touch::kUp);
        rig.setShift(false);
        rig.frame();
    }

    // Handle R dragged past the plot's right edge: release becomes kInfinityIndex.
    reopenEnv();
    {
        const auto [hx, hy] = handleCentre(3);
        rig.drag(hx, hy, plot.right() + 120.0f, hy);
        rig.frame();
        CHECK(rig.values.get("env.release", scope) == Catch::Approx(static_cast<float>(ampenv::kInfinityIndex)));
    }
}

TEST_CASE("touch gesture 10: XyFxScreen Direct vs HOLD pickup and SHIFT direct", "[touch][xyfx]")
{
    TouchRig rig;
    viewmodel::XyFxView xv{};
    xv.effect = 0;
    xv.effectName = "LOW PASS";
    xv.x = 0.25f;
    xv.y = 0.75f;
    xv.hold = false;
    xv.latch = false;
    xv.targetRack = -1;
    rig.views["xyfx"] = &xv;
    REQUIRE(rig.shell->open("xyfx"));
    rig.frame(2);
    rig.values.set("touch.pickupMode", 0, 0.0f); // RELATIVE

    // Pad rect is {32,160,560,464}. Without HOLD the pad is direct: touch-down jumps.
    xv.hold = false;
    xv.latch = false;
    rig.cmds.clear();
    rig.touchEvent(200.0f, 300.0f, gui::touch::kDown);
    REQUIRE(rig.countCmd("xyfx.x") == 1);
    CHECK(rig.lastCmd("xyfx.x").a == 30); // (200-32)/560 = 0.30
    CHECK(rig.lastCmd("xyfx.y").a == 70); // 1 - (300-160)/464 = 0.698
    CHECK(rig.countCmd("xyfx.touch") == 1);
    rig.touchEvent(200.0f, 300.0f, gui::touch::kUp);
    rig.frame();

    // HOLD mode: touch-down does not jump; a drag moves relative to the pad value.
    xv.hold = true;
    rig.cmds.clear();
    rig.touchEvent(200.0f, 300.0f, gui::touch::kDown);
    CHECK(rig.countCmd("xyfx.x") == 0);
    rig.touchEvent(256.0f, 300.0f, gui::touch::kDrag); // +56 px -> 0.25 + 56/560 = 0.35
    REQUIRE(rig.countCmd("xyfx.x") == 1);
    CHECK(rig.lastCmd("xyfx.x").a == 35); // relative, not the direct 0.40
    CHECK(rig.lastCmd("xyfx.y").a == 75);
    rig.touchEvent(256.0f, 300.0f, gui::touch::kUp);
    rig.frame();

    // HOLD + SHIFT: direct again from the finger position.
    rig.cmds.clear();
    rig.setShift(true);
    rig.touchEvent(400.0f, 200.0f, gui::touch::kDown);
    CHECK(rig.lastCmd("xyfx.x").a == 66); // (400-32)/560 = 0.657
    CHECK(rig.lastCmd("xyfx.y").a == 91); // 1 - (200-160)/464 = 0.914
    rig.touchEvent(400.0f, 200.0f, gui::touch::kUp);
    rig.setShift(false);
    rig.frame();
}

TEST_CASE("touch gesture 11: MotionScreen tap writes nothing, relative/catch drags, SHIFT brush interpolation",
          "[touch][motion]")
{
    TouchRig rig;
    const auto scope = rig.shell->state().trackScope();
    const std::array<gui::screens::MotionSlot, 1> trackSlots{{
        {0, "track.volume", "MIXER", true, {}},
    }};
    gui::screens::MotionView mv{};
    mv.length = 16;
    mv.layer = 0;
    mv.lanes = 1u;
    mv.slots = trackSlots;
    rig.views["motion"] = &mv;
    rig.values.set("touch.pickupMode", 0, 0.0f); // RELATIVE
    REQUIRE(rig.shell->open("track.motion"));
    rig.frame(2);

    // Lane 0 plot is {264,184,984,76}; x=600 is step 6 (1-based), y=220 mid-lane.
    // Clean tap: zero writes.
    rig.values.resetCounters();
    rig.tap(600.0f, 220.0f);
    rig.frame();
    CHECK(rig.values.setCount() == 0);
    CHECK(rig.values.setLockCount() == 0);

    // Relative drag upward: the step locks at the raised value (base 100 -> 127 here).
    rig.values.set("track.volume", scope, 100.0f);
    rig.values.clearLocks();
    rig.values.resetCounters();
    rig.drag(600.0f, 220.0f, 600.0f, 180.0f);
    rig.frame();
    CHECK(rig.values.setLockCount() >= 1);
    float locked = 0.0f;
    REQUIRE(rig.values.lockOf("track.volume", scope, 6, locked));
    CHECK(locked > 100.0f);

    // Catch: starting near the bottom writes nothing until the finger crosses the value.
    rig.values.set("touch.pickupMode", 0, 1.0f);
    rig.values.set("track.volume", scope, 64.0f);
    rig.values.clearLocks();
    rig.values.resetCounters();
    rig.touchEvent(600.0f, 250.0f, gui::touch::kDown);
    rig.touchEvent(600.0f, 235.0f, gui::touch::kDrag); // still catching
    CHECK(rig.values.setLockCount() == 0);
    rig.touchEvent(600.0f, 205.0f, gui::touch::kDrag); // crossed
    CHECK(rig.values.setLockCount() >= 1);
    rig.touchEvent(600.0f, 205.0f, gui::touch::kUp);
    rig.frame();
    REQUIRE(rig.values.lockOf("track.volume", scope, 6, locked));
    CHECK(locked > 64.0f);

    // SHIFT + drag is the brush: intermediate steps get interpolated locks.
    rig.values.set("touch.pickupMode", 0, 0.0f);
    rig.values.set("track.volume", scope, 0.0f);
    rig.values.clearLocks();
    rig.values.resetCounters();
    rig.setShift(true);
    rig.touchEvent(600.0f, 240.0f, gui::touch::kDown); // step 6 at y01 ~0.26
    rig.touchEvent(500.0f, 220.0f, gui::touch::kDrag); // back to step 4 at y01 ~0.53
    rig.touchEvent(500.0f, 220.0f, gui::touch::kUp);
    rig.setShift(false);
    rig.frame();
    float v4 = 0.0f, v5 = 0.0f, v6 = 0.0f;
    REQUIRE(rig.values.lockOf("track.volume", scope, 4, v4));
    REQUIRE(rig.values.lockOf("track.volume", scope, 5, v5));
    REQUIRE(rig.values.lockOf("track.volume", scope, 6, v6));
    CHECK(v6 < v4); // brush rose toward the drag end
    CHECK(v5 > v6); // interpolated middle step sits between the ends
    CHECK(v5 < v4);
}

TEST_CASE("touch gesture 12: waveform screens marker zero-jump/drag and overview pan", "[touch][waveform]")
{
    TouchRig rig;
    DummyWave wave;
    rig.views["samples"] = &wave.samples;
    const auto scope = rig.shell->state().trackScope();
    std::array<std::int64_t, 4> starts{0, 2205, 4410, 6615};
    gui::screens::SliceView sliceView{};
    sliceView.starts = starts;
    sliceView.canAdd = false;
    rig.views["slices"] = &sliceView;
    gui::screens::SamplingView sampView{};
    rig.views["sampling"] = &sampView;

    // ---- SET SLICE: slice marker at frame 2205 (x ~451 in plot {200,128,1004,452}).
    {
        REQUIRE(rig.shell->open("track.playback.setSlice"));
        rig.frame(2);

        rig.cmds.clear();
        rig.tap(451.0f, 300.0f); // clean tap on slice 2 marker: no move command
        rig.frame();
        CHECK(rig.countCmd("slice.move") == 0);
        CHECK(rig.countCmd("slice.moveFine") == 0);

        rig.cmds.clear();
        rig.drag(451.0f, 300.0f, 551.0f, 300.0f); // +100 px relative drag
        rig.frame();
        REQUIRE(rig.countCmd("slice.move") >= 1);
        CHECK(rig.lastCmd("slice.move").b == 1);
        CHECK(rig.lastCmd("slice.move").c > 2205);
        CHECK(rig.lastCmd("slice.move").c < 4410);

        // Zoom in two detents so the overview window is narrower than the sample,
        // then pan it: the drawn window must move without emitting slice moves.
        rig.shell->focus().focused = -1;
        for (int i = 0; i < 2; ++i)
        {
            hal::ControlEvent turn{};
            turn.kind = hal::ControlEvent::Kind::Turn;
            turn.control = hal::Control::Selector;
            turn.value = 1;
            rig.shell->dispatch(turn, rig.now += 10.0);
        }
        rig.frame();
        const auto before = fillRects(rig.dl);
        rig.cmds.clear();
        rig.drag(700.0f, 618.0f, 950.0f, 618.0f);
        rig.frame();
        CHECK(rig.countCmd("slice.move") == 0);
        CHECK(rectsDiffer(before, fillRects(rig.dl)));
        rig.shell->back();
        rig.frame();
    }

    // ---- PLAYBACK: START marker at frame 1000 (x ~326 in plot {200,176,1004,404}).
    {
        rig.values.set("playback.start", scope, 1000.0f);
        rig.values.set("playback.loopStart", scope, 1000.0f);
        rig.values.set("playback.length", scope, 6000.0f);
        REQUIRE(rig.shell->open("track.playback"));
        rig.frame(2);

        rig.values.resetCounters();
        rig.tap(326.0f, 250.0f); // clean tap on START flag (top half)
        rig.frame();
        CHECK(rig.values.setCount() == 0);
        CHECK(rig.values.get("playback.start", scope) == Catch::Approx(1000.0f));

        rig.values.resetCounters();
        rig.drag(326.0f, 250.0f, 426.0f, 250.0f);
        rig.frame();
        CHECK(rig.values.setCount() >= 1);
        CHECK(rig.values.get("playback.start", scope) > 1000.0f);

        rig.values.resetCounters();
        rig.drag(700.0f, 618.0f, 950.0f, 618.0f); // overview pan: no writes
        rig.frame();
        CHECK(rig.values.setCount() == 0);
        rig.shell->back();
        rig.frame();
    }

    // ---- SAMPLING EDIT: selection START at frame 1000 (x ~418 in plot {304,128,900,452}).
    {
        rig.values.set("playback.start", scope, 1000.0f);
        rig.values.set("playback.loopStart", scope, 1000.0f);
        rig.values.set("playback.length", scope, 6000.0f);
        REQUIRE(rig.shell->open("sampling.edit"));
        rig.frame(2);

        rig.values.resetCounters();
        rig.tap(418.0f, 200.0f); // clean tap on SEL START flag (top half)
        rig.frame();
        CHECK(rig.values.setCount() == 0);
        CHECK(rig.values.get("playback.start", scope) == Catch::Approx(1000.0f));

        rig.values.resetCounters();
        rig.drag(418.0f, 200.0f, 508.0f, 200.0f);
        rig.frame();
        CHECK(rig.values.setCount() >= 1);
        CHECK(rig.values.get("playback.start", scope) > 1000.0f);

        rig.values.resetCounters();
        rig.drag(700.0f, 618.0f, 950.0f, 618.0f); // overview pan: no writes
        rig.frame();
        CHECK(rig.values.setCount() == 0);
        rig.shell->back();
        rig.frame();
    }
}

TEST_CASE("touch gesture 13: SequenceScreen ruler lane offset modes and BAR readout cycle", "[touch][sequence]")
{
    TouchRig rig;
    gui::screens::SequenceView sv{};
    sv.length = 32; // two bars
    rig.views["sequence"] = &sv;
    const auto scope = rig.shell->state().trackScope();
    rig.values.set("seq.offset", scope, 0.0f);
    rig.values.set("touch.pickupMode", 0, 0.0f); // RELATIVE
    REQUIRE(rig.shell->open("track.sequence"));
    rig.frame(2);
    CHECK(rig.hasText("BAR 1/2"));

    // Ruler lane is y 452..564; step n centre x = kX0 + pitch*(n-1) + pitch/2.
    const float step1X = gui::StepRuler::kX0 + gui::StepGrid::kPitch * 0.5f;
    const float step2X = gui::StepRuler::kX0 + gui::StepGrid::kPitch * 1.5f;
    const float step3X = gui::StepRuler::kX0 + gui::StepGrid::kPitch * 2.5f;
    float v = 0.0f;

    // Clean tap on the ruler: no offset lock is written (it only toggles the target).
    rig.tap(step1X, 508.0f);
    rig.frame();
    CHECK_FALSE(rig.values.lockOf("seq.offset", scope, 1, v));

    // Relative drag up on step 1: offset rises to the top of the range.
    rig.drag(step1X, 508.0f, step1X, 452.0f);
    rig.frame();
    REQUIRE(rig.values.lockOf("seq.offset", scope, 1, v));
    CHECK(v == Catch::Approx(24.0f));

    // SHIFT+drag brush: down sets step 2 from the finger height, drag paints step 3.
    rig.setShift(true);
    rig.touchEvent(step2X, 520.0f, gui::touch::kDown); // y01 ~0.39 -> offset ~-5
    rig.touchEvent(step3X, 480.0f, gui::touch::kDrag); // y01 0.75 -> offset ~+12 on step 3
    rig.touchEvent(step3X, 480.0f, gui::touch::kUp);
    rig.setShift(false);
    rig.frame();
    REQUIRE(rig.values.lockOf("seq.offset", scope, 2, v));
    CHECK(v == Catch::Approx(-5.0f).margin(1.0f));
    REQUIRE(rig.values.lockOf("seq.offset", scope, 3, v));
    CHECK(v == Catch::Approx(12.0f).margin(1.0f));

    // BAR readout {512,592,224,64} cycles BAR 1/2 -> BAR 2/2 -> BAR 1/2 on tap-down.
    rig.tap(624.0f, 624.0f);
    rig.frame();
    CHECK(rig.shell->state().shownBar == 1);
    CHECK(rig.hasText("BAR 2/2"));
    rig.tap(624.0f, 624.0f);
    rig.frame();
    CHECK(rig.shell->state().shownBar == 0);
    CHECK(rig.hasText("BAR 1/2"));
}

TEST_CASE("touch gesture 14: MidiTrackScreen CC cards, PianoKeyboard helpers, glissando and overview",
          "[touch][miditrack]")
{
    TouchRig rig;
    const auto scope = rig.shell->state().trackScope();
    const gui::RectF modal{104.0f, 188.0f, 1072.0f, 464.0f};
    rig.values.set("touch.pickupMode", 0, 0.0f); // RELATIVE

    auto exerciseCcCard = [&](std::string_view screenId, std::string_view key, int card)
    {
        REQUIRE(rig.shell->open(screenId));
        rig.frame(2);
        const auto cardR = gui::CcCard::cardIn(modal, card);
        const float cx = cardR.x + cardR.w * 0.5f;
        const float cy = cardR.y + cardR.h * 0.5f;
        rig.values.set(key, scope, 64.0f);

        // Zero-jump clean tap: unchanged value, no writes.
        rig.values.resetCounters();
        rig.tap(cx, cy);
        rig.frame();
        CHECK(rig.values.get(key, scope) == Catch::Approx(64.0f));
        CHECK(rig.values.setCount() == 0);
        CHECK(rig.shell->popupDepth() == 0);

        // Relative drag up raises the value from its own position.
        rig.drag(cx, cy, cx, cy - 100.0f);
        rig.frame();
        CHECK(rig.values.get(key, scope) > 64.0f);

        // SHIFT direct near the card top sets from the finger height on touch-down.
        rig.setShift(true);
        rig.touchEvent(cx, cardR.y + 32.0f, gui::touch::kDown);
        CHECK(rig.values.get(key, scope) > 100.0f);
        rig.touchEvent(cx, cardR.y + 32.0f, gui::touch::kUp);
        rig.setShift(false);
        rig.frame();
        rig.shell->back();
        rig.frame();
    };
    exerciseCcCard("track.cc1", "midi.cc1.p3", 2);
    exerciseCcCard("track.cc2", "midi.cc2.p2", 1);

    // PianoKeyboard static helpers.
    {
        char buf[16]{};
        gui::PianoKeyboard::formatNote(60, buf, sizeof buf);
        CHECK(std::string_view(buf) == "C5");
        gui::PianoKeyboard::formatNote(61, buf, sizeof buf);
        CHECK(std::string_view(buf) == "C#5");
        gui::PianoKeyboard::formatNote(127, buf, sizeof buf);
        CHECK(std::string_view(buf) == "G10");
        gui::PianoKeyboard::formatNote(0, buf, sizeof buf);
        CHECK(std::string_view(buf) == "C0");

        const auto& ov = gui::PianoKeyboard::kOverview;
        CHECK(gui::PianoKeyboard::inOverview(ov.x + ov.w * 0.5f, ov.y + ov.h * 0.5f));
        CHECK_FALSE(gui::PianoKeyboard::inOverview(ov.x + ov.w * 0.5f, ov.y - 40.0f));
        CHECK(gui::PianoKeyboard::octaveForOverviewX(ov.x) == 0);
        CHECK(gui::PianoKeyboard::octaveForOverviewX(ov.x + ov.w * 0.5f) == 4);
        CHECK(gui::PianoKeyboard::octaveForOverviewX(ov.x + ov.w) == 8);
    }

    // Glissando on the note screen: down plays C5, dragging to D5 turns 60 off and 62 on.
    rig.values.set("midi.note", scope, 60.0f);
    rig.values.set("midi.velocity", scope, 100.0f);
    REQUIRE(rig.shell->open("track.note"));
    rig.frame(2);
    rig.cmds.clear();
    const float c5x = gui::PianoKeyboard::whiteX(7) + 40.0f; // band 2 first white key = C5 (60)
    const float d5x = gui::PianoKeyboard::whiteX(8) + 40.0f; // D5 (62)
    rig.touchEvent(c5x, 300.0f, gui::touch::kDown);
    CHECK(rig.countCmd("midi.noteOn") == 1);
    CHECK(rig.lastCmd("midi.noteOn").b == 60);
    rig.touchEvent(d5x, 300.0f, gui::touch::kDrag);
    CHECK(rig.countCmd("midi.noteOff") == 1);
    CHECK(rig.lastCmd("midi.noteOff").b == 60);
    CHECK(rig.countCmd("midi.noteOn") == 2);
    CHECK(rig.lastCmd("midi.noteOn").b == 62);
    rig.touchEvent(d5x, 300.0f, gui::touch::kUp);
    CHECK(rig.countCmd("midi.noteOff") == 2);
    CHECK(rig.lastCmd("midi.noteOff").b == 62);
    rig.frame();

    // Overview drag publishes the octave overlay and moves the shown window.
    {
        const auto& ov = gui::PianoKeyboard::kOverview;
        const float oy = ov.y + ov.h * 0.5f;
        rig.touchEvent(ov.x + ov.w * 0.5f, oy, gui::touch::kDown);
        rig.frame();
        CHECK(rig.hasText("OCTAVE"));
        rig.touchEvent(ov.x + ov.w - 20.0f, oy, gui::touch::kDrag);
        rig.frame();
        CHECK(rig.hasText("C8 \xE2\x80\x93 B9"));
        rig.touchEvent(ov.x + ov.w - 20.0f, oy, gui::touch::kUp);
        rig.frame();
    }
}

TEST_CASE("touch gesture 15: SettingsBodyInput utility.pads bool tap and horizontal drags", "[touch][settingsbody]")
{
    TouchRig rig;
    REQUIRE(rig.shell->open("utility.pads"));
    rig.frame(2);

    // Row geometry in the pane (kListY 184, header 36, rows 44):
    // row 1 VELOCITY centre y 242, row 3 THRESHOLD centre y 330, row 8 TOUCH PICKUP centre y 550.
    // The bool toggle fires on the value side (x >= 768) of a clean tap.
    CHECK(rig.values.get("pads.velocity", 0) == Catch::Approx(0.0f));
    rig.tap(900.0f, 242.0f);
    rig.frame();
    CHECK(rig.values.get("pads.velocity", 0) == Catch::Approx(1.0f));
    rig.tap(900.0f, 242.0f);
    rig.frame();
    CHECK(rig.values.get("pads.velocity", 0) == Catch::Approx(0.0f));

    // Horizontal drag on the numeric THRESHOLD row (1..16, default 5) writes the dragged value.
    rig.values.resetCounters();
    rig.drag(900.0f, 330.0f, 1100.0f, 330.0f);
    rig.frame();
    CHECK(rig.values.get("pads.threshold", 0) > 5.0f);
    CHECK(rig.values.get("pads.threshold", 0) <= 16.0f);
    CHECK(rig.values.lastSetKey() == "pads.threshold");

    // Horizontal drag on the enum TOUCH PICKUP row switches RELATIVE -> CATCH.
    rig.drag(820.0f, 550.0f, 1120.0f, 550.0f);
    rig.frame();
    CHECK(rig.values.get("touch.pickupMode", 0) == Catch::Approx(1.0f));
    CHECK(rig.shell->touchPickupMode() == gui::touch::PickupMode::Catch);
}

TEST_CASE("touch gesture 16: StatusRow breadcrumb tap to parent and DSP badge tap to utility.info",
          "[touch][statusrow]")
{
    TouchRig rig;
    REQUIRE(rig.shell->open("track.menu"));
    rig.frame();
    REQUIRE(rig.shell->open("track.sequence"));
    rig.frame(2);
    REQUIRE(rig.shell->current().id == "track.sequence");
    REQUIRE(rig.shell->navigator().path().size() == 3u); // HOME > TRACK MENU > SEQUENCE

    // Find the parent crumb's hit x through the real StatusRow hit test, then tap it.
    gui::StatusRow probe;
    gui::StatusRowModel model;
    model.breadcrumb = rig.shell->navigator().breadcrumb();
    probe.set(model);
    float parentX = -1.0f;
    for (float x = 0.0f; x < 600.0f && parentX < 0.0f; x += 2.0f)
        if (probe.hitBreadcrumb(x, 16.0f, &monospaceMeasure) == 1)
            parentX = x;
    REQUIRE(parentX >= 0.0f);
    rig.tap(parentX, 16.0f);
    rig.frame();
    CHECK(rig.shell->current().id == "track.menu");

    // DSP 42% badge: shown from UiState cpu, tapping it opens utility.info.
    rig.shell->state().cpu.set("42%");
    rig.frame();
    const auto* dspText = findText(rig.dl, "42%");
    REQUIRE(dspText != nullptr);
    CHECK(probe.hitBreadcrumb(dspText->rect.x, 16.0f, &monospaceMeasure) == -1); // sanity: not a crumb
    rig.tap(dspText->rect.x + 4.0f, 16.0f);
    rig.frame();
    CHECK(rig.shell->current().id == "utility.info");
}

TEST_CASE("touch gesture 17: Toast tap dismiss with onClick and long-toast truncation left of DSP/IN/OUT",
          "[touch][toast]")
{
    TouchRig rig;
    REQUIRE(rig.shell->open("mixer"));
    rig.frame(2);
    rig.shell->state().cpu.set("DSP 99% CPU 98%");
    rig.frame();

    // The DSP/IN/OUT indicator block starts at the DSP field's left edge.
    gui::StatusRow probe;
    gui::StatusRowModel model;
    model.breadcrumb = rig.shell->navigator().breadcrumb();
    model.dsp = "DSP 99% CPU 98%";
    probe.set(model);
    const float blockLeft = probe.rightIndicatorsLeftX(&monospaceMeasure);
    CHECK(blockLeft > 900.0f);

    bool clicked = false;
    gui::ToastRequest req;
    req.text.assign(120, 'X');
    req.onClick = [&clicked]() { clicked = true; };
    auto* toast = rig.shell->showToast(std::move(req));
    REQUIRE(toast != nullptr);
    rig.frame(2);

    const gui::RectF rect = toast->rect();
    REQUIRE(rect.w > 0.0f);
    CHECK(rect.right() <= blockLeft - 8.0f); // truncated pill ends left of the DSP block
    CHECK(rect.x >= gui::layout::breadcrumbX);

    // The drawn text is the 120-char message truncated with an ellipsis.
    std::string drawn;
    for (const auto& c : rig.dl.commands())
    {
        if (c.op != gui::DrawCmd::Op::Text)
            continue;
        const auto text = rig.dl.textOf(c);
        if (text.size() >= 3 && text.substr(text.size() - 3) == "...")
            drawn = std::string(text);
    }
    REQUIRE_FALSE(drawn.empty());
    CHECK(drawn.size() < 120u);
    CHECK(rig.hasTextContaining("..."));
    CHECK(rig.hasText("DSP 99% CPU 98%")); // the badge the pill stays clear of

    // Tapping the pill dismisses it and fires onClick; the text leaves the frame.
    rig.touchEvent(rect.x + rect.w * 0.5f, rect.y + rect.h * 0.5f, gui::touch::kDown);
    CHECK(clicked);
    rig.touchEvent(rect.x + rect.w * 0.5f, rect.y + rect.h * 0.5f, gui::touch::kUp);
    rig.frame();
    CHECK_FALSE(rig.hasText(drawn));
}
