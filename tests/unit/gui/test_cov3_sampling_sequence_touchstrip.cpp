// PR-COV-3: sampling.edit / sequence / touchstrip / amp envelope / playback / set-slice.
// Focused behavioral and branch coverage for:
//   1. SamplingEditScreen (SamplingView + CaptureHub + InputSourcesView + SamplingParts) - 2 cases
//   2. SequenceScreen (SequenceView + StepGrid bars, targets, locks, shift, touch, clear, quantize)
//   3. TouchStripScreen (TouchStripView places, formatting, contact, knobs, rail, ListPopup)
//   4. AmpEnvelopeScreen (EnvelopeEditor handles, drags, auto zoom, rail, ghosts, playhead, modal)
//   5. PlaybackScreen (WaveformEditor edit bar, encoders, zoom, flag drags, grid snap, locks)
//   6. SetSliceScreen (SliceView rail add/delete/grid, strip columns, pad select, zoom, editor taps)
//
// Headless: no sleeps, no hardware, no private redefinitions.
#include "base/Limits.h"
#include "base/rt/CaptureHub.h"
#include "gui/core/Columns.h"
#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/popups/InputSourcesView.h"
#include "gui/screens/Screens.h"
#include "gui/screens/playback/SampleView.h"
#include "gui/screens/sampling/SamplingView.h"
#include "gui/screens/sequence/SequenceView.h"
#include "gui/screens/setslice/SliceView.h"
#include "gui/screens/touchstrip/TouchStripView.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "gui/widgets/EnvelopeEditor.h"
#include "gui/widgets/StepGrid.h"
#include "gui/widgets/WaveformEditor.h"
#include "hal/Controls.h"
#include "params/Display.h"
#include "params/Params.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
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
namespace L = gui::layout;
namespace ampenv = ::params::display::ampenv;
using Kind = hal::ControlEvent::Kind;

// A ParamSource over the real catalogue / settings tables, plus the screen-local keys the GUIs keep out of them.
class Cov3ParamSource final : public gui::ParamSource
{
public:
    static const gui::ColumnSpec& gridSnapColumn() noexcept
    {
        static const gui::ColumnSpec c = []
        {
            gui::ColumnSpec s;
            s.label = "GRID SNAP";
            s.kind = gui::ColumnSpec::Kind::Bool;
            s.minValue = 0.0f;
            s.maxValue = 1.0f;
            return s;
        }();
        return c;
    }
    static const gui::ColumnSpec& patternLengthColumn() noexcept
    {
        static const gui::ColumnSpec c = []
        {
            gui::ColumnSpec s;
            s.label = "LENGTH";
            s.kind = gui::ColumnSpec::Kind::Integer;
            s.minValue = 4.0f;
            s.maxValue = 64.0f;
            return s;
        }();
        return c;
    }

    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        if (key == "playback.gridSnap")
            return &gridSnapColumn();
        if (key == "pattern.length")
            return &patternLengthColumn();
        if (const auto* c = gui::columns::find(key))
            return c;
        if (const auto* s = gui::screens::utility::findSetting(key))
            return &s->column;
        return nullptr;
    }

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

    // Test-side helpers (not part of ParamSource).
    void clearLock(std::string_view key, std::uint16_t scope, int step)
    {
        if (step < 1 || step > base::kStepsPerPattern)
            return;
        const auto sc = normalizeScope(key, scope);
        if (const auto it = locks_.find({std::string(key), sc}); it != locks_.end())
            it->second[static_cast<std::size_t>(step - 1)].reset();
    }
    bool hasLock(std::string_view key, std::uint16_t scope, int step) const
    {
        float dummy = 0.0f;
        return lockOf(key, scope, step, dummy);
    }
    void clear()
    {
        vals_.clear();
        locks_.clear();
        ++rev_;
    }

    std::uint64_t revision() const noexcept override { return rev_; }

private:
    using Key = std::pair<std::string, std::uint16_t>;
    using StepLocks = std::array<std::optional<float>, base::kStepsPerPattern>;
    std::map<Key, float> vals_;
    std::map<Key, StepLocks> locks_;
    std::uint64_t rev_ = 0;
};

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

struct GuiHarness
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    Cov3ParamSource values;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<gui::UiCommand> cmds;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000.0;

    GuiHarness()
    {
        gui::screens::registerAll(screens, bodies);
        gui::screens::registerPopups(popups);
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.views = [this](std::string_view name) -> const void*
        {
            const auto it = views.find(name);
            return it == views.end() ? nullptr : it->second;
        };
        cfg.commands = [this](const gui::UiCommand& c)
        {
            cmds.push_back(c);
            if (c.id == "scene.focus" && shell != nullptr)
                shell->state().focusedScene = c.a;
            return true;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
    }
    ~GuiHarness() { shell.reset(); }
    GuiHarness(const GuiHarness&) = delete;
    GuiHarness& operator=(const GuiHarness&) = delete;

    void frame(int count = 1, double dtMs = 500.0)
    {
        for (int i = 0; i < count; ++i)
        {
            now += dtMs;
            dl.clear();
            shell->frame(dl, now);
        }
    }

    void frameAt(double absMs)
    {
        now = absMs;
        dl.clear();
        shell->frame(dl, now);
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

    void knob(int knob1Based, int detents)
    {
        turn(static_cast<hal::Control>(static_cast<int>(hal::Control::Knob1) + (knob1Based - 1)), detents);
    }

    void touch(float cx, float cy, std::int16_t phase) { shell->dispatch(makeTouch(phase, cx, cy), now += 20.0); }

    void tap(float cx, float cy)
    {
        touch(cx, cy, gui::touch::kDown);
        touch(cx, cy, gui::touch::kUp);
        frame();
    }

    void tapRect(const gui::RectF& r) { tap(r.x + r.w * 0.5f, r.y + r.h * 0.5f); }

    bool hasText(std::string_view needle) const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c).find(needle) != std::string_view::npos)
                return true;
        return false;
    }

    const gui::DrawCmd* findText(std::string_view needle) const
    {
        for (const auto& c : dl.commands())
            if (c.op == gui::DrawCmd::Op::Text && dl.textOf(c).find(needle) != std::string_view::npos)
                return &c;
        return nullptr;
    }

    std::pair<float, float> findTextCentre(std::string_view needle) const
    {
        const auto* c = findText(needle);
        REQUIRE(c != nullptr);
        return {c->rect.x, c->rect.y};
    }

    int countCmd(std::string_view id) const
    {
        int n = 0;
        for (const auto& c : cmds)
            if (c.id == id)
                ++n;
        return n;
    }

    const gui::UiCommand& lastCmd(std::string_view id) const
    {
        for (std::size_t i = cmds.size(); i > 0; --i)
            if (cmds[i - 1].id == id)
                return cmds[i - 1];
        FAIL("command not found: " << std::string(id));
        return cmds.back();
    }

    gui::ParamColumnModel stripCol(int column0) const
    {
        REQUIRE(column0 >= 0);
        REQUIRE(column0 < 6);
        return shell->strip().model().columns[static_cast<std::size_t>(column0)];
    }

    void supplyPlayhead(int track1, float pos01)
    {
        gui::PlayheadSnapshot p{};
        p.trackPosition[static_cast<std::size_t>((track1 - 1) & (base::kTracks - 1))] = pos01;
        shell->feeds().supply(gui::MeterSnapshot{}, p);
        shell->feeds().poll(now + 1.0, &shell->state());
    }
};
} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// 1. SAMPLING/EDIT: the state machine (empty, idle, input meter, standby, recording) and leaving.
// ---------------------------------------------------------------------------------------------------------------------
TEST_CASE("COV3 sampling: empty/idle/standby/recording/leave", "[gui][cov3][sampling]")
{
    GuiHarness h;
    gui::screens::SamplingView sv{};
    gui::popups::InputSourcesView iv{};
    gui::screens::SampleViews samples{};
    h.views["audio.inputs"] = &iv;
    h.views["samples"] = &samples;

    // Null sampling view: empty prompt and dirty() == false.
    REQUIRE(h.shell->open("sampling.edit"));
    h.frame(2);
    CHECK(h.hasText("Press REC or hit a pad to record"));
    CHECK_FALSE(h.shell->body()->dirty(h.now));
    h.shell->back();
    h.frame();

    h.views["sampling"] = &sv;
    REQUIRE(h.shell->open("sampling.edit"));
    h.frame(2);

    base::capture::CaptureHub hub{};
    hub.sampleRate = 1000.0;
    REQUIRE(hub.ring.allocate(16384));
    sv.hub = &hub;

    // Idle.
    hub.status.state.store(static_cast<std::int32_t>(base::capture::RecState::Idle), std::memory_order_release);
    hub.status.takeTrack.store(0, std::memory_order_relaxed);
    hub.status.takeScene.store(0, std::memory_order_relaxed);
    h.frame();
    CHECK(h.shell->body()->dirty(h.now)); // a hub is installed: the meter redraws

    // A take on another track / scene reads as Idle here.
    hub.status.state.store(static_cast<std::int32_t>(base::capture::RecState::Recording), std::memory_order_release);
    hub.status.takeTrack.store(5, std::memory_order_relaxed);
    hub.status.takeScene.store(0, std::memory_order_relaxed);
    h.frame();
    CHECK_FALSE(h.hasText("WAITING FOR THRESHOLD"));
    hub.status.takeTrack.store(0, std::memory_order_relaxed);
    hub.status.takeScene.store(9, std::memory_order_relaxed);
    h.frame();
    CHECK_FALSE(h.hasText("WAITING FOR THRESHOLD"));

    // The input meter: peak, fall-off and the 2 s clip latch.
    hub.status.state.store(static_cast<std::int32_t>(base::capture::RecState::Idle), std::memory_order_release);
    hub.status.takeTrack.store(0, std::memory_order_relaxed);
    hub.status.takeScene.store(0, std::memory_order_relaxed);
    const double t = (std::ceil(h.now / 1000.0) + 1.0) * 1000.0 + 200.0; // phase 200 ms (blink on)
    hub.status.peakL.store(1.0f, std::memory_order_relaxed);
    hub.status.peakR.store(0.5f, std::memory_order_relaxed);
    hub.status.clips.store(1u, std::memory_order_relaxed);
    h.frameAt(t);
    CHECK(h.hasText("OVER"));
    hub.status.peakL.store(0.0f, std::memory_order_relaxed);
    hub.status.peakR.store(0.0f, std::memory_order_relaxed);
    h.frameAt(t + 550.0); // decay path, the clip is still latched
    CHECK(h.hasText("OVER"));
    h.frameAt(t + 2100.0); // >= 2000 ms after the clip: the latch expired
    CHECK_FALSE(h.hasText("OVER"));

    // Standby: WAITING FOR THRESHOLD blinks (REC led at 1 Hz).
    sv.settings[static_cast<std::size_t>(gui::screens::kSmpThreshold)] = 0.0f;
    sv.settings[static_cast<std::size_t>(gui::screens::kSmpQuantize)] = 0.0f;
    hub.status.state.store(static_cast<std::int32_t>(base::capture::RecState::Standby), std::memory_order_release);
    hub.status.takeQuantize.store(0, std::memory_order_relaxed);
    hub.status.startInBeats.store(-1.0f, std::memory_order_relaxed);
    h.frameAt(t + 3000.0); // phase 200: blink on
    CHECK(h.hasText("WAITING FOR THRESHOLD"));
    CHECK(h.shell->state().samplerRec);
    h.frameAt(t + 3600.0); // phase 800: blink off
    CHECK(h.hasText("WAITING FOR THRESHOLD"));
    CHECK_FALSE(h.shell->state().samplerRec);

    // Threshold PLAY.
    sv.settings[static_cast<std::size_t>(gui::screens::kSmpThreshold)] = 42.0f;
    h.frameAt(t + 3700.0);
    CHECK(h.hasText("WAITING FOR PLAY"));

    // Quantized, stopped (< 0).
    sv.settings[static_cast<std::size_t>(gui::screens::kSmpThreshold)] = 0.0f;
    hub.status.takeQuantize.store(1, std::memory_order_relaxed);
    hub.status.startInBeats.store(-1.0f, std::memory_order_relaxed);
    h.frameAt(t + 3800.0);
    CHECK(h.hasText("WAITING FOR PLAY"));

    // Quantized countdown.
    hub.status.startInBeats.store(0.5f, std::memory_order_relaxed);
    h.frameAt(t + 3900.0);
    CHECK(h.hasText("STARTS IN 1 BEAT"));
    hub.status.startInBeats.store(2.4f, std::memory_order_relaxed);
    h.frameAt(t + 4000.0);
    CHECK(h.hasText("STARTS IN 3 BEATS"));

    // Recording: takeStart < 0 returns early (nothing folded).
    hub.status.state.store(static_cast<std::int32_t>(base::capture::RecState::Recording), std::memory_order_release);
    hub.status.takeQuantize.store(0, std::memory_order_relaxed);
    hub.status.takeStart.store(-1, std::memory_order_release);
    hub.status.takeSeq.store(1u, std::memory_order_relaxed);
    hub.status.takeBars.store(0, std::memory_order_relaxed);
    hub.status.takeBpm.store(120.0f, std::memory_order_relaxed);
    h.frameAt(t + 4100.0);
    CHECK(h.hasText("WAITING FOR THRESHOLD"));

    // 2000 frames inside the initial 4000 frame span.
    std::array<float, 3500> lbuf{};
    std::array<float, 3500> rbuf{};
    for (std::size_t i = 0; i < lbuf.size(); ++i)
    {
        const float v = (i % 2u == 0u) ? 0.25f : -0.25f;
        lbuf[i] = v;
        rbuf[i] = v;
    }
    hub.status.takeStart.store(0, std::memory_order_release);
    hub.status.takeEnd.store(-1, std::memory_order_relaxed);
    hub.ring.write(lbuf.data(), rbuf.data(), 2000);
    h.frameAt(t + 4200.0);
    CHECK(h.hasText("0:02.000"));

    // 3500 more: 5500 > 4000, so the span doubles and the buckets merge pairwise.
    hub.ring.write(lbuf.data(), rbuf.data(), 3500);
    h.frameAt(t + 4300.0);
    CHECK(h.hasText("0:05.500"));

    // Clamped takeEnd.
    hub.status.takeEnd.store(3000, std::memory_order_relaxed);
    hub.status.takeSeq.store(2u, std::memory_order_relaxed); // resets the folding
    h.frameAt(t + 4400.0);
    CHECK(h.hasText("0:05.500"));

    // REC LENGTH bars: the span comes from takeBars; the chip and END caption name them.
    hub.status.takeEnd.store(-1, std::memory_order_relaxed);
    hub.status.takeBars.store(1, std::memory_order_relaxed);
    hub.status.takeSeq.store(3u, std::memory_order_relaxed);
    h.frameAt(t + 4500.0);
    CHECK(h.hasText("/ 1 BAR"));
    CHECK(h.hasText("REC LENGTH 1 BAR"));
    hub.status.takeBars.store(2, std::memory_order_relaxed);
    hub.status.takeSeq.store(4u, std::memory_order_relaxed);
    h.frameAt(t + 4600.0);
    CHECK(h.hasText("/ 2 BARS"));

    // Leaving while recording stops the take and turns the sampler screen off.
    const std::size_t beforeLeave = h.cmds.size();
    h.shell->back();
    h.frame();
    bool sawStop = false;
    bool sawScreenOff = false;
    for (std::size_t i = beforeLeave; i < h.cmds.size(); ++i)
    {
        if (h.cmds[i].id == "sampling.stop")
            sawStop = true;
        if (h.cmds[i].id == "sampling.screen" && h.cmds[i].a == 0)
            sawScreenOff = true;
    }
    CHECK(sawStop);
    CHECK(sawScreenOff);
}

// ---------------------------------------------------------------------------------------------------------------------
// 2. SAMPLING/EDIT: action pills, SOURCE chip, strip columns, rail, pads and the leave guard.
// ---------------------------------------------------------------------------------------------------------------------
TEST_CASE("COV3 sampling: actions/source/strip/rail/pads/leave", "[gui][cov3][sampling]")
{
    GuiHarness h;
    gui::screens::SamplingView sv{};
    gui::popups::InputSourcesView iv{};
    gui::screens::SampleViews samples{};
    h.views["sampling"] = &sv;
    h.views["audio.inputs"] = &iv;
    h.views["samples"] = &samples;

    // One loaded sample on track 1.
    std::array<gui::WaveOverview::Level, 2> levels{};
    static constexpr std::array<float, 8> mins = {-1.0f, -0.8f, -0.6f, -0.4f, -0.6f, -0.8f, -0.4f, -0.2f};
    static constexpr std::array<float, 8> maxs = {1.0f, 0.8f, 0.6f, 0.4f, 0.6f, 0.8f, 0.4f, 0.2f};
    static constexpr std::array<float, 2> mins1 = {-0.5f, -0.7f};
    static constexpr std::array<float, 2> maxs1 = {0.5f, 0.7f};
    levels[0] = {mins.data(), maxs.data(), 8, 1102.5};
    levels[1] = {mins1.data(), maxs1.data(), 2, 4410.0};
    gui::WaveOverview ov{};
    ov.levels = levels;
    ov.frames = 8820;
    samples.tracks[0].overview = &ov;
    samples.tracks[0].frames = 8820;
    samples.tracks[0].sampleRate = 44100.0;
    samples.tracks[0].name = "T1";

    const auto scope = h.shell->state().trackScope();
    h.values.set("playback.start", scope, 0.0f);
    h.values.set("playback.loopStart", scope, 0.0f);
    h.values.set("playback.length", scope, 8820.0f);

    REQUIRE(h.shell->open("track.menu"));
    h.frame();
    REQUIRE(h.shell->open("sampling.edit"));
    h.frame(2);

    // Action pills: none without takes and without auto-process.
    sv.takeCount = 0;
    sv.canAutoProcess = false;
    h.frame();
    CHECK_FALSE(h.hasText("AUTO TRIM"));
    CHECK_FALSE(h.hasText("TAKE"));

    // One take, no auto-process: the pills draw disabled and a tap emits nothing.
    sv.takeCount = 1;
    sv.activeTake = 0;
    sv.canAutoProcess = false;
    h.frame();
    CHECK(h.hasText("AUTO TRIM")); // drawn disabled
    CHECK(h.hasText("NORMALIZE"));
    h.cmds.clear();
    const auto disabledTrim = h.findTextCentre("NORMALIZE");
    h.tap(disabledTrim.first, disabledTrim.second);
    CHECK(h.cmds.empty());

    // Three takes with auto-process: the TAKE pill cycles and the process pills emit.
    sv.takeCount = 3;
    sv.activeTake = -1;
    sv.canAutoProcess = true;
    h.frame();
    CHECK(h.hasText("AUTO TRIM"));
    CHECK(h.hasText("Z-CROSS"));
    CHECK(h.hasText("TAKE 1/3"));

    const auto takePos = h.findTextCentre("TAKE 1/3");
    h.tap(takePos.first, takePos.second);
    CHECK(h.lastCmd("sampling.selectTake").a == 0);
    sv.activeTake = 0;
    h.frame();
    const auto takePos2 = h.findTextCentre("TAKE 1/3");
    h.tap(takePos2.first, takePos2.second);
    CHECK(h.lastCmd("sampling.selectTake").a == 1);
    sv.activeTake = 1;
    h.frame();
    const auto takePos3 = h.findTextCentre("TAKE 2/3");
    h.tap(takePos3.first, takePos3.second);
    CHECK(h.lastCmd("sampling.selectTake").a == 2);

    const auto trimPos = h.findTextCentre("AUTO TRIM");
    h.tap(trimPos.first, trimPos.second);
    CHECK(h.countCmd("sampling.autoTrim") == 1);
    const auto normPos = h.findTextCentre("NORMALIZE");
    h.tap(normPos.first, normPos.second);
    CHECK(h.countCmd("sampling.autoNormalize") == 1);
    const auto zeroPos = h.findTextCentre("Z-CROSS");
    h.tap(zeroPos.first, zeroPos.second);
    CHECK(h.countCmd("sampling.zeroCross") == 1);

    // SOURCE chip texts (LINE IN, RESAMPLE, USB running interface, USB missing).
    sv.settings[static_cast<std::size_t>(gui::screens::kSmpSource)] = 0.0f; // LINE IN
    h.frame();
    CHECK(std::string(h.stripCol(0).subReadout).find("INTERNAL") != std::string::npos);
    sv.settings[static_cast<std::size_t>(gui::screens::kSmpSource)] = 3.0f; // RESAMPLE
    h.frame();
    CHECK(std::string(h.stripCol(0).subReadout).find("INTERNAL") != std::string::npos);
    iv.state = gui::popups::InputSourcesView::State::Running;
    iv.interfaceName = "AudioBox USB 96";
    iv.usbInputs = 4;
    sv.settings[static_cast<std::size_t>(gui::screens::kSmpSource)] = 4.0f; // USB pair 1/2
    h.frame();
    CHECK(std::string(h.stripCol(0).subReadout).find("AudioBox USB 96") != std::string::npos);
    iv.state = gui::popups::InputSourcesView::State::NotConnected;
    h.frame();
    CHECK(std::string(h.stripCol(0).subReadout).find("NOT CONNECTED") != std::string::npos);

    // The SOURCE chip opens SAMPLING SOURCE while idle…
    base::capture::CaptureHub hub{};
    hub.sampleRate = 1000.0;
    REQUIRE(hub.ring.allocate(1024));
    sv.hub = &hub;
    hub.status.state.store(static_cast<std::int32_t>(base::capture::RecState::Idle), std::memory_order_release);
    hub.status.takeTrack.store(0, std::memory_order_relaxed);
    hub.status.takeScene.store(0, std::memory_order_relaxed);
    h.frame();
    const auto* sourceText = h.findText("SOURCE");
    REQUIRE(sourceText != nullptr);
    h.tap(sourceText->rect.x + 10.0f, sourceText->rect.y);
    CHECK(h.shell->popupDepth() == 1);
    h.shell->back();
    h.frame();

    // … and is blocked while recording.
    hub.status.state.store(static_cast<std::int32_t>(base::capture::RecState::Recording), std::memory_order_release);
    hub.status.takeStart.store(-1, std::memory_order_release);
    hub.status.takeSeq.store(10u, std::memory_order_relaxed);
    h.frame();
    const auto* sourceTextRec = h.findText("SOURCE");
    REQUIRE(sourceTextRec != nullptr);
    h.tap(sourceTextRec->rect.x + 10.0f, sourceTextRec->rect.y);
    CHECK(h.shell->popupDepth() == 0);
    hub.status.state.store(static_cast<std::int32_t>(base::capture::RecState::Idle), std::memory_order_release);
    h.frame();

    // Strip: REC THRESHOLD is inactive while REC QUANTIZE is on, and the quantize sub-readout names the bars.
    sv.settings[static_cast<std::size_t>(gui::screens::kSmpQuantize)] = 0.0f;
    sv.settings[static_cast<std::size_t>(gui::screens::kSmpThreshold)] = 10.0f;
    h.frame();
    CHECK_FALSE(h.stripCol(1).inactive);
    sv.settings[static_cast<std::size_t>(gui::screens::kSmpQuantize)] = 1.0f;
    h.frame();
    CHECK(h.stripCol(1).inactive);
    CHECK(std::string(h.stripCol(1).subReadout) == "QUANTIZE ON");

    sv.settings[static_cast<std::size_t>(gui::screens::kSmpQuantize)] = 0.0f;
    h.frame();
    CHECK(std::string(h.stripCol(3).subReadout) == "AT ONCE");
    sv.settings[static_cast<std::size_t>(gui::screens::kSmpQuantize)] = 3.0f;
    h.frame();
    CHECK(std::string(h.stripCol(3).subReadout) == "= 1 BAR");
    sv.settings[static_cast<std::size_t>(gui::screens::kSmpQuantize)] = 4.0f;
    h.frame();
    CHECK(std::string(h.stripCol(3).subReadout) == "= 2 BARS");
    sv.settings[static_cast<std::size_t>(gui::screens::kSmpQuantize)] = 5.0f;
    h.frame();
    CHECK(std::string(h.stripCol(3).subReadout) == "= 4 BARS");

    // Encoders: coarse, SHIFT fine, blocked while recording.
    sv.settings[static_cast<std::size_t>(gui::screens::kSmpSource)] = 0.0f;
    sv.settings[static_cast<std::size_t>(gui::screens::kSmpThreshold)] = 10.0f;
    sv.settings[static_cast<std::size_t>(gui::screens::kSmpQuantize)] = 0.0f;
    h.frame();
    h.cmds.clear();
    h.knob(1, 1);
    REQUIRE(h.countCmd("sampling.set") == 1);
    CHECK(h.lastCmd("sampling.set").a == gui::screens::kSmpSource);
    CHECK(h.lastCmd("sampling.set").b == 1);
    h.cmds.clear();
    h.press(hal::Control::Shift);
    h.knob(2, 1);
    h.release(hal::Control::Shift);
    REQUIRE(h.countCmd("sampling.set") == 1);
    CHECK(h.lastCmd("sampling.set").a == gui::screens::kSmpThreshold);
    CHECK(h.lastCmd("sampling.set").b == 11);
    h.cmds.clear();
    h.knob(3, 1);
    REQUIRE(h.countCmd("sampling.set") == 1);
    CHECK(h.lastCmd("sampling.set").a == gui::screens::kSmpLength);
    h.cmds.clear();
    h.knob(4, 1);
    REQUIRE(h.countCmd("sampling.set") == 1);
    CHECK(h.lastCmd("sampling.set").a == gui::screens::kSmpQuantize);
    sv.settings[static_cast<std::size_t>(gui::screens::kSmpQuantize)] = 0.0f;
    h.frame();

    hub.status.state.store(static_cast<std::int32_t>(base::capture::RecState::Recording), std::memory_order_release);
    hub.status.takeTrack.store(0, std::memory_order_relaxed);
    hub.status.takeScene.store(0, std::memory_order_relaxed);
    hub.status.takeStart.store(-1, std::memory_order_release);
    h.frame();
    h.cmds.clear();
    h.knob(1, 1);
    CHECK(h.countCmd("sampling.set") == 0);
    hub.status.state.store(static_cast<std::int32_t>(base::capture::RecState::Idle), std::memory_order_release);
    h.frame();

    // Editor flag drags (S top half, E bottom half) and a tap inside the editor.
    h.values.set("playback.start", scope, 1000.0f);
    h.values.set("playback.length", scope, 6000.0f);
    h.frame();
    CHECK(std::string(h.stripCol(4).valueText) == "1000");
    CHECK(std::string(h.stripCol(5).valueText) == "7000");
    h.cmds.clear();
    h.knob(5, 1);  // selection start
    h.knob(6, -1); // selection end
    CHECK(h.values.get("playback.start", scope) != Catch::Approx(1000.0f));
    CHECK(h.values.get("playback.length", scope) != Catch::Approx(6000.0f));
    const gui::RectF ed{296.0f, L::editorY, 916.0f, L::editorH};
    const gui::RectF plot{ed.x + 8.0f, ed.y, ed.w - 16.0f, ed.h};
    auto smpModel = [&]
    {
        gui::WaveformModel m;
        m.frames = 8820;
        const auto sc = h.shell->state().trackScope();
        const auto start =
            std::clamp<std::int64_t>(static_cast<std::int64_t>(h.values.get("playback.start", sc)), 0, m.frames - 1);
        const auto len = static_cast<std::int64_t>(h.values.get("playback.length", sc));
        auto end = len > 0 ? std::min<std::int64_t>(m.frames, start + len) : m.frames;
        if (end <= start)
            end = m.frames;
        m.start = m.loopStart = start;
        m.end = end;
        return m;
    };
    {
        const auto m = smpModel();
        const float xs = gui::WaveformEditor::xOf(m, plot, m.start);
        h.touch(xs + 12.0f, plot.y + 20.0f, gui::touch::kDown);
        h.touch(xs + 60.0f, plot.y + 20.0f, gui::touch::kDrag);
        h.touch(xs + 60.0f, plot.y + 20.0f, gui::touch::kUp);
        h.frame();
    }
    CHECK(h.values.get("playback.start", scope) != Catch::Approx(1000.0f));
    {
        const auto m = smpModel();
        const float xe = gui::WaveformEditor::xOf(m, plot, m.end);
        h.touch(xe - 12.0f, plot.bottom() - 20.0f, gui::touch::kDown);
        h.touch(xe - 60.0f, plot.bottom() - 20.0f, gui::touch::kDrag);
        h.touch(xe - 60.0f, plot.bottom() - 20.0f, gui::touch::kUp);
        h.frame();
    }
    CHECK(h.values.get("playback.length", scope) != Catch::Approx(6000.0f));
    h.tap(ed.x + ed.w * 0.5f, ed.y + ed.h * 0.5f);

    // SHIFT + Selector zooms; the plain rotary hands the focus to the rail.
    h.shell->focus().focused = -1;
    h.press(hal::Control::Shift);
    h.turn(hal::Control::Selector, 1);
    h.release(hal::Control::Shift);
    CHECK(h.shell->focus().focused == -1);
    h.turn(hal::Control::Selector, 1);
    CHECK(h.shell->focus().focused == 0);

    // Rail REC starts and stops; EDIT / SAVE CHANGES open while idle with a sample, blocked while recording.
    h.cmds.clear();
    h.press(hal::Control::Rec);
    CHECK(h.countCmd("sampling.record") == 1);
    hub.status.state.store(static_cast<std::int32_t>(base::capture::RecState::Recording), std::memory_order_release);
    hub.status.takeTrack.store(0, std::memory_order_relaxed);
    hub.status.takeScene.store(0, std::memory_order_relaxed);
    h.frame();
    h.press(hal::Control::Rec);
    CHECK(h.countCmd("sampling.stop") == 1);
    hub.status.state.store(static_cast<std::int32_t>(base::capture::RecState::Idle), std::memory_order_release);
    h.frame();

    h.tapRect(L::railItem(2)); // EDIT
    CHECK(h.shell->popupDepth() == 1);
    h.shell->back();
    h.frame();
    h.tapRect(L::railItem(3)); // SAVE CHANGES
    CHECK(h.shell->popupDepth() == 1);
    h.shell->back();
    h.frame();

    hub.status.state.store(static_cast<std::int32_t>(base::capture::RecState::Recording), std::memory_order_release);
    hub.status.takeTrack.store(0, std::memory_order_relaxed);
    hub.status.takeScene.store(0, std::memory_order_relaxed);
    h.frame();
    h.tapRect(L::railItem(2));
    h.tapRect(L::railItem(3));
    CHECK(h.shell->popupDepth() == 0);
    hub.status.state.store(static_cast<std::int32_t>(base::capture::RecState::Idle), std::memory_order_release);
    h.frame();

    // Pads: SHIFT + pad only selects; an idle pad records; a busy take keeps its track; its own pad drops it.
    h.press(hal::Control::Shift);
    h.cmds.clear();
    h.press(hal::Control::Pad5);
    h.release(hal::Control::Shift);
    CHECK(h.countCmd("sampling.record") == 0);
    CHECK(h.countCmd("sampling.drop") == 0);

    h.shell->selectTrack(1);
    h.cmds.clear();
    h.press(hal::Control::Pad2);
    CHECK(h.countCmd("sampling.record") == 1);

    hub.status.state.store(static_cast<std::int32_t>(base::capture::RecState::Recording), std::memory_order_release);
    hub.status.takeTrack.store(1, std::memory_order_relaxed); // track 2
    hub.status.takeScene.store(0, std::memory_order_relaxed);
    h.shell->selectTrack(3);
    h.press(hal::Control::Pad4);
    CHECK(h.shell->state().selectedTrack == 2);

    h.cmds.clear();
    h.press(hal::Control::Pad2);
    CHECK(h.countCmd("sampling.drop") == 1);

    // Leave guard: an unsaved take on the current track asks first; without one BACK leaves for the track menu.
    hub.status.state.store(static_cast<std::int32_t>(base::capture::RecState::Idle), std::memory_order_release);
    sv.unsaved = 1u << 0;
    h.frame();
    h.shell->selectTrack(1);
    h.shell->back();
    CHECK(h.shell->popupDepth() == 1);
    h.shell->back(); // close the discard question
    h.frame();
    sv.unsaved = 0;
    h.shell->back();
    h.frame();
    CHECK(h.shell->current().id == "track.menu");
}

// ---------------------------------------------------------------------------------------------------------------------
// 3. SEQUENCE: bars, steps, targets, locks, SHIFT area, touch swipe, hold, bottom row, exit.
// ---------------------------------------------------------------------------------------------------------------------
TEST_CASE("COV3 sequence: grid/bars/steps/locks/shift/touch/clear/quantize", "[gui][cov3][sequence]")
{
    GuiHarness h;

    // Null sequence view: the empty 16-step pattern.
    REQUIRE(h.shell->open("track.sequence"));
    h.frame(2);
    CHECK(h.hasText("BAR 1/1"));
    h.shell->back();
    h.frame();

    gui::screens::SequenceView sv{};
    sv.length = 64;
    sv.cells[0].kind = gui::StepKind::Full;
    sv.cells[0].retrigCount = 3;
    sv.cells[0].locked = true;
    sv.cells[1].kind = gui::StepKind::Half;
    sv.cells[2].kind = gui::StepKind::Param;
    sv.playStep = 1;
    sv.playFraction = 0.25f;
    h.views["sequence"] = &sv;
    REQUIRE(h.shell->open("track.sequence"));
    h.frame(2);

    // 64 steps = four bars; a muted track and a retrigger count > 1 draw their branches.
    h.shell->state().tracks[0].muted = true;
    h.frame();
    CHECK(h.hasText("BAR 1/4"));
    CHECK(h.hasText("\xC3\x97"
                    "3"));
    h.shell->state().tracks[0].muted = false;

    // Playing with FOLLOW syncs shownBar to the playhead.
    h.shell->state().playing = true;
    h.shell->state().sequenceFollow = true;
    sv.playStep = 33; // bar 3
    h.frame();
    CHECK(h.shell->state().shownBar == 2);
    CHECK(h.hasText("BAR 3/4"));
    CHECK(h.hasText("FOLLOW ON"));

    // BAR keys, and the clamp past a shorter pattern.
    h.shell->state().sequenceFollow = false;
    h.shell->state().playing = false;
    h.press(hal::Control::Bar1);
    h.frame();
    CHECK(h.shell->state().shownBar == 0);
    h.press(hal::Control::Bar4);
    h.frame();
    CHECK(h.shell->state().shownBar == 3);
    sv.length = 32;
    h.press(hal::Control::Bar4);
    h.frame();
    CHECK(h.shell->state().shownBar == 3); // unchanged: past the pattern
    CHECK(h.hasText("BAR 2/2"));           // the shown bar clamps to the last one
    sv.length = 64;
    h.press(hal::Control::Bar1);
    h.frame();
    CHECK(h.shell->state().shownBar == 0);

    // A step key press/release toggles the target; a stray release is ignored.
    h.press(hal::Control::Step3);
    h.release(hal::Control::Step3);
    h.frame();
    CHECK(h.shell->body()->dirty(h.now));
    const std::string targetText{h.stripCol(0).valueText};
    CHECK_FALSE(targetText.empty());
    h.release(hal::Control::Step5);
    h.frame();
    CHECK(std::string(h.stripCol(0).valueText) == targetText);

    // Flash phases (2 Hz) keep the body dirty.
    h.frameAt(h.now + 100.0);
    h.frameAt(h.now + 500.0);
    CHECK(h.shell->body()->dirty(h.now));

    // Back to no targets.
    h.press(hal::Control::Step3);
    h.release(hal::Control::Step3);
    h.frame();

    // Hold + turn writes the held step's lock; the release does not toggle the target (UID-759).
    h.press(hal::Control::Step2);
    h.turn(hal::Control::Knob1, 1);
    h.release(hal::Control::Step2);
    h.frame();
    const auto scope = h.shell->state().trackScope();
    h.values.set("pattern.length", scope, 64.0f);
    float locked = 0.0f;
    REQUIRE(h.values.lockOf("seq.offset", scope, 2, locked));
    CHECK(locked == Catch::Approx(1.0f));
    CHECK(h.values.hasLock("seq.offset", scope, 2));
    CHECK(h.stripCol(0).valueText.empty());

    // Two targets with different locks show the em dash; equal locks show the value.
    h.press(hal::Control::Step2);
    h.release(hal::Control::Step2);
    h.press(hal::Control::Step3);
    h.release(hal::Control::Step3);
    h.frame();
    h.values.setLock("seq.offset", scope, 2, 5.0f);
    h.frame();
    CHECK(std::string(h.stripCol(0).valueText) == "\xE2\x80\x94");
    h.values.setLock("seq.offset", scope, 3, 5.0f);
    h.frame();
    CHECK(std::string(h.stripCol(0).valueText) != "\xE2\x80\x94");
    CHECK_FALSE(h.stripCol(0).valueText.empty());

    // Turning columns 1-3 writes locks on every target.
    h.turn(hal::Control::Knob1, 1);
    float v2 = 0.0f;
    float v3 = 0.0f;
    CHECK(h.values.lockOf("seq.offset", scope, 2, v2));
    CHECK(h.values.lockOf("seq.offset", scope, 3, v3));
    h.turn(hal::Control::Knob2, 1);
    CHECK(h.values.lockOf("seq.retriggerCount", scope, 2, v2));
    CHECK(h.values.lockOf("seq.retriggerCount", scope, 3, v3));
    h.turn(hal::Control::Knob3, 1);
    CHECK(h.values.lockOf("seq.retriggerSpeed", scope, 2, v2));
    CHECK(h.values.lockOf("seq.retriggerSpeed", scope, 3, v3));

    // Unshifted Knob 4 emits seq.shift (shiftArea=0 gives b=0,c=1; shiftArea=1 gives b=-1).
    h.cmds.clear();
    h.values.set("seq.shiftArea", scope, 0.0f);
    h.knob(4, 1);
    REQUIRE(h.countCmd("seq.shift") == 1);
    CHECK(h.lastCmd("seq.shift").b == 0);
    CHECK(h.lastCmd("seq.shift").c == 1);
    h.cmds.clear();
    h.values.set("seq.shiftArea", scope, 1.0f);
    h.knob(4, -1);
    REQUIRE(h.countCmd("seq.shift") == 1);
    CHECK(h.lastCmd("seq.shift").b == -1);

    // SHIFT + Knob 4 emits seq.setPhaseReset (a=1) and 0 seq.shift commands.
    h.cmds.clear();
    h.press(hal::Control::Shift);
    h.knob(4, 1);
    h.release(hal::Control::Shift);
    REQUIRE(h.countCmd("seq.setPhaseReset") == 1);
    CHECK(h.lastCmd("seq.setPhaseReset").a == 1);
    CHECK(h.countCmd("seq.shift") == 0);

    // Touch swipe over cells 5 -> 6 -> 7 -> 6 toggles each visited cell once; a tap toggles cell 8.
    const auto cell5 = gui::StepGrid::cell(5);
    const auto cell6 = gui::StepGrid::cell(6);
    const auto cell7 = gui::StepGrid::cell(7);
    const auto cell8 = gui::StepGrid::cell(8);
    auto centre = [](const gui::RectF& r) { return std::pair<float, float>{r.x + r.w * 0.5f, r.y + r.h * 0.5f}; };
    const auto [x5, y5] = centre(cell5);
    const auto [x6, y6] = centre(cell6);
    const auto [x7, y7] = centre(cell7);
    const auto [x8, y8] = centre(cell8);
    h.touch(x5, y5, gui::touch::kDown);
    h.touch(x6, y6, gui::touch::kDrag);
    h.touch(x7, y7, gui::touch::kDrag);
    h.touch(x6, y6, gui::touch::kDrag); // revisit: no second toggle
    h.touch(x6, y6, gui::touch::kUp);
    h.frame();
    h.tap(x8, y8);
    CHECK(h.shell->body()->dirty(h.now));

    // Long press (>= 500 ms) holds the touched step; releasing while Step4 is physically held falls back to step 4.
    h.press(hal::Control::Step4);
    h.touch(x5, y5, gui::touch::kDown);
    h.frameAt(h.now + 600.0);
    CHECK(h.shell->state().stepHeld == 5);
    CHECK((h.shell->state().stepHeldMask & (1u << 4)) != 0);
    CHECK((h.shell->state().stepHeldMask & (1u << 3)) != 0);
    h.touch(x5, y5, gui::touch::kUp);
    h.frame();
    CHECK(h.shell->state().stepHeld == 4);
    h.release(hal::Control::Step4);
    h.frame();
    CHECK(h.shell->state().stepHeld == 0);

    // Bottom row: TRIGGER TYPE segments.
    h.tap(16.0f + 80.0f, 592.0f + 32.0f);
    CHECK(h.shell->state().stepEntry == 0);
    h.tap(16.0f + 240.0f, 592.0f + 32.0f);
    CHECK(h.shell->state().stepEntry == 1);
    h.tap(16.0f + 400.0f, 592.0f + 32.0f);
    CHECK(h.shell->state().stepEntry == 2);

    // CLEAR TRIGGERS asks the domain when the bar has triggers…
    h.press(hal::Control::Bar1);
    h.frame();
    h.cmds.clear();
    h.tap(752.0f + 124.0f, 592.0f + 32.0f);
    CHECK(h.countCmd("seq.confirmClear") == 1);

    // … and only toasts on an empty bar.
    gui::screens::SequenceView emptySv{};
    emptySv.length = 64;
    h.views["sequence"] = &emptySv;
    h.press(hal::Control::Bar2);
    h.frame();
    h.cmds.clear();
    h.tap(752.0f + 124.0f, 592.0f + 32.0f);
    CHECK(h.countCmd("seq.confirmClear") == 0);
    CHECK(h.hasText("No triggers"));

    // QUANTIZE, the Selector focus and push, and a tap outside the body.
    h.cmds.clear();
    h.tap(1016.0f + 124.0f, 592.0f + 32.0f);
    CHECK(h.countCmd("seq.quantize") == 1);
    h.turn(hal::Control::Selector, 1);
    h.press(hal::Control::SelectorPush);
    const auto screenId = h.shell->current().id;
    h.tap(640.0f, 20.0f);
    CHECK(h.shell->current().id == screenId);

    // An active long-press hold is released on screen exit (~SequenceBody).
    h.touch(x5, y5, gui::touch::kDown);
    h.frameAt(h.now + 600.0);
    CHECK(h.shell->state().stepHeldMask != 0);
    h.shell->back();
    h.frame();
    CHECK(h.shell->state().stepHeldMask == 0);
    CHECK(h.shell->state().stepHeld == 0);
    h.values.clearLock("seq.offset", h.shell->state().trackScope(), 2);
    CHECK_FALSE(h.values.hasLock("seq.offset", h.shell->state().trackScope(), 2));
}

// ---------------------------------------------------------------------------------------------------------------------
// 4. TOUCH STRIP SETTING: places and formatting, contact, knobs, rail, ListPopup, outside tap.
// ---------------------------------------------------------------------------------------------------------------------
TEST_CASE("COV3 touchstrip: places/formatting/contact/knobs/rail/list", "[gui][cov3][touchstrip]")
{
    GuiHarness h;
    gui::screens::touchstrip::TouchStripView tv{};
    h.views["utility.touchStrip"] = &tv;

    auto& u1 = tv.user[0];
    u1[0].target = "playback.pitch";
    u1[0].path = "PLAYBACK PITCH";
    u1[0].kind = 0;
    u1[1].target = "playback.loop"; // empty path: the target is the label
    u1[1].kind = 0;
    u1[2].target = "clap.track.1";
    u1[2].path = "PLUGIN GAIN";
    u1[2].kind = 1;
    u1[2].minValue = 0.0;
    u1[2].maxValue = 10.0;
    u1[2].unit = "dB";
    u1[3].target = "clap.fx.1";
    u1[3].path = "FX CUTOFF";
    u1[3].kind = 2;
    u1[3].minValue = 0.0;
    u1[3].maxValue = 200.0;
    u1[3].unit = "Hz";
    u1[4].target = "clap.fx.2";
    u1[4].path = "FX STEPS";
    u1[4].kind = 2;
    u1[4].minValue = 0.0;
    u1[4].maxValue = 5.0;
    u1[4].stepped = true;
    u1[4].unit = "st";
    u1[5].target = "midi.cc.74";
    u1[5].path = "MIDI CC 74";
    u1[5].kind = 3;
    u1[5].ccNo = 74;
    u1[6].target = "clap.fx.3";
    u1[6].path = "FX FIXED";
    u1[6].kind = 2;
    u1[6].minValue = 1.0;
    u1[6].maxValue = 1.0;
    u1[7].target = "unknown.key"; // no catalogue row: treated as empty
    u1[7].path = "UNKNOWN";
    for (int i = 0; i < gui::screens::touchstrip::kPlaces; ++i)
        h.values.set("ribbon.userBottom", static_cast<std::uint16_t>(i), 0.5f);
    h.values.set("ribbon.userTop", 0, 0.5f);

    REQUIRE(h.shell->open("utility.touchStrip.user1"));
    h.frame(2);

    CHECK(h.hasText("7 of 8 assigned"));
    CHECK(h.hasText("PLAYBACK PITCH"));
    CHECK(h.hasText("playback.loop"));
    CHECK(h.hasText("5.00 dB"));
    CHECK(h.hasText("100.0 Hz"));
    CHECK(h.hasText("3 st"));
    CHECK(h.hasText("64"));
    CHECK(h.hasText("50 %"));
    CHECK(h.hasText("empty"));

    // The strip shows the focused place in the target's format.
    CHECK(std::string(h.stripCol(0).valueText) == "0.0 st");
    h.values.set("ribbon.userTop", 0, 1.0f);
    h.frame();
    CHECK(std::string(h.stripCol(1).valueText) == "+24.0 st");

    // Live contact keeps dirty() true for one frame after the release.
    tv.contact = true;
    tv.position = 64;
    h.frame();
    CHECK(h.shell->body()->dirty(h.now));
    tv.contact = false;
    CHECK(h.shell->body()->dirty(h.now)); // the last frame drew a finger
    h.frame();
    CHECK_FALSE(h.shell->body()->dirty(h.now));

    // Knobs 1/2: coarse, SHIFT fine, clamping and an inverted bottom > top.
    constexpr std::uint16_t place0 = 0;
    h.values.set("ribbon.userBottom", place0, 0.5f);
    h.values.set("ribbon.userTop", place0, 0.5f);
    h.frame();
    const float b0 = h.values.get("ribbon.userBottom", place0);
    h.knob(1, 1);
    const float b1 = h.values.get("ribbon.userBottom", place0);
    CHECK(b1 > b0);
    h.press(hal::Control::Shift);
    h.knob(1, 1);
    h.release(hal::Control::Shift);
    const float b2 = h.values.get("ribbon.userBottom", place0);
    CHECK((b2 - b1) < (b1 - b0));
    h.knob(2, 1);
    CHECK(h.values.get("ribbon.userTop", place0) > 0.5f);
    h.values.set("ribbon.userBottom", place0, 1.0f);
    h.frame();
    h.knob(1, 1);
    CHECK(h.values.get("ribbon.userBottom", place0) == Catch::Approx(1.0f));
    h.values.set("ribbon.userBottom", place0, 0.9f);
    h.values.set("ribbon.userTop", place0, 0.1f);
    h.frame();
    h.knob(1, -1);
    CHECK(h.values.get("ribbon.userBottom", place0) > h.values.get("ribbon.userTop", place0));

    // Walk all eight places; past place 1 the rotary reaches the rail DELETE and returns.
    h.shell->focus().focused = -1;
    for (int i = 0; i < 8; ++i)
        h.turn(hal::Control::Selector, 1);
    h.turn(hal::Control::Selector, 1); // clamped at place 8
    for (int i = 0; i < 8; ++i)
        h.turn(hal::Control::Selector, -1);
    CHECK(h.shell->focus().focused == 0); // past place 1: DELETE
    h.turn(hal::Control::Selector, 1);
    CHECK(h.shell->focus().focused == -1);

    // DELETE enabled on an assigned place: it names the place and asks first.
    h.cmds.clear();
    h.turn(hal::Control::Selector, -1);
    h.press(hal::Control::SelectorPush);
    CHECK(h.countCmd("ribbon.selectPlace") == 1);
    CHECK(h.lastCmd("ribbon.selectPlace").a == 0);
    CHECK(h.lastCmd("ribbon.selectPlace").b == 0);
    CHECK(h.shell->popupDepth() == 1);
    h.shell->back();
    h.frame();

    // DELETE disabled on an empty place: nothing happens.
    const auto saved = u1[0];
    u1[0] = {};
    h.frame();
    h.cmds.clear();
    h.turn(hal::Control::Selector, -1); // rail focus
    h.press(hal::Control::SelectorPush);
    CHECK(h.countCmd("ribbon.selectPlace") == 0);
    CHECK(h.shell->popupDepth() == 0);
    u1[0] = saved;
    h.frame();

    // SELECT PARAMETER through the ListPopup: NONE, catalogue, CLAP track/FX and MIDI extras.
    tv.targets = {{"playback.pitch", "PITCH", "PLAYBACK"}, {"playback.loop", "LOOP", "PLAYBACK"}};
    tv.extraTargets = {
        {"clap.track.42", "GAIN", "PLUGIN"}, {"clap.fx.7.1", "CUTOFF", "FX"}, {"midi.cc.74", "CC 74", "MIDI"}};
    h.shell->focus().focused = -1;

    u1[0].target = "playback.pitch";
    h.frame();
    h.press(hal::Control::SelectorPush);
    REQUIRE(h.shell->popupDepth() == 1);
    h.turn(hal::Control::Selector, -1); // focus NONE
    h.press(hal::Control::SelectorPush);
    CHECK(h.countCmd("ribbon.deleteItem") == 1);
    CHECK(h.lastCmd("ribbon.deleteItem").a == 0);
    h.frame();

    u1[0].target = "playback.loop";
    h.frame();
    h.press(hal::Control::SelectorPush);
    h.press(hal::Control::SelectorPush); // the focused current = LOOP
    CHECK(h.lastCmd("ribbon.assignItem").c == 1);
    h.frame();

    u1[0].target = "clap.track.42";
    h.frame();
    h.press(hal::Control::SelectorPush);
    h.press(hal::Control::SelectorPush);
    CHECK(h.lastCmd("ribbon.assignExtra").c == 0);
    h.frame();

    u1[0].target = "clap.fx.7.1";
    h.frame();
    h.press(hal::Control::SelectorPush);
    h.press(hal::Control::SelectorPush);
    CHECK(h.lastCmd("ribbon.assignExtra").c == 1);
    h.frame();

    u1[0].target = "midi.cc.74";
    h.frame();
    h.press(hal::Control::SelectorPush);
    h.press(hal::Control::SelectorPush);
    CHECK(h.lastCmd("ribbon.assignExtra").c == 2);
    h.frame();

    // Empty extras: the registered SELECT PARAMETER popup instead.
    tv.extraTargets.clear();
    h.frame();
    h.press(hal::Control::SelectorPush);
    REQUIRE(h.shell->popupDepth() == 1);
    CHECK(h.shell->topPopup()->stripTitle() == "SELECT PARAMETER \xC2\xB7 TRACK");
    h.shell->back();
    h.frame();

    // Outside touch ignored (the status row takes nothing here).
    h.cmds.clear();
    h.tap(100.0f, 20.0f);
    CHECK(h.cmds.empty());

    // USER2: an assigned place and an invalid kind (> 3 reads as empty).
    REQUIRE(h.shell->open("utility.touchStrip.user2"));
    h.frame(2);
    tv.user[1][0].target = "playback.pitch";
    tv.user[1][0].path = "PLAYBACK PITCH";
    tv.user[1][0].kind = 0;
    tv.user[1][1].target = "broken.kind";
    tv.user[1][1].path = "BROKEN";
    tv.user[1][1].kind = 4;
    h.values.set("ribbon.userBottom", 8, 0.5f);
    h.frame();
    CHECK(h.hasText("PLAYBACK PITCH"));
    CHECK(h.hasText("empty"));
    CHECK_FALSE(h.stripCol(0).disabled);
    h.turn(hal::Control::Selector, 1); // place 2: invalid kind
    h.frame();
    CHECK(h.stripCol(0).disabled);
}

// ---------------------------------------------------------------------------------------------------------------------
// 5. AMP ENVELOPE: handle rects, drags, auto zoom, modal rail, active handle, ghosts, playhead, track switch.
// ---------------------------------------------------------------------------------------------------------------------
TEST_CASE("COV3 amp envelope: handles/drag/auto-zoom/rail/ghost/playhead/modal", "[gui][cov3][ampenv]")
{
    GuiHarness h;
    const auto scope = h.shell->state().trackScope();
    h.values.set("env.attack", scope, 32.0f);
    h.values.set("env.hold", scope, 20.0f);
    h.values.set("env.release", scope, 30.0f);
    h.values.set("env.velocity", scope, 64.0f);
    h.values.set("env.attackCurve", scope, 1.0f);
    h.values.set("env.releaseCurve", scope, 1.0f);
    h.values.set("env.sync", 0, 0.0f);
    h.values.set("track.triggerMode", scope, 1.0f);
    h.values.set("ui.envAutoZoom", 0, 0.0f);
    REQUIRE(h.shell->open("track.menu"));
    h.frame();
    REQUIRE(h.shell->open("track.ampEnvelope"));
    h.frame(2);

    const gui::RectF graph{280, 188, 896, 464};
    const auto plot = gui::EnvelopeEditor::plotOf(graph);
    auto model = [&]
    {
        gui::EnvelopeModel m;
        const auto st = h.shell->state().trackScope();
        const bool sync = h.values.get("env.sync", 0) >= 0.5f;
        const double bpm = 120.0;
        const auto ia = ampenv::clampIndex(ampenv::EnvStage::Attack, h.values.get("env.attack", st));
        const auto ih = ampenv::clampIndex(ampenv::EnvStage::Hold, h.values.get("env.hold", st));
        const auto id = ampenv::clampIndex(ampenv::EnvStage::Attack, h.values.get("env.decay", st));
        const auto is = ampenv::clampIndex(ampenv::EnvStage::Attack, h.values.get("env.sustain", st));
        const auto ir = ampenv::clampIndex(ampenv::EnvStage::Release, h.values.get("env.release", st));
        m.sync = sync;
        m.attackS = ampenv::envSeconds(ampenv::EnvStage::Attack, ia, sync, bpm);
        m.holdInf = ampenv::isInfinite(ampenv::EnvStage::Hold, ih);
        m.releaseInf = ampenv::isInfinite(ampenv::EnvStage::Release, ir);
        m.holdS = m.holdInf ? 0.0f : ampenv::envSeconds(ampenv::EnvStage::Hold, ih, sync, bpm);
        m.decayS = id == 0 ? 0.0 : ampenv::envSecondsExact(ampenv::EnvStage::Release, id, sync, bpm);
        m.sustain01 = static_cast<float>(is) / 127.0f;
        m.releaseS = m.releaseInf ? 0.0f : ampenv::envSeconds(ampenv::EnvStage::Release, ir, sync, bpm);
        m.windowS = gui::EnvelopeEditor::fitWindow(m);
        return m;
    };
    auto refit = [&]
    {
        h.shell->selectTrack(2);
        h.frame();
        h.shell->selectTrack(1);
        h.frame();
    };

    // The exact fitted window and handle rects.
    {
        const auto m = model();
        const float fit = gui::EnvelopeEditor::fitWindow(m);
        CHECK(fit > 0.0f);
        const auto a = gui::EnvelopeEditor::handleRect(m, 0, graph);
        const auto d = gui::EnvelopeEditor::handleRect(m, 1, graph);
        const auto sr = gui::EnvelopeEditor::handleRect(m, 2, graph);
        const auto rr = gui::EnvelopeEditor::handleRect(m, 3, graph);
        CHECK(a.w == Catch::Approx(28.0f));
        CHECK(d.y == Catch::Approx(plot.y + 8.0f));
        CHECK(sr.y == Catch::Approx(plot.y + 8.0f));
        CHECK(rr.y == Catch::Approx(plot.bottom() - 36.0f));
        CHECK(graph.right() == Catch::Approx(1176.0f));
        REQUIRE(h.stripCol(0).spec != nullptr);
        CHECK(h.stripCol(0).spec->label == "ATTACK");
        REQUIRE(h.stripCol(1).spec != nullptr);
        CHECK(h.stripCol(1).spec->label == "DECAY");
        REQUIRE(h.stripCol(2).spec != nullptr);
        CHECK(h.stripCol(2).spec->label == "SUSTAIN");
        REQUIRE(h.stripCol(3).spec != nullptr);
        CHECK(h.stripCol(3).spec->label == "RELEASE");
        REQUIRE(h.stripCol(4).spec != nullptr);
        CHECK(h.stripCol(4).spec->label == "VELOCITY");
        REQUIRE(h.stripCol(5).spec != nullptr);
        CHECK(h.stripCol(5).spec->label == "TRIGGER MODE");
    }

    // Drag A right and up: ATTACK and VELOCITY follow.
    h.values.set("env.attack", scope, 0.0f);
    refit();
    {
        const auto m = model();
        const auto a = gui::EnvelopeEditor::handleRect(m, 0, graph);
        h.touch(a.x + 14.0f, a.y + 14.0f, gui::touch::kDown);
        h.touch(plot.right() - 10.0f, plot.y + 8.0f, gui::touch::kDrag);
        h.touch(plot.right() - 10.0f, plot.y + 8.0f, gui::touch::kUp);
        h.frame();
    }
    CHECK(h.values.get("env.attack", scope) > 0.0f);
    CHECK(h.values.get("env.velocity", scope) != Catch::Approx(64.0f));

    // Drag S/H (index 2 in AHR mode) past the plot's right edge: INFINITY (ATTACK back at the left keeps A and H
    // apart).
    h.values.set("env.attack", scope, 0.0f);
    refit();
    {
        const auto m = model();
        const auto hr = gui::EnvelopeEditor::handleRect(m, 2, graph);
        h.touch(hr.x + 14.0f, hr.y + 14.0f, gui::touch::kDown);
        h.touch(plot.right() + 40.0f, hr.y + 14.0f, gui::touch::kDrag);
        h.touch(plot.right() + 40.0f, hr.y + 14.0f, gui::touch::kUp);
        h.frame();
    }
    CHECK(h.values.get("env.hold", scope) == Catch::Approx(128.0f));

    // Drag R (index 3) past the right edge: INFINITY.
    refit();
    {
        const auto m = model();
        const auto rr = gui::EnvelopeEditor::handleRect(m, 3, graph);
        h.touch(rr.x + 14.0f, rr.y + 14.0f, gui::touch::kDown);
        h.touch(plot.right() + 40.0f, rr.y + 14.0f, gui::touch::kDrag);
        h.touch(plot.right() + 40.0f, rr.y + 14.0f, gui::touch::kUp);
        h.frame();
    }
    CHECK(h.values.get("env.release", scope) == Catch::Approx(128.0f));

    // AUTO ZOOM: dirty right away, then the refit waits 600 ms and animates (or jumps with reduce motion).
    h.values.set("env.attack", scope, 40.0f);
    h.values.set("ui.envAutoZoom", 0, 1.0f);
    h.frame();
    CHECK(h.shell->body()->dirty(h.now));
    const double changedAt = h.now;
    h.frameAt(changedAt + 700.0);
    CHECK(h.shell->body()->dirty(h.now));
    h.frame(10, 100.0);
    CHECK_FALSE(h.shell->body()->dirty(h.now));

    h.shell->state().reduceMotion = true;
    h.values.set("env.attack", scope, 44.0f);
    h.frame();
    const double changedAt2 = h.now;
    h.frameAt(changedAt2 + 700.0);
    h.frame(10, 100.0);
    CHECK_FALSE(h.shell->body()->dirty(h.now));
    h.shell->state().reduceMotion = false;
    h.values.set("ui.envAutoZoom", 0, 0.0f);
    h.frame();

    // Modal rail: SYNC toggles env.sync; SETTING opens env.setting; the Selector cycles the active handle.
    h.values.set("env.sync", 0, 0.0f);
    h.tapRect(gui::RectF{104, 428, 160, 104}); // SYNC
    CHECK(h.values.get("env.sync", 0) == Catch::Approx(1.0f));
    h.tapRect(gui::RectF{104, 308, 160, 104}); // SETTING (now includes HOLD)
    CHECK(h.shell->popupDepth() == 1);
    CHECK(h.hasText("HOLD"));
    h.shell->back();
    h.frame();
    h.shell->focus().focused = -1;
    h.turn(hal::Control::Selector, 1);
    h.turn(hal::Control::Selector, 1);
    h.turn(hal::Control::Selector, -3);
    h.press(hal::Control::SelectorPush);
    CHECK(h.shell->popupDepth() == 1);
    h.shell->back();
    h.frame();

    // Playhead: the track's last hit makes the dot ride the envelope (playing_ keeps dirty);
    // Feeds::poll() latches lastHitMs monotonically, so playing_ clears once time advances past window_.
    h.frame(10, 500.0);
    h.shell->state().tracks[0].lastHitMs = h.now - 100.0;
    h.frame();
    CHECK(h.shell->body()->dirty(h.now));
    h.frameAt(h.now + 1.0e6);
    CHECK_FALSE(h.shell->body()->dirty(h.now));

    // Step hold: the locked shape ghosts the held step's locks.
    h.press(hal::Control::Step1);
    h.values.setLock("env.attack", scope, 1, 10.0f);
    h.values.setLock("env.release", scope, 1, 20.0f);
    h.frame();
    float ghost = 0.0f;
    CHECK(h.values.lockOf("env.attack", scope, 1, ghost));
    CHECK(h.values.lockOf("env.release", scope, 1, ghost));
    h.release(hal::Control::Step1);
    h.frame();

    // Track switch re-fits at once, a tap inside the graph is kept, a tap outside the floating modal closes it.
    h.shell->selectTrack(2);
    h.frame();
    h.shell->selectTrack(1);
    h.frame();
    h.tap(plot.x + plot.w * 0.5f, plot.y + plot.h * 0.5f);
    h.tap(20.0f, 200.0f);
    h.frame();
    CHECK(h.shell->current().id == "track.menu");
}

// ---------------------------------------------------------------------------------------------------------------------
// 6. PLAYBACK: sample and playhead, edit bar, encoders, zoom rail, overview, flag drags, grid snap, locks.
// ---------------------------------------------------------------------------------------------------------------------
TEST_CASE("COV3 playback: sample/edit bar/encoders/zoom/drag/snap/locks", "[gui][cov3][playback]")
{
    GuiHarness h;
    gui::screens::SampleViews samples{};
    gui::screens::SliceView slices{};
    std::array<gui::WaveOverview::Level, 1> levels{};
    static constexpr std::array<float, 8> mins = {-1.0f, -0.8f, -0.6f, -0.4f, -0.6f, -0.8f, -0.4f, -0.2f};
    static constexpr std::array<float, 8> maxs = {1.0f, 0.8f, 0.6f, 0.4f, 0.6f, 0.8f, 0.4f, 0.2f};
    levels[0] = {mins.data(), maxs.data(), 8, 5512.5};
    gui::WaveOverview ov{};
    ov.levels = levels;
    ov.frames = 44100;
    samples.tracks[0].overview = &ov;
    samples.tracks[0].frames = 44100;
    samples.tracks[0].sampleRate = 44100.0;
    samples.tracks[0].name = "KICK";
    std::array<std::int64_t, 5> starts = {0, 8820, 17640, 26460, 35280};
    slices.gridCount = 5;
    slices.starts = starts;
    slices.customPoints = true;
    h.views["samples"] = &samples;
    h.views["slices"] = &slices;
    REQUIRE(h.shell->open("track.playback"));
    h.frame(2);

    const auto scope = h.shell->state().trackScope();
    h.values.set("playback.start", scope, 0.0f);
    h.values.set("playback.loopStart", scope, 0.0f);
    h.values.set("playback.length", scope, 44100.0f);
    h.values.set("playback.loop", scope, 0.0f);
    h.values.set("playback.pitch", scope, 0.0f);
    h.values.set("playback.gridSnap", scope, 0.0f);
    h.frame();

    // Playhead from the feeds keeps the body dirty.
    h.supplyPlayhead(1, 0.25f);
    h.frame();
    CHECK(h.shell->feeds().position(1) == Catch::Approx(0.25f));
    CHECK(h.shell->body()->dirty(h.now));

    // Edit bar buttons.
    auto editRect = [](int i)
    { return gui::RectF{192.0f + 216.0f * static_cast<float>(i), L::contentTop, 208.0f, 40.0f}; };
    h.cmds.clear();
    for (int i = 0; i < 5; ++i)
        h.tapRect(editRect(i));
    CHECK(h.countCmd("sample.trim") == 1);
    CHECK(h.countCmd("sample.normalize") == 1);
    CHECK(h.countCmd("sample.fadeIn") == 1);
    CHECK(h.countCmd("sample.fadeOut") == 1);
    CHECK(h.countCmd("sample.reverse") == 1);

    // Encoders 1-6, coarse and SHIFT fine.
    h.knob(1, 1);
    CHECK(h.values.get("playback.pitch", scope) == Catch::Approx(1.0f));
    h.press(hal::Control::Shift);
    h.knob(1, 1);
    h.release(hal::Control::Shift);
    CHECK(h.values.get("playback.pitch", scope) == Catch::Approx(1.1f));
    h.knob(2, 1);
    CHECK(h.values.get("playback.start", scope) == Catch::Approx(441.0f));
    h.knob(3, 1);
    CHECK(h.values.get("playback.loopStart", scope) == Catch::Approx(441.0f));
    h.knob(4, 1);
    CHECK(h.values.get("playback.length", scope) == Catch::Approx(44541.0f));
    h.knob(5, 1);
    CHECK(h.values.get("playback.loop", scope) == Catch::Approx(1.0f));
    h.knob(6, 1);
    CHECK(h.values.get("track.triggerMode", scope) == Catch::Approx(1.0f));

    // Flag drags: S top half, L bottom half (LOOP on), E bottom half.
    h.values.set("playback.start", scope, 0.0f);
    h.values.set("playback.loopStart", scope, 0.0f);
    h.values.set("playback.length", scope, 44100.0f);
    h.values.set("playback.loop", scope, 1.0f);
    h.frame();
    constexpr auto editor = gui::WaveformEditor::kPlaybackEditor;
    constexpr gui::RectF plot{editor.x + 8.0f, editor.y, editor.w - 16.0f, editor.h};
    auto playModel = [&]
    {
        gui::WaveformModel m;
        m.frames = 44100;
        const auto sc = h.shell->state().trackScope();
        m.start = std::clamp<std::int64_t>(static_cast<std::int64_t>(h.values.get("playback.start", sc)), 0, m.frames);
        m.loopStart = std::max(m.start, static_cast<std::int64_t>(h.values.get("playback.loopStart", sc)));
        m.end = std::clamp<std::int64_t>(m.start + static_cast<std::int64_t>(h.values.get("playback.length", sc)),
                                         m.start, m.frames);
        if (m.end <= m.start)
            m.end = m.frames;
        m.loopStart = std::min(m.loopStart, std::max<std::int64_t>(m.start, m.end - 1));
        m.loop = h.values.get("playback.loop", sc) >= 0.5f;
        return m;
    };
    {
        const auto m = playModel();
        const float xs = gui::WaveformEditor::xOf(m, plot, m.start);
        h.touch(xs + 12.0f, plot.y + 20.0f, gui::touch::kDown);
        h.touch(xs + 120.0f, plot.y + 20.0f, gui::touch::kDrag);
        h.touch(xs + 120.0f, plot.y + 20.0f, gui::touch::kUp);
        h.frame();
    }
    CHECK(h.values.get("playback.start", scope) > 0.0f);
    {
        const auto m = playModel();
        const float xl = gui::WaveformEditor::xOf(m, plot, m.loopStart);
        h.touch(xl + 12.0f, plot.bottom() - 20.0f, gui::touch::kDown);
        h.touch(xl + 80.0f, plot.bottom() - 20.0f, gui::touch::kDrag);
        h.touch(xl + 80.0f, plot.bottom() - 20.0f, gui::touch::kUp);
        h.frame();
    }
    CHECK(h.values.get("playback.loopStart", scope) > h.values.get("playback.start", scope));
    {
        const auto m = playModel();
        const float xe = gui::WaveformEditor::xOf(m, plot, m.end);
        h.touch(xe - 12.0f, plot.bottom() - 20.0f, gui::touch::kDown);
        h.touch(xe - 120.0f, plot.bottom() - 20.0f, gui::touch::kDrag);
        h.touch(xe - 120.0f, plot.bottom() - 20.0f, gui::touch::kUp);
        h.frame();
    }
    CHECK(h.values.get("playback.length", scope) < 44100.0f);

    // GRID SNAP with moved points snaps to a point; without points it snaps to the equal grid.
    h.values.set("playback.gridSnap", scope, 1.0f);
    h.values.set("playback.start", scope, 0.0f);
    h.values.set("playback.loopStart", scope, 0.0f);
    h.values.set("playback.length", scope, 44100.0f);
    h.frame();
    {
        const auto m = playModel();
        const float target = plot.x + plot.w * (9000.0f / 44100.0f);
        const float xs = gui::WaveformEditor::xOf(m, plot, m.start);
        h.touch(xs + 12.0f, plot.y + 20.0f, gui::touch::kDown);
        h.touch(target, plot.y + 20.0f, gui::touch::kDrag);
        h.touch(target, plot.y + 20.0f, gui::touch::kUp);
        h.frame();
    }
    CHECK(h.values.get("playback.start", scope) == Catch::Approx(8820.0f));
    slices.customPoints = false;
    h.values.set("playback.start", scope, 0.0f);
    h.frame();
    {
        const auto m = playModel();
        const float target = plot.x + plot.w * (9000.0f / 44100.0f);
        const float xs = gui::WaveformEditor::xOf(m, plot, m.start);
        h.touch(xs + 12.0f, plot.y + 20.0f, gui::touch::kDown);
        h.touch(target, plot.y + 20.0f, gui::touch::kDrag);
        h.touch(target, plot.y + 20.0f, gui::touch::kUp);
        h.frame();
    }
    CHECK(h.values.get("playback.start", scope) == Catch::Approx(8820.0f));

    // Step-hold ghosts for the three cursors.
    h.press(hal::Control::Step1);
    h.values.setLock("playback.start", scope, 1, 100.0f);
    h.values.setLock("playback.loopStart", scope, 1, 200.0f);
    h.values.setLock("playback.length", scope, 1, 300.0f);
    h.frame();
    float ghost = 0.0f;
    CHECK(h.values.lockOf("playback.start", scope, 1, ghost));
    CHECK(h.values.lockOf("playback.loopStart", scope, 1, ghost));
    CHECK(h.values.lockOf("playback.length", scope, 1, ghost));
    h.release(hal::Control::Step1);
    h.frame();

    // LENGTH 0 falls back to the sample end.
    h.values.set("playback.length", scope, 0.0f);
    h.frame();

    // Rail REVERSE: a plain tap toggles playback.reverse; with SHIFT it opens EDIT SAMPLE.
    h.values.set("playback.reverse", scope, 0.0f);
    h.tapRect(L::railItem(2));
    CHECK(h.values.get("playback.reverse", scope) == Catch::Approx(1.0f));
    h.press(hal::Control::Shift);
    h.tapRect(L::railItem(2));
    h.release(hal::Control::Shift);
    CHECK(h.shell->popupDepth() == 1);
    h.shell->back();
    h.frame();

    // Selector: horizontal zoom, SHIFT vertical zoom; the zoom rail (+ / - with and without SHIFT); the overview jump.
    h.shell->focus().focused = -1;
    h.turn(hal::Control::Selector, 1);
    h.press(hal::Control::Shift);
    h.turn(hal::Control::Selector, 1);
    h.release(hal::Control::Shift);
    const auto zr = gui::WaveformEditor::kPlaybackZoomRail;
    h.tap(zr.x + zr.w * 0.5f, zr.y + zr.h * 0.25f);
    h.tap(zr.x + zr.w * 0.5f, zr.y + zr.h * 0.75f);
    h.press(hal::Control::Shift);
    h.tap(zr.x + zr.w * 0.5f, zr.y + zr.h * 0.25f);
    h.tap(zr.x + zr.w * 0.5f, zr.y + zr.h * 0.75f);
    h.release(hal::Control::Shift);
    const auto ovr = gui::WaveformEditor::kOverview;
    h.tap(ovr.x + ovr.w * 0.5f, ovr.y + ovr.h * 0.5f);

    // Empty sample: the edit bar draws disabled and a tap emits nothing.
    samples.tracks[0] = {};
    h.frame();
    h.cmds.clear();
    h.tapRect(editRect(0));
    CHECK(h.cmds.empty());
}

// ---------------------------------------------------------------------------------------------------------------------
// 7. SET SLICE: empty and loaded views, rail add/delete/grid, strip turns, pad select, zoom, editor taps.
// ---------------------------------------------------------------------------------------------------------------------
TEST_CASE("COV3 set slice: empty/loaded/rail/strip/pad/zoom", "[gui][cov3][setslice]")
{
    GuiHarness h;
    gui::screens::SampleViews samples{};
    gui::screens::SliceView slices{};
    h.views["samples"] = &samples;
    h.views["slices"] = &slices;
    REQUIRE(h.shell->open("track.playback.setSlice"));
    h.frame(2);

    // Empty sample: nothing dirty, SLICE No. enabled with 1, every other column disabled, taps/turns safe.
    CHECK_FALSE(h.shell->body()->dirty(h.now));
    CHECK_FALSE(h.stripCol(0).disabled);
    CHECK(std::string(h.stripCol(0).valueText) == "1");
    CHECK(h.stripCol(1).disabled);
    h.tap(400.0f, 300.0f);
    for (int k = 1; k <= 6; ++k)
        h.knob(k, 1);
    CHECK(h.stripCol(0).disabled == false);

    // Loaded sample with 20 slices.
    std::array<gui::WaveOverview::Level, 1> levels{};
    static constexpr std::array<float, 8> mins = {-1.0f, -0.8f, -0.6f, -0.4f, -0.6f, -0.8f, -0.4f, -0.2f};
    static constexpr std::array<float, 8> maxs = {1.0f, 0.8f, 0.6f, 0.4f, 0.6f, 0.8f, 0.4f, 0.2f};
    levels[0] = {mins.data(), maxs.data(), 8, 5512.5};
    gui::WaveOverview ov{};
    ov.levels = levels;
    ov.frames = 44100;
    samples.tracks[0].overview = &ov;
    samples.tracks[0].frames = 44100;
    samples.tracks[0].sampleRate = 44100.0;
    std::vector<std::int64_t> starts;
    starts.reserve(64);
    for (int i = 0; i < 20; ++i)
        starts.push_back(static_cast<std::int64_t>(i) * 2205);
    slices.starts = starts;
    slices.gridCount = 20;
    slices.area = 0;
    slices.edited = 0x5;
    slices.deletable = 1u << 1; // slice 2 (0-based 1)
    slices.canAdd = true;
    slices.colours[0] = 3;
    h.frame();

    // Playhead keeps it dirty.
    h.supplyPlayhead(1, 0.5f);
    h.frame();
    CHECK(h.shell->body()->dirty(h.now));

    // SHIFT + ADD SLICE = AUTO SLICE (sensitivity 50).
    h.cmds.clear();
    h.press(hal::Control::Shift);
    h.tapRect(L::railItem(0));
    h.release(hal::Control::Shift);
    REQUIRE(h.countCmd("slice.auto") == 1);
    CHECK(h.lastCmd("slice.auto").c == 50);

    // ADD SLICE, then the domain's new point makes the selection advance to slice 2.
    h.cmds.clear();
    h.tapRect(L::railItem(0));
    REQUIRE(h.countCmd("slice.add") == 1);
    CHECK(h.lastCmd("slice.add").b == 0);
    starts.push_back(44100);
    slices.starts = starts;
    h.frame();
    CHECK(std::string(h.stripCol(0).valueText) == "2");

    // DELETE SLICE on the deletable slice 2 returns to slice 1; slice 1 is disabled.
    h.cmds.clear();
    h.tapRect(L::railItem(1));
    REQUIRE(h.countCmd("slice.delete") == 1);
    CHECK(h.lastCmd("slice.delete").b == 1);
    h.frame();
    CHECK(std::string(h.stripCol(0).valueText) == "1");
    h.cmds.clear();
    h.tapRect(L::railItem(1));
    CHECK(h.countCmd("slice.delete") == 0);

    // GRID SLICE opens slice.grid.
    h.tapRect(L::railItem(2));
    CHECK(h.shell->popupDepth() == 1);
    h.shell->back();
    h.frame();

    // Strip turns: Knob1 selects, Knob2 moves coarse / SHIFT fine, Knob3 (START) moves coarse / SHIFT fine, Knob4 (END)
    // stays read-only, Knob5 AREA, Knob6 colour wraps.
    h.knob(1, 1);
    h.frame();
    CHECK(std::string(h.stripCol(0).valueText) == "2");
    h.cmds.clear();
    h.knob(2, 1);
    REQUIRE(h.countCmd("slice.move") == 1);
    h.cmds.clear();
    h.press(hal::Control::Shift);
    h.knob(2, 1);
    h.release(hal::Control::Shift);
    REQUIRE(h.countCmd("slice.moveFine") == 1);
    h.cmds.clear();
    CHECK_FALSE(h.stripCol(2).readOnly);
    h.knob(3, 1);
    REQUIRE(h.countCmd("slice.move") == 1);
    CHECK(h.lastCmd("slice.move").b == 1);
    h.cmds.clear();
    h.press(hal::Control::Shift);
    h.knob(3, 1);
    h.release(hal::Control::Shift);
    REQUIRE(h.countCmd("slice.moveFine") == 1);
    CHECK(h.lastCmd("slice.moveFine").b == 1);
    h.cmds.clear();
    CHECK(h.stripCol(3).readOnly);
    h.knob(4, 1);
    CHECK(h.cmds.empty());
    h.cmds.clear();

    // Slice 1: Knob3 (START) unlocked (slice.move / slice.moveFine), Knob4 (END) read-only, DELETE disabled.
    h.knob(1, -1);
    h.frame();
    CHECK(std::string(h.stripCol(0).valueText) == "1");
    CHECK_FALSE(h.stripCol(2).readOnly);
    CHECK(h.stripCol(3).readOnly);
    h.cmds.clear();
    h.knob(3, 1);
    REQUIRE(h.countCmd("slice.move") == 1);
    CHECK(h.lastCmd("slice.move").b == 0);
    h.cmds.clear();
    h.press(hal::Control::Shift);
    h.knob(3, 1);
    h.release(hal::Control::Shift);
    REQUIRE(h.countCmd("slice.moveFine") == 1);
    CHECK(h.lastCmd("slice.moveFine").b == 0);
    h.cmds.clear();
    h.knob(4, 1);
    CHECK(h.cmds.empty());
    h.cmds.clear();
    h.tapRect(L::railItem(1));
    CHECK(h.countCmd("slice.delete") == 0);
    h.cmds.clear();
    h.knob(1, 1);
    h.frame();
    h.cmds.clear();
    h.knob(5, 1);
    REQUIRE(h.countCmd("slice.area") == 1);
    CHECK(h.lastCmd("slice.area").b == 1);
    slices.colours[16] = 15;
    h.frame();
    h.cmds.clear();
    h.knob(6, 1);
    REQUIRE(h.countCmd("slice.setColour") == 1);
    CHECK(h.lastCmd("slice.setColour").c == 0);
    slices.colours[16] = 0;
    h.frame();
    h.cmds.clear();
    h.knob(6, -1);
    REQUIRE(h.countCmd("slice.setColour") == 1);
    CHECK(h.lastCmd("slice.setColour").c == 15);

    // A pad hit (lastPadSlice + lastHitMs) selects slice 5 and dirtied the frame.
    slices.lastPadSlice = 4;
    slices.lastHitMs = h.now + 10.0;
    CHECK(h.shell->body()->dirty(h.now));
    h.frame();
    CHECK(std::string(h.stripCol(0).valueText) == "5");

    // An editor tap selects the slice under the point.
    {
        gui::WaveformModel m;
        m.frames = 44100;
        m.end = 44100;
        m.gridCount = 0;
        m.slices = static_cast<int>(starts.size());
        m.currentSlice = 1;
        m.slicePoints = starts;
        const auto plot = gui::RectF{gui::WaveformEditor::kEditor.x + 8.0f, gui::WaveformEditor::kEditor.y,
                                     gui::WaveformEditor::kEditor.w - 16.0f, gui::WaveformEditor::kEditor.h};
        const float x = plot.x + plot.w * 0.5f;
        h.tap(x, plot.y + plot.h * 0.5f);
        const std::int64_t f = gui::WaveformEditor::frameAt(m, plot, x);
        int expected = 0;
        for (int k = static_cast<int>(starts.size()) - 1; k >= 0; --k)
            if (f >= starts[static_cast<std::size_t>(k)])
            {
                expected = k;
                break;
            }
        CHECK(std::string(h.stripCol(0).valueText) == std::to_string(expected + 1));
    }

    // Selector zooms horizontally; SHIFT zooms vertically; the overview moves the window; an editor drag is safe.
    h.turn(hal::Control::Selector, 1);
    h.press(hal::Control::Shift);
    h.turn(hal::Control::Selector, 1);
    h.release(hal::Control::Shift);
    const auto ovr = gui::WaveformEditor::kOverview;
    h.tap(ovr.x + ovr.w * 0.5f, ovr.y + ovr.h * 0.5f);
    h.touch(500.0f, 300.0f, gui::touch::kDown);
    h.touch(560.0f, 320.0f, gui::touch::kDrag);
    h.touch(560.0f, 320.0f, gui::touch::kUp);
    h.frame();
    CHECK(h.shell->current().id == "track.playback.setSlice");
}
