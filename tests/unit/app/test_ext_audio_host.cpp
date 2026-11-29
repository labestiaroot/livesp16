// app/ExtAudioHost: AUDIO INTERFACE's options (INTERNAL, the other devices, the saved one when absent), the choice
// running as a secondary in the engine's BridgeSet (EngineHost::process walks it every period), unplug notices, and the
// USB input mask from the project's THRU tracks (plan §8.2, §8.5). A fake AudioSystem and clock; no hardware.
#include "app/EngineHost.h"
#include "app/ExtAudioHost.h"
#include "app/SettingsValues.h"
#include "app/UiRouter.h"
#include "app/views/Areas.h"
#include "edit/CommandBus.h"
#include "gui/screens/sampling/SamplingView.h"
#include "model/InputCodes.h"
#include "model/Project.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <vector>

namespace
{
struct FakeSystem;

struct FakeDevice final : hal::AudioDevice
{
    FakeDevice(FakeSystem& s, const hal::AudioRequest& rq);
    const hal::AudioDeviceInfo& info() const noexcept override { return info_; }
    const hal::AudioFormat& format() const noexcept override { return format_; }
    std::span<const hal::ChannelInfo> inputs() const noexcept override { return {}; }
    std::span<const hal::ChannelInfo> outputs() const noexcept override { return {}; }
    base::Result<void> start(hal::AudioCallback& cb) override
    {
        cb.prepare(format_);
        return {};
    }
    void stop() override {}
    hal::AudioStats stats() const noexcept override { return {}; }
    bool lost() const noexcept override;

    FakeSystem& sys;
    hal::AudioDeviceInfo info_;
    hal::AudioFormat format_;
};

struct FakeSystem final : hal::AudioSystem
{
    std::vector<hal::AudioDeviceInfo> devices;
    std::uint64_t changes = 0;
    int opens = 0;

    FakeSystem()
    {
        hal::AudioDeviceInfo m;
        m.id = "alsa:default";
        m.name = "System default";
        m.kind = hal::AudioDeviceKind::System;
        m.layouts.push_back({44100.0, 2, 2, {hal::SampleFormat::S16}});
        hal::AudioDeviceInfo f;
        f.id = "null";
        f.kind = hal::AudioDeviceKind::File;
        devices = {m, f};
    }
    std::vector<hal::AudioDeviceInfo> list() override { return devices; }
    base::Result<std::unique_ptr<hal::AudioDevice>> open(const hal::AudioRequest& rq) override
    {
        ++opens;
        return std::unique_ptr<hal::AudioDevice>(std::make_unique<FakeDevice>(*this, rq));
    }
    std::uint64_t changeCount() noexcept override { return changes; }
    bool present(const std::string& id) const
    {
        return std::any_of(devices.begin(), devices.end(), [&](const auto& d) { return d.id == id; });
    }
    void plug()
    {
        hal::AudioDeviceInfo d;
        d.id = "usb:AudioFuse|1c75:af02";
        d.name = "AudioFuse";
        d.kind = hal::AudioDeviceKind::Usb;
        d.layouts.push_back({44100.0, 4, 4, {hal::SampleFormat::S24_3LE}});
        devices.push_back(d);
        ++changes;
    }
    void unplug()
    {
        devices.pop_back();
        ++changes;
    }
};

FakeDevice::FakeDevice(FakeSystem& s, const hal::AudioRequest& rq) : sys(s)
{
    info_.id = rq.id;
    format_.rate = rq.rate;
    format_.periodFrames = rq.periodFrames;
    format_.periods = rq.periods;
    format_.inputChannels = rq.inputChannels < 0 ? 4 : rq.inputChannels;
    format_.outputChannels = rq.outputChannels < 0 ? 4 : rq.outputChannels;
}
bool FakeDevice::lost() const noexcept
{
    return ! sys.present(info_.id);
}

struct Rig
{
    FakeSystem sys;
    app::EngineHost engine {2, 0, 44100.0};
    app::SettingsValues settings;
    edit::CommandBus bus;
    std::int64_t nowNs = 1'000'000'000;
    double nowMs = 0;
    std::vector<std::string> notices;
    std::unique_ptr<app::ExtAudioHost> host;
    std::array<std::vector<float>, 2> out {std::vector<float>(256), std::vector<float>(256)};
    std::uint64_t period = 0;

    Rig()
    {
        host = std::make_unique<app::ExtAudioHost>(sys, engine, settings, &bus, audio::MasterInfo {}, "alsa:default",
                                                   [this] { return nowNs; });
        host->setNotice([this](const std::string& t) { notices.push_back(t); });
    }
    // One UI frame 200 ms later, and a few master periods of the engine's device callback.
    void step()
    {
        nowMs += 200;
        nowNs += 200'000'000;
        host->frame(nowMs);
        std::array<float*, 2> ptrs {out[0].data(), out[1].data()};
        for (int i = 0; i < 4; ++i)
        {
            hal::AudioIO io;
            io.outputs = ptrs;
            io.frames = 256;
            io.periodIndex = period++;
            io.wakeNs = nowNs;
            engine.process(io);
        }
    }
    // Frames until the chosen interface runs (past the device manager's start-up and plug-in settle; at most 6 s).
    void untilRunning()
    {
        for (int i = 0; i < 30; ++i)
        {
            if (const auto st = host->status(); st && st->state == audio::DeviceState::Running)
                return;
            step();
        }
    }
};
} // namespace

TEST_CASE("ExtAudioHost: AUDIO INTERFACE choices, running as a secondary, unplug")
{
    Rig r;
    r.step();
    CHECK(r.host->choices().empty()); // the master and the file devices are not interfaces
    CHECK(r.host->chosen().empty());
    CHECK_FALSE(r.host->status());
    const auto idle = r.host->bridges().masterPeriods();
    CHECK(idle == 4); // the engine walks the set every period

    r.sys.plug();
    r.step();
    auto c = r.host->choices();
    REQUIRE(c.size() == 1);
    CHECK(c[0].label == "AudioFuse");
    CHECK(c[0].connected);
    CHECK_FALSE(r.host->select(2));
    CHECK(r.host->select(1));
    CHECK(r.settings.text("audio.interface") == "usb:AudioFuse|1c75:af02");
    r.untilRunning();
    CHECK(r.sys.opens == 1);
    auto st = r.host->status();
    REQUIRE(st);
    CHECK(st->state == audio::DeviceState::Running);
    CHECK(st->outputs == 4);
    CHECK(std::find(r.notices.begin(), r.notices.end(), "Running: usb:AudioFuse|1c75:af02") != r.notices.end());
    // USB ROUTING: the default map of a 4-channel interface; extra inputs as ranges.
    CHECK(r.host->routingText() == "MAIN 1/2 \xC2\xB7 OUT 3-4 3/4");
    r.host->setExtraInputs(0b10111);
    r.step();
    CHECK(r.host->routingText() == "MAIN 1/2 \xC2\xB7 OUT 3-4 3/4 \xC2\xB7 IN 1-3, 5");
    r.host->setExtraInputs(0);

    // Unplugged: a notice, the saved choice stays and is offered as NOT CONNECTED.
    r.sys.unplug();
    for (int i = 0; i < 4; ++i)
        r.step();
    CHECK(std::find(r.notices.begin(), r.notices.end(), "Disconnected: usb:AudioFuse|1c75:af02") != r.notices.end());
    c = r.host->choices();
    REQUIRE(c.size() == 1);
    CHECK_FALSE(c[0].connected);
    CHECK(c[0].label == "AudioFuse (NOT CONNECTED)");
    CHECK(r.host->routingText().empty());
    CHECK(r.host->select(0));
    CHECK(r.host->chosen().empty());
    r.step();
    CHECK(r.host->choices().empty());
}

TEST_CASE("ExtAudioHost: the USB inputs the project's THRU tracks use")
{
    model::Project p;
    CHECK(app::ExtAudioHost::usbInputsOf(p) == 0);
    p.scenes[0].tracks[3].type = model::TrackType::Thru;
    p.scenes[0].tracks[3].inputSource = model::input::kCodeUsbFirst + 3; // USB 3/4
    p.scenes[2].tracks[0].type = model::TrackType::Thru;
    p.scenes[2].tracks[0].inputSource = model::input::kCodeUsbFirst + 3 * 4 + 2; // USB 10 (mono)
    p.scenes[1].tracks[0].inputSource = model::input::kCodeUsbFirst; // not a THRU track: ignored
    CHECK(app::ExtAudioHost::usbInputsOf(p) == ((1u << 2) | (1u << 3) | (1u << 9)));
}

TEST_CASE("ExtAudioHost: the sampler's SOURCE is routed without a THRU track (SAMPLING, LIVE SAMPLING, INPUT BPM)")
{
    CHECK(app::ExtAudioHost::usbInputsOf(model::input::kCodeLine) == 0);
    CHECK(app::ExtAudioHost::usbInputsOf(model::input::kCodeSpecial) == 0); // RESAMPLE
    CHECK(app::ExtAudioHost::usbInputsOf(model::input::kCodeUsbFirst + 3) == 0b1100); // USB 3/4

    Rig r;
    app::AppContext context;
    context.bus = &r.bus;
    context.engine = &r.engine;
    context.extAudio = r.host.get();
    app::UiRouter router;
    app::registerTrackArea(router, context);
    r.sys.plug();
    r.step();
    REQUIRE(r.host->select(1));
    r.untilRunning();
    REQUIRE(r.host->routingText() == "MAIN 1/2 \xC2\xB7 OUT 3-4 3/4"); // no THRU track: no input
    REQUIRE(router.command({"sampling.set", gui::screens::kSmpSource, model::input::kCodeUsbFirst + 3}));
    router.frame(r.nowMs);
    r.step();
    CHECK(r.host->routingText() == "MAIN 1/2 \xC2\xB7 OUT 3-4 3/4 \xC2\xB7 IN 3-4");
    REQUIRE(router.command({"sampling.set", gui::screens::kSmpSource, model::input::kCodeLine}));
    router.frame(r.nowMs);
    r.step();
    CHECK(r.host->routingText() == "MAIN 1/2 \xC2\xB7 OUT 3-4 3/4");
}

TEST_CASE("ExtAudioHost: the app always starts on INTERNAL; the interface is chosen again by hand")
{
    Rig r;
    r.sys.plug();
    r.host.reset();
    r.settings.setText("audio.interface", "usb:AudioFuse|1c75:af02"); // chosen in the last session
    r.host = std::make_unique<app::ExtAudioHost>(r.sys, r.engine, r.settings, &r.bus, audio::MasterInfo {},
                                                 "alsa:default", [&r] { return r.nowNs; });
    CHECK(r.host->chosen().empty());
    CHECK(r.settings.text("audio.interface").empty());
    for (int i = 0; i < 30; ++i) // 6 s: nothing opens on its own
        r.step();
    CHECK(r.sys.opens == 0);
    REQUIRE(r.host->select(1)); // the user's switch: opens at once
    r.step();
    CHECK(r.sys.opens == 1);
}
