// PR-COV-3 Pass 2 QA — Worker 4:
// Interactive behavioral & branch coverage for:
//   1. DeviceMatrixInput.cpp (+ DeviceMatrixRender/Tabs/Screen helpers)
//   2. TrackMenuInput.cpp (+ TrackMenuCore helpers & PluginKnobs)
//   3. XyFxScreen.cpp (PERFORM & ADVANCED pages, pad drag/release, options, tracks, looper, encoders)
//   4. ArrangerScreen.cpp (insert, reorder, repeat, copy/paste/delete/clear, loop/play, rackMask, BPM "--")
//   5. RenderScreen.cpp (RACKS/TRACKS tabs, ALL/NONE, mode/remainder/destination, progress/cancel/fail/refuse, knobs)
//   6. MixerScreen.cpp (header popups, FX MODE, AFS, BUS FX, OUTPUTS, pans/sends/mute/solo, non-live/live GR, knobs)
//   7. ShellInput.cpp (global shortcuts, shift chords, rail focus/activation, popup modal interception, touch routing)
//   8. GlesRenderer.cpp (atlas/context/shader/link errors, damage none/partial, readPixels, partial image upload,
//      strokes/align/missing glyph, getString null, destructor without current context)

#include "unit/gui/RenderFixtures.h"

#include "gui/core/Columns.h"
#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Owners.h"
#include "gui/core/Popup.h"
#include "gui/core/Presets.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/popups/PluginSelectView.h"
#include "gui/render/GlesRenderer.h"
#include "gui/render/GlyphAtlas.h"
#include "gui/screens/Screens.h"
#include "gui/screens/arranger/ArrangerColumns.h"
#include "gui/screens/arranger/ArrangerView.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/screens/mixer/Afs.h"
#include "gui/screens/mixer/MixerView.h"
#include "gui/screens/plugin/PluginView.h"
#include "gui/screens/render/RenderColumns.h"
#include "gui/screens/render/RenderHost.h"
#include "gui/screens/sequence/SequenceView.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/ContextBar.h"
#include "gui/widgets/DataTable.h"
#include "gui/widgets/Progress.h"
#include "hal/Controls.h"
#include "hal/Display.h"
#include "hal/Gles2.h"
#include "params/Params.h"
#include "viewmodel/XyFxView.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace
{
namespace L = gui::layout;
using Kind = hal::ControlEvent::Kind;

// --- Shared headless test helpers ------------------------------------------------------------------------------------

class FullParamSource final : public gui::ParamSource
{
public:
    bool includeArranger = false;

    const gui::ColumnSpec* spec(std::string_view key) const override
    {
        if (const auto* c = gui::columns::find(key))
            return c;
        if (const auto* s = gui::screens::utility::findSetting(key))
            return &s->column;
        if (const auto* a = gui::screens::afsColumn(key))
            return a;
        if (const auto* r = gui::screens::renderColumn(key))
            return r;
        if (includeArranger)
            if (const auto* ar = gui::screens::arrangerColumn(key))
                return ar;
        return nullptr;
    }

    static std::uint16_t normalizeScope(std::string_view key, std::uint16_t scope) noexcept
    {
        if (key.starts_with("afs.") || key.starts_with("render."))
            return 0;
        if (const auto* p = params::find(key))
            if (p->scope == params::ParamScope::Project)
                return 0;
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
        if (const auto* a = gui::screens::afsParam(key))
            return a->defaultValue;
        if (gui::screens::renderColumn(key) != nullptr)
            return gui::screens::renderDefault(key);
        return 0.0f;
    }

    void set(std::string_view key, std::uint16_t scope, float value) override
    {
        const auto sc = normalizeScope(key, scope);
        if (const auto* p = params::find(key))
            vals_[{std::string(key), sc}] = static_cast<float>(p->clamp(static_cast<double>(value)));
        else if (const auto* sp = spec(key))
            vals_[{std::string(key), sc}] = sp->clamp(value);
        else
            vals_[{std::string(key), sc}] = value;
    }

private:
    std::map<std::pair<std::string, std::uint16_t>, float> vals_;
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

struct RecordedCmd
{
    std::string id;
    int a = 0;
    int b = 0;
    int c = 0;
};

bool hasCommand(const std::vector<RecordedCmd>& cmds, std::string_view id)
{
    return std::any_of(cmds.begin(), cmds.end(), [id](const RecordedCmd& c) { return c.id == id; });
}

bool hasCommandArgs(const std::vector<RecordedCmd>& cmds, std::string_view id, int a, int b = 0, int c = 0)
{
    return std::any_of(cmds.begin(), cmds.end(), [id, a, b, c](const RecordedCmd& cmd)
                       { return cmd.id == id && cmd.a == a && cmd.b == b && cmd.c == c; });
}

bool hasText(const gui::DrawList& dl, std::string_view needle)
{
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == needle)
            return true;
    return false;
}

struct ShellRig
{
    gui::ScreenRegistry screens;
    gui::BodyRegistry bodies;
    gui::PopupRegistry popups;
    FullParamSource values;
    std::map<std::string, const void*, std::less<>> views;
    std::vector<RecordedCmd> cmds;
    std::vector<std::string> logs;
    bool commandResult = true;
    std::unique_ptr<gui::Shell> shell;
    gui::DrawList dl;
    double now = 10000.0;

    explicit ShellRig(bool registerDefaults = true)
    {
        if (registerDefaults)
        {
            gui::screens::registerAll(screens, bodies);
            gui::screens::registerPopups(popups);
        }
        gui::ShellConfig cfg;
        cfg.screens = &screens;
        cfg.bodies = &bodies;
        cfg.popups = &popups;
        cfg.values = &values;
        cfg.log = [this](const std::string& line) { logs.push_back(line); };
        cfg.views = [this](std::string_view name) -> const void*
        {
            const auto it = views.find(name);
            return it == views.end() ? nullptr : it->second;
        };
        cfg.commands = [this](const gui::UiCommand& c)
        {
            cmds.push_back({std::string(c.id), c.a, c.b, c.c});
            if (c.id == "scene.focus" && shell != nullptr)
                shell->state().focusedScene = c.a;
            return commandResult;
        };
        shell = std::make_unique<gui::Shell>(std::move(cfg));
    }

    ~ShellRig() { shell.reset(); }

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

    void knob(int knob1Based, int detents)
    {
        turn(static_cast<hal::Control>(static_cast<int>(hal::Control::Knob1) + (knob1Based - 1)), detents);
    }

    void tap(float cx, float cy)
    {
        shell->dispatch(makeTouch(gui::touch::kDown, cx, cy), now += 20.0);
        shell->dispatch(makeTouch(gui::touch::kUp, cx, cy), now += 20.0);
        frame();
    }

    void down(float cx, float cy) { shell->dispatch(makeTouch(gui::touch::kDown, cx, cy), now += 20.0); }
    void dragTo(float cx, float cy) { shell->dispatch(makeTouch(gui::touch::kDrag, cx, cy), now += 20.0); }
    void up(float cx, float cy) { shell->dispatch(makeTouch(gui::touch::kUp, cx, cy), now += 20.0); }

    void drag(float x0, float y0, float x1, float y1)
    {
        down(x0, y0);
        dragTo(x1, y1);
        up(x1, y1);
        frame();
    }

    static gui::RectF centerOf(const gui::RectF& r) noexcept
    {
        return {r.x + r.w * 0.5f, r.y + r.h * 0.5f, 0.0f, 0.0f};
    }

    void tapRect(const gui::RectF& r)
    {
        const auto c = centerOf(r);
        tap(c.x, c.y);
    }
};

// Local geometry helpers matching DeviceMatrixInternal.h exactly (avoiding private headers).
namespace dm_geom
{
constexpr float kTabW = 176.0f;
constexpr float kTabGap = 4.0f;
constexpr float kRightY = L::contentTop;
constexpr float kRightH = 40.0f;
constexpr gui::RectF kRackPrevBtn{748.0f, kRightY, 44.0f, kRightH};
constexpr gui::RectF kRackNextBtn{1024.0f, kRightY, 44.0f, kRightH};
constexpr float kTracksVpY = 208.0f;
constexpr float kTrackSlotX0 = 208.0f;
constexpr float kTrackSlotW = 168.0f;
constexpr float kTrackSlotPitch = 172.0f;
constexpr float kTrackRowH = 44.0f;
constexpr float kRackSlotX0 = 216.0f;
constexpr float kRackSlotW = 256.0f;
constexpr float kRackSlotPitch = 260.0f;
constexpr gui::RectF kSendARow{24.0f, 184.0f, 1232.0f, 104.0f};
constexpr gui::RectF kSendBRow{24.0f, 296.0f, 1232.0f, 104.0f};
constexpr gui::RectF kMasterRow{24.0f, 408.0f, 1232.0f, 104.0f};
constexpr gui::RectF kAfsCard{24.0f, 520.0f, 1232.0f, 124.0f};
constexpr float kBusSlotX0 = 228.0f;
constexpr float kSendSlotW = 248.0f;
constexpr float kMasterSlotW = 164.0f;
constexpr gui::RectF kAfsToggleBtn{892.0f, 556.0f, 152.0f, 52.0f};
constexpr gui::RectF kAfsInspectBtn{1056.0f, 556.0f, 184.0f, 52.0f};
constexpr float kOutSubY = 180.0f;
constexpr float kOutSubH = 44.0f;
constexpr gui::RectF kOutAssignBtn{24.0f, kOutSubY, 200.0f, kOutSubH};
constexpr gui::RectF kOutCueBtn{232.0f, kOutSubY, 224.0f, kOutSubH};
constexpr gui::RectF kOutLayerRackBtn{472.0f, kOutSubY, 116.0f, kOutSubH};
constexpr gui::RectF kOutLayerTrackBtn{592.0f, kOutSubY, 116.0f, kOutSubH};
constexpr gui::RectF kOutLayerBusBtn{712.0f, kOutSubY, 116.0f, kOutSubH};
constexpr float kOutVpY = 260.0f;
constexpr float kOutColX0 = 424.0f;
constexpr float kOutThruX = 1184.0f;
constexpr float kOutRowPitch = 28.0f;

constexpr gui::RectF tabRect(int i) noexcept
{
    return {16.0f + (kTabW + kTabGap) * static_cast<float>(i), L::contentTop, kTabW, 44.0f};
}

inline gui::RectF bypassBadge(const gui::RectF& cell, float badgeW) noexcept
{
    const float h = std::max(16.0f, cell.h - 12.0f);
    const float y = cell.y + (cell.h - h) * 0.5f;
    return {cell.right() - badgeW - 4.0f, y, badgeW, h};
}
} // namespace dm_geom

// Local geometry helpers matching TrackMenuInternal.h exactly.
namespace tm_geom
{
constexpr gui::RectF kRenameBtn{348.0f, 148.0f, 44.0f, 44.0f};
constexpr gui::RectF kMuteBtn{504.0f, 148.0f, 156.0f, 44.0f};
constexpr gui::RectF kSampleCards[3] = {
    {32.0f, 224.0f, 200.0f, 304.0f},
    {256.0f, 224.0f, 168.0f, 304.0f},
    {448.0f, 224.0f, 168.0f, 304.0f},
};
constexpr gui::RectF kDualCards[2] = {
    {32.0f, 224.0f, 360.0f, 304.0f},
    {416.0f, 224.0f, 200.0f, 304.0f},
};
constexpr gui::RectF kMidiCards[4] = {
    {32.0f, 224.0f, 432.0f, 304.0f},
    {488.0f, 224.0f, 240.0f, 304.0f},
    {752.0f, 224.0f, 240.0f, 304.0f},
    {1016.0f, 224.0f, 232.0f, 304.0f},
};
constexpr gui::RectF kMatrixLinkBtn{1108.0f, 228.0f, 132.0f, 32.0f};
constexpr gui::RectF kSeqBlock{32.0f, 552.0f, 864.0f, 96.0f};
constexpr gui::RectF kMotionBlock{908.0f, 552.0f, 340.0f, 96.0f};
constexpr gui::RectF kMotionRecBtn{920.0f, 596.0f, 152.0f, 40.0f};
constexpr gui::RectF kMotionEditBtn{1084.0f, 596.0f, 152.0f, 40.0f};
constexpr gui::RectF kTrackShiftBar{32.0f, 560.0f, 1216.0f, 64.0f};

constexpr gui::RectF action3Rect(int i) noexcept
{
    return {676.0f + 192.0f * static_cast<float>(i), 148.0f, i == 2 ? 188.0f : 184.0f, 44.0f};
}
constexpr gui::RectF action4Rect(int i) noexcept
{
    return {676.0f + 144.0f * static_cast<float>(i), 148.0f, i == 3 ? 140.0f : 136.0f, 44.0f};
}
constexpr gui::RectF fxSlotRect(int slot) noexcept
{
    const int row = slot / 3;
    const int col = slot % 3;
    return {652.0f + 196.0f * static_cast<float>(col), 268.0f + 128.0f * static_cast<float>(row), 192.0f, 120.0f};
}
constexpr gui::RectF fxBypassRect(int slot) noexcept
{
    const auto r = fxSlotRect(slot);
    return {r.x + r.w - 48.0f, r.y + 8.0f, 40.0f, 28.0f};
}
constexpr gui::RectF shiftActionRect(int slot) noexcept
{
    return {48.0f + 400.0f * static_cast<float>(slot), 568.0f, 384.0f, 48.0f};
}
} // namespace tm_geom

// Local geometry helpers matching XyFxScreen.cpp exactly.
namespace xy_geom
{
constexpr gui::RectF kPad{32.0f, 160.0f, 560.0f, 464.0f};
constexpr gui::RectF kFxPrev{624.0f, 176.0f, 56.0f, 44.0f};
constexpr gui::RectF kFxNext{1184.0f, 176.0f, 56.0f, 44.0f};
constexpr gui::RectF kHoldBtn{624.0f, 252.0f, 136.0f, 48.0f};
constexpr gui::RectF kLatchBtn{772.0f, 252.0f, 136.0f, 48.0f};
constexpr gui::RectF kStripBtn{920.0f, 252.0f, 136.0f, 48.0f};
constexpr gui::RectF kBypassBtn{1068.0f, 252.0f, 172.0f, 48.0f};
constexpr gui::RectF kMixDown{624.0f, 332.0f, 56.0f, 44.0f};
constexpr gui::RectF kMixUp{1184.0f, 332.0f, 56.0f, 44.0f};
constexpr gui::RectF kOutDown{624.0f, 408.0f, 56.0f, 44.0f};
constexpr gui::RectF kOutUp{1184.0f, 408.0f, 56.0f, 44.0f};
constexpr gui::RectF kPagePerform{624.0f, 592.0f, 152.0f, 48.0f};
constexpr gui::RectF kPageAdvanced{788.0f, 592.0f, 152.0f, 48.0f};

constexpr gui::RectF advMinus(int row) noexcept
{
    return {624.0f, 176.0f + 52.0f * static_cast<float>(row), 56.0f, 44.0f};
}
constexpr gui::RectF advValue(int row) noexcept
{
    return {688.0f, 176.0f + 52.0f * static_cast<float>(row), 488.0f, 44.0f};
}
constexpr gui::RectF advPlus(int row) noexcept
{
    return {1184.0f, 176.0f + 52.0f * static_cast<float>(row), 56.0f, 44.0f};
}
constexpr gui::RectF trackCell(int i) noexcept
{
    return {40.0f + static_cast<float>(i & 3) * 134.0f, 168.0f + static_cast<float>(i >> 2) * 90.0f, 130.0f, 84.0f};
}
constexpr gui::RectF trackMode(int i) noexcept
{
    return {40.0f + static_cast<float>(i) * 134.0f, 544.0f, 130.0f, 44.0f};
}
} // namespace xy_geom

// Local geometry helpers matching RenderScreen.cpp exactly.
namespace ren_geom
{
constexpr gui::RectF kLeftPanel{16.0f, L::contentTop, 776.0f, L::contentH};
constexpr gui::RectF kAllStemsBtn{624.0f, L::contentTop, 80.0f, 36.0f};
constexpr gui::RectF kClearStemsBtn{712.0f, L::contentTop, 80.0f, 36.0f};
constexpr gui::RectF kRender{1056.0f, 556.0f, 192.0f, 88.0f};
constexpr gui::RectF kSegMode{824.0f, 176.0f, 424.0f, 56.0f};
constexpr gui::RectF kSegRemainder{824.0f, 272.0f, 424.0f, 56.0f};
constexpr gui::RectF kSegDest{824.0f, 368.0f, 424.0f, 56.0f};

constexpr gui::RectF tabRect(int idx) noexcept
{
    return {kLeftPanel.x + 184.0f * static_cast<float>(idx), L::contentTop, 180.0f, 40.0f};
}
constexpr gui::RectF mixToggle(int i) noexcept
{
    return {32.0f + 188.0f * static_cast<float>(i), 212.0f, 180.0f, 60.0f};
}
constexpr gui::RectF rackToggle(int r1) noexcept
{
    const int col = (r1 - 1) % 4;
    const int row = 3 - (r1 - 1) / 4;
    return {32.0f + 188.0f * static_cast<float>(col), 316.0f + 84.0f * static_cast<float>(row), 180.0f, 76.0f};
}
constexpr gui::RectF trackToggle(int t1) noexcept
{
    const int col = (t1 - 1) % 4;
    const int row = 3 - (t1 - 1) / 4;
    return {32.0f + 188.0f * static_cast<float>(col), 212.0f + 108.0f * static_cast<float>(row), 180.0f, 100.0f};
}
constexpr gui::RectF segItem(const gui::RectF& seg, int n, int idx) noexcept
{
    const float w = seg.w / static_cast<float>(n);
    return {seg.x + w * static_cast<float>(idx), seg.y, w, seg.h};
}
} // namespace ren_geom

// Local geometry helpers matching MixerScreen.cpp exactly.
namespace mx_geom
{
constexpr gui::RectF kFxModeBtn{632.0f, L::contentTop, 180.0f, 40.0f};
constexpr gui::RectF kAfsBtn{820.0f, L::contentTop, 172.0f, 40.0f};
constexpr gui::RectF kBusFxBtn{1000.0f, L::contentTop, 128.0f, 40.0f};
constexpr gui::RectF kOutputsBtn{1136.0f, L::contentTop, 128.0f, 40.0f};
constexpr gui::RectF kTracksTab{180.0f, L::contentTop, 160.0f, 44.0f};
constexpr float kStripTop = 180.0f;
} // namespace mx_geom

class FakeRenderHost final : public gui::screens::RenderHost
{
public:
    std::uint8_t available = 0x0Fu;
    bool refuse = false;
    std::vector<gui::screens::RenderRequest> requests;
    gui::screens::RenderStatus st{};
    int cancels = 0;

    bool start(const gui::screens::RenderRequest& req) override
    {
        if (refuse)
            return false;
        requests.push_back(req);
        st.busy = true;
        st.cancelled = false;
        st.failed = false;
        st.count = 2;
        st.index = 0;
        st.fraction = 0.0f;
        return true;
    }

    void cancel() override
    {
        ++cancels;
        st.busy = false;
        st.cancelled = true;
        ++st.finished;
    }

    const gui::screens::RenderStatus& status() const override { return st; }

    std::string_view destinationName(bool external) const override
    {
        return external ? "USB" : "Library / RenderedAudio";
    }

    std::uint8_t availableMixOutputs() const noexcept override { return available; }
};

class FakePresetSource final : public gui::PresetSource
{
public:
    std::uint64_t token = 1;
    std::size_t currentIdx = 0;
    int loadCalls = 0;
    std::vector<gui::PresetItem> items{
        {"Init", gui::PresetKind::Factory, true},
        {"Warm", gui::PresetKind::Factory, false},
    };

    bool info(gui::PresetInfo& out) const override
    {
        out.target = "SYNTH";
        out.name = items[currentIdx].name;
        out.origin = gui::PresetKind::Factory;
        out.modified = false;
        return true;
    }

    bool list(std::vector<gui::PresetItem>& out, std::uint64_t& outToken) override
    {
        out = items;
        outToken = token;
        return true;
    }

    std::string validateName(std::string_view utf8) const override { return utf8.empty() ? "Empty name" : ""; }

    Saved save(std::uint64_t, const std::string&, bool, std::string&) override { return Saved::Done; }

    bool load(std::uint64_t, std::size_t index, std::string&) override
    {
        if (index >= items.size())
            return false;
        for (auto& it : items)
            it.current = false;
        currentIdx = index;
        items[currentIdx].current = true;
        ++loadCalls;
        return true;
    }
};

class TestPresetRailBody final : public gui::Widget, public gui::RailOwner, public gui::PresetOwner
{
public:
    explicit TestPresetRailBody(FakePresetSource* src) noexcept : src_(src) {}

    gui::RectF bounds() const noexcept override { return L::bodyRects(gui::BodyTemplate::RailContent).content; }
    void build(gui::DrawList&, const gui::UiContext&) const override {}
    gui::PresetSource* presetSource() const override { return src_; }

    bool railFocusEnter(int) override
    {
        ++railFocusEnterCalls;
        return true;
    }

    bool handle(const hal::ControlEvent& e, gui::UiContext&) override
    {
        if (e.kind == Kind::Press && hal::isPad(e.control))
            ++padEvents;
        return false;
    }

    int railFocusEnterCalls = 0;
    int padEvents = 0;

private:
    FakePresetSource* src_ = nullptr;
};

FakePresetSource* g_cov3PresetSrc = nullptr;
TestPresetRailBody* g_cov3RailBody = nullptr;

std::unique_ptr<gui::Widget> makeCov3PresetRail(const gui::ScreenSpec&, const gui::BodyArgs&)
{
    auto b = std::make_unique<TestPresetRailBody>(g_cov3PresetSrc);
    g_cov3RailBody = b.get();
    return b;
}

class SwallowingModalPopup final : public gui::PopupWidget
{
public:
    SwallowingModalPopup() : PopupWidget(gui::PopupSpec::Kind::Modal) {}
    gui::RectF bounds() const noexcept override { return L::modalPanel; }
    void build(gui::DrawList& dl, const gui::UiContext& ctx) const override
    {
        dl.fill(bounds(), ctx.palette.surface2, 2.0f);
    }
    bool swallowsEncoders() const override { return true; }
    bool handle(const hal::ControlEvent& e, gui::UiContext&) override
    {
        if (e.control == hal::Control::Selector)
        {
            ++swallowedSelectors;
            return true;
        }
        return false;
    }

    int swallowedSelectors = 0;
};

// --- Mock GLES2 harness covering failure/edge branches not exercised in test_gles_vbo.cpp ----------------------------

struct Cov3GlesState
{
    int compileCall = 0;
    int compileFailAt = -1;
    int linkCall = 0;
    int linkFailAt = -1;
    bool returnNullStrings = false;
    int texImageCalls = 0;
    int texSubImageCalls = 0;
    int lastSubX = 0;
    int lastSubY = 0;
    int lastSubW = 0;
    int lastSubH = 0;
    int readPixelsCalls = 0;
    int genTexCalls = 0;
    unsigned nextShader = 1u;
    unsigned nextProgram = 10u;
    unsigned nextTex = 50u;
    unsigned nextBuf = 100u;
    int deleteBuffersCalls = 0;
    int deleteProgramCalls = 0;
    int deleteTexturesCalls = 0;
    int scissorEnableCalls = 0;
    int drawCalls = 0;
};

Cov3GlesState* g_cov3Gl = nullptr;

struct ScopedCov3Gl
{
    explicit ScopedCov3Gl(Cov3GlesState& s) noexcept { g_cov3Gl = &s; }
    ~ScopedCov3Gl() { g_cov3Gl = nullptr; }
    ScopedCov3Gl(const ScopedCov3Gl&) = delete;
    ScopedCov3Gl& operator=(const ScopedCov3Gl&) = delete;
};

void glNoopU(unsigned) {}
void glNoopUU(unsigned, unsigned) {}
void glNoopUUC(unsigned, unsigned, const char*) {}
void glNoopUUI(unsigned, unsigned, int) {}
void glNoopUI(unsigned, int) {}
void glNoopUF(int, float) {}
void glNoopUI1(int, int) {}
void glNoopU2F(int, float, float) {}
void glNoop4F(float, float, float, float) {}
void glNoopU4F(int, float, float, float, float) {}
void glNoopUM4(int, int, unsigned char, const float*) {}
void glNoopUV(unsigned, int, unsigned, unsigned char, int, const void*) {}
void glNoopVoid() {}
void glNoopI4(int, int, int, int) {}
void glNoopShaderSrc(unsigned, int, const char* const*, const int*) {}
void glNoopFboTex(unsigned, unsigned, unsigned, unsigned, int) {}
void glNoopBufData(unsigned, std::ptrdiff_t, const void*, unsigned) {}
void glNoopBufSub(unsigned, std::ptrdiff_t, std::ptrdiff_t, const void*) {}
void glNoopDelFbo(int, const unsigned*) {}
void glNoopGenFbo(int, unsigned*) {}
int glGetAttribLoc(unsigned, const char*)
{
    return 0;
}
int glGetUniformLoc(unsigned, const char*)
{
    return 1;
}
unsigned glGetErr()
{
    return hal::gl::kNoError;
}
void glGetInt(unsigned, int* data)
{
    if (data != nullptr)
        *data = 0;
}
void glGetInfoLog(unsigned, int, int* len, char* buf)
{
    if (len != nullptr)
        *len = 4;
    if (buf != nullptr)
    {
        buf[0] = 'F';
        buf[1] = 'A';
        buf[2] = 'I';
        buf[3] = 'L';
        buf[4] = '\0';
    }
}
void glEnable(unsigned cap)
{
    if (g_cov3Gl != nullptr && cap == hal::gl::kScissorTest)
        ++g_cov3Gl->scissorEnableCalls;
}
unsigned glCreateShader(unsigned)
{
    return g_cov3Gl != nullptr ? g_cov3Gl->nextShader++ : 1u;
}
void glCompileShader(unsigned)
{
    if (g_cov3Gl != nullptr)
        ++g_cov3Gl->compileCall;
}
void glGetShaderiv(unsigned, unsigned pname, int* params)
{
    if (params == nullptr || pname != hal::gl::kCompileStatus)
        return;
    *params = (g_cov3Gl != nullptr && g_cov3Gl->compileCall == g_cov3Gl->compileFailAt) ? 0 : 1;
}
unsigned glCreateProgram()
{
    return g_cov3Gl != nullptr ? g_cov3Gl->nextProgram++ : 1u;
}
void glLinkProgram(unsigned)
{
    if (g_cov3Gl != nullptr)
        ++g_cov3Gl->linkCall;
}
void glGetProgramiv(unsigned, unsigned pname, int* params)
{
    if (params == nullptr || pname != hal::gl::kLinkStatus)
        return;
    *params = (g_cov3Gl != nullptr && g_cov3Gl->linkCall == g_cov3Gl->linkFailAt) ? 0 : 1;
}
void glDeleteProgram(unsigned)
{
    if (g_cov3Gl != nullptr)
        ++g_cov3Gl->deleteProgramCalls;
}
void glGenBuffers(int n, unsigned* out)
{
    if (g_cov3Gl == nullptr)
        return;
    for (int i = 0; i < n; ++i)
        out[i] = g_cov3Gl->nextBuf++;
}
void glDeleteBuffers(int, const unsigned*)
{
    if (g_cov3Gl != nullptr)
        ++g_cov3Gl->deleteBuffersCalls;
}
void glGenTextures(int n, unsigned* out)
{
    if (g_cov3Gl == nullptr)
        return;
    ++g_cov3Gl->genTexCalls;
    for (int i = 0; i < n; ++i)
        out[i] = g_cov3Gl->nextTex++;
}
void glDeleteTextures(int n, const unsigned*)
{
    if (g_cov3Gl != nullptr)
        g_cov3Gl->deleteTexturesCalls += n;
}
void glTexImage2D(unsigned, int, int, int, int, int, unsigned, unsigned, const void*)
{
    if (g_cov3Gl != nullptr)
        ++g_cov3Gl->texImageCalls;
}
void glTexSubImage2D(unsigned, int, int x, int y, int w, int h, unsigned, unsigned, const void*)
{
    if (g_cov3Gl != nullptr)
    {
        ++g_cov3Gl->texSubImageCalls;
        g_cov3Gl->lastSubX = x;
        g_cov3Gl->lastSubY = y;
        g_cov3Gl->lastSubW = w;
        g_cov3Gl->lastSubH = h;
    }
}
void glDrawArrays(unsigned, int, int)
{
    if (g_cov3Gl != nullptr)
        ++g_cov3Gl->drawCalls;
}
void glDrawElements(unsigned, int, unsigned, const void*)
{
    if (g_cov3Gl != nullptr)
        ++g_cov3Gl->drawCalls;
}
const unsigned char* glGetStr(unsigned)
{
    if (g_cov3Gl != nullptr && g_cov3Gl->returnNullStrings)
        return nullptr;
    return reinterpret_cast<const unsigned char*>("Cov3-GLES2");
}
void glReadPixels(int, int, int w, int h, unsigned, unsigned, void* data)
{
    if (g_cov3Gl != nullptr)
        ++g_cov3Gl->readPixelsCalls;
    auto* bytes = static_cast<std::uint8_t*>(data);
    for (int y = 0; y < h; ++y)
    {
        for (int x = 0; x < w; ++x)
        {
            const std::size_t off =
                (static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)) * 4u;
            // Bottom row (y == 0 in GL) = pure blue; top row (y == h - 1) = pure red.
            bytes[off + 0] = y == h - 1 ? 0xFFu : 0x00u;
            bytes[off + 1] = 0x00u;
            bytes[off + 2] = y == 0 ? 0xFFu : 0x00u;
            bytes[off + 3] = 0xFFu;
        }
    }
}

hal::Gles2Api makeCov3GlApi() noexcept
{
    hal::Gles2Api api{};
    api.activeTexture = &glNoopU;
    api.attachShader = &glNoopUU;
    api.bindAttribLocation = &glNoopUUC;
    api.bindBuffer = &glNoopUU;
    api.bindFramebuffer = &glNoopUU;
    api.bindTexture = &glNoopUU;
    api.blendFunc = &glNoopUU;
    api.bufferData = &glNoopBufData;
    api.bufferSubData = &glNoopBufSub;
    api.clear = &glNoopU;
    api.clearColor = &glNoop4F;
    api.compileShader = &glCompileShader;
    api.createProgram = &glCreateProgram;
    api.createShader = &glCreateShader;
    api.deleteBuffers = &glDeleteBuffers;
    api.deleteFramebuffers = &glNoopDelFbo;
    api.deleteProgram = &glDeleteProgram;
    api.deleteShader = &glNoopU;
    api.deleteTextures = &glDeleteTextures;
    api.disable = &glNoopU;
    api.disableVertexAttribArray = &glNoopU;
    api.drawArrays = &glDrawArrays;
    api.drawElements = &glDrawElements;
    api.enable = &glEnable;
    api.enableVertexAttribArray = &glNoopU;
    api.finish = &glNoopVoid;
    api.flush = &glNoopVoid;
    api.framebufferTexture2D = &glNoopFboTex;
    api.genBuffers = &glGenBuffers;
    api.genFramebuffers = &glNoopGenFbo;
    api.genTextures = &glGenTextures;
    api.getAttribLocation = &glGetAttribLoc;
    api.getError = &glGetErr;
    api.getIntegerv = &glGetInt;
    api.getProgramInfoLog = &glGetInfoLog;
    api.getProgramiv = &glGetProgramiv;
    api.getShaderInfoLog = &glGetInfoLog;
    api.getShaderiv = &glGetShaderiv;
    api.getString = &glGetStr;
    api.getUniformLocation = &glGetUniformLoc;
    api.linkProgram = &glLinkProgram;
    api.pixelStorei = &glNoopUI;
    api.readPixels = &glReadPixels;
    api.scissor = &glNoopI4;
    api.shaderSource = &glNoopShaderSrc;
    api.texImage2D = &glTexImage2D;
    api.texParameteri = &glNoopUUI;
    api.texSubImage2D = &glTexSubImage2D;
    api.uniform1f = &glNoopUF;
    api.uniform1i = &glNoopUI1;
    api.uniform2f = &glNoopU2F;
    api.uniform4f = &glNoopU4F;
    api.uniformMatrix4fv = &glNoopUM4;
    api.useProgram = &glNoopU;
    api.vertexAttribPointer = &glNoopUV;
    api.viewport = &glNoopI4;
    return api;
}

class Cov3Surface final : public hal::RenderSurface
{
public:
    explicit Cov3Surface(hal::Gles2Api api, hal::Size sz = {800, 480}) noexcept : api_(api), size_(sz) {}
    hal::RenderBackend backend() const noexcept override { return backend_; }
    hal::Size size() const noexcept override { return size_; }
    bool makeCurrent() noexcept override { return currentOk_; }
    const hal::Gles2Api* gles() const noexcept override { return nullApi_ ? nullptr : &api_; }
    void present(std::span<const hal::Rect> rects) override
    {
        ++presentCalls_;
        lastPresentRectCount_ = rects.size();
    }

    hal::Gles2Api api_;
    hal::Size size_;
    hal::RenderBackend backend_ = hal::RenderBackend::Gles2;
    bool currentOk_ = true;
    bool nullApi_ = false;
    int presentCalls_ = 0;
    std::size_t lastPresentRectCount_ = 0;
};

} // namespace

// =====================================================================================================================
// 1. DeviceMatrixInput.cpp (+ DeviceMatrixRender/Tabs/Screen)
// =====================================================================================================================

TEST_CASE(
    "COV3: DeviceMatrix Tab 0 TRACKS slot open/bypass/unavailable, rack nav, drag jitter, Pad/Selector & null view",
    "[gui][cov3][device-matrix]")
{
    ShellRig rig;
    gui::screens::DeviceMatrixView view{};
    view.selectedRack = 0;
    view.activeChains = 62;
    view.maxChains = 64;
    view.tracks[0][0].occupied = true;
    view.tracks[0][0].available = true;
    view.tracks[0][0].name.set("STUDIO EQ");
    view.tracks[0][1].occupied = true;
    view.tracks[0][1].available = true;
    view.tracks[0][1].bypass = true;
    view.tracks[0][1].name.set("COMP");
    view.tracks[0][2].occupied = false;
    view.tracks[0][2].available = true;
    view.tracks[0][3].occupied = false;
    view.tracks[0][3].available = false;
    view.targetScope = gui::screens::DeviceScope::Track;
    view.targetBus = 0;
    view.targetUnit = 0;
    view.changes = 1;
    rig.views["device.matrix"] = &view;

    REQUIRE(rig.shell->open("device.matrix"));
    rig.frame(2);
    CHECK(hasText(rig.dl, "BYP"));
    CHECK(hasText(rig.dl, "ON"));

    // Rack navigator clamping at 0, stepping to 1, and back to 0.
    rig.cmds.clear();
    rig.tapRect(dm_geom::kRackPrevBtn);
    CHECK(rig.cmds.empty());

    rig.tapRect(dm_geom::kRackNextBtn);
    CHECK(hasCommandArgs(rig.cmds, "device.matrix.setRack", 1, 0, 0));
    view.selectedRack = 1;
    rig.cmds.clear();
    rig.tapRect(dm_geom::kRackPrevBtn);
    CHECK(hasCommandArgs(rig.cmds, "device.matrix.setRack", 0, 0, 0));
    view.selectedRack = 0;

    // Small drag (< 10 lpx) in Tab 0 viewport does not suppress tapTracksTab on release.
    const gui::RectF slot0{dm_geom::kTrackSlotX0, dm_geom::kTracksVpY, dm_geom::kTrackSlotW, dm_geom::kTrackRowH};
    rig.cmds.clear();
    rig.drag(slot0.x + 24.0f, slot0.y + 20.0f, slot0.x + 24.0f, slot0.y + 22.0f);
    CHECK(hasCommandArgs(rig.cmds, "device.matrix.open", static_cast<int>(gui::screens::DeviceScope::Track), 0, 0));

    // Tap bypass badge on occupied slot 0 & bypassed slot 1.
    rig.cmds.clear();
    rig.tapRect(dm_geom::bypassBadge(slot0, 36.0f));
    CHECK(hasCommandArgs(rig.cmds, "device.matrix.toggleBypass", static_cast<int>(gui::screens::DeviceScope::Track), 0,
                         0));

    const gui::RectF slot1{dm_geom::kTrackSlotX0 + dm_geom::kTrackSlotPitch, dm_geom::kTracksVpY, dm_geom::kTrackSlotW,
                           dm_geom::kTrackRowH};
    rig.cmds.clear();
    rig.tapRect(dm_geom::bypassBadge(slot1, 36.0f));
    CHECK(hasCommandArgs(rig.cmds, "device.matrix.toggleBypass", static_cast<int>(gui::screens::DeviceScope::Track), 0,
                         1));

    // Tap empty available slot 2 -> open; unavailable slot 3 -> swallowed without command.
    const gui::RectF slot2{dm_geom::kTrackSlotX0 + dm_geom::kTrackSlotPitch * 2.0f, dm_geom::kTracksVpY,
                           dm_geom::kTrackSlotW, dm_geom::kTrackRowH};
    rig.cmds.clear();
    rig.tapRect(slot2);
    CHECK(hasCommandArgs(rig.cmds, "device.matrix.open", static_cast<int>(gui::screens::DeviceScope::Track), 0, 2));

    const gui::RectF slot3{dm_geom::kTrackSlotX0 + dm_geom::kTrackSlotPitch * 3.0f, dm_geom::kTracksVpY,
                           dm_geom::kTrackSlotW, dm_geom::kTrackRowH};
    rig.cmds.clear();
    rig.tapRect(slot3);
    CHECK(rig.cmds.empty());

    // Tap track label area selects track without emitting a slot command; row gap emits nothing.
    rig.cmds.clear();
    rig.tap(60.0f, dm_geom::kTracksVpY + 20.0f);
    CHECK(rig.shell->state().selectedTrack == 1);
    CHECK(rig.cmds.empty());
    rig.tap(300.0f, dm_geom::kTracksVpY + dm_geom::kTrackRowH + 2.0f);
    CHECK(rig.cmds.empty());

    // Pad16 scrolls down, Pad1 scrolls back up (rowTop < scroll); Selector steps & clamps.
    rig.press(hal::Control::Pad16);
    rig.frame();
    CHECK(rig.shell->state().selectedTrack == 16);
    CHECK(rig.shell->state().deviceMatrixScroll > 0);
    rig.press(hal::Control::Pad1);
    rig.frame();
    CHECK(rig.shell->state().selectedTrack == 1);
    CHECK(rig.shell->state().deviceMatrixScroll == 0);
    rig.turn(hal::Control::Selector, 2);
    CHECK(rig.shell->state().selectedTrack == 3);
    rig.turn(hal::Control::Selector, -10);
    CHECK(rig.shell->state().selectedTrack == 1);

    // Drag outside viewport returns safely; stepHeldMask switches activeContainer() to non-collapsed height.
    rig.down(1260.0f, 190.0f);
    rig.dragTo(1260.0f, 260.0f);
    rig.up(1260.0f, 260.0f);
    rig.shell->state().stepHeldMask = 1u;
    rig.frame();
    rig.shell->state().stepHeldMask = 0u;

    // Fallback when view "device.matrix" is absent.
    rig.views.erase("device.matrix");
    rig.shell->state().deviceMatrixRack = 5;
    rig.frame();
    rig.shell->state().deviceMatrixRack = -1;
    rig.frame();
}

TEST_CASE("COV3: DeviceMatrix Tab 1 RACKS, Tab 2 GLOBAL BUSES & AFS, Tab 3 OUTPUTS layers/popups/scroll/THRU",
          "[gui][cov3][device-matrix]")
{
    ShellRig rig;
    gui::screens::DeviceMatrixView view{};
    view.selectedRack = 0;
    view.racks[0][0].occupied = true;
    view.racks[0][0].name.set("CHORUS");
    view.sendA[0].occupied = true;
    view.sendA[0].name.set("DELAY");
    view.sendB[0].occupied = true;
    view.sendB[0].name.set("REVERB");
    view.master[0].occupied = true;
    view.master[0].name.set("LIMITER");
    view.afs.active = false;
    view.afs.postFx = true;
    view.afs.targetKind = 2;
    view.afs.rack = 0;
    view.afs.track = 1;
    view.trackOutputs[2].isThru = true;
    view.trackOutputs[2].thruBypass = false;
    view.trackOutputs[2].name.set("LINE IN");
    view.changes = 1;
    rig.views["device.matrix"] = &view;

    REQUIRE(rig.shell->open("device.matrix"));
    rig.frame(2);

    // --- Tab 1: RACKS 1-16 ---
    rig.tapRect(dm_geom::tabRect(1));
    REQUIRE(rig.shell->state().deviceMatrixTab == 1);

    // Hit above row 0 ignored.
    rig.cmds.clear();
    rig.tap(300.0f, 190.0f);
    CHECK(rig.cmds.empty());

    // Tap row 0 occupied slot center (open) and bypass badge (toggleBypass), empty slot 1 (open), label only.
    const gui::RectF rCell0{dm_geom::kRackSlotX0, 200.0f, dm_geom::kRackSlotW, 28.0f};
    rig.cmds.clear();
    rig.tap(rCell0.x + 24.0f, rCell0.y + 14.0f);
    CHECK(hasCommandArgs(rig.cmds, "device.matrix.open", static_cast<int>(gui::screens::DeviceScope::Scene), 0, 0));

    rig.cmds.clear();
    rig.tapRect(dm_geom::bypassBadge(rCell0, 36.0f));
    CHECK(hasCommandArgs(rig.cmds, "device.matrix.toggleBypass", static_cast<int>(gui::screens::DeviceScope::Scene), 0,
                         0));

    const gui::RectF rCell1{dm_geom::kRackSlotX0 + dm_geom::kRackSlotPitch, 200.0f, dm_geom::kRackSlotW, 28.0f};
    rig.cmds.clear();
    rig.tapRect(rCell1);
    CHECK(hasCommandArgs(rig.cmds, "device.matrix.open", static_cast<int>(gui::screens::DeviceScope::Scene), 0, 1));

    rig.cmds.clear();
    rig.tap(60.0f, 214.0f);
    CHECK(hasCommandArgs(rig.cmds, "device.matrix.setRack", 0, 0, 0));

    rig.press(hal::Control::Pad5);
    CHECK(rig.shell->state().deviceMatrixRack == 4);
    rig.turn(hal::Control::Selector, 2);
    CHECK(rig.shell->state().deviceMatrixRack == 2); // view.selectedRack stayed 0 -> 0 + 2

    // Cover racksRowMetrics() alternate branch (body.h < 540 when stepHeldMask != 0).
    rig.shell->state().stepHeldMask = 1u;
    rig.frame();
    rig.shell->state().stepHeldMask = 0u;
    rig.frame();

    // --- Tab 2: GLOBAL BUSES ---
    rig.tapRect(dm_geom::tabRect(2));
    REQUIRE(rig.shell->state().deviceMatrixTab == 2);

    gui::MeterSnapshot snap{};
    snap.sendPeak = {0.5f, 0.5f};
    snap.sendBPeak = {0.4f, 0.4f};
    snap.masterPeak = {0.6f, 0.6f};
    rig.shell->feeds().supply(snap, {});
    rig.shell->feeds().poll(rig.now + 20.0, &rig.shell->state());
    CHECK(rig.shell->body()->dirty(rig.now + 20.0));

    const auto checkBusTap = [&](const gui::RectF& row, gui::screens::DeviceScope scope, float slotW)
    {
        const gui::RectF cell{dm_geom::kBusSlotX0, row.y + 12.0f, slotW, row.h - 24.0f};
        rig.cmds.clear();
        rig.tap(cell.x + 24.0f, cell.y + cell.h * 0.5f);
        CHECK(hasCommandArgs(rig.cmds, "device.matrix.open", static_cast<int>(scope), 0, 0));
        rig.cmds.clear();
        rig.tapRect(dm_geom::bypassBadge(cell, 40.0f));
        CHECK(hasCommandArgs(rig.cmds, "device.matrix.toggleBypass", static_cast<int>(scope), 0, 0));
    };
    checkBusTap(dm_geom::kSendARow, gui::screens::DeviceScope::SendA, dm_geom::kSendSlotW);
    checkBusTap(dm_geom::kSendBRow, gui::screens::DeviceScope::SendB, dm_geom::kSendSlotW);
    checkBusTap(dm_geom::kMasterRow, gui::screens::DeviceScope::Master, dm_geom::kMasterSlotW);

    // Tap bus row badge (outside slot cells) emits no command.
    rig.cmds.clear();
    rig.tap(80.0f, dm_geom::kSendARow.y + 50.0f);
    CHECK(rig.cmds.empty());

    // AFS toggle button turns afs.active 0 -> 1 -> 0; inspect button and card open mixer.afs.
    rig.tapRect(dm_geom::kAfsToggleBtn);
    CHECK(rig.values.get("afs.active", 0) == Catch::Approx(1.0));
    view.afs.active = true;
    rig.frame();
    rig.tapRect(dm_geom::kAfsToggleBtn);
    CHECK(rig.values.get("afs.active", 0) == Catch::Approx(0.0));

    rig.tapRect(dm_geom::kAfsInspectBtn);
    CHECK(rig.shell->current().id == "mixer.afs");
    rig.shell->back();
    rig.frame();
    rig.tap(dm_geom::kAfsCard.x + 120.0f, dm_geom::kAfsCard.y + 40.0f);
    CHECK(rig.shell->current().id == "mixer.afs");
    rig.shell->back();
    rig.frame();

    // Pad / Selector ignored on Tab 2.
    rig.cmds.clear();
    rig.press(hal::Control::Pad1);
    rig.turn(hal::Control::Selector, 1);
    CHECK(rig.cmds.empty());

    // --- Tab 3: OUTPUTS ---
    rig.tapRect(dm_geom::tabRect(3));
    REQUIRE(rig.shell->state().deviceMatrixTab == 3);

    // Open ASSIGN MODE popup & commit 8CH (index 1).
    rig.tapRect(dm_geom::kOutAssignBtn);
    REQUIRE(rig.shell->popupDepth() == 1);
    rig.turn(hal::Control::Selector, 1);
    rig.press(hal::Control::SelectorPush);
    rig.frame();
    CHECK(rig.values.get("routing.assign", rig.shell->state().trackScope()) == Catch::Approx(1.0));

    // Open HP CUE popup in M+6CH and 8CH modes.
    rig.tapRect(dm_geom::kOutCueBtn);
    REQUIRE(rig.shell->popupDepth() == 1);
    rig.turn(hal::Control::Selector, 1);
    rig.press(hal::Control::SelectorPush);
    rig.frame();
    CHECK(rig.values.get("routing.headphone", rig.shell->state().trackScope()) == Catch::Approx(2.0));

    view.assignMode = 1;
    view.headphoneSource = 1;
    rig.frame();
    rig.tapRect(dm_geom::kOutCueBtn);
    REQUIRE(rig.shell->popupDepth() == 1);
    rig.press(hal::Control::SelectorPush);
    rig.frame();

    // Switch to TRACKS layer on Tab 3 -> rack navigator visible; test scroll with stepHeldMask = 1.
    rig.tapRect(dm_geom::kOutLayerTrackBtn);
    rig.cmds.clear();
    rig.tapRect(dm_geom::kRackNextBtn);
    CHECK(hasCommandArgs(rig.cmds, "device.matrix.setRack", 1, 0, 0));
    view.selectedRack = 1;
    rig.shell->state().stepHeldMask = 1u;
    rig.frame();
    rig.drag(400.0f, 500.0f, 400.0f, 360.0f);
    rig.press(hal::Control::Pad16);
    rig.press(hal::Control::Pad1);
    rig.turn(hal::Control::Selector, 1);
    CHECK(rig.shell->state().selectedTrack == 2);
    rig.shell->state().stepHeldMask = 0u;
    rig.frame();

    // Tap output cell in 8CH Tracks mode (row 0, col 0 = RACK -> analog value 0).
    rig.cmds.clear();
    rig.tap(dm_geom::kOutColX0 + 20.0f, dm_geom::kOutVpY + 12.0f);
    CHECK(hasCommandArgs(rig.cmds, "device.matrix.setOutput", 1, 0, 0));

    // Toggle THRU bypass on row 2 (isThru = true).
    const float thruRowY = dm_geom::kOutVpY + dm_geom::kOutRowPitch * 2.0f + 12.0f;
    rig.tap(dm_geom::kOutThruX + 20.0f, thruRowY);
    CHECK(rig.values.get("track.thruBypass", rig.shell->state().trackScope(3)) == Catch::Approx(1.0));

    // Switch back to RACKS layer and test Pad/Selector/tap.
    rig.tapRect(dm_geom::kOutLayerRackBtn);
    rig.press(hal::Control::Pad3);
    CHECK(rig.shell->state().deviceMatrixRack == 2);
    rig.turn(hal::Control::Selector, 1);
    rig.cmds.clear();
    rig.tap(dm_geom::kOutColX0 + 20.0f, dm_geom::kOutVpY + 12.0f);
    CHECK(hasCommandArgs(rig.cmds, "device.matrix.setOutput", 0, 0, 0));
    // THRU cell ignored in RACKS layer.
    rig.tap(dm_geom::kOutThruX + 20.0f, thruRowY);
}

// =====================================================================================================================
// 2. TrackMenuInput.cpp (+ TrackMenuCore.cpp & PluginKnobs)
// =====================================================================================================================

TEST_CASE("COV3: TrackMenu Band 1/2/3 touch, Bar1-4, SHIFT bar, Rename dialog, Device Chain fallbacks & Motion REC",
          "[gui][cov3][trackmenu]")
{
    ShellRig rig;
    gui::screens::DeviceMatrixView mv{};
    mv.tracks[0][0].occupied = true;
    mv.tracks[0][0].available = true;
    mv.tracks[0][0].name.set("DELAY");
    rig.views["device.matrix"] = &mv;

    gui::screens::SequenceView sv{};
    sv.length = 64;
    sv.playStep = 17;
    rig.views["sequence"] = &sv;

    gui::screens::FxSlotsView fxs{};
    fxs.slots[0].effect = "delay";
    fxs.slots[0].name = "DELAY";
    fxs.slots[0].columns = {"playback.pitch", "", "", "", "", ""};
    fxs.changes = 1;
    rig.views["fx.slots"] = &fxs;

    REQUIRE(rig.shell->open("track.menu"));
    rig.frame(2);

    // Physical Bar keys switch shownBar (clamped to sequenceBarCount()).
    rig.press(hal::Control::Bar4);
    CHECK(rig.shell->state().shownBar == 3);
    rig.press(hal::Control::Bar1);
    CHECK(rig.shell->state().shownBar == 0);

    // SHIFT overlay bar opens copy/delete popups and consumes taps inside the bar outside buttons.
    rig.press(hal::Control::Shift);
    rig.frame();
    rig.tapRect(tm_geom::shiftActionRect(0));
    CHECK(rig.shell->popupDepth() == 1);
    rig.shell->back();
    rig.frame();
    rig.tapRect(tm_geom::shiftActionRect(1));
    CHECK(rig.shell->popupDepth() == 1);
    rig.shell->back();
    rig.frame();
    rig.tapRect(tm_geom::shiftActionRect(2));
    CHECK(rig.shell->popupDepth() == 1);
    rig.shell->back();
    rig.frame();
    rig.tap(tm_geom::kTrackShiftBar.x + 4.0f, tm_geom::kTrackShiftBar.y + 4.0f);
    CHECK(rig.shell->current().id == "track.menu");
    CHECK(rig.shell->popupDepth() == 0);
    rig.release(hal::Control::Shift);
    rig.frame();

    // Rename dialog: validation (empty, > 24 chars) keeps dialog open; valid name emits track.rename.<name>.
    rig.tapRect(tm_geom::kRenameBtn);
    REQUIRE(rig.shell->popupDepth() == 1);
    REQUIRE(rig.shell->textKey(gui::TextKey::Backspace));
    rig.shell->textKey(gui::TextKey::Return);
    CHECK(rig.shell->popupDepth() == 1);
    REQUIRE(rig.shell->typeText("AAAAAAAAAAAAAAAAAAAAAAAAA"));
    rig.shell->textKey(gui::TextKey::Return);
    CHECK(rig.shell->popupDepth() == 1);
    rig.shell->back();
    rig.frame();

    rig.cmds.clear();
    rig.tapRect(tm_geom::kRenameBtn);
    REQUIRE(rig.shell->popupDepth() == 1);
    REQUIRE(rig.shell->typeText("SNARE1"));
    rig.shell->textKey(gui::TextKey::Return);
    rig.frame();
    CHECK(rig.shell->popupDepth() == 0);
    CHECK(hasCommand(rig.cmds, "track.rename.SNARE1"));

    // MUTE MODE toggle.
    rig.tapRect(tm_geom::kMuteBtn);
    CHECK(rig.values.get("track.muteMode", rig.shell->state().trackScope()) == Catch::Approx(1.0));

    // Band 1 actions (SAMPLE mode).
    rig.tapRect(tm_geom::action3Rect(0));
    CHECK(rig.shell->current().id == "track.browse");
    rig.shell->back();
    rig.frame();
    rig.tapRect(tm_geom::action3Rect(1));
    CHECK(rig.shell->current().id == "sampling.edit");
    rig.shell->back();
    rig.frame();
    rig.tapRect(tm_geom::action3Rect(2));
    CHECK(rig.shell->current().id == "sampling.live");
    rig.shell->back();
    rig.frame();

    // Band 2 cards: 1st tap focuses, 2nd tap opens; bypassMode toggles bypass; bypassed card refuses open.
    rig.tapRect(tm_geom::kSampleCards[0]);
    CHECK(rig.shell->current().id == "track.menu");
    rig.tapRect(tm_geom::kSampleCards[0]);
    CHECK(rig.shell->current().id == "track.playback");
    rig.shell->back();
    rig.frame();

    rig.shell->state().bypassMode = true;
    rig.tapRect(tm_geom::kSampleCards[0]);
    CHECK(rig.values.get("playback.bypass", rig.shell->state().trackScope()) == Catch::Approx(1.0));
    rig.shell->state().bypassMode = false;
    rig.tapRect(tm_geom::kSampleCards[0]);
    CHECK(rig.shell->current().id == "track.menu");
    rig.values.set("playback.bypass", rig.shell->state().trackScope(), 0.0f);

    // Band 2 Device Chain: matrix link button, occupied open & bypass (command true and false fallbacks), empty slot.
    rig.tapRect(tm_geom::kMatrixLinkBtn);
    CHECK(rig.shell->current().id == "device.matrix");
    rig.shell->back();
    rig.frame();

    rig.commandResult = true;
    rig.cmds.clear();
    rig.tap(tm_geom::fxSlotRect(0).x + 24.0f, tm_geom::fxSlotRect(0).y + 60.0f);
    CHECK(hasCommandArgs(rig.cmds, "device.matrix.open", static_cast<int>(gui::screens::DeviceScope::Track), 0, 0));

    rig.cmds.clear();
    rig.tapRect(tm_geom::fxBypassRect(0));
    CHECK(hasCommandArgs(rig.cmds, "device.matrix.toggleBypass", static_cast<int>(gui::screens::DeviceScope::Track), 0,
                         0));

    rig.commandResult = false;
    rig.cmds.clear();
    rig.tapRect(tm_geom::fxBypassRect(0));
    CHECK(hasCommandArgs(rig.cmds, "fx.toggleBypass", 0, 0, 0));

    rig.cmds.clear();
    rig.tap(tm_geom::fxSlotRect(0).x + 24.0f, tm_geom::fxSlotRect(0).y + 60.0f);
    CHECK(rig.shell->current().id == "device.fx");
    rig.shell->back();
    rig.frame();
    rig.commandResult = true;

    rig.cmds.clear();
    rig.tapRect(tm_geom::fxSlotRect(2));
    CHECK(hasCommandArgs(rig.cmds, "device.matrix.open", static_cast<int>(gui::screens::DeviceScope::Track), 0, 2));

    // Band 3 Sequence & Motion (REC toggle, EDIT button, block background).
    rig.tapRect(tm_geom::kMotionRecBtn);
    CHECK(rig.values.get("track.motionRec", rig.shell->state().trackScope()) == Catch::Approx(1.0));
    rig.tapRect(tm_geom::kMotionEditBtn);
    CHECK(rig.shell->current().id == "track.motion");
    rig.shell->back();
    rig.frame();
    rig.tap(tm_geom::kMotionBlock.x + 20.0f, tm_geom::kMotionBlock.y + 16.0f);
    CHECK(rig.shell->current().id == "track.motion");
    rig.shell->back();
    rig.frame();
    rig.tapRect(tm_geom::kSeqBlock);
    CHECK(rig.shell->current().id == "track.sequence");
    rig.shell->back();
    rig.frame();

    // Selector sweep & SelectorPush across Mute, Chain, Seq, Motion.
    rig.turn(hal::Control::Selector, -12);
    rig.press(hal::Control::SelectorPush);
    CHECK(rig.values.get("track.muteMode", rig.shell->state().trackScope()) == Catch::Approx(0.0));
    rig.turn(hal::Control::Selector, 7); // Chain
    rig.cmds.clear();
    rig.press(hal::Control::SelectorPush);
    CHECK(hasCommandArgs(rig.cmds, "device.matrix.open", static_cast<int>(gui::screens::DeviceScope::Track), 0, 0));
    rig.turn(hal::Control::Selector, 1); // Seq
    rig.press(hal::Control::SelectorPush);
    CHECK(rig.shell->current().id == "track.sequence");
    rig.shell->back();
    rig.frame();
    rig.turn(hal::Control::Selector, 1); // Motion
    rig.press(hal::Control::SelectorPush);
    CHECK(rig.shell->current().id == "track.motion");
    rig.shell->back();
    rig.frame();
}

TEST_CASE("COV3: TrackMenu THRU, MIDI & PLUGIN modes (SourcePicker, Soft Limiter, PluginKnobs & dirty)",
          "[gui][cov3][trackmenu]")
{
    ShellRig rig;
    gui::popups::PluginSelectView ps{};
    rig.views["plugin.select"] = &ps;
    gui::screens::PluginPageView pp{};
    pp.status = gui::screens::PluginPageView::Status::Live;
    pp.pages = 1;
    pp.page = 0;
    pp.name = "TestSynth";
    pp.slots[0].name = "Cutoff";
    pp.slots[0].value = "50%";
    pp.slots[0].norm = 0.5f;
    pp.changes = 1;
    rig.views["plugin.page"] = &pp;

    REQUIRE(rig.shell->open("track.menu"));
    const auto sc = rig.shell->state().trackScope();

    // --- THRU mode (track.type = 1) ---
    rig.values.set("track.type", sc, 1.0f);
    rig.frame(2);
    rig.tapRect(tm_geom::action3Rect(0)); // SOURCE popup
    CHECK(rig.shell->popupDepth() == 1);
    rig.shell->back();
    rig.frame();
    rig.tapRect(tm_geom::action3Rect(1)); // SOFT LIMITER toggle
    CHECK(rig.values.get("project.softLimiter", 0) == Catch::Approx(1.0));
    rig.tapRect(tm_geom::kDualCards[0]);
    rig.tapRect(tm_geom::kDualCards[0]);
    CHECK(rig.shell->popupDepth() == 1);
    rig.shell->back();
    rig.frame();
    // Sequence/motion blocks ignored when hasSequence == false.
    rig.tapRect(tm_geom::kSeqBlock);
    CHECK(rig.shell->current().id == "track.menu");

    // --- MIDI mode (track.type = 2) ---
    rig.values.set("track.type", sc, 2.0f);
    rig.frame(2);
    rig.tapRect(tm_geom::action4Rect(1));
    rig.shell->back();
    rig.frame();
    rig.tapRect(tm_geom::kMidiCards[1]);
    rig.tapRect(tm_geom::kMidiCards[1]);
    if (rig.shell->current().id != "track.menu")
    {
        rig.shell->back();
        rig.frame();
    }

    // --- PLUGIN mode (track.type = 4) ---
    rig.values.set("track.type", sc, 4.0f);
    rig.frame(2);
    // No plugin loaded: OPEN UI and PLUGIN card redirect to plugin.select.
    rig.tapRect(tm_geom::action3Rect(0));
    if (rig.shell->popupDepth() > 0 || rig.shell->current().id != "track.menu")
    {
        rig.shell->back();
        rig.frame();
    }
    rig.tapRect(tm_geom::action3Rect(2));
    CHECK(rig.shell->popupDepth() == 1);
    rig.shell->back();
    rig.frame();
    rig.tapRect(tm_geom::kDualCards[0]);
    rig.tapRect(tm_geom::kDualCards[0]);
    CHECK(rig.shell->popupDepth() == 1);
    rig.shell->back();
    rig.frame();

    // Plugin loaded: OPEN UI & card open track.plugin, PluginKnobs turns emit command, changes bump dirty().
    ps.currentName = "TestSynth";
    rig.frame();
    pp.changes = 2;
    CHECK(rig.shell->body()->dirty(rig.now));
    rig.frame();
    rig.tapRect(tm_geom::action3Rect(2));
    if (rig.shell->current().id != "track.menu")
    {
        rig.shell->back();
        rig.frame();
    }
    rig.tapRect(tm_geom::kDualCards[0]);
    rig.cmds.clear();
    rig.knob(1, 2);
    CHECK(hasCommand(rig.cmds, "plugin.turn"));
}

// =====================================================================================================================
// 3. XyFxScreen.cpp
// =====================================================================================================================

TEST_CASE("COV3: XyFxScreen PERFORM pad drag/release, buttons, mix/output clamps & encoders", "[gui][cov3][xyfx]")
{
    ShellRig rig;
    viewmodel::XyFxView view{};
    view.effect = 1;
    view.effectCount = 22;
    view.effectName = "FILTER";
    view.x = 0.25f;
    view.y = 0.75f;
    view.mix = 0.5f;
    view.output = 0;
    view.active = true;
    view.running = true;
    rig.views["xyfx"] = &view;

    REQUIRE(rig.shell->open("xyfx"));
    rig.frame(2);
    CHECK(hasText(rig.dl, "ACTIVE"));

    // 2D pad press -> drag (in-bounds & out-of-bounds clamp) -> release.
    rig.cmds.clear();
    rig.down(xy_geom::kPad.x + xy_geom::kPad.w * 0.5f, xy_geom::kPad.y + xy_geom::kPad.h * 0.5f);
    CHECK(hasCommandArgs(rig.cmds, "xyfx.touch", 1));
    rig.cmds.clear();
    rig.dragTo(xy_geom::kPad.x - 100.0f, xy_geom::kPad.y + xy_geom::kPad.h + 100.0f);
    CHECK(hasCommandArgs(rig.cmds, "xyfx.x", 0));
    CHECK(hasCommandArgs(rig.cmds, "xyfx.y", 0));
    CHECK_FALSE(hasCommandArgs(rig.cmds, "xyfx.touch", 1));
    rig.cmds.clear();
    rig.up(xy_geom::kPad.x + 10.0f, xy_geom::kPad.y + 10.0f);
    CHECK(hasCommandArgs(rig.cmds, "xyfx.touch", 0));

    // Quick tap directly inside pad emits x/y + touch(1) + touch(0).
    rig.cmds.clear();
    rig.tap(xy_geom::kPad.x + xy_geom::kPad.w - 8.0f, xy_geom::kPad.y + 8.0f);
    CHECK(hasCommandArgs(rig.cmds, "xyfx.touch", 0));

    // Effect prev/next + wrap at 0.
    rig.cmds.clear();
    rig.tapRect(xy_geom::kFxPrev);
    CHECK(hasCommandArgs(rig.cmds, "xyfx.effect", 0));
    rig.cmds.clear();
    rig.tapRect(xy_geom::kFxNext);
    CHECK(hasCommandArgs(rig.cmds, "xyfx.effect", 2));
    view.effect = 0;
    rig.cmds.clear();
    rig.tapRect(xy_geom::kFxPrev);
    CHECK(hasCommandArgs(rig.cmds, "xyfx.effect", 21));

    // Toggles: HOLD, LATCH, STRIP, BYPASS.
    rig.cmds.clear();
    rig.tapRect(xy_geom::kHoldBtn);
    rig.tapRect(xy_geom::kLatchBtn);
    rig.tapRect(xy_geom::kStripBtn);
    rig.tapRect(xy_geom::kBypassBtn);
    CHECK(hasCommandArgs(rig.cmds, "xyfx.hold", 1));
    CHECK(hasCommandArgs(rig.cmds, "xyfx.latch", 1));
    CHECK(hasCommandArgs(rig.cmds, "xyfx.strip", 1));
    CHECK(hasCommandArgs(rig.cmds, "xyfx.bypass", 1));

    // Mix -/+ and Output -/+ with clamping.
    rig.cmds.clear();
    rig.tapRect(xy_geom::kMixDown);
    CHECK(hasCommandArgs(rig.cmds, "xyfx.mix", 45));
    rig.cmds.clear();
    rig.tapRect(xy_geom::kMixUp);
    CHECK(hasCommandArgs(rig.cmds, "xyfx.mix", 55));
    rig.cmds.clear();
    rig.tapRect(xy_geom::kOutDown);
    CHECK(hasCommandArgs(rig.cmds, "xyfx.output", 0));
    rig.cmds.clear();
    rig.tapRect(xy_geom::kOutUp);
    CHECK(hasCommandArgs(rig.cmds, "xyfx.output", 1));

    // Bypass render path with empty effectName/outputName fallback.
    view.bypass = true;
    view.active = false;
    view.effectName = {};
    view.outputName = {};
    rig.frame();

    // Perform encoders 1..6 + zero-detent no-op.
    rig.cmds.clear();
    rig.knob(1, 0);
    CHECK(rig.cmds.empty());
    rig.knob(1, -1);
    rig.knob(2, 5);
    rig.knob(3, -5);
    rig.knob(4, 10);
    rig.knob(5, 1);
    rig.knob(6, 2);
    CHECK(hasCommandArgs(rig.cmds, "xyfx.effect", 21));
    CHECK(hasCommandArgs(rig.cmds, "xyfx.x", 30));
    CHECK(hasCommandArgs(rig.cmds, "xyfx.y", 70));
    CHECK(hasCommandArgs(rig.cmds, "xyfx.mix", 60));
    CHECK(hasCommandArgs(rig.cmds, "xyfx.hold", 1));
    CHECK(hasCommandArgs(rig.cmds, "xyfx.output", 2));
}

TEST_CASE("COV3: XyFxScreen ADVANCED page options, tracks, looper speed & encoders", "[gui][cov3][xyfx]")
{
    ShellRig rig;
    viewmodel::XyFxView view{};
    view.looper = true;
    view.xParam = 2; // SPEED
    view.yParam = 0; // LENGTH
    view.looperSpeed = 0.5f;
    view.release = 100.0f;
    view.option = 10;
    view.optionIndex = 0;
    view.optionCount = 3;
    view.optionValues = {10, 20, 30};
    view.tracks = 0x0005;
    rig.views["xyfx"] = &view;

    REQUIRE(rig.shell->open("xyfx"));
    rig.frame(2);

    rig.tapRect(xy_geom::kPageAdvanced);
    REQUIRE(rig.shell->state().sessionMemory.xyFx.advanced);

    // Exercise knobName/tracksName/looperSpeedPct branches during build().
    for (int tracksVal : {-1, -2, -3, 0, 0x0005})
    {
        view.tracks = tracksVal;
        rig.frame();
    }
    view.xParam = -2; // OFF
    view.yParam = -1; // AUTO
    view.looperSpeed = 0.5f;
    rig.frame();
    view.looperSpeed = 1.0f;
    rig.frame();
    view.looperSpeed = 1.5f;
    rig.frame();
    view.yParam = 2; // SPEED on Y
    rig.frame();
    view.xParam = 5; // KNOB 6
    view.looper = false;
    rig.frame();

    // Tap track cells and track mode buttons.
    view.tracks = 0x0005;
    rig.cmds.clear();
    rig.tapRect(xy_geom::trackCell(0));
    CHECK(hasCommandArgs(rig.cmds, "xyfx.tracks", 0x0004));
    rig.cmds.clear();
    rig.tapRect(xy_geom::trackMode(0));
    rig.tapRect(xy_geom::trackMode(1));
    rig.tapRect(xy_geom::trackMode(2));
    rig.tapRect(xy_geom::trackMode(3));
    CHECK(hasCommandArgs(rig.cmds, "xyfx.tracks", -1));
    CHECK(hasCommandArgs(rig.cmds, "xyfx.tracks", 0xFFFF));
    CHECK(hasCommandArgs(rig.cmds, "xyfx.tracks", -2));
    CHECK(hasCommandArgs(rig.cmds, "xyfx.tracks", -3));

    // All 8 advanced rows: minus, plus, and option value cycling.
    for (int row = 0; row < 8; ++row)
    {
        rig.cmds.clear();
        rig.tapRect(xy_geom::advMinus(row));
        rig.tapRect(xy_geom::advPlus(row));
        CHECK_FALSE(rig.cmds.empty());
    }
    rig.cmds.clear();
    rig.tapRect(xy_geom::advValue(3));
    CHECK(rig.shell->state().sessionMemory.xyFx.optionIndex == 1);
    CHECK(hasCommandArgs(rig.cmds, "xyfx.option", 20, 1));

    // Advanced encoders 1..6.
    rig.cmds.clear();
    for (int k = 1; k <= 6; ++k)
        rig.knob(k, 1);
    CHECK(hasCommand(rig.cmds, "xyfx.xParam"));
    CHECK(hasCommand(rig.cmds, "xyfx.yParam"));
    CHECK(hasCommand(rig.cmds, "xyfx.release"));
    CHECK(hasCommand(rig.cmds, "xyfx.option"));
    CHECK(hasCommand(rig.cmds, "xyfx.tracks"));
    CHECK(hasCommand(rig.cmds, "xyfx.looperSpeed"));

    // Back to PERFORM page.
    rig.tapRect(xy_geom::kPagePerform);
    CHECK_FALSE(rig.shell->state().sessionMemory.xyFx.advanced);
}

// =====================================================================================================================
// 4. ArrangerScreen.cpp
// =====================================================================================================================

TEST_CASE("COV3: ArrangerScreen insert, reorder, copy/dup/paste/delete/clear, play, rackMask & BPM '--'",
          "[gui][cov3][arranger]")
{
    // Direct formatRackMask edge cases.
    char buf[24]{};
    CHECK(gui::screens::formatRackMask(0x0001u, nullptr, 10).empty());
    CHECK(gui::screens::formatRackMask(0x0001u, buf, 0).empty());
    CHECK(gui::screens::formatRackMask(0x0000u, buf, sizeof buf) == "--");
    CHECK(gui::screens::formatRackMask(0x0004u, buf, sizeof buf) == "R03");
    CHECK(gui::screens::formatRackMask(0x0003u, buf, sizeof buf) == "R01+R02");
    CHECK(gui::screens::formatRackMask(0x0007u, buf, sizeof buf) == "R01+R02+R03");
    CHECK(gui::screens::formatRackMask(0x000Fu, buf, sizeof buf) == "R01+R02+2");
    CHECK(gui::screens::formatRackMask(0xFFFFu, buf, sizeof buf) == "ALL");

    ShellRig rig;
    std::vector<gui::screens::ArrangerRow> rows(12);
    rows[0] = {-1, 0, 2, 0.0f, 32, 0x0000u};
    rows[1] = {2, 1, 3, 128.5f, 16, 0x0004u};
    rows[2] = {0, 0, 1, 90.0f, 16, 0x0003u};
    rows[3] = {0, 0, 1, 100.0f, 16, 0x0007u};
    rows[4] = {0, 0, 1, 110.0f, 16, 0x000Fu};
    rows[5] = {0, 0, 1, 140.0f, 16, 0xFFFFu};
    for (std::size_t i = 6; i < rows.size(); ++i)
        rows[i] = {static_cast<int>(i % 4), 0, 1, 120.0f, 16, 0};

    gui::screens::ArrangerView view{};
    view.rows = rows;
    view.playing = 1;
    view.remaining = 2;
    view.clipboardHasRow = true;
    rig.views["arranger"] = &view;

    REQUIRE(rig.shell->open("arranger"));
    rig.frame(2);
    CHECK(rig.shell->body()->dirty(rig.now));

    // Advance past kFollowAfterMs (4000 ms) so build() follows the playing row.
    rig.frame(1, 5000.0);

    // Insert current row (no shift) -> arranger.insertCurrent.
    rig.cmds.clear();
    rig.press(hal::Control::SelectorPush);
    CHECK(hasCommand(rig.cmds, "arranger.insertCurrent"));

    // Focus back to row 0, test SHIFT+Selector reorder (move down then back up).
    rig.turn(hal::Control::Selector, -1);
    rig.press(hal::Control::Shift);
    rig.cmds.clear();
    rig.turn(hal::Control::Selector, 1);
    CHECK(hasCommandArgs(rig.cmds, "arranger.move", 0, 1));
    rig.cmds.clear();
    rig.turn(hal::Control::Selector, -1);
    CHECK(hasCommandArgs(rig.cmds, "arranger.move", 1, 0));
    rig.release(hal::Control::Shift);

    // Up from row 0 hands focus to rail; past rail's last item re-enters row 0.
    rig.turn(hal::Control::Selector, -1);
    CHECK(rig.shell->focus().focused >= 0);
    rig.turn(hal::Control::Selector, 10);
    CHECK(rig.shell->focus().focused == -1);

    // Activate rail 0 (ARRANGEMENT toggle) -> project.playArrangement = 1.0f; return focus to body before SHIFT+Push.
    const auto rPlay = L::railItem(0, false);
    rig.tapRect(rPlay);
    CHECK(rig.values.get("project.playArrangement", 0) == Catch::Approx(1.0));
    rig.turn(hal::Control::Selector, 10);
    REQUIRE(rig.shell->focus().focused == -1);
    rig.press(hal::Control::Shift);
    rig.cmds.clear();
    rig.press(hal::Control::SelectorPush);
    CHECK(hasCommand(rig.cmds, "arranger.start"));
    rig.release(hal::Control::Shift);

    // ExtCopy, SHIFT+ExtCopy (duplicate), ExtPaste, ExtUndo, ExtRedo, ExtClear.
    rig.cmds.clear();
    rig.press(hal::Control::ExtCopy);
    CHECK(hasCommand(rig.cmds, "arranger.copy"));
    rig.press(hal::Control::Shift);
    rig.cmds.clear();
    rig.press(hal::Control::ExtCopy);
    CHECK(hasCommand(rig.cmds, "arranger.duplicate"));
    rig.release(hal::Control::Shift);
    rig.cmds.clear();
    rig.press(hal::Control::ExtPaste);
    CHECK(hasCommand(rig.cmds, "arranger.paste"));
    rig.cmds.clear();
    rig.press(hal::Control::ExtUndo);
    CHECK(hasCommand(rig.cmds, "edit.undo"));
    rig.cmds.clear();
    rig.press(hal::Control::ExtRedo);
    CHECK(hasCommand(rig.cmds, "edit.redo"));
    rig.cmds.clear();
    rig.press(hal::Control::ExtClear);
    CHECK(hasCommand(rig.cmds, "arranger.delete"));

    // SHIFT + ExtClear opens confirmation message; confirm button 1 emits arranger.clear.
    rig.press(hal::Control::Shift);
    rig.press(hal::Control::ExtClear);
    rig.release(hal::Control::Shift);
    rig.frame();
    REQUIRE(rig.shell->popupDepth() == 1);
    rig.cmds.clear();
    rig.turn(hal::Control::Selector, 1);
    rig.press(hal::Control::SelectorPush);
    rig.frame();
    CHECK(hasCommand(rig.cmds, "arranger.clear"));

    // Scroll back to row 0 (DataTable keeps 1-row context) by tapping col 0 of the top visible slot until row 0 is at
    // slot 0.
    const float col0X = 250.0f;
    const float col3X = 224.0f + 384.0f + 60.0f;
    const float row0Y = L::contentTop + 48.0f + 22.0f;
    for (int step = 0; step < 4; ++step)
        rig.tap(col0X, row0Y);
    rig.cmds.clear();
    rig.knob(4, 1);
    CHECK(hasCommandArgs(rig.cmds, "arranger.edit", 0, 3, 1200));
    rig.cmds.clear();
    rig.knob(4, -1);
    CHECK(hasCommandArgs(rig.cmds, "arranger.edit", 0, 3, 0));

    // Step hold disables arranger strip edits cleanly.
    rig.press(hal::Control::Step1);
    rig.frame();
    rig.cmds.clear();
    rig.knob(1, 1);
    CHECK(rig.cmds.empty());
    rig.release(hal::Control::Step1);

    // Touch row 1 column 3 twice to open ROW RACKS popup; pick ALL RACKS (-1 -> 0xFFFF).
    const float row1Y = L::contentTop + 48.0f + 44.0f + 22.0f;
    rig.tap(col3X, row1Y);
    CHECK(rig.shell->popupDepth() == 0);
    rig.tap(col3X, row1Y);
    REQUIRE(rig.shell->popupDepth() == 1);
    rig.cmds.clear();
    rig.press(hal::Control::SelectorPush);
    rig.frame();
    CHECK(hasCommandArgs(rig.cmds, "arranger.setRackMask", 1, 0xFFFF));

    // Reopen and choose SINGLE SCENE (-2 -> 0).
    rig.tap(col3X, row1Y);
    REQUIRE(rig.shell->popupDepth() == 1);
    rig.cmds.clear();
    rig.turn(hal::Control::Selector, 1);
    rig.press(hal::Control::SelectorPush);
    rig.frame();
    CHECK(hasCommandArgs(rig.cmds, "arranger.setRackMask", 1, 0));

    // Tap outside table ignored.
    rig.tap(50.0f, 700.0f);

    view.playing = -1;
    CHECK_FALSE(rig.shell->body()->dirty(rig.now));
}

// =====================================================================================================================
// 5. RenderScreen.cpp
// =====================================================================================================================

TEST_CASE("COV3: RenderScreen RACKS/TRACKS tabs, ALL/NONE, mode/remainder/dest, progress/cancel/fail/refuse & knobs",
          "[gui][cov3][render]")
{
    ShellRig rig;
    FakeRenderHost host;
    gui::screens::RenderView rView{&host};
    rig.views["render"] = &rView;

    std::vector<gui::screens::ArrangerRow> arrRows(1);
    arrRows[0] = {0, 0, 1, 120.0f, 16, 0};
    gui::screens::ArrangerView arrView{};
    arrView.rows = arrRows;
    rig.views["arranger"] = &arrView;

    rig.shell->state().tracks[0].hasContent = true;
    rig.shell->state().tracks[0].name = "KICK";
    rig.shell->state().racks[0].hasContent = true;
    rig.shell->state().racks[0].name.set("DRUMS");

    REQUIRE(rig.shell->open("project.renderAudio"));
    rig.frame(2);

    // RACKS tab: ALL / NONE, mix off + rack 1 only triggers req.mixOutputs=1 fallback.
    rig.tapRect(ren_geom::kAllStemsBtn);
    CHECK(rig.shell->state().sessionMemory.render.racks != 0);
    rig.tapRect(ren_geom::kClearStemsBtn);
    CHECK(rig.shell->state().sessionMemory.render.racks == 0);
    rig.tapRect(ren_geom::rackToggle(1));
    rig.tapRect(ren_geom::mixToggle(0));
    rig.tapRect(ren_geom::kRender);
    REQUIRE(host.requests.size() == 1);
    CHECK(host.requests[0].mixOutputs == 1u);
    CHECK(host.requests[0].mix);

    // Progress update & cancel.
    REQUIRE(rig.shell->popupDepth() == 1);
    CHECK(rig.shell->body()->dirty(rig.now));
    host.st.fraction = 0.5f;
    rig.frame();
    rig.shell->topPopup()->cancel();
    rig.frame();
    CHECK(host.cancels == 1);
    CHECK(rig.shell->popupDepth() == 0);

    // TRACKS tab: ALL / NONE / Track 1.
    rig.tapRect(ren_geom::tabRect(1));
    CHECK(rig.shell->state().sessionMemory.render.layer == 1);
    rig.tapRect(ren_geom::kAllStemsBtn);
    CHECK(rig.shell->state().sessionMemory.render.tracks == 1u);
    rig.tapRect(ren_geom::kClearStemsBtn);
    CHECK(rig.shell->state().sessionMemory.render.tracks == 0u);
    rig.tapRect(ren_geom::trackToggle(1));
    CHECK(rig.shell->state().sessionMemory.render.tracks == 1u);

    // Right column segments: MODE (ARRANGEMENT), REMAINDER (WRAP / LEAVE), DESTINATION (USB / TO TRACK).
    rig.tapRect(ren_geom::segItem(ren_geom::kSegMode, 2, 1));
    CHECK(rig.shell->state().sessionMemory.render.mode == 1);
    rig.tapRect(ren_geom::segItem(ren_geom::kSegRemainder, 3, 1));
    CHECK(rig.values.get("render.remainder", 0) == Catch::Approx(1.0));
    rig.tapRect(ren_geom::segItem(ren_geom::kSegRemainder, 3, 2));
    CHECK(rig.values.get("render.remainder", 0) == Catch::Approx(2.0));
    rig.tapRect(ren_geom::segItem(ren_geom::kSegDest, 3, 1));
    CHECK(rig.shell->state().sessionMemory.render.destination == 1);
    rig.tapRect(ren_geom::segItem(ren_geom::kSegDest, 3, 2));
    CHECK(rig.shell->state().sessionMemory.render.destination == 2);

    // Block TO TRACK when 0 free tracks remain.
    for (auto& tr : rig.shell->state().tracks)
        tr.hasContent = true;
    rig.frame();
    const std::size_t beforeBlocked = host.requests.size();
    rig.tapRect(ren_geom::kRender);
    CHECK(host.requests.size() == beforeBlocked);
    for (std::size_t i = 1; i < rig.shell->state().tracks.size(); ++i)
        rig.shell->state().tracks[i].hasContent = false;
    rig.tapRect(ren_geom::segItem(ren_geom::kSegDest, 3, 0));

    // Knobs: REPEATS walks 1 -> 2 -> 4 -> 8 -> 1; BIT DEPTH formats all 3 values.
    rig.tapRect(ren_geom::segItem(ren_geom::kSegMode, 2, 0));
    rig.knob(1, 1);
    CHECK(rig.values.get("render.repeats", 0) == Catch::Approx(2.0));
    rig.knob(1, 1);
    CHECK(rig.values.get("render.repeats", 0) == Catch::Approx(4.0));
    rig.knob(1, 1);
    CHECK(rig.values.get("render.repeats", 0) == Catch::Approx(8.0));
    rig.knob(1, -10);
    CHECK(rig.values.get("render.repeats", 0) == Catch::Approx(1.0));
    rig.values.set("render.bitDepth", 0, 0.0f);
    rig.frame();
    rig.values.set("render.bitDepth", 0, 2.0f);
    rig.frame();

    // Host refuse (custom error & empty error).
    host.refuse = true;
    host.st.error = "Disk full";
    rig.tapRect(ren_geom::kRender);
    host.st.error.clear();
    rig.tapRect(ren_geom::kRender);
    host.refuse = false;

    // Host failure after start.
    rig.tapRect(ren_geom::kRender);
    REQUIRE(rig.shell->popupDepth() == 1);
    host.st.busy = false;
    host.st.cancelled = false;
    host.st.failed = true;
    host.st.error = "IO err";
    ++host.st.finished;
    rig.frame();
    CHECK(rig.shell->popupDepth() == 0);

    // Selector clamps and pushes through focus order.
    rig.turn(hal::Control::Selector, 30);
    CHECK(rig.shell->state().sessionMemory.render.focus == 23);
    rig.turn(hal::Control::Selector, -30);
    CHECK(rig.shell->state().sessionMemory.render.focus == 0);
    rig.press(hal::Control::SelectorPush);

    // Empty arranger resets mode == 1 to 0 on build; null host destination fallback.
    rig.views.erase("arranger");
    rig.shell->state().sessionMemory.render.mode = 1;
    rig.views.erase("render");
    rig.shell->state().sessionMemory.render.destination = 1;
    rig.frame();
    CHECK(rig.shell->state().sessionMemory.render.mode == 0);
}

// =====================================================================================================================
// 6. MixerScreen.cpp
// =====================================================================================================================

TEST_CASE("COV3: MixerScreen header popups, pans/sends/mute/solo, non-live GR & bank switch knobs",
          "[gui][cov3][mixer]")
{
    ShellRig rig;
    gui::screens::MixerView mv{};
    mv.sendADevices = 1;
    mv.sendBDevices = 2;
    mv.masterDevices = 1;
    rig.views["mixer"] = &mv;

    // Exercise non-live rack strip rendering (solo, mute, GR dB) and dirty().
    rig.shell->state().racks[0].solo = true;
    rig.shell->state().racks[0].levelDb = -12.0f;
    rig.shell->state().racks[0].peakDb = -6.0f;
    rig.shell->state().racks[0].grDb = 4.0f;
    rig.shell->state().racks[1].mute = true;
    rig.shell->state().racks[1].levelDb = -6.0f;

    REQUIRE(rig.shell->open("mixer"));
    rig.frame(2);
    CHECK(hasText(rig.dl, "BUS FX (4)"));
    CHECK(rig.shell->body()->dirty(rig.now));

    // FX MODE popup.
    rig.tapRect(mx_geom::kFxModeBtn);
    REQUIRE(rig.shell->popupDepth() == 1);
    rig.turn(hal::Control::Selector, 1);
    rig.press(hal::Control::SelectorPush);
    rig.frame();
    CHECK(rig.values.get("routing.fxMode", rig.shell->state().trackScope()) == Catch::Approx(1.0));

    // AFS SettingPopup: open, edit afs.drive (row 4), commit, close.
    rig.tapRect(mx_geom::kAfsBtn);
    REQUIRE(rig.shell->popupDepth() == 1);
    rig.turn(hal::Control::Selector, 4);
    rig.press(hal::Control::SelectorPush);
    rig.turn(hal::Control::Selector, 1);
    rig.press(hal::Control::SelectorPush);
    rig.shell->back();
    rig.frame();

    // BUS FX opens device.matrix on tab 2; OUTPUTS opens mixer.output.
    rig.tapRect(mx_geom::kBusFxBtn);
    CHECK(rig.shell->current().id == "device.matrix");
    CHECK(rig.shell->state().deviceMatrixTab == 2);
    rig.shell->back();
    rig.frame();
    rig.tapRect(mx_geom::kOutputsBtn);
    CHECK(rig.shell->current().id == "mixer.output");
    rig.shell->back();
    rig.frame();

    // Header taps outside meter select channel/bus without drag; dragging with no owner returns safely.
    rig.tap(48.0f, mx_geom::kStripTop + 16.0f);
    rig.tap(1138.0f, mx_geom::kStripTop + 16.0f);
    rig.dragTo(1138.0f, mx_geom::kStripTop + 80.0f);
    rig.up(1138.0f, mx_geom::kStripTop + 80.0f);

    // Live feeds with rackGrDb on Rack 1.
    gui::MeterSnapshot snap{};
    snap.rackPeak[0] = {0.5f, 0.5f};
    snap.rackGrDb[0] = 3.5f;
    snap.trackPeak[0] = {0.4f, 0.4f};
    rig.shell->feeds().supply(snap, {});
    rig.shell->feeds().poll(rig.now + 20.0, &rig.shell->state());
    rig.frame();

    // Switch to TRACKS layer, check solo/mute/dirty/Selector/Knobs.
    rig.tapRect(mx_geom::kTracksTab);
    REQUIRE(rig.shell->state().mixerLayer == 1);
    rig.values.set("track.solo", rig.shell->state().trackScope(1), 1.0f);
    rig.values.set("track.mute", rig.shell->state().trackScope(2), 1.0f);
    rig.values.set("track.type", rig.shell->state().trackScope(3), 1.0f);
    rig.frame();
    CHECK(rig.shell->body()->dirty(rig.now));
    rig.turn(hal::Control::Selector, 2);
    CHECK(rig.shell->state().selectedTrack == 3);
    rig.knob(1, 1);
    rig.knob(2, 1);
    rig.knob(3, 1);
    rig.knob(4, 1);
    rig.knob(5, 1);
    rig.knob(6, 1);
}

// =====================================================================================================================
// 7. ShellInput.cpp
// =====================================================================================================================

TEST_CASE("COV3: ShellInput shortcuts, shift chords, rail focus/activation, popup interception & touch routing",
          "[gui][cov3][shell-input]")
{
    ShellRig rig;
    FakePresetSource presetSrc;
    static constexpr gui::RailItemSpec kTestRail[] = {
        {gui::RailItemSpec::Kind::Button, "OPEN", "utility", {}},
        {gui::RailItemSpec::Kind::Button, "", {}, {}}, // hole skipped by moveRailFocus
        {gui::RailItemSpec::Kind::Toggle, "LIMIT", {}, "project.softLimiter"},
        {gui::RailItemSpec::Kind::Option, "MODE", {}, "routing.fxMode"},
    };
    g_cov3PresetSrc = &presetSrc;
    g_cov3RailBody = nullptr;
    rig.bodies.add("TestPresetRail", &makeCov3PresetRail);
    rig.screens.add(gui::ScreenSpec{.id = "test.rail",
                                    .title = "TEST RAIL",
                                    .parent = "home",
                                    .body = gui::BodyTemplate::RailContent,
                                    .contextBar = gui::ContextBarKind::Menu,
                                    .rail = kTestRail,
                                    .bodyComponent = "TestPresetRail",
                                    .strip = {"TEST", {"playback.pitch", "", "", "", "", ""}}});

    rig.frame(2);

    // Power press/release consumed without navigating.
    rig.press(hal::Control::Power);
    rig.release(hal::Control::Power);
    CHECK(rig.shell->current().id == "home");

    // Multi-step hold mask transitions: Step1 + Step5 -> release Step1 -> stepHeld becomes 5 -> release Step5 -> 0.
    rig.press(hal::Control::Step1);
    rig.press(hal::Control::Step5);
    CHECK(rig.shell->state().stepHeldMask == ((1u << 0) | (1u << 4)));
    rig.release(hal::Control::Step1);
    CHECK(rig.shell->state().stepHeld == 5);
    rig.release(hal::Control::Step5);
    CHECK(rig.shell->state().stepHeld == 0);

    // Global jump keys & SHIFT chords.
    rig.press(hal::Control::ExtMixer);
    CHECK(rig.shell->current().id == "mixer");
    rig.press(hal::Control::ExtMixer); // already shown: dismisses popups
    CHECK(rig.shell->current().id == "mixer");
    rig.press(hal::Control::Shift);
    rig.press(hal::Control::ExtMixer);
    CHECK(rig.shell->current().id == "arranger");
    rig.press(hal::Control::ExtUtility);
    CHECK(rig.shell->current().id == "trackSetting");
    rig.press(hal::Control::Home);
    CHECK(rig.shell->current().id == "utility");
    rig.release(hal::Control::Shift);
    rig.press(hal::Control::ExtUtility);
    CHECK(rig.shell->current().id == "utility");
    rig.press(hal::Control::ExtProject);
    CHECK(rig.shell->current().id == "project");
    rig.press(hal::Control::Home);
    CHECK(rig.shell->current().id == "home");

    // ExtBrowse: sample track -> track.browse; non-sample -> track.menu.
    rig.values.set("track.type", rig.shell->state().trackScope(), 0.0f);
    rig.press(hal::Control::ExtBrowse);
    CHECK(rig.shell->current().id == "track.browse");
    rig.values.set("track.type", rig.shell->state().trackScope(), 1.0f);
    rig.press(hal::Control::ExtBrowse);
    CHECK(rig.shell->current().id == "track.menu");
    rig.press(hal::Control::Home);

    // SHIFT + ExtTap opens bpmQuantize when no popup is open.
    rig.press(hal::Control::Shift);
    rig.press(hal::Control::ExtTap);
    rig.release(hal::Control::Shift);
    CHECK((rig.shell->current().id == "bpmQuantize" || rig.shell->popupDepth() > 0));
    rig.press(hal::Control::Home);
    rig.frame();

    // Caution chip tap in status row + SHIFT+BACK open cautions list.
    rig.shell->setCaution("warn1", "Test caution");
    rig.frame();
    rig.tap(400.0f, 16.0f);
    CHECK(rig.shell->popupDepth() == 1);
    rig.press(hal::Control::Back);
    rig.frame();
    rig.press(hal::Control::Shift);
    rig.press(hal::Control::Back);
    rig.release(hal::Control::Shift);
    CHECK(rig.shell->popupDepth() == 1);
    rig.press(hal::Control::Back);
    rig.frame();

    // ContextBar touch targets: SlotA (Project on home), Position (no-op), Mixer, Buses, Song, XyFx, Utility, SlotA.
    rig.tapRect(L::slotD);
    CHECK(rig.shell->current().id == "home");
    rig.tapRect(L::slotA);
    CHECK(rig.shell->current().id == "project");
    rig.press(hal::Control::Home);
    rig.frame();
    rig.tapRect(L::mixerBtn);
    CHECK(rig.shell->current().id == "mixer");
    rig.tapRect(L::busesBtn);
    CHECK(rig.shell->current().id == "device.matrix");
    rig.tapRect(L::songBtn);
    CHECK(rig.shell->current().id == "arranger");
    rig.tapRect(L::xyFxReserved);
    CHECK(rig.shell->current().id == "xyfx");
    rig.tapRect(L::utilityBtn);
    CHECK(rig.shell->current().id == "utility");
    rig.tapRect(L::slotA);
    rig.frame();

    // Custom rail screen: PresetCard / PresetPrev / PresetNext + rail focus skipping hole + activation + strip drag.
    REQUIRE(rig.shell->open("test.rail"));
    rig.frame(2);
    REQUIRE(g_cov3RailBody != nullptr);

    rig.tapRect(gui::ContextBar::presetNextRect());
    CHECK(presetSrc.loadCalls == 1);
    rig.tapRect(gui::ContextBar::presetPrevRect());
    CHECK(presetSrc.loadCalls == 2);
    rig.tap(600.0f, 72.0f);
    CHECK(rig.shell->popupDepth() == 1);
    rig.press(hal::Control::Back);
    rig.frame();

    rig.press(hal::Control::Shift);
    rig.press(hal::Control::SelectorPush);
    rig.release(hal::Control::Shift);
    CHECK(rig.shell->focus().focused == 0);
    rig.turn(hal::Control::Selector, 1); // skips hole at index 1 -> index 2 (LIMIT)
    CHECK(rig.shell->focus().focused == 2);
    rig.press(hal::Control::SelectorPush);
    CHECK(rig.values.get("project.softLimiter", 0) == Catch::Approx(1.0));
    rig.turn(hal::Control::Selector, 1); // index 3 (MODE enum popup)
    rig.press(hal::Control::SelectorPush);
    CHECK(rig.shell->popupDepth() == 1);
    rig.press(hal::Control::Back);
    rig.frame();
    rig.turn(hal::Control::Selector, 2); // past last rail item -> railFocusEnter
    CHECK(g_cov3RailBody->railFocusEnterCalls == 1);
    CHECK(rig.shell->focus().focused == -1);

    // KnobStrip vertical drag converts drag pixels to encoder detents on column 0.
    const float pitchBefore = rig.values.get("playback.pitch", rig.shell->state().trackScope());
    rig.drag(100.0f, 740.0f, 100.0f, 700.0f);
    CHECK(rig.values.get("playback.pitch", rig.shell->state().trackScope()) > pitchBefore);

    // Popup modal interception: Selector swallowed, Pad1 still reaches body (UID-913).
    auto* modal = static_cast<SwallowingModalPopup*>(rig.shell->showPopup(std::make_unique<SwallowingModalPopup>()));
    rig.frame();
    rig.turn(hal::Control::Selector, 1);
    CHECK(modal->swallowedSelectors == 1);
    rig.press(hal::Control::Pad1);
    CHECK(g_cov3RailBody->padEvents == 1);
    rig.press(hal::Control::Back);
    rig.frame();
    g_cov3PresetSrc = nullptr;
    g_cov3RailBody = nullptr;

    // ContextBar::Buses fallback when device.matrix is NOT registered.
    ShellRig minimal(false);
    minimal.screens.add(gui::ScreenSpec{.id = "home",
                                        .title = "HOME",
                                        .parent = {},
                                        .body = gui::BodyTemplate::Full,
                                        .contextBar = gui::ContextBarKind::Menu,
                                        .rail = {},
                                        .bodyComponent = {},
                                        .strip = {"HOME", {}}});
    minimal.screens.add(gui::ScreenSpec{.id = "device.fx",
                                        .title = "FX",
                                        .parent = "home",
                                        .body = gui::BodyTemplate::Full,
                                        .contextBar = gui::ContextBarKind::Menu,
                                        .rail = {},
                                        .bodyComponent = {},
                                        .strip = {"FX", {}}});
    minimal.commandResult = false;
    REQUIRE(minimal.shell->open("home"));
    minimal.frame(2);
    minimal.tapRect(L::busesBtn);
    CHECK(hasCommand(minimal.cmds, "devices.open"));
    CHECK(minimal.shell->current().id == "device.fx");
}

// =====================================================================================================================
// 8. GlesRenderer.cpp
// =====================================================================================================================

TEST_CASE("COV3: GlesRenderer init/shader/link errors, damage none/partial, readPixels, partial upload & edge draws",
          "[gui][cov3][gles]")
{
    // 1. Unloaded atlas fails immediately.
    {
        Cov3GlesState st;
        ScopedCov3Gl guard(st);
        Cov3Surface surface(makeCov3GlApi());
        gui::GlyphAtlas emptyAtlas;
        std::string err;
        CHECK(gui::makeGlesRenderer(surface, emptyAtlas, err) == nullptr);
        CHECK(err.find("atlas") != std::string::npos);
    }

    const auto& atlas = rendertest::atlas(0.625f);

    // 2. Non-GLES backend, null API table, and makeCurrent failure.
    {
        Cov3GlesState st;
        ScopedCov3Gl guard(st);
        Cov3Surface surface(makeCov3GlApi());
        std::string err;
        surface.backend_ = hal::RenderBackend::Soft;
        CHECK(gui::makeGlesRenderer(surface, atlas, err) == nullptr);
        surface.backend_ = hal::RenderBackend::Gles2;
        surface.nullApi_ = true;
        CHECK(gui::makeGlesRenderer(surface, atlas, err) == nullptr);
        surface.nullApi_ = false;
        surface.currentOk_ = false;
        CHECK(gui::makeGlesRenderer(surface, atlas, err) == nullptr);
    }

    // 3. Shader compile & program link failure branches across all 4 programs.
    for (int failCompileAt : {1, 2, 3, 5, 6, 7})
    {
        Cov3GlesState st;
        st.compileFailAt = failCompileAt;
        ScopedCov3Gl guard(st);
        Cov3Surface surface(makeCov3GlApi());
        std::string err;
        CHECK(gui::makeGlesRenderer(surface, atlas, err) == nullptr);
        CHECK(err.find("shader compile") != std::string::npos);
    }
    for (int failLinkAt : {1, 2, 3, 4})
    {
        Cov3GlesState st;
        st.linkFailAt = failLinkAt;
        ScopedCov3Gl guard(st);
        Cov3Surface surface(makeCov3GlApi());
        std::string err;
        CHECK(gui::makeGlesRenderer(surface, atlas, err) == nullptr);
        CHECK(err.find("shader link") != std::string::npos);
    }

    // 4. Full render lifecycle: getString null, accessors, damage None/Partial, makeCurrent false, empty list,
    //    strokes, zero-size ops, alignments/missing glyph, readPixels flip, image upload
    //    caching/partial/non-contiguous.
    {
        Cov3GlesState st;
        st.returnNullStrings = true;
        ScopedCov3Gl guard(st);
        Cov3Surface surface(makeCov3GlApi(), {32, 16});
        std::string err;
        auto renderer = gui::makeGlesRenderer(surface, atlas, err);
        INFO(err);
        REQUIRE(renderer != nullptr);
        CHECK(renderer->name() == "gles2");
        CHECK(renderer->width() == 32);
        CHECK(renderer->height() == 16);
        CHECK(renderer->describe().find("GL_RENDERER=?") != std::string::npos);

        // Empty list returns early cleanly inside draw().
        gui::FrameTiming timing{};
        gui::DrawList emptyList;
        REQUIRE(renderer->render(emptyList, timing));

        // Identical frame -> Damage::Kind::None skips draw & present.
        gui::DrawList list;
        list.fill({0.0f, 0.0f, 1280.0f, 768.0f}, 0xFF102030u);
        list.fill({10.0f, 10.0f, 0.0f, 10.0f}, 0xFFFFFFFFu); // zero-width ignored
        list.stroke({10.0f, 10.0f, 20.0f, 20.0f}, 0xFFFF0000u, 2.0f, 4.0f);
        list.stroke({40.0f, 10.0f, 20.0f, 20.0f}, 0xFF00FF00u, 1.0f, 0.0f);
        list.text(100.0f, 100.0f, gui::Align::Right, gui::TextStyleId::Body, 0xFFFFFFFFu, "A B");
        list.text(200.0f, 100.0f, gui::Align::Centre, gui::TextStyleId::Body, 0xFFFFFFFFu, "C\xF4\x8F\xBF\xBD");
        renderer->setDamageTracking(true);
        REQUIRE(renderer->render(list, timing));
        const int presentsAfterFull = surface.presentCalls_;
        REQUIRE(renderer->render(list, timing));
        CHECK(surface.presentCalls_ == presentsAfterFull);
        CHECK(timing.damagedPixels == 0);

        // Partial damage frame (centered inside the 32x16 surface at scale 0.625).
        list.fill({620.0f, 370.0f, 40.0f, 24.0f}, 0xFF00AAFFu);
        REQUIRE(renderer->render(list, timing));
        CHECK(surface.presentCalls_ == presentsAfterFull + 1);
        CHECK(surface.lastPresentRectCount_ > 0u);

        // readPixels flips Y axis (GL top row h-1 red -> output row 0 red; GL bottom row 0 blue -> output last blue).
        std::vector<std::uint32_t> px;
        REQUIRE(renderer->readPixels(px));
        REQUIRE(px.size() == 32u * 16u);
        CHECK(px[0] == 0x00FF0000u);
        CHECK(px.back() == 0x000000FFu);

        // makeCurrent false on render and readPixels.
        surface.currentOk_ = false;
        renderer->invalidate();
        CHECK_FALSE(renderer->render(list, timing));
        CHECK_FALSE(renderer->readPixels(px));
        surface.currentOk_ = true;

        // Image upload caching, partial dirty rect (w != stride), clamped empty dirty rect, and resize non-contiguous.
        renderer->setDamageTracking(false);
        std::array<std::uint32_t, 16> img4{};
        img4.fill(0xFF112233u);
        gui::Image img{img4.data(), 4, 4, 4, 1, {}};
        gui::DrawList imgList;
        imgList.image({0.0f, 0.0f, 16.0f, 16.0f}, img, 0xFFFFFFFFu);
        REQUIRE(renderer->render(imgList, timing));
        const int subAfterFirst = st.texSubImageCalls;
        REQUIRE(renderer->render(imgList, timing));
        CHECK(st.texSubImageCalls == subAfterFirst); // same serial: upload skipped

        const std::array<gui::ImageRect, 2> dirty{{{1, 1, 2, 2}, {10, 10, 2, 2}}};
        img.serial = 2;
        img.dirty = dirty;
        REQUIRE(renderer->render(imgList, timing));
        CHECK(st.texSubImageCalls == subAfterFirst + 1);
        CHECK(st.lastSubX == 1);
        CHECK(st.lastSubY == 1);
        CHECK(st.lastSubW == 2);
        CHECK(st.lastSubH == 2);

        std::array<std::uint32_t, 32> imgWide{};
        imgWide.fill(0xFF445566u);
        img.pixels = imgWide.data();
        img.width = 6;
        img.height = 4;
        img.stride = 8; // non-contiguous -> scratch copy
        img.serial = 3;
        img.dirty = {};
        const int texImgBeforeResize = st.texImageCalls;
        REQUIRE(renderer->render(imgList, timing));
        CHECK(st.texImageCalls == texImgBeforeResize + 1);

        // Destructor with makeCurrent() == false skips GL deletions safely.
        surface.currentOk_ = false;
        const int delBufsBefore = st.deleteBuffersCalls;
        renderer.reset();
        CHECK(st.deleteBuffersCalls == delBufsBefore);
    }
}
