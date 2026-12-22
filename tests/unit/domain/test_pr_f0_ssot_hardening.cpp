#include "app/MachinePrefsStore.h"
#include "base/Thresholds.h"
#include "domain/Performer.h"
#include "edit/CommandBus.h"
#include "engine/Engine.h"
#include "engine/midi_rt/ClockFollower.h"
#include "engine/mix/Mixer.h"
#include "hal/Controls.h"
#include "model/Project.h"
#include "surface/InputRouter.h"
#include "surface/LampRules.h"
#include "surface/ShellPort.h"
#include "viewmodel/TransportView.h"
#ifdef CLAP_FIXTURE_DIR
#include "plugin/clap/DsoRegistry.h"
#include "plugin/clap/Instance.h"
#include "unit/plugin/PluginTestUtil.h"
#include <thread>
#endif

#include <catch_amalgamated.hpp>

#include <cmath>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <map>

namespace
{
struct Shell final : surface::ShellPort
{
    int selected = 0;
    void forward(const hal::ControlEvent&, double) override {}
    int selectedTrack() const override { return selected; }
    void selectTrack(int t) override { selected = t; }
    int bar = 0;
    int shownBar() const override { return bar; }
    void showBar(int b) override { bar = b; }
    bool showing(surface::Destination) const override { return false; }
    void open(surface::Destination) override {}
    void back() override {}
    int focusedScene() const override { return focusSceneIdx; }
    void focusScene(int s) override { focusSceneIdx = s; }
    bool inSceneView() const override { return inScene; }
    bool inTrackView() const override { return inTrack; }
    bool inMixer() const override { return mixer; }
    int focusSceneIdx = -1;
    bool inScene = false, inTrack = false, mixer = false;
};

struct Rig
{
    edit::CommandBus bus;
    domain::Performer perf{bus, nullptr};
    Shell shell;
    surface::InputRouter router{perf, shell};

    void tap(hal::Control c)
    {
        hal::ControlEvent e;
        e.control = c;
        e.value = 100;
        router.handle(e, 0.0);
        hal::ControlEvent r;
        r.kind = hal::ControlEvent::Kind::Release;
        r.control = c;
        r.value = 0;
        router.handle(r, 0.0);
    }
};

struct TempPrefsFile
{
    std::filesystem::path path;
    explicit TempPrefsFile(std::string_view name) : path(std::filesystem::temp_directory_path() / name)
    {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        std::filesystem::remove(path.string() + ".tmp", ec);
    }
    ~TempPrefsFile()
    {
        std::error_code ec;
        std::filesystem::remove(path, ec);
        std::filesystem::remove(path.string() + ".tmp", ec);
    }
};
} // namespace

TEST_CASE("Thresholds: shared CPU/DSP alert constants are consistent (PR-F0)", "[domain][thresholds][pr_f0]")
{
    STATIC_CHECK(base::kCpuHighDspPercent == 80);
    STATIC_CHECK(base::kCpuHighCpuPercent == 85);
    STATIC_CHECK(base::kDspBudgetWarnThreshold == 0.85f);
    CHECK(base::kDspBudgetWarnThreshold == static_cast<float>(base::kCpuHighCpuPercent) / 100.0f);
}

TEST_CASE("MachinePrefsStore: setClamped same value is a no-op, new value updates (PR-F0)", "[domain][prefs][pr_f0]")
{
    TempPrefsFile tmp{"livesp16_pr_f0_prefs.txt"};
    app::MachinePrefsStore store(tmp.path, true);
    REQUIRE(store.dirty() == false);
    REQUIRE(store.revision() == 0);

    const auto id = params::SettingId::BrowsePreviewVolume;
    store.setClamped(id, 0, 50.0f);
    CHECK(store.get(id, 0, -1.0f) == 50.0f);
    CHECK(store.dirty() == true);
    const auto revAfterSet = store.revision();
    CHECK(revAfterSet == 1);

    // Same value: must be a true no-op (no dirty/revision bump/re-save side effect).
    store.setClamped(id, 0, 50.0f);
    CHECK(store.get(id, 0, -1.0f) == 50.0f);
    CHECK(store.revision() == revAfterSet);
    CHECK(store.dirty() == true); // still dirty from the first real change (no save happened)

    // New value updates and is observable.
    store.setClamped(id, 0, 60.0f);
    CHECK(store.get(id, 0, -1.0f) == 60.0f);
    CHECK(store.revision() == revAfterSet + 1);
    CHECK(store.dirty() == true);
}

TEST_CASE("RackCursorView: scene.selectGlobal keeps preview rack target in global view (PR-F0)",
          "[domain][viewmodel][pr_f0]")
{
    const int playingIdx = 5;
    const int target = 12;
    const viewmodel::RackCursorView cursor{-1, target, playingIdx};
    CHECK_FALSE(cursor.isFocused());
    CHECK(cursor.effectiveRack() == target);

    // Focused scene still wins over preview/playing.
    const viewmodel::RackCursorView focused{3, target, playingIdx};
    CHECK(focused.isFocused());
    CHECK(focused.effectiveRack() == 3);
}

TEST_CASE("EngineCommands/SoftLimiter: NaN and Inf map to finite 0.0f (PR-F0)", "[engine][mix][pr_f0]")
{
    const engine::mix::SoftLimiter limiter;
    const float nan = std::numeric_limits<float>::quiet_NaN();
    const float pinf = std::numeric_limits<float>::infinity();
    const float ninf = -std::numeric_limits<float>::infinity();

    CHECK(limiter.shape(nan) == 0.0f);
    CHECK(limiter.shape(pinf) == 0.0f);
    CHECK(limiter.shape(ninf) == 0.0f);
    CHECK(std::isfinite(limiter.shape(nan)));
    CHECK(std::isfinite(limiter.shape(pinf)));
    CHECK(std::isfinite(limiter.shape(ninf)));

    // Normal finite values still pass through / shape normally.
    CHECK(limiter.shape(0.0f) == 0.0f);
    CHECK(limiter.shape(0.1f) == 0.1f);
    CHECK(std::isfinite(limiter.shape(-0.1f)));

    // Engine FX knob handling: NaN/Inf are clamped to 0.0f in the mirrored scene state.
    engine::Engine e;
    engine::EngineConfig cfg;
    cfg.sampleRate = 48000.0;
    e.prepare(cfg);

    const int scene = 0;
    const int slot = engine::fxbank::insertSlot(0, 0);
    const int type = 0;
    e.setFxType(scene, slot, type);
    e.setFxKnob(scene, slot, type, 0, nan);
    CHECK(e.fxScene(scene).slot[static_cast<std::size_t>(slot)].params[0] == 0.0f);

    e.setFxKnob(scene, slot, type, 0, pinf);
    CHECK(e.fxScene(scene).slot[static_cast<std::size_t>(slot)].params[0] == 0.0f);

    e.setFxKnob(scene, slot, type, 0, ninf);
    CHECK(e.fxScene(scene).slot[static_cast<std::size_t>(slot)].params[0] == 0.0f);

    e.setFxKnob(scene, slot, type, 0, 0.42f);
    CHECK(e.fxScene(scene).slot[static_cast<std::size_t>(slot)].params[0] == 0.42f);
}

TEST_CASE("LampModel: Slice/Scale step flash uses Play track-pad mapping (PR-F0)", "[surface][lamp][pr_f0]")
{
    auto proj = model::newProject();
    // Step 0 on track 3 is active and the track has content so the step flash is visible.
    proj->scenes[0].tracks[3].playback.sample = "sha256:test";
    proj->scenes[0].patterns[0].cells[3][0].trig = model::Trig::Full;
    edit::CommandBus bus(std::move(proj));
    domain::Performer perf{bus, nullptr};
    Shell shell;
    surface::InputRouter router{perf, shell};
    shell.inScene = true;
    shell.focusSceneIdx = 0; // focused scene view (not global rack view) so paintTrackPads is used

    const auto tap = [&](hal::Control c)
    {
        hal::ControlEvent e;
        e.control = c;
        e.value = 100;
        router.handle(e, 0.0);
        hal::ControlEvent r;
        r.kind = hal::ControlEvent::Kind::Release;
        r.control = c;
        r.value = 0;
        router.handle(r, 0.0);
    };

    REQUIRE(perf.track(0, 3).hasContent);
    REQUIRE(perf.stepPad(0, 0, 3, 0, domain::PadMode::Play) == 3);
    const auto checkFlash = [&](hal::Control modeControl, domain::PadMode expectedMode)
    {
        tap(modeControl);
        REQUIRE(router.pads().mode() == expectedMode);

        surface::LampFeed feed;
        feed.playing = true;
        feed.playStep = 0;
        feed.stepSinceMs = 1000.0;
        surface::LampFrame f;
        router.lamps(f, feed, 1000.0);

        // Track pad 3 should flash: Play mapping returns the track index itself.
        CHECK(f[hal::pad(3 + 1)].mode == surface::LampMode::Flash);
        // A track with no active step must not flash.
        CHECK(f[hal::pad(0 + 1)].mode != surface::LampMode::Flash);
    };

    checkFlash(hal::Control::PadModeSlice, domain::PadMode::Slice);
    // Return to Play then enter Scale.
    tap(hal::Control::PadModeSlice);
    checkFlash(hal::Control::PadModeScale, domain::PadMode::Scale);

    // Regression: normal Play mode still flashes the active track pad.
    tap(hal::Control::PadModeScale);
    REQUIRE(router.pads().mode() == domain::PadMode::Play);
    surface::LampFeed feed;
    feed.playing = true;
    feed.playStep = 0;
    feed.stepSinceMs = 1000.0;
    surface::LampFrame f;
    router.lamps(f, feed, 1000.0);
    CHECK(f[hal::pad(3 + 1)].mode == surface::LampMode::Flash);
}

TEST_CASE("ClockFollower: >500ms tick gap clears lock and re-adopts cleanly (PR-F0)", "[midi][sync][pr_f0]")
{
    engine::midi_rt::ClockFollower clk;
    clk.prepare(44100.0);

    // 120 BPM, 24 PPQN => 48 ticks/sec => 918.75 samples per tick.
    const double tickPeriod = 44100.0 / 48.0;
    double t = 0.0;
    for (int i = 0; i < engine::midi_rt::ClockFollower::kLockTicks; ++i)
    {
        clk.onTick(t);
        t += tickPeriod;
    }
    REQUIRE(clk.locked());
    REQUIRE(clk.tempo() > 119.0);
    REQUIRE(clk.tempo() < 121.0);

    // A gap > 500 ms means the clock is lost and the next tick starts a fresh run.
    const double gapSamples = 0.501 * 44100.0;
    const double resumeT = (t - tickPeriod) + gapSamples;
    REQUIRE(clk.lost(static_cast<std::int64_t>(resumeT)));

    clk.onTick(resumeT);
    CHECK_FALSE(clk.locked());                                 // fresh run: only 1 tick seen since gap
    CHECK_FALSE(clk.lost(static_cast<std::int64_t>(resumeT))); // tick just arrived

    // Ticks resume cleanly and re-lock without wedging.
    double t2 = resumeT + tickPeriod;
    for (int i = 1; i < engine::midi_rt::ClockFollower::kLockTicks; ++i)
    {
        clk.onTick(t2);
        t2 += tickPeriod;
    }
    CHECK(clk.locked());
    CHECK(clk.tempo() > 119.0);
    CHECK(clk.tempo() < 121.0);
}

#ifdef CLAP_FIXTURE_DIR
TEST_CASE("CLAP Instance: dropped counters are atomic and consistent under concurrent reads (PR-F0)",
          "[plugin][clap][pr_f0]")
{
    plugin::clap::DsoRegistry reg;
    auto r = plugin::clap::Instance::create(reg, plugintest::behaviourFixture(), "test.synth.clap",
                                            plugin::clap::Role::Instrument);
    REQUIRE(r);
    auto inst = std::move(r.value());
    REQUIRE(inst->activate(44100.0));

    CHECK(inst->droppedEvents() == 0);
    CHECK(inst->droppedOutputEvents() == 0);

    // Concurrent reads must observe a consistent snapshot (atomic loads, no torn reads).
    std::atomic<bool> go{false};
    std::atomic<bool> bad{false};
    std::vector<std::thread> readers;
    for (int i = 0; i < 4; ++i)
    {
        readers.emplace_back(
            [&]
            {
                while (! go.load(std::memory_order_acquire))
                {
                }
                for (int n = 0; n < 2000; ++n)
                {
                    const auto total = inst->droppedEvents();
                    const auto out = inst->droppedOutputEvents();
                    if (out > total)
                        bad.store(true, std::memory_order_relaxed);
                }
            });
    }
    go.store(true, std::memory_order_release);
    for (auto& th : readers)
        th.join();

    CHECK_FALSE(bad.load(std::memory_order_relaxed));
    CHECK(inst->droppedEvents() >= inst->droppedOutputEvents());
}
#endif
