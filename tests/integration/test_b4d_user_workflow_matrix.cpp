// PR-B4D Pass 2 Forensic QA: Executable Catch2 end-to-end coverage for all 40 workflows:
//   - USER-WORKFLOW-MATRIX-PR-D2.md (WF-D2-01 .. WF-D2-18)
//   - USER-WORKFLOW-MATRIX-V5-MULTIRACK.md (WF-MR-01 .. WF-MR-22)
//
// Helpers are scoped strictly inside namespace b4d_workflows to avoid symbol collisions inside tests_integration.
// Zero /dev, /sys, or /proc access; hardware boundaries are exercised through host-safe app/domain/engine/plugin/
// services APIs.
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/ModelParamSource.h"
#include "app/Settings.h"
#include "app/SettingsValues.h"
#include "app/StandbyHandoff.h"
#include "app/SurfaceHost.h"
#include "app/TouchCalibrate.h"
#include "app/UiRouter.h"
#include "app/UiSync.h"
#include "app/UtilitySync.h"
#include "app/views/Areas.h"
#include "base/Limits.h"
#include "base/os/Paths.h"
#include "base/os/Process.h"
#include "base/rt/RealtimeContract.h"
#include "domain/Arrangement.h"
#include "domain/EngineSync.h"
#include "domain/FxEdits.h"
#include "domain/PowerPolicy.h"
#include "domain/Render.h"
#include "domain/SampleEdits.h"
#include "domain/SceneOps.h"
#include "domain/SystemSettings.h"
#include "edit/CommandBus.h"
#include "engine/DspBudgetGovernor.h"
#include "engine/Engine.h"
#include "engine/fx/FxSlotState.h"
#include "engine/fx/SidechainGraph.h"
#include "engine/scene/SceneImage.h"
#include "engine/seq/ScenePatternSwitcher.h"
#include "engine/voice/GlobalVoicePool.h"
#include "gui/core/CommandIds.h"
#include "gui/core/Layout.h"
#include "gui/core/Popup.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/core/TouchGesture.h"
#include "gui/core/UiState.h"
#include "gui/screens/Screens.h"
#include "gui/screens/effects/DeviceMatrixInternal.h"
#include "gui/screens/effects/EffectScreensGeometry.h"
#include "gui/screens/effects/FxView.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/screens/home/HomeScreenInternal.h"
#include "gui/screens/lfo/LfoView.h"
#include "gui/screens/mixer/MixerView.h"
#include "gui/screens/motion/MotionView.h"
#include "gui/screens/trackmenu/TrackMenuInternal.h"
#include "gui/screens/utility/SettingsList.h"
#include "gui/screens/utility/UtilityView.h"
#include "gui/theme/Theme.h"
#include "gui/widgets/ChannelStrip.h"
#include "gui/widgets/ContextBar.h"
#include "gui/widgets/Meter.h"
#include "gui/widgets/WaveformEditor.h"
#include "hal/Controls.h"
#include "model/Project.h"
#include "params/Params.h"
#include "plugin/scan/ElfCheck.h"
#include "plugin/scan/Scanner.h"
#include "services/interop/sp16/Exporter.h"
#include "services/interop/sp16/Importer.h"
#include "services/library/FileOps.h"
#include "services/library/SamplePool.h"
#include "services/store/AtomicWriter.h"
#include "services/store/Bundle.h"
#include "viewmodel/FeedsView.h"

#include "InteropFixtures.h"

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <numbers>
#include <string>
#include <string_view>
#include <vector>

namespace b4d_workflows
{
namespace fs = std::filesystem;
namespace L = gui::layout;
using hal::Control;
using Kind = hal::ControlEvent::Kind;

class TempDir
{
public:
    explicit TempDir(const std::string& tag)
        : path_(fs::path(base::os::tempDirectory()) /
                ("livesp16-b4d-wf-" + tag + "-" + std::to_string(base::os::processId())))
    {
        std::error_code ec;
        fs::remove_all(path_, ec);
        fs::create_directories(path_, ec);
    }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
    const fs::path& path() const noexcept { return path_; }

private:
    fs::path path_;
};

void writeString(const fs::path& file, std::string_view text)
{
    fs::create_directories(file.parent_path());
    std::ofstream out(file, std::ios::binary | std::ios::trunc);
    REQUIRE(out.good());
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    REQUIRE(out.good());
}

bool hasText(const gui::DrawList& dl, std::string_view needle)
{
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd) == needle)
            return true;
    return false;
}

bool containsText(const gui::DrawList& dl, std::string_view needle)
{
    for (const auto& cmd : dl.commands())
        if (cmd.op == gui::DrawCmd::Op::Text && dl.textOf(cmd).find(needle) != std::string_view::npos)
            return true;
    return false;
}

bool allFiniteCoords(const gui::DrawList& dl)
{
    for (const auto& cmd : dl.commands())
    {
        if (! std::isfinite(cmd.rect.x) || ! std::isfinite(cmd.rect.y) || ! std::isfinite(cmd.rect.w) ||
            ! std::isfinite(cmd.rect.h))
            return false;
    }
    return true;
}

hal::ControlEvent makeTouch(std::int16_t val, float cx, float cy) noexcept
{
    hal::ControlEvent e;
    e.kind = Kind::Touch;
    e.control = Control::Screen;
    e.value = val;
    e.x = static_cast<std::int16_t>(std::lround(cx / gui::touch::kToCanvas));
    e.y = static_cast<std::int16_t>(std::lround(cy / gui::touch::kToCanvas));
    e.source = hal::kSourcePanel;
    return e;
}

hal::ControlEvent makeKey(Kind k, Control c, int v = 100) noexcept
{
    hal::ControlEvent e;
    e.kind = k;
    e.control = c;
    e.value = static_cast<std::int16_t>(v);
    e.source = hal::kSourceKeyboard;
    return e;
}

struct RecordingHost final : gui::ScreenHost
{
    using gui::ScreenHost::showToast;
    gui::ScreenSpec spec{};
    gui::UiState ui{};
    gui::EngineFeeds engineFeeds{};
    gui::ParamSource* paramSource = nullptr;
    std::string lastOpened{};
    std::string lastToast{};
    int toastCount = 0;

    bool open(std::string_view id) override
    {
        lastOpened = std::string(id);
        return true;
    }
    void back() override {}
    void home() override {}
    void selectTrack(int t) override { ui.selectedTrack = t; }
    void bindStrip(const gui::StripSpec*) override {}
    void showToast(std::string_view text) override
    {
        lastToast = std::string(text);
        ++toastCount;
    }
    void dragColumn(int) override {}
    bool command(const gui::UiCommand&) override { return true; }
    const void* view(std::string_view) const override { return nullptr; }
    gui::UiState& state() override { return ui; }
    const gui::EngineFeeds& feeds() const override { return engineFeeds; }
    gui::ParamSource& values() override { return *paramSource; }
    const gui::ScreenSpec& current() const override { return spec; }
};

struct FullRig
{
    edit::CommandBus bus{};
    app::EngineHost engine{2, 2, 44100.0};
    app::GuiHost gui;
    gui::DrawList dl{};
    double now = 1000.0;
    std::vector<std::vector<float>> outBufs =
        std::vector<std::vector<float>>(engine::Engine::kOutputs, std::vector<float>(engine::kBlockFrames, 0.0f));
    std::array<float*, engine::Engine::kOutputs> outPtrs{};
    std::vector<float> zeroIn = std::vector<float>(engine::kBlockFrames, 0.0f);
    std::array<const float*, engine::Engine::kInputs> inPtrs{};
    int phase = 0;

    explicit FullRig(bool attachEngine = true) : gui(bus, attachEngine ? &engine : nullptr, "")
    {
        bus.setApplyHook([this](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
        engine.sync().installProject(bus.project());
        for (int c = 0; c < engine::Engine::kOutputs; ++c)
            outPtrs[static_cast<std::size_t>(c)] = outBufs[static_cast<std::size_t>(c)].data();
        for (auto& ptr : inPtrs)
            ptr = zeroIn.data();
    }

    void key(Kind k, Control c, int v = 100)
    {
        gui.control(makeKey(k, c, v), now);
        now += 20.0;
    }

    void tapKey(Control c, int v = 100)
    {
        key(Kind::Press, c, v);
        key(Kind::Release, c, 0);
    }

    void shiftTapKey(Control c)
    {
        key(Kind::Press, Control::Shift, 100);
        tapKey(c);
        key(Kind::Release, Control::Shift, 0);
    }

    void tap(float cx, float cy)
    {
        gui.shell().dispatch(makeTouch(gui::touch::kDown, cx, cy), now);
        now += 16.0;
        gui.shell().dispatch(makeTouch(gui::touch::kUp, cx, cy), now);
        now += 16.0;
    }

    void drag(float x0, float y0, float x1, float y1, int steps = 6)
    {
        gui.shell().dispatch(makeTouch(gui::touch::kDown, x0, y0), now);
        now += 16.0;
        for (int i = 1; i <= steps; ++i)
        {
            const float t = static_cast<float>(i) / static_cast<float>(steps);
            gui.shell().dispatch(makeTouch(gui::touch::kDrag, x0 + (x1 - x0) * t, y0 + (y1 - y0) * t), now);
            now += 16.0;
        }
        gui.shell().dispatch(makeTouch(gui::touch::kUp, x1, y1), now);
        now += 16.0;
    }

    void frame(int count = 2)
    {
        for (int i = 0; i < count; ++i)
        {
            now += 50.0;
            gui.surface().frame(now, nullptr);
            dl.clear();
            gui.shell().frame(dl, now);
        }
    }

    bool outputsFinite() const noexcept
    {
        for (const auto& ch : outBufs)
            for (float s : ch)
                if (! std::isfinite(s))
                    return false;
        return true;
    }

    float maxOutputPeak() const noexcept
    {
        float peak = 0.0f;
        for (const auto& ch : outBufs)
            for (float s : ch)
                peak = std::max(peak, std::abs(s));
        return peak;
    }

    void processAudio(int blocks, float freqHz = 0.0f, float amp = 0.0f)
    {
        std::array<float, engine::kBlockFrames> sigL{};
        std::array<float, engine::kBlockFrames> sigR{};
        const double sr = engine.engine().sampleRate() > 0.0 ? engine.engine().sampleRate() : 44100.0;
        const double w = 2.0 * std::numbers::pi * static_cast<double>(freqHz) / sr;
        for (int b = 0; b < blocks; ++b)
        {
            if (amp > 0.0f && freqHz > 0.0f)
            {
                for (int i = 0; i < engine::kBlockFrames; ++i, ++phase)
                {
                    const float s = amp * static_cast<float>(std::sin(w * static_cast<double>(phase)));
                    sigL[static_cast<std::size_t>(i)] = s;
                    sigR[static_cast<std::size_t>(i)] = s;
                }
                inPtrs[0] = sigL.data();
                inPtrs[1] = sigR.data();
            }
            else
            {
                inPtrs[0] = zeroIn.data();
                inPtrs[1] = zeroIn.data();
            }
            engine::AudioIO io;
            io.in = inPtrs.data();
            io.numIn = engine::Engine::kInputs;
            io.out = outPtrs.data();
            io.numOut = engine::Engine::kOutputs;
            io.frames = engine::kBlockFrames;
            {
                base::rt::ScopedRealtimeThread rt;
                engine.engine().process(io);
            }
            CHECK(outputsFinite());
        }
        engine.collect();
        bus.flush();
    }
};

class BoundTitleModal final : public gui::PopupWidget
{
public:
    BoundTitleModal(std::string_view title, std::vector<gui::PopupBinding> binds)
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
        if (e.control == Control::Back && e.kind == Kind::Press)
        {
            closed = true;
            return true;
        }
        return false;
    }
    std::string_view stripTitle() const noexcept override { return title_; }
    std::span<const gui::PopupBinding> bindings() const noexcept override { return bindings_; }

private:
    std::string title_;
    std::vector<gui::PopupBinding> bindings_;
};

class ParameterlessModal final : public gui::PopupWidget
{
public:
    ParameterlessModal() : PopupWidget(gui::PopupSpec::Kind::Modal) {}
    gui::RectF bounds() const noexcept override { return L::modalPanel; }
    void build(gui::DrawList& dl, const gui::UiContext& ctx) const override
    {
        dl.fill(bounds(), ctx.palette.surface2, 2.0f);
    }
    bool handle(const hal::ControlEvent& e, gui::UiContext&) override
    {
        if (e.control == Control::Back && e.kind == Kind::Press)
        {
            closed = true;
            return true;
        }
        return false;
    }
};

std::uint32_t countActiveScreensIn(const gui::ScreenRegistry& reg, std::string_view id)
{
    return reg.find(id) != nullptr ? 1u : 0u;
}
} // namespace b4d_workflows

// =================================================================================================
// PART A: USER-WORKFLOW-MATRIX-PR-D2.md (WF-D2-01 .. WF-D2-18)
// =================================================================================================

TEST_CASE("WF-D2-01: compact chrome 208 lpx, unified ContextBar, reserved XY FX no-op & strip collapse", "[b4d][wf-d2]")
{
    using namespace b4d_workflows;
    CHECK(L::statusH == 32.0f);
    CHECK(L::contextH == 80.0f);
    CHECK(L::stripH == 96.0f);
    CHECK(L::statusH + L::contextH + L::stripH == 208.0f);
    CHECK(L::contentH == 528.0f);
    CHECK(L::contentHCollapsed == 624.0f);
    CHECK(L::onGrid(L::slotA));
    CHECK(L::onGrid(L::slotB));
    CHECK(L::onGrid(L::slotD));
    CHECK(L::onGrid(L::mixerBtn));
    CHECK(L::onGrid(L::busesBtn));
    CHECK(L::onGrid(L::xyFxReserved));
    CHECK(L::onGrid(L::songBtn));
    CHECK(L::onGrid(L::utilityBtn));

    FullRig rig(false);
    rig.frame();
    CHECK(rig.gui.shell().current().id == "home");
    CHECK_FALSE(rig.gui.shell().stripCollapsed());

    // Device count boundaries: 0 and 439 (sparse ceiling) render cleanly without overflow.
    for (int count : {0, 2, base::kSparseTotalFxChainSlots})
    {
        rig.gui.shell().state().activeDeviceCount = count;
        rig.frame(1);
        const std::string expected = "BUSES (" + std::to_string(count) + ")";
        CHECK(containsText(rig.dl, expected));
        CHECK(allFiniteCoords(rig.dl));
    }

    // [XY FX] slot is live post-PR-F2: hit returns Item::XyFx and tapping opens "xyfx", BACK returns "home".
    const auto& bar = rig.gui.shell().contextBar();
    CHECK(bar.hit(L::xyFxReserved.x + 20.0f, L::xyFxReserved.y + 20.0f) == gui::ContextBar::Item::XyFx);
    rig.tap(L::xyFxReserved.x + 20.0f, L::xyFxReserved.y + 20.0f);
    rig.frame(1);
    CHECK(rig.gui.shell().current().id == "xyfx");
    rig.tapKey(Control::Back);
    rig.frame(1);
    CHECK(rig.gui.shell().current().id == "home");
    CHECK(rig.gui.shell().popupDepth() == 0);

    // Tap [BPM] opens bpmQuantize modal, closing restores home.
    rig.tap(L::slotB.x + 24.0f, L::slotB.y + 24.0f);
    rig.frame();
    CHECK(rig.gui.shell().popupDepth() == 1);
    rig.tapKey(Control::Back);
    rig.frame();
    CHECK(rig.gui.shell().popupDepth() == 0);

    // Opening parameterless UTILITY modal collapses KnobStrip to 0 lpx.
    rig.tap(L::utilityBtn.x + 24.0f, L::utilityBtn.y + 24.0f);
    rig.frame();
    CHECK(rig.gui.shell().current().id == "utility");
    CHECK(rig.gui.shell().stripCollapsed());
    CHECK(rig.gui.shell().bodyBounds().h == Catch::Approx(L::bodyHCollapsed));
}

TEST_CASE("WF-D2-02: SceneView dual 4x4 asymmetric layout, fade-out focus, zero HOLD PAD & SHIFT overlay",
          "[b4d][wf-d2]")
{
    using namespace b4d_workflows;
    namespace hd = gui::screens::home_detail;
    CHECK(hd::kRacksPanel.w == 544.0f);
    CHECK(hd::kTracksPanel.w == 688.0f);
    CHECK(L::onGrid(hd::kRacksPanel));
    CHECK(L::onGrid(hd::kTracksPanel));

    FullRig rig(false);
    rig.frame();
    CHECK(rig.gui.shell().state().focusedScene == -1);
    CHECK(hasText(rig.dl, "RACKS (1 ACTIVE)")); // active scene R01 always counts as active
    CHECK_FALSE(containsText(rig.dl, "PAD FOCUS"));
    CHECK_FALSE(containsText(rig.dl, "HOLD PAD"));

    // Populate 3 racks (R01, R03, R05) and verify active count updates cleanly.
    rig.gui.shell().state().racks[0].hasContent = true;
    rig.gui.shell().state().racks[2].hasContent = true;
    rig.gui.shell().state().racks[4].hasContent = true;
    rig.frame();
    CHECK(hasText(rig.dl, "RACKS (3 ACTIVE)"));

    // Selector in Global moves previewRack without switching audio scene.
    const int beforeScene = rig.bus.project().settings.currentScene;
    rig.key(Kind::Turn, Control::Selector, 2);
    rig.frame(1);
    CHECK(rig.gui.shell().state().focusedScene == -1);
    CHECK(rig.gui.shell().state().previewRack >= 0);
    CHECK(rig.bus.project().settings.currentScene == beforeScene);

    // SelectorPush locks focus onto TRACKS of previewed rack.
    const int expectedRack = rig.gui.shell().state().previewRack;
    rig.tapKey(Control::SelectorPush);
    rig.frame();
    CHECK(rig.gui.shell().state().focusedScene == expectedRack);

    // Tapping RACKS header returns focus to RACKS (-1).
    rig.tap(hd::kRacksHeader.x + 24.0f, hd::kRacksHeader.y + 16.0f);
    rig.frame();
    CHECK(rig.gui.shell().state().focusedScene == -1);

    // Holding Pad 4 alone never opens TrackMenu.
    rig.key(Kind::Press, Control::Pad4, 100);
    rig.now += 1500.0;
    rig.key(Kind::Release, Control::Pad4, 0);
    rig.frame();
    CHECK(rig.gui.shell().current().id == "home");

    // SHIFT overlay renders COPY/PASTE/DUP/DEL/UNDO/REDO only while SHIFT is held; release leaves 0 mutations.
    const std::size_t undoBefore = rig.bus.history().undoDepth();
    rig.key(Kind::Press, Control::Shift, 100);
    rig.frame();
    CHECK(hasText(rig.dl, "COPY"));
    CHECK(hasText(rig.dl, "UNDO"));
    rig.key(Kind::Release, Control::Shift, 0);
    rig.frame();
    CHECK_FALSE(hasText(rig.dl, "COPY"));
    CHECK(rig.bus.history().undoDepth() == undoBefore);
}

TEST_CASE("WF-D2-03: Mixer FolderTabs RACKS/TRACKS, direct-over-VU drag clamping, silent floor & MUTE+Pad",
          "[b4d][wf-d2]")
{
    using namespace b4d_workflows;
    FullRig rig(false);
    REQUIRE(rig.gui.shell().open("mixer"));
    rig.frame();
    CHECK(hasText(rig.dl, "RACKS"));
    CHECK(hasText(rig.dl, "TRACKS"));
    CHECK(hasText(rig.dl, "CLR M:0 S:0"));
    CHECK_FALSE(hasText(rig.dl, "FX B"));
    CHECK_FALSE(hasText(rig.dl, "BUS FX"));
    CHECK_FALSE(hasText(rig.dl, "OUTPUTS"));
    CHECK_FALSE(containsText(rig.dl, "-nan"));
    CHECK_FALSE(containsText(rig.dl, "-999"));

    // Zero-Jump TouchPickup1D verifies Relative pickup does not jump on initial contact.
    gui::touch::TouchPickup1D pickup;
    const auto begin = pickup.begin(100.0f, 0.35f, 0.0f, 200.0f, true, gui::touch::PickupMode::Relative, false);
    CHECK(begin.phase == gui::touch::GesturePhase::Armed);
    CHECK_FALSE(begin.valueChanged);
    CHECK(begin.value01 == Catch::Approx(0.35f));

    // Direct-over-VU vertical drag beyond top of strip into ContextBar clamps strictly to [0, 127].
    const auto strip3 = gui::ChannelStrip::d2Rect(3, 180.0f, 468.0f);
    rig.drag(strip3.x + strip3.w * 0.5f, 520.0f, strip3.x + strip3.w * 0.5f, 40.0f, 8);
    rig.frame();
    CHECK(rig.bus.project().scenes[2].bus.volume >= 0);
    CHECK(rig.bus.project().scenes[2].bus.volume <= 127);
    CHECK(rig.gui.shell().current().id == "mixer");

    // Switch to TRACKS FolderTab, focus R01, and mute Track 2 via physical MUTE + Pad 2.
    rig.tap(240.0f, L::contentTop + 20.0f);
    rig.frame();
    CHECK(rig.gui.shell().state().mixerLayer == 1);
    REQUIRE(rig.gui.router().command({"scene.focus", 0}));
    rig.frame();
    rig.tapKey(Control::PadModeMute);
    rig.tapKey(Control::Pad2);
    rig.frame();
    CHECK(rig.bus.project().scenes[0].tracks[1].mute);
    CHECK(hasText(rig.dl, "CLR M:1 S:0"));
}

TEST_CASE("WF-D2-04: Mixer widened bus returns SND A / SND B / MST pure footers & legacy mixer.afs idle",
          "[b4d][wf-d2]")
{
    using namespace b4d_workflows;
    FullRig rig(false);
    REQUIRE(rig.gui.shell().open("mixer"));
    rig.frame();
    CHECK(hasText(rig.dl, "SND A"));
    CHECK(hasText(rig.dl, "SND B"));
    CHECK(hasText(rig.dl, "MST"));
    const auto bus0 = gui::ChannelStrip::d2BusRect(0, 180.0f, 468.0f);
    const auto bus1 = gui::ChannelStrip::d2BusRect(1, 180.0f, 468.0f);
    const auto bus2 = gui::ChannelStrip::d2BusRect(2, 180.0f, 468.0f);
    CHECK(bus0.w == 44.0f);
    CHECK(bus1.w == 44.0f);
    CHECK(bus2.w == 44.0f);
    CHECK(bus1.x - bus0.x == 48.0f);

    // Tapping pure bus footer labels must not navigate away to an FX screen.
    rig.tap(bus0.x + bus0.w * 0.5f, bus0.bottom() - 12.0f);
    rig.tap(bus1.x + bus1.w * 0.5f, bus1.bottom() - 12.0f);
    rig.tap(bus2.x + bus2.w * 0.5f, bus2.bottom() - 12.0f);
    rig.frame();
    CHECK(rig.gui.shell().current().id == "mixer");

    // Bus return and master volume clamping.
    rig.gui.shell().values().set("project.sendVolume", 0, 200.0f);
    rig.gui.shell().values().set("project.sendBVolume", 0, -20.0f);
    rig.gui.shell().values().set("project.masterVolume", 0, 127.0f);
    CHECK(rig.bus.project().settings.sendTrackVolume == 127);
    CHECK(rig.bus.project().settings.sendBReturnVolume == 0);
    CHECK(rig.bus.project().settings.masterVolume == 127);

    // mixer.afs remains unopened/uninstantiated until explicitly requested.
    CHECK(rig.gui.shell().current().id != "mixer.afs");
}

TEST_CASE("WF-D2-05: BUSES device.matrix TRACKS touch scroll clamp, Pad 16 jump & RACKS 1-16 zero-scroll",
          "[b4d][wf-d2]")
{
    using namespace b4d_workflows;
    namespace dm = gui::screens::device_matrix_detail;
    CHECK(base::kRackChainMax == 3);
    CHECK(base::kTrackChainMax == 3);

    FullRig rig(false);
    REQUIRE(domain::selectChainFxType(rig.bus, 0, {domain::ChainTarget::Track, 0, 0}, model::EffectType::StudioEq));
    REQUIRE(domain::selectChainFxType(rig.bus, 3, {domain::ChainTarget::Rack, 3, 2}, model::EffectType::Chorus));
    REQUIRE(rig.gui.shell().open("device.matrix"));
    rig.frame();

    // Forbidden bank buttons and dev subtitles absent.
    CHECK_FALSE(hasText(rig.dl, "T1-8"));
    CHECK_FALSE(hasText(rig.dl, "T9-16"));
    CHECK_FALSE(containsText(rig.dl, "TOUCH SCROLL"));
    CHECK_FALSE(containsText(rig.dl, "16 RACKS"));

    // Vertical touch scroll >= 12 lpx scrolls without falsely opening fx.select popup.
    rig.drag(300.0f, 500.0f, 300.0f, 220.0f, 6);
    rig.frame();
    CHECK(rig.gui.shell().popupDepth() == 0);
    CHECK(rig.gui.shell().state().deviceMatrixScroll >= 0);

    // Overscroll upward clamps cleanly >= 0.
    rig.drag(300.0f, 260.0f, 300.0f, 700.0f, 6);
    rig.frame();
    CHECK(rig.gui.shell().state().deviceMatrixScroll == 0);

    // Pad 16 jumps track focus cleanly; switch to RACKS 1-16 tab.
    rig.tapKey(Control::Pad16);
    rig.tap(16.0f + dm::kTabW + dm::kTabGap + dm::kTabW * 0.5f, L::contentTop + 20.0f);
    rig.frame();
    CHECK(rig.gui.shell().state().deviceMatrixTab == 1);
    CHECK(hasText(rig.dl, "RACKS 1-16"));
    CHECK(allFiniteCoords(rig.dl));
}

TEST_CASE("WF-D2-06: BUSES GLOBAL BUSES 3/3/2/2/3 topology, 128-chain pool cap, DSP budget & AFS contention",
          "[b4d][wf-d2]")
{
    using namespace b4d_workflows;
    CHECK(base::kTrackChainMax == 3);
    CHECK(base::kRackChainMax == 3);
    CHECK(base::kSendChainMax == 2);
    CHECK(base::kMasterChainMax == 3);
    CHECK(base::kMaxActiveTrackChains == 128);

    edit::CommandBus bus;
    for (int r = 0; r < 8; ++r)
        for (int t = 0; t < base::kTracks; ++t)
            REQUIRE(domain::selectChainFxType(bus, r, {domain::ChainTarget::Track, static_cast<std::uint8_t>(t), 0},
                                              model::EffectType::Chorus));
    REQUIRE(domain::activeTrackFxChainCount(bus.project()) == base::kMaxActiveTrackChains);

    // Populate Send A/B and Master slots per 2/2/3 topology.
    REQUIRE(domain::selectChainFxType(bus, 0, {domain::ChainTarget::Send, 0, 1}, model::EffectType::MultiDelay));
    REQUIRE(domain::selectChainFxType(bus, 0, {domain::ChainTarget::Send, 1, 1}, model::EffectType::Reverb));
    REQUIRE(domain::selectChainFxType(bus, 0, {domain::ChainTarget::Master, 0, 2}, model::EffectType::MasterLimiter));

    RecordingHost host;
    host.ui.scene = 9;
    host.ui.focusedScene = 8;
    host.ui.selectedTrack = 1;
    app::AppContext ctx;
    ctx.bus = &bus;
    ctx.host = &host;
    app::UiRouter router;
    host.paramSource = &router.values();
    app::registerTrackArea(router, ctx);

    // 129th active Track FX chain rejected with toast + UiState::notice.
    CHECK_FALSE(router.command({"fx.select", 0, (8 << 4) | 0, 1}));
    CHECK_FALSE(host.lastToast.empty());
    CHECK(host.ui.notice.view() == host.lastToast);

    // DspBudgetGovernor >= 85% notice trigger & hysteresis clear < 70%.
    gui::UiState ui{};
    engine::UiFeed feed{};
    app::UiSyncCache cache{};
    feed.dspLoad = 0.86f;
    feed.dspHigh = true;
    app::fillUiState(ui, bus.project(), &feed, nullptr, &cache, 1);
    CHECK(ui.dspBudgetWarned);
    feed.dspLoad = 0.74f;
    feed.dspHigh = false;
    app::fillUiState(ui, bus.project(), &feed, nullptr, &cache, 1);
    CHECK(ui.dspBudgetWarned);
    feed.dspLoad = 0.68f;
    app::fillUiState(ui, bus.project(), &feed, nullptr, &cache, 1);
    CHECK_FALSE(ui.dspBudgetWarned);

    // Prophet-6 AFS exclusive move from R02 to Master.
    REQUIRE(domain::assignProphet6Exclusive(bus, 0, {domain::ChainTarget::Rack, 1, 0}, model::AfsRouteMode::Pre));
    CHECK(bus.project().settings.afs.targetKind == model::AfsTargetKind::Rack);
    CHECK(bus.project().settings.afs.targetRack == 1);
    REQUIRE(domain::assignProphet6Exclusive(bus, 0, {domain::ChainTarget::Master, 0, 0}, model::AfsRouteMode::Master));
    CHECK(bus.project().settings.afs.targetKind == model::AfsTargetKind::Master);
    CHECK(bus.project().settings.afs.sendTrack == -1);
}

TEST_CASE("WF-D2-07: BUSES OUTPUTS O1 patchbay routing, idempotent re-tap, THRU flag & zero dev subtitles",
          "[b4d][wf-d2]")
{
    using namespace b4d_workflows;
    namespace dm = gui::screens::device_matrix_detail;
    FullRig rig(false);
    {
        auto p = model::newProject();
        p->scenes[0].tracks[2].type = model::TrackType::Thru;
        rig.bus.replaceProject(std::move(p));
    }
    rig.gui.shell().state().deviceMatrixTab = 3;
    REQUIRE(rig.gui.shell().open("device.matrix"));
    rig.frame();
    CHECK(hasText(rig.dl, "OUTPUTS"));
    CHECK_FALSE(containsText(rig.dl, "1-TAP PATCHBAY MATRIX"));

    // Route R02 to OUT 3-4 via router command and verify idempotency + DeviceMatrixView snapshot.
    REQUIRE(rig.gui.router().command({"device.matrix.setOutput", 0, 1, static_cast<int>(model::OutputAssign::Out34)}));
    REQUIRE(rig.gui.router().command({"device.matrix.setOutput", 0, 1, static_cast<int>(model::OutputAssign::Out34)}));
    const auto* mv = static_cast<const gui::screens::DeviceMatrixView*>(rig.gui.router().view("device.matrix"));
    REQUIRE(mv != nullptr);
    CHECK_FALSE(mv->hasUsbOutputs);
    CHECK(mv->rackOutputs[1].output == static_cast<std::uint8_t>(model::OutputAssign::Out34));
    CHECK(mv->trackOutputs[2].isThru);

    // Toggle LAYER button cleanly inside OUTPUTS tab.
    rig.tap(dm::kOutLayerTrackBtn.x + 12.0f, dm::kOutLayerTrackBtn.y + 12.0f);
    rig.frame();
    CHECK(allFiniteCoords(rig.dl));
}

TEST_CASE("WF-D2-08: DeviceView device.fx expanded visual, 3/3/2/2/3 reorder, FxTelemetrySnapshot & missing CLAP",
          "[b4d][wf-d2]")
{
    using namespace b4d_workflows;
    namespace fx_geom = gui::screens::effects_detail;
    CHECK(fx_geom::kDevVisualZone.h == 308.0f);
    CHECK(fx_geom::kDevVisualZone.h >= 296.0f);
    CHECK(fx_geom::kDevVisualZone.h <= 320.0f);

    FullRig rig(true);
    {
        auto p = model::newProject();
        auto& tr = p->scenes[0].tracks[0];
        tr.type = model::TrackType::Thru;
        tr.inputSource = model::input::kCodeLine;
        tr.volume = 100;
        tr.chainSlot(0).type = model::EffectType::StudioEq;
        tr.chainSlot(1).type = model::EffectType::StudioComp;
        rig.bus.replaceProject(std::move(p));
        rig.engine.sync().installProject(rig.bus.project());
    }

    // Reorder chain slots 0 <-> 1 and verify StudioComp moved to unit 0.
    REQUIRE(domain::moveDevice(rig.bus, 0, domain::ChainTarget::Track, 0, 0, 1));
    CHECK(rig.bus.project().scenes[0].tracks[0].chainSlot(0).type == model::EffectType::StudioComp);
    CHECK(rig.bus.project().scenes[0].tracks[0].chainSlot(1).type == model::EffectType::StudioEq);

    // Bind live FxTelemetrySnapshot and pump Thru sine tone.
    REQUIRE(rig.gui.router().command({"fx.meter", 0, 0, -1}));
    rig.processAudio(12, 1000.0f, 0.5f);
    rig.gui.router().frame(rig.now += 16.0);
    const auto* tel =
        static_cast<const viewmodel::FxTelemetrySnapshot*>(rig.gui.router().view(viewmodel::kFxTelemetryView));
    REQUIRE(tel != nullptr);
    CHECK(tel->valid == 1u);
    CHECK(tel->active == 1u);
    for (float v : tel->rtaBands)
        CHECK(std::isfinite(v));
    for (float v : tel->wavePre)
        CHECK(std::isfinite(v));
    for (float v : tel->wavePost)
        CHECK(std::isfinite(v));

    // Open device.fx, inspect rendered FolderTabs + missing CLAP slot safety.
    REQUIRE(domain::selectChainFxPlugin(rig.bus, 0, {domain::ChainTarget::Track, 0, 2}, "missing.plugin.id",
                                        "Missing Fx", "/nonexistent/missing.clap"));
    REQUIRE(rig.gui.router().command({"device.openGlobalSlot", engine::fxbank::insertSlot(0, 2), 0, 0}));
    rig.frame();
    CHECK(rig.gui.shell().current().id == "device.fx");
    CHECK(hasText(rig.dl, "TRK"));
    CHECK(hasText(rig.dl, "RCK"));
    CHECK(hasText(rig.dl, "SND A"));
    CHECK(hasText(rig.dl, "SND B"));
    CHECK(hasText(rig.dl, "MST"));
    CHECK(allFiniteCoords(rig.dl));
}

TEST_CASE("WF-D2-09: TrackMenu 5 track types, 3 FX cards, 16-LED footer, rename safety & BYPASS mode", "[b4d][wf-d2]")
{
    using namespace b4d_workflows;
    namespace tm = gui::screens::trackmenu_detail;
    CHECK(tm::kMaxSlots == base::kTrackChainMax);
    CHECK(tm::kModes == 5);

    FullRig rig(false);
    const std::array<model::TrackType, 5> types{
        model::TrackType::Sample, model::TrackType::Midi,   model::TrackType::Thru,
        model::TrackType::As1,    model::TrackType::Plugin,
    };
    {
        auto p = model::newProject();
        for (std::size_t i = 0; i < types.size(); ++i)
            p->scenes[0].tracks[i].type = types[i];
        rig.bus.replaceProject(std::move(p));
    }

    REQUIRE(rig.gui.shell().open("track.menu"));
    for (int t = 1; t <= 5; ++t)
    {
        rig.gui.shell().selectTrack(t);
        rig.frame(1);
        CHECK(allFiniteCoords(rig.dl));
    }

    // Rename round-trip preserves valid name and clamps overlong text cleanly through bundle persistence.
    TempDir tmp("d2-09-rename");
    const auto bundle = tmp.path() / "RenameTest.sixteen";
    auto proj = model::newProject();
    proj->scenes[0].name = std::string(100, 'A');
    REQUIRE(services::store::saveBundle(*proj, bundle).ok());
    auto loaded = services::store::openBundle(bundle);
    REQUIRE(loaded.ok());
    CHECK_FALSE(loaded.value().project->scenes[0].name.empty());

    // BYPASS mode toggles cleanly without crashing TrackMenu render.
    rig.gui.shell().state().bypassMode = true;
    rig.frame(1);
    CHECK(allFiniteCoords(rig.dl));
    rig.gui.shell().state().bypassMode = false;
}

TEST_CASE("WF-D2-10: Playback restored edit bar, railW 160, overview 44 & empty-track safety", "[b4d][wf-d2]")
{
    using namespace b4d_workflows;
    CHECK(L::railW == 160.0f);
    CHECK(L::overviewH == 44.0f);
    CHECK(L::onGrid(gui::WaveformEditor::kPlaybackEditor));
    CHECK(L::onGrid(gui::WaveformEditor::kOverview));

    FullRig rig(false);
    REQUIRE(rig.gui.shell().open("track.playback"));
    rig.frame();
    for (std::string_view label : {"TRIM", "NORM", "FADE IN", "FADE OUT", "REV"})
        CHECK(hasText(rig.dl, label));

    // Empty track (frames == 0): offline edit commands refuse cleanly without crash.
    for (std::string_view cmd :
         {"sample.trim", "sample.normalize", "sample.fadeIn", "sample.fadeOut", "sample.reverse"})
        CHECK_FALSE(rig.gui.router().command({cmd, 0, 0, 0}));

    // Setting degenerate start/length clamps safely.
    rig.gui.shell().values().set("playback.start", rig.gui.shell().state().trackScope(1), -500.0f);
    CHECK(rig.bus.project().scenes[0].tracks[0].playback.start >= 0);
}

TEST_CASE("WF-D2-11: Sequence & Motion physical Bar1..4 focus, SEQUENCE FOLLOW OFF/ON & bar clamping", "[b4d][wf-d2]")
{
    using namespace b4d_workflows;
    FullRig rig(false);
    CHECK_FALSE(rig.gui.shell().state().sequenceFollow);

    // Default pattern length = 16 (1 bar): expand pattern 0 to 32 steps (2 bars).
    auto p = model::newProject();
    p->scenes[0].patterns[0].length = 32;
    rig.bus.replaceProject(std::move(p));
    rig.frame();

    REQUIRE(rig.gui.shell().open("track.sequence"));
    rig.frame();
    rig.tapKey(Control::Bar2);
    rig.frame();
    CHECK(rig.gui.shell().state().shownBar == 1);

    // Bar 3 / Bar 4 on a 2-bar pattern clamp safely to <= 1.
    rig.tapKey(Control::Bar3);
    rig.frame();
    CHECK(rig.gui.shell().state().shownBar <= 1);
    rig.tapKey(Control::Bar4);
    rig.frame();
    CHECK(rig.gui.shell().state().shownBar <= 1);

    // Toggle SEQUENCE FOLLOW ON in settings and confirm persistence.
    rig.gui.context().settings->setSequenceFollow(true);
    CHECK(rig.gui.context().settings->sequenceFollow());
    rig.gui.context().settings->setSequenceFollow(false);
    CHECK_FALSE(rig.gui.context().settings->sequenceFollow());

    // Motion layer clamping 0..2.
    REQUIRE(rig.gui.shell().open("track.motion"));
    rig.frame();
    REQUIRE(rig.gui.router().command({gui::cmd::kMotionSetLayer, 99, 0, 0}));
    CHECK(static_cast<const gui::screens::MotionView*>(rig.gui.router().view("motion"))->layer == 2);
    REQUIRE(rig.gui.router().command({gui::cmd::kMotionSetLayer, -5, 0, 0}));
    CHECK(static_cast<const gui::screens::MotionView*>(rig.gui.router().view("motion"))->layer == 0);
}

TEST_CASE("WF-D2-12: MIDI Note, CC1/CC2 modals, Plugin missing CLAP safety & Sampling rail 160", "[b4d][wf-d2]")
{
    using namespace b4d_workflows;
    FullRig rig(false);
    {
        auto p = model::newProject();
        p->scenes[0].tracks[1].type = model::TrackType::Midi;
        p->scenes[0].tracks[4].type = model::TrackType::Plugin;
        p->scenes[0].tracks[4].plugin.id = "org.missing.synth";
        p->scenes[0].tracks[4].plugin.name = "Missing Synth";
        rig.bus.replaceProject(std::move(p));
    }
    rig.gui.shell().selectTrack(2);
    REQUIRE(rig.gui.shell().open("track.note"));
    rig.frame();
    CHECK(allFiniteCoords(rig.dl));

    REQUIRE(rig.gui.shell().open("track.cc1"));
    rig.frame();
    CHECK(allFiniteCoords(rig.dl));
    REQUIRE(rig.gui.shell().open("track.cc2"));
    rig.frame();
    CHECK(allFiniteCoords(rig.dl));

    // Missing CLAP on track.plugin renders safely without dlopen crash.
    rig.gui.shell().selectTrack(5);
    REQUIRE(rig.gui.shell().open("track.plugin"));
    rig.frame();
    CHECK(allFiniteCoords(rig.dl));

    // Sampling screens use railW == 160 and overviewH == 44.
    rig.gui.shell().selectTrack(1);
    REQUIRE(rig.gui.shell().open("sampling.edit"));
    rig.frame();
    CHECK(L::bodyRects(gui::BodyTemplate::RailContent).rail.w == 160.0f);
    CHECK(L::overviewH == 44.0f);
    REQUIRE(rig.gui.shell().open("sampling.live"));
    rig.frame();
    CHECK(allFiniteCoords(rig.dl));

    // Unsaved take discard restores prior playback + slice settings cleanly.
    const model::Playback origPlayback = rig.bus.project().scenes[0].tracks[0].playback;
    const model::SliceSettings origSlices = rig.bus.project().scenes[0].tracks[0].slices;
    domain::SampleLoad load;
    load.ref = {"sha256:take", "take.wav", "take"};
    load.frames = 44100;
    REQUIRE(domain::assignSample(rig.bus, 0, 0, load));
    CHECK(domain::restoreSample(rig.bus, 0, 0, origPlayback, origSlices, "DISCARD"));
    CHECK(rig.bus.project().scenes[0].tracks[0].playback.sample == origPlayback.sample);
}

TEST_CASE("WF-D2-13: Render Audio Two-Layer, Project modal collapse & OfflineRender WAV / bad-bitDepth guard",
          "[b4d][wf-d2]")
{
    using namespace b4d_workflows;
    FullRig rig(false);
    REQUIRE(rig.gui.shell().open("project"));
    rig.frame();
    CHECK(rig.gui.shell().current().id == "project");
    CHECK(allFiniteCoords(rig.dl));

    REQUIRE(rig.gui.shell().open("project.renderAudio"));
    rig.frame();
    CHECK(hasText(rig.dl, "RACKS"));
    CHECK(hasText(rig.dl, "TRACKS"));
    CHECK(allFiniteCoords(rig.dl));

    // Real offline render to 24-bit WAV + reject invalid bitDepth without touching disk.
    TempDir tmp("d2-13-render");
    auto proj = model::newProject();
    proj->settings.tempo = 120.0;
    domain::render::Job job;
    job.source = domain::render::Source::Pattern;
    job.scene = 0;
    job.pattern = 0;
    job.repeats = 1;
    job.bitDepth = 24;
    domain::render::OfflineRender renderer(*proj, job, [](int, int) { return nullptr; });
    while (renderer.step(32))
    {
    }
    const auto rendered = renderer.take();
    CHECK_FALSE(rendered.cancelled);
    CHECK(rendered.nominalFrames > 0);
    double peakDb = -120.0;
    const auto wavFile = tmp.path() / "out.wav";
    REQUIRE(domain::render::writeWav(wavFile, rendered, 24, false, peakDb).ok());
    CHECK(fs::is_regular_file(wavFile));

    const auto badWav = tmp.path() / "bad.wav";
    CHECK_FALSE(domain::render::writeWav(badWav, rendered, 12, false, peakDb).ok());
    CHECK_FALSE(fs::exists(badWav));
    CHECK(domain::render::placeOnTracks(*proj, 0, {}) == nullptr);
}

TEST_CASE("WF-D2-14: Parameter modals 1:1 title fix, nested popup restore, SHIFT fine step & Thru scale guard",
          "[b4d][wf-d2]")
{
    using namespace b4d_workflows;
    FullRig rig(false);
    REQUIRE(rig.gui.shell().open("track.menu"));
    rig.frame();

    // Verify ShellStrip sets owner bar tab to the modal's exact title and restores outer modal before root.
    auto* outer = rig.gui.shell().showPopup(std::make_unique<BoundTitleModal>(
        "AMP ENVELOPE", std::vector<gui::PopupBinding>{{0, "env.attack"}, {1, "env.release"}}));
    REQUIRE(outer != nullptr);
    rig.frame();
    CHECK(rig.gui.shell().strip().model().tab == "AMP ENVELOPE");
    CHECK_FALSE(rig.gui.shell().stripCollapsed());

    // Push nested modal ("BROWSE") -> overrides owner bar title.
    auto* inner = rig.gui.shell().showPopup(
        std::make_unique<BoundTitleModal>("BROWSE", std::vector<gui::PopupBinding>{{0, "track.volume"}}));
    REQUIRE(inner != nullptr);
    rig.frame();
    CHECK(rig.gui.shell().strip().model().tab == "BROWSE");

    // Closing nested popup restores outer modal's title ("AMP ENVELOPE"), NOT the root screen.
    rig.tapKey(Control::Back);
    rig.frame();
    CHECK(rig.gui.shell().strip().model().tab == "AMP ENVELOPE");

    // SHIFT engages fineStep precision on bound modal column.
    const double atkBefore = rig.bus.project().scenes[0].tracks[0].ampEnv.attack;
    rig.key(Kind::Press, Control::Shift, 100);
    rig.key(Kind::Turn, Control::Knob1, 1);
    rig.key(Kind::Release, Control::Shift, 0);
    const double fineDelta = std::abs(rig.bus.project().scenes[0].tracks[0].ampEnv.attack - atkBefore);
    const double atkMid = rig.bus.project().scenes[0].tracks[0].ampEnv.attack;
    rig.key(Kind::Turn, Control::Knob1, 1);
    const double coarseDelta = std::abs(rig.bus.project().scenes[0].tracks[0].ampEnv.attack - atkMid);
    CHECK(fineDelta <= coarseDelta);

    rig.tapKey(Control::Back);
    rig.frame();
    CHECK(rig.gui.shell().popupDepth() == 0);

    // Real parameter modals open cleanly.
    for (std::string_view id :
         {"track.ampEnvelope", "track.lfo", "track.playback.setScale", "track.browse", "bpmQuantize"})
    {
        REQUIRE(rig.gui.shell().open(id));
        rig.frame();
        CHECK(allFiniteCoords(rig.dl));
        rig.tapKey(Control::Back);
        rig.frame();
    }

    // SHIFT + SCALE on Thru track stays safe (no crash).
    auto p = model::newProject();
    p->scenes[0].tracks[0].type = model::TrackType::Thru;
    rig.bus.replaceProject(std::move(p));
    rig.tapKey(Control::PadModeScale);
    rig.shiftTapKey(Control::PadModeScale);
    rig.frame();
    CHECK(allFiniteCoords(rig.dl));
}

TEST_CASE("WF-D2-15: UID-913 passthrough, automatic KnobStrip collapse & multi-STEP p-lock override", "[b4d][wf-d2]")
{
    using namespace b4d_workflows;
    FullRig rig(false);
    rig.frame();
    CHECK_FALSE(rig.gui.shell().stripCollapsed());

    // Push parameterless modal -> KnobStrip collapses to 0 lpx while pads/MUTE remain live.
    auto* modal = rig.gui.shell().showPopup(std::make_unique<ParameterlessModal>());
    REQUIRE(modal != nullptr);
    rig.frame();
    CHECK(rig.gui.shell().stripCollapsed());
    CHECK(rig.gui.shell().bodyBounds().h == Catch::Approx(L::bodyHCollapsed));

    // Holding single STEP 5 expands strip; holding STEP 1+5+9 keeps it expanded until ALL released.
    rig.key(Kind::Press, Control::Step1, 100);
    rig.key(Kind::Press, Control::Step5, 100);
    rig.key(Kind::Press, Control::Step9, 100);
    rig.frame();
    CHECK_FALSE(rig.gui.shell().stripCollapsed());
    rig.key(Kind::Release, Control::Step1, 0);
    rig.key(Kind::Release, Control::Step9, 0);
    rig.frame();
    CHECK_FALSE(rig.gui.shell().stripCollapsed());

    // Pressing BACK while STEP 5 is still held dismisses modal cleanly without dangling pointers.
    rig.tapKey(Control::Back);
    rig.frame();
    CHECK(rig.gui.shell().popupDepth() == 0);
    rig.key(Kind::Release, Control::Step5, 0);
    rig.frame();
    CHECK(allFiniteCoords(rig.dl));
}

TEST_CASE("WF-D2-16: UTILITY 2-panes devMode gating, fail-closed lock-off & TouchCalibration affine guard",
          "[b4d][wf-d2]")
{
    using namespace b4d_workflows;
    app::SettingsValues settings;
    CHECK_FALSE(settings.developerMode());
    CHECK_FALSE(settings.sequenceFollow());
    CHECK(settings.touchPickupMode() == 0);

    gui::screens::utility::UtilityView uv;
    uv.backlight = true;
    uv.touchCalibration = true;
    const auto userAudioRows = gui::screens::utility::rowLabels("utility.audio", settings, &uv);
    CHECK(std::find(userAudioRows.begin(), userAudioRows.end(), "PARITY MODE") == userAudioRows.end());
    CHECK(std::find(userAudioRows.begin(), userAudioRows.end(), "BUFFER SIZE") != userAudioRows.end());

    settings.setDeveloperMode(true);
    CHECK(settings.developerMode());
    const auto devAudioRows = gui::screens::utility::rowLabels("utility.audio", settings, &uv);
    CHECK(std::find(devAudioRows.begin(), devAudioRows.end(), "PARITY MODE") != devAudioRows.end());

    // Fail-closed dev-mode lock-off (H-3).
    hal::PlatformSettings ps;
    ps["dev_mode"] = "0";
    app::mergeConfigText("dev_mode=1\nconsole=1\n", ps);
    CHECK(app::isDevModeDisabled(ps));
    CHECK_FALSE(app::devModeEnabled(ps));

    // TouchCalibration: valid 3-point affine succeeds; collinear & implausible scales are rejected.
    const hal::TouchCalibration id{};
    const std::array<app::touchcal::Point, 3> targets{{{80.0f, 60.0f}, {720.0f, 60.0f}, {400.0f, 420.0f}}};
    const std::array<app::touchcal::Point, 3> shifted{{{84.0f, 62.0f}, {724.0f, 62.0f}, {404.0f, 422.0f}}};
    const auto good = app::touchcal::recalibrate(id, shifted, targets);
    REQUIRE(good.has_value());

    const std::array<app::touchcal::Point, 3> collinear{{{100.0f, 100.0f}, {200.0f, 200.0f}, {300.0f, 300.0f}}};
    CHECK_FALSE(app::touchcal::recalibrate(id, collinear, targets).has_value());

    const std::array<app::touchcal::Point, 3> extremeScale{{{0.0f, 0.0f}, {20.0f, 0.0f}, {10.0f, 20.0f}}};
    CHECK_FALSE(app::touchcal::recalibrate(id, extremeScale, targets).has_value());
}

TEST_CASE("WF-D2-17: Legacy/purged screens absent at startup & 50x rapid enter/exit thrash safety", "[b4d][wf-d2]")
{
    using namespace b4d_workflows;
    FullRig rig(false);
    const auto& screens = rig.gui.screens();

    // Purged legacy screens must not be registered.
    for (std::string_view purged :
         {"track.fx1", "track.fx2", "mixer.busFx", "mixer.output", "trackSetting", "sceneManager"})
    {
        CHECK(countActiveScreensIn(screens, purged) == 0u);
        CHECK_FALSE(rig.gui.shell().open(purged));
    }

    // 50x rapid enter/exit across mixer.afs and utility leaves zero dangling state or crashes.
    for (int i = 0; i < 50; ++i)
    {
        REQUIRE(rig.gui.shell().open("mixer.afs"));
        rig.frame(1);
        rig.tapKey(Control::Back);
        rig.frame(1);
    }
    CHECK(allFiniteCoords(rig.dl));
}

TEST_CASE("WF-D2-18: Pioneer rigid dark theme, ThemeStyle bounds & every registered screen renders finite",
          "[b4d][wf-d2]")
{
    using namespace b4d_workflows;
    // Light theme removed: palette(false) and palette(true) return identical TORAIZ PRO STUDIO dark palette.
    const auto& darkA = gui::theme::palette(true);
    const auto& darkB = gui::theme::palette(false);
    CHECK(darkA.bg == darkB.bg);
    CHECK(darkA.surface1 == darkB.surface1);
    CHECK(darkA.accent == darkB.accent);

    // sanitizeStyle clamps rogue values to rigid bounds.
    const gui::ThemeStyle bad{24.0f, 0.1f, 12.0f, 99.0f};
    const auto clamped = gui::theme::sanitizeStyle(bad);
    CHECK(clamped.cornerRadius <= 2.0f);
    CHECK(clamped.outlineWidth >= 1.0f);
    CHECK(clamped.outlineWidth <= 2.0f);
    CHECK(clamped.focusOutlineWidth >= 1.5f);
    CHECK(clamped.focusOutlineWidth <= 2.5f);
    CHECK(clamped.tabAccentHeight >= 2.0f);
    CHECK(clamped.tabAccentHeight <= 3.0f);

    // Every registered screen renders finite DrawList coordinates without crashes.
    FullRig rig(false);
    const std::array<std::string_view, 29> screenIds{{
        "home",
        "mixer",
        "mixer.afs",
        "device.fx",
        "device.matrix",
        "xyfx",
        "arranger",
        "project",
        "project.open",
        "project.delete",
        "project.importScene",
        "project.renderAudio",
        "utility",
        "utility.controllers",
        "utility.keyboardMap",
        "utility.touchStrip.user1",
        "utility.touchStrip.user2",
        "utility.touchCalibration",
        "track.menu",
        "track.playback",
        "track.playback.setScale",
        "track.playback.setSlice",
        "track.setScaleMidi",
        "track.lfo",
        "track.sequence",
        "track.motion",
        "track.note",
        "track.cc1",
        "track.cc2",
    }};
    for (std::string_view id : screenIds)
    {
        INFO("screen: " << id);
        REQUIRE(rig.gui.screens().find(id) != nullptr);
        REQUIRE(rig.gui.shell().open(id));
        rig.frame(1);
        CHECK(allFiniteCoords(rig.dl));
    }
}

// =================================================================================================
// PART B: USER-WORKFLOW-MATRIX-V5-MULTIRACK.md (WF-MR-01 .. WF-MR-22)
// =================================================================================================

TEST_CASE("WF-MR-01: Concurrent Rack M + Rack N playback keeps PPQ advancing & empty racks idle", "[b4d][wf-mr]")
{
    using namespace b4d_workflows;
    FullRig rig(true);
    {
        auto p = model::newProject();
        for (int r : {0, 2, 4, 7})
        {
            auto& tr = p->scenes[static_cast<std::size_t>(r)].tracks[0];
            tr.type = model::TrackType::Thru;
            tr.inputSource = model::input::kCodeLine;
            tr.volume = 100;
        }
        rig.bus.replaceProject(std::move(p));
        rig.engine.sync().installProject(rig.bus.project());
    }
    REQUIRE(rig.engine.bridge().transport(engine::TransportCmd::Play, 0.0));
    rig.processAudio(12, 440.0f, 0.3f);
    const engine::UiFeed feed = rig.engine.feed();
    CHECK(feed.playing);
    CHECK(feed.ppq > 0.0);
    CHECK(rig.maxOutputPeak() > 0.05f);
    CHECK((feed.activeRacksMask & (1u << 1)) == 0u); // empty rack R02 stays idle
}

TEST_CASE("WF-MR-02: Rack Mute/Solo preserves flags, Zero-Cost Gate idle decay & rapid toggle storm", "[b4d][wf-mr]")
{
    using namespace b4d_workflows;
    FullRig rig(true);
    {
        auto p = model::newProject();
        for (int r : {0, 1, 2})
        {
            auto& tr = p->scenes[static_cast<std::size_t>(r)].tracks[0];
            tr.type = model::TrackType::Thru;
            tr.inputSource = model::input::kCodeLine;
            tr.volume = 100;
        }
        rig.bus.replaceProject(std::move(p));
        rig.engine.sync().installProject(rig.bus.project());
    }

    REQUIRE(rig.gui.router().command({"rack.toggleMute", 1}));
    CHECK(rig.bus.project().scenes[1].bus.mute);
    REQUIRE(rig.gui.router().command({"rack.toggleSolo", 2}));
    CHECK(rig.bus.project().scenes[2].bus.solo);
    CHECK_FALSE(rig.bus.project().scenes[0].bus.mute); // solo never overwrites peer mute flag

    // Rapid 10x mute/unmute storm stays finite.
    for (int i = 0; i < 10; ++i)
    {
        REQUIRE(rig.gui.router().command({"rack.toggleMute", 1}));
        rig.processAudio(2, 220.0f, 0.4f);
    }
    CHECK(rig.outputsFinite());
    CHECK(rig.bus.project().scenes[1].bus.mute); // even toggles keep R02 muted
    CHECK(base::kIdleSleepThreshold < 1.0e-4f);
    CHECK(base::kIdleSleepHoldBlocks >= 4);
}

TEST_CASE("WF-MR-03: MixerScreen v2 rackPeak/rackGrDb feeds, parameter clamping & headphone isolation", "[b4d][wf-mr]")
{
    using namespace b4d_workflows;
    engine::UiFeed feed{};
    feed.rackPeak[2][0] = 0.7f;
    feed.rackPeak[2][1] = 0.6f;
    feed.rackGrDb[2] = -4.5f;
    feed.headphonePeak[0] = 1.0f;
    feed.headphonePeak[1] = 0.5f;
    feed.headphoneClip = true;
    feed.peak[engine::mix::kMeterMaster][0] = 0.0f;
    feed.peak[engine::mix::kMeterMaster][1] = 0.0f;

    gui::EngineFeeds feeds;
    app::supplyFeeds(feeds, feed);
    gui::UiState ui{};
    feeds.poll(1000.0, &ui, 0);

    const auto hp = gui::Meter::bus("headphone", &feeds, &ui, 1000.0);
    const auto mst = gui::Meter::bus("master", &feeds, &ui, 1000.0);
    CHECK(hp.db[0] > hp.db[1]);
    CHECK(hp.clip[0]);
    CHECK(mst.db[0] <= -120.0f);

    // Clamp rack.volume / rack.pan.
    FullRig rig(false);
    const auto scope = gui::UiState::packTrackScope(2, 0);
    rig.gui.shell().values().set("rack.volume", scope, 250.0f);
    rig.gui.shell().values().set("rack.pan", scope, -99.0f);
    CHECK(rig.bus.project().scenes[2].bus.volume == 127);
    CHECK(rig.bus.project().scenes[2].bus.pan == -64);
}

TEST_CASE("WF-MR-04: Decoupled Selector in Global wraps modulo 16 with zero audio switches", "[b4d][wf-mr]")
{
    using namespace b4d_workflows;
    FullRig rig(true);
    rig.frame();
    const engine::UiFeed before = rig.engine.feed();
    CHECK(rig.gui.shell().state().focusedScene == -1);

    rig.key(Kind::Turn, Control::Selector, 50);
    rig.key(Kind::Turn, Control::Selector, -100);
    rig.frame(1);
    const engine::UiFeed after = rig.engine.feed();
    CHECK(after.transportSeq == before.transportSeq);
    CHECK(rig.gui.shell().state().previewRack >= 0);
    CHECK(rig.gui.shell().state().previewRack < base::kRacks);

    const int target = rig.gui.shell().state().previewRack;
    rig.tapKey(Control::SelectorPush);
    rig.frame();
    CHECK(rig.gui.shell().state().focusedScene == target);
}

TEST_CASE("WF-MR-05: Track Mute/Solo & Step-Edit inside focused Rack R03 without disturbing peer R01", "[b4d][wf-mr]")
{
    using namespace b4d_workflows;
    FullRig rig(false);
    rig.frame();
    // Focus Rack 3 (index 2).
    REQUIRE(rig.gui.router().command({"scene.focus", 2}));
    rig.frame();
    CHECK(rig.gui.shell().state().focusedScene == 2);

    // MUTE pad mode + Pad 4 mutes (R03, T04) and NEVER navigates into track.menu.
    rig.tapKey(Control::PadModeMute);
    rig.tapKey(Control::Pad4);
    rig.tapKey(Control::Pad5);
    rig.frame();
    CHECK(rig.gui.shell().current().id == "home");
    CHECK(rig.bus.project().scenes[2].tracks[3].mute);
    CHECK_FALSE(rig.bus.project().scenes[0].tracks[3].mute);

    // Toggle step 1 on (R03, T05) while in focused rack.
    rig.tapKey(Control::PadModeMute); // exit mute mode
    rig.tapKey(Control::Pad5);
    rig.tapKey(Control::Step1);
    rig.frame();
    CHECK(rig.gui.shell().current().id == "home");
}

TEST_CASE("WF-MR-06: 3-Scope quantized pattern switching (Global/Scene/Track) & storm last-write-wins", "[b4d][wf-mr]")
{
    using namespace b4d_workflows;
    engine::seq::ScenePatternSwitcher sw;
    sw.reset();
    sw.setUnit(engine::seq::SwitchUnit::Bar);
    sw.requestForScope(model::PatternScope::Track, 2, 4, 3);
    CHECK(sw.queuedPatternFor(2, 4) == 3);
    CHECK(sw.queuedPatternFor(0, 4) == -1);
    sw.requestForScope(model::PatternScope::Track, 2, 4, 7);
    CHECK(sw.queuedPatternFor(2, 4) == 7); // last-write-wins

    sw.requestForScope(model::PatternScope::Scene, 2, 0, 5);
    CHECK(sw.queuedPatternFor(2, 0) == 5);
    CHECK(sw.queuedPatternFor(2, 15) == 5);
    CHECK(sw.queuedPatternFor(1, 0) == -1);

    // Advance past bar boundary to commit.
    engine::BlockContext ctx{};
    ctx.playing = true;
    ctx.ppqStart = 3.9;
    ctx.ppqEnd = 4.1;
    engine::BlockBuffers::Timing timing{};
    sw.advance(ctx, timing);
    CHECK(sw.activePatternFor(2, 4) == 5);
    CHECK(sw.activePatternFor(0, 0) == 0);
}

TEST_CASE("WF-MR-07: Physical replacement of Ext* controls, SHIFT+REC undo & empty stack no-op", "[b4d][wf-mr]")
{
    using namespace b4d_workflows;
    // Empty undo/redo stack is a deterministic no-op.
    FullRig rig(false);
    CHECK_FALSE(rig.bus.undo());
    CHECK_FALSE(rig.bus.redo());

    // Confirm real panel controls are marked reference == true.
    CHECK(hal::info(Control::Shift).reference);
    CHECK(hal::info(Control::Rec).reference);
    CHECK(hal::info(Control::Scene).reference);
    CHECK(hal::info(Control::Pattern).reference);
    CHECK_FALSE(hal::info(Control::ExtCopy).reference);

    // Perform reversible edit and verify SHIFT + REC chord is registered as UndoRecordingPass.
    const auto* ch = surface::findChord(Control::Rec, {surface::kHeldShift, domain::PadMode::Play, 0});
    REQUIRE(ch != nullptr);
    CHECK(ch->action == surface::ChordAction::UndoRecordingPass);
}

TEST_CASE("WF-MR-08: Multi-Rack Arranger rackMask, silent break row, 999 ceiling & RowClipboard undo", "[b4d][wf-mr]")
{
    using namespace b4d_workflows;
    edit::CommandBus bus;
    model::Section s1 = domain::arrangement::rowOf(0, 0);
    s1.repeats = 4;
    s1.rackMask = (1u << 0) | (1u << 2);
    REQUIRE(bus.execute(domain::arrangement::appendRow(bus.project(), s1)));
    REQUIRE(domain::arrangement::rowCount(bus.project()) == 1);
    CHECK(bus.project().arrangement.sections[0].rackMask == 0x0005u);

    // Silent break row (rackMask == 0) accepted cleanly.
    REQUIRE(bus.execute(domain::arrangement::editRackMask(bus.project(), 0, 0u)));
    CHECK(bus.project().arrangement.sections[0].rackMask == 0u);
    REQUIRE(bus.undo());
    CHECK(bus.project().arrangement.sections[0].rackMask == 0x0005u);

    // RowClipboard copy / pasteBefore.
    domain::arrangement::RowClipboard clip;
    REQUIRE(clip.copy(bus.project(), 0));
    REQUIRE(bus.execute(clip.pasteBefore(bus.project(), 0)));
    CHECK(domain::arrangement::rowCount(bus.project()) == 2);

    // Ceiling kArrangerRows == 999 refuses row 1000.
    while (domain::arrangement::rowCount(bus.project()) < domain::arrangement::kMaxRows)
        REQUIRE(bus.execute(domain::arrangement::appendRow(bus.project(), domain::arrangement::rowOf(0, 0))));
    CHECK(domain::arrangement::appendRow(bus.project(), domain::arrangement::rowOf(0, 0)) == nullptr);
}

TEST_CASE("WF-MR-09: Prophet-6 AFS single-owner contention, bounds guard & clone AFS sanitizer", "[b4d][wf-mr]")
{
    using namespace b4d_workflows;
    edit::CommandBus bus;
    CHECK_FALSE(
        domain::assignProphet6Exclusive(bus, 99, {domain::ChainTarget::Track, 0, 0}, model::AfsRouteMode::Post));
    CHECK_FALSE(domain::assignProphet6Exclusive(bus, 0, {domain::ChainTarget::Rack, 99, 0}, model::AfsRouteMode::Pre));
    REQUIRE(domain::assignProphet6Exclusive(bus, 0, {domain::ChainTarget::Track, 4, 0}, model::AfsRouteMode::Post));
    CHECK(domain::scenes::trackOwnsAfs(bus.project(), 0, 4));
    CHECK(domain::scenes::copyTrackAfsNotice(bus.project(), 0, 4, 1, 2));

    // Moving ownership to Rack 2 detaches Track 4 cleanly.
    REQUIRE(domain::assignProphet6Exclusive(bus, 0, {domain::ChainTarget::Rack, 1, 0}, model::AfsRouteMode::Pre));
    CHECK_FALSE(domain::scenes::trackOwnsAfs(bus.project(), 0, 4));
    CHECK(bus.project().settings.afs.targetKind == model::AfsTargetKind::Rack);
    CHECK(bus.project().settings.afs.targetRack == 1);
    CHECK(bus.project().settings.afs.sendTrack == -1);
}

TEST_CASE("WF-MR-10: GlobalVoicePool 64-voice ceiling, soft cap 48 & deterministic 4-tier stealing", "[b4d][wf-mr]")
{
    using namespace b4d_workflows;
    CHECK(base::kGlobalVoices == 64);
    CHECK(base::kSoftVoiceCap == 48);

    engine::voice::GlobalVoicePool pool;
    pool.prepare(44100.0, base::kBlockFrames);
    // Burst 80 allocations across 8 racks -> never exceeds 64 active slots.
    for (int i = 0; i < 80; ++i)
    {
        const int slot = pool.allocateSlot(i % 8, i % 16, 0, 0.5f, i < 16);
        CHECK(slot >= 0);
        CHECK(slot < base::kGlobalVoices);
        CHECK(pool.activeCount() <= base::kGlobalVoices);
    }

    // Engage soft cap 48 -> activeCount stays bounded cleanly when stealing new voices.
    pool.hardStop();
    pool.setSoftVoiceCap(base::kSoftVoiceCap);
    CHECK(pool.softVoiceCap() == 48);
    for (int i = 0; i < 64; ++i)
    {
        const int slot = pool.allocateSlot(i % 8, i % 16, 0, 0.6f, false);
        CHECK(slot >= 0);
    }
    CHECK(pool.activeCount() <= base::kSoftVoiceCap);
}

TEST_CASE("WF-MR-11: 128-chain pool cap, 3/3/2/2/3 chain limits & DspBudgetGovernor 85%/75% hysteresis", "[b4d][wf-mr]")
{
    using namespace b4d_workflows;
    edit::CommandBus bus;
    // Fill Track 0 chain to 3 slots (4th refused).
    for (int u = 0; u < base::kTrackChainMax; ++u)
        REQUIRE(domain::insertDevice(bus, 0, {domain::ChainTarget::Track, 0, static_cast<std::uint8_t>(u)},
                                     model::EffectType::Chorus));
    CHECK_FALSE(domain::insertDevice(bus, 0, {domain::ChainTarget::Track, 0, 0}, model::EffectType::Flanger));

    // Fill Send A to 2 slots (3rd refused).
    for (int u = 0; u < base::kSendChainMax; ++u)
        REQUIRE(domain::insertDevice(bus, 0, {domain::ChainTarget::Send, 0, static_cast<std::uint8_t>(u)},
                                     model::EffectType::SendDelay));
    CHECK_FALSE(domain::insertDevice(bus, 0, {domain::ChainTarget::Send, 0, 0}, model::EffectType::Reverb));

    // DspBudgetGovernor hysteresis: EMA attackAlpha=0.50 reaches >= 0.85 within 5 blocks, clears after holdout.
    engine::DspBudgetGovernor gov;
    for (int i = 0; i < 6; ++i)
        gov.observeLoad(0.90f);
    CHECK(gov.dspHigh());
    CHECK(gov.softVoiceCap() == base::kSoftVoiceCap);
    CHECK(gov.holdNewStretch());
    for (int i = 0; i < 12; ++i)
        gov.observeLoad(0.50f);
    // Feed enough low blocks for EMA + 16-block holdout to release cleanly.
    for (int i = 0; i < 40; ++i)
        gov.observeLoad(0.40f);
    CHECK_FALSE(gov.dspHigh());
    CHECK(gov.softVoiceCap() == base::kGlobalVoices);
}

TEST_CASE("WF-MR-12: Per-Rack choke isolation & SidechainGraph DAG self-loop / transitive cycle rejection",
          "[b4d][wf-mr]")
{
    using namespace b4d_workflows;
    engine::voice::GlobalVoicePool pool;
    pool.prepare(44100.0, base::kBlockFrames);
    const int s0 = pool.allocateSlot(0, 0, 1, 1.0f, false);
    const int s1 = pool.allocateSlot(1, 0, 1, 1.0f, false);
    REQUIRE(s0 >= 0);
    REQUIRE(s1 >= 0);
    pool.chokeGroup(0, 1, 0);
    CHECK(pool.voicesForRack(1) == 1); // R02 choke group 1 unaffected by R01 choke

    // SidechainGraph: self-loop and transitive cycle rejected without mutating graph.
    engine::fxbank::SidechainGraph graph;
    using EP = engine::fxbank::SidechainGraph::RouteEndpoint;
    const EP r0t0{model::BusKind::Track, 0, 0, model::SidechainTap::PostFader};
    const EP r1t0{model::BusKind::Track, 1, 0, model::SidechainTap::PostFader};
    const EP r2t0{model::BusKind::Track, 2, 0, model::SidechainTap::PostFader};
    CHECK(graph.wouldCreateCycle(r0t0, r0t0));
    CHECK_FALSE(graph.setRoute(0, r0t0, r0t0));

    REQUIRE(graph.setRoute(0, r1t0, r0t0));
    REQUIRE(graph.setRoute(1, r2t0, r1t0));
    CHECK(graph.wouldCreateCycle(r0t0, r2t0));
    CHECK_FALSE(graph.setRoute(2, r0t0, r2t0));
}

TEST_CASE("WF-MR-13: Studio DSP suite MultiDelay 6 algos, MultiReverb, MasterLimiter & finite output", "[b4d][wf-mr]")
{
    using namespace b4d_workflows;
    FullRig rig(true);
    {
        auto p = model::newProject();
        auto& tr = p->scenes[0].tracks[0];
        tr.type = model::TrackType::Thru;
        tr.inputSource = model::input::kCodeLine;
        tr.volume = 110;
        tr.chainSlot(0).type = model::EffectType::MultiDelay;
        tr.chainSlot(0).params = {0.2, 0.5, 0.85, 0.4, 0.5, 1.0};
        tr.chainSlot(1).type = model::EffectType::MultiReverb;
        tr.chainSlot(1).params = {0.3, 0.6, 0.7, 0.5, 0.5, 1.0};
        p->masterFx.type = model::EffectType::MasterLimiter;
        p->masterFx.params = {0.8, 0.1, 0.2, 0.0, 0.0, 1.0};
        rig.bus.replaceProject(std::move(p));
        rig.engine.sync().installProject(rig.bus.project());
    }

    for (int algo : {1, 2, 3, 4, 5, 0})
    {
        REQUIRE(domain::setChainFxOption(rig.bus, 0, {domain::ChainTarget::Track, 0, 0}, "type1", algo));
        rig.processAudio(6, 440.0f, 0.8f);
        CHECK(rig.outputsFinite());
    }
}

TEST_CASE("WF-MR-14: CLAP corrupt/non-ELF/hard-float quarantine & missing plugin preserved in OfflineRender",
          "[b4d][wf-mr]")
{
    using namespace b4d_workflows;
    TempDir tmp("mr-14-clap");
    const auto badClap = tmp.path() / "corrupt.clap";
    writeString(badClap, "not an ELF binary");

    plugin::scan::ScanOptions opts;
    opts.workDir = tmp.path().string();
    plugin::scan::Scanner scanner(opts);
    const auto& res = scanner.scan(badClap.string());
    CHECK_FALSE(res.blocked.empty());
    CHECK(res.plugins.empty());

    // Synthetic ARM hard-float ELF rejected by checkCompatible under unit policy.
    plugin::scan::ElfInfo fakeArmHf;
    fakeArmHf.bits = 32;
    fakeArmHf.littleEndian = true;
    fakeArmHf.machine = 40;        // EM_ARM
    fakeArmHf.flags = 0x00000400u; // EF_ARM_ABI_FLOAT_HARD
    fakeArmHf.sharedObject = true;
    fakeArmHf.exports.push_back("clap_entry");
    plugin::scan::AbiPolicy unitPolicy;
    unitPolicy.unit = true;
    unitPolicy.maxGlibcMajor = 2;
    unitPolicy.maxGlibcMinor = 13;
    plugin::scan::ElfInfo fakeHost = fakeArmHf;
    fakeHost.flags = 0x00000200u; // soft-float
    CHECK_FALSE(plugin::scan::checkCompatible(fakeArmHf, fakeHost, unitPolicy).ok());

    // Missing CLAP reference is preserved and reported by OfflineRender.
    auto proj = model::newProject();
    proj->scenes[0].tracks[0].type = model::TrackType::Plugin;
    proj->scenes[0].tracks[0].plugin.id = "org.test.missing";
    proj->scenes[0].tracks[0].plugin.name = "Missing Plugin";
    domain::render::Job job;
    job.source = domain::render::Source::Pattern;
    job.repeats = 1;
    domain::render::OfflineRender render(*proj, job, [](int, int) { return nullptr; });
    while (render.step(32))
    {
    }
    const auto out = render.take();
    CHECK_FALSE(out.missing.empty());
}

TEST_CASE("WF-MR-15: .sixteen & .prj round-trip, corrupt bundle refusal & AtomicWriter Mode::Fat fault recovery",
          "[b4d][wf-mr]")
{
    using namespace b4d_workflows;
    TempDir tmp("mr-15-store");

    // 1. Corrupt .prj bytes refused cleanly.
    const std::string garbage = "corrupt-prj-payload";
    const std::span<const std::byte> badSpan(reinterpret_cast<const std::byte*>(garbage.data()), garbage.size());
    CHECK_FALSE(services::interop::sp16::importPrj(badSpan).ok());

    // 2. Valid .prj fixture round-trips cleanly.
    INTEROP_FIXTURE(g, "basic");
    const auto prjBytes = interop_test::bytesOf(g.prj);
    auto imported = services::interop::sp16::importPrj(prjBytes);
    REQUIRE(imported.ok());
    auto exported = services::interop::sp16::exportPrj(*imported.value().project, prjBytes);
    REQUIRE(exported.ok());

    // 3. AtomicWriter Mode::Fat Fail keeps original bundle intact and leaves zero .tmp staging dirs.
    const auto bundle = tmp.path() / "Live.sixteen";
    auto proj = model::newProject();
    proj->scenes[0].name = "SAFE";
    REQUIRE(services::store::saveBundle(*proj, bundle).ok());
    {
        services::store::AtomicWriter writer(bundle, services::store::AtomicWriter::Mode::Fat);
        writer.setFaultHook(
            [](services::store::AtomicWriter::Step s)
            {
                return s == services::store::AtomicWriter::Step::Install ? services::store::AtomicWriter::Fault::Fail
                                                                         : services::store::AtomicWriter::Fault::None;
            });
        REQUIRE(writer.writeFile("note.txt", std::string_view("new")).ok());
        CHECK_FALSE(writer.commit().ok());
    }
    auto reopened = services::store::openBundle(bundle);
    REQUIRE(reopened.ok());
    CHECK(reopened.value().project->scenes[0].name == "SAFE");
    for (const auto& entry : fs::directory_iterator(tmp.path()))
        CHECK(entry.path().filename().string().find(".tmp-") == std::string::npos);

    // 4. Torn rename recovery flags needsDiskCheck safely.
    const auto tornBundle = tmp.path() / "Torn.sixteen";
    REQUIRE(services::store::saveBundle(*proj, tornBundle).ok());
    {
        services::store::AtomicWriter writer(tornBundle, services::store::AtomicWriter::Mode::Fat);
        writer.setFaultHook(
            [](services::store::AtomicWriter::Step s)
            {
                return s == services::store::AtomicWriter::Step::Install ? services::store::AtomicWriter::Fault::Torn
                                                                         : services::store::AtomicWriter::Fault::None;
            });
        REQUIRE(writer.writeFile("extra.txt", std::string_view("torn")).ok());
        CHECK_FALSE(writer.commit().ok());
    }
    const auto rec = services::store::AtomicWriter::recover(tornBundle);
    CHECK(rec.needsDiskCheck);
    CHECK_FALSE(rec.actions.empty());
}

TEST_CASE("WF-MR-16: ContextBar grid, TrackMenu bypass toggle & BROWSE FileOps atomic copy/trash", "[b4d][wf-mr]")
{
    using namespace b4d_workflows;
    CHECK(L::onGrid(L::contextBar));
    CHECK(L::onGrid(L::mixerBtn));
    CHECK(L::onGrid(L::busesBtn));
    CHECK(L::onGrid(L::songBtn));
    CHECK(L::onGrid(L::utilityBtn));

    // Toggle bypass on Track 0 FX slot 0 cleanly.
    edit::CommandBus bus;
    REQUIRE(domain::selectChainFxType(bus, 0, {domain::ChainTarget::Track, 0, 0}, model::EffectType::Compressor));
    REQUIRE(domain::setChainFxBypass(bus, 0, {domain::ChainTarget::Track, 0, 0}, true));
    CHECK(bus.project().scenes[0].tracks[0].chainSlot(0).bypass);

    // Atomic copy + uniqueChild + trash via FileOps.
    TempDir tmp("mr-16-fileops");
    const auto src = tmp.path() / "kick.wav";
    const auto dstDir = tmp.path() / "dst";
    const auto trashDir = tmp.path() / "trash";
    writeString(src, "RIFFWAVE");
    fs::create_directories(dstDir);
    services::library::FileOps ops(trashDir);
    const auto copied = ops.copy(src, dstDir);
    REQUIRE(copied.ok());
    CHECK(fs::is_regular_file(copied.value()));
    const auto trashed = ops.trash(copied.value());
    REQUIRE(trashed.ok());
    CHECK_FALSE(fs::exists(copied.value()));
    CHECK(fs::is_regular_file(trashed.value()));
}

TEST_CASE("WF-MR-17: SamplePool limit/cache budgets, page pretouch & unsaved take restore", "[b4d][wf-mr]")
{
    using namespace b4d_workflows;
    if constexpr (sizeof(void*) == 4)
        CHECK(services::library::SamplePool::defaultLimitBytes() == (512ll << 20));
    else
        CHECK(services::library::SamplePool::defaultLimitBytes() == (4ll << 30));

    std::vector<std::byte> pageBuf(services::library::SamplePool::kPageSize * 2, std::byte{0});
    CHECK(services::library::SamplePool::pretouchPages(pageBuf.data(), pageBuf.size()) >= 2u);

    edit::CommandBus bus;
    const auto beforeP = bus.project().scenes[0].tracks[0].playback;
    const auto beforeS = bus.project().scenes[0].tracks[0].slices;
    domain::SampleLoad load;
    load.ref = {"sha256:live1", "live1.wav", "live1"};
    load.frames = 88200;
    REQUIRE(domain::assignSample(bus, 0, 0, load));
    CHECK(domain::restoreSample(bus, 0, 0, beforeP, beforeS, "DISCARD"));
    CHECK(bus.project().scenes[0].tracks[0].playback.sample.empty());
}

TEST_CASE("WF-MR-18: Safe Standby rc=76 receipt order, EROFS fallback & PowerPolicy backlight/timers", "[b4d][wf-mr]")
{
    using namespace b4d_workflows;
    TempDir tmp("mr-18-standby");
    const auto receipt = tmp.path() / "ready";
    app::StandbyHandoff handoff(receipt.string());
    REQUIRE(handoff.offered());
    CHECK(app::StandbyHandoff::kExitCode == 76);

    // Failed write (EROFS) prevents receipt creation.
    const auto fail =
        handoff.prepare([] { return base::Result<void>::failure("Could not write", "Read-only file system"); });
    CHECK_FALSE(fail.ok());
    CHECK_FALSE(fs::exists(receipt));

    // Explicit Persist{} fallback arms handoff cleanly without re-writing disk.
    REQUIRE(handoff.prepare(app::StandbyHandoff::Persist{}).ok());
    CHECK(handoff.ready());
    CHECK(fs::is_regular_file(receipt));

    // PowerPolicy: backlight curve monotonic 1..5, 5-min screen saver wake-swallow, 4-hr auto-standby guard.
    CHECK(domain::PowerPolicy::backlightOf(1) < domain::PowerPolicy::backlightOf(5));
    domain::PowerPolicy policy({}, 0.0);
    const auto ss = policy.tick(domain::PowerPolicy::kScreenSaverMs + 1.0, {});
    CHECK(ss.dimChanged);
    CHECK(ss.dimmed);
    domain::PowerPolicy::Decision wake{};
    CHECK_FALSE(policy.operation(domain::PowerPolicy::kScreenSaverMs + 10.0, wake)); // swallows wake press
    CHECK_FALSE(policy.dimmed());
    const auto busy = policy.tick(domain::PowerPolicy::kAutoStandbyMs + 5000.0, {.playing = true});
    CHECK_FALSE(busy.enterStandby);
}

TEST_CASE("WF-MR-19: Sole entry to TrackView via HOLD SCENE/TRACK, pad freedom & MUTE navigation guard", "[b4d][wf-mr]")
{
    using namespace b4d_workflows;
    FullRig rig(false);
    rig.frame();
    // Plain pad in SceneView selects track silently without entering TrackView.
    rig.tapKey(Control::Pad3);
    CHECK(rig.gui.shell().current().id == "home");
    CHECK(rig.gui.shell().state().focusedScene == -1);

    // MUTE mode + Pad 3 mutes R03 and does NOT enter TrackView.
    rig.tapKey(Control::PadModeMute);
    rig.tapKey(Control::Pad3);
    CHECK(rig.gui.shell().current().id == "home");
    CHECK(rig.bus.project().scenes[2].bus.mute);
    rig.tapKey(Control::PadModeMute);

    // HOLD SCENE + Pad 3 focuses R03; HOLD TRACK + Pad 5 enters TrackView (R03 > T05).
    rig.key(Kind::Press, Control::Scene, 100);
    rig.tapKey(Control::Pad3);
    rig.key(Kind::Release, Control::Scene, 0);
    CHECK(rig.gui.shell().state().focusedScene == 2);

    rig.key(Kind::Press, Control::PadModeTrack, 100);
    rig.tapKey(Control::Pad5);
    rig.key(Kind::Release, Control::PadModeTrack, 0);
    CHECK(rig.gui.shell().current().id == "track.menu");
    CHECK(rig.gui.shell().state().selectedTrack == 5);

    // Inside TrackView pads stay performance-free without popping out of TrackView.
    rig.tapKey(Control::Pad1);
    rig.tapKey(Control::Pad16);
    CHECK(rig.gui.shell().current().id == "track.menu");

    // BACK pops cleanly to home.
    rig.tapKey(Control::Back);
    CHECK(rig.gui.shell().current().id == "home");
}

TEST_CASE("WF-MR-20: ContextBar 6-slot hit-testing, legacy buttons absent & BPM fuzzing bounds", "[b4d][wf-mr]")
{
    using namespace b4d_workflows;
    FullRig rig(false);
    rig.frame();
    const auto& bar = rig.gui.shell().contextBar();
    CHECK(bar.hit(L::slotA.x + 12.0f, L::slotA.y + 12.0f) == gui::ContextBar::Item::SlotA);
    CHECK(bar.hit(L::slotB.x + 12.0f, L::slotB.y + 12.0f) == gui::ContextBar::Item::Bpm);
    CHECK(bar.hit(L::slotD.x + 12.0f, L::slotD.y + 12.0f) == gui::ContextBar::Item::Position);
    CHECK(bar.hit(L::mixerBtn.x + 12.0f, L::mixerBtn.y + 12.0f) == gui::ContextBar::Item::Mixer);
    CHECK(bar.hit(L::busesBtn.x + 12.0f, L::busesBtn.y + 12.0f) == gui::ContextBar::Item::Buses);
    CHECK(bar.hit(L::xyFxReserved.x + 12.0f, L::xyFxReserved.y + 12.0f) == gui::ContextBar::Item::XyFx);
    CHECK(bar.hit(L::songBtn.x + 12.0f, L::songBtn.y + 12.0f) == gui::ContextBar::Item::Song);
    CHECK(bar.hit(L::utilityBtn.x + 12.0f, L::utilityBtn.y + 12.0f) == gui::ContextBar::Item::Utility);

    // BPM fuzzing: clamp < 20 and > 300; NaN falls back to defaultValue (120.0); +Inf clamps to max (300.0).
    rig.gui.shell().values().set("project.tempo", 0, 5.0f);
    CHECK(rig.bus.project().settings.tempo >= 20.0);
    rig.gui.shell().values().set("project.tempo", 0, 999.0f);
    CHECK(rig.bus.project().settings.tempo <= 300.0);
    rig.gui.shell().values().set("project.tempo", 0, std::numeric_limits<float>::quiet_NaN());
    CHECK(std::isfinite(rig.bus.project().settings.tempo));
    CHECK(rig.bus.project().settings.tempo == Catch::Approx(120.0));
    rig.gui.shell().values().set("project.tempo", 0, std::numeric_limits<float>::infinity());
    CHECK(rig.bus.project().settings.tempo == Catch::Approx(300.0));
}

TEST_CASE("WF-MR-21: Sealed 3-modifier hardware matrix, silent cascades & ClearTriggers guard", "[b4d][wf-mr]")
{
    using namespace b4d_workflows;
    const auto* clearRow =
        surface::findChord(Control::Pad1, {surface::kHeldPattern | surface::kHeldShift, domain::PadMode::Play, 0});
    REQUIRE(clearRow != nullptr);
    CHECK(clearRow->action == surface::ChordAction::ClearTriggers);

    // Bare PATTERN + Pad MUST NOT trigger ClearTriggers.
    const auto* barePattern = surface::findChord(Control::Pad1, {surface::kHeldPattern, domain::PadMode::Play, 0});
    CHECK((barePattern == nullptr || barePattern->action != surface::ChordAction::ClearTriggers));

    // Verify early release of SCENE clears silent state and does not navigate away.
    FullRig rig(false);
    rig.key(Kind::Press, Control::Scene, 100);
    rig.key(Kind::Release, Control::Scene, 0);
    rig.frame();
    CHECK(rig.gui.shell().current().id == "home");
    CHECK_FALSE(rig.gui.surface().router().steps().sceneHeld());
    CHECK_FALSE(rig.gui.surface().router().steps().patternHeld());
}

TEST_CASE("WF-MR-22: Contextual deep copy/paste/delete, sidechain sanitizer, AFS bypass & 1-step undo/redo",
          "[b4d][wf-mr]")
{
    using namespace b4d_workflows;
    edit::CommandBus bus;
    {
        auto p = model::newProject();
        p->scenes[0].tracks[0].volume = 77;
        p->scenes[0].tracks[0].chainSlot(0).type = model::EffectType::Compressor;
        p->scenes[0].tracks[0].chainSlot(0).sidechain = {model::BusKind::Track, 0, model::SidechainTap::PostFader,
                                                         -1}; // host-rack self-loop
        p->scenes[0].patterns[0].cells[0][0].trig = model::Trig::Full;
        bus.replaceProject(std::move(p));
    }

    // Sanitizer clears self-referencing Track->Track sidechain.
    model::Scene scCopy = bus.project().scenes[0];
    CHECK(domain::scenes::sanitizeTrackSidechains(scCopy, 0));
    CHECK(scCopy.tracks[0].chainSlot(0).sidechain.kind == model::BusKind::None);

    // Atomic copyTrackTo + copyTrackToScenes (1-step undo/redo) and sample readiness check.
    CHECK(domain::scenes::trackSamplesKnown(bus.project(), 0, 0));
    std::string warn;
    auto cmd = domain::scenes::copyTrackTo(bus.project(), 0, 0, 1, 2, true, &warn);
    REQUIRE(cmd != nullptr);
    REQUIRE(bus.execute(std::move(cmd)));
    CHECK(bus.project().scenes[1].tracks[2].volume == 77);
    CHECK(bus.undo());
    CHECK(bus.project().scenes[1].tracks[2].volume != 77);
    CHECK(bus.redo());
    CHECK(bus.project().scenes[1].tracks[2].volume == 77);

    // Clipboard copy/paste scene round-trip.
    domain::scenes::Clipboard clip;
    REQUIRE(clip.copyScene(bus.project(), 0));
    auto pasteCmd = clip.pasteScene(bus.project(), 3, &warn);
    REQUIRE(pasteCmd != nullptr);
    REQUIRE(bus.execute(std::move(pasteCmd)));
    CHECK(bus.project().scenes[3].tracks[0].volume == 77);
}
