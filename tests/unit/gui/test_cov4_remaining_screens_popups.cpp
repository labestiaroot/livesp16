// PR-COV-4 Pass 2 QA — Worker 2:
// Comprehensive headless GUI coverage and Pass 1 (commit 512bcd22) regression tests for:
//   - src/gui/screens/output/OutputScreen.cpp
//   - src/gui/screens/effects/EffectPanelInput.cpp
//   - src/gui/screens/effects/EffectPanelPaint.cpp
//   - src/gui/screens/bpmquantize/BpmQuantizeScreen.cpp
//   - src/gui/screens/browse/BrowseScreen.cpp
//   - src/gui/popups/CopyTargetPopup.cpp
//   - src/gui/screens/home/HomeScreen.cpp
//   - src/gui/screens/sampling/LiveSamplingScreen.cpp
//   - src/gui/core/ShellPopups.cpp
//   - src/gui/screens/mixer/Afs.cpp
//   - src/gui/screens/lfo/LfoScreen.cpp
//   - src/gui/screens/miditrack/MidiTrackScreen.cpp
//   - src/gui/widgets/EffectIcon.cpp
//   - src/gui/widgets/SettingPopup.cpp
// Plus explicit regressions for the 5 GUI fixes in commit 512bcd22:
//   1. ProjectScreen Progress* cancel without UAF
//   2. TrackMenuInput rename command lifetime
//   3. ControllerPages touch offset >= kVisible
//   4. ControllerPages fixFocus() with empty list
//   5. RingView::update() jump (from > done_) and rewind (now_ < done_)

#include "base/rt/CaptureHub.h"
#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Popup.h"
#include "gui/core/Presets.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/popups/FxSelectView.h"
#include "gui/popups/InputSourcesView.h"
#include "gui/screens/Screens.h"
#include "gui/screens/bpmquantize/BpmQuantizeView.h"
#include "gui/screens/browse/BrowseView.h"
#include "gui/screens/controllers/ControllersView.h"
#include "gui/screens/effects/FxPluginView.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/screens/lfo/LfoView.h"
#include "gui/screens/mixer/Afs.h"
#include "gui/screens/mixer/MixerView.h"
#include "gui/screens/project/ProjectSource.h"
#include "gui/screens/sampling/SamplingView.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/BigValueField.h"
#include "gui/widgets/CcCard.h"
#include "gui/widgets/ChannelStrip.h"
#include "gui/widgets/Dialog.h"
#include "gui/widgets/EffectIcon.h"
#include "gui/widgets/GridPopup.h"
#include "gui/widgets/ListPopup.h"
#include "gui/widgets/ListTable.h"
#include "gui/widgets/Message.h"
#include "gui/widgets/PianoKeyboard.h"
#include "gui/widgets/Progress.h"
#include "gui/widgets/RingView.h"
#include "gui/widgets/SettingPopup.h"
#include "gui/widgets/Toast.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <utility>
#include <vector>

namespace
{
namespace L = gui::layout;
namespace ctrl = gui::screens::controllers;
using Kind = hal::ControlEvent::Kind;

// --- Formatting & spec helpers --------------------------------------------------------------------------------------

int fmtIntVal(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%ld", std::lround(v));
}

int fmtEnumAssign(const void*, float v, char* buf, int n) noexcept
{
    static constexpr std::string_view kModes[] = {"M + 6CH", "8CH"};
    const auto idx = static_cast<std::size_t>(std::clamp(static_cast<int>(std::lround(v)), 0, 1));
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%.*s", static_cast<int>(kModes[idx].size()),
                         kModes[idx].data());
}

int fmtEnumOut(const void*, float v, char* buf, int n) noexcept
{
    static constexpr std::string_view kLabels[] = {"--", "OUT1-2", "OUT3-4", "OUT5-6", "OUT7-8", "1", "2",
                                                   "3",  "4",      "5",      "6",      "7",      "8"};
    const auto idx = static_cast<std::size_t>(std::clamp(static_cast<int>(std::lround(v)), 0, 12));
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%.*s", static_cast<int>(kLabels[idx].size()),
                         kLabels[idx].data());
}

int fmtEnumCue(const void*, float v, char* buf, int n) noexcept
{
    static constexpr std::string_view kLabels[] = {"MASTER", "OUT1-2", "OUT3-4", "OUT5-6", "OUT7-8", "1", "2",
                                                   "3",      "4",      "5",      "6",      "7",      "8"};
    const auto idx = static_cast<std::size_t>(std::clamp(static_cast<int>(std::lround(v)), 0, 12));
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%.*s", static_cast<int>(kLabels[idx].size()),
                         kLabels[idx].data());
}

int fmtEnumSeg(const void*, float v, char* buf, int n) noexcept
{
    static constexpr std::string_view kLabels[] = {"LOW", "MID", "HIGH", "MAX"};
    const auto idx = static_cast<std::size_t>(std::clamp(static_cast<int>(std::lround(v)), 0, 3));
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%.*s", static_cast<int>(kLabels[idx].size()),
                         kLabels[idx].data());
}

int fmtEnumOnOff(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%s", v >= 0.5f ? "ON" : "OFF");
}

gui::ColumnSpec makeSpec(std::string_view label, gui::ColumnSpec::Kind kind, float lo, float hi, float coarse = 1.0f,
                         float fine = 0.1f, bool lockable = false, bool bipolar = false,
                         int (*format)(const void*, float, char*, int) noexcept = &fmtIntVal)
{
    gui::ColumnSpec s{};
    s.label = label;
    s.kind = kind;
    s.minValue = lo;
    s.maxValue = hi;
    s.coarseStep = coarse;
    s.fineStep = fine;
    s.lockable = lockable;
    s.bipolar = bipolar;
    s.format = format;
    return s;
}

// --- Self-contained ParamSource -------------------------------------------------------------------------------------

class Cov4ParamSource final : public gui::ParamSource
{
public:
    void addSpec(std::string_view key, gui::ColumnSpec sp) { specs_.insert_or_assign(std::string(key), sp); }

    void addAfsSpecs()
    {
        for (const auto& p : gui::screens::afsParams())
            addSpec(p.key, p.column);
    }

    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        const auto it = specs_.find(std::string(key));
        return it == specs_.end() ? nullptr : &it->second;
    }

    float get(std::string_view key, std::uint16_t scope) const override
    {
        const auto it = vals_.find({std::string(key), scope});
        if (it != vals_.end())
            return it->second;
        const auto sit = specs_.find(std::string(key));
        return sit != specs_.end() ? sit->second.minValue : 0.0f;
    }

    void set(std::string_view key, std::uint16_t scope, float value) override
    {
        const auto* sp = spec(key);
        vals_[{std::string(key), scope}] = sp != nullptr ? sp->clamp(value) : value;
    }

    bool lockOf(std::string_view key, std::uint16_t scope, int step, float& value) const override
    {
        const auto it = locks_.find({std::string(key), scope, step});
        if (it == locks_.end())
            return false;
        value = it->second;
        return true;
    }

    void setLock(std::string_view key, std::uint16_t scope, int step, float value) override
    {
        locks_[{std::string(key), scope, step}] = value;
    }

private:
    std::map<std::string, gui::ColumnSpec> specs_;
    std::map<std::pair<std::string, std::uint16_t>, float> vals_;
    std::map<std::tuple<std::string, std::uint16_t, int>, float> locks_;
};

// --- Event & DrawList helpers ---------------------------------------------------------------------------------------

std::int16_t toRawCoord(float canvasCoord) noexcept
{
    return static_cast<std::int16_t>(std::lround(canvasCoord / gui::touch::kToCanvas));
}

hal::ControlEvent makeRawTouchEv(std::int16_t rx, std::int16_t ry, std::int16_t phase) noexcept
{
    hal::ControlEvent ev{};
    ev.kind = Kind::Touch;
    ev.control = hal::Control::Screen;
    ev.x = rx;
    ev.y = ry;
    ev.value = phase;
    return ev;
}

hal::ControlEvent makeCanvasTouchEv(float cx, float cy, std::int16_t phase) noexcept
{
    return makeRawTouchEv(toRawCoord(cx), toRawCoord(cy), phase);
}

bool hasText(const gui::DrawList& dl, std::string_view wanted)
{
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == wanted)
            return true;
    return false;
}

bool hasTextContaining(const gui::DrawList& dl, std::string_view needle)
{
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd).find(needle) != std::string_view::npos)
            return true;
    return false;
}

bool hasImageCmd(const gui::DrawList& dl)
{
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Image)
            return true;
    return false;
}

float measureMono(gui::TextStyleId, std::string_view s)
{
    return static_cast<float>(s.size()) * 8.0f;
}

struct CmdLog
{
    std::string id;
    int a = 0;
    int b = 0;
    int c = 0;
};

bool hasCmd(const std::vector<CmdLog>& cmds, std::string_view id)
{
    return std::any_of(cmds.begin(), cmds.end(), [id](const CmdLog& x) { return x.id == id; });
}

bool hasCmdArgs(const std::vector<CmdLog>& cmds, std::string_view id, int a, int b = 0, int c = 0)
{
    return std::any_of(cmds.begin(), cmds.end(),
                       [id, a, b, c](const CmdLog& x) { return x.id == id && x.a == a && x.b == b && x.c == c; });
}

// --- Test Shell Rig -------------------------------------------------------------------------------------------------

struct Cov4Rig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    Cov4ParamSource params;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<CmdLog> cmds;
    std::function<bool(const gui::UiCommand&)> cmdHook;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 5000.0;

    explicit Cov4Rig(bool fullRegistry = true, gui::TextMeasure measure = &measureMono)
    {
        if (fullRegistry)
        {
            gui::screens::registerAll(screens, bodies);
            gui::screens::registerPopups(popups);
        }
        else
        {
            gui::screens::registerHome(screens, bodies);
        }
        gui::ShellConfig cfg{};
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &params;
        cfg.measure = std::move(measure);
        cfg.commands = [this](const gui::UiCommand& c)
        {
            cmds.push_back({std::string(c.id), c.a, c.b, c.c});
            return cmdHook ? cmdHook(c) : true;
        };
        cfg.views = [this](std::string_view name) -> const void*
        {
            const auto it = views.find(name);
            return it == views.end() ? nullptr : it->second;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
    }

    ~Cov4Rig() { shell.reset(); }
    Cov4Rig(const Cov4Rig&) = delete;
    Cov4Rig& operator=(const Cov4Rig&) = delete;

    void frame(int count = 2, double stepMs = 50.0)
    {
        for (int i = 0; i < count; ++i)
        {
            now += stepMs;
            dl.clear();
            shell->frame(dl, now);
        }
    }

    void press(hal::Control c, std::int16_t value = 1)
    {
        hal::ControlEvent ev{};
        ev.kind = Kind::Press;
        ev.control = c;
        ev.value = value;
        shell->dispatch(ev, now);
        frame(1);
    }

    void release(hal::Control c)
    {
        hal::ControlEvent ev{};
        ev.kind = Kind::Release;
        ev.control = c;
        ev.value = 0;
        shell->dispatch(ev, now);
        frame(1);
    }

    void turn(hal::Control c, int detents)
    {
        hal::ControlEvent ev{};
        ev.kind = Kind::Turn;
        ev.control = c;
        ev.value = static_cast<std::int16_t>(detents);
        shell->dispatch(ev, now);
        frame(1);
    }

    void selTurn(int detents) { turn(hal::Control::Selector, detents); }

    void selPush()
    {
        press(hal::Control::SelectorPush);
        release(hal::Control::SelectorPush);
    }

    void shiftSelPush()
    {
        press(hal::Control::Shift);
        selPush();
        release(hal::Control::Shift);
    }

    void tap(float cx, float cy)
    {
        shell->dispatch(makeCanvasTouchEv(cx, cy, gui::touch::kDown), now);
        shell->dispatch(makeCanvasTouchEv(cx, cy, gui::touch::kUp), now);
        frame(1);
    }

    void touchDown(float cx, float cy)
    {
        shell->dispatch(makeCanvasTouchEv(cx, cy, gui::touch::kDown), now);
        frame(1);
    }

    void touchDrag(float cx, float cy)
    {
        shell->dispatch(makeCanvasTouchEv(cx, cy, gui::touch::kDrag), now);
        frame(1);
    }

    void touchUp(float cx, float cy)
    {
        shell->dispatch(makeCanvasTouchEv(cx, cy, gui::touch::kUp), now);
        frame(1);
    }

    bool bodyHandleCanvas(float cx, float cy, std::int16_t phase = gui::touch::kDown)
    {
        REQUIRE(shell->body() != nullptr);
        gui::FocusState focus{};
        gui::TextMeasure m = &measureMono;
        gui::UiContext ctx{gui::theme::palette(), m, now, focus};
        return shell->body()->handle(makeCanvasTouchEv(cx, cy, phase), ctx);
    }

    bool bodyHandleEvent(const hal::ControlEvent& ev)
    {
        REQUIRE(shell->body() != nullptr);
        gui::FocusState focus{};
        gui::TextMeasure m = &measureMono;
        gui::UiContext ctx{gui::theme::palette(), m, now, focus};
        return shell->body()->handle(ev, ctx);
    }

    void confirmMsg(int buttonIndex)
    {
        auto* msg = dynamic_cast<gui::Message*>(shell->topPopup());
        REQUIRE(msg != nullptr);
        msg->press(buttonIndex);
        frame(1);
    }

    void finishDlg(int buttonIndex, std::string_view typed = {})
    {
        auto* dlg = dynamic_cast<gui::Dialog*>(shell->topPopup());
        REQUIRE(dlg != nullptr);
        if (! typed.empty())
            dlg->text(typed);
        dlg->finish(buttonIndex);
        frame(1);
    }

    void chooseList(int itemIndex)
    {
        auto* lst = dynamic_cast<gui::ListPopup*>(shell->topPopup());
        REQUIRE(lst != nullptr);
        int guard = 0;
        while (lst->focusedItem() != itemIndex && guard++ < 24)
            selTurn(lst->focusedItem() < itemIndex ? 1 : -1);
        REQUIRE(lst->focusedItem() == itemIndex);
        lst->choose();
        frame(1);
    }
};

// --- Minimal Fake ProjectSource for Progress* cancel regression -----------------------------------------------------

class CancelProjectSource final : public gui::screens::ProjectSource
{
public:
    std::vector<gui::screens::ProjectEntry> entries;
    std::string current = "Groove_01";
    int openCalls = 0;
    int cancelCalls = 0;
    std::function<void(float)> pendingProgress;
    std::function<void()> pendingComplete;

    std::vector<gui::screens::ProjectEntry> list(gui::screens::ProjectSort) override { return entries; }
    const std::string& currentName() const override { return current; }
    bool dirty() const override { return false; }
    bool hasFile() const override { return true; }
    bool exists(std::string_view) override { return false; }
    std::string validateName(std::string_view) const override { return {}; }
    void create(const std::string&, std::function<void(bool, std::string)> done) override { done(true, {}); }
    void open(const gui::screens::ProjectEntry&, std::function<void(float)> progress,
              std::function<void(bool, std::string, std::vector<std::string>)> done) override
    {
        openCalls += 1;
        pendingProgress = std::move(progress);
        pendingComplete = [done = std::move(done)] { done(false, "Cancelled", {}); };
    }
    void save(gui::screens::SaveTarget, const std::string&, std::function<void(float)>,
              std::function<void(bool, std::string)> done) override
    {
        done(true, {});
    }
    bool remove(const gui::screens::ProjectEntry&, std::string&) override { return true; }
    bool rename(const gui::screens::ProjectEntry&, const std::string&, std::string&) override { return true; }
    bool duplicate(const gui::screens::ProjectEntry&, std::string&) override { return true; }
    void cancel() override { cancelCalls += 1; }
    void poll() override
    {
        if (pendingProgress)
            pendingProgress(0.3f);
    }
};

// --- Minimal PresetSource for EffectPanel presetSource() coverage ---------------------------------------------------

class DummyPresetSource final : public gui::PresetSource
{
public:
    bool info(gui::PresetInfo& out) const override
    {
        out.target = "PLUGIN";
        out.name = "Warm";
        return true;
    }
    bool list(std::vector<gui::PresetItem>& out, std::uint64_t& token) override
    {
        out.push_back({"Warm", gui::PresetKind::User, true});
        token = 1u;
        return true;
    }
    std::string validateName(std::string_view) const override { return {}; }
    Saved save(std::uint64_t, const std::string&, bool, std::string&) override { return Saved::Done; }
    bool load(std::uint64_t, std::size_t, std::string&) override { return true; }
};

// --- Custom PopupWidget for ShellPopups tests -----------------------------------------------------------------------

class BoundModalPopup final : public gui::PopupWidget
{
public:
    explicit BoundModalPopup(bool swallow) noexcept : PopupWidget(gui::PopupSpec::Kind::Modal), swallow_(swallow) {}

    gui::RectF bounds() const noexcept override { return place(L::modalPanel); }
    void build(gui::DrawList& dl, const gui::UiContext& ctx) const override
    {
        dl.fill(bounds(), ctx.palette.surface2, 2.0f);
    }
    bool handle(const hal::ControlEvent& e, gui::UiContext&) override
    {
        if (e.control == hal::Control::Back && e.kind == Kind::Press)
        {
            cancel();
            return true;
        }
        if (hal::isKnob(e.control) && e.kind == Kind::Turn)
        {
            knobEvents += 1;
            return swallow_;
        }
        return false;
    }
    std::span<const gui::PopupBinding> bindings() const override { return kBindings; }
    bool swallowsEncoders() const override { return swallow_; }
    bool text(std::string_view utf8) override
    {
        lastText.assign(utf8);
        return true;
    }
    bool textKey(gui::TextKey k) override
    {
        lastKey = static_cast<int>(k);
        return true;
    }

    int knobEvents = 0;
    std::string lastText;
    int lastKey = -1;

private:
    static constexpr std::array<gui::PopupBinding, 1> kBindings{{{0, "track.volume"}}};
    bool swallow_;
};

void populateSampleList(std::string_view, std::vector<gui::ListItem>& out)
{
    out.push_back({"Alpha", "GROUP A", {}, 1, true});
    out.push_back({"Beta", "GROUP A", {}, 2, true});
    out.push_back({"Gamma", "GROUP B", {}, 3, true});
}

constexpr gui::ListSpec kBoundListSpec{"cov4.list", "BOUND LIST", &populateSampleList, {}, true, false, "test.enum"};
constexpr gui::ListSpec kBoundGridSpec{"cov4.grid", "BOUND GRID", &populateSampleList, {}, false, false, "test.enum"};
constexpr std::array<gui::PopupBinding, 1> kSpecBindings{{{0, "track.volume"}}};

constexpr float rackTileCX(int r1) noexcept
{
    const int col = (r1 - 1) % 4;
    return 28.0f + 132.0f * static_cast<float>(col) + 62.0f;
}

constexpr float rackTileCY(int r1) noexcept
{
    const int row = 3 - (r1 - 1) / 4;
    return 172.0f + 120.0f * static_cast<float>(row) + 56.0f;
}

constexpr float trackTileD2CX(int t1) noexcept
{
    const int col = (t1 - 1) % 4;
    return 588.0f + 168.0f * static_cast<float>(col) + 80.0f;
}

constexpr float trackTileD2CY(int t1) noexcept
{
    const int row = 3 - (t1 - 1) / 4;
    return 172.0f + 120.0f * static_cast<float>(row) + 56.0f;
}

constexpr float dualSceneCX(int idx0) noexcept
{
    const int col = idx0 % 4;
    return 112.0f + 128.0f * static_cast<float>(col) + 60.0f;
}

constexpr float dualSceneCY(int idx0) noexcept
{
    const int row = 3 - idx0 / 4;
    return 196.0f + 96.0f * static_cast<float>(row) + 42.0f;
}

constexpr float dualTrackCX(int idx0) noexcept
{
    const int col = idx0 % 4;
    return 664.0f + 128.0f * static_cast<float>(col) + 60.0f;
}

constexpr float dualTrackCY(int idx0) noexcept
{
    const int row = 3 - idx0 / 4;
    return 196.0f + 96.0f * static_cast<float>(row) + 42.0f;
}

constexpr float wideSceneCX(int idx0) noexcept
{
    const int col = idx0 % 4;
    return 112.0f + 268.0f * static_cast<float>(col) + 126.0f;
}

constexpr float wideSceneCY(int idx0) noexcept
{
    const int row = 3 - idx0 / 4;
    return 176.0f + 100.0f * static_cast<float>(row) + 44.0f;
}

void writeConstant(base::capture::CaptureRing& ring, float amp, int totalFrames)
{
    std::array<float, base::capture::CaptureRing::kMaxWrite> buf{};
    buf.fill(amp);
    int left = totalFrames;
    while (left > 0)
    {
        const int n = std::min(left, base::capture::CaptureRing::kMaxWrite);
        ring.write(buf.data(), nullptr, n);
        left -= n;
    }
}

void addFxBaseParams(Cov4ParamSource& ps, std::uint16_t scope)
{
    ps.addSpec("fx.p1", makeSpec("TIME", gui::ColumnSpec::Kind::Continuous, 0.0f, 1.0f, 0.1f, 0.01f, true));
    ps.addSpec("fx.p2", makeSpec("DEPTH", gui::ColumnSpec::Kind::Continuous, 0.0f, 1.0f, 0.1f, 0.01f, false, true));
    ps.addSpec("fx.p3", makeSpec("FB", gui::ColumnSpec::Kind::Continuous, 0.0f, 1.0f, 0.1f, 0.01f));
    ps.addSpec("fx.p4", makeSpec("TONE", gui::ColumnSpec::Kind::Continuous, 0.0f, 1.0f, 0.1f, 0.01f));
    ps.addSpec("fx.p5", makeSpec("LEVEL", gui::ColumnSpec::Kind::Continuous, 0.0f, 1.0f, 0.1f, 0.01f));
    ps.addSpec("fx.mix", makeSpec("MIX", gui::ColumnSpec::Kind::Continuous, 0.0f, 100.0f, 5.0f, 1.0f));
    ps.addSpec("fx.optToggle",
               makeSpec("SYNC", gui::ColumnSpec::Kind::Bool, 0.0f, 1.0f, 1.0f, 1.0f, false, false, &fmtEnumOnOff));
    ps.addSpec("fx.optSeg",
               makeSpec("MODE", gui::ColumnSpec::Kind::Enum, 0.0f, 3.0f, 1.0f, 1.0f, false, false, &fmtEnumSeg));
    ps.addSpec("fx.optSel",
               makeSpec("SRC", gui::ColumnSpec::Kind::Enum, 0.0f, 3.0f, 1.0f, 1.0f, false, false, &fmtEnumSeg));
    ps.set("fx.p1", scope, 0.4f);
    ps.set("fx.p2", scope, 0.6f);
    ps.set("fx.mix", scope, 0.0f);
    ps.set("fx.optToggle", scope, 0.0f);
    ps.set("fx.optSeg", scope, 1.0f);
    ps.set("fx.optSel", scope, 0.0f);
}
} // namespace

// ====================================================================================================================
// Explicit Pass 1 (commit 512bcd22) Regression Tests
// ====================================================================================================================

TEST_CASE("COV4 REG 1: ProjectScreen Progress cancel does not UAF on deferred callbacks",
          "[gui][cov4][regression][project]")
{
    CancelProjectSource src;
    gui::screens::ProjectEntry e{};
    e.name = "Legacy_V1";
    e.modified = "18 Nov 2026";
    e.modifiedKey = 800;
    e.scenes = 1;
    e.path = "/projects/Legacy_V1";
    e.v1 = true;
    src.entries.push_back(e);

    gui::screens::ProjectView view{&src};
    Cov4Rig rig;
    rig.views["project"] = &view;

    REQUIRE(rig.shell->open("project.open"));
    rig.frame();
    const float row0Y = 228.0f + 22.0f;
    rig.tap(300.0f, row0Y);
    rig.tap(300.0f, row0Y);
    CHECK(hasTextContaining(rig.dl, "Import its stock project"));
    rig.confirmMsg(1);
    REQUIRE(src.openCalls == 1);
    rig.frame();

    // Cancel frees the Progress popup; *live must be cleared before cancel() returns.
    rig.press(hal::Control::Back);
    CHECK(src.cancelCalls == 1);

    // Invoking both deferred callbacks after Back must be a safe no-op (no UAF under ASan).
    if (src.pendingProgress)
    {
        src.pendingProgress(0.95f);
        src.pendingProgress = nullptr;
    }
    if (src.pendingComplete)
    {
        src.pendingComplete();
        src.pendingComplete = nullptr;
    }
    rig.frame();
    CHECK(hasText(rig.dl, "ERROR"));
    rig.confirmMsg(0);
}

TEST_CASE("COV4 REG 2: TrackMenuInput rename command keeps cmdId alive across synchronous dispatch",
          "[gui][cov4][regression][trackmenu]")
{
    Cov4Rig rig;
    rig.shell->state().scene = 3;
    rig.shell->state().selectedTrack = 5;
    REQUIRE(rig.shell->open("track.menu"));
    rig.frame();

    std::string capturedId;
    int capturedA = -1, capturedB = -1, capturedC = -1;
    rig.cmdHook = [&](const gui::UiCommand& cmd)
    {
        if (cmd.id.starts_with("track.rename."))
        {
            capturedId.assign(cmd.id);
            capturedA = cmd.a;
            capturedB = cmd.b;
            capturedC = cmd.c;
        }
        return true;
    };

    rig.tap(370.0f, 170.0f); // kRenameBtn {348, 148, 44, 44}
    const std::string targetName = "LongRenamedTrackName1234";
    REQUIRE(targetName.size() == 24u);
    rig.finishDlg(1, targetName);

    CHECK(capturedId == "track.rename." + targetName);
    CHECK(capturedA == 2); // activeScene() for scene 3
    CHECK(capturedB == 4); // track0 for selectedTrack 5
    CHECK(capturedC == 0);
}

TEST_CASE("COV4 REG 3: ControllerPages touch offset >= kVisible returns false without OOB",
          "[gui][cov4][regression][controllers]")
{
    ctrl::ControllersView cv{};
    ctrl::ControllerPort pt{};
    pt.name = "USB Pad";
    pt.connected = true;
    pt.controller = true;
    pt.profileName = "Generic";
    cv.ports.push_back(pt);
    cv.connected = 1;

    static constexpr std::array<std::string_view, 12> kPadNames{
        "pad.1", "pad.2", "pad.3", "pad.4", "pad.5", "pad.6", "pad.7", "pad.8", "pad.9", "pad.10", "pad.11", "pad.12"};

    ctrl::KeyboardMapView km{};
    for (const auto name : kPadNames)
        km.rows.push_back({name, {}});

    Cov4Rig rig;
    rig.views[std::string(ctrl::kControllersView)] = &cv;
    rig.views[std::string(ctrl::kKeyboardMapView)] = &km;

    constexpr int kCtrlVisible = static_cast<int>((L::contentBottom - 200.0f) / 44.0f);
    static_assert(kCtrlVisible == 10);
    const float firstOobY = 200.0f + static_cast<float>(kCtrlVisible) * 44.0f;

    REQUIRE(rig.shell->open("utility.controllers"));
    rig.frame();
    CHECK(rig.bodyHandleCanvas(400.0f, 200.0f + static_cast<float>(kCtrlVisible - 1) * 44.0f + 4.0f));
    CHECK_FALSE(rig.bodyHandleCanvas(400.0f, firstOobY));
    CHECK_FALSE(rig.bodyHandleCanvas(400.0f, firstOobY + 44.0f + 5.0f));
    CHECK_FALSE(rig.bodyHandleCanvas(400.0f, 199.0f));
    CHECK_FALSE(rig.bodyHandleCanvas(400.0f, -20.0f));

    REQUIRE(rig.shell->open("utility.keyboardMap"));
    rig.frame();
    CHECK_FALSE(rig.bodyHandleCanvas(400.0f, firstOobY));
    CHECK_FALSE(rig.bodyHandleCanvas(400.0f, 900.0f));
}

TEST_CASE("COV4 REG 4: ControllerPages fixFocus() with empty KeyboardMap list is safe",
          "[gui][cov4][regression][controllers]")
{
    ctrl::KeyboardMapView emptyKm{};
    Cov4Rig rig;
    rig.views[std::string(ctrl::kKeyboardMapView)] = &emptyKm;

    REQUIRE(rig.shell->open("utility.keyboardMap"));
    rig.frame();
    rig.selTurn(3);
    rig.selTurn(-3);
    rig.selPush();
    rig.press(hal::Control::ExtClear);
    CHECK_FALSE(rig.bodyHandleCanvas(300.0f, 210.0f));
    rig.frame();
    CHECK(hasText(rig.dl, "KEYBOARD MAP"));
    CHECK(hasText(rig.dl, "0 changed"));
}

TEST_CASE("COV4 REG 5: RingView::update() jump (from > done_) and rewind (now_ < done_) reset cache",
          "[gui][cov4][regression][ringview]")
{
    base::capture::CaptureRing ringA;
    REQUIRE(ringA.allocate(600000));
    writeConstant(ringA, 0.5f, 4096);

    gui::RingView rv;
    gui::LiveSamplingFeed feed{};
    feed.ring = &ringA;
    feed.sampleRate = 44100.0;
    feed.bpm = 120.0;
    feed.playing = true;
    rv.setFeed(feed);
    rv.update();
    CHECK(rv.nowFrame() == 4096);
    CHECK(std::fabs(rv.peakAt(100) - 0.5f) < 1e-4f);

    // Advance past window (531552 frames at 120 BPM, 44.1 kHz) so from = now_ - window > done_ (4096).
    writeConstant(ringA, 0.25f, 573440);
    rv.setFeed(feed);
    rv.update();
    CHECK(rv.nowFrame() == ringA.head());
    CHECK(rv.peakAt(100) < 0.0f); // cache reset dropped pre-jump column
    CHECK(std::fabs(rv.peakAt(ringA.head() - 1024) - 0.25f) < 1e-4f);

    // Rewind: switch to a ring with smaller head() so now_ < done_ triggers reset().
    base::capture::CaptureRing ringB;
    REQUIRE(ringB.allocate(16384));
    writeConstant(ringB, 0.75f, 8192);
    feed.ring = &ringB;
    rv.setFeed(feed);
    rv.update();
    CHECK(rv.nowFrame() == 8192);
    CHECK(rv.peakAt(ringA.head() - 1024) < 0.0f); // post-jump column cleared by rewind reset
    CHECK(std::fabs(rv.peakAt(100) - 0.75f) < 1e-4f);
}

// ====================================================================================================================
// 1. OutputScreen.cpp
// ====================================================================================================================

TEST_CASE("COV4: OutputScreen assign modes, cue invalidation toast, thru strip, stepHeld, meters, touch fader",
          "[gui][cov4][output]")
{
    Cov4Rig rig;
    rig.params.addSpec("routing.assign", makeSpec("ASSIGN", gui::ColumnSpec::Kind::Enum, 0.0f, 1.0f, 1.0f, 1.0f, false,
                                                  false, &fmtEnumAssign));
    rig.params.addSpec("routing.headphone", makeSpec("HP CUE", gui::ColumnSpec::Kind::Enum, 0.0f, 12.0f, 1.0f, 1.0f,
                                                     false, false, &fmtEnumCue));
    rig.params.addSpec("track.output", makeSpec("OUT ASSIGN", gui::ColumnSpec::Kind::Enum, 0.0f, 12.0f, 1.0f, 1.0f,
                                                false, false, &fmtEnumOut));
    rig.params.addSpec("track.volume", makeSpec("VOLUME", gui::ColumnSpec::Kind::Integer, 0.0f, 127.0f, 1.0f, 1.0f));
    rig.params.addSpec("track.pan",
                       makeSpec("PAN", gui::ColumnSpec::Kind::Integer, -64.0f, 64.0f, 1.0f, 1.0f, false, true));
    rig.params.addSpec("track.mute", makeSpec("MUTE", gui::ColumnSpec::Kind::Bool, 0.0f, 1.0f));
    rig.params.addSpec("track.thruBypass", makeSpec("THRU BYPASS", gui::ColumnSpec::Kind::Bool, 0.0f, 1.0f));
    rig.params.addSpec("track.type", makeSpec("TYPE", gui::ColumnSpec::Kind::Enum, 0.0f, 4.0f));
    rig.params.addSpec("project.headphoneVolume",
                       makeSpec("HP", gui::ColumnSpec::Kind::Integer, 0.0f, 127.0f, 1.0f, 1.0f));
    rig.params.addSpec("project.masterVolume",
                       makeSpec("MASTER", gui::ColumnSpec::Kind::Integer, 0.0f, 127.0f, 1.0f, 1.0f));

    // Set 8CH mode and cue = OUT1-2 (index 1, invalid in M+6CH).
    rig.params.set("routing.assign", 0u, 1.0f);
    rig.params.set("routing.headphone", 0u, 1.0f);
    rig.params.set("track.output", rig.shell->state().trackScope(1), 0.0f);
    rig.params.set("track.type", rig.shell->state().trackScope(2), 1.0f); // THRU track

    REQUIRE(rig.shell->open("mixer.output"));
    rig.frame(2);
    CHECK(hasTextContaining(rig.dl, "Send and master"));
    CHECK(hasText(rig.dl, "HP"));
    CHECK(hasText(rig.dl, "MASTER"));

    // Active meters make dirty() true; quiet meters settle after one frame.
    gui::MeterSnapshot snap{};
    snap.masterPeak = {0.5f, 0.5f};
    snap.trackPeak[0] = {0.4f, 0.4f};
    gui::PlayheadSnapshot ph{};
    rig.shell->feeds().supply(snap, ph);
    rig.frame(1);
    CHECK(rig.shell->body()->dirty(rig.now));

    // Step held disables columns 4-6 (UID-563).
    rig.shell->state().stepHeld = 1;
    rig.frame(1);
    rig.shell->state().stepHeld = 0;

    // Select track 2 (THRU) -> rebinds kThruStrip with knob 5 THRU BYPASS.
    rig.selTurn(1);
    rig.frame(1);
    rig.selPush(); // consumed without leaving screen
    CHECK(rig.shell->current().id == "mixer.output");
    CHECK(rig.shell->state().selectedTrack == 2);

    // StripOwner::stripTurn on column 2 steps outList(mode 1) and turns 0 -> 1+.
    auto* stripOwner = dynamic_cast<gui::StripOwner*>(rig.shell->body());
    REQUIRE(stripOwner != nullptr);
    gui::ColumnSpec dummySpec{};
    CHECK_FALSE(stripOwner->stripTurn(0, dummySpec, 1, false));
    CHECK(stripOwner->stripTurn(2, dummySpec, 2, false));
    CHECK(rig.params.get("track.output", rig.shell->state().trackScope(2)) >= 1.0f);

    // RailOwner: railFocusEnter, railState, ASSIGN MODE popup -> switch to M+6CH invalidates cue=1 -> toast.
    auto* railOwner = dynamic_cast<gui::RailOwner*>(rig.shell->body());
    REQUIRE(railOwner != nullptr);
    CHECK(railOwner->railFocusEnter(4));
    CHECK(rig.shell->state().selectedTrack == 4);
    gui::RailItemSpec rSpec{};
    gui::RailItemState rSt{};
    railOwner->railState(2, rSpec, rSt);
    CHECK_FALSE(rSt.value.empty());
    railOwner->railState(3, rSpec, rSt);
    CHECK_FALSE(rSt.value.empty());

    // Open HP CUE popup (index 3) and choose index 0 (MASTER).
    CHECK(railOwner->railActivate(3, rSpec, -1.0f, -1.0f));
    rig.frame(1);
    rig.chooseList(0);
    // Set cue back to 1 (OUT1-2), then open ASSIGN MODE (index 2) and pick M+6CH (0) -> toast "HP CUE set to MASTER".
    rig.params.set("routing.headphone", 0u, 1.0f);
    CHECK(railOwner->railActivate(2, rSpec, -1.0f, -1.0f));
    rig.frame(1);
    rig.chooseList(0);
    CHECK(std::fabs(rig.params.get("routing.headphone", 0u)) < 1e-4f);
    CHECK(hasTextContaining(rig.dl, "HP CUE set to MASTER"));

    // Touch fader down + drag + up on strip 3.
    const auto mr = gui::ChannelStrip::meterRect(3);
    rig.touchDown(mr.x + mr.w * 0.5f, mr.y + 40.0f);
    rig.touchDrag(mr.x + mr.w * 0.5f, mr.y + 10.0f);
    rig.touchUp(mr.x + mr.w * 0.5f, mr.y + 10.0f);
    CHECK(rig.shell->state().selectedTrack == 3);
    // Selector turn < 1 passes focus back to rail.
    rig.shell->selectTrack(1);
    hal::ControlEvent selLeft{};
    selLeft.kind = Kind::Turn;
    selLeft.control = hal::Control::Selector;
    selLeft.value = -1;
    CHECK_FALSE(rig.bodyHandleEvent(selLeft));
    CHECK_FALSE(rig.bodyHandleCanvas(5.0f, 5.0f));
}

// ====================================================================================================================
// 2 & 3. EffectPanelInput.cpp + EffectPanelPaint.cpp
// ====================================================================================================================

TEST_CASE("COV4: EffectPanel device mode paint & input (chain, plugin, editor, banner, sidechain, grid)",
          "[gui][cov4][effects][device]")
{
    Cov4Rig rig;
    const auto scope = rig.shell->state().trackScope(1);
    addFxBaseParams(rig.params, scope);
    rig.params.addSpec("afs.active", makeSpec("AFS", gui::ColumnSpec::Kind::Bool, 0.0f, 1.0f));
    rig.params.set("afs.active", scope, 1.0f);

    std::array<gui::popups::FxChoice, 2> insertChoices{{
        {"NONE", "none", false, false},
        {"PLUGIN", "ext", false, true},
    }};
    gui::popups::FxSelectView selView{};
    selView.insert = insertChoices;
    selView.send = insertChoices;
    selView.master = insertChoices;

    gui::screens::DeviceChainView chain{};
    chain.scopes[2].capacity = 6;
    chain.scopes[2].slots[0] = {"plugin", "SuperLongPluginDisplayNameForMiddleTruncate", false, true, 1, {}, {}};
    chain.scopes[2].slots[1] = {"chorus", "CHORUS", true, true, 1, {}, {}};
    chain.scopes[2].slots[2] = {"", "", false, true, 1, {}, {}};
    chain.scopes[2].slots[3] = {"", "", false, false, 1, {}, {}}; // unavailable
    chain.changes = 1;

    gui::screens::DeviceSlotView dv{};
    dv.scope = static_cast<int>(gui::screens::DeviceScope::Track);
    dv.rack = 0;
    dv.bus = 0;
    dv.unit = 1;
    dv.capacity = 6;
    dv.globalSlot = 1;
    dv.mode = gui::screens::FxMode::Both;
    dv.activeInMode = true;
    dv.sidechainKind = 1;
    dv.sidechainIndex = 2;
    dv.sidechainRack = 0;
    dv.afsActive = true;
    dv.slot.effect = "plugin";
    dv.slot.name = "TestPlugin";
    dv.slot.mixHint = true;
    dv.slot.columns = {"fx.p1", "fx.p2", "fx.p3", "fx.p4", "fx.p5", "fx.mix"};
    dv.slot.options[0] = {"fx.optToggle", gui::screens::FxOptionView::Control::Toggle, 1};
    dv.slot.options[1] = {"fx.optSeg", gui::screens::FxOptionView::Control::Segmented, 2};
    dv.slot.options[2] = {"fx.optSel", gui::screens::FxOptionView::Control::Selector, 3};
    dv.slot.visual = "eqCurve";
    dv.changes = 1;

    DummyPresetSource presetSrc;
    std::array<std::uint32_t, 64 * 32> pixels{};
    pixels.fill(0xFF336699u);
    gui::screens::FxPluginView pv{};
    pv.device.name = "TestPlugin";
    pv.device.loaded = true;
    pv.device.screen = true;
    pv.device.editor = false;
    pv.device.page = "MAIN";
    pv.device.pageIndex = 0;
    pv.device.pageCount = 2;
    pv.device.presets.source = &presetSrc;
    pv.pixels = pixels.data();
    pv.width = 64;
    pv.height = 32;
    pv.stride = 64;
    pv.serial = 1;
    pv.image.pixels = pixels.data();
    pv.image.width = 64;
    pv.image.height = 32;
    pv.image.stride = 64;
    pv.image.serial = 1;
    pv.changes = 1;

    gui::screens::FxLiveView live{};
    live.valid = true;
    live.in = {0.4f, 0.4f};
    live.out = {0.3f, 0.3f};
    live.spectrumValid = true;
    live.spectrum.fill(0.5f);

    rig.views["fx.select"] = &selView;
    rig.views["device.chain"] = &chain;
    rig.views["fx.deviceSlot"] = &dv;
    rig.views["fx.plugin"] = &pv;
    rig.views["fx.live"] = &live;

    REQUIRE(rig.shell->open("device.fx"));
    rig.frame(2);
    CHECK(hasText(rig.dl, "AFS ON"));
    CHECK(hasText(rig.dl, "PRESETS"));
    CHECK(hasText(rig.dl, "EDITOR"));
    CHECK(hasText(rig.dl, "PAGE"));
    CHECK(hasText(rig.dl, "BYP"));
    CHECK(hasText(rig.dl, "ON"));

    // Dirty check reacts to live spectrum changes.
    live.spectrum[0] = 0.9f;
    CHECK(rig.shell->body()->dirty(rig.now));

    // Scope tab tap, move left/right, del, sidechain list, SC tap pill, add grid.
    CHECK(hasText(rig.dl, "SC R01>T03 [POST]"));
    CHECK(hasText(rig.dl, "POST"));
    rig.tap(16.0f + 112.0f * 2.0f + 54.0f, 148.0f); // SND A tab
    CHECK(hasCmdArgs(rig.cmds, "device.setScope", static_cast<int>(gui::screens::DeviceScope::SendA), 0, 0));
    rig.tap(606.0f, 146.0f); // < (kDevMoveLeft: {584, 128, 44, 36})
    CHECK(hasCmdArgs(rig.cmds, "device.move", dv.scope, 1, 0));
    rig.tap(654.0f, 146.0f); // > (kDevMoveRight: {632, 128, 44, 36})
    CHECK(hasCmdArgs(rig.cmds, "device.move", dv.scope, 1, 2));
    rig.tap(812.0f, 146.0f); // DEL (kDevDel: {780, 128, 64, 36})
    CHECK(hasCmdArgs(rig.cmds, "device.remove", dv.scope, 1, 0));
    rig.tap(958.0f, 146.0f); // SC picker (kDevSc: {852, 128, 212, 36})
    rig.frame(1);
    rig.chooseList(1); // TRACK T01
    CHECK(hasCmd(rig.cmds, "device.setSidechain"));

    // SC TAP pill cycles POST (0) -> PRE (1) preserving (kind=1, index=2, rackPlusOne=1).
    rig.cmds.clear();
    rig.tap(1110.0f, 146.0f);
    CHECK(hasCmdArgs(rig.cmds, "device.setSidechain", dv.scope, 1, 1 + (2 * 16) + (1 * 256) + (1 * 4096)));

    // SC TAP pill is disabled / no-op while sidechainKind == 0.
    dv.sidechainKind = 0;
    dv.changes++;
    rig.frame(1);
    rig.cmds.clear();
    rig.tap(1110.0f, 146.0f);
    CHECK_FALSE(hasCmd(rig.cmds, "device.setSidechain"));
    dv.sidechainKind = 1;
    dv.sidechainIndex = 2;
    dv.sidechainRack = 0;
    dv.sidechainTap = 0;
    dv.changes++;
    rig.frame(1);

    rig.tap(728.0f, 146.0f); // + ADD opens grid (kDevAdd: {684, 128, 88, 36})
    rig.frame(1);
    auto* grid = dynamic_cast<gui::GridPopup*>(rig.shell->topPopup());
    REQUIRE(grid != nullptr);
    rig.press(hal::Control::Back);

    // Chain card taps (capacity <= 4 -> 312 lpx pitch, 296 lpx width): populated bypass, empty slot opens grid.
    rig.tap(24.0f + 312.0f * 1.0f + 270.0f, 202.0f); // bypass slot 1 (card x=336, bypass x=584..628)
    CHECK(hasCmdArgs(rig.cmds, "device.toggleBypass", dv.scope, 1, 1));
    rig.tap(24.0f + 312.0f * 2.0f + 60.0f, 202.0f); // empty slot 2 (card x=648..944)
    CHECK(hasCmdArgs(rig.cmds, "device.selectUnit", dv.scope, 2, 1));
    rig.press(hal::Control::Back);

    // Option cells: Toggle (col 1), Segmented (col 2), Selector (col 3), Page (col 0).
    rig.tap(120.0f + 208.0f * 0.0f, 270.0f);
    CHECK(hasCmd(rig.cmds, "device.plugin.page"));
    rig.tap(120.0f + 208.0f * 1.0f, 270.0f);
    CHECK(rig.params.get("fx.optToggle", scope) > 0.5f);
    rig.tap(120.0f + 208.0f * 2.0f + 50.0f, 270.0f);
    rig.tap(120.0f + 208.0f * 3.0f, 270.0f);
    rig.press(hal::Control::Back);

    // Editor mode paint & input (down/drag/up + selector turn/push).
    pv.device.editor = true;
    ++pv.changes;
    rig.frame(2);
    CHECK(hasImageCmd(rig.dl));
    rig.tap(640.0f, 492.0f);
    CHECK(hasCmd(rig.cmds, "fx.plugin.touch"));
    rig.selTurn(2);
    rig.selPush();
    CHECK(hasCmd(rig.cmds, "fx.plugin.selector"));

    // Missing pixels placeholder.
    pv.pixels = nullptr;
    ++pv.serial;
    rig.frame(1);
    CHECK(hasTextContaining(rig.dl, "Opening the plug-in"));

    // Inactive mode banner + fix button.
    pv.device.editor = false;
    dv.activeInMode = false;
    dv.mode = gui::screens::FxMode::Master;
    dv.scope = static_cast<int>(gui::screens::DeviceScope::SendA);
    ++dv.changes;
    rig.frame(2);
    CHECK(hasText(rig.dl, "USE SEND"));
    rig.tap(1144.0f, 272.0f);
    CHECK(hasCmd(rig.cmds, "fx.setMode"));

    // Rotary focus & push across header.
    rig.selTurn(2);
    rig.selPush();
    rig.tap(1210.0f, 146.0f); // opens mixer.afs
    CHECK(rig.shell->current().id == "mixer.afs");
}

TEST_CASE("COV4: EffectPanel legacy mode (sendB, inactive bus, bracket, duckEnvelope, knob drag, locked knob)",
          "[gui][cov4][effects][legacy]")
{
    Cov4Rig rig;
    const auto scope = rig.shell->state().trackScope(1);
    addFxBaseParams(rig.params, scope);
    rig.params.setLock("fx.p1", scope, 1, 0.9f);

    std::array<gui::popups::FxChoice, 1> choices{{{"DUCK", "ducker", false, false}}};
    gui::popups::FxSelectView selView{};
    selView.send = choices;
    gui::screens::MixerView mixView{};
    mixView.busPage = 2; // Send B

    gui::screens::FxSlotsView slots{};
    slots.mode = gui::screens::FxMode::Master;
    slots.sendB.effect = "ducker";
    slots.sendB.name = "DUCKER";
    slots.sendB.columns = {"fx.p1", "fx.p2", "fx.p3", "fx.p4", "fx.p5", "fx.mix"};
    slots.sendB.options[0] = {"fx.optSeg", gui::screens::FxOptionView::Control::Segmented, 0};
    slots.sendB.bracketOption = 0;
    slots.sendB.bracketKnobs = 0x03u;
    slots.sendB.mixHint = true;
    slots.sendB.visual = "duckEnvelope";
    slots.changes = 1;

    gui::screens::FxLiveView live{};
    live.valid = true;
    live.triggerMask = 1u;

    rig.views["fx.select"] = &selView;
    rig.views["mixer"] = &mixView;
    rig.views["fx.slots"] = &slots;
    rig.views["fx.live"] = &live;

    REQUIRE(rig.shell->open("mixer.busFx"));
    rig.frame(2);
    CHECK(hasText(rig.dl, "SEND B FX"));
    CHECK(hasText(rig.dl, "USE SEND"));
    rig.tap(1128.0f, 280.0f); // banner fix button
    CHECK(hasCmd(rig.cmds, "fx.setMode"));

    // Activate Send B in Both mode and exercise bypass, selectFx, bus page switch, and knob drag.
    slots.mode = gui::screens::FxMode::Both;
    ++slots.changes;
    rig.shell->state().playing = true;
    rig.frame(2);
    rig.tap(968.0f, 188.0f); // bypass -> device.toggleBypass SendB
    CHECK(hasCmdArgs(rig.cmds, "device.toggleBypass", static_cast<int>(gui::screens::DeviceScope::SendB), 0, 0));
    rig.tap(1152.0f, 188.0f); // selectFx grid on Send B
    rig.press(hal::Control::Back);
    rig.tap(120.0f, 596.0f); // knob 0 drag
    rig.tap(700.0f, 188.0f); // switch bus page to MASTER
    CHECK(hasCmd(rig.cmds, "mixer.busPage"));
    CHECK(rig.shell->state().sessionMemory.effects.busPage == gui::screens::FxSlot::Master);

    // Insert slot FX1 with step lock + bypass opacity.
    slots.slots[0] = slots.sendB;
    slots.slots[0].bypass = true;
    slots.slots[0].visual = "lfoCurve";
    ++slots.changes;
    rig.shell->state().stepHeld = 1;
    REQUIRE(rig.shell->open("track.fx1"));
    rig.frame(2);
    CHECK(hasText(rig.dl, "FX1"));
}

// ====================================================================================================================
// 4. BpmQuantizeScreen.cpp
// ====================================================================================================================

TEST_CASE("COV4: BpmQuantizeScreen internal/external/audioSync, nudge, tap, stepper, drag, quantize, sceneLaunch",
          "[gui][cov4][bpmquantize]")
{
    Cov4Rig rig;
    rig.params.addSpec("project.tempo", makeSpec("BPM", gui::ColumnSpec::Kind::Continuous, 20.0f, 300.0f, 1.0f, 0.1f));
    rig.params.addSpec("project.swing", makeSpec("SWING", gui::ColumnSpec::Kind::Integer, 0.0f, 75.0f, 1.0f, 1.0f));
    rig.params.set("project.tempo", 0u, 120.0f);
    rig.params.set("project.swing", 0u, 12.0f);

    gui::screens::BpmQuantizeView bqv{};
    bqv.recordQuantize = 3;
    bqv.audioValid = true;
    bqv.audioBpm = 128.4f;
    bqv.nudgeOffsetMs = 2.5f;
    rig.views["bpmQuantize"] = &bqv;

    REQUIRE(rig.shell->open("bpmQuantize"));
    rig.frame(2);
    REQUIRE(rig.shell->topPopup() != nullptr);
    CHECK(hasText(rig.dl, "BPM/QUANTIZE"));
    CHECK(hasText(rig.dl, "128.4"));
    CHECK(hasText(rig.dl, "+2.5 ms"));

    // Rotary focus cycle 0->1->2->3->0 and turn each field (BPM with SHIFT=0.1).
    rig.press(hal::Control::Shift);
    rig.selTurn(3);
    rig.release(hal::Control::Shift);
    CHECK(std::fabs(rig.params.get("project.tempo", 0u) - 120.3f) < 0.05f);
    rig.selPush(); // focus 1 (SWING)
    rig.selTurn(2);
    CHECK(std::fabs(rig.params.get("project.swing", 0u) - 14.0f) < 0.05f);
    rig.selPush(); // focus 2 (QUANTIZE)
    rig.selTurn(1);
    CHECK(hasCmdArgs(rig.cmds, "seq.recordQuantize", 4, 0, 0));
    rig.selPush(); // focus 3 (SCENE LAUNCH)
    rig.selTurn(-1);
    CHECK(hasCmdArgs(rig.cmds, "scene.launchQuantize", 3, 0, 0));
    rig.shiftSelPush(); // metronome toggle
    CHECK(hasCmd(rig.cmds, "transport.metronome"));
    rig.selPush(); // wrap back to focus 0 (BPM)

    // ExtTap (twice -> updates BPM), ExtNudgeDown / Up press+release.
    rig.press(hal::Control::ExtTap);
    rig.now += 500.0;
    rig.press(hal::Control::ExtTap);
    CHECK(hasText(rig.dl, "TAP"));
    rig.press(hal::Control::ExtNudgeUp);
    CHECK(hasCmdArgs(rig.cmds, "transport.nudge", 1, 0, 0));
    rig.release(hal::Control::ExtNudgeUp);
    CHECK(hasCmdArgs(rig.cmds, "transport.nudge", 0, 0, 0));
    rig.press(hal::Control::ExtNudgeDown);
    CHECK(hasCmdArgs(rig.cmds, "transport.nudge", -1, 0, 0));
    rig.release(hal::Control::ExtNudgeDown);

    // Touch controls: SET, QUANTIZE, SCENE LAUNCH, RESET, slower/faster, metronome, BPM stepper + drag.
    rig.tap(384.0f, 372.0f); // SET
    CHECK(std::fabs(rig.params.get("project.tempo", 0u) - 128.4f) < 0.1f);
    rig.tap(220.0f, 512.0f); // QUANTIZE seg 0
    CHECK(hasCmdArgs(rig.cmds, "seq.recordQuantize", 0, 0, 0));
    rig.tap(740.0f, 610.0f); // SCENE LAUNCH seg 2
    CHECK(hasCmdArgs(rig.cmds, "scene.launchQuantize", 2, 0, 0));
    rig.tap(756.0f, 372.0f); // RESET
    CHECK(hasCmd(rig.cmds, "transport.nudgeReset"));
    rig.tap(564.0f, 372.0f);  // slower
    rig.tap(948.0f, 372.0f);  // faster
    rig.tap(1108.0f, 372.0f); // metronome
    rig.tap(776.0f, 185.0f);  // BPM stepper +
    rig.touchDown(640.0f, 222.0f);
    rig.touchDrag(640.0f, 180.0f);
    rig.touchUp(640.0f, 180.0f);

    // AUDIO IN sync state 2 (holding) + barMarked + BEAT 1 button.
    bqv.audioSync = true;
    bqv.syncState = 2;
    bqv.syncBpm = 126.0f;
    bqv.barMarked = true;
    rig.shell->state().syncBadge = "AUDIO";
    rig.frame(2);
    CHECK(hasText(rig.dl, "BEAT 1"));
    CHECK(hasText(rig.dl, "BAR"));
    rig.tap(288.0f, 222.0f);
    CHECK(hasCmd(rig.cmds, "sync.beatOne"));

    // State 0 searching shows dashes.
    bqv.syncState = 0;
    bqv.audioValid = false;
    rig.frame(1);
    CHECK(hasText(rig.dl, "\xE2\x80\x93 \xE2\x80\x93 \xE2\x80\x93"));
}

// ====================================================================================================================
// 5. BrowseScreen.cpp
// ====================================================================================================================

TEST_CASE("COV4: BrowseScreen null view, tree navigation, SHIFT jump, rail, strip, INFO, LeaveGuard goUp",
          "[gui][cov4][browse]")
{
    Cov4Rig rig;
    REQUIRE(rig.shell->open("track.browse"));
    rig.frame(2);
    CHECK(hasText(rig.dl, "Library not available"));
    CHECK(hasCmd(rig.cmds, "browse.resume"));

    std::array<gui::TreeRowModel, 4> rows{{
        {0, gui::TreeRowModel::Kind::OpenFolder, "Drums", "LIB", {}, false, false, false},
        {1, gui::TreeRowModel::Kind::File, "kick.wav", {}, {}, true, true, false},
        {0, gui::TreeRowModel::Kind::ClosedFolder, "Bass", {}, {}, false, false, false},
        {1, gui::TreeRowModel::Kind::File, "long.wav", {}, {}, false, false, false},
    }};
    std::array<gui::screens::BrowseRowInfo, 4> info{{
        {false, 0.0f, false},
        {true, 1.5f, true},
        {false, 0.0f, false},
        {true, 125.0f, false},
    }};
    gui::screens::BrowseView bv{};
    bv.rows = rows;
    bv.info = info;
    bv.freeSpace = "2.0 GB FREE";
    bv.assignedEmpty = false;
    bv.previewing = true;
    bv.loading = 0.5f;
    bv.loadingRow = 1;
    bv.focusRow = 1;
    bv.focusSerial = 1;
    rig.views["browse"] = &bv;
    rig.frame(2);
    CHECK(hasCmdArgs(rig.cmds, "browse.preview", 1, 0, 0));

    // SHIFT + turn jumps folder to folder.
    rig.press(hal::Control::Shift);
    rig.selTurn(1);
    rig.release(hal::Control::Shift);
    CHECK(hasCmdArgs(rig.cmds, "browse.focus", 2, 0, 0));

    // Push on closed folder toggles it; tap on file focuses then loads.
    rig.selPush();
    CHECK(hasCmd(rig.cmds, "browse.toggle"));
    rig.tap(400.0f, 236.0f + 44.0f * 1.0f + 22.0f);
    rig.tap(400.0f, 236.0f + 44.0f * 1.0f + 22.0f);
    CHECK(hasCmd(rig.cmds, "browse.load"));
    // OOB row click consumed safely.
    rig.tap(400.0f, 236.0f + 44.0f * 7.0f + 22.0f);

    // StripOwner: INFO formatting (< 60s and >= 60s) and turn on non-INFO vs INFO.
    auto* so = dynamic_cast<gui::StripOwner*>(rig.shell->body());
    REQUIRE(so != nullptr);
    const auto* filterSpec = so->stripSpec("browse.filterType");
    const auto* infoSpec = so->stripSpec("browse.info");
    REQUIRE(filterSpec != nullptr);
    REQUIRE(infoSpec != nullptr);
    gui::ParamColumnModel cm{};
    cm.spec = infoSpec;
    so->stripColumn(6, cm);
    CHECK(cm.valueText == "1.50 s");
    CHECK(so->stripTurn(6, *infoSpec, 1, false));
    const auto* sortSpec = so->stripSpec("browse.sort");
    REQUIRE(sortSpec != nullptr);
    CHECK(so->stripTurn(1, *sortSpec, 1, false));
    CHECK_FALSE(so->stripTurn(1, *filterSpec, 1, false)); // mismatched spec ptr returns false

    // RailOwner actions & states.
    auto* ro = dynamic_cast<gui::RailOwner*>(rig.shell->body());
    REQUIRE(ro != nullptr);
    gui::RailItemSpec rSpec{};
    gui::RailItemState rSt{};
    for (int i = 0; i < 6; ++i)
    {
        ro->railState(i, rSpec, rSt);
        gui::RectF rect{};
        CHECK(ro->railRect(i, rSpec, rect));
    }
    CHECK(ro->railActivate(1, rSpec, -1.0f, -1.0f)); // toggle preview
    CHECK(ro->railActivate(3, rSpec, -1.0f, -1.0f)); // assigned sample
    CHECK(hasCmd(rig.cmds, "browse.open"));
    CHECK(ro->railActivate(5, rSpec, -1.0f, -1.0f)); // delete
    CHECK(hasCmd(rig.cmds, "browse.delete"));
    CHECK(ro->railActivate(4, rSpec, -1.0f, -1.0f)); // unload + toast
    CHECK(hasCmd(rig.cmds, "browse.unload"));
    rig.frame(1);
    CHECK(hasTextContaining(rig.dl, "Unloaded"));

    // LeaveGuard: from file inside open folder -> closes parent folder, stays.
    auto* lg = dynamic_cast<gui::LeaveGuard*>(rig.shell->body());
    REQUIRE(lg != nullptr);
    CHECK_FALSE(lg->mayLeave({}));
    CHECK(lg->mayLeave("home"));
    // Set filterType = TEXT -> goUp resets to FOLDER and stays.
    CHECK(so->stripTurn(0, *filterSpec, 1, false));
    CHECK_FALSE(lg->mayLeave({}));
    // Close leaving screen stops preview.
    rig.shell->home();
    rig.frame();
    CHECK(hasCmdArgs(rig.cmds, "browse.preview", -1, 0, 0));
}

// ====================================================================================================================
// 6. CopyTargetPopup.cpp
// ====================================================================================================================

TEST_CASE("COV4: CopyTargetPopup all 5 popups (copyToTrack, copyToScene, copySceneToScene, deleteTrack, deleteScene)",
          "[gui][cov4][copypopup]")
{
    Cov4Rig rig;
    rig.shell->state().scene = 2;
    rig.shell->state().selectedTrack = 3;
    rig.shell->state().racks[1].name.set("DRUMS");
    rig.shell->state().racks[1].hasContent = true;
    rig.shell->state().tracks[2].name = "KICK";
    rig.shell->state().tracks[2].hasContent = true;

    // 1. track.copyToTrack
    REQUIRE(rig.shell->open("track.copyToTrack"));
    rig.frame(2);
    CHECK(hasText(rig.dl, "COPY TRACK TO"));
    rig.selTurn(1);
    rig.selTurn(-2);
    rig.tap(dualSceneCX(4), dualSceneCY(4)); // dstScene = 4
    rig.tap(dualTrackCX(7), dualTrackCY(7)); // dstTrack = 7
    rig.tap(242.0f, 644.0f);                 // toggle INCLUDE SEQ -> off
    rig.tap(1082.0f, 644.0f);                // COPY
    CHECK(hasCmdArgs(rig.cmds, "track.copyTo", 1 * 16 + 2, 4 * 16 + 7, 0));
    CHECK(rig.shell->popupDepth() == 0);

    // Cancel via X button.
    REQUIRE(rig.shell->open("track.copyToTrack"));
    rig.frame(1);
    rig.tap(1166.0f, 92.0f);
    CHECK(rig.shell->popupDepth() == 0);

    // 2. track.copyToScene
    REQUIRE(rig.shell->open("track.copyToScene"));
    rig.frame(2);
    CHECK(hasText(rig.dl, "COPY TRACK TO SCENES"));
    rig.tap(wideSceneCX(1), wideSceneCY(1)); // source ignored
    rig.tap(wideSceneCX(0), wideSceneCY(0)); // toggle scene 0 on
    rig.tap(212.0f, 644.0f);                 // ALL SCENES
    rig.tap(462.0f, 644.0f);                 // INCLUDE SEQ off
    rig.tap(1082.0f, 644.0f);                // APPLY
    CHECK(hasCmd(rig.cmds, "track.copyToScenes"));
    CHECK(rig.shell->popupDepth() == 0);

    // Back cancel.
    REQUIRE(rig.shell->open("track.copyToScene"));
    rig.frame(1);
    rig.press(hal::Control::Back);
    CHECK(rig.shell->popupDepth() == 0);

    // 3. scene.copyToScene
    REQUIRE(rig.shell->open("scene.copyToScene"));
    rig.frame(2);
    CHECK(hasText(rig.dl, "COPY SCENE TO"));
    rig.tap(wideSceneCX(1), wideSceneCY(1)); // source ignored
    rig.tap(wideSceneCX(5), wideSceneCY(5)); // dstScene = 5
    rig.tap(1082.0f, 644.0f);                // COPY
    CHECK(hasCmdArgs(rig.cmds, "scene.copyTo", 1, 5, 0));
    CHECK(rig.shell->popupDepth() == 0);

    // 4. confirm.deleteTrack
    REQUIRE(rig.shell->open("confirm.deleteTrack"));
    rig.frame(1);
    rig.confirmMsg(1);
    CHECK(hasCmdArgs(rig.cmds, "track.delete", 1, 2, 1));

    // 5. confirm.deleteScene
    REQUIRE(rig.shell->open("confirm.deleteScene"));
    rig.frame(1);
    rig.confirmMsg(1);
    CHECK(hasCmdArgs(rig.cmds, "scene.delete", 1, 0, 0));
}

// ====================================================================================================================
// 7. HomeScreen.cpp
// ====================================================================================================================

TEST_CASE("COV4: HomeScreen RACKS/TRACKS focus, SHIFT overlay, Bar1..Bar4, padMuteView, trackSetting variant",
          "[gui][cov4][home]")
{
    Cov4Rig rig;
    rig.params.addSpec("pattern.length", makeSpec("LEN", gui::ColumnSpec::Kind::Integer, 16.0f, 64.0f, 16.0f, 16.0f));
    rig.params.set("pattern.length", rig.shell->state().trackScope(1), 48.0f); // 3 bars
    rig.params.addSpec("track.type", makeSpec("TYPE", gui::ColumnSpec::Kind::Enum, 0.0f, 4.0f));
    auto& st = rig.shell->state();
    st.racks[0].name.set("MAIN");
    st.racks[0].hasContent = true;
    st.racks[0].assignedTrackCount = 4;
    st.racks[0].deviceCount = 2;
    st.racks[1].mute = true;
    st.racks[1].solo = true;
    st.racks[2].assignedTrackCount = 1;
    st.playingRacksMask = 1u;
    st.sceneTriggeredMask = 1u;
    st.tracks[0].hasContent = true;
    st.tracks[0].name = "Kick";
    st.tracks[0].deviceCount = 2;
    st.tracks[1].hasContent = true;
    st.tracks[1].muted = true;
    st.tracks[1].soloed = true;
    st.tracks[1].loading = 0.5f;
    st.tracks[2].hasContent = true;
    st.tracks[2].name = "Take";
    st.tracks[2].unsavedTake = true;
    st.focusedScene = -1; // Global RACKS focus

    rig.frame(2);
    CHECK(hasTextContaining(rig.dl, "RACKS ("));
    CHECK(hasText(rig.dl, "BAR 1/3"));

    // Bar1..Bar4 clamped to 3 bars.
    rig.press(hal::Control::Bar3);
    CHECK(st.shownBar == 2);
    rig.press(hal::Control::Bar4);
    CHECK(st.shownBar == 2);

    // Global selector preview cursor, then push focuses scene.
    rig.selTurn(2);
    CHECK(st.previewRack >= 0);
    rig.selPush();
    CHECK(hasCmd(rig.cmds, "scene.focus"));

    // Switch to TRACKS focus and exercise SHIFT edit overlay (copy/paste/dup/del/undo/redo).
    st.focusedScene = 0;
    rig.frame(1);
    rig.press(hal::Control::Shift);
    rig.frame(1);
    CHECK(hasTextContaining(rig.dl, "SHIFT"));
    for (int i = 0; i < 6; ++i)
    {
        rig.tap(236.0f + 184.0f * static_cast<float>(i), 628.0f);
        if (i == 2 || i == 3)
            rig.press(hal::Control::Back); // close copyToTrack / confirm.deleteTrack
    }
    rig.release(hal::Control::Shift);
    CHECK(hasCmd(rig.cmds, "track.copy"));
    CHECK(hasCmd(rig.cmds, "track.paste"));
    CHECK(hasCmd(rig.cmds, "edit.undo"));
    CHECK(hasCmd(rig.cmds, "edit.redo"));

    // Tap RACKS header returns focus to -1.
    rig.tap(200.0f, 146.0f);
    CHECK(hasCmdArgs(rig.cmds, "scene.focus", -1, 0, 0));

    // padMuteView toggles rack/track solo/mute on tile tap.
    st.padMuteView = gui::UiState::PadMuteView::Solo;
    rig.tap(rackTileCX(1), rackTileCY(1));
    CHECK(hasCmd(rig.cmds, "rack.toggleSolo"));
    rig.tap(trackTileD2CX(1), trackTileD2CY(1));
    CHECK(hasCmd(rig.cmds, "track.toggleSolo"));
    st.padMuteView = gui::UiState::PadMuteView::None;

    // Track tap focuses rack + track; second tap opens track.menu.
    st.focusedScene = 0;
    st.selectedTrack = 2;
    rig.tap(trackTileD2CX(2), trackTileD2CY(2));
    CHECK(rig.shell->current().id == "track.menu");

    // trackSetting variant of TrackGrid.
    REQUIRE(rig.shell->open("trackSetting"));
    rig.frame(2);
    rig.tap(300.0f, 200.0f);
    CHECK(rig.shell->current().id == "trackSetting");
}

// ====================================================================================================================
// 8. LiveSamplingScreen.cpp
// ====================================================================================================================

TEST_CASE("COV4: LiveSamplingScreen CaptureHub, pills, Rec/SHIFT+Rec/ExtUndo, rail, strip, TakeStrip, teardown",
          "[gui][cov4][sampling][live]")
{
    auto hub = std::make_unique<base::capture::CaptureHub>();
    REQUIRE(hub->ring.allocate(16384));
    writeConstant(hub->ring, 0.4f, 4096);
    hub->status.liveState.store(static_cast<std::int32_t>(base::capture::LiveState::Overdub),
                                std::memory_order_release);
    hub->status.liveStart.store(0, std::memory_order_relaxed);
    hub->status.liveLength.store(2048, std::memory_order_relaxed);
    hub->status.liveNudge.store(512, std::memory_order_relaxed);
    hub->status.peakL.store(0.5f, std::memory_order_relaxed);
    hub->status.clips.store(1u, std::memory_order_relaxed);

    gui::screens::SamplingView sv{};
    sv.hub = hub.get();
    sv.liveTrack = 0;
    sv.liveUnsaved = true;
    sv.liveRetro = true;
    sv.liveOverdub = true;
    sv.liveUndoCount = 2;
    sv.bpm = 120.0;
    sv.playing = true;

    Cov4Rig rig;
    rig.views["sampling"] = &sv;

    REQUIRE(rig.shell->open("sampling.live"));
    rig.frame(2);
    CHECK(hasCmdArgs(rig.cmds, "live.screen", 1, 0, 0));
    CHECK(hasText(rig.dl, "UNSAVED TAKE"));
    CHECK(hasText(rig.dl, "UNDO x2"));
    CHECK(hasText(rig.dl, "OVERDUB"));
    CHECK(hasText(rig.dl, "RETRO"));
    CHECK(hasTextContaining(rig.dl, "NUDGE"));
    CHECK(rig.shell->body()->dirty(rig.now));

    // Pill taps (undo blocked while Overdub, then enabled in Looping).
    hub->status.liveState.store(static_cast<std::int32_t>(base::capture::LiveState::Looping),
                                std::memory_order_release);
    sv.liveRetro = false;
    rig.frame(1);
    rig.tap(1152.0f, 184.0f); // UNDO x2
    CHECK(hasCmd(rig.cmds, "live.undoLayer"));
    rig.tap(1050.0f, 184.0f); // OVERDUB
    CHECK(hasCmd(rig.cmds, "live.overdub"));
    rig.press(hal::Control::ExtUndo);
    rig.press(hal::Control::Shift);
    rig.press(hal::Control::Rec); // SHIFT+Rec with canOverdub() -> live.overdub
    rig.release(hal::Control::Shift);
    rig.press(hal::Control::Rec); // Rec -> live.arm
    CHECK(hasCmd(rig.cmds, "live.arm"));

    // StripOwner: nudge formatting & SHIFT+knob1 source.
    auto* so = dynamic_cast<gui::StripOwner*>(rig.shell->body());
    REQUIRE(so != nullptr);
    const auto* trkSpec = so->stripSpec("live.track");
    const auto* nudgeSpec = so->stripSpec("live.nudge");
    REQUIRE(trkSpec != nullptr);
    REQUIRE(nudgeSpec != nullptr);
    gui::ParamColumnModel cm{};
    cm.spec = nudgeSpec;
    so->stripColumn(3, cm);
    CHECK(cm.valueText.find("ms") != std::string_view::npos);
    CHECK(so->stripSteps(0, *trkSpec, false) == 0);
    CHECK(so->stripSteps(3, *nudgeSpec, false) == -1);
    rig.shell->state().shift = true;
    CHECK(so->stripTurn(0, *trkSpec, 1, false));
    rig.shell->state().shift = false;
    CHECK(so->stripTurn(3, *nudgeSpec, 1, false));
    CHECK(hasCmd(rig.cmds, "live.nudge"));

    // RailOwner draw/state/activate (UNLOAD, SAVE, SOURCE).
    auto* ro = dynamic_cast<gui::RailOwner*>(rig.shell->body());
    REQUIRE(ro != nullptr);
    gui::RailItemSpec rSpec{};
    gui::RailItemState rSt{};
    for (int i = 0; i < 5; ++i)
        ro->railState(i, rSpec, rSt);
    CHECK(ro->railActivate(1, rSpec, -1.0f, -1.0f)); // SOURCE picker
    rig.press(hal::Control::Back);
    CHECK(ro->railActivate(4, rSpec, -1.0f, -1.0f)); // SAVE
    CHECK(hasCmd(rig.cmds, "live.save"));
    CHECK(ro->railActivate(3, rSpec, -1.0f, -1.0f)); // UNLOAD
    CHECK(hasCmd(rig.cmds, "live.unload"));

    // Leaving sends live.screen 0.
    rig.shell->home();
    rig.frame();
    CHECK(hasCmdArgs(rig.cmds, "live.screen", 0, 0, 0));
}

// ====================================================================================================================
// 9. ShellPopups.cpp
// ====================================================================================================================

TEST_CASE("COV4: ShellPopups modal encoders, depth refusal, blocksHome, typeText/textKey, syncSceneBpmPrompt, "
          "presentSpec all kinds",
          "[gui][cov4][shellpopups]")
{
    Cov4Rig rig(false);
    rig.params.addSpec("track.volume", makeSpec("VOL", gui::ColumnSpec::Kind::Integer, 0.0f, 127.0f, 1.0f, 1.0f));
    rig.params.addSpec("track.pan",
                       makeSpec("PAN", gui::ColumnSpec::Kind::Integer, -64.0f, 64.0f, 1.0f, 1.0f, false, true));
    rig.params.addSpec(
        "test.enum", makeSpec("ENUM", gui::ColumnSpec::Kind::Enum, 0.0f, 3.0f, 1.0f, 1.0f, false, false, &fmtEnumSeg));
    rig.params.set("track.volume", rig.shell->state().trackScope(1), 50.0f);
    rig.params.set("track.pan", rig.shell->state().trackScope(1), 0.0f);

    // Register all PopupSpec::Kind variants.
    rig.popups.add({gui::PopupSpec::Kind::List, "t.list", "LIST", &kBoundListSpec, {}, {}, 0.0, {}, nullptr});
    rig.popups.add({gui::PopupSpec::Kind::Grid, "t.grid", "GRID", &kBoundGridSpec, {}, {}, 0.0, {}, nullptr});
    rig.popups.add({gui::PopupSpec::Kind::Setting, "t.set", "SET", nullptr, {}, {}, 0.0, {}, nullptr});
    rig.popups.add({gui::PopupSpec::Kind::Modal, "t.modal", "MOD", nullptr, kSpecBindings, {}, 0.0, {}, nullptr});
    rig.popups.add({gui::PopupSpec::Kind::Dialog, "t.dlg", "DLG", nullptr, {}, {}, 0.0, {}, nullptr});
    rig.popups.add({gui::PopupSpec::Kind::Message, "t.msg", "MSG", nullptr, {}, {}, 0.0, {}, nullptr});
    rig.popups.add({gui::PopupSpec::Kind::Toast, "t.toast", "TOAST", nullptr, {}, {}, 0.0, {}, nullptr});

    for (const std::string_view id : {"t.list", "t.grid", "t.set", "t.modal", "t.dlg", "t.msg"})
    {
        REQUIRE(rig.shell->open(id));
        rig.frame(1);
        rig.shell->home();
        rig.frame(1);
    }
    REQUIRE(rig.shell->open("t.toast"));
    rig.frame(1);
    CHECK_FALSE(rig.shell->open("nonexistent.popup"));

    // Bound modal: swallows unbound encoders, forwards text/textKey, touch drag on strip.
    auto* mod = static_cast<BoundModalPopup*>(rig.shell->showPopup(std::make_unique<BoundModalPopup>(true)));
    REQUIRE(mod != nullptr);
    rig.frame(1);
    rig.turn(hal::Control::Knob1, 3);
    CHECK(mod->knobEvents == 1);
    rig.turn(hal::Control::Knob2, 5); // unbound -> swallowed, pan untouched
    CHECK(std::fabs(rig.params.get("track.pan", rig.shell->state().trackScope(1))) < 1e-4f);
    CHECK(rig.shell->typeText("hi"));
    CHECK(mod->lastText == "hi");
    CHECK(rig.shell->textKey(gui::TextKey::Return));
    CHECK(mod->lastKey == static_cast<int>(gui::TextKey::Return));
    rig.touchDown(100.0f, L::stripY + 40.0f);
    rig.touchDrag(100.0f, L::stripY + 10.0f);
    rig.touchUp(100.0f, L::stripY + 10.0f);

    // Depth limit = 2 refuses non-Message popups, allows Message.
    rig.shell->showPopup(std::make_unique<BoundModalPopup>(false));
    CHECK(rig.shell->popupDepth() == 2);
    CHECK(rig.shell->showPopup(std::make_unique<BoundModalPopup>(false)) == nullptr);
    gui::MessageRequest stackMsg{};
    stackMsg.icon = gui::glyph::Kind::Info;
    stackMsg.title = "Stack";
    stackMsg.lines = {"OK"};
    stackMsg.buttons = {{"OK", gui::ButtonStyle::Primary}};
    stackMsg.defaultButton = 0;
    stackMsg.cancelButton = 0;
    rig.shell->showMessage(std::move(stackMsg));
    CHECK(rig.shell->popupDepth() == 3);
    rig.shell->state().reduceMotion = true;
    rig.shell->home();
    rig.frame(1);
    CHECK(rig.shell->popupDepth() == 0);

    // Progress blocks HOME.
    auto* prog = rig.shell->showProgress({"WORK", "Step", false, {}});
    REQUIRE(prog != nullptr);
    rig.shell->home();
    CHECK(rig.shell->popupDepth() == 1);
    prog->done();
    rig.frame(1);
    CHECK(rig.shell->popupDepth() == 0);

    // showOptionList -> presentEnum fallback.
    rig.shell->showOptionList("test.enum");
    rig.frame(1);
    rig.chooseList(2);
    CHECK(std::fabs(rig.params.get("test.enum", rig.shell->state().trackScope(1)) - 2.0f) < 1e-4f);

    // syncSceneBpmPrompt fallback (valid scene + bpm, then clear).
    rig.shell->state().sceneBpmPrompt.pending = true;
    rig.shell->state().sceneBpmPrompt.scene = 1;
    rig.shell->state().sceneBpmPrompt.bpm = 132.5f;
    rig.frame(1);
    CHECK(hasTextContaining(rig.dl, "Apply SCENE 02 BPM"));
    rig.shell->state().sceneBpmPrompt.pending = false;
    rig.frame(1);
    CHECK(rig.shell->popupDepth() == 0);

    // syncSceneBpmPrompt fallback with unknown scene/bpm.
    rig.shell->state().sceneBpmPrompt.pending = true;
    rig.shell->state().sceneBpmPrompt.scene = -1;
    rig.shell->state().sceneBpmPrompt.bpm = 0.0f;
    rig.frame(1);
    CHECK(hasTextContaining(rig.dl, "Apply the target scene"));
    rig.confirmMsg(2);
    CHECK(hasCmd(rig.cmds, "scene.bpmPrompt.apply"));
}

// ====================================================================================================================
// 10. Afs.cpp
// ====================================================================================================================

TEST_CASE("COV4: Afs formatters, ownership helpers, applyAfsOwner, confirmMoveAfsOwner", "[gui][cov4][afs]")
{
    const auto all = gui::screens::afsParams();
    REQUIRE(all.size() >= 17u);
    CHECK(gui::screens::afsParam("afs.missing") == nullptr);
    CHECK(gui::screens::afsColumn("afs.lpCutoff") != nullptr);

    char buf[48]{};
    auto fmt = [&](std::string_view key, float val) -> std::string
    {
        const auto* c = gui::screens::afsColumn(key);
        REQUIRE(c != nullptr);
        const int n = c->formatValue(val, buf, static_cast<int>(sizeof buf));
        return std::string(buf, static_cast<std::size_t>(std::max(0, n)));
    };
    CHECK(fmt("afs.active", 0.0f) == "OFF");
    CHECK(fmt("afs.active", 1.0f) == "ON");
    CHECK(fmt("afs.active", 9.0f).empty()); // out-of-range enum label
    CHECK(fmt("afs.insertTrack", 0.0f) == "MASTER");
    CHECK(fmt("afs.insertTrack", 5.0f) == "TRACK 5");
    CHECK(fmt("afs.insertOrder", 1.0f) == "POST FX");
    CHECK(fmt("afs.processor", 0.0f) == "EXTERNAL");
    CHECK(fmt("afs.drive", 512.0f) == "512");
    CHECK(fmt("afs.lpCutoff", 0.0f) == "20 Hz");
    CHECK(fmt("afs.lpCutoff", 1023.0f) == "20.0 kHz");
    CHECK(fmt("afs.hpCutoff", 0.0f) == "OFF");
    CHECK(fmt("afs.hpCutoff", 1.0f) == "20 Hz");
    CHECK(fmt("afs.hpCutoff", 1023.0f) == "2.00 kHz");
    CHECK(fmt("afs.resonance", 1023.0f) == "100 %");
    CHECK(fmt("afs.envAmount", 0.0f) == "0 %");
    CHECK(fmt("afs.envAmount", -25.0f) == "-25 %");
    CHECK(fmt("afs.envDecay", 0.0f) == "10 ms");
    CHECK(fmt("afs.envDecay", 127.0f) == "4.00 s");
    CHECK(fmt("afs.latency", -1.0f) == "FAILED");
    CHECK(fmt("afs.latency", 0.0f) == "--");
    CHECK(fmt("afs.latency", 36.0f) == "36 smp");
    CHECK(fmt("afs.targetRack", 3.0f) == "R04");

    CHECK(gui::screens::formatAfsTarget(0, 0, 0, nullptr, 0).empty());
    CHECK(gui::screens::formatAfsTarget(0, 0, 0, buf, static_cast<int>(sizeof buf)) == "Master");
    CHECK(gui::screens::formatAfsTarget(1, 2, 0, buf, static_cast<int>(sizeof buf)) == "R03");
    CHECK(gui::screens::formatAfsTarget(2, 2, 0, buf, static_cast<int>(sizeof buf)) == "R03");
    CHECK(gui::screens::formatAfsTarget(2, 2, 5, buf, static_cast<int>(sizeof buf)) == "R03>T05");

    // Without afs.targetKind spec -> dispatches afs.moveOwner command.
    Cov4Rig rig;
    rig.params.addSpec("afs.active", *gui::screens::afsColumn("afs.active"));
    rig.params.addSpec("afs.insertTrack", *gui::screens::afsColumn("afs.insertTrack"));
    rig.params.set("afs.active", 0u, 1.0f);
    rig.params.set("afs.insertTrack", 0u, 2.0f);
    CHECK(gui::screens::afsOwnerDiffers(rig.shell.get(), 2, 0, 5));
    int moved = 0;
    gui::screens::confirmMoveAfsOwner(rig.shell.get(), 2, 0, 5, [&] { ++moved; });
    rig.frame(1);
    rig.confirmMsg(1);
    CHECK(moved == 1);
    CHECK(hasCmdArgs(rig.cmds, "afs.moveOwner", 2, 0, 5));

    // With full afs.* specs -> writes values directly, immediate move when owner matches.
    rig.params.addAfsSpecs();
    rig.params.set("afs.targetKind", 0u, 2.0f);
    rig.params.set("afs.targetRack", 0u, 0.0f);
    CHECK_FALSE(gui::screens::afsOwnerDiffers(rig.shell.get(), 2, 0, 5));
    gui::screens::confirmMoveAfsOwner(rig.shell.get(), 2, 0, 5, [&] { ++moved; });
    CHECK(moved == 2);
}

// ====================================================================================================================
// 11. LfoScreen.cpp
// ====================================================================================================================

TEST_CASE("COV4: LfoScreen stale destination, sync divisions, stepHeld lock overlay, live hit restart, rail",
          "[gui][cov4][lfo]")
{
    Cov4Rig rig;
    const auto scope = rig.shell->state().trackScope(1);
    rig.params.addSpec("lfo.speed", makeSpec("SPEED", gui::ColumnSpec::Kind::Integer, 0.0f, 127.0f, 1.0f, 1.0f, true));
    rig.params.addSpec("lfo.depth", makeSpec("DEPTH", gui::ColumnSpec::Kind::Integer, 0.0f, 127.0f, 1.0f, 1.0f, true));
    rig.params.addSpec("lfo.phase", makeSpec("PHASE", gui::ColumnSpec::Kind::Integer, 0.0f, 127.0f, 1.0f, 1.0f, true));
    rig.params.addSpec("lfo.shape", makeSpec("SHAPE", gui::ColumnSpec::Kind::Enum, 0.0f, 5.0f));
    rig.params.addSpec("lfo.sync", makeSpec("SYNC", gui::ColumnSpec::Kind::Bool, 0.0f, 1.0f));
    rig.params.addSpec("lfo.syncTable", makeSpec("SYNC TABLE", gui::ColumnSpec::Kind::Bool, 0.0f, 1.0f));
    rig.params.addSpec("lfo.triggerMode", makeSpec("MODE", gui::ColumnSpec::Kind::Enum, 0.0f, 2.0f));
    rig.params.addSpec("lfo.randomSeeds", makeSpec("RND", gui::ColumnSpec::Kind::Bool, 0.0f, 1.0f));
    rig.params.addSpec("lfo.bypass", makeSpec("BYPASS", gui::ColumnSpec::Kind::Bool, 0.0f, 1.0f));
    rig.params.set("lfo.sync", scope, 1.0f);
    rig.params.set("lfo.syncTable", scope, 1.0f);
    rig.params.set("lfo.speed", scope, 40.0f);
    rig.params.set("lfo.depth", scope, 100.0f);
    rig.params.set("lfo.triggerMode", scope, 2.0f); // ONE SHOT
    rig.params.setLock("lfo.depth", scope, 1, 32.0f);

    std::array<gui::screens::LfoTarget, 3> targets{{{"NONE", -1}, {"PITCH", 10}, {"FX1 CUT", 20}}};
    gui::screens::LfoTargetsView tv{};
    tv.targets = targets;
    tv.current = 2;
    tv.name = "FX1 CUT";
    tv.none = false;
    tv.stale = true;
    rig.views["lfo.targets"] = &tv;

    rig.shell->state().playing = true;
    rig.shell->state().stepHeld = 1;
    REQUIRE(rig.shell->open("track.lfo"));
    rig.frame(2);
    CHECK(rig.shell->body()->dirty(rig.now));

    // RailOwner actions & stale draw.
    auto* ro = dynamic_cast<gui::RailOwner*>(rig.shell->body());
    REQUIRE(ro != nullptr);
    gui::RailItemSpec rSpec{};
    rSpec.kind = gui::RailItemSpec::Kind::Option;
    rSpec.label = "DESTINATION";
    rSpec.binds = "lfo.destination";
    gui::RailItemState rSt{};
    ro->railState(0, rSpec, rSt);
    CHECK(rSt.value == "FX1 CUT");
    gui::RectF rect{};
    CHECK(ro->railRect(0, rSpec, rect));
    CHECK(ro->railActivate(0, rSpec, -1.0f, -1.0f));
    rig.press(hal::Control::Back);
    CHECK(ro->railActivate(1, rSpec, -1.0f, -1.0f));
    rig.press(hal::Control::Back);
    CHECK(ro->railActivate(2, rSpec, -1.0f, -1.0f));
    rig.press(hal::Control::Back);
    CHECK_FALSE(ro->railActivate(3, rSpec, -1.0f, -1.0f));

    // StripOwner: stepHeld blocks turn; releasing allows sync speed & destination turn.
    auto* so = dynamic_cast<gui::StripOwner*>(rig.shell->body());
    REQUIRE(so != nullptr);
    const auto* destSpec = so->stripSpec("lfo.destination");
    REQUIRE(destSpec != nullptr);
    CHECK(so->stripSpec("unknown") == nullptr);
    gui::ParamColumnModel cm{};
    cm.spec = destSpec;
    so->stripColumn(3, cm);
    CHECK(cm.inactive);
    CHECK_FALSE(so->stripTurn(3, *destSpec, -1, false)); // blocked while stepHeld > 0

    rig.shell->state().stepHeld = 0;
    CHECK(so->stripTurn(0, *rig.params.spec("lfo.speed"), 1, false));
    CHECK(so->stripTurn(3, *destSpec, -1, false));
    CHECK(hasCmd(rig.cmds, "lfo.setDestination"));

    // Free running mode with !playing turns off live dot.
    rig.params.set("lfo.sync", scope, 0.0f);
    rig.shell->state().playing = false;
    rig.frame(1);
    CHECK_FALSE(rig.shell->body()->dirty(rig.now));
}

// ====================================================================================================================
// 12. MidiTrackScreen.cpp
// ====================================================================================================================

TEST_CASE("COV4: MidiTrackScreen NOTE (chord & AS-1) and CC1/CC2 cards, toggles, SHIFT cc step",
          "[gui][cov4][miditrack]")
{
    Cov4Rig rig;
    const auto scope = rig.shell->state().trackScope(1);
    rig.params.addSpec("track.type", makeSpec("TYPE", gui::ColumnSpec::Kind::Enum, 0.0f, 4.0f));
    rig.params.addSpec("midi.note", makeSpec("NOTE", gui::ColumnSpec::Kind::Integer, 0.0f, 127.0f, 1.0f, 1.0f));
    rig.params.addSpec("midi.note2", makeSpec("NOTE2", gui::ColumnSpec::Kind::Integer, -127.0f, 127.0f, 1.0f, 1.0f));
    rig.params.addSpec("midi.note3", makeSpec("NOTE3", gui::ColumnSpec::Kind::Integer, -127.0f, 127.0f, 1.0f, 1.0f));
    rig.params.addSpec("midi.note4", makeSpec("NOTE4", gui::ColumnSpec::Kind::Integer, -127.0f, 127.0f, 1.0f, 1.0f));
    rig.params.addSpec("midi.pitchBendActive", makeSpec("PB ACT", gui::ColumnSpec::Kind::Bool, 0.0f, 1.0f));
    rig.params.addSpec("midi.cc1.p3.cc", makeSpec("CC3", gui::ColumnSpec::Kind::Integer, 0.0f, 127.0f, 1.0f, 1.0f));
    rig.params.addSpec("midi.cc1.p3.active", makeSpec("ACT3", gui::ColumnSpec::Kind::Bool, 0.0f, 1.0f));
    rig.params.addSpec("midi.cc2.p1.cc", makeSpec("CC1", gui::ColumnSpec::Kind::Integer, 0.0f, 127.0f, 1.0f, 1.0f));
    rig.params.addSpec("midi.cc2.p1.active", makeSpec("ACT1", gui::ColumnSpec::Kind::Bool, 0.0f, 1.0f));
    rig.params.set("track.type", scope, 2.0f); // MIDI
    rig.params.set("midi.note", scope, 60.0f);
    rig.params.set("midi.note2", scope, 4.0f);
    rig.params.set("midi.cc1.p3.cc", scope, 7.0f);
    rig.params.set("midi.cc2.p1.cc", scope, 71.0f);

    // MIDI NOTE
    REQUIRE(rig.shell->open("track.note"));
    rig.frame(2);
    rig.selTurn(1);
    rig.selPush();
    // Tap white key for E5 (different from C5=60): normal sets NOTE, SHIFT+tap sets chord NOTE3.
    const float keyX = gui::PianoKeyboard::whiteX(9) + 20.0f;
    const float keyY = gui::PianoKeyboard::kKeyY + 240.0f;
    rig.press(hal::Control::Shift);
    rig.tap(keyX, keyY);
    rig.release(hal::Control::Shift);
    CHECK(std::fabs(rig.params.get("midi.note3", scope)) > 0.5f);
    rig.tap(keyX, keyY);
    // Switch to AS-1 -> rebinds kAs1NoteStrip (no chord).
    rig.params.set("track.type", scope, 3.0f);
    rig.frame(1);

    // MIDI CC1
    constexpr gui::RectF kCcArea{104.0f, 188.0f, 1072.0f, 464.0f};
    REQUIRE(rig.shell->open("track.cc1"));
    rig.frame(2);
    rig.selPush(); // toggles pitchBendActive
    CHECK(rig.params.get("midi.pitchBendActive", scope) > 0.5f);
    rig.shiftSelPush(); // Pitch Bend has empty id -> safe no-op
    rig.selTurn(2);     // focus card 2 (cc1.p3)
    const auto tRect = gui::CcCard::toggleIn(kCcArea, 2);
    rig.tap(tRect.x + tRect.w * 0.5f, tRect.y + tRect.h * 0.5f);
    CHECK(rig.params.get("midi.cc1.p3.active", scope) > 0.5f);
    const auto cRect = gui::CcCard::cardIn(kCcArea, 2);
    rig.tap(cRect.x + cRect.w * 0.5f, cRect.y + cRect.h * 0.5f); // 2nd tap opens CC list popup

    // StripOwner: inactive column + SHIFT turn steps CC number.
    auto* so = dynamic_cast<gui::StripOwner*>(rig.shell->body());
    REQUIRE(so != nullptr);
    gui::ColumnSpec dummy{};
    gui::ParamColumnModel cm{};
    cm.spec = &dummy;
    so->stripColumn(1, cm);
    CHECK(cm.inactive);
    rig.shell->state().shift = true;
    CHECK(so->stripTurn(0, dummy, 1, false)); // empty id handled
    CHECK(so->stripTurn(2, dummy, 3, false));
    CHECK(std::fabs(rig.params.get("midi.cc1.p3.cc", scope) - 10.0f) < 1e-4f);
    rig.shell->state().shift = false;
    CHECK_FALSE(so->stripTurn(2, dummy, 1, false));

    // MIDI CC2
    REQUIRE(rig.shell->open("track.cc2"));
    rig.frame(2);
    CHECK(rig.shell->current().id == "track.cc2");
}

// ====================================================================================================================
// 13. EffectIcon.cpp
// ====================================================================================================================

TEST_CASE("COV4: EffectIcon family lookup, SVG generation, warm, primitives, cached & scaled draw",
          "[gui][cov4][effecticon]")
{
    gui::EffectIcon::warm();
    const auto icons = gui::effectIcons();
    REQUIRE(icons.size() >= 15u);

    CHECK(gui::iconIdFor({}) == "none");
    CHECK(gui::iconIdFor("none") == "none");
    CHECK(gui::iconIdFor("chorus") == "chorus");
    CHECK(gui::iconIdFor("nonexistent_fx_xyz") == "ext");
    CHECK(gui::findEffectIcon("nonexistent_fx_xyz") == nullptr);

    gui::DrawList dl;
    for (const auto& def : icons)
    {
        const std::string svg = gui::effectIconSvg(def);
        CHECK(svg.find("<svg") == 0u);
        CHECK(svg.find(std::string(def.id)) != std::string::npos);
        for (const float sz : {16.0f, 24.0f, 36.0f, 40.0f, 48.0f, 64.0f})
        {
            CHECK(gui::EffectIcon::primitives(def.id, sz) > 0u);
            gui::EffectIcon::draw(dl, def.id, 10.0f, 20.0f, sz, 0xFFEEDDCCu);
        }
    }
    // Unknown id falls back to ext.
    CHECK(gui::EffectIcon::primitives("unknown_id", 24.0f) == gui::EffectIcon::primitives("ext", 24.0f));
    CHECK_FALSE(dl.commands().empty());
}

// ====================================================================================================================
// 14. SettingPopup.cpp
// ====================================================================================================================

TEST_CASE("COV4: SettingPopup skip disabled, nested list >= 9, edit/confirm/revert, touch, textKey",
          "[gui][cov4][settingpopup]")
{
    const auto numSpec = makeSpec("GAIN", gui::ColumnSpec::Kind::Integer, 0.0f, 100.0f, 10.0f, 1.0f);
    int lastRow = -1, lastOpt = -1;
    float lastVal = -1.0f;
    int commits = 0;

    gui::SettingRequest req{};
    req.title = "TEST SETTINGS";
    req.rows.push_back({"Disabled", {"A", "B"}, 0, nullptr, 0.0f, true, false});
    req.rows.push_back({"EnumShort", {"Off", "On"}, 0, nullptr, 0.0f, false, false});
    req.rows.push_back({"Numeric", {}, 0, &numSpec, 20.0f, false, false});
    req.rows.push_back({"Action", {}, 0, nullptr, 0.0f, false, true});
    req.rows.push_back({"LongEnum", {"0", "1", "2", "3", "4", "5", "6", "7", "8"}, 1, nullptr, 0.0f, false, false});
    req.onCommit = [&](int row, int opt, float val)
    {
        lastRow = row;
        lastOpt = opt;
        lastVal = val;
        ++commits;
    };

    Cov4Rig rig(false);
    auto* popup = static_cast<gui::SettingPopup*>(rig.shell->showPopup(std::make_unique<gui::SettingPopup>(req)));
    REQUIRE(popup != nullptr);
    rig.frame(2);
    CHECK(popup->focusedRow() == 1); // skipped disabled row 0
    CHECK(hasText(rig.dl, "TEST SETTINGS"));

    // Edit enum via Return/Left/Right, revert via Escape.
    CHECK(popup->textKey(gui::TextKey::Return));
    CHECK(popup->editing());
    CHECK(popup->textKey(gui::TextKey::Right));
    CHECK(popup->row(1).current == 1);
    CHECK(popup->textKey(gui::TextKey::Escape)); // reverts to 0
    CHECK_FALSE(popup->editing());
    CHECK(popup->row(1).current == 0);

    // Edit numeric coarse & fine (SHIFT), confirm commit.
    CHECK(popup->textKey(gui::TextKey::Down));
    CHECK(popup->focusedRow() == 2);
    CHECK(popup->textKey(gui::TextKey::Right)); // enters edit
    CHECK(popup->editing());
    rig.shell->state().shift = true;
    rig.selTurn(3); // +3 fine
    rig.shell->state().shift = false;
    rig.selTurn(1); // +10 coarse
    rig.selPush();  // confirm
    CHECK(commits == 1);
    CHECK(lastRow == 2);
    CHECK(std::fabs(lastVal - 33.0f) < 1e-4f);

    // Action row commits immediately.
    CHECK(popup->textKey(gui::TextKey::Down));
    CHECK(popup->focusedRow() == 3);
    CHECK(popup->textKey(gui::TextKey::Return));
    CHECK(commits == 2);
    CHECK(lastRow == 3);

    // LongEnum (>= 9 options) opens nested ListPopup and commits selection.
    CHECK(popup->textKey(gui::TextKey::Down));
    CHECK(popup->focusedRow() == 4);
    rig.selPush();
    rig.frame(1);
    CHECK(rig.shell->popupDepth() == 2);
    rig.chooseList(4);
    CHECK(commits == 3);
    CHECK(lastRow == 4);
    CHECK(lastOpt == 4);

    // Touch row select, value tap, title X close.
    const auto b = popup->bounds();
    rig.tap(b.x + 80.0f, b.y + L::popupTitleH + L::rowH * 1.0f + 20.0f);
    CHECK(popup->focusedRow() == 1);
    rig.tap(b.x + b.w - 80.0f, b.y + L::popupTitleH + L::rowH * 1.0f + 20.0f);
    CHECK(popup->editing());
    CHECK_FALSE(popup->textKey(gui::TextKey::Tab));
    rig.tap(b.x + b.w - 20.0f, b.y + 20.0f); // close X
    CHECK(rig.shell->popupDepth() == 0);

    // Outside tap closes.
    auto* popup2 = static_cast<gui::SettingPopup*>(rig.shell->showPopup(std::make_unique<gui::SettingPopup>(req)));
    REQUIRE(popup2 != nullptr);
    rig.frame(1);
    rig.tap(10.0f, 10.0f);
    CHECK(rig.shell->popupDepth() == 0);
}
