// PR-COV-4 Pass 2 QA: targeted branch coverage for src/plugin/clap/Instance.cpp,
// src/plugin/host/PluginFxSlots.cpp, and Pass 1 (512bcd22) null-check regressions for
// sdk/sp16-clap/example/ExampleSynth.cpp and ExampleScreen.cpp (loaded dynamically via DsoRegistry).
#include "PluginTestUtil.h"
#include "base/os/Paths.h"
#include "engine/Engine.h"
#include "engine/bridge/EngineBridge.h"
#include "plugin/clap/StateFiles.h"
#include "plugin/host/PluginFxSlots.h"
#include "plugin/scan/Scanner.h"

#include <clap/clap.h>
#include <sixteen/screen.h>

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <limits>
#include <memory>
#include <span>
#include <string>
#include <thread>
#include <vector>

namespace
{
namespace fs = std::filesystem;
using plugin::clap::Dso;
using plugin::clap::DsoRegistry;
using plugin::clap::Instance;
using plugin::clap::Role;
using plugin::host::PluginFxSlots;
using plugin::host::PluginRef;

constexpr clap_id kGain = 42;
constexpr clap_id kUnknownParam = 999999;

struct TempDir
{
    fs::path path;

    explicit TempDir(const char* prefix)
    {
        static std::atomic<int> seq{0};
        const int n = seq.fetch_add(1, std::memory_order_relaxed);
        path = fs::path(APP_ARTIFACT_DIR) / (std::string(prefix) + "-" + std::to_string(n));
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
    }
    ~TempDir()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    TempDir(const TempDir&) = delete;
    TempDir& operator=(const TempDir&) = delete;
};

struct PluginDeleter
{
    void operator()(const clap_plugin_t* p) const noexcept
    {
        if (p != nullptr && p->destroy != nullptr)
            p->destroy(p);
    }
};

struct ProviderDeleter
{
    void operator()(const clap_preset_discovery_provider_t* p) const noexcept
    {
        if (p != nullptr && p->destroy != nullptr)
            p->destroy(p);
    }
};

struct FakeOutEvents
{
    std::uint32_t noteEndCount = 0;
    static bool tryPush(const clap_output_events_t* list, const clap_event_header_t* ev) noexcept
    {
        auto* self = static_cast<FakeOutEvents*>(list->ctx);
        if (ev != nullptr && ev->type == CLAP_EVENT_NOTE_END)
            ++self->noteEndCount;
        return true;
    }
};

struct SingleEventList
{
    const clap_event_header_t* ev = nullptr;
    static std::uint32_t size(const clap_input_events_t*) noexcept { return 1u; }
    static const clap_event_header_t* get(const clap_input_events_t* list, std::uint32_t i) noexcept
    {
        auto* self = static_cast<SingleEventList*>(list->ctx);
        return i == 0u ? self->ev : nullptr;
    }
};

struct HostCtx
{
    std::atomic<int> redraws{0};
};

struct PluginRig
{
    plugintest::AudioThread audio;
    std::unique_ptr<engine::Engine> e = std::make_unique<engine::Engine>();
    std::unique_ptr<engine::bridge::EngineBridge> bridge;
    std::array<float, engine::kBlockFrames> l{};
    std::array<float, engine::kBlockFrames> r{};

    PluginRig()
    {
        e->prepare(engine::EngineConfig{});
        bridge = std::make_unique<engine::bridge::EngineBridge>(*e);
    }

    void runBlocks(int count)
    {
        std::array<float*, engine::Engine::kOutputs> out{};
        out[0] = l.data();
        out[1] = r.data();
        engine::AudioIO io{};
        io.out = out.data();
        io.numOut = engine::Engine::kOutputs;
        io.frames = engine::kBlockFrames;
        for (int i = 0; i < count; ++i)
            audio.run([&] { e->process(io); });
    }
};

std::vector<std::byte> toBytes(const std::string& text)
{
    const auto* p = reinterpret_cast<const std::byte*>(text.data());
    return {p, p + text.size()};
}

clap_host_t makeMinimalHost(HostCtx* ctx) noexcept
{
    clap_host_t host{};
    host.clap_version = CLAP_VERSION;
    host.host_data = ctx;
    host.name = "cov4-host";
    host.vendor = "cov4";
    host.url = "";
    host.version = "1.0.0";
    host.get_extension = [](const clap_host_t*, const char*) -> const void* { return nullptr; };
    host.request_restart = [](const clap_host_t*) {};
    host.request_process = [](const clap_host_t*) {};
    host.request_callback = [](const clap_host_t*) {};
    return host;
}
} // namespace

TEST_CASE("cov4 clap instance: errors, lifecycle, edits, presets, params-v1, saveThroughCopy and restart",
          "[plugin][clap][instance][cov4]")
{
    DsoRegistry reg;
    const std::string fxLib = plugintest::effectFixture();
    const std::string exLib = plugintest::exampleSynth();

    // Creation failure branches: unknown binary, missing plugin id, instrument opened as Effect.
    CHECK_FALSE(Instance::create(reg, fxLib + ".missing", "test.stereo", Role::Effect).ok());
    CHECK_FALSE(Instance::create(reg, fxLib, "test.does-not-exist", Role::Effect).ok());
    CHECK_FALSE(Instance::create(reg, fxLib, "test.instrument", Role::Effect).ok());

    auto fxRes = Instance::create(reg, fxLib, "test.stereo", Role::Effect);
    REQUIRE(fxRes.ok());
    auto& fx = *fxRes.value();

    // Inactive guards and unknown parameter paths.
    fx.deactivate();
    CHECK(fx.lifecycle() == plugin::clap::Lifecycle::Inited);
    CHECK(fx.param(kUnknownParam) == nullptr);
    CHECK(fx.value(kUnknownParam) == 0.0);
    CHECK(fx.valueText(kUnknownParam, 1.25) == "1.25");
    CHECK_FALSE(fx.beginEdit(kUnknownParam));
    CHECK_FALSE(fx.edit(kUnknownParam, 0.5));
    CHECK_FALSE(fx.endEdit(kUnknownParam));
    CHECK_FALSE(fx.setValue(kUnknownParam, 0.5));
    CHECK_FALSE(fx.setValue(kGain, std::numeric_limits<double>::quiet_NaN()));
    CHECK_FALSE(fx.setValue(kGain, std::numeric_limits<double>::infinity()));
    CHECK_FALSE(fx.canLoadPresets());
    CHECK_FALSE(fx.loadPreset(CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, "", "missing").ok());
    CHECK_FALSE(fx.setOfflineRender(true));

    // Inactive edit clamps to [min, max] and runs main-thread flush path.
    CHECK(fx.edit(kGain, 999.0));
    CHECK(fx.edit(kGain, -50.0));
    CHECK(fx.setValue(kGain, 40.0));

    // params-v1 edge branches: malformed rejected, empty valid array no-ops, inactive value applied.
    CHECK_FALSE(fx.loadState(toBytes("params-v1:not-json")).ok());
    CHECK(fx.loadState(toBytes("params-v1:[]")).ok());
    CHECK(fx.loadState(toBytes("params-v1:[[42, 55]]")).ok());
    CHECK_FALSE(fx.loadState(std::vector<std::byte>{}).ok());

    // Activate twice (idempotent), detach + re-activate (restores Idle), and saveSettledState via copy.
    REQUIRE(fx.activate(44100.0).ok());
    CHECK(fx.activate(44100.0).ok());
    REQUIRE(fx.detach());
    CHECK(fx.activate(44100.0).ok());
    CHECK(fx.lifecycle() == plugin::clap::Lifecycle::Activated);

    // Queue an edit with no audio thread running so saveSettledState(5) exercises saveThroughCopy().
    REQUIRE(fx.beginEdit(kGain));
    REQUIRE(fx.edit(kGain, 77.0));
    REQUIRE(fx.endEdit(kGain));
    CHECK(fx.editsUndelivered());
    auto settled = fx.saveSettledState(5);
    REQUIRE(settled.ok());
    REQUIRE_FALSE(settled.value().empty());
    CHECK(fx.stateDirty()); // live instance stays dirty because audio thread never consumed the edit

    // Active params-v1 load path queues value edits without stalling.
    CHECK(fx.loadState(toBytes("params-v1:[[42, 60]]")).ok());

    // Request restart and pump idle() to complete deactivate -> refresh -> activate -> resumeGestures.
    fx.requestRestart();
    CHECK(fx.restartPending());
    fx.idle(100);
    fx.idle(150);
    CHECK(fx.active());
    CHECK(fx.restarts() >= 1u);
    CHECK_FALSE(fx.takeRemoteControlsChanged());
    CHECK_FALSE(fx.takeRedrawRequest());
    CHECK_FALSE(fx.takePresetLoaded());
    CHECK(fx.presetError().empty());
    CHECK(fx.hostThreadViolations() == 0u);
    CHECK(fx.pluginThreadViolations() == 0u);
    CHECK(fx.processErrors() == 0u);

    // Check host thread violation counter on a throwaway inactive instance called from a worker thread.
    auto workerInstRes = Instance::create(reg, fxLib, "test.mono", Role::Effect);
    REQUIRE(workerInstRes.ok());
    std::thread offMain([&] { workerInstRes.value()->idle(0); });
    offMain.join();
    CHECK(workerInstRes.value()->hostThreadViolations() >= 1u);

    // Example synth hosted through Instance: preset discovery/load failure, valid state round-trip, audio thread.
    auto exRes = Instance::create(reg, exLib, "", Role::Instrument);
    REQUIRE(exRes.ok());
    auto& ex = *exRes.value();
    CHECK(ex.canLoadPresets());
    CHECK_FALSE(ex.loadPreset(CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, "", "no-such-preset").ok());
    REQUIRE(ex.loadPreset(CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, "", "pad").ok());
    auto exState = ex.saveState();
    REQUIRE(exState.ok());
    REQUIRE(ex.loadState(exState.value()).ok());
    CHECK_FALSE(ex.setOfflineRender(true));
    REQUIRE(ex.activate(44100.0).ok());

    plugintest::AudioThread audio;
    plugintest::Block blk;
    engine::BlockContext ctx{};
    ctx.sampleRate = 44100.0;
    ctx.frames = engine::kBlockFrames;
    audio.run(
        [&]
        {
            ex.pushNote(plugintest::note(engine::notes::NoteKind::On, 0, 60, 100, 1));
            (void)ex.process(ctx, nullptr, nullptr, blk.l.data(), blk.r.data());
            ex.resetNow();
            ex.stopNow();
        });
    ex.idle(200);
    CHECK(ex.hostThreadViolations() == 0u);
    CHECK(ex.pluginThreadViolations() == 0u);
}

TEST_CASE("cov4 plugin fx slots: invalid guards, ref/scanner mount, missing state with/without held and shared slots",
          "[plugin][fx][slots][cov4]")
{
    TempDir tmp("cov4-fx-slots");
    const plugin::clap::StateStore store((tmp.path / "store").string());
    plugin::scan::ScanOptions scanOpt;
    plugintest::setProbe(scanOpt, CLAP_PROBE_TOOL);
    scanOpt.workDir = (tmp.path / "work").string();
    fs::create_directories(scanOpt.workDir);
    plugin::scan::Scanner scanner(scanOpt);
    const std::string lib = plugintest::effectFixture();
    const auto& scanned = scanner.scan(lib);
    REQUIRE(scanned.blocked.empty());

    DsoRegistry reg;
    PluginRig rig;
    PluginFxSlots slots(reg, *rig.bridge, 44100.0);

    // Out-of-range guards across every accessor and mutator.
    CHECK_FALSE(slots.mounted(-1, 0));
    CHECK_FALSE(slots.mounted(0, -1));
    CHECK_FALSE(slots.mounted(0, PluginFxSlots::kSlots));
    CHECK_FALSE(slots.live(-1, 0));
    CHECK_FALSE(slots.failed(-1, 0));
    CHECK(slots.node(-1, 0) == nullptr);
    CHECK(slots.controls(-1, 0) == nullptr);
    CHECK(slots.screen(-1, 0) == nullptr);
    CHECK(slots.generation(-1, 0) == 0u);
    CHECK_FALSE(slots.transientBusy(-1, 0));
    CHECK_FALSE(slots.ref(-1, 0).has_value());
    CHECK_FALSE(slots.state(-1, 0).ok());
    CHECK_FALSE(slots.stateNow(-1, 0).ok());
    CHECK_FALSE(slots.mount(-1, 0, lib, "test.stereo").ok());
    CHECK_FALSE(slots.mount(0, PluginFxSlots::kSlots, lib, "test.stereo").ok());
    CHECK_FALSE(slots.mount(0, 0, lib + ".missing", "test.stereo").ok());
    CHECK_FALSE(slots.replace(0, 0, nullptr, {}, {}, {}).ok());
    slots.setPresetRef(-1, 0, "plugin:none");
    slots.unmount(-1, 0);
    slots.unmount(0, 0); // Empty slot no-op.
    CHECK_FALSE(slots.busy());
    CHECK(slots.liveCount() == 0);

    // mount(PluginRef) validation: invalid slot, unresolved binary.
    PluginRef missingRef;
    missingRef.pluginId = "test.no-such-effect";
    CHECK_FALSE(slots.mount(-1, 0, missingRef, scanner, store).ok());
    CHECK_FALSE(slots.mount(0, 0, missingRef, scanner, store).ok());

    // mount(PluginRef) with missing stateFile + held bytes (marks unsaved -> saveDirty writes it).
    PluginRef heldRef;
    heldRef.pluginId = "test.stereo";
    heldRef.pathHint = lib;
    heldRef.stateFile = "sha256:0000000000000000000000000000000000000000000000000000000000000000";
    const std::vector<std::byte> heldBytes{std::byte{42}};
    REQUIRE(slots.mount(0, 0, heldRef, scanner, store, &heldBytes).ok());
    REQUIRE(slots.live(0, 0));
    auto nowBytes = slots.stateNow(0, 0);
    REQUIRE(nowBytes.ok());
    CHECK(nowBytes.value().size() == 1u);
    CHECK(static_cast<int>(nowBytes.value()[0]) == 42);
    CHECK(slots.saveDirty(store).value() == 1);

    // mount(PluginRef) with missing stateFile and held == nullptr logs error and mounts defaults.
    REQUIRE(slots.mount(0, 1, heldRef, scanner, store, nullptr).ok());
    CHECK(slots.live(0, 1));
    CHECK_FALSE(slots.lastError().empty());

    // Shared global addressing: RackBus (kRackSlotBase), SendA (kSendASlotBase), SendB (kSendBSlotBase), Master.
    slots.setGlobalSlotsShared(true);
    CHECK(slots.globalSlotsShared());
    constexpr int kRackSlot = engine::fxbank::kRackSlotBase;
    constexpr int kSendASlot = engine::fxbank::kSendASlotBase;
    constexpr int kMasterSlot = engine::fxbank::kMasterSlot;
    REQUIRE(slots.mount(5, kRackSlot, lib, "test.stereo").ok());
    CHECK(slots.live(0, kRackSlot));
    CHECK(slots.node(5, kRackSlot) == slots.node(0, kRackSlot));
    REQUIRE(slots.mount(3, kSendASlot, lib, "test.stereo").ok());
    CHECK(slots.live(0, kSendASlot));
    CHECK(slots.node(3, kSendASlot) == slots.node(0, kSendASlot));
    REQUIRE(slots.mount(2, kMasterSlot, lib, "test.stereo").ok());
    CHECK(slots.live(0, kMasterSlot));
    CHECK(slots.node(2, kMasterSlot) == slots.node(0, kMasterSlot));
    CHECK(slots.liveCount() >= 5);

    // replace() failure cases: wrong plugin id, active instance, unmounted slot.
    {
        auto wrong = Instance::create(reg, lib, "test.mono", Role::Effect);
        REQUIRE(wrong.ok());
        CHECK_FALSE(slots.replace(0, 0, std::move(wrong.value()), {}, {}, {}).ok());

        auto active = Instance::create(reg, lib, "test.stereo", Role::Effect);
        REQUIRE(active.ok());
        REQUIRE(active.value()->activate(44100.0).ok());
        CHECK_FALSE(slots.replace(0, 0, std::move(active.value()), {}, {}, {}).ok());

        auto emptySlot = Instance::create(reg, lib, "test.stereo", Role::Effect);
        REQUIRE(emptySlot.ok());
        CHECK_FALSE(slots.replace(0, 5, std::move(emptySlot.value()), {}, {}, {}).ok());
    }

    // replace() valid instance and verify state/presetRef updates.
    auto fresh = Instance::create(reg, lib, "test.stereo", Role::Effect);
    REQUIRE(fresh.ok());
    const std::vector<std::byte> half{std::byte{50}};
    REQUIRE(fresh.value()->loadState(half).ok());
    REQUIRE(slots.replace(0, 0, std::move(fresh.value()), half, {}, "plugin:half").ok());
    REQUIRE(slots.ref(0, 0).has_value());
    CHECK(slots.ref(0, 0)->presetRef == "plugin:half");
    slots.setPresetRef(0, 0, "plugin:updated");
    CHECK(slots.ref(0, 0)->presetRef == "plugin:updated");

    // Pump blocks, idle, check busyRetries and unmount cleanly.
    rig.runBlocks(4);
    slots.idle(100);
    CHECK(slots.busyRetries() == 0u);
    CHECK_FALSE(slots.transientBusy(0, 0));
    slots.unmount(0, 0);
    slots.unmount(0, 1);
    slots.unmount(0, kRackSlot);
    slots.unmount(0, kSendASlot);
    slots.unmount(0, kMasterSlot);
    rig.runBlocks(4);
    slots.idle(200);
    rig.bridge->collect();
    CHECK(slots.liveCount() == 0);
}

TEST_CASE("cov4 sdk example synth and screen: Pass 1 512bcd22 null-check regressions", "[plugin][sdk][example][cov4]")
{
    DsoRegistry reg;
    auto dsoRes = reg.acquire(plugintest::exampleSynth());
    REQUIRE(dsoRes.ok());
    const std::shared_ptr<Dso> dso = dsoRes.value();

    const clap_plugin_factory_t* factory = dso->pluginFactory();
    REQUIRE(factory != nullptr);
    const clap_plugin_descriptor_t* desc = factory->get_plugin_descriptor(factory, 0);
    REQUIRE(desc != nullptr);
    REQUIRE(desc->id != nullptr);

    HostCtx hostCtx;
    const clap_host_t host = makeMinimalHost(&hostCtx);
    std::unique_ptr<const clap_plugin_t, PluginDeleter> pl(factory->create_plugin(factory, &host, desc->id));
    REQUIRE(pl != nullptr);

    const clap_plugin_t nullData{};

    // init / activate / reset / destroy null-safety.
    CHECK_FALSE(pl->init(nullptr));
    CHECK_FALSE(pl->init(&nullData));
    CHECK_FALSE(pl->activate(nullptr, 44100.0, 1, 64));
    CHECK_FALSE(pl->activate(&nullData, 44100.0, 1, 64));
    pl->reset(nullptr);
    pl->reset(&nullData);
    pl->destroy(nullptr);
    pl->destroy(&nullData);

    REQUIRE(pl->init(pl.get()));
    REQUIRE(pl->activate(pl.get(), 44100.0, 1, 64));
    REQUIRE(pl->start_processing(pl.get()));

    // params extension null checks.
    const auto* params = static_cast<const clap_plugin_params_t*>(pl->get_extension(pl.get(), CLAP_EXT_PARAMS));
    REQUIRE(params != nullptr);
    CHECK_FALSE(params->get_info(pl.get(), 0, nullptr));
    double val = 0.0;
    CHECK_FALSE(params->get_value(nullptr, 0, &val));
    CHECK_FALSE(params->get_value(&nullData, 0, &val));
    CHECK_FALSE(params->get_value(pl.get(), 0, nullptr));
    params->flush(nullptr, nullptr, nullptr);
    params->flush(&nullData, nullptr, nullptr);
    const clap_input_events_t nullSizeIn{nullptr, nullptr, nullptr};
    params->flush(pl.get(), &nullSizeIn, nullptr);
    SingleEventList nullEvt{nullptr};
    const clap_input_events_t nullEvtList{&nullEvt, &SingleEventList::size, &SingleEventList::get};
    params->flush(pl.get(), &nullEvtList, nullptr);

    // state extension null checks.
    const auto* state = static_cast<const clap_plugin_state_t*>(pl->get_extension(pl.get(), CLAP_EXT_STATE));
    REQUIRE(state != nullptr);
    const clap_ostream_t nullWriteOs{nullptr, nullptr};
    CHECK_FALSE(state->save(nullptr, &nullWriteOs));
    CHECK_FALSE(state->save(&nullData, &nullWriteOs));
    CHECK_FALSE(state->save(pl.get(), nullptr));
    CHECK_FALSE(state->save(pl.get(), &nullWriteOs));
    const clap_istream_t nullReadIs{nullptr, nullptr};
    CHECK_FALSE(state->load(nullptr, &nullReadIs));
    CHECK_FALSE(state->load(&nullData, &nullReadIs));
    CHECK_FALSE(state->load(pl.get(), nullptr));
    CHECK_FALSE(state->load(pl.get(), &nullReadIs));

    // audio_ports, note_ports, tail, remote_controls null checks.
    const auto* audio =
        static_cast<const clap_plugin_audio_ports_t*>(pl->get_extension(pl.get(), CLAP_EXT_AUDIO_PORTS));
    REQUIRE(audio != nullptr);
    CHECK_FALSE(audio->get(pl.get(), 0, false, nullptr));

    const auto* notes = static_cast<const clap_plugin_note_ports_t*>(pl->get_extension(pl.get(), CLAP_EXT_NOTE_PORTS));
    REQUIRE(notes != nullptr);
    CHECK_FALSE(notes->get(pl.get(), 0, true, nullptr));

    const auto* tail = static_cast<const clap_plugin_tail_t*>(pl->get_extension(pl.get(), CLAP_EXT_TAIL));
    REQUIRE(tail != nullptr);
    CHECK(tail->get(nullptr) == 0u);
    CHECK(tail->get(&nullData) == 0u);

    const auto* remote =
        static_cast<const clap_plugin_remote_controls_t*>(pl->get_extension(pl.get(), CLAP_EXT_REMOTE_CONTROLS));
    REQUIRE(remote != nullptr);
    CHECK_FALSE(remote->get(pl.get(), 0, nullptr));

    const auto* presetLoad =
        static_cast<const clap_plugin_preset_load_t*>(pl->get_extension(pl.get(), CLAP_EXT_PRESET_LOAD));
    REQUIRE(presetLoad != nullptr);
    CHECK_FALSE(presetLoad->from_location(nullptr, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "pad"));
    CHECK_FALSE(presetLoad->from_location(&nullData, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "pad"));
    CHECK_FALSE(presetLoad->from_location(pl.get(), CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, nullptr));

    // process() null output channel pointers, null in_events/out_events callbacks, and NOTE_END output emission.
    std::array<float, 64> outL{};
    std::array<float, 64> outR{};
    float* missingL[2] = {nullptr, outR.data()};
    float* missingR[2] = {outL.data(), nullptr};
    float* validOut[2] = {outL.data(), outR.data()};

    clap_audio_buffer_t outBuf{};
    outBuf.channel_count = 2;
    outBuf.data32 = missingL;

    clap_process_t pr{};
    pr.frames_count = 64;
    pr.audio_outputs_count = 1;
    pr.audio_outputs = &outBuf;
    CHECK(pl->process(pl.get(), &pr) == CLAP_PROCESS_ERROR);
    outBuf.data32 = missingR;
    CHECK(pl->process(pl.get(), &pr) == CLAP_PROCESS_ERROR);

    outBuf.data32 = validOut;
    const clap_output_events_t nullPushOut{nullptr, nullptr};
    pr.in_events = &nullSizeIn;
    pr.out_events = &nullPushOut;
    CHECK(pl->process(pl.get(), &pr) == CLAP_PROCESS_SLEEP);

    // Trigger NOTE_ON then NOTE_OFF and render until NOTE_END is pushed to out_events.
    clap_event_note_t on{};
    on.header = {sizeof(on), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_NOTE_ON, 0};
    on.note_id = 7;
    on.key = 60;
    on.velocity = 0.8;
    SingleEventList onList{&on.header};
    const clap_input_events_t onEvents{&onList, &SingleEventList::size, &SingleEventList::get};
    FakeOutEvents fakeOut;
    const clap_output_events_t outEvents{&fakeOut, &FakeOutEvents::tryPush};
    pr.in_events = &onEvents;
    pr.out_events = &outEvents;
    CHECK(pl->process(pl.get(), &pr) == CLAP_PROCESS_CONTINUE);

    // Shorten release parameter (index 3) so NOTE_END fires quickly.
    clap_event_param_value_t rel{};
    rel.header = {sizeof(rel), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
    rel.param_id = 3;
    rel.value = 1.0;
    SingleEventList relList{&rel.header};
    const clap_input_events_t relEvents{&relList, &SingleEventList::size, &SingleEventList::get};
    pr.in_events = &relEvents;
    (void)pl->process(pl.get(), &pr);

    clap_event_note_t off = on;
    off.header.type = CLAP_EVENT_NOTE_OFF;
    SingleEventList offList{&off.header};
    const clap_input_events_t offEvents{&offList, &SingleEventList::size, &SingleEventList::get};
    pr.in_events = &offEvents;
    (void)pl->process(pl.get(), &pr);

    pr.in_events = nullptr;
    for (int i = 0; i < 40 && fakeOut.noteEndCount == 0u; ++i)
        (void)pl->process(pl.get(), &pr);
    CHECK(fakeOut.noteEndCount >= 1u);

    // ExampleScreen null-safety checks via org.sixteen.screen/2.
    const auto* scr = static_cast<const sixteen_plugin_screen_t*>(pl->get_extension(pl.get(), SIXTEEN_EXT_SCREEN));
    REQUIRE(scr != nullptr);
    scr->on_open(nullptr, 160, 80);
    scr->on_open(&nullData, 160, 80);
    std::array<std::uint32_t, 160 * 80> px{};
    sixteen_screen_surface_t surf{};
    surf.pixels = px.data();
    surf.width = 160;
    surf.height = 80;
    surf.stride = 160;
    sixteen_screen_rect_t dirty[8]{};
    CHECK(scr->render(nullptr, &surf, true, dirty, 8) == 0u);
    CHECK(scr->render(&nullData, &surf, true, dirty, 8) == 0u);
    CHECK_FALSE(scr->touch(nullptr, SIXTEEN_TOUCH_DOWN, 10, 10));
    CHECK_FALSE(scr->touch(&nullData, SIXTEEN_TOUCH_DOWN, 10, 10));
    CHECK_FALSE(scr->selector_turn(nullptr, 1));
    CHECK_FALSE(scr->selector_turn(&nullData, 1));

    // Preset discovery provider null-safety checks.
    const clap_preset_discovery_factory_t* pfactory = nullptr;
    reg.withFactoryLock(
        [&] {
            pfactory =
                static_cast<const clap_preset_discovery_factory_t*>(dso->factory(CLAP_PRESET_DISCOVERY_FACTORY_ID));
        });
    REQUIRE(pfactory != nullptr);
    const clap_preset_discovery_provider_descriptor_t* pdesc = pfactory->get_descriptor(pfactory, 0);
    REQUIRE(pdesc != nullptr);

    const clap_preset_discovery_indexer_t nullDeclareIndexer{};
    std::unique_ptr<const clap_preset_discovery_provider_t, ProviderDeleter> prov(
        pfactory->create(pfactory, &nullDeclareIndexer, pdesc->id));
    REQUIRE(prov != nullptr);

    clap_preset_discovery_provider_t nullProvData{};
    CHECK_FALSE(prov->init(nullptr));
    CHECK_FALSE(prov->init(&nullProvData));
    CHECK_FALSE(prov->init(prov.get())); // declare_location == nullptr
    prov->destroy(nullptr);
    prov->destroy(&nullProvData);

    CHECK_FALSE(prov->get_metadata(prov.get(), CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, nullptr));
    const clap_preset_discovery_metadata_receiver_t nullBeginRx{};
    CHECK_FALSE(prov->get_metadata(prov.get(), CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, &nullBeginRx));

    struct MinimalRxState
    {
        int presets = 0;
    } rxState;
    clap_preset_discovery_metadata_receiver_t partialRx{};
    partialRx.receiver_data = &rxState;
    partialRx.begin_preset = [](const clap_preset_discovery_metadata_receiver_t* rx, const char*, const char*) -> bool
    {
        ++static_cast<MinimalRxState*>(rx->receiver_data)->presets;
        return true;
    };
    // add_plugin_id and set_flags intentionally left nullptr.
    CHECK(prov->get_metadata(prov.get(), CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, &partialRx));
    CHECK(rxState.presets >= 1);

    pl->stop_processing(pl.get());
    pl->deactivate(pl.get());
}
