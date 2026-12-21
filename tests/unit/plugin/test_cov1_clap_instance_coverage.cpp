// PR-COV-1 QA (plugin/clap Instance): the 512-deep host-edit queue and its refusals, activate/deactivate/detach
// coherence, creation/role/port paths, settled-state saving through a temporary copy, offline render, presets,
// gesture resumption across a restart, and the host extension callbacks.
// Note: every prebuilt fixture exposing clap.params implements get_value and none unregisters a timer inside
// on_timer().
#include "PluginTestUtil.h"
#include "base/Log.h"
#include "base/os/DynLib.h"
#include "base/os/Process.h"
#include "plugin/clap/Events.h"
#include "plugin/clap/PluginScreen.h"

#include "ExampleSynth.h"
#include "fixtures/clap/FixtureProbe.h"
#include "fixtures/clap/Screen1Introspect.h"

#include <clap/ext/audio-ports.h>
#include <clap/ext/log.h>
#include <clap/ext/note-ports.h>
#include <clap/ext/params.h>
#include <clap/ext/preset-load.h>
#include <clap/ext/remote-controls.h>
#include <clap/ext/render.h>
#include <clap/ext/state.h>
#include <clap/ext/tail.h>
#include <clap/ext/thread-check.h>
#include <clap/ext/timer-support.h>
#include <clap/factory/preset-discovery.h>

#include <catch_amalgamated.hpp>

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

using plugin::clap::DsoRegistry;
using plugin::clap::Instance;
using plugin::clap::Lifecycle;
using plugin::clap::NoteDialect;
using plugin::clap::Role;
using NK = engine::notes::NoteKind;

namespace
{
namespace fs = std::filesystem;

constexpr clap_id kGain = 1;        // behaviour fixture Gain (0..2)
constexpr clap_id kVelocity = 5;    // behaviour fixture read-only parameter
constexpr clap_id kEffectGain = 42; // effect fixture Gain (0..100, stepped)
constexpr int kQueueCapacity = 512; // Instance::toAudio_ (SpscQueue<..., 512>)

// A unique per-test leaf directory under the test artifacts, removed by RAII. Never a shared temp root.
class UniqueTempDir
{
public:
    explicit UniqueTempDir(std::string_view tag)
    {
        static std::atomic<std::uint64_t> seq{0};
        const std::uint64_t id = seq.fetch_add(1, std::memory_order_relaxed);
        const std::string leaf = "cov1-clap-" + std::string(tag) + "-" + std::to_string(base::os::processId()) + "-" +
                                 std::to_string(id) + "-" + std::to_string(reinterpret_cast<std::uintptr_t>(this));
        path_ = fs::path(APP_ARTIFACT_DIR) / "cov1-clap-instance" / leaf;
        std::error_code ec;
        REQUIRE(fs::create_directories(path_, ec));
        REQUIRE(! ec);
    }
    ~UniqueTempDir()
    {
        std::error_code ec;
        fs::remove_all(path_, ec);
    }
    UniqueTempDir(const UniqueTempDir&) = delete;
    UniqueTempDir& operator=(const UniqueTempDir&) = delete;
    UniqueTempDir(UniqueTempDir&&) = delete;
    UniqueTempDir& operator=(UniqueTempDir&&) = delete;

    const fs::path& path() const noexcept { return path_; }

private:
    fs::path path_;
};

void writeTextFile(const fs::path& path, std::string_view text)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    REQUIRE(out.good());
    out.write(text.data(), static_cast<std::streamsize>(text.size()));
    out.flush();
    REQUIRE(out.good());
}

int countLogLines(const fs::path& path, const std::string& needle)
{
    std::ifstream in(path);
    REQUIRE(in.good());
    int count = 0;
    for (std::string line; std::getline(in, line);)
        count += line.find(needle) != std::string::npos ? 1 : 0;
    return count;
}

// RAII sink around the process logger so a failing assertion never leaves a dangling temp log sink or altered level.
class ScopedLogSink
{
public:
    ScopedLogSink(const fs::path& path, base::LogLevel level) : prevLevel_(base::Log::instance().level())
    {
        (void)base::Log::instance().drainRealtime();
        base::Log::instance().setLevel(level);
        REQUIRE(base::Log::instance().openFile(path.string()));
    }
    ~ScopedLogSink()
    {
        (void)base::Log::instance().drainRealtime();
        base::Log::instance().sync();
        base::Log::instance().setLevel(prevLevel_);
        base::Log::instance().closeFiles();
    }
    ScopedLogSink(const ScopedLogSink&) = delete;
    ScopedLogSink& operator=(const ScopedLogSink&) = delete;

    void flush() noexcept
    {
        (void)base::Log::instance().drainRealtime();
        base::Log::instance().sync();
    }

private:
    base::LogLevel prevLevel_;
};

// Keeps the effect fixture loaded and restores the two refusal flags it was asked to restore, whatever happens.
class EffectProbe
{
public:
    EffectProbe()
    {
        auto lib = base::os::DynLib::open(plugintest::effectFixture());
        REQUIRE(lib);
        lib_ = std::move(lib.value());
        const auto probeFn = lib_.function<ClapFixtureProbeFn>("clap_fixture_probe");
        REQUIRE(probeFn != nullptr);
        probe_ = probeFn();
        REQUIRE(probe_ != nullptr);
        savedRefuseStarts_ = probe_->refuseStarts.load();
        savedRefuseActivates_ = probe_->refuseActivates.load();
        wasActiveFlushes_ = probe_->activeFlushes.load();
        wasInactiveFlushes_ = probe_->inactiveFlushes.load();
        wasProcessCalls_ = probe_->processCalls.load();
        wasStarts_ = probe_->starts.load();
    }
    ~EffectProbe()
    {
        if (probe_ != nullptr)
        {
            probe_->refuseStarts.store(savedRefuseStarts_);
            probe_->refuseActivates.store(savedRefuseActivates_);
        }
    }
    EffectProbe(const EffectProbe&) = delete;
    EffectProbe& operator=(const EffectProbe&) = delete;

    ClapFixtureProbe* probe() const noexcept { return probe_; }
    int activeFlushes() const noexcept { return probe_->activeFlushes.load() - wasActiveFlushes_; }
    int inactiveFlushes() const noexcept { return probe_->inactiveFlushes.load() - wasInactiveFlushes_; }
    int processCalls() const noexcept { return probe_->processCalls.load() - wasProcessCalls_; }
    int starts() const noexcept { return probe_->starts.load() - wasStarts_; }

    void requestFlush()
    {
        const auto request = lib_.function<ClapFixtureRequestFlushFn>("clap_fixture_request_flush");
        REQUIRE(request != nullptr);
        request();
    }

private:
    base::os::DynLib lib_;
    ClapFixtureProbe* probe_ = nullptr;
    bool savedRefuseStarts_ = false;
    bool savedRefuseActivates_ = false;
    int wasActiveFlushes_ = 0;
    int wasInactiveFlushes_ = 0;
    int wasProcessCalls_ = 0;
    int wasStarts_ = 0;
};

// RAII reset of the behaviour fixture's shared introspect counters.
class BehaviourResetGuard
{
public:
    BehaviourResetGuard() noexcept = default;
    explicit BehaviourResetGuard(FixtureIntrospect& fx) noexcept : fx_(&fx) { fx_->reset(); }
    ~BehaviourResetGuard()
    {
        if (fx_ != nullptr)
            fx_->reset();
    }
    BehaviourResetGuard(const BehaviourResetGuard&) = delete;
    BehaviourResetGuard& operator=(const BehaviourResetGuard&) = delete;
    BehaviourResetGuard(BehaviourResetGuard&&) = delete;
    BehaviourResetGuard& operator=(BehaviourResetGuard&&) = delete;

    void bind(FixtureIntrospect& fx) noexcept
    {
        fx_ = &fx;
        fx_->reset();
    }

private:
    FixtureIntrospect* fx_ = nullptr;
};

std::unique_ptr<Instance> makeInstance(DsoRegistry& registry, const std::string& path, const char* id, Role role)
{
    auto created = Instance::create(registry, path, id, role);
    INFO("create " << path << " id=" << id << ": "
                   << (created ? std::string() : created.error().message + " " + created.error().detail));
    REQUIRE(created);
    return std::move(created.value());
}

std::unique_ptr<Instance> makeActivated(DsoRegistry& registry, const std::string& path, const char* id, Role role)
{
    auto inst = makeInstance(registry, path, id, role);
    REQUIRE(inst->activate(44100.0));
    return inst;
}

double pluginValue(Instance& inst, clap_id id)
{
    const auto* paramsExt = static_cast<const clap_plugin_params_t*>(inst.extension(CLAP_EXT_PARAMS));
    REQUIRE(paramsExt != nullptr);
    double value = 0.0;
    REQUIRE(paramsExt->get_value(inst.plugin(), id, &value));
    return value;
}

// The behaviour fixture, created (and, unless asked not to, activated) with its introspect counters reset by an
// RAII guard that resets them again on the way out.
struct BehaviourRig
{
    DsoRegistry reg;
    plugintest::AudioThread audio;
    std::unique_ptr<Instance> inst;
    FixtureIntrospect* fx = nullptr;
    engine::BlockContext ctx{};
    plugintest::Block out;
    BehaviourResetGuard guard;

    explicit BehaviourRig(const char* id = "test.synth.clap", bool activateNow = true)
    {
        inst = makeInstance(reg, plugintest::behaviourFixture(), id, Role::Instrument);
        fx = &plugintest::introspect(*inst);
        guard.bind(*fx);
        if (activateNow)
            REQUIRE(inst->activate(44100.0));
    }
    ~BehaviourRig()
    {
        if (inst != nullptr)
        {
            if (inst->active())
            {
                (void)stopAndDetach();
                inst->deactivate();
            }
            inst.reset();
        }
    }
    BehaviourRig(const BehaviourRig&) = delete;
    BehaviourRig& operator=(const BehaviourRig&) = delete;

    bool block(std::initializer_list<engine::notes::NoteEvent> events = {})
    {
        out = plugintest::Block{};
        audio.run(
            [&]
            {
                for (const auto& event : events)
                    inst->pushNote(event);
                out.wrote = inst->process(ctx, nullptr, nullptr, out.l.data(), out.r.data());
            });
        return out.wrote;
    }

    // The block that lets go of the audio thread, then stopped: true once detached.
    bool stopAndDetach()
    {
        for (int k = 0; k < 8 && ! inst->detach(); ++k)
            (void)block();
        return inst->detach();
    }
};

Instance::RtParamView sentinelView(int& token) noexcept
{
    Instance::RtParamView view{};
    view.cookie = &token;
    view.minValue = -7.0;
    view.maxValue = 9.0;
    view.defaultValue = 3.0;
    view.value = 42.0;
    view.flags = 99;
    return view;
}

bool sameRtView(const Instance::RtParamView& a, const Instance::RtParamView& b) noexcept
{
    return a.cookie == b.cookie && a.minValue == b.minValue && a.maxValue == b.maxValue &&
           a.defaultValue == b.defaultValue && a.value == b.value && a.flags == b.flags;
}

void fillEdits(Instance& inst, int count, double value)
{
    for (int i = 0; i < count; ++i)
        REQUIRE(inst.edit(kGain, value));
}

std::vector<std::byte> synthStateBytes(double gain)
{
    std::string bytes = "TSY1";
    const std::size_t at = bytes.size();
    bytes.resize(at + sizeof(gain));
    std::memcpy(bytes.data() + at, &gain, sizeof(gain));
    const auto* begin = reinterpret_cast<const std::byte*>(bytes.data());
    return {begin, begin + bytes.size()};
}

double gainInState(const std::vector<std::byte>& state)
{
    double gain = 0.0;
    if (state.size() != 4 + sizeof(gain) || std::memcmp(state.data(), "TSY1", 4) != 0)
        return -1.0;
    std::memcpy(&gain, state.data() + 4, sizeof(gain));
    return gain;
}

std::vector<std::byte> bytesOf(std::string_view text)
{
    const auto* begin = reinterpret_cast<const std::byte*>(text.data());
    return {begin, begin + text.size()};
}

std::string textOf(const std::vector<std::byte>& bytes)
{
    return {reinterpret_cast<const char*>(bytes.data()), bytes.size()};
}

Screen1Introspect& screenInfo(Instance& inst)
{
    auto* info = static_cast<Screen1Introspect*>(const_cast<void*>(inst.extension(SCREEN1_EXT_INTROSPECT)));
    REQUIRE(info != nullptr);
    return *info;
}

template <typename T> const T* hostExtension(const Instance& inst, const char* id)
{
    const clap_host_t* host = inst.host();
    REQUIRE(host != nullptr);
    REQUIRE(host->get_extension != nullptr);
    const auto* ext = static_cast<const T*>(host->get_extension(host, id));
    REQUIRE(ext != nullptr);
    return ext;
}
} // namespace

TEST_CASE("cov1.clap-instance.queue: toAudio_ capacity boundaries, rejected edits, busy load and the two-block drain",
          "[cov1][plugin]")
{
    const double nanValue = std::numeric_limits<double>::quiet_NaN();
    const double posInf = std::numeric_limits<double>::infinity();
    const double negInf = -posInf;

    SECTION("at 510 queued events setValue needs 3 slots and refuses without touching cache, serial or dirty")
    {
        plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.clap");
        FixtureIntrospect& fx = plugintest::introspect(*h.inst);
        BehaviourResetGuard guard(fx);
        fillEdits(*h.inst, kQueueCapacity - 2, 1.25); // 510 of 512 slots occupied
        REQUIRE(h.inst->editsPending());
        h.inst->clearDirty();
        const std::uint32_t serial = h.inst->paramsChanged();
        CHECK_FALSE(h.inst->setValue(kGain, 0.75));
        CHECK(h.inst->value(kGain) == Catch::Approx(1.25).margin(0.0));
        CHECK(h.inst->paramsChanged() == serial);
        CHECK_FALSE(h.inst->stateDirty());
        Instance::RtParamView mirror{};
        REQUIRE(h.inst->rtParam(kGain, mirror));
        CHECK(mirror.value == Catch::Approx(1.25).margin(0.0));
    }

    SECTION("at 511 queued events beginEdit needs 2 slots and refuses cleanly")
    {
        plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.clap");
        FixtureIntrospect& fx = plugintest::introspect(*h.inst);
        BehaviourResetGuard guard(fx);
        fillEdits(*h.inst, kQueueCapacity - 1, 1.25); // 511 of 512
        h.inst->clearDirty();
        const std::uint32_t serial = h.inst->paramsChanged();
        CHECK_FALSE(h.inst->beginEdit(kGain));
        CHECK(h.inst->value(kGain) == Catch::Approx(1.25).margin(0.0));
        CHECK(h.inst->paramsChanged() == serial);
        CHECK_FALSE(h.inst->stateDirty());
    }

    SECTION("at 512 queued events edit and endEdit refuse, leaving value, rtParam mirror, serial and dirty untouched")
    {
        plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.clap");
        FixtureIntrospect& fx = plugintest::introspect(*h.inst);
        BehaviourResetGuard guard(fx);
        fillEdits(*h.inst, kQueueCapacity - 1, 0.5);
        REQUIRE(h.inst->edit(kGain, 1.5)); // the 512th and last slot
        REQUIRE(h.inst->editsPending());
        h.inst->clearDirty();
        const std::uint32_t serial = h.inst->paramsChanged();
        Instance::RtParamView mirror{};
        REQUIRE(h.inst->rtParam(kGain, mirror));
        CHECK(mirror.value == Catch::Approx(1.5).margin(0.0));

        CHECK_FALSE(h.inst->edit(kGain, 0.25));
        CHECK_FALSE(h.inst->endEdit(kGain));
        CHECK_FALSE(h.inst->beginEdit(kGain));
        CHECK_FALSE(h.inst->setValue(kGain, 0.25));

        CHECK(h.inst->value(kGain) == Catch::Approx(1.5).margin(0.0));
        Instance::RtParamView mirrorAfter{};
        REQUIRE(h.inst->rtParam(kGain, mirrorAfter));
        CHECK(mirrorAfter.value == Catch::Approx(1.5).margin(0.0));
        CHECK(mirrorAfter.cookie == mirror.cookie);
        CHECK(h.inst->paramsChanged() == serial);
        CHECK_FALSE(h.inst->stateDirty());
    }

    SECTION("non-finite, unknown and read-only edits are all rejected before anything is queued")
    {
        plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.clap");
        FixtureIntrospect& fx = plugintest::introspect(*h.inst);
        BehaviourResetGuard guard(fx);
        h.inst->clearDirty();
        const std::uint32_t serial = h.inst->paramsChanged();

        for (const double bad : {nanValue, posInf, negInf})
        {
            CAPTURE(bad);
            CHECK_FALSE(h.inst->edit(kGain, bad));
            CHECK_FALSE(h.inst->setValue(kGain, bad));
        }
        CHECK_FALSE(h.inst->edit(999, 1.0));
        CHECK_FALSE(h.inst->edit(kVelocity, 1.0));
        CHECK_FALSE(h.inst->beginEdit(999));
        CHECK_FALSE(h.inst->beginEdit(kVelocity));
        CHECK_FALSE(h.inst->endEdit(999));
        CHECK_FALSE(h.inst->endEdit(kVelocity));
        CHECK_FALSE(h.inst->setValue(999, 0.5));
        CHECK_FALSE(h.inst->setValue(kVelocity, 0.5));

        CHECK(h.inst->value(kGain) == Catch::Approx(1.0).margin(0.0));
        CHECK(h.inst->paramsChanged() == serial);
        CHECK_FALSE(h.inst->stateDirty());
        CHECK_FALSE(h.inst->editsPending());
        CHECK(fx.paramValues.load() == 0);
    }

    SECTION("an active params-v1 loadState with more entries than free slots fails with 'The plug-in is busy'")
    {
        plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.clap");
        FixtureIntrospect& fx = plugintest::introspect(*h.inst);
        BehaviourResetGuard guard(fx);
        fillEdits(*h.inst, kQueueCapacity - 2, 1.25); // 2 slots free, the load wants 3
        h.inst->clearDirty();
        const std::uint32_t serial = h.inst->paramsChanged();
        const auto loaded = h.inst->loadState(bytesOf("params-v1:[[1, 0.5], [1, 0.75], [1, 1.0]]"));
        CHECK_FALSE(loaded.ok());
        CHECK(loaded.error().message == "The plug-in is busy");
        CHECK(h.inst->value(kGain) == Catch::Approx(1.25).margin(0.0));
        CHECK(h.inst->paramsChanged() == serial);
        CHECK_FALSE(h.inst->stateDirty());
    }

    SECTION("512 queued events drain across two 256-event blocks and land on the final value")
    {
        plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.clap");
        FixtureIntrospect& fx = plugintest::introspect(*h.inst);
        BehaviourResetGuard guard(fx);
        for (int i = 0; i < kQueueCapacity; ++i)
            REQUIRE(h.inst->edit(kGain, i == kQueueCapacity - 1 ? 1.75 : 0.5));
        REQUIRE(h.inst->editsPending());

        h.block();
        CHECK(fx.paramValues.load() == static_cast<int>(plugin::clap::InputEvents::kCapacity));
        CHECK(h.inst->editsPending()); // the other half is still queued

        h.block();
        CHECK(fx.paramValues.load() == kQueueCapacity);
        CHECK_FALSE(h.inst->editsPending());
        CHECK_FALSE(h.inst->editsUndelivered());
        CHECK(pluginValue(*h.inst, kGain) == Catch::Approx(1.75).margin(0.0));
        CHECK(h.inst->value(kGain) == Catch::Approx(1.75).margin(0.0));
        CHECK(h.inst->droppedEvents() == 0);
    }
}

TEST_CASE("cov1.clap-instance.lifecycle: activate/deactivate/detach coherence and rtParam refusals", "[cov1][plugin]")
{
    SECTION("deactivate before activate is a safe no-op")
    {
        BehaviourRig rig("test.synth.clap", false);
        CHECK(rig.inst->lifecycle() == Lifecycle::Inited);
        CHECK(rig.fx->activates.load() == 0);
        rig.inst->deactivate();
        CHECK_FALSE(rig.inst->active());
        CHECK(rig.fx->deactivates.load() == 0);
        CHECK(rig.inst->lifecycle() == Lifecycle::Inited);
        REQUIRE(rig.inst->activate(44100.0));
        CHECK(rig.fx->activates.load() == 1);
    }

    SECTION("a second activate while Idle succeeds without re-calling the plug-in's activate")
    {
        BehaviourRig rig;
        CHECK(rig.fx->activates.load() == 1);
        REQUIRE(rig.inst->activate(44100.0));
        CHECK(rig.fx->activates.load() == 1);
        CHECK(rig.inst->lifecycle() == Lifecycle::Activated);
        CHECK(rig.inst->active());
    }

    SECTION("rtParam with an unknown id leaves the output view untouched")
    {
        BehaviourRig rig;
        int token = 0;
        Instance::RtParamView view = sentinelView(token);
        const Instance::RtParamView expected = view;
        CHECK_FALSE(rig.inst->rtParam(999, view));
        CHECK(sameRtView(view, expected));
        CHECK_FALSE(rig.inst->rtParam(0, view));
        CHECK(sameRtView(view, expected));
    }

    SECTION("detach drops its notes and blocks rtParam; activate while Detached re-attaches without a second activate")
    {
        BehaviourRig rig;
        int token = 0;
        Instance::RtParamView known{};
        REQUIRE(rig.inst->rtParam(kGain, known));
        CHECK(known.value == Catch::Approx(1.0).margin(0.0));

        REQUIRE(rig.block({plugintest::note(NK::On, 0, 60, 127, 7)}));
        CHECK(rig.fx->noteOns.load() == 1);
        CHECK(rig.stopAndDetach());
        CHECK(rig.inst->detach());
        CHECK_FALSE(rig.inst->processingNow());

        Instance::RtParamView view = sentinelView(token);
        const Instance::RtParamView expected = view;
        CHECK_FALSE(rig.inst->rtParam(kGain, view));
        CHECK(sameRtView(view, expected));

        const std::uint64_t droppedBefore = rig.inst->droppedEvents();
        CHECK_FALSE(rig.block({plugintest::note(NK::On, 0, 62, 127, 8)}));
        CHECK(rig.fx->noteOns.load() == 1); // dropped: never reached the plug-in
        CHECK(rig.inst->droppedEvents() > droppedBefore);

        const int activates = rig.fx->activates.load();
        REQUIRE(rig.inst->activate(44100.0)); // active but Detached: re-attaches only
        CHECK(rig.fx->activates.load() == activates);
        Instance::RtParamView back{};
        REQUIRE(rig.inst->rtParam(kGain, back));

        REQUIRE(rig.block({plugintest::note(NK::On, 0, 62, 127, 9)}));
        CHECK(rig.fx->noteOns.load() == 2);
        CHECK(rig.fx->wrongThread.load() == 0);
    }

    SECTION("a clean stop-and-detach followed by a double deactivate")
    {
        BehaviourRig rig;
        REQUIRE(rig.block({plugintest::note(NK::On, 0, 60, 127, 1)}));
        CHECK(rig.inst->processingNow());
        CHECK(rig.stopAndDetach());
        CHECK(rig.fx->stops.load() == 1);

        rig.inst->deactivate();
        CHECK(rig.fx->deactivates.load() == 1);
        CHECK_FALSE(rig.inst->active());
        CHECK(rig.inst->lifecycle() == Lifecycle::Inited);

        rig.inst->deactivate(); // again: nothing happens
        CHECK(rig.fx->deactivates.load() == 1);

        REQUIRE(rig.inst->activate(44100.0));
        CHECK(rig.fx->activates.load() == 2);
        CHECK(rig.fx->wrongThread.load() == 0);
        CHECK(rig.inst->hostThreadViolations() == 0);
        CHECK(rig.inst->pluginThreadViolations() == 0);
    }
}

TEST_CASE("cov1.clap-instance.probe: refused activates and starts, and an inactive request_flush", "[cov1][plugin]")
{
    SECTION("refuseActivates fails activate cleanly and succeeds once cleared")
    {
        EffectProbe probe;
        probe.probe()->refuseActivates = true;
        DsoRegistry reg;
        auto inst = makeInstance(reg, plugintest::effectFixture(), "test.instrument", Role::Instrument);
        const auto failed = inst->activate(44100.0);
        CHECK_FALSE(failed.ok());
        CHECK(failed.error().message == "The plug-in could not start its audio");
        CHECK_FALSE(inst->active());
        CHECK(inst->lifecycle() == Lifecycle::Inited);

        probe.probe()->refuseActivates = false;
        REQUIRE(inst->activate(44100.0));
        CHECK(inst->active());
        inst->deactivate();
        CHECK_FALSE(inst->active());
    }

    SECTION("refuseStarts: startRefused, the edit arrives through the active flush, idle logs once, re-activate clears")
    {
        EffectProbe probe;
        UniqueTempDir logDir("refuse-starts");
        const fs::path logPath = logDir.path() / "refuse-starts.log";
        probe.probe()->refuseStarts = true;
        DsoRegistry reg;
        plugintest::AudioThread audio;
        engine::BlockContext ctx{};
        auto inst = makeActivated(reg, plugintest::effectFixture(), "test.instrument", Role::Instrument);

        {
            ScopedLogSink logSink(logPath, base::LogLevel::Info);
            REQUIRE(inst->setValue(kEffectGain, 60.0));
            plugintest::Block out;
            bool wrote = true;
            audio.run(
                [&]
                {
                    inst->pushNote(plugintest::note(NK::On, 0, 60, 127, 1));
                    wrote = inst->process(ctx, nullptr, nullptr, out.l.data(), out.r.data());
                });
            CHECK_FALSE(wrote);                // it could not start: silent
            CHECK(inst->startRefused());       // ... recorded until the next activation
            CHECK(probe.activeFlushes() >= 1); // the queued edit was delivered by flushInstead()
            CHECK(probe.processCalls() == 0);  // process() itself never ran
            CHECK(probe.starts() == 0);
            CHECK(pluginValue(*inst, kEffectGain) == Catch::Approx(60.0).margin(0.0));

            inst->idle(0);
            inst->idle(1);
            inst->idle(2);
            CHECK(inst->startRefused());
            logSink.flush();
        }
        CHECK(countLogLines(logPath, "cannot start processing") == 1);

        probe.probe()->refuseStarts = false;
        inst->deactivate();
        REQUIRE(inst->activate(44100.0));
        CHECK_FALSE(inst->startRefused()); // a new activation may start again

        plugintest::Block out;
        bool wrote = false;
        audio.run(
            [&]
            {
                inst->pushNote(plugintest::note(NK::On, 0, 60, 127, 2));
                wrote = inst->process(ctx, nullptr, nullptr, out.l.data(), out.r.data());
            });
        CHECK(wrote);
        CHECK(probe.starts() == 1);
        CHECK(probe.processCalls() == 1);
        inst->deactivate();
    }

    SECTION("an inactive instance's clap_fixture_request_flush is executed by idle(0) on the main thread")
    {
        EffectProbe probe;
        DsoRegistry reg;
        auto inst = makeInstance(reg, plugintest::effectFixture(), "test.instrument", Role::Instrument);
        CHECK_FALSE(inst->active());
        CHECK(probe.inactiveFlushes() == 0);

        probe.requestFlush();
        CHECK(probe.inactiveFlushes() == 0); // not yet: idle() is the pump

        inst->idle(0);
        CHECK(probe.inactiveFlushes() == 1);
        inst->idle(1);
        CHECK(probe.inactiveFlushes() == 1); // once
    }
}

TEST_CASE("cov1.clap-instance.create: missing files, unknown ids, roles and note-port routing", "[cov1][plugin]")
{
    SECTION("a missing file and an unknown id fail with their own messages")
    {
        DsoRegistry reg;
        auto missing = Instance::create(reg, plugintest::fixture("no-such.clap"), "", Role::Instrument);
        CHECK_FALSE(missing.ok());
        CHECK_FALSE(missing.error().message.empty());

        auto unknown = Instance::create(reg, plugintest::behaviourFixture(), "test.nothing", Role::Instrument);
        CHECK_FALSE(unknown.ok());
        CHECK(unknown.error().message == "The plug-in is not in this file");
    }

    SECTION("an empty pluginId picks the first descriptor, test.synth.clap")
    {
        DsoRegistry reg;
        auto inst = makeInstance(reg, plugintest::behaviourFixture(), "", Role::Instrument);
        CHECK(inst->info().id == "test.synth.clap");
        REQUIRE(inst->activate(44100.0));
        inst->deactivate();
    }

    SECTION("Role::Effect rejects an instrument and a surround effect")
    {
        DsoRegistry reg;
        auto instrument = Instance::create(reg, plugintest::effectFixture(), "test.instrument", Role::Effect);
        CHECK_FALSE(instrument.ok());
        CHECK(instrument.error().message == "Not an audio effect");

        auto surround = Instance::create(reg, plugintest::effectFixture(), "test.unsupported", Role::Effect);
        CHECK_FALSE(surround.ok());
        CHECK(surround.error().message == "The plug-in needs a mono or stereo main output");
    }

    SECTION("an instrument hosted from test.stereo gets a zeroed main input")
    {
        DsoRegistry reg;
        plugintest::AudioThread audio;
        engine::BlockContext ctx{};
        auto inst = makeActivated(reg, plugintest::effectFixture(), "test.stereo", Role::Instrument);
        CHECK(inst->ports().inChannels == 0);
        CHECK(inst->ports().mainIn == -1);
        CHECK(inst->ports().outChannels == 2);
        REQUIRE(inst->setValue(kEffectGain, 50.0)); // wakes the block below

        plugintest::Block in;
        plugintest::Block out;
        in.l.fill(0.75f);
        in.r.fill(-0.25f);
        out.l.fill(9.0f);
        out.r.fill(9.0f);
        bool wrote = true;
        audio.run([&] { wrote = inst->process(ctx, in.l.data(), in.r.data(), out.l.data(), out.r.data()); });
        // EffectFixture::applyGain returns CLAP_PROCESS_ERROR when in.constant_mask is set (confirming the host
        // zeroed and flagged the input port silent rather than forwarding the caller's non-zero buffers).
        CHECK_FALSE(wrote);
        CHECK(inst->processErrors() == 1);
        CHECK(inst->restartPending());
        for (std::size_t i = 0; i < out.l.size(); ++i)
        {
            CHECK(out.l[i] == 9.0f);
            CHECK(out.r[i] == 9.0f);
        }
        inst->deactivate();
    }

    SECTION("test.synth.midipref speaks CLAP (and also accepts MIDI); test.synth.port2 routes to port 1, CLAP only")
    {
        {
            BehaviourRig rig("test.synth.midipref");
            CHECK(rig.inst->noteDialect() == NoteDialect::Clap);
            CHECK(rig.inst->acceptsMidi());
            REQUIRE(rig.block({plugintest::note(NK::On, 0, 60, 100, 1)}));
            CHECK(rig.fx->noteOns.load() == 1);
            CHECK(rig.fx->midiNoteOns.load() == 0);
            CHECK(rig.fx->lastNotePort.load() == 0);
        }
        {
            BehaviourRig rig("test.synth.port2");
            CHECK(rig.inst->noteDialect() == NoteDialect::Clap);
            CHECK_FALSE(rig.inst->acceptsMidi());
            REQUIRE(rig.block({plugintest::note(NK::On, 0, 60, 100, 1)}));
            CHECK(rig.fx->noteOns.load() == 1);
            CHECK(rig.fx->midiNoteOns.load() == 0);
            CHECK(rig.fx->lastNotePort.load() == 1); // port 1: port 0 is MIDI-only
            REQUIRE(rig.block({plugintest::note(NK::Off, 0, 60, 0, 1)}));
            CHECK(rig.fx->lastOffPort.load() == 1);
        }
    }
}

TEST_CASE("cov1.clap-instance.delay: a plug-in with no params/state/preset/render/timer/note-ports extensions",
          "[cov1][plugin]")
{
    DsoRegistry reg;
    auto inst = makeActivated(reg, plugintest::fixture("clap_delay_fixture.clap"), "test.delay", Role::Effect);

    CHECK(inst->latency() == 100);
    CHECK(inst->params().empty());
    CHECK(inst->param(1) == nullptr);
    CHECK(inst->value(1) == 0.0);
    CHECK(inst->noteDialect() == NoteDialect::None);
    CHECK_FALSE(inst->acceptsMidi());
    CHECK_FALSE(inst->canLoadPresets());

    // No extensions beyond audio ports and latency.
    CHECK(inst->extension(CLAP_EXT_PARAMS) == nullptr);
    CHECK(inst->extension(CLAP_EXT_STATE) == nullptr);
    CHECK(inst->extension(CLAP_EXT_PRESET_LOAD) == nullptr);
    CHECK(inst->extension(CLAP_EXT_RENDER) == nullptr);
    CHECK(inst->extension(CLAP_EXT_TIMER_SUPPORT) == nullptr);
    CHECK(inst->extension(CLAP_EXT_NOTE_PORTS) == nullptr);

    // valueText falls back to the host's %.2f.
    CHECK(inst->valueText(1, 0.5) == "0.50");
    CHECK(inst->valueText(999, 1.25) == "1.25");

    const auto saved = inst->saveState();
    CHECK_FALSE(saved.ok());
    CHECK(saved.error().message == "The plug-in cannot save its state");

    const auto settled = inst->saveSettledState(999999); // no clap.state: the params fallback, which also fails
    CHECK_FALSE(settled.ok());
    CHECK(settled.error().message == "The plug-in cannot save its state");

    const auto loadedBinary = inst->loadState(synthStateBytes(0.5));
    CHECK_FALSE(loadedBinary.ok());
    CHECK(loadedBinary.error().message == "The plug-in cannot load a state");

    const auto loadedParams = inst->loadState(bytesOf("params-v1:[[1, 0.5]]"));
    CHECK_FALSE(loadedParams.ok());
    CHECK(loadedParams.error().message == "The plug-in cannot load a state");

    const auto loadedPreset = inst->loadPreset(CLAP_PRESET_DISCOVERY_LOCATION_FILE, "whatever.tsyp", "");
    CHECK_FALSE(loadedPreset.ok());
    CHECK(loadedPreset.error().message == "The plug-in cannot load presets");

    CHECK_FALSE(inst->setOfflineRender(true));
    CHECK_FALSE(inst->setOfflineRender(false));

    CHECK_FALSE(inst->beginEdit(1));
    CHECK_FALSE(inst->edit(1, 1.0));
    CHECK_FALSE(inst->endEdit(1));
    CHECK_FALSE(inst->setValue(1, 1.0));

    std::vector<double> values{9.0, 9.0};
    inst->pluginValues(values);
    CHECK(values.empty());

    const std::array<double, 1> oneValue{0.5};
    CHECK(inst->adoptPluginValues(oneValue) == 0); // size guard: 1 != 0 parameters
    const std::array<double, 0> noValues{};
    CHECK(inst->adoptPluginValues(noValues) == 0); // size matches, but there is no get_value

    inst->idle(1000); // no timer extension: a safe no-op
    CHECK(inst->hostThreadViolations() == 0);
    CHECK(inst->pluginThreadViolations() == 0);
    inst->deactivate();
}

TEST_CASE("cov1.clap-instance.settled: saveSettledState and saveThroughCopy", "[cov1][plugin]")
{
    SECTION("detached with 512 undelivered edits: settled at once through a copy, live dirty preserved, then delivered")
    {
        plugintest::Hosted h(plugintest::behaviourFixture(), "test.synth.clap");
        FixtureIntrospect& fx = plugintest::introspect(*h.inst);
        BehaviourResetGuard guard(fx);
        h.inst->clearDirty();
        for (int i = 0; i < kQueueCapacity; ++i)
            REQUIRE(h.inst->edit(kGain, i == kQueueCapacity - 1 ? 1.75 : 0.5));
        REQUIRE(h.inst->editsUndelivered());
        CHECK(h.inst->stateDirty());
        CHECK(h.inst->value(kGain) == Catch::Approx(1.75).margin(0.0));

        REQUIRE(h.inst->detach()); // Idle -> Detached at once: nothing can render the edits away
        // 999999 ms is clamped away by the Detached check: no waiting happens here.
        const auto settled = h.inst->saveSettledState(999999);
        REQUIRE(settled.ok());
        // The copy took the live state (gain 1.0) and then >256 undelivered edits in InputEvents-sized batches.
        CHECK(gainInState(settled.value()) == Catch::Approx(1.75).margin(0.0));
        CHECK(h.inst->stateDirty()); // the live plug-in still has not taken them
        CHECK(h.inst->editsUndelivered());

        h.inst->attach();
        h.block();
        CHECK(h.inst->editsUndelivered()); // 256 delivered, 256 to go
        CHECK(h.inst->editsPending());
        h.block();
        CHECK_FALSE(h.inst->editsUndelivered());
        CHECK_FALSE(h.inst->editsPending());

        const auto settledLive = h.inst->saveState();
        REQUIRE(settledLive.ok());
        CHECK(gainInState(settledLive.value()) == Catch::Approx(1.75).margin(0.0));
        CHECK_FALSE(h.inst->stateDirty()); // now delivered: the save clears the flag
        CHECK(pluginValue(*h.inst, kGain) == Catch::Approx(1.75).margin(0.0));
    }

    SECTION("a binary loadState while Running (processing) returns the busy error and changes nothing")
    {
        BehaviourRig rig;
        REQUIRE(rig.block({plugintest::note(NK::On, 0, 60, 127, 1)}));
        REQUIRE(rig.inst->processingNow());
        const auto loaded = rig.inst->loadState(synthStateBytes(0.25));
        CHECK_FALSE(loaded.ok());
        CHECK(loaded.error().message == "The plug-in is busy processing audio");
        CHECK(rig.inst->value(kGain) == Catch::Approx(1.0).margin(0.0));
        CHECK(rig.stopAndDetach());
    }

    SECTION("an inactive test.instrument loadParamsState with 270 entries flushes in InputEvents::kCapacity chunks")
    {
        EffectProbe probe;
        DsoRegistry reg;
        auto inst = makeInstance(reg, plugintest::effectFixture(), "test.instrument", Role::Instrument);
        constexpr int kEntries = static_cast<int>(plugin::clap::InputEvents::kCapacity) + 14; // 270
        std::string text = "params-v1:[";
        for (int i = 0; i < kEntries; ++i)
        {
            if (i != 0)
                text += ", ";
            text += "[42, ";
            text += std::to_string(i == kEntries - 1 ? 77 : i % 100);
            text += "]";
        }
        text += "]";
        REQUIRE(inst->loadState(bytesOf(text)));
        CHECK(probe.inactiveFlushes() == 2); // 256 + 14
        CHECK(pluginValue(*inst, kEffectGain) == Catch::Approx(77.0).margin(0.0));
        CHECK(inst->value(kEffectGain) == Catch::Approx(77.0).margin(0.0));
        CHECK_FALSE(inst->stateDirty());
    }

    SECTION("saveSettledState on a plug-in without clap.state falls back to params-v1")
    {
        DsoRegistry reg;
        auto inst = makeInstance(reg, plugintest::effectFixture(), "test.instrument", Role::Instrument);
        REQUIRE(inst->setValue(kEffectGain, 80.0));
        const auto settled = inst->saveSettledState(999999);
        REQUIRE(settled.ok());
        CHECK(textOf(settled.value()) == "params-v1:[[42, 80.0]]");
        CHECK_FALSE(inst->stateDirty());
    }

    SECTION("test.screen12: read-only param 17 stays out of the state, adoptPluginValues honours its size guard")
    {
        plugintest::Hosted h(plugintest::fixture("clap_screen1_fixture.clap"), "test.screen12");
        Screen1Introspect& info = screenInfo(*h.inst);
        info.reset();

        const auto saved = h.inst->saveState();
        REQUIRE(saved.ok());
        CHECK(textOf(saved.value()) ==
              "params-v1:[[10, 0.5], [11, 0.25], [12, 1.0], [13, 0.0], [14, 0.80000000000000004], [15, 0.0], "
              "[16, 0.10000000000000001]]");
        CHECK(textOf(saved.value()).find("[17,") == std::string::npos);

        const std::array<double, 2> wrongSize{0.1, 0.2};
        CHECK(h.inst->adoptPluginValues(wrongSize) == 0);
        CHECK(h.inst->value(10) == Catch::Approx(0.5).margin(0.0));
        CHECK(h.inst->value(17) == Catch::Approx(0.0).margin(0.0));

        std::vector<double> before;
        h.inst->pluginValues(before);
        REQUIRE(before.size() == static_cast<std::size_t>(Screen1Introspect::kParams));
        CHECK(h.inst->adoptPluginValues(before) == 0); // unchanged values: nothing taken in

        // The plug-in moves Cutoff (10) and its read-only Meter (17) on its own screen.
        info.values[0] = 0.9;
        info.values[7] = 0.9;
        CHECK(h.inst->adoptPluginValues(before) == 2);
        CHECK(h.inst->value(10) == Catch::Approx(0.9).margin(0.0));
        CHECK(h.inst->value(17) == Catch::Approx(0.9).margin(0.0)); // read-only: cache only, nothing sent
        CHECK(h.inst->editsPending());                              // Cutoff queued for the plug-in

        h.block();
        CHECK_FALSE(h.inst->editsPending());
        const auto after = h.inst->saveState();
        REQUIRE(after.ok());
        CHECK(textOf(after.value()).find("[17,") == std::string::npos);

        plugin::clap::PluginScreen screen(*h.inst);
        CHECK(screen.version() == 2); // /2 preferred over /1 on test.screen12
    }
}

TEST_CASE("cov1.clap-instance.screen-selection: PluginScreen takes /2 when present, /1 otherwise", "[cov1][plugin]")
{
    {
        plugintest::Hosted h(plugintest::fixture("clap_screen1_fixture.clap"), "test.screen12");
        Screen1Introspect& info = screenInfo(*h.inst);
        info.reset();
        plugin::clap::PluginScreen screen(*h.inst);
        CHECK(screen.available());
        CHECK(screen.version() == 2);
        REQUIRE(screen.open());
        REQUIRE(screen.frame(0).size() == 1);
        CHECK(info.renders2.load() == 1);
        CHECK(info.renders.load() == 0);
        screen.close();
    }
    {
        plugintest::Hosted h(plugintest::fixture("clap_screen1_fixture.clap"), "test.screen1");
        Screen1Introspect& info = screenInfo(*h.inst);
        info.reset();
        plugin::clap::PluginScreen screen(*h.inst);
        CHECK(screen.available());
        CHECK(screen.version() == 1);
        REQUIRE(screen.open());
        REQUIRE(screen.frame(0).size() == 1);
        CHECK(info.renders.load() == 1);
        CHECK(info.renders2.load() == 0);
        screen.close();
    }
}

TEST_CASE("cov1.clap-instance.offline: setOfflineRender before and after activate, allocation counted offline",
          "[cov1][plugin]")
{
    BehaviourRig rig("test.synth.clap", false);

    CHECK(rig.inst->setOfflineRender(true)); // before activate: the host records the mode
    CHECK(rig.fx->renderMode.load() == CLAP_RENDER_OFFLINE);
    REQUIRE(rig.inst->activate(44100.0));
    CHECK(rig.inst->setOfflineRender(true)); // after activate: still accepted, still offline in the plug-in
    CHECK(rig.fx->renderMode.load() == CLAP_RENDER_OFFLINE);
    CHECK(rig.fx->renderSetsOffMain.load() == 0);

    rig.fx->allocateInProcess = true;
    REQUIRE(rig.block({plugintest::note(NK::On, 0, 60, 127, 1)}));
    CHECK(rig.fx->offlineAllocations.load() == 1);
    CHECK(rig.fx->liveAllocations.load() == 0);
    rig.fx->allocateInProcess = false;

    CHECK(rig.inst->setOfflineRender(false));
    CHECK(rig.fx->renderMode.load() == CLAP_RENDER_REALTIME);
    CHECK(rig.inst->hostThreadViolations() == 0);
}

TEST_CASE("cov1.clap-instance.presets: loadPreset errors, the running busy error, and the valid paths",
          "[cov1][plugin]")
{
    UniqueTempDir dir("preset-errors");
    const fs::path validPath = dir.path() / "gain.tsyp";
    const fs::path noGainPath = dir.path() / "nogain.tsyp";
    const fs::path missingPath = dir.path() / "missing.tsyp";
    writeTextFile(validPath, "gain=1.75\n");
    writeTextFile(noGainPath, "name=NoGain\n");

    SECTION("behaviour fixture: unsupported kind, missing file, missing gain, busy while running, then valid")
    {
        BehaviourRig rig;
        CHECK(rig.inst->canLoadPresets());

        const auto wrongKind = rig.inst->loadPreset(CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, "", "pad");
        CHECK_FALSE(wrongKind.ok());
        CHECK(wrongKind.error().message == "The plug-in could not load the preset");

        const auto missing = rig.inst->loadPreset(CLAP_PRESET_DISCOVERY_LOCATION_FILE, missingPath.string(), "");
        CHECK_FALSE(missing.ok());
        CHECK(missing.error().message == "The plug-in could not load the preset");

        const auto noGain = rig.inst->loadPreset(CLAP_PRESET_DISCOVERY_LOCATION_FILE, noGainPath.string(), "");
        CHECK_FALSE(noGain.ok());
        CHECK(noGain.error().message == "The plug-in could not load the preset");
        CHECK(rig.inst->value(kGain) == Catch::Approx(1.0).margin(0.0));

        REQUIRE(rig.block({plugintest::note(NK::On, 0, 60, 127, 1)}));
        REQUIRE(rig.inst->processingNow());
        const auto busy = rig.inst->loadPreset(CLAP_PRESET_DISCOVERY_LOCATION_FILE, validPath.string(), "");
        CHECK_FALSE(busy.ok());
        CHECK(busy.error().message == "The plug-in is busy processing audio");

        CHECK(rig.stopAndDetach());
        rig.inst->attach();
        rig.inst->clearDirty();
        CHECK_FALSE(rig.inst->takePresetLoaded());
        const auto loaded = rig.inst->loadPreset(CLAP_PRESET_DISCOVERY_LOCATION_FILE, validPath.string(), "");
        REQUIRE(loaded.ok());
        CHECK(rig.inst->value(kGain) == Catch::Approx(1.75).margin(0.0));
        CHECK(rig.inst->stateDirty());
        CHECK(rig.inst->wakePending());
        CHECK(rig.inst->takePresetLoaded());
        CHECK_FALSE(rig.inst->takePresetLoaded());
        CHECK(rig.fx->wrongThread.load() == 0);
        CHECK(rig.inst->hostThreadViolations() == 0);
    }

    SECTION("example synth: an unknown preset key fails and 'lead' succeeds")
    {
        plugintest::Hosted h(plugintest::exampleSynth(), sp16example::kPluginId);
        h.inst->clearDirty();
        const auto unknown = h.inst->loadPreset(CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, "", "nope");
        CHECK_FALSE(unknown.ok());
        CHECK(unknown.error().message == "The plug-in could not load the preset");
        CHECK_FALSE(h.inst->takePresetLoaded());

        const auto lead = h.inst->loadPreset(CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, "", "lead");
        REQUIRE(lead.ok());
        CHECK(h.inst->value(sp16example::Wave) == Catch::Approx(1.0).margin(0.0));
        CHECK(h.inst->value(sp16example::Cutoff) == Catch::Approx(9000.0).margin(0.0));
        CHECK(h.inst->value(sp16example::Octave) == Catch::Approx(1.0).margin(0.0));
        CHECK(h.inst->stateDirty());
        CHECK(h.inst->takePresetLoaded());
        CHECK(h.inst->hostThreadViolations() == 0);
        CHECK(h.inst->pluginThreadViolations() == 0);
    }
}

TEST_CASE("cov1.clap-instance.resume-gestures: an open gesture survives requestRestart with no unmatched end",
          "[cov1][plugin]")
{
    BehaviourRig rig;
    REQUIRE(rig.inst->beginEdit(kGain));
    REQUIRE(rig.inst->edit(kGain, 0.5));
    REQUIRE(rig.block({plugintest::note(NK::On, 0, 60, 127, 1)}));
    CHECK(rig.fx->gestures.load() == 1); // the GESTURE_BEGIN, still open

    rig.inst->requestRestart();
    rig.inst->idle(0);
    CHECK(rig.inst->restartPending());
    rig.block(); // the detach/fade block lets the restart proceed
    rig.inst->idle(1);
    REQUIRE(rig.inst->restarts() == 1);
    CHECK_FALSE(rig.inst->restartPending());

    REQUIRE(rig.inst->edit(kGain, 0.75));
    REQUIRE(rig.inst->endEdit(kGain));
    rig.block();
    CHECK(rig.fx->unmatchedGestureEnds.load() == 0);
    CHECK(rig.fx->gestures.load() == 3); // begin, resumed begin, end
    CHECK(rig.fx->wrongThread.load() == 0);
    CHECK(rig.inst->hostThreadViolations() == 0);
}

TEST_CASE("cov1.clap-instance.host-extensions: get_extension, thread-check and every host callback exercised",
          "[cov1][plugin]")
{
    // Warm up the singleton on the main thread so cold-start Log::Log() fallbackPath_ allocation never fires on RT.
    (void)base::Log::instance();
    BehaviourRig rig;
    const clap_host_t* host = rig.inst->host();
    REQUIRE(host != nullptr);
    REQUIRE(host->get_extension != nullptr);

    // get_extension: nullptr and unknown ids are null; known ids are not.
    CHECK(host->get_extension(host, nullptr) == nullptr);
    CHECK(host->get_extension(host, "clap.cov1-unknown/9") == nullptr);
    CHECK(rig.inst->extension("org.cov1.unknown") == nullptr);
    const auto* threadCheck = hostExtension<clap_host_thread_check_t>(*rig.inst, CLAP_EXT_THREAD_CHECK);
    const auto* logExt = hostExtension<clap_host_log_t>(*rig.inst, CLAP_EXT_LOG);
    const auto* audioPorts = hostExtension<clap_host_audio_ports_t>(*rig.inst, CLAP_EXT_AUDIO_PORTS);
    const auto* notePorts = hostExtension<clap_host_note_ports_t>(*rig.inst, CLAP_EXT_NOTE_PORTS);
    const auto* hostParams = hostExtension<clap_host_params_t>(*rig.inst, CLAP_EXT_PARAMS);
    const auto* tail = hostExtension<clap_host_tail_t>(*rig.inst, CLAP_EXT_TAIL);
    const auto* remote = hostExtension<clap_host_remote_controls_t>(*rig.inst, CLAP_EXT_REMOTE_CONTROLS);
    const auto* presets = hostExtension<clap_host_preset_load_t>(*rig.inst, CLAP_EXT_PRESET_LOAD);
    const auto* screenHost = hostExtension<sixteen_host_screen_t>(*rig.inst, SIXTEEN_EXT_SCREEN_HOST);

    // thread-check: main here, audio on the audio thread; neither call is a violation.
    CHECK(threadCheck->is_main_thread(host));
    CHECK_FALSE(threadCheck->is_audio_thread(host));
    bool audioSeesMain = true;
    bool audioSeesAudio = false;
    rig.audio.run(
        [&]
        {
            audioSeesMain = threadCheck->is_main_thread(host);
            audioSeesAudio = threadCheck->is_audio_thread(host);
            logExt->log(host, CLAP_LOG_INFO, "cov1 host-extension rt log probe");
        });
    CHECK_FALSE(audioSeesMain);
    CHECK(audioSeesAudio);
    CHECK(rig.inst->pluginThreadViolations() == 0);

    // log: every severity plus a null message on the main thread (counted in the log-file test below).
    logExt->log(host, CLAP_LOG_DEBUG, "cov1 host-extension debug probe");
    logExt->log(host, CLAP_LOG_INFO, "cov1 host-extension info probe");
    logExt->log(host, CLAP_LOG_WARNING, "cov1 host-extension warning probe");
    logExt->log(host, CLAP_LOG_ERROR, "cov1 host-extension error probe");
    logExt->log(host, CLAP_LOG_FATAL, "cov1 host-extension fatal probe");
    logExt->log(host, static_cast<clap_log_severity>(99), "cov1 host-extension unknown-severity probe");
    logExt->log(host, CLAP_LOG_INFO, nullptr);
    CHECK(rig.inst->pluginThreadViolations() == 0);
    CHECK(rig.inst->hostThreadViolations() == 0);

    // audio_ports: no rescan flag is supported; a rescan on the main thread restarts the active plug-in via idle().
    CHECK_FALSE(audioPorts->is_rescan_flag_supported(host, 0));
    CHECK_FALSE(audioPorts->is_rescan_flag_supported(host, CLAP_AUDIO_PORTS_RESCAN_LIST));
    const std::uint32_t restartsBeforePorts = rig.inst->restarts();
    audioPorts->rescan(host, CLAP_AUDIO_PORTS_RESCAN_LIST);
    CHECK(rig.inst->restartPending());
    rig.inst->idle(0);
    CHECK(rig.inst->restarts() == restartsBeforePorts + 1);
    CHECK_FALSE(rig.inst->restartPending());

    // note_ports: both dialects are supported; a rescan on an active plug-in restarts it via idle().
    CHECK(notePorts->supported_dialects(host) ==
          static_cast<std::uint32_t>(CLAP_NOTE_DIALECT_CLAP | CLAP_NOTE_DIALECT_MIDI));
    const std::uint32_t restartsBeforeNotes = rig.inst->restarts();
    notePorts->rescan(host, CLAP_NOTE_PORTS_RESCAN_ALL);
    rig.inst->idle(1);
    CHECK(rig.inst->restarts() == restartsBeforeNotes + 1);

    // params.clear on the main thread: the next idle() rescans (the serial bumps by one).
    const std::uint32_t serialBeforeClear = rig.inst->paramsChanged();
    hostParams->clear(host, kGain, 0);
    rig.inst->idle(2);
    CHECK(rig.inst->paramsChanged() == serialBeforeClear + 1);

    // tail.changed may come from any thread and is never counted.
    const std::uint64_t violationsBeforeTail = rig.inst->pluginThreadViolations();
    tail->changed(host);
    rig.audio.run([&] { tail->changed(host); });
    CHECK(rig.inst->pluginThreadViolations() == violationsBeforeTail);

    // remote_controls: off the main thread is counted and dropped; on it, changed/suggest_page land.
    const std::uint64_t violationsBeforeRemote = rig.inst->pluginThreadViolations();
    rig.audio.run([&] { remote->changed(host); });
    CHECK(rig.inst->pluginThreadViolations() == violationsBeforeRemote + 1);
    CHECK_FALSE(rig.inst->takeRemoteControlsChanged());
    remote->changed(host);
    CHECK(rig.inst->takeRemoteControlsChanged());
    CHECK_FALSE(rig.inst->takeRemoteControlsChanged());
    remote->suggest_page(host, 7);
    CHECK(rig.inst->suggestedPage() == 7u);

    // screen-host request_redraw: any thread, coalesced into one take.
    REQUIRE(screenHost->request_redraw != nullptr);
    screenHost->request_redraw(host);
    CHECK(rig.inst->takeRedrawRequest());
    CHECK_FALSE(rig.inst->takeRedrawRequest());
    rig.audio.run([&] { screenHost->request_redraw(host); });
    CHECK(rig.inst->takeRedrawRequest());

    // preset-load on_error: a null message falls back; an off-main call is counted and drained by idle().
    presets->on_error(host, 0, nullptr, nullptr, 0, nullptr);
    CHECK(rig.inst->presetError() == "the plug-in could not load the preset");
    presets->on_error(host, 0, nullptr, nullptr, 0, "cov1 preset broke");
    CHECK(rig.inst->presetError() == "cov1 preset broke");
    const std::uint64_t violationsBeforePreset = rig.inst->pluginThreadViolations();
    rig.audio.run([&] { presets->on_error(host, 0, nullptr, nullptr, 0, "cov1 async preset broke"); });
    CHECK(rig.inst->pluginThreadViolations() == violationsBeforePreset + 1);
    CHECK(rig.inst->presetError() == "cov1 preset broke"); // not yet drained
    rig.inst->idle(3);
    CHECK(rig.inst->presetError() == "cov1 async preset broke");

    presets->loaded(host, 0, nullptr, nullptr);
    CHECK(rig.inst->takePresetLoaded());
    CHECK_FALSE(rig.inst->takePresetLoaded());

    CHECK(rig.inst->hostThreadViolations() == 0);
    CHECK(rig.fx->wrongThread.load() == 0);
}

TEST_CASE("cov1.clap-instance.host-log: severities, a null message and the real-time thread reach the log file",
          "[cov1][plugin]")
{
    UniqueTempDir dir("host-log");
    const fs::path logPath = dir.path() / "host-log.log";
    BehaviourRig rig;
    const clap_host_t* host = rig.inst->host();
    REQUIRE(host != nullptr);
    const auto* logExt = hostExtension<clap_host_log_t>(*rig.inst, CLAP_EXT_LOG);

    {
        ScopedLogSink logSink(logPath, base::LogLevel::Debug);

        logExt->log(host, CLAP_LOG_DEBUG, "cov1-log-debug-token");
        logExt->log(host, CLAP_LOG_INFO, "cov1-log-info-token");
        logExt->log(host, CLAP_LOG_WARNING, "cov1-log-warning-token");
        logExt->log(host, CLAP_LOG_ERROR, "cov1-log-error-token");
        logExt->log(host, CLAP_LOG_FATAL, "cov1-log-fatal-token");
        logExt->log(host, static_cast<clap_log_severity>(99), "cov1-log-unknown-token");
        logExt->log(host, CLAP_LOG_INFO, nullptr);
        rig.audio.run([&] { logExt->log(host, CLAP_LOG_INFO, "cov1-log-rt-token"); });
        logSink.flush();
    }

    CHECK(countLogLines(logPath, "cov1-log-debug-token") == 1);
    CHECK(countLogLines(logPath, "cov1-log-info-token") == 1);
    CHECK(countLogLines(logPath, "cov1-log-warning-token") == 1);
    CHECK(countLogLines(logPath, "cov1-log-error-token") == 1);
    CHECK(countLogLines(logPath, "cov1-log-fatal-token") == 1);
    CHECK(countLogLines(logPath, "cov1-log-unknown-token") == 1);
    CHECK(countLogLines(logPath, "cov1-log-rt-token") == 1);

    // The null message produced a "<id>: " line with nothing after it.
    std::ifstream in(logPath);
    REQUIRE(in.good());
    int emptyIdLines = 0;
    for (std::string line; std::getline(in, line);)
    {
        const std::string needle = "test.synth.clap:";
        const std::size_t at = line.find(needle);
        if (at == std::string::npos)
            continue;
        const std::string rest = line.substr(at + needle.size());
        if (rest.empty() || rest == " ")
            ++emptyIdLines;
    }
    CHECK(emptyIdLines >= 1);
    CHECK(rig.inst->pluginThreadViolations() == 0);
}
