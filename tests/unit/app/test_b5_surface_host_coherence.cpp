// Bloque 5 Pass 2 (Forensic QA): SurfaceHost / GuiHost HardwareSurfaceState publication, Mixer layer coherence,
// DeviceMatrix tab coherence, frameFeed heardPpq sharing between SurfaceHost::paintLamps and app::track::Shared, and
// 0-frame-lag stepHeld / stepHeldMask / padMuteView synchronization.
// Covers G1, G3, G5, G6, G9, G12, G14, G15, G16.
#include "app/EngineHost.h"
#include "app/GuiHost.h"
#include "app/SurfaceHost.h"
#include "app/UiSync.h"
#include "app/views/track/TrackShared.h"

#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "gui/core/Shell.h"
#include "hal/Platform.h"
#include "model/Project.h"
#include "params/Params.h"
#include "platform/shared/display/MemorySurface.h"
#include "surface/LampRules.h"
#include "viewmodel/FeedsView.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cmath>
#include <cstdint>
#include <limits>
#include <map>
#include <memory>
#include <type_traits>
#include <vector>

using hal::Control;
using Kind = hal::ControlEvent::Kind;

namespace
{
class RecordingPanel final : public hal::Panel
{
public:
    hal::PanelCaps caps() const noexcept override
    {
        hal::PanelCaps c;
        c.lamps = true;
        return c;
    }
    base::Result<void> start(hal::TriggerSink*) override { return {}; }
    void stop() override {}
    bool pop(hal::ControlEvent&) noexcept override { return false; }
    void setLamp(Control ctrl, hal::Rgb rgb, std::uint8_t level) noexcept override { lamps_[ctrl] = {rgb, level}; }
    void commitLamps() noexcept override { ++commits_; }

    std::uint8_t levelOf(Control ctrl) const noexcept
    {
        const auto it = lamps_.find(ctrl);
        return it == lamps_.end() ? std::uint8_t{0} : it->second.second;
    }
    hal::Rgb rgbOf(Control ctrl) const noexcept
    {
        const auto it = lamps_.find(ctrl);
        return it == lamps_.end() ? hal::Rgb{} : it->second.first;
    }
    int commits() const noexcept { return commits_; }
    void clear()
    {
        lamps_.clear();
        commits_ = 0;
    }

private:
    std::map<Control, std::pair<hal::Rgb, std::uint8_t>> lamps_;
    int commits_ = 0;
};

class LampPlatform final : public hal::Platform
{
public:
    explicit LampPlatform(std::unique_ptr<hal::Platform> base) : base_(std::move(base)) {}
    std::string_view id() const noexcept override { return base_->id(); }
    std::string describe() const override { return base_->describe(); }
    hal::Capabilities caps() const noexcept override { return base_->caps(); }
    const hal::BoardProfile& board() const noexcept override { return base_->board(); }
    hal::Clock& clock() noexcept override { return base_->clock(); }
    hal::AudioSystem& audio() noexcept override { return base_->audio(); }
    hal::MidiSystem& midi() noexcept override { return base_->midi(); }
    hal::Storage& storage() noexcept override { return base_->storage(); }
    hal::Power& power() noexcept override { return base_->power(); }
    hal::Sensors& sensors() noexcept override { return base_->sensors(); }
    hal::SystemTuning& tuning() noexcept override { return base_->tuning(); }
    base::threads::ThreadMap& threadMap() noexcept override { return base_->threadMap(); }
    hal::Panel* panel() noexcept override { return &panel_; }
    RecordingPanel& recordingPanel() noexcept { return panel_; }

private:
    std::unique_ptr<hal::Platform> base_;
    RecordingPanel panel_;
};

void sendEvent(app::GuiHost& gui, Kind kind, Control ctrl, int value, double& now)
{
    hal::ControlEvent ev{};
    ev.kind = kind;
    ev.control = ctrl;
    ev.value = static_cast<std::int16_t>(value);
    ev.source = hal::kSourceKeyboard;
    gui.control(ev, now);
    now += 10.0;
}

void tapControl(app::GuiHost& gui, Control ctrl, double& now)
{
    sendEvent(gui, Kind::Press, ctrl, 100, now);
    sendEvent(gui, Kind::Release, ctrl, 0, now);
}

void setTrackThru(edit::CommandBus& bus, int scene, int track)
{
    bus.execute(std::make_unique<edit::SetParam>(
        params::ParamId::TrackType, base::Scope::ofTrack(base::SceneIndex{scene}, base::TrackIndex{track}), 1.0));
}

bool isWhiteLamp(hal::Rgb rgb, std::uint8_t level) noexcept
{
    return level == surface::kHardwareRgbMax && rgb.r == 0xFF && rgb.g == 0xFF && rgb.b == 0xFF;
}
} // namespace

TEST_CASE("B5 G1/G9/G12/G15/G16: SurfaceHost and GuiHost publish HardwareSurfaceState before frame hooks and render",
          "[app][b5][surface-state]")
{
    static_assert(viewmodel::kSurfaceStateView == "surface.state");
    static_assert(std::is_trivially_copyable_v<viewmodel::HardwareSurfaceState>);

    edit::CommandBus bus;
    app::GuiHost gui{bus, nullptr, std::string(APP_SOURCE_DIR) + "/resources/atlas"};
    platform::shared::MemorySurface display({1280, 768});
    double now = 1000.0;

    // The registered view resolves to SurfaceHost::hardwareState().
    const auto* viewPtr = static_cast<const viewmodel::HardwareSurfaceState*>(gui.router().view("surface.state"));
    REQUIRE(viewPtr != nullptr);
    CHECK(viewPtr == &gui.surface().hardwareState());

    // Capture what router frame hooks observe inside GuiHost::frame() to prove publication happens before hooks/render.
    viewmodel::HardwareSurfaceState seenInFrameHook{};
    int hookCalls = 0;
    gui.router().addFrame(
        [&](double)
        {
            ++hookCalls;
            const auto* s =
                static_cast<const viewmodel::HardwareSurfaceState*>(gui.router().view(viewmodel::kSurfaceStateView));
            REQUIRE(s != nullptr);
            seenInFrameHook = *s;
        });

    REQUIRE(gui.frame(display, now));
    REQUIRE(hookCalls == 1);
    CHECK(seenInFrameHook.padMode == 0);
    CHECK(seenInFrameHook.heldPadMode == 0);
    CHECK(seenInFrameHook.modeHoldActive == 0);
    CHECK(seenInFrameHook.modeHoldProgress == 0.0f);
    CHECK(seenInFrameHook.stripMode == 0);
    CHECK(seenInFrameHook.stripTouched == 0);
    CHECK(seenInFrameHook.stripPosition == -1.0f);
    CHECK(seenInFrameHook.padsCaptured == 0);
    CHECK(seenInFrameHook.globalRackPads == 1); // home with focusedScene == -1

    // Enable OVER 1sec pad mode hold response via UTILITY settings.
    auto& values = gui.shell().values();
    REQUIRE(values.spec("pads.modeSelectResponse") != nullptr);
    values.set("pads.modeSelectResponse", 0, 1.0f);
    now += 300.0; // advance past kSettingsEveryMs (250 ms)
    gui.frame(display, now);
    REQUIRE(gui.surface().router().options().modeHoldMs == Catch::Approx(1000.0));

    // Hold TRACK and inspect 25% -> 75% -> non-finite fuzz -> latch progression inside the router frame hook.
    const double holdStart = now;
    sendEvent(gui, Kind::Press, Control::PadModeTrack, 100, now);
    now = holdStart + 250.0;
    REQUIRE(gui.frame(display, now));
    CHECK(seenInFrameHook.padMode == 0);
    CHECK(seenInFrameHook.heldPadMode == 1);
    CHECK(seenInFrameHook.modeHoldActive == 1);
    CHECK(seenInFrameHook.modeHoldProgress == Catch::Approx(0.25f));

    now = holdStart + 750.0;
    REQUIRE(gui.frame(display, now)); // modeHoldProgress change triggers redraw
    CHECK(seenInFrameHook.modeHoldActive == 1);
    CHECK(seenInFrameHook.modeHoldProgress == Catch::Approx(0.75f));

    // Fuzz NaN, -Inf, and negative timestamps while holding: hold stays active and progress clamps to 0.0f.
    for (const double badNow :
         {std::numeric_limits<double>::quiet_NaN(), -std::numeric_limits<double>::infinity(), -1e12})
    {
        CAPTURE(badNow);
        gui.surface().frame(badNow, nullptr);
        const auto& hs = gui.surface().hardwareState();
        CHECK(std::isfinite(hs.modeHoldProgress));
        CHECK(hs.modeHoldActive == 1);
        CHECK(hs.modeHoldProgress == 0.0f);
    }

    now = holdStart + 1000.0;
    REQUIRE(gui.frame(display, now));
    CHECK(seenInFrameHook.padMode == 1); // latched Track
    CHECK(seenInFrameHook.modeHoldActive == 0);
    CHECK(seenInFrameHook.heldPadMode == 0);
    CHECK(seenInFrameHook.modeHoldProgress == 0.0f);
    sendEvent(gui, Kind::Release, Control::PadModeTrack, 0, now);

    // Fuzz +Inf on a fresh hold: tick(+Inf) latches safely and progress remains finite 0.0f.
    sendEvent(gui, Kind::Press, Control::PadModeScale, 100, now);
    gui.surface().frame(std::numeric_limits<double>::infinity(), nullptr);
    CHECK(std::isfinite(gui.surface().hardwareState().modeHoldProgress));
    CHECK(gui.surface().hardwareState().modeHoldProgress == 0.0f);
    CHECK(gui.surface().hardwareState().modeHoldActive == 0);
    CHECK(gui.surface().hardwareState().padMode == 4); // Scale
    sendEvent(gui, Kind::Release, Control::PadModeScale, 0, now);

    // Strip mode cycling (Pitch -> Repeat -> User1 -> User2 -> Pitch) and SHIFT + StripMode -> Scratch.
    tapControl(gui, Control::StripMode, now);
    gui.frame(display, now);
    CHECK(seenInFrameHook.stripMode == 1);
    tapControl(gui, Control::StripMode, now);
    gui.frame(display, now);
    CHECK(seenInFrameHook.stripMode == 2);
    tapControl(gui, Control::StripMode, now);
    gui.frame(display, now);
    CHECK(seenInFrameHook.stripMode == 3);
    tapControl(gui, Control::StripMode, now);
    gui.frame(display, now);
    CHECK(seenInFrameHook.stripMode == 0);
    sendEvent(gui, Kind::Press, Control::Shift, 100, now);
    tapControl(gui, Control::StripMode, now);
    sendEvent(gui, Kind::Release, Control::Shift, 0, now);
    gui.frame(display, now);
    CHECK(seenInFrameHook.stripMode == 4); // Scratch

    // Strip touch / release / HOLD latch.
    sendEvent(gui, Kind::Touch, Control::Strip, 84, now);
    gui.frame(display, now);
    CHECK(seenInFrameHook.stripTouched == 1);
    CHECK(seenInFrameHook.stripPosition == Catch::Approx(84.0f));
    sendEvent(gui, Kind::Release, Control::Strip, 0, now);
    gui.frame(display, now);
    CHECK(seenInFrameHook.stripTouched == 0);
    CHECK(seenInFrameHook.stripPosition == Catch::Approx(-1.0f));

    // Scratch ignores StripHold by design (Performer::toggleStripHold).
    tapControl(gui, Control::StripHold, now);
    sendEvent(gui, Kind::Touch, Control::Strip, 40, now);
    sendEvent(gui, Kind::Release, Control::Strip, 0, now);
    gui.frame(display, now);
    CHECK(seenInFrameHook.stripTouched == 0);
    CHECK(seenInFrameHook.stripPosition == Catch::Approx(-1.0f));

    // Exit Scratch, then verify StripHold latches touch position across release and StripMode cancels it.
    tapControl(gui, Control::StripMode, now);
    gui.frame(display, now);
    CHECK(seenInFrameHook.stripMode != 4);

    tapControl(gui, Control::StripHold, now);
    sendEvent(gui, Kind::Touch, Control::Strip, 40, now);
    sendEvent(gui, Kind::Release, Control::Strip, 0, now);
    gui.frame(display, now);
    CHECK(seenInFrameHook.stripTouched == 1); // latched under HOLD
    CHECK(seenInFrameHook.stripPosition == Catch::Approx(40.0f));

    tapControl(gui, Control::StripMode, now); // cancels HOLD
    gui.frame(display, now);
    CHECK(seenInFrameHook.stripTouched == 0);
    CHECK(seenInFrameHook.stripPosition == Catch::Approx(-1.0f));

    // Captured screen (sampling.edit) reports padsCaptured == 1 and clears globalRackPads.
    REQUIRE(gui.shell().open("sampling.edit"));
    gui.frame(display, now);
    CHECK(seenInFrameHook.padsCaptured == 1);
    CHECK(seenInFrameHook.globalRackPads == 0);
    tapControl(gui, Control::Back, now);
    gui.frame(display, now);
    CHECK(seenInFrameHook.padsCaptured == 0);
    CHECK(seenInFrameHook.globalRackPads == 1);
}

TEST_CASE("B5 G3: Mixer layer coherence drives globalRackPads, Play override, and LampModel rack vs track pads",
          "[app][b5][g3][mixer]")
{
    auto created = hal::createPlatform({});
    REQUIRE(created.ok());
    LampPlatform plat(std::move(created.value()));

    edit::CommandBus bus;
    app::AppContext ctx;
    ctx.platform = &plat;
    app::GuiHost gui(bus, nullptr, "", {}, ctx);
    double now = 1000.0;

    // Distinct mute markers: Rack 2 muted (Pad2 in Global), Track 6 muted in Scene 0 (Pad6 in Track layer).
    REQUIRE(gui.router().command({"rack.toggleMute", 1}));
    REQUIRE_FALSE(gui.surface().performer().track(0, 5).muted);
    gui.surface().performer().toggleMute(0, 5);
    REQUIRE(gui.surface().performer().track(0, 5).muted);

    // Open Mixer: default Layer 0 (Racks) -> globalRackPads == 1, rack lamps painted.
    tapControl(gui, Control::Home, now);
    REQUIRE(gui.shell().current().id == "mixer");
    REQUIRE(gui.shell().state().mixerLayer == 0);
    now += 30.0;
    plat.recordingPanel().clear();
    gui.surface().frame(now, nullptr);
    CHECK(gui.surface().hardwareState().globalRackPads == 1);
    CHECK(plat.recordingPanel().commits() == 1);
    CHECK(plat.recordingPanel().levelOf(Control::Pad2) == 0); // Rack 2 muted
    CHECK(plat.recordingPanel().levelOf(Control::Pad6) > 0);  // Track 6 mute does NOT paint on Rack layer

    // SLICE / SCALE inside Mixer Layer 0 are overridden to Play and their LEDs stay off.
    tapControl(gui, Control::PadModeSlice, now);
    now += 30.0;
    gui.surface().frame(now, nullptr);
    CHECK(gui.surface().router().pads().mode() == domain::PadMode::Slice);
    CHECK(gui.surface().performer().padMode() == domain::PadMode::Play);
    CHECK(plat.recordingPanel().levelOf(Control::PadModeSlice) == 0);

    // Toggle Mixer -> Layer 1 (Tracks): globalRackPads == 0, Track lamps painted, Slice override lifts.
    tapControl(gui, Control::Home, now);
    REQUIRE(gui.shell().current().id == "mixer");
    REQUIRE(gui.shell().state().mixerLayer == 1);
    now += 30.0;
    gui.surface().frame(now, nullptr);
    CHECK(gui.surface().hardwareState().globalRackPads == 0);
    CHECK(gui.surface().performer().padMode() == domain::PadMode::Slice);
    CHECK(plat.recordingPanel().levelOf(Control::PadModeSlice) > 0);

    // Exit Slice back to Play so Track 6 mute and Rack 2 unmute are observed cleanly on Track layer.
    tapControl(gui, Control::PadModeSlice, now);
    now += 30.0;
    gui.surface().frame(now, nullptr);
    CHECK(plat.recordingPanel().levelOf(Control::Pad6) == 0); // Track 6 muted
    CHECK(plat.recordingPanel().levelOf(Control::Pad2) > 0);  // Rack 2 mute does NOT leak onto Track layer

    // Toggle back to Layer 0 (Racks) -> globalRackPads == 1 again.
    tapControl(gui, Control::Home, now);
    REQUIRE(gui.shell().state().mixerLayer == 0);
    now += 30.0;
    gui.surface().frame(now, nullptr);
    CHECK(gui.surface().hardwareState().globalRackPads == 1);
    CHECK(plat.recordingPanel().levelOf(Control::Pad2) == 0);
    CHECK(plat.recordingPanel().levelOf(Control::Pad6) > 0);

    // Focusing a scene while on Mixer Layer 0 exits Global Rack View.
    REQUIRE(gui.router().command({"scene.focus", 2}));
    now += 30.0;
    gui.surface().frame(now, nullptr);
    CHECK(gui.surface().hardwareState().globalRackPads == 0);
}

TEST_CASE(
    "B5 G6: DeviceMatrix tab coherence drives globalRackPads and LampModel (Tracks/Global Buses vs Racks/Outputs)",
    "[app][b5][g6][device-matrix]")
{
    auto created = hal::createPlatform({});
    REQUIRE(created.ok());
    LampPlatform plat(std::move(created.value()));

    edit::CommandBus bus;
    app::AppContext ctx;
    ctx.platform = &plat;
    app::GuiHost gui(bus, nullptr, "", {}, ctx);
    double now = 1000.0;

    REQUIRE(gui.router().command({"rack.toggleMute", 1})); // Rack 2 muted
    gui.surface().performer().toggleMute(0, 5);            // Track 6 muted in Scene 0
    REQUIRE(gui.shell().open("device.matrix"));
    REQUIRE(gui.shell().state().focusedScene == -1);

    // Verify all canonical tabs (0..3) and adversarial out-of-range tab values (-1, 4, 99).
    struct TabExpectation
    {
        int tab;
        std::uint8_t globalRack;
    };
    for (const TabExpectation exp :
         {TabExpectation{0, 0}, TabExpectation{1, 1}, TabExpectation{2, 0}, TabExpectation{3, 1}, TabExpectation{-1, 0},
          TabExpectation{4, 0}, TabExpectation{99, 0}})
    {
        CAPTURE(exp.tab);
        gui.shell().state().deviceMatrixTab = exp.tab;
        now += 30.0;
        gui.surface().frame(now, nullptr);
        CHECK(gui.surface().hardwareState().globalRackPads == exp.globalRack);
        if (exp.globalRack == 1)
        {
            CHECK(plat.recordingPanel().levelOf(Control::Pad2) == 0); // Rack 2 muted
            CHECK(plat.recordingPanel().levelOf(Control::Pad6) > 0);
        }
        else
        {
            CHECK(plat.recordingPanel().levelOf(Control::Pad6) == 0); // Track 6 muted
            CHECK(plat.recordingPanel().levelOf(Control::Pad2) > 0);
        }
    }

    // Scale mode is overridden to Play on Outputs tab (3) and restored on Tracks tab (0).
    gui.shell().state().deviceMatrixTab = 3;
    tapControl(gui, Control::PadModeScale, now);
    now += 30.0;
    gui.surface().frame(now, nullptr);
    CHECK(gui.surface().performer().padMode() == domain::PadMode::Play);
    CHECK(plat.recordingPanel().levelOf(Control::PadModeScale) == 0);

    gui.shell().state().deviceMatrixTab = 0;
    now += 30.0;
    gui.surface().frame(now, nullptr);
    CHECK(gui.surface().performer().padMode() == domain::PadMode::Scale);
    CHECK(plat.recordingPanel().levelOf(Control::PadModeScale) > 0);

    // Focused scene overrides Racks (tab 1) and Outputs (tab 3) back to Track pads.
    REQUIRE(gui.router().command({"scene.focus", 2}));
    for (const int tab : {1, 3})
    {
        CAPTURE(tab);
        gui.shell().state().deviceMatrixTab = tab;
        now += 30.0;
        gui.surface().frame(now, nullptr);
        CHECK(gui.surface().hardwareState().globalRackPads == 0);
    }
}

TEST_CASE("B5 G5/G14: SurfaceHost frame, Shared playStep, and LampModel share frameFeed heardPpq and sync "
          "stepHeld/stepHeldMask/padMuteView with 0-frame lag",
          "[app][b5][g5][g14][sync]")
{
    auto created = hal::createPlatform({});
    REQUIRE(created.ok());
    LampPlatform plat(std::move(created.value()));

    app::EngineHost engine(2, 0, 44100.0);
    edit::CommandBus bus;
    bus.setApplyHook([&engine](const edit::ChangeSet& c, const model::Project& p) { engine.sync().apply(c, p); });
    app::AppContext ctx;
    ctx.platform = &plat;
    app::GuiHost gui(bus, &engine, std::string(APP_SOURCE_DIR) + "/resources/atlas", {}, ctx);
    platform::shared::MemorySurface display({1280, 768});
    double now = 1000.0;

    setTrackThru(bus, 0, 0);
    gui.surface().performer().setStepTrigger(0, 0, 0, 6, true); // 0-based step 6 (Step7)
    REQUIRE(gui.shell().open("track.menu"));

    // 1. Direct frameFeed heardPpq contract: ppq is deliberately far ahead of heardPpq to simulate output latency.
    engine::UiFeed feed{};
    feed.playing = true;
    feed.scene = 0;
    feed.pattern = 0;
    feed.bpm = 120.0f;
    feed.ppq = 99.0;     // would wrongly select step 13 if used instead of heardPpq
    feed.heardPpq = 1.5; // 1.5 * 4 = 6.0 -> 0-based step 6 (1-based step 7), fraction 0.0
    feed.patternStartPpq = 0.0;

    gui.context().frameFeed = &feed;
    app::track::Shared shared(gui.context());
    float frac = -1.0f;
    CHECK(shared.playStep(16, &frac) == 7); // strictly prefers frameFeed over stopped engine->feed()
    CHECK(frac == Catch::Approx(0.0f));

    now += 30.0;
    gui.surface().frame(now, &feed);
    CHECK(isWhiteLamp(plat.recordingPanel().rgbOf(Control::Step7), plat.recordingPanel().levelOf(Control::Step7)));
    CHECK(isWhiteLamp(plat.recordingPanel().rgbOf(Control::Pad1), plat.recordingPanel().levelOf(Control::Pad1)));

    // Fractional mid-step check on Shared::playStep().
    feed.heardPpq = 1.625; // 6.5 -> step 7, fraction 0.5
    CHECK(shared.playStep(16, &frac) == 7);
    CHECK(frac == Catch::Approx(0.5f));

    // Advance heardPpq by one step (1.75 * 4 = 7.0 -> 0-based step 7 / Step8) with 0-frame lag.
    feed.heardPpq = 1.75;
    CHECK(shared.playStep(16, nullptr) == 8);
    now += 30.0;
    gui.surface().frame(now, &feed);
    CHECK(isWhiteLamp(plat.recordingPanel().rgbOf(Control::Step8), plat.recordingPanel().levelOf(Control::Step8)));
    CHECK_FALSE(
        isWhiteLamp(plat.recordingPanel().rgbOf(Control::Step7), plat.recordingPanel().levelOf(Control::Step7)));
    CHECK_FALSE(isWhiteLamp(plat.recordingPanel().rgbOf(Control::Pad1), plat.recordingPanel().levelOf(Control::Pad1)));

    // Boundary fuzzing on Shared::playStep().
    CHECK(shared.playStep(0, &frac) == 0);
    CHECK(frac == 0.0f);
    CHECK(shared.playStep(-4, &frac) == 0);
    feed.ppq = -1.0;
    CHECK(shared.playStep(16, &frac) == 0);
    feed.ppq = 10.0;
    feed.scene = 1; // mismatch
    CHECK(shared.playStep(16, &frac) == 0);
    feed.scene = 0;
    feed.pattern = 1; // mismatch
    CHECK(shared.playStep(16, &frac) == 0);
    feed.pattern = 0;
    feed.heardPpq = 0.25;
    feed.patternStartPpq = 4.0; // negative delta wraps cleanly into [1..16]
    const int wrapped = shared.playStep(16, &frac);
    CHECK(wrapped >= 1);
    CHECK(wrapped <= 16);
    CHECK(frac >= 0.0f);
    CHECK(frac < 1.0f);

    // 2. Live GuiHost::frame() populates context().frameFeed from engine while playing.
    gui.context().frameFeed = nullptr;
    tapControl(gui, Control::Play, now);
    std::vector<std::vector<float>> outs(2, std::vector<float>(engine::kBlockFrames));
    std::array<float*, 2> ptrs{outs[0].data(), outs[1].data()};
    hal::AudioIO io;
    io.outputs = ptrs;
    io.frames = engine::kBlockFrames;
    for (int i = 0; i < 4; ++i)
        engine.process(io);
    REQUIRE(gui.frame(display, now));
    REQUIRE(gui.context().frameFeed != nullptr);
    CHECK(gui.context().frameFeed->playing);
    CHECK(shared.playStep(16) >= 1);
    tapControl(gui, Control::Stop, now);

    // 3. stepHeld / stepHeldMask / padMuteView sync with 0-frame lag.
    sendEvent(gui, Kind::Press, Control::Step3, 100, now);
    sendEvent(gui, Kind::Press, Control::Step7, 100, now);
    now += 30.0;
    gui.surface().frame(now, nullptr);
    CHECK(gui.shell().state().stepHeldMask == static_cast<std::uint16_t>((1u << 2) | (1u << 6)));
    CHECK(gui.shell().state().stepHeld == 7);

    sendEvent(gui, Kind::Release, Control::Step7, 0, now);
    now += 30.0;
    gui.surface().frame(now, nullptr);
    CHECK(gui.shell().state().stepHeldMask == static_cast<std::uint16_t>(1u << 2));
    CHECK(gui.shell().state().stepHeld == 3);

    sendEvent(gui, Kind::Release, Control::Step3, 0, now);
    now += 30.0;
    gui.surface().frame(now, nullptr);
    CHECK(gui.shell().state().stepHeldMask == 0);
    CHECK(gui.shell().state().stepHeld == 0);

    // On kCaptureSteps screen (track.sequence) with no surface hold, SurfaceHost does not clobber screen-owned state.
    REQUIRE(gui.shell().open("track.sequence"));
    gui.shell().state().stepHeld = 5;
    gui.shell().state().stepHeldMask = static_cast<std::uint16_t>(1u << 4);
    now += 30.0;
    gui.surface().frame(now, nullptr);
    CHECK(gui.shell().state().stepHeld == 5);
    CHECK(gui.shell().state().stepHeldMask == static_cast<std::uint16_t>(1u << 4));
    tapControl(gui, Control::Back, now);

    // padMuteView transitions: None -> Mute -> None (captured) -> Mute -> Solo -> None (captured).
    CHECK(gui.shell().state().padMuteView == gui::UiState::PadMuteView::None);
    tapControl(gui, Control::PadModeMute, now);
    now += 30.0;
    gui.surface().frame(now, nullptr);
    CHECK(gui.shell().state().padMuteView == gui::UiState::PadMuteView::Mute);

    REQUIRE(gui.shell().open("sampling.edit"));
    now += 30.0;
    gui.surface().frame(now, nullptr);
    CHECK(gui.shell().state().padMuteView == gui::UiState::PadMuteView::None);
    CHECK(gui.surface().hardwareState().padsCaptured == 1);

    tapControl(gui, Control::Back, now);
    now += 30.0;
    gui.surface().frame(now, nullptr);
    CHECK(gui.shell().state().padMuteView == gui::UiState::PadMuteView::Mute);

    sendEvent(gui, Kind::Press, Control::PadModeMute, 100, now);
    now += 30.0;
    gui.surface().frame(now, nullptr);
    CHECK(gui.shell().state().padMuteView == gui::UiState::PadMuteView::Solo);

    REQUIRE(gui.shell().open("sampling.edit"));
    now += 30.0;
    gui.surface().frame(now, nullptr);
    CHECK(gui.shell().state().padMuteView == gui::UiState::PadMuteView::None);
    sendEvent(gui, Kind::Release, Control::PadModeMute, 0, now);
}
