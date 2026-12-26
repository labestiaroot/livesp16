// PR-COV-4 Pass 2 QA: targeted unit and edge-case coverage across 10 src/app/ hosts and views:
// SystemArea, PluginHost, GuiHost, MachinePrefsStore, SurfaceHost, SamplingEdit, FxKeys,
// PluginPresets, Browse, and EffectsMatrix.
//
// Host-safe only: uses RAII temp directories, fake HAL wrappers, and real compiled modules.
// Zero device/sysfs/procfs access, zero static string tests, zero private-access hacks.
#include "app/Document.h"
#include "app/EngineHost.h"
#include "app/ExtAudioHost.h"
#include "app/GuiHost.h"
#include "app/MachinePrefsStore.h"
#include "app/MidiHost.h"
#include "app/PluginHost.h"
#include "app/PluginPresets.h"
#include "app/PowerHost.h"
#include "app/SampleHost.h"
#include "app/SettingsValues.h"
#include "app/StripLive.h"
#include "app/SurfaceHost.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"
#include "app/views/track/FxKeys.h"
#include "app/views/track/TrackShared.h"
#include "base/Limits.h"
#include "base/os/Process.h"
#include "base/rt/CaptureHub.h"
#include "base/threads/ThreadMap.h"
#include "domain/FxEdits.h"
#include "domain/ModelSlots.h"
#include "domain/PluginState.h"
#include "domain/PowerPolicy.h"
#include "domain/SampleEdits.h"
#include "domain/SystemSettings.h"
#include "dsp/SampleBuffer.h"
#include "edit/CommandBus.h"
#include "edit/Commands.h"
#include "engine/EngineEvent.h"
#include "engine/fx/FxSlotState.h"
#include "fx/EffectRegistry.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/Shell.h"
#include "gui/core/Touch.h"
#include "gui/core/UiState.h"
#include "gui/popups/InputSourcesView.h"
#include "gui/screens/browse/BrowseView.h"
#include "gui/screens/home/DeviceChainView.h"
#include "gui/screens/sampling/SamplingView.h"
#include "gui/screens/touchstrip/TouchStripView.h"
#include "gui/screens/utility/SettingsColumns.h"
#include "gui/screens/utility/UtilityView.h"
#include "hal/Audio.h"
#include "hal/Controls.h"
#include "hal/Display.h"
#include "hal/Input.h"
#include "hal/Platform.h"
#include "hal/System.h"
#include "model/Enums.h"
#include "model/Project.h"
#include "params/Ids.h"
#include "params/Params.h"
#include "platform/shared/display/MemorySurface.h"
#include "plugin/clap/StateFiles.h"
#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
#include "unit/plugin/PluginTestUtil.h"
#endif

#include <catch_amalgamated.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace
{
namespace fs = std::filesystem;
namespace cap = base::capture;

struct ScopedTempDir
{
    fs::path path;
    explicit ScopedTempDir(const char* tag)
    {
        static std::atomic<std::uint64_t> counter{0};
        const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
        const std::string name = std::string("livesp16-cov4-") + tag + "-" + std::to_string(base::os::processId()) +
                                 "-" + std::to_string(counter.fetch_add(1)) + "-" + std::to_string(stamp);
        path = fs::temp_directory_path() / name;
        std::error_code ec;
        fs::remove_all(path, ec);
        fs::create_directories(path, ec);
    }
    ~ScopedTempDir()
    {
        std::error_code ec;
        fs::remove_all(path, ec);
    }
    ScopedTempDir(const ScopedTempDir&) = delete;
    ScopedTempDir& operator=(const ScopedTempDir&) = delete;
};

hal::ControlEvent makeControlEvent(hal::ControlEvent::Kind kind, hal::Control control, std::int16_t value = 0)
{
    hal::ControlEvent e{};
    e.kind = kind;
    e.control = control;
    e.value = value;
    e.source = hal::kSourceKeyboard;
    return e;
}

hal::TouchEvent makeTouchEvent(hal::TouchEvent::Kind kind, int x, int y)
{
    hal::TouchEvent t{};
    t.kind = kind;
    t.x = x;
    t.y = y;
    return t;
}

void putLe16(std::ofstream& f, std::uint16_t v)
{
    const char bytes[2] = {static_cast<char>(v & 0xFFu), static_cast<char>((v >> 8) & 0xFFu)};
    f.write(bytes, 2);
}

void putLe32(std::ofstream& f, std::uint32_t v)
{
    const char bytes[4] = {static_cast<char>(v & 0xFFu), static_cast<char>((v >> 8) & 0xFFu),
                           static_cast<char>((v >> 16) & 0xFFu), static_cast<char>((v >> 24) & 0xFFu)};
    f.write(bytes, 4);
}

void writeSimpleWav(const fs::path& file, int frames, double freqHz = 220.0, int channels = 1)
{
    std::error_code ec;
    fs::create_directories(file.parent_path(), ec);
    const std::uint32_t dataBytes = static_cast<std::uint32_t>(frames * channels * 2);
    std::ofstream f(file, std::ios::binary | std::ios::trunc);
    f.write("RIFF", 4);
    putLe32(f, 36u + dataBytes);
    f.write("WAVEfmt ", 8);
    putLe32(f, 16u);
    putLe16(f, 1u);
    putLe16(f, static_cast<std::uint16_t>(channels));
    putLe32(f, 44100u);
    putLe32(f, static_cast<std::uint32_t>(44100 * channels * 2));
    putLe16(f, static_cast<std::uint16_t>(channels * 2));
    putLe16(f, 16u);
    f.write("data", 4);
    putLe32(f, dataBytes);
    constexpr double kTwoPi = 6.2831853071795864769;
    for (int i = 0; i < frames; ++i)
    {
        const auto s = static_cast<std::int16_t>(
            std::lround(12000.0 * std::sin(kTwoPi * freqHz * static_cast<double>(i) / 44100.0)));
        const auto u = static_cast<std::uint16_t>(s);
        for (int c = 0; c < channels; ++c)
            putLe16(f, u);
    }
}

std::vector<char> readBinaryBytes(const fs::path& file)
{
    std::ifstream in(file, std::ios::binary | std::ios::ate);
    if (! in)
        return {};
    const auto endPos = in.tellg();
    if (endPos <= 0)
        return {};
    std::vector<char> out(static_cast<std::size_t>(endPos));
    in.seekg(0, std::ios::beg);
    in.read(out.data(), static_cast<std::streamsize>(out.size()));
    return out;
}

class SpyScreenHost final : public gui::ScreenHost
{
public:
    explicit SpyScreenHost(gui::ParamSource* src = nullptr) : source_(src) { spec_.id = "home"; }
    using gui::ScreenHost::showToast;

    bool open(std::string_view id) override
    {
        opened.emplace_back(id);
        spec_.id = opened.back();
        return openResult;
    }
    void back() override {}
    void home() override { spec_.id = "home"; }
    void selectTrack(int t) override { state_.selectedTrack = t; }
    void bindStrip(const gui::StripSpec*) override {}
    void showToast(std::string_view text) override { toasts.emplace_back(text); }
    void showMessage(gui::MessageRequest m) override { messages.push_back(std::move(m)); }
    void dragColumn(int) override {}
    bool command(const gui::UiCommand&) override { return false; }
    const void* view(std::string_view) const override { return nullptr; }
    gui::UiState& state() override { return state_; }
    const gui::EngineFeeds& feeds() const override { return feeds_; }
    gui::ParamSource& values() override { return *source_; }
    const gui::ScreenSpec& current() const override { return spec_; }

    gui::UiState state_;
    gui::EngineFeeds feeds_;
    gui::ParamSource* source_ = nullptr;
    gui::ScreenSpec spec_{};
    bool openResult = true;
    std::vector<std::string> opened;
    std::vector<std::string> toasts;
    std::vector<gui::MessageRequest> messages;
};

class FakeStorage final : public hal::Storage
{
public:
    explicit FakeStorage(hal::StoragePaths p) : paths_(std::move(p)) {}
    hal::StoragePaths paths() const override { return paths_; }
    std::vector<hal::Volume> volumes() override { return vols; }
    base::Result<void> eject(const std::string& id) override
    {
        ejected.push_back(id);
        if (! failEjectMsg.empty())
            return base::Result<void>::failure(failEjectMsg);
        return {};
    }
    void syncAll() noexcept override { ++syncCalls; }

    hal::StoragePaths paths_;
    std::vector<hal::Volume> vols;
    std::vector<std::string> ejected;
    std::string failEjectMsg;
    int syncCalls = 0;
};

class FakePanel final : public hal::Panel
{
public:
    hal::PanelCaps caps() const noexcept override
    {
        hal::PanelCaps c{};
        c.lamps = lampsCap;
        return c;
    }
    base::Result<void> start(hal::TriggerSink*) override { return {}; }
    void stop() override {}
    bool pop(hal::ControlEvent&) noexcept override { return false; }
    void setLamp(hal::Control, hal::Rgb, std::uint8_t) noexcept override { ++lampSets; }
    void commitLamps() noexcept override { ++lampCommits; }
    void setFixedVelocity(bool fixed) noexcept override
    {
        ++fixedVelocityCalls;
        lastFixedVelocity = fixed;
    }

    bool lampsCap = true;
    int lampSets = 0;
    int lampCommits = 0;
    int fixedVelocityCalls = 0;
    bool lastFixedVelocity = false;
};

class FakeAudioSystem final : public hal::AudioSystem
{
public:
    std::vector<hal::AudioDeviceInfo> list() override { return devices; }
    base::Result<std::unique_ptr<hal::AudioDevice>> open(const hal::AudioRequest&) override
    {
        return base::Result<std::unique_ptr<hal::AudioDevice>>::failure("No audio device in fake");
    }
    std::uint64_t changeCount() noexcept override { return changes; }
    std::vector<hal::AudioDeviceInfo> devices;
    std::uint64_t changes = 0;
};

class CovPlatform final : public hal::Platform
{
public:
    CovPlatform(hal::Platform& inner, FakeStorage& st, FakePanel* pnl = nullptr, FakeAudioSystem* aud = nullptr)
        : inner_(inner), storage_(st), panel_(pnl), audio_(aud)
    {
    }
    std::string_view id() const noexcept override { return inner_.id(); }
    std::string describe() const override { return inner_.describe(); }
    hal::Capabilities caps() const noexcept override { return customCaps; }
    const hal::BoardProfile& board() const noexcept override { return inner_.board(); }
    hal::Clock& clock() noexcept override { return inner_.clock(); }
    hal::AudioSystem& audio() noexcept override { return audio_ != nullptr ? *audio_ : inner_.audio(); }
    hal::MidiSystem& midi() noexcept override { return inner_.midi(); }
    hal::Storage& storage() noexcept override { return storage_; }
    hal::Power& power() noexcept override { return inner_.power(); }
    hal::Sensors& sensors() noexcept override { return inner_.sensors(); }
    hal::SystemTuning& tuning() noexcept override { return inner_.tuning(); }
    base::threads::ThreadMap& threadMap() noexcept override { return inner_.threadMap(); }
    hal::Panel* panel() noexcept override { return panel_; }

    hal::Capabilities customCaps{};

private:
    hal::Platform& inner_;
    FakeStorage& storage_;
    FakePanel* panel_;
    FakeAudioSystem* audio_;
};

class NullPresetSlot final : public app::PresetSlot
{
public:
    plugin::clap::Instance* instance() override { return nullptr; }
    std::string presetRef() const override { return ref; }
    model::PresetMark mark() const override { return mk; }
    std::string stateId() const override { return stId; }
    std::string pluginName() const override { return name; }
    base::Result<void> commit(std::vector<std::byte>, std::unique_ptr<plugin::clap::Instance>, std::vector<std::byte>,
                              std::string, std::string_view, model::PresetMark) override
    {
        return base::Result<void>::failure("No instance");
    }
    base::Result<void> saved(std::vector<std::byte>, model::PresetMark, std::string_view) override
    {
        return base::Result<void>::failure("No instance");
    }
    void rename(model::PresetMark, std::string_view) override {}

    std::string ref;
    model::PresetMark mk{};
    std::string stId;
    std::string name = "Stub";
};

} // namespace

// ---------------------------------------------------------------------------
// 1. MachinePrefsStore
// ---------------------------------------------------------------------------
TEST_CASE("cov4 MachinePrefsStore: backend settings, deferred flush, unwritable target and parser edge cases",
          "[app][cov4][prefs]")
{
    using params::SettingId;

    for (const auto id : {SettingId::BrowseSort, SettingId::BrowsePreview, SettingId::BrowsePreviewVolume,
                          SettingId::BrowsePreviewMonitor, SettingId::BrowseLoadTo})
    {
        const auto* s = app::MachinePrefsStore::resolveSetting(id);
        REQUIRE(s != nullptr);
        CHECK(s->id == id);
        CHECK(s->column.format != nullptr);
        char buf[64]{};
        CHECK(s->column.format(s->column.ctx, s->defaultValue, buf, static_cast<int>(sizeof(buf))) > 0);
    }
    CHECK(app::MachinePrefsStore::resolveSetting(SettingId::Count_) == nullptr);
    CHECK(app::MachinePrefsStore::resolveSetting(SettingId::UiTheme) != nullptr);

    ScopedTempDir tmp("prefs");
    const fs::path prefsFile = tmp.path / "prefs.txt";
    {
        std::ofstream out(prefsFile, std::ios::binary | std::ios::trunc);
        out << "   \r\n"
            << "@ emptykey\r\n"
            << "@theme light\r\n"
            << "@ui.theme dark\r\n"
            << "@library.locations /a\t/b\r\n"
            << "theme = light\r\n"
            << "ui.theme 0 1\r\n"
            << "midi.in.clock 0 TRUE\r\n"
            << "midi.out.clock 0 oFf\r\n"
            << "midi.in.startStop 0 On\r\n"
            << "midi.out.startStop 0 FALSE\r\n"
            << "midi.in.clock 0 inf\r\n"
            << "midi.in.clock 0 nan\r\n"
            << "midi.in.clock 70000 1\r\n"
            << "midi.in.clock\r\n"
            << "no.such.setting 0 1\r\n"
            << "browse.previewVolume 0 999\r\n";
    }

    app::MachinePrefsStore store(prefsFile, /*deferWrites=*/true);
    CHECK(store.deferredWrites());
    CHECK_FALSE(store.dirty());
    CHECK(store.get(SettingId::UiTheme, 0, 9.0f) == Catch::Approx(0.0f));
    CHECK(store.get(SettingId::MidiInClock, 0, -1.0f) == Catch::Approx(1.0f));
    CHECK(store.get(SettingId::MidiOutClock, 0, -1.0f) == Catch::Approx(0.0f));
    CHECK(store.get(SettingId::MidiInStartStop, 0, -1.0f) == Catch::Approx(1.0f));
    CHECK(store.get(SettingId::MidiOutStartStop, 0, -1.0f) == Catch::Approx(0.0f));
    CHECK(store.get(SettingId::BrowsePreviewVolume, 0, -1.0f) == Catch::Approx(127.0f));
    CHECK(store.text("theme").empty());
    CHECK(store.text("ui.theme").empty());
    CHECK(store.list("library.locations") == std::vector<std::string>{"/a", "/b"});

    // Unchanged setClamped / setText must be no-ops.
    const auto rev0 = store.revision();
    store.setClamped(SettingId::BrowsePreviewVolume, 0, 127.0f);
    store.setText("library.locations", "/a\t/b");
    CHECK(store.revision() == rev0);
    CHECK_FALSE(store.dirty());
    CHECK(store.flushIfDue(100.0));

    // Leading / consecutive / trailing tabs in list().
    store.setText("tabs", "\t\talpha\t\tbeta\t");
    CHECK(store.list("tabs") == std::vector<std::string>{"alpha", "beta"});
    store.setList("empty_list", {"", "a\tb"});
    CHECK(store.text("empty_list").empty());
    CHECK(store.list("empty_list").empty());

    // Deferred flush cadence.
    CHECK(store.dirty());
    CHECK(store.flushIfDue(100.0));
    CHECK(store.dirty());
    CHECK(store.flushIfDue(100.0 + app::MachinePrefsStore::kFlushIntervalMs - 1.0));
    CHECK(store.dirty());
    CHECK(store.flushIfDue(100.0 + app::MachinePrefsStore::kFlushIntervalMs));
    CHECK_FALSE(store.dirty());
    CHECK(store.save());

    // setDeferredWrites(false) writes immediately.
    store.setDeferredWrites(false);
    CHECK_FALSE(store.deferredWrites());
    store.setClamped(SettingId::BrowseSort, 0, 1.0f);
    CHECK_FALSE(store.dirty());

    app::MachinePrefsStore reloaded(prefsFile);
    CHECK(reloaded.get(SettingId::BrowseSort, 0, -1.0f) == Catch::Approx(1.0f));

    // Empty file path clears dirty flag cleanly.
    app::MachinePrefsStore memOnly({}, /*deferWrites=*/true);
    memOnly.setClamped(SettingId::BrowseSort, 0, 1.0f);
    CHECK(memOnly.dirty());
    CHECK(memOnly.save());
    CHECK_FALSE(memOnly.dirty());

    // File path colliding with an existing directory triggers rename failure deterministically even as UID 0.
    const fs::path blockerDir = tmp.path / "prefs-is-a-dir";
    fs::create_directories(blockerDir);
    app::MachinePrefsStore failing(blockerDir, /*deferWrites=*/true);
    failing.setClamped(SettingId::BrowseSort, 0, 1.0f);
    CHECK(failing.flushIfDue(10.0));
    CHECK_FALSE(failing.flushIfDue(10.0 + app::MachinePrefsStore::kFlushIntervalMs + 1.0));
    CHECK(failing.dirty());
    std::error_code ec;
    fs::remove(fs::path(blockerDir.string() + ".tmp"), ec);
}

// ---------------------------------------------------------------------------
// 2. SystemArea
// ---------------------------------------------------------------------------
TEST_CASE("cov4 SystemArea: ExtAudioHost rows, inputsView states, removable volume and ribbon extras",
          "[app][cov4][system]")
{
    ScopedTempDir tmp("system");
    const fs::path dataDir = tmp.path / "data";
    const fs::path usbDir = tmp.path / "usb";
    fs::create_directories(dataDir);
    fs::create_directories(usbDir);

    auto basePlat =
        hal::createPlatform({{"clock", "virtual"}, {"display", "offscreen"}, {"data_root", dataDir.string()}});
    REQUIRE(basePlat.ok());
    hal::StoragePaths sp;
    sp.data = dataDir.string();
    FakeStorage fakeStorage(sp);
    fakeStorage.vols.push_back({"usb1", "MYSTICK", usbDir.string(), "vfat", true, false, false});
    FakeAudioSystem fakeAudio;
    hal::AudioDeviceInfo dev;
    dev.id = "usb-test-1";
    dev.name = "USB Test Box";
    dev.kind = hal::AudioDeviceKind::Usb;
    dev.present = true;
    dev.layouts.push_back({48000.0, 4, 4, {hal::SampleFormat::F32}});
    fakeAudio.devices.push_back(dev);
    CovPlatform plat(*basePlat.value(), fakeStorage, nullptr, &fakeAudio);
    plat.customCaps.keyboard = false;
    plat.customCaps.backlight = true;
    plat.customCaps.standby = true;
    plat.customCaps.touchCalibration = true;
    plat.customCaps.massStorage = true;

    app::EngineHost engine(2, 0, 44100.0);
    edit::CommandBus bus;
    app::SettingsValues settings;
    settings.attachProject(&bus);
    app::MidiHost midi(plat.midi(), engine, plat.threadMap(), settings, &bus);
    app::ExtAudioHost ext(fakeAudio, engine, settings, &bus, {48000.0, 256}, "master-id");
    hal::AudioFormat masterFmt{};
    masterFmt.rate = 48000.0;
    masterFmt.periodFrames = 256;
    masterFmt.periods = 3;
    masterFmt.inputChannels = 2;
    masterFmt.outputChannels = 2;
    masterFmt.format = hal::SampleFormat::F32;
    ext.describeMaster({"master-id", "Master Box", masterFmt, true});
    ext.frame(0.0);

    SpyScreenHost host;
    host.state_.scene = 1;
    host.state_.selectedTrack = 2;

    app::AppContext ctx;
    ctx.bus = &bus;
    ctx.settings = &settings;
    ctx.platform = &plat;
    ctx.midi = &midi;
    ctx.extAudio = &ext;
    ctx.host = &host;

    app::UiRouter router;
    app::registerSystemArea(router, ctx);

    const auto* uv = static_cast<const gui::screens::utility::UtilityView*>(router.view(params::RouteId::Utility));
    REQUIRE(uv != nullptr);
    CHECK(uv->audioDevice == "Master Box (master-id)");
    CHECK(uv->audioFormat.find("48 kHz") != std::string::npos);
    CHECK(uv->inputs.find("LINE IN") != std::string::npos);
    CHECK(uv->filter == "ANALOG (filter loop)");
    CHECK(uv->diskBytes >= 0.0);
    CHECK_FALSE(uv->keyboard);
    CHECK(uv->backlight);
    CHECK(uv->standby);
    CHECK(uv->touchCalibration);
    CHECK(uv->massStorage);
    CHECK(uv->libraryLocations.size() >= 2u);
    REQUIRE(uv->interfaces.size() == 1u);
    CHECK(uv->interfaceKey.empty());

    const auto* iv0 = static_cast<const gui::popups::InputSourcesView*>(router.view(params::RouteId::AudioInputs));
    REQUIRE(iv0 != nullptr);
    CHECK(iv0->lineInputs == 2);
    CHECK(iv0->state == gui::popups::InputSourcesView::State::None);
    CHECK(router.command({"audio.selectInterface", 1}));
    const auto* uv2 = static_cast<const gui::screens::utility::UtilityView*>(router.view(params::RouteId::Utility));
    REQUIRE(uv2 != nullptr);
    CHECK_FALSE(uv2->interfaceKey.empty());
    CHECK(uv2->interfaceState == "CONNECTING\xE2\x80\xA6");
    app::UiRouter router2;
    app::registerSystemArea(router2, ctx);
    const auto* iv1 = static_cast<const gui::popups::InputSourcesView*>(router2.view(params::RouteId::AudioInputs));
    REQUIRE(iv1 != nullptr);
    CHECK(iv1->state == gui::popups::InputSourcesView::State::Connecting);
    CHECK(iv1->interfaceName == "USB Test Box");

    fakeAudio.devices.clear();
    ++fakeAudio.changes;
    ext.frame(1000.0);
    app::UiRouter router3;
    app::registerSystemArea(router3, ctx);
    const auto* uv3 = static_cast<const gui::screens::utility::UtilityView*>(router3.view(params::RouteId::Utility));
    const auto* iv2 = static_cast<const gui::popups::InputSourcesView*>(router3.view(params::RouteId::AudioInputs));
    REQUIRE(uv3 != nullptr);
    REQUIRE(iv2 != nullptr);
    CHECK(uv3->interfaceState == "NOT CONNECTED");
    CHECK(iv2->state == gui::popups::InputSourcesView::State::NotConnected);
    CHECK(iv2->interfaceName == "USB Test Box");

    uv2->addLocation("");
    uv2->addLocation("/");
    uv2->addLocation("/");
    CHECK(settings.list("library.locations") == std::vector<std::string>{"/"});

    CHECK(router.command({"ribbon.selectPlace", 99, -5}));
    const auto* sv0 =
        static_cast<const gui::screens::touchstrip::TouchStripView*>(router.view(params::RouteId::UtilityTouchStrip));
    REQUIRE(sv0 != nullptr);
    CHECK(sv0->selectedSet == model::kRibbonUserSets - 1);
    CHECK(sv0->selectedPlace == 0);
    REQUIRE(sv0->extraTargets.size() >= 120u);
    CHECK_FALSE(router.command({"ribbon.assignExtra", 0, 0, -1}));
    CHECK_FALSE(router.command({"ribbon.assignExtra", 0, 0, static_cast<int>(sv0->extraTargets.size())}));
    CHECK(router.command({"ribbon.assignExtra", 0, 0, 0}));
    CHECK_FALSE(router.command({"ribbon.assignExtra", 0, 0, 0}));
    CHECK(router.command({"ribbon.pitchRange", 0, 12}));
    CHECK_FALSE(router.command({"unknown.system.cmd", 0, 0}));

    model::RibbonItem trackSpec{};
    trackSpec.target = "clap.track.42";
    trackSpec.kind = 1;
    trackSpec.clapId = 42;
    REQUIRE(domain::system::assignRibbonItem(bus, 0, 1, trackSpec));
    model::RibbonItem fxSpec{};
    fxSpec.target = "clap.fx.0.7";
    fxSpec.kind = 2;
    fxSpec.clapId = 7;
    fxSpec.scope = 0;
    REQUIRE(domain::system::assignRibbonItem(bus, 0, 2, fxSpec));

    const auto* sv1 =
        static_cast<const gui::screens::touchstrip::TouchStripView*>(router.view(params::RouteId::UtilityTouchStrip));
    REQUIRE(sv1 != nullptr);
    CHECK(sv1->user[0][0].path == "MIDI \xE2\x80\xBA CC 0");
    CHECK(sv1->user[0][0].stepped);
    CHECK(sv1->user[0][0].maxValue == Catch::Approx(127.0));
    CHECK(sv1->user[0][1].path == "PLUGIN \xE2\x80\xBA #42");
    CHECK(sv1->user[0][2].path == "FX \xE2\x80\xBA #7");

    // W6-P0-1: registerSystemArea() registers both live touch calibration commands.
    CHECK(router.hasCommand("touch.calibrate"));
    CHECK(router.hasCommand("touch.calibrationPoint"));

    app::AppContext emptyCtx;
    app::UiRouter emptyRouter;
    app::registerSystemArea(emptyRouter, emptyCtx);
    CHECK(emptyRouter.view(params::RouteId::AudioInputs) == nullptr);
    const auto* emptyStrip = static_cast<const gui::screens::touchstrip::TouchStripView*>(
        emptyRouter.view(params::RouteId::UtilityTouchStrip));
    REQUIRE(emptyStrip != nullptr);
    CHECK(emptyStrip->user[0][0].target.empty());
    CHECK_FALSE(emptyRouter.command({"ribbon.assignItem", 0, 0, 0}));
    CHECK_FALSE(emptyRouter.command({"ribbon.assignExtra", 0, 0, 0}));
    CHECK_FALSE(emptyRouter.command({"library.removeLocation", 0}));
}

// ---------------------------------------------------------------------------
// 3. GuiHost
// ---------------------------------------------------------------------------
TEST_CASE("cov4 GuiHost: atlas failure, 800x480 screenshot, screen-saver admit, letterboxing and null-engine mode",
          "[app][cov4][gui]")
{
    ScopedTempDir tmp("gui");
    const std::string atlasDir = std::string(APP_SOURCE_DIR) + "/resources/atlas";

    {
        edit::CommandBus bus;
        app::GuiHost badGui(bus, nullptr, (tmp.path / "no-atlas").string());
        platform::shared::MemorySurface surface({800, 480});
        CHECK_FALSE(badGui.frame(surface, 100.0));
        CHECK_FALSE(badGui.frame(surface, 200.0));
        CHECK(badGui.framesDrawn() == 0u);
        CHECK_FALSE(badGui.writeScreenshot((tmp.path / "never.ppm").string()));
    }

    {
        edit::CommandBus bus;
        app::PowerHost power(nullptr, nullptr, 1000.0);
        app::AppContext ctx;
        ctx.power = &power;
        app::GuiHost gui(bus, nullptr, atlasDir, tmp.path / "gui-settings.txt", ctx);
        platform::shared::MemorySurface small({800, 480});
        REQUIRE(gui.frame(small, 1000.0));
        CHECK(gui.framesDrawn() == 1u);

        const fs::path ppm = tmp.path / "frame.ppm";
        REQUIRE(gui.writeScreenshot(ppm.string()));
        const auto bytes = readBinaryBytes(ppm);
        const std::string header = "P6\n800 480\n255\n";
        REQUIRE(bytes.size() == header.size() + static_cast<std::size_t>(800 * 480 * 3));
        CHECK(std::string_view(bytes.data(), header.size()) == header);

        CHECK_FALSE(gui.writeScreenshot((tmp.path / "no-such-dir" / "bad.ppm").string()));
        CHECK_FALSE(gui.shell().command({"no.such.command", 1, 2, 3}));

        const double dimAt = 1000.0 + domain::PowerPolicy::kScreenSaverMs + 1000.0;
        REQUIRE(gui.frame(small, dimAt));
        REQUIRE(power.dimmed());
        CHECK_FALSE(gui.frame(small, dimAt + 20.0));
        CHECK(gui.idle());

        const auto beforeDrawn = gui.framesDrawn();
        gui.touch(makeTouchEvent(hal::TouchEvent::Kind::Down, 100, 100), dimAt + 50.0);
        CHECK_FALSE(power.dimmed());
        gui.touch(makeTouchEvent(hal::TouchEvent::Kind::Move, 110, 100), dimAt + 60.0);
        gui.touch(makeTouchEvent(hal::TouchEvent::Kind::Up, 110, 100), dimAt + 70.0);
        REQUIRE(gui.frame(small, dimAt + 80.0));
        CHECK(gui.framesDrawn() == beforeDrawn + 1u);

        const double dimAt2 = dimAt + 80.0 + domain::PowerPolicy::kScreenSaverMs + 1000.0;
        REQUIRE(gui.frame(small, dimAt2));
        REQUIRE(power.dimmed());
        gui.control(makeControlEvent(hal::ControlEvent::Kind::Press, hal::Control::Play, 127), dimAt2 + 10.0);
        CHECK_FALSE(power.dimmed());
        gui.control(makeControlEvent(hal::ControlEvent::Kind::Pressure, hal::Control::Play, 64), dimAt2 + 20.0);
        gui.control(makeControlEvent(hal::ControlEvent::Kind::Release, hal::Control::Play, 0), dimAt2 + 30.0);
        gui.control(makeControlEvent(hal::ControlEvent::Kind::Press, hal::Control::Pad1, 100), dimAt2 + 40.0);
        gui.control(makeControlEvent(hal::ControlEvent::Kind::Release, hal::Control::Pad1, 0), dimAt2 + 50.0);
    }

    {
        edit::CommandBus bus;
        app::GuiHost gui(bus, nullptr, atlasDir);
        platform::shared::MemorySurface large({1400, 900});
        REQUIRE(gui.frame(large, 100.0));
        CHECK(large.frames() >= 1u);

        platform::shared::MemorySurface tiny({640, 400});
        REQUIRE(gui.frame(tiny, 200.0));
        CHECK(tiny.frames() >= 1u);
    }
}

// ---------------------------------------------------------------------------
// 4. SurfaceHost
// ---------------------------------------------------------------------------
TEST_CASE("cov4 SurfaceHost: power swallow, fixedVelocity, analogFilter, MidiActivity/MidiParam and lamp throttle",
          "[app][cov4][surface]")
{
    ScopedTempDir tmp("surface");
    auto basePlat =
        hal::createPlatform({{"clock", "virtual"}, {"display", "offscreen"}, {"data_root", tmp.path.string()}});
    REQUIRE(basePlat.ok());
    hal::StoragePaths sp;
    sp.data = tmp.path.string();
    FakeStorage fakeStorage(sp);
    FakePanel fakePanel;
    CovPlatform plat(*basePlat.value(), fakeStorage, &fakePanel);

    edit::CommandBus bus;
    app::EngineHost engine(2, 0, 44100.0);
    app::SettingsValues settings;
    settings.attachProject(&bus);
    app::AppContext ctx;
    ctx.bus = &bus;
    ctx.engine = &engine;
    ctx.settings = &settings;
    ctx.platform = &plat;
    app::GuiHost gui(bus, &engine, "", {}, ctx);
    auto& surf = gui.surface();

    surf.control(makeControlEvent(hal::ControlEvent::Kind::Press, hal::Control::Power, 127), 100.0);
    surf.control(makeControlEvent(hal::ControlEvent::Kind::Release, hal::Control::Power, 0), 110.0);

    settings.set("pads.velocity", 0, 0.0f);
    CHECK(surf.frame(500.0, nullptr));
    CHECK(fakePanel.fixedVelocityCalls >= 1);
    CHECK(fakePanel.lastFixedVelocity);
    CHECK(fakePanel.lampCommits == 1);

    auto& vals = gui.shell().values();
    if (vals.spec("afs.active") != nullptr)
    {
        const float before = vals.get("afs.active", 0);
        surf.control(makeControlEvent(hal::ControlEvent::Kind::Press, hal::Control::AfsActive, 127), 510.0);
        CHECK(vals.get("afs.active", 0) != Catch::Approx(before));
    }
    if (vals.spec("afs.drive") != nullptr)
    {
        surf.control(makeControlEvent(hal::ControlEvent::Kind::Value, hal::Control::AfsDrive, 512), 520.0);
        CHECK(vals.get("afs.drive", 0) == Catch::Approx(512.0f));
        surf.control(makeControlEvent(hal::ControlEvent::Kind::Press, hal::Control::AfsDrive, 100), 525.0);
        CHECK(vals.get("afs.drive", 0) == Catch::Approx(512.0f));
    }
    if (vals.spec("afs.hpCutoff") != nullptr)
    {
        surf.control(makeControlEvent(hal::ControlEvent::Kind::Value, hal::Control::AfsHpCutoff, 300), 530.0);
        CHECK(vals.get("afs.hpCutoff", 0) == Catch::Approx(300.0f));
    }

    int seenEvents = 0;
    surf.engineEvent = [&seenEvents](const engine::EngineEvent&) { ++seenEvents; };

    engine::EngineEvent midiIn{};
    midiIn.kind = engine::EngineEvent::Kind::MidiActivity;
    midiIn.step = 0;
    REQUIRE(engine.engine().events().pushEvent(midiIn));
    engine::EngineEvent midiOut{};
    midiOut.kind = engine::EngineEvent::Kind::MidiActivity;
    midiOut.step = 1;
    REQUIRE(engine.engine().events().pushEvent(midiOut));

    const auto* volSpec = params::find("track.volume");
    REQUIRE(volSpec != nullptr);
    engine::EngineEvent mpValid{};
    mpValid.kind = engine::EngineEvent::Kind::MidiParam;
    mpValid.value = static_cast<std::int16_t>(volSpec->id);
    mpValid.step = 0;
    mpValid.track = 0;
    mpValid.amount = 77.0f;
    REQUIRE(engine.engine().events().pushEvent(mpValid));

    engine::EngineEvent mpNan = mpValid;
    mpNan.amount = std::numeric_limits<float>::quiet_NaN();
    REQUIRE(engine.engine().events().pushEvent(mpNan));
    engine::EngineEvent mpOob = mpValid;
    mpOob.value = static_cast<std::int16_t>(params::kParamCount + 5);
    REQUIRE(engine.engine().events().pushEvent(mpOob));
    engine::EngineEvent mpOobTrack = mpValid;
    mpOobTrack.track = static_cast<std::uint8_t>(base::kTracks);
    REQUIRE(engine.engine().events().pushEvent(mpOobTrack));

    engine::UiFeed feed{};
    feed.playing = true;
    feed.ppq = 1.25;
    feed.heardPpq = 1.25;
    feed.patternStartPpq = 0.0;
    feed.bpm = 120.0f;
    feed.afsLooping = true;
    CHECK(surf.frame(600.0, &feed));
    CHECK(gui.shell().state().midiInAtMs == Catch::Approx(600.0));
    CHECK(gui.shell().state().midiOutAtMs == Catch::Approx(600.0));
    CHECK(seenEvents == 6);
    CHECK(params::get(bus.project(), volSpec->id, base::Scope::ofTrack(base::SceneIndex{0}, base::TrackIndex{0}))
              .value_or(-1.0) == Catch::Approx(77.0));
    CHECK(fakePanel.lampCommits == 2);

    surf.frame(605.0, &feed);
    CHECK(fakePanel.lampCommits == 2);
    surf.frame(630.0, &feed);
    CHECK(fakePanel.lampCommits == 3);

    bus.replaceProject(std::make_unique<model::Project>());
    surf.frame(650.0, &feed);

    app::SurfaceHost bare(gui.shell(), bus, nullptr, nullptr, nullptr);
    CHECK(bare.frame(1000.0, nullptr));
}

// ---------------------------------------------------------------------------
// 5. FxKeys
// ---------------------------------------------------------------------------
TEST_CASE("cov4 FxKeys: multi-chain slots, sync .div keys, options, p-locks and fillSlotPages", "[app][cov4][fxkeys]")
{
    edit::CommandBus bus;
    app::AppContext ctx;
    ctx.bus = &bus;
    app::track::Shared shared(ctx);
    app::track::FxKeys keys(shared);

    const auto* multiDelay = fx::EffectRegistry::builtin().find("multiDelay");
    const auto* insertDelay = fx::EffectRegistry::builtin().find("delay");
    const auto* ducker = fx::EffectRegistry::builtin().find("ducker");
    REQUIRE(multiDelay != nullptr);
    REQUIRE(insertDelay != nullptr);
    REQUIRE(ducker != nullptr);

    CHECK(keys.spec("no.such.key") == nullptr);
    CHECK(keys.get("no.such.key", 0) == Catch::Approx(0.0f));
    CHECK(keys.defaultOf("no.such.key") == Catch::Approx(0.0f));
    CHECK(keys.knobOf("no.such.key") == -1);
    CHECK(keys.effectOf("no.such.key").empty());
    CHECK(keys.slotOf("no.such.key") == -1);
    keys.set("no.such.key", 0, 0.5f);
    CHECK(keys.knobKey(0, *multiDelay, "invalid", false).empty());
    CHECK(keys.optionKey(0, "invalid").empty());
    CHECK(keys.knobKey({domain::ChainTarget::Track, 0, 99}, *multiDelay, "fx.multiDelay.time", false).empty());
    CHECK(keys.knobKey({domain::ChainTarget::Track, 0, 0}, *multiDelay, "bad", false).empty());
    CHECK(keys.optionKey({domain::ChainTarget::Track, 0, 99}, "fx.multiDelay.sync").empty());
    CHECK(keys.optionKey({domain::ChainTarget::Track, 0, 0}, "bad").empty());

    const domain::ChainAddress addrs[] = {
        {domain::ChainTarget::Track, 0, 0},
        {domain::ChainTarget::Track, 0, base::kTrackChainMax - 1},
        {domain::ChainTarget::Rack, 0, 0},
        {domain::ChainTarget::Send, 0, 0},
        {domain::ChainTarget::Send, 1, base::kSendChainMax - 1},
        {domain::ChainTarget::Master, 0, 1},
    };
    for (const auto& addr : addrs)
    {
        const auto kTimeFree = keys.knobKey(addr, *multiDelay, "fx.multiDelay.time", false);
        const auto kTimeSync = keys.knobKey(addr, *multiDelay, "fx.multiDelay.time", true);
        const auto kSpread = keys.knobKey(addr, *multiDelay, "fx.multiDelay.spread", false);
        const auto kType = keys.optionKey(addr, "fx.multiDelay.type1");
        const auto kSync = keys.optionKey(addr, "fx.multiDelay.sync");
        REQUIRE_FALSE(kTimeFree.empty());
        REQUIRE_FALSE(kTimeSync.empty());
        REQUIRE_FALSE(kSpread.empty());
        REQUIRE_FALSE(kType.empty());
        REQUIRE_FALSE(kSync.empty());
        CHECK(keys.knobOf(kSpread) == 4);
        CHECK(keys.effectOf(kSpread) == "multiDelay");

        CHECK(keys.get(kSpread, 0) == Catch::Approx(keys.defaultOf(kSpread)));
        keys.set(kSpread, 0, 0.25f);
        CHECK(keys.get(kSpread, 0) == Catch::Approx(keys.defaultOf(kSpread)));

        REQUIRE(domain::selectChainFxType(bus, 0, addr, model::EffectType::MultiDelay));
        keys.set(kSpread, 0, 0.8f);
        CHECK(keys.get(kSpread, 0) == Catch::Approx(0.8f));
        keys.set(kType, 0, 2.0f);
        CHECK(keys.get(kType, 0) == Catch::Approx(2.0f));
        keys.set(kSync, 0, 1.0f);
        CHECK(keys.get(kSync, 0) == Catch::Approx(1.0f));

        char buf[64]{};
        CHECK(keys.spec(kTimeFree)->formatValue(0.5f, buf, static_cast<int>(sizeof(buf))) > 0);
        CHECK(keys.spec(kTimeSync)->formatValue(0.5f, buf, static_cast<int>(sizeof(buf))) > 0);
        CHECK(keys.spec(kType)->formatValue(2.0f, buf, static_cast<int>(sizeof(buf))) > 0);
        CHECK(keys.spec(kSync)->formatValue(1.0f, buf, static_cast<int>(sizeof(buf))) > 0);
        CHECK(std::string_view(buf) == "ON");
    }

    CHECK(keys.keyOfKnob(0, "delay", 0, true) == "fx1.delay.time.div");
    CHECK(keys.keyOfKnob(0, "delay", 1, true) == "fx1.delay.feedback");

    float locked = 0.0f;
    CHECK_FALSE(keys.lockOf("no.such", 0, 1, locked));
    CHECK_FALSE(keys.lockOf("fx1.multiDelay.sync", 0, 1, locked));
    CHECK_FALSE(keys.lockOf("send.multiDelay.time", 0, 1, locked));
    CHECK_FALSE(keys.lockOf("trk2.multiDelay.time", 0, 1, locked));
    CHECK_FALSE(keys.lockOf("fx1.multiDelay.time", 0, 0, locked));
    CHECK_FALSE(keys.lockOf("fx1.multiDelay.time", 0, base::kStepsPerPattern + 1, locked));
    keys.setLock("fx1.multiDelay.time", 0, 0, 0.5f);
    keys.setLock("fx1.multiDelay.time", 0, 1, 0.65f);
    REQUIRE(keys.lockOf("fx1.multiDelay.time", 0, 1, locked));
    CHECK(locked == Catch::Approx(0.65f));

    std::array<std::string_view, base::kKnobs> p1{};
    std::array<std::string_view, base::kKnobs> p2{};
    int pageCount = 0;
    keys.fillSlotPages(domain::ChainTarget::Track, 99, *multiDelay, false, p1, p2, pageCount);
    CHECK(pageCount == 1);

    keys.fillSlotPages(domain::ChainTarget::Send, 1, 2, *multiDelay, true, p1, p2, pageCount);
    CHECK(pageCount == 2);
    CHECK(p1[0] == "sendb2.multiDelay.time.div");
    CHECK_FALSE(p2[0].empty());

    keys.fillSlotPages(domain::ChainTarget::Track, 0, *ducker, true, p1, p2, pageCount);
    CHECK(pageCount == 2);
    CHECK(p1[0] == "fx1.ducker.attack.div");
}

// ---------------------------------------------------------------------------
// 6. EffectsMatrix
// ---------------------------------------------------------------------------
TEST_CASE("cov4 EffectsMatrix: chain/matrix views, fallback labels, bounds checks and matrix.* commands",
          "[app][cov4][matrix]")
{
    edit::CommandBus bus;
    {
        auto p = std::make_unique<model::Project>();
        p->scenes[0].tracks[0].name = "Lead";
        p->scenes[0].tracks[1].type = model::TrackType::Sample;
        p->scenes[0].tracks[1].playback.sample = "sha256:s1";
        model::SampleRef sref{};
        sref.id = "sha256:s1";
        sref.path = "$Lib/Samples/hat.wav";
        sref.name = "ClosedHat";
        p->samples.push_back(sref);
        p->scenes[0].tracks[2].type = model::TrackType::Sample;
        p->scenes[0].tracks[2].playback.sample = "sha256:missing";
        p->scenes[0].tracks[3].type = model::TrackType::Thru;
        p->scenes[0].tracks[3].thruBypass = true;
        p->scenes[0].tracks[0].chainSlot(0).type = model::EffectType::Chorus;
        p->scenes[0].tracks[0].chainSlot(1).type = model::EffectType::Reverb;
        p->scenes[0].tracks[0].chainSlot(1).bypass = true;
        p->scenes[0].bus.name = "RackOne";
        p->scenes[0].bus.chainSlot(0).type = model::EffectType::Compressor;
        p->scenes[1].name = "SceneTwoName";
        p->sendChainSlot(0).type = model::EffectType::SendDelay;
        p->sendBChainSlot(0).type = model::EffectType::MultiDelay;
        p->masterChainSlot(0).type = model::EffectType::MasterLimiter;
        p->settings.afs.enabled = true;
        p->settings.afs.targetKind = model::AfsTargetKind::Track;
        p->settings.afs.sendTrack = 3;
        p->settings.afs.routeMode = model::AfsRouteMode::Pre;
        p->routing.assignMode = model::AssignMode::EightChannel;
        p->routing.headphoneSource = 20;
        p->routing.fxMode = model::FxMode::Master;
        bus.replaceProject(std::move(p));
    }

    app::AppContext ctx;
    ctx.bus = &bus;
    app::UiRouter router;
    SpyScreenHost host(&router.values());
    ctx.host = &host;
    app::track::Shared shared(ctx);
    app::track::registerEffects(router, shared);

    const auto* dc = static_cast<const gui::screens::DeviceChainView*>(router.view(params::RouteId::DeviceChain));
    REQUIRE(dc != nullptr);
    CHECK(dc->scopes[0].capacity == base::kMasterChainMax);
    CHECK(dc->scopes[1].capacity == base::kRackChainMax);
    CHECK(dc->scopes[2].capacity == base::kTrackChainMax);
    CHECK(dc->sendA.capacity == base::kSendChainMax);
    CHECK(dc->sendB.capacity == base::kSendChainMax);
    CHECK(dc->scopes[2].slots[0].effect == "chorus");
    CHECK(dc->changes != 0u);

    const auto* dm = static_cast<const gui::screens::DeviceMatrixView*>(router.view(params::RouteId::DeviceMatrix));
    REQUIRE(dm != nullptr);
    CHECK(dm->trackOutputs[0].name.view() == "Lead");
    CHECK(dm->trackOutputs[1].name.view() == "ClosedHat");
    CHECK(dm->trackOutputs[2].name.view() == "T03");
    CHECK(dm->trackOutputs[3].isThru);
    CHECK(dm->trackOutputs[3].thruBypass);
    CHECK(dm->rackOutputs[0].name.view() == "RackOne");
    CHECK(dm->rackOutputs[1].name.view() == "SceneTwoName");
    CHECK(dm->rackOutputs[2].name.view() == "R03");
    CHECK(dm->totalActiveDevices == 5);
    CHECK(dm->afs.active);
    CHECK(dm->afs.track == 3);
    CHECK_FALSE(dm->afs.postFx);
    CHECK(dm->headphoneSource == 12);

    CHECK_FALSE(router.command({"device.matrix.select", -1, 0, 0}));
    CHECK_FALSE(router.command({"device.matrix.select", 5, 0, 0}));
    CHECK_FALSE(router.command({"device.matrix.select", 0, 0, base::kMasterChainMax}));
    CHECK_FALSE(router.command({"device.matrix.select", 1, -1, 0}));
    CHECK_FALSE(router.command({"device.matrix.select", 1, base::kRacks, 0}));
    CHECK_FALSE(router.command({"device.matrix.select", 1, 0, base::kRackChainMax}));
    CHECK_FALSE(router.command({"device.matrix.select", 2, -1, 0}));
    CHECK_FALSE(router.command({"device.matrix.select", 2, base::kTracks, 0}));
    CHECK_FALSE(router.command({"device.matrix.select", 2, 0, base::kTrackChainMax}));
    CHECK_FALSE(router.command({"device.matrix.select", 3, 0, base::kSendChainMax}));
    CHECK_FALSE(router.command({"device.matrix.select", 4, 0, base::kSendChainMax}));

    CHECK(router.command({"device.matrix.select", 2, 0, 0}));
    CHECK(router.command({"device.matrix.open", 2, 0, 0}));
    CHECK(host.opened.back() == "device.fx");
    CHECK(router.command({"device.matrix.open", 2, 0, 2}));
    CHECK(host.opened.back() == "fx.select");
    CHECK_FALSE(router.command({"device.matrix.open", 9, 0, 0}));

    CHECK_FALSE(router.command({"device.matrix.toggleBypass", 2, 0, 3}));
    CHECK(router.command({"device.matrix.toggleBypass", 2, 0, 0}));
    CHECK(bus.project().scenes[0].tracks[0].chainSlot(0).bypass);

    CHECK_FALSE(router.command({"device.matrix.move", -1, 0, 1}));
    CHECK_FALSE(router.command({"device.matrix.move", 7, 0, 1}));
    CHECK_FALSE(router.command({"device.matrix.move", 2, 0, 0}));
    CHECK_FALSE(router.command({"device.matrix.move", 16 + 9, 0, 1}));
    CHECK(router.command({"device.matrix.move", 2, 0, 1}));
    CHECK(bus.project().scenes[0].tracks[0].chainSlot(1).type == model::EffectType::Chorus);
    CHECK(router.command({"device.matrix.move", 18, 1, 0}));
    CHECK(bus.project().scenes[0].tracks[0].chainSlot(0).type == model::EffectType::Chorus);

    CHECK(router.command({"device.matrix.setRack", 99}));
    dm = static_cast<const gui::screens::DeviceMatrixView*>(router.view(params::RouteId::DeviceMatrix));
    CHECK(dm->selectedRack == base::kRacks - 1);
    CHECK(router.command({"device.matrix.setRack", -5}));
    dm = static_cast<const gui::screens::DeviceMatrixView*>(router.view(params::RouteId::DeviceMatrix));
    CHECK(dm->selectedRack == 0);

    CHECK_FALSE(router.command({"device.matrix.setOutput", -1, 0, 0}));
    CHECK_FALSE(router.command({"device.matrix.setOutput", 3, 0, 0}));
    CHECK_FALSE(router.command({"device.matrix.setOutput", 2, 2, 0}));
    CHECK_FALSE(router.command({"device.matrix.setOutput", 2, 0, static_cast<int>(model::OutputAssign::Mono1)}));
    CHECK(router.command({"device.matrix.setOutput", 2, 0, static_cast<int>(model::OutputAssign::Out34)}));
    CHECK(bus.project().settings.sendAOutput == model::OutputAssign::Out34);
    CHECK(router.command({"device.matrix.setOutput", 2, 1, static_cast<int>(model::OutputAssign::Out56)}));
    CHECK(bus.project().settings.sendBOutput == model::OutputAssign::Out56);
    CHECK_FALSE(router.command({"device.matrix.setOutput", 0, 0, 99}));
    CHECK_FALSE(router.command({"device.matrix.setOutput", 0, -1, 0}));
    CHECK_FALSE(router.command({"device.matrix.setOutput", 0, base::kRacks, 0}));
    CHECK_FALSE(router.command({"device.matrix.setOutput", 1, -1, 0}));
    CHECK_FALSE(router.command({"device.matrix.setOutput", 1, base::kTracks, 0}));
    CHECK(router.command({"device.matrix.setOutput", 0, 0, static_cast<int>(model::OutputAssign::Out34)}));
    CHECK(bus.project().scenes[0].bus.output == model::OutputAssign::Out34);
    CHECK(router.command({"device.matrix.setOutput", 1, 0, static_cast<int>(model::OutputAssign::Mono2)}));
    CHECK(bus.project().scenes[0].tracks[0].output == model::OutputAssign::Mono2);

    ctx.host = nullptr;
    CHECK_FALSE(router.command({"device.matrix.open", 2, 0, 0}));
}

// ---------------------------------------------------------------------------
// 7. Browse
// ---------------------------------------------------------------------------
TEST_CASE("cov4 Browse: tree navigation, search, settings, load, preview, delete confirmation and error path",
          "[app][cov4][browse]")
{
    ScopedTempDir tmp("browse");
    const fs::path libDir = tmp.path / "lib";
    const fs::path drumsDir = libDir / "Samples" / "Drums";
    const fs::path emptyDir = libDir / "Samples" / "Empty";
    fs::create_directories(drumsDir);
    fs::create_directories(emptyDir);
    const fs::path kickFile = drumsDir / "kick.wav";
    const fs::path snareFile = drumsDir / "snare.wav";
    writeSimpleWav(kickFile, 2000, 110.0);
    writeSimpleWav(snareFile, 2000, 330.0);
    std::ofstream(kickFile.string() + ".dat") << "sidecar";

    {
        edit::CommandBus bus;
        app::AppContext ctx;
        ctx.bus = &bus;
        app::UiRouter router;
        app::track::Shared shared(ctx);
        app::track::registerBrowse(router, shared);
        CHECK(router.view(params::RouteId::Browse) == nullptr);
        CHECK_FALSE(router.command({"browse.open", 0}));
    }

    edit::CommandBus bus;
    app::SettingsValues settings;
    settings.attachProject(&bus);
    app::SampleHost samples(base::threads::ThreadMap{}, libDir, [] { return fs::path{}; });
    app::EngineHost engine(2, 0, 44100.0);
    samples.attach(engine);
    struct SampleDetachGuard
    {
        app::SampleHost& s;
        ~SampleDetachGuard() { s.detach(); }
    } detachGuard{samples};
    app::AppContext ctx;
    ctx.bus = &bus;
    ctx.engine = &engine;
    ctx.samples = &samples;
    ctx.settings = &settings;
    app::UiRouter router;
    SpyScreenHost host(&router.values());
    ctx.host = &host;
    app::track::Shared shared(ctx);
    app::track::registerBrowse(router, shared);

    auto& vals = router.values();
    for (const std::string_view key : {"browse.filterType", "browse.sort", "browse.preview", "browse.previewVolume",
                                       "browse.previewMonitor", "browse.loadTo", "browse.info"})
    {
        const auto* spec = vals.spec(key);
        REQUIRE(spec != nullptr);
        char buf[64]{};
        CHECK(spec->formatValue(spec->minValue, buf, static_cast<int>(sizeof(buf))) > 0);
    }
    vals.set("browse.previewVolume", 0, std::numeric_limits<float>::quiet_NaN());
    CHECK(vals.get("browse.previewVolume", 0) == Catch::Approx(50.0f));
    vals.set("browse.info", 0, 99.0f);
    CHECK(vals.get("browse.info", 0) == Catch::Approx(0.0f));
    vals.set("browse.previewMonitor", 0, 1.0f);
    vals.set("browse.preview", 0, 1.0f);

    const auto getView = [&]() -> const gui::screens::BrowseView&
    {
        const auto* v = static_cast<const gui::screens::BrowseView*>(router.view(params::RouteId::Browse));
        REQUIRE(v != nullptr);
        return *v;
    };

    REQUIRE(router.command({"browse.resume", 0}));
    CHECK_FALSE(getView().rows.empty());
    CHECK_FALSE(router.command({"browse.toggle", -1, 0}));

    const auto findRow = [&](std::string_view name) -> int
    {
        const auto& rows = getView().rows;
        for (std::size_t i = 0; i < rows.size(); ++i)
            if (rows[i].name == name)
                return static_cast<int>(i);
        return -1;
    };
    const int libRow = findRow("Library");
    REQUIRE(libRow >= 0);
    REQUIRE(router.command({"browse.toggle", libRow, 0}));
    const int samplesRow = findRow("Samples");
    REQUIRE(samplesRow >= 0);
    REQUIRE(router.command({"browse.toggle", samplesRow, 0}));
    const int emptyRow = findRow("Empty");
    REQUIRE(emptyRow >= 0);
    REQUIRE(router.command({"browse.toggle", emptyRow, 0}));
    CHECK(findRow("Empty") >= 0);
    REQUIRE(router.command({"browse.toggle", emptyRow, 1}));

    const int drumsRow = findRow("Drums");
    REQUIRE(drumsRow >= 0);
    REQUIRE(router.command({"browse.toggle", drumsRow, 0}));
    const int kickRow = findRow("kick.wav");
    REQUIRE(kickRow >= 0);

    REQUIRE(router.command({"browse.focus", kickRow}));
    CHECK_FALSE(getView().freeSpace.empty());
    REQUIRE(router.command({"browse.focus", -1}));
    CHECK(getView().freeSpace.empty());
    REQUIRE(router.command({"browse.preview", drumsRow}));
    REQUIRE(router.command({"browse.preview", kickRow}));
    CHECK_FALSE(router.command({"browse.load", 0, -1, 0}));
    CHECK_FALSE(router.command({"browse.load", 0, drumsRow, 0}));
    REQUIRE(router.command({"browse.load", 0, kickRow, 0}));
    samples.workers().drain();
    samples.frame();
    REQUIRE(router.command({"browse.load", 1, kickRow, 2}));
    samples.workers().drain();
    samples.frame();
    CHECK(router.command({"browse.unload", 0}));

    REQUIRE(router.command({"browse.search.no_such_sample_xyz"}));
    CHECK(getView().title.find("TEXT:") != std::string_view::npos);
    REQUIRE(getView().rows.size() == 1u);
    CHECK(getView().rows[0].kind == gui::TreeRowModel::Kind::Message);
    REQUIRE(router.command({"browse.search.kick"}));
    CHECK(findRow("kick.wav") == 0);
    REQUIRE(router.command({"browse.resume", 0}));
    CHECK(findRow("kick.wav") == 0);
    REQUIRE(router.command({"browse.search."}));
    CHECK(getView().title.empty());

    domain::SampleLoad loadInfo{};
    loadInfo.ref.id = "sha256:kick";
    loadInfo.ref.path = "$Lib/Samples/Drums/kick.wav";
    loadInfo.ref.name = "kick";
    loadInfo.frames = 2000;
    REQUIRE(domain::assignSample(bus, 0, 0, loadInfo));
    const int kickAgain = findRow("kick.wav");
    REQUIRE(kickAgain >= 0);
    CHECK_FALSE(router.command({"browse.delete", -1}));
    REQUIRE(router.command({"browse.delete", kickAgain}));
    REQUIRE_FALSE(host.messages.empty());
    host.messages.back().onResult(0);
    CHECK(fs::exists(kickFile));
    host.messages.back().onResult(1);
    CHECK_FALSE(fs::exists(kickFile));
    CHECK_FALSE(fs::exists(fs::path(kickFile.string() + ".dat")));

    const int snareRow = findRow("snare.wav");
    REQUIRE(snareRow >= 0);
    REQUIRE(router.command({"browse.delete", snareRow}));
    fs::remove(snareFile);
    fs::create_directories(snareFile / "nested");
    const std::size_t msgsBefore = host.messages.size();
    host.messages.back().onResult(1);
    CHECK(host.messages.size() == msgsBefore + 1u);
    CHECK(host.messages.back().title == "Can't delete");
}

// ---------------------------------------------------------------------------
// 8. SamplingEdit
// ---------------------------------------------------------------------------
TEST_CASE(
    "cov4 SamplingEdit: offline edits, silence normalize, autoTrim, autoNormalize, zeroCross, selectTake and discard",
    "[app][cov4][sampling]")
{
    ScopedTempDir tmp("sampling");
    const fs::path libDir = tmp.path / "lib";
    fs::create_directories(libDir);

    edit::CommandBus bus;
    app::SampleHost samples(base::threads::ThreadMap{}, libDir, [] { return fs::path{}; });
    app::AppContext ctx;
    ctx.bus = &bus;
    ctx.samples = &samples;
    app::UiRouter router;
    SpyScreenHost host(&router.values());
    ctx.host = &host;
    app::registerAreas(router, ctx);

    const auto cmd = [&](std::string_view id, int a = 0, int b = 0, int c = 0)
    { return router.command({id, a, b, c}); };
    const auto view = [&]() -> const gui::screens::SamplingView&
    {
        const auto* v = static_cast<const gui::screens::SamplingView*>(router.view("sampling"));
        REQUIRE(v != nullptr);
        return *v;
    };

    CHECK_FALSE(cmd("sampling.normalize", 0, 0));
    CHECK_FALSE(cmd("sampling.autoTrim", 0, 0));
    CHECK_FALSE(cmd("sampling.autoNormalize", 0));
    CHECK_FALSE(cmd("sampling.zeroCross", 0));
    CHECK_FALSE(cmd("sampling.selectTake", -1));
    CHECK_FALSE(cmd("sampling.selectTake", 0));
    CHECK_FALSE(cmd("sampling.discard", 0, 0));
    CHECK_FALSE(view().canAutoProcess);

    REQUIRE(cmd("sampling.screen", 1));
    REQUIRE(cmd("sampling.record", 0, 0));
    auto* hub = const_cast<cap::CaptureHub*>(view().hub);
    REQUIRE(hub != nullptr);
    std::vector<float> block(4096, 0.0f);
    hub->ring.write(block.data(), nullptr, 4096);
    for (std::size_t i = 0; i < 4096; ++i)
        block[i] = 0.25f * static_cast<float>(std::sin(0.05 * static_cast<double>(i)));
    hub->ring.write(block.data(), nullptr, 4096);
    std::fill(block.begin(), block.end(), 0.0f);
    hub->ring.write(block.data(), nullptr, 4096);

    hub->status.takeStart = 0;
    hub->status.takeEnd = 12288;
    hub->status.takeTrack = 0;
    hub->status.takeScene = 0;
    hub->status.takeChannels = 1;
    hub->status.takeSeq = hub->status.takeSeq + 1;
    hub->status.state = static_cast<std::int32_t>(cap::RecState::Done);
    router.frame(0);
    samples.workers().drain();
    samples.frame();
    router.frame(0);

    REQUIRE(view().canAutoProcess);
    CHECK(view().takeCount >= 1);
    CHECK(view().activeDurationFrames == 12288);

    CHECK(cmd("sampling.autoNormalize", 0));
    CHECK(cmd("sampling.autoNormalize", -60));
    CHECK(cmd("sampling.autoTrim", -30, 1));
    CHECK(view().activeDurationFrames < 12288);

    CHECK(cmd("sampling.zeroCross", 0));
    CHECK(cmd("sampling.zeroCross", 1));
    CHECK(cmd("sampling.zeroCross", 2));

    CHECK_FALSE(cmd("sampling.saveSelection....", 0, 0, 0));
    CHECK_FALSE(cmd("sampling.saveSelection.   ", 0, 0, 0));
    CHECK(cmd("sampling.fadeIn", 0, 0));
    samples.workers().drain();
    samples.frame();
    CHECK(cmd("sampling.fadeOut", 0, 0));
    samples.workers().drain();
    samples.frame();
    CHECK(cmd("sampling.normalize", 0, 0));
    samples.workers().drain();
    samples.frame();
    CHECK(cmd("sampling.saveSelection.My:Take/Name ", 0, 0, 0));
    CHECK(cmd("sampling.saveSelection.My:Take/Name ", 0, 0, 1));
    samples.workers().drain();
    samples.frame();
    CHECK(fs::exists(libDir / "Recordings" / "My_Take_Name.wav"));
    CHECK(fs::exists(libDir / "Recordings" / "My_Take_Name 2.wav"));
    CHECK(cmd("sampling.saveSelection.///", 0, 0, 0));
    CHECK(fs::exists(libDir / "Recordings" / "___.wav"));

    CHECK_FALSE(cmd("sampling.selectTake", 99));

    auto* silent = dsp::allocateSampleBuffer(256, 1, 44100.0);
    REQUIRE(silent != nullptr);
    samples.adoptAndInstallLiveBuffer(0, 1, silent);
    host.state_.selectedTrack = 2;
    CHECK_FALSE(cmd("sampling.normalize", 1, 0));
}

// ---------------------------------------------------------------------------
// 9. PluginHost & 10. PluginPresets (unconditional non-CLAP error paths)
// ---------------------------------------------------------------------------
TEST_CASE("cov4 PluginHost and PluginPresets: null-instance, OOB and unscanned edge cases",
          "[app][cov4][plugin][presets]")
{
    ScopedTempDir tmp("plugin-null");

    {
        app::PluginPresets lib((tmp.path / "presets").string());
        NullPresetSlot slot;
        CHECK(lib.entries(slot).empty());
        CHECK_FALSE(lib.save(slot, "Valid", false).ok());
        CHECK_FALSE(lib.save(slot, "../bad", false).ok());
        CHECK_FALSE(lib.remove(slot, "Valid").ok());
        CHECK_FALSE(lib.rename(slot, "A", "B").ok());
        CHECK_FALSE(lib.rename(slot, "A", "../bad").ok());
        app::PluginPresets::Entry e{};
        e.kind = app::PluginPresets::Entry::Kind::Init;
        CHECK_FALSE(lib.load(slot, e).ok());
        CHECK_FALSE(app::PluginPresets::modified(slot));
        slot.mk.name = "Saved";
        slot.mk.snapshot = "sha256:aaa";
        slot.stId = "sha256:bbb";
        CHECK(app::PluginPresets::modified(slot));

        app::PresetSource src(lib, [] { return std::make_unique<NullPresetSlot>(); });
        gui::PresetInfo info{};
        CHECK_FALSE(src.info(info));
        std::vector<gui::PresetItem> items;
        std::uint64_t tok = 0;
        CHECK_FALSE(src.list(items, tok));
        std::string msg;
        CHECK(src.save(tok, "X", false, msg) == gui::PresetSource::Saved::Failed);
        CHECK_FALSE(src.load(tok, 0, msg));
        CHECK_FALSE(src.remove(tok, 0, msg));
        CHECK(src.rename(tok, 0, "Y", msg) == gui::PresetSource::Saved::Failed);
    }

    {
        plugin::clap::DsoRegistry reg;
        app::EngineHost engine(2, 0, 44100.0);
        edit::CommandBus bus;
        app::PluginHost::Options opt;
        opt.searchPaths.clear();
        opt.background = false;
        opt.sessionFolder.clear();
        app::PluginHost host(reg, engine.bridge(), 44100.0, bus, [] { return fs::path{}; }, opt);

        CHECK(host.presetSlot(-1, 0) == nullptr);
        CHECK(host.presetSlot(0, base::kTracks) == nullptr);
        CHECK(host.presetSlot(0, 0) == nullptr);
        CHECK(host.presetFxSlot(-1, 0, 0) == nullptr);
        CHECK(host.presetFxSlot(0, 0, 0) == nullptr);
        CHECK(host.presetChainFxSlot(-1, {domain::ChainTarget::Track, 0, 0}) == nullptr);
        CHECK(host.presetChainFxSlot(0, {domain::ChainTarget::Track, 0, 99}) == nullptr);
        CHECK(host.presetChainFxSlot(0, {domain::ChainTarget::Send, 0, 0}) == nullptr);

        host.keepTrackState(-1, 0);
        host.keepFxState(0, 99, 0);
        host.keepChainFxState(0, {domain::ChainTarget::Track, 0, 99});
        host.snapshotChainStates(-1, domain::ChainTarget::Track, 0);
        host.snapshotChainStates(0, domain::ChainTarget::Track, 0);

        auto p = std::make_unique<model::Project>(bus.project());
        p->scenes[0].tracks[0].type = model::TrackType::Plugin;
        p->scenes[0].tracks[0].plugin.id = "missing.plugin";
        p->scenes[0].tracks[0].plugin.state = "sha256:0000000000000000000000000000000000000000000000000000000000000000";
        p->scenes[0].tracks[1].type = model::TrackType::Plugin;
        p->scenes[0].tracks[1].plugin.id = "missing.plugin";
        p->scenes[0].tracks[1].plugin.state = "not-a-valid-id";
        p->scenes[0].tracks[2].type = model::TrackType::Plugin;
        p->scenes[0].tracks[2].plugin.id = "missing.plugin";
        p->scenes[0].tracks[2].plugin.state = p->scenes[0].tracks[0].plugin.state;
        const auto comp = host.companions(*p);
        CHECK(comp.files.empty());

        model::Project copy = *p;
        auto rp = host.forRender(copy);
        REQUIRE(rp.binary);
        plugin::host::PluginRef ref{};
        ref.pluginId = "missing.plugin";
        CHECK_FALSE(rp.binary(ref).ok());
        CHECK_FALSE(rp.state("sha256:missing").ok());

        bus.replaceProject(std::move(p));
        CHECK(host.save() == 0);
        CHECK(host.saveFor(tmp.path / "x.sixteen").ok());

        host.rescan();
        CHECK(host.scanned());
        CHECK(host.scanGeneration() >= 1u);

        app::Document::Config dc;
        dc.dataDir = tmp.path / "doc";
        dc.resume = false;
        app::Document doc(dc);
        doc.start(0.0);
        host.attach(doc);
        host.detach(doc);
    }
}

#if defined(CLAP_FIXTURE_DIR) && defined(CLAP_PROBE_TOOL)
TEST_CASE(
    "cov4 PluginHost and PluginPresets: slot limits, DDR3 RSS ceiling, chain presets, rename/remove and forRender",
    "[app][cov4][plugin][presets][clap]")
{
    ScopedTempDir tmp("plugin-clap");
    const fs::path clapDir = tmp.path / "clap";
    const fs::path bundle = tmp.path / "Song.sixteen";
    const fs::path presetsDir = tmp.path / "Presets";
    const fs::path sessionDir = tmp.path / "session";
    fs::create_directories(clapDir);
    fs::create_directories(bundle);
    fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_behaviour_fixture.clap", clapDir / "synth.clap");
    fs::copy_file(fs::path(CLAP_FIXTURE_DIR) / "clap_effect_fixture.clap", clapDir / "fx.clap");

    plugin::clap::DsoRegistry reg;
    app::EngineHost engine(2, 0, 44100.0);
    edit::CommandBus bus;

    auto makeHost = [&](int maxLive, std::size_t rssLimitMb)
    {
        app::PluginHost::Options o;
        plugintest::setProbe(o.scan, CLAP_PROBE_TOOL);
        o.scan.workDir = tmp.path.string();
        o.searchPaths = {clapDir.string()};
        o.background = false;
        o.autosaveMs = 1u << 30;
        o.presetsFolder = presetsDir.string();
        o.sessionFolder = sessionDir.string();
        o.maxLivePlugins = maxLive;
        o.rssCeilingMb = rssLimitMb;
        return std::make_unique<app::PluginHost>(reg, engine.bridge(), 44100.0, bus, [&] { return bundle; }, o);
    };

    {
        auto p = std::make_unique<model::Project>();
        p->scenes[0].tracks[0].type = model::TrackType::Plugin;
        p->scenes[0].tracks[0].plugin.id = "test.synth.clap";
        p->scenes[0].tracks[1].type = model::TrackType::Plugin;
        p->scenes[0].tracks[1].plugin.id = "test.synth.clap";
        bus.replaceProject(std::move(p));

        auto host = makeHost(/*maxLive=*/1, /*rssLimitMb=*/0);
        host->frame(0, 0, -1);
        CHECK(host->livePluginCount() == 1);
        CHECK(host->tracks().live(0, 0));
        CHECK_FALSE(host->tracks().live(0, 1));
        CHECK(host->lastError() == "Live plug-in slot limit reached");
    }

    {
        auto host = makeHost(/*maxLive=*/0, /*rssLimitMb=*/1);
        host->frame(0, 0, -1);
#if defined(__linux__)
        REQUIRE(host->livePluginCount() == 0);
        CHECK(host->lastError() == "Memory ceiling reached (DDR3 guard)");
#else
        if (host->livePluginCount() == 0)
            CHECK(host->lastError() == "Memory ceiling reached (DDR3 guard)");
#endif
    }

    {
        fs::create_directories(sessionDir);
        const plugin::clap::StateStore sessionStore(sessionDir.string());
        const std::vector<std::byte> orphanBytes{std::byte{0x01}, std::byte{0x02}};
        (void)sessionStore.put(orphanBytes);

        auto p = std::make_unique<model::Project>();
        p->scenes[0].tracks[0].type = model::TrackType::Plugin;
        p->scenes[0].tracks[0].plugin.id = "test.synth.clap";
        p->sendChainSlot(0).type = model::EffectType::Plugin;
        p->sendChainSlot(0).plugin.id = "test.stereo";
        p->sendChainSlot(0).params[5] = 1.0;
        p->masterChainSlot(0).type = model::EffectType::Plugin;
        p->masterChainSlot(0).plugin.id = "test.mono";
        p->masterChainSlot(0).params[5] = 1.0;
        bus.replaceProject(std::move(p));

        auto host = makeHost(/*maxLive=*/0, /*rssLimitMb=*/0);
        host->frame(0, 0, -1);
        REQUIRE(host->tracks().live(0, 0));
        REQUIRE(host->fx().live(0, engine::fxbank::kSendSlot));
        REQUIRE(host->fx().live(0, engine::fxbank::kMasterSlot));

        CHECK(sessionStore.ids().empty());

        auto sendSlot = host->presetChainFxSlot(0, {domain::ChainTarget::Send, 0, 0});
        auto masterSlot = host->presetChainFxSlot(0, {domain::ChainTarget::Master, 0, 0});
        REQUIRE(sendSlot != nullptr);
        REQUIRE(masterSlot != nullptr);
        CHECK(sendSlot->chip() == "SEND");
        CHECK(masterSlot->chip() == "MST");

        app::PresetSource src(host->presets(),
                              [&] { return host->presetChainFxSlot(0, {domain::ChainTarget::Send, 0, 0}); });
        std::vector<gui::PresetItem> items;
        std::uint64_t tok = 0;
        REQUIRE(src.list(items, tok));
        std::string msg;
        REQUIRE(src.save(tok, "Alpha", false, msg) == gui::PresetSource::Saved::Done);
        REQUIRE(src.save(tok, "Beta", false, msg) == gui::PresetSource::Saved::Done);
        REQUIRE(src.list(items, tok));
        REQUIRE(items.size() >= 2u);
        CHECK(src.rename(tok, 0, "Beta", msg) == gui::PresetSource::Saved::Exists);
        CHECK(src.rename(tok, 1, "Gamma", msg) == gui::PresetSource::Saved::Done);
        gui::PresetInfo info{};
        REQUIRE(src.info(info));
        CHECK(info.name == "Gamma");
        const std::size_t lastIdx = items.size() - 1u;
        CHECK_FALSE(src.remove(tok, lastIdx, msg));
        CHECK(src.rename(tok, lastIdx, "Nope", msg) == gui::PresetSource::Saved::Failed);
        REQUIRE(src.list(items, tok));
        CHECK(src.remove(tok, 0, msg));

        auto* liveTrackNode = host->tracks().node(0, 0);
        REQUIRE(liveTrackNode != nullptr);
        REQUIRE(liveTrackNode->instance().setValue(1, 0.75));
        CHECK(host->save() >= 1);
        const std::string savedTrackState = bus.project().scenes[0].tracks[0].plugin.state;
        REQUIRE_FALSE(savedTrackState.empty());
        CHECK(domain::plugins::setTrackPreset(bus, 0, 0, savedTrackState, "plugin:alt-ref"));
        host->frame(16, 0, -1);
        CHECK(host->tracks().node(0, 0) == liveTrackNode);

        model::Project copy = bus.project();
        auto rp = host->forRender(copy);
        plugin::host::PluginRef ref{};
        ref.pluginId = "test.synth.clap";
        const auto bin = rp.binary(ref);
        REQUIRE(bin.ok());
        CHECK_FALSE(bin.value().empty());
        CHECK(rp.state(savedTrackState).ok());

        const auto gen0 = host->scanGeneration();
        host->rescan();
        CHECK(host->scanGeneration() == gen0 + 1u);
    }
}
#endif
