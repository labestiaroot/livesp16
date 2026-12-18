// audio/DeviceManager with a fake hal::AudioSystem and an injected clock: the interface chosen at start waits the
// start-up settle, one chosen or plugged in later opens at once; plug → open at the preferred rate → Running in the
// master's BridgeSet; a failed open retries another rate (at start-up the same one once first) after the 4 s hold-off;
// unplug → Lost → out of the BridgeSet → closed after two master periods; re-plug seeded with the stored DRIFT; an
// unwanted device fades out and closes; hot-plug changes reconcile at once, otherwise every 2 s; the start-up watchdog
// reopens the start-up interface when it does not stream, delivers only digital zeros or does not start, at most
// twice, and never touches an interface chosen later.
#include "audio/DeviceManager.h"
#include "audio/bridge/SecondaryBridge.h"

#include <catch_amalgamated.hpp>

#include <atomic>
#include <chrono>
#include <cmath>
#include <deque>
#include <memory>
#include <thread>
#include <vector>

using audio::DeviceEvent;
using audio::DeviceManager;
using audio::DeviceState;

namespace
{
struct FakeSystem;

struct FakeDevice final : hal::AudioDevice
{
    FakeDevice(FakeSystem& sys, const hal::AudioRequest& rq);
    ~FakeDevice() override;
    const hal::AudioDeviceInfo& info() const noexcept override { return info_; }
    const hal::AudioFormat& format() const noexcept override { return format_; }
    std::span<const hal::ChannelInfo> inputs() const noexcept override { return {}; }
    std::span<const hal::ChannelInfo> outputs() const noexcept override { return {}; }
    base::Result<void> start(hal::AudioCallback& cb) override
    {
        callback = &cb;
        cb.prepare(format_);
        return {};
    }
    void stop() override;
    hal::AudioStats stats() const noexcept override { return {}; }
    bool lost() const noexcept override;

    FakeSystem& sys_;
    hal::AudioDeviceInfo info_;
    hal::AudioFormat format_;
    hal::AudioCallback* callback = nullptr;
};

struct FakeSystem final : hal::AudioSystem
{
    std::vector<hal::AudioDeviceInfo> devices;
    std::uint64_t changes = 0;
    int lists = 0, opens = 0, stops = 0, alive = 0;
    std::vector<double> openedRates;
    std::deque<bool> failNext; // per open: true = refuse
    bool unplugged = false;
    std::vector<FakeDevice*> open_; // alive devices, in opening order

    std::vector<hal::AudioDeviceInfo> list() override
    {
        ++lists;
        return devices;
    }
    base::Result<std::unique_ptr<hal::AudioDevice>> open(const hal::AudioRequest& rq) override
    {
        ++opens;
        openedRates.push_back(rq.rate);
        if (! failNext.empty() && failNext.front())
        {
            failNext.pop_front();
            return base::Result<std::unique_ptr<hal::AudioDevice>>::failure("busy");
        }
        if (! failNext.empty())
            failNext.pop_front();
        return std::unique_ptr<hal::AudioDevice>(std::make_unique<FakeDevice>(*this, rq));
    }
    std::uint64_t changeCount() noexcept override { return changes; }

    void plug()
    {
        hal::AudioDeviceInfo d;
        d.id = "usb:AudioFuse|1c75:af02";
        d.name = "AudioFuse";
        d.kind = hal::AudioDeviceKind::Usb;
        for (const double r : {44100.0, 48000.0, 88200.0, 96000.0})
            d.layouts.push_back({r, 18, 18, {hal::SampleFormat::S24_3LE}});
        for (const double r : {176400.0, 192000.0})
            d.layouts.push_back({r, 10, 10, {hal::SampleFormat::S24_3LE}});
        devices = {d};
        unplugged = false;
        ++changes;
    }
    void unplug()
    {
        devices.clear();
        unplugged = true;
        ++changes;
    }
};

FakeDevice::FakeDevice(FakeSystem& sys, const hal::AudioRequest& rq) : sys_(sys)
{
    info_.id = rq.id;
    format_.rate = rq.rate;
    format_.periodFrames = rq.periodFrames;
    format_.periods = rq.periods;
    format_.inputChannels = rq.inputChannels;
    format_.outputChannels = rq.outputChannels;
    ++sys_.alive;
    sys_.open_.push_back(this);
}
FakeDevice::~FakeDevice()
{
    --sys_.alive;
    std::erase(sys_.open_, this);
}
void FakeDevice::stop() { ++sys_.stops; }
bool FakeDevice::lost() const noexcept { return sys_.unplugged; }

struct Rig
{
    FakeSystem sys;
    audio::bridge::BridgeSet master;
    std::int64_t now = 1'000'000'000;
    DeviceManager mgr {sys, master, [this] { return now; }};
    std::uint64_t period = 0;
    std::uint64_t devPeriod = 0;

    // Past the manager's start-up settle (a device plugged now still waits its own 2 s).
    void boot() { now += DeviceManager::kStartupNs; }
    // Plugs the interface; a wanted one opens on this poll (past the start-up settle).
    void plugSettled()
    {
        sys.plug();
        mgr.poll();
    }
    // `seconds` of real time: the newest device thread runs its 128-frame periods (a sine on its inputs when `signal`,
    // else digital zero; nothing when `streaming` is false), the master its 256-frame ones, the manager polls every
    // 100 ms.
    void run(double seconds, bool signal = true, bool streaming = true)
    {
        constexpr std::int64_t kMasterNs = 256'000'000'000LL / 44100;
        std::vector<float> in(128), out(128);
        std::int64_t nextPoll = now;
        for (std::int64_t end = now + static_cast<std::int64_t>(seconds * 1e9); now < end; now += kMasterNs)
        {
            FakeDevice* d = sys.open_.empty() ? nullptr : sys.open_.back();
            if (d != nullptr && d->callback != nullptr && streaming)
                for (int k = 0; k < 2; ++k, ++devPeriod)
                {
                    for (int i = 0; i < 128; ++i)
                        in[static_cast<std::size_t>(i)] =
                            signal ? 0.1f * static_cast<float>(std::sin(0.05 * static_cast<double>(devPeriod * 128 + i)))
                                   : 0.0f;
                    std::vector<const float*> ins(static_cast<std::size_t>(d->format_.inputChannels), in.data());
                    std::vector<float*> outs(static_cast<std::size_t>(d->format_.outputChannels), out.data());
                    hal::AudioIO io;
                    io.inputs = ins;
                    io.outputs = outs;
                    io.frames = 128;
                    io.periodIndex = devPeriod;
                    io.wakeNs = now + k * kMasterNs / 2;
                    d->callback->process(io);
                }
            masterPeriods(1);
            if (now >= nextPoll)
            {
                mgr.poll();
                nextPoll = now + 100'000'000;
            }
        }
    }

    void masterPeriods(int n)
    {
        for (int i = 0; i < n; ++i, ++period)
        {
            master.beginPeriod(256, period, now);
            const float* in[36] = {};
            master.collectInputs(in, 36);
            const float* out[12] = {};
            master.endPeriod(out, 12, 256);
        }
    }
    DeviceState state()
    {
        const auto s = mgr.status();
        return s.empty() ? DeviceState::Absent : s.front().state;
    }
    bool has(DeviceEvent::Kind k)
    {
        for (const auto& e : mgr.takeEvents())
            if (e.kind == k)
                return true;
        return false;
    }
};
const std::string kFuse = "usb:AudioFuse|1c75:af02";
} // namespace

TEST_CASE("devices: the start-up interface waits 3 s; one chosen or plugged in later opens at once",
          "[audio][devices]")
{
    Rig r;
    r.mgr.setWanted({kFuse}, kFuse); // chosen when the app starts
    r.sys.plug();                    // there at boot
    r.mgr.poll();
    CHECK(r.has(DeviceEvent::Kind::Connected));
    r.now += DeviceManager::kStartupNs - 1;
    r.mgr.poll();
    CHECK(r.sys.opens == 0); // the app (and a bus-powered interface) still starting
    r.now += 1;
    r.mgr.poll();
    CHECK(r.sys.opens == 1);
    r.sys.unplug();
    r.mgr.poll();
    r.masterPeriods(1);
    r.mgr.poll();
    r.masterPeriods(2);
    r.mgr.poll();
    CHECK(r.state() == DeviceState::Absent);
    r.now += DeviceManager::kHoldOffNs;
    r.sys.plug(); // plugged in again: opens at once
    r.mgr.poll();
    CHECK(r.sys.opens == 2);

    Rig late; // INTERNAL at start, the interface chosen 1 s later: no settle
    late.mgr.setWanted({}, "");
    late.sys.plug();
    late.mgr.poll();
    late.now += 1'000'000'000;
    late.mgr.setWanted({kFuse}, kFuse);
    late.mgr.poll();
    CHECK(late.sys.opens == 1);
}

TEST_CASE("devices: a wanted interface opens rate first and joins the master", "[audio][devices]")
{
    Rig r;
    r.boot();
    r.mgr.setWanted({kFuse}, kFuse);
    r.mgr.setUsbInputMask(0b11);
    r.plugSettled();
    REQUIRE(r.sys.opens == 1);
    CHECK(r.sys.openedRates.front() == 44100.0);
    CHECK(r.state() == DeviceState::Running);
    const auto st = r.mgr.status().front();
    CHECK(st.inputs == 18);
    CHECK(st.rate == 44100.0);
    CHECK(st.bridge.outputLatencyMs > 128.0 * 4 / 44100.0 * 1000.0); // ring + converter + the device's queue
    const auto ev = r.mgr.takeEvents();
    REQUIRE(ev.size() == 2);
    CHECK(ev[0].kind == DeviceEvent::Kind::Connected);
    CHECK(ev[1].kind == DeviceEvent::Kind::Running);
    r.masterPeriods(4);
    CHECK(r.mgr.status().front().bridge.masterPeriods == 4); // the master runs it
}

TEST_CASE("devices: a failed open retries the same rate once, then another, after the 4 s hold-off", "[audio][devices]")
{
    Rig r;
    r.boot();
    r.mgr.setWanted({kFuse}, kFuse);
    r.sys.failNext = {true, true};
    r.plugSettled();
    CHECK(r.sys.opens == 1);
    CHECK(r.has(DeviceEvent::Kind::OpenFailed));
    r.now += 3'000'000'000;
    r.mgr.poll();
    CHECK(r.sys.opens == 1); // hold-off
    r.now += 1'000'000'000;
    r.mgr.poll();
    REQUIRE(r.sys.opens == 2);
    CHECK(r.sys.openedRates[1] == 44100.0); // once: the device may not have been ready
    CHECK(r.has(DeviceEvent::Kind::OpenFailed));
    r.now += DeviceManager::kHoldOffNs;
    r.mgr.poll();
    REQUIRE(r.sys.opens == 3);
    CHECK(r.sys.openedRates[2] == 88200.0); // twice: one rate per attempt; the failed one is skipped once
    CHECK(r.state() == DeviceState::Running);

    Rig late; // chosen after the start: a failed rate is skipped at once
    late.mgr.setWanted({}, "");
    late.mgr.setWanted({kFuse}, kFuse);
    late.sys.failNext = {true};
    late.plugSettled();
    late.now += DeviceManager::kHoldOffNs;
    late.mgr.poll();
    REQUIRE(late.sys.opens == 2);
    CHECK(late.sys.openedRates[1] == 88200.0);
}

TEST_CASE("devices: unplug retires the device after the master let go; re-plug is seeded", "[audio][devices]")
{
    Rig r;
    r.boot();
    r.mgr.setWanted({kFuse}, kFuse);
    r.plugSettled();
    r.masterPeriods(10);
    r.mgr.takeEvents();
    r.sys.unplug();
    r.mgr.poll();
    CHECK(r.state() == DeviceState::Lost);
    CHECK(r.has(DeviceEvent::Kind::Disconnected));
    CHECK(r.sys.alive == 1); // not closed while the master may still be inside it
    r.masterPeriods(1);      // the bridge sees the loss and is silent
    r.mgr.poll();            // out of the master's set
    CHECK(r.sys.alive == 1);
    r.masterPeriods(2);
    r.mgr.poll();
    CHECK(r.sys.alive == 0);
    CHECK(r.sys.stops == 1);
    CHECK(r.state() == DeviceState::Absent);
    // Re-plug at once: the hold-off counts from the loss (and covers the plug-in's settle).
    r.sys.plug();
    r.mgr.poll();
    CHECK(r.has(DeviceEvent::Kind::Connected));
    CHECK(r.sys.opens == 1);
    r.now += DeviceManager::kHoldOffNs;
    r.mgr.poll();
    CHECK(r.sys.opens == 2);
    CHECK(r.state() == DeviceState::Running);
}

TEST_CASE("devices: an unwanted device fades out and closes; reconcile timing", "[audio][devices]")
{
    Rig r;
    r.boot();
    r.mgr.setWanted({kFuse}, kFuse);
    r.plugSettled();
    const int lists = r.sys.lists;
    r.mgr.poll();
    CHECK(r.sys.lists == lists); // no change, < 2 s: no list()
    r.now += DeviceManager::kReconcileNs;
    r.mgr.poll();
    CHECK(r.sys.lists == lists + 1);
    r.mgr.setWanted({}, "");
    r.mgr.poll();
    CHECK(r.state() == DeviceState::Retiring);
    r.masterPeriods(2); // the 256-sample stop fade
    r.mgr.poll();
    r.masterPeriods(2);
    r.mgr.poll();
    CHECK(r.sys.alive == 0);
    CHECK(r.state() == DeviceState::Present); // still plugged, just not used
}

TEST_CASE("devices: an interface that works is left alone", "[audio][devices]")
{
    Rig r;
    r.boot();
    r.mgr.setWanted({kFuse}, kFuse);
    r.mgr.setUsbInputMask(0b11);
    r.plugSettled();
    REQUIRE(r.sys.opens == 1);
    r.run(12.0);
    CHECK(r.sys.opens == 1);
    CHECK_FALSE(r.has(DeviceEvent::Kind::Restarting));
    CHECK(r.mgr.status().front().bridge.state == audio::bridge::BridgeState::Running);
    CHECK(r.mgr.status().front().bridge.heardSignal);
}

TEST_CASE("devices: the watchdog reopens an interface that delivers only zeros, at most twice", "[audio][devices]")
{
    // An interface opened while it was still starting up streams digital zeros and plays nothing; closing and opening
    // it again (what a manual INTERNAL → interface switch did) brings it up.
    Rig r;
    r.boot();
    r.mgr.setWanted({kFuse}, kFuse);
    r.mgr.setUsbInputMask(0b11);
    r.plugSettled();
    r.mgr.takeEvents();
    r.run(8.5, false); // zeros for 8 s
    CHECK(r.has(DeviceEvent::Kind::Restarting));
    r.run(1.0, false); // retired, then reopened (the 4 s hold-off from the first open is long over)
    CHECK(r.sys.opens == 2);
    CHECK(r.sys.alive == 1);
    r.run(9.0, false); // still zeros: a second reopen, then it is left as it is
    CHECK(r.sys.opens == 3);
    r.run(20.0, false);
    CHECK(r.sys.opens == 3);
    CHECK(r.state() == DeviceState::Running);
}

TEST_CASE("devices: the watchdog reopens a zero-only interface and it then works", "[audio][devices]")
{
    Rig r;
    r.boot();
    r.mgr.setWanted({kFuse}, kFuse);
    r.mgr.setUsbInputMask(0b11);
    r.plugSettled();
    r.run(9.0, false); // reopened after 8 s
    REQUIRE(r.sys.opens == 2);
    r.mgr.takeEvents();
    r.run(12.0, true);
    CHECK(r.sys.opens == 2);
    CHECK_FALSE(r.has(DeviceEvent::Kind::Restarting));
    CHECK(r.mgr.status().front().bridge.state == audio::bridge::BridgeState::Running);
}

TEST_CASE("devices: the watchdog reopens a start-up interface whose thread runs no period", "[audio][devices]")
{
    Rig r;
    r.boot();
    r.mgr.setWanted({kFuse}, kFuse);
    r.plugSettled();
    r.run(0.05);
    r.mgr.takeEvents();
    r.run(4.5, true, false); // < 5 s without a period: nothing yet
    CHECK_FALSE(r.has(DeviceEvent::Kind::Restarting));
    r.run(1.0, true, false);
    CHECK(r.has(DeviceEvent::Kind::Restarting));
    r.run(5.0);
    CHECK(r.sys.opens == 2);
    CHECK(r.state() == DeviceState::Running);
}

TEST_CASE("devices: an interface chosen after the start, or plugged in late, is never reopened", "[audio][devices]")
{
    // Switched to from INTERNAL it may take a while to deliver audio, and works: a reopen would only start it over.
    Rig r;
    r.mgr.setWanted({}, "");
    r.sys.plug();
    r.mgr.poll();
    r.now += 5'000'000'000;
    r.mgr.setWanted({kFuse}, kFuse);
    r.mgr.setUsbInputMask(0b11);
    r.mgr.poll();
    r.mgr.takeEvents();
    r.run(25.0, false);
    CHECK(r.sys.opens == 1);
    CHECK_FALSE(r.has(DeviceEvent::Kind::Restarting));

    Rig late; // the start-up interface, plugged in 12 s after the start
    late.mgr.setWanted({kFuse}, kFuse);
    late.mgr.setUsbInputMask(0b11);
    late.mgr.poll();
    late.now += 12'000'000'000;
    late.plugSettled();
    REQUIRE(late.sys.opens == 1);
    late.mgr.takeEvents();
    late.run(25.0, false);
    CHECK(late.sys.opens == 1);
    CHECK_FALSE(late.has(DeviceEvent::Kind::Restarting));
}

TEST_CASE("devices: destructor stops a running device immediately with master stopped", "[audio][devices]")
{
    FakeSystem sys;
    audio::bridge::BridgeSet master;
    std::int64_t now = 1'000'000'000;
    {
        DeviceManager mgr {sys, master, [&] { return now; }};
        mgr.setWanted({kFuse}, kFuse);
        sys.plug();
        now += DeviceManager::kStartupNs;
        mgr.poll();
        REQUIRE(sys.alive == 1);
        REQUIRE(sys.stops == 0);
        const auto st = mgr.status();
        REQUIRE(st.size() == 1);
        CHECK(st.front().state == DeviceState::Running);
        // DeviceManager destroyed here with device Running and master stopped.
    }
    CHECK(sys.stops == 1);
    CHECK(sys.alive == 0);
}

TEST_CASE("devices: destructor completes with a concurrent master thread", "[audio][devices]")
{
    FakeSystem sys;
    audio::bridge::BridgeSet master;
    std::int64_t now = 1'000'000'000;
    std::atomic<bool> run {true};
    std::atomic<std::uint64_t> period {0};
    std::thread masterThread; // started once `now` is final: the thread only reads it

    {
        DeviceManager mgr {sys, master, [&] { return now; }};
        mgr.setWanted({kFuse}, kFuse);
        sys.plug();
        now += DeviceManager::kStartupNs;
        mgr.poll();
        REQUIRE(sys.alive == 1);
        const auto st = mgr.status();
        REQUIRE(! st.empty());
        REQUIRE(st.front().state == DeviceState::Running);

        masterThread = std::thread([&] {
            while (run.load(std::memory_order_acquire))
            {
                const std::uint64_t p = period.fetch_add(1, std::memory_order_relaxed);
                master.beginPeriod(256, p, now);
                const float* in[36] = {};
                master.collectInputs(in, 36);
                const float* out[12] = {};
                master.endPeriod(out, 12, 256);
                if ((p % 8u) == 0u)
                    std::this_thread::yield();
            }
        });
        while (period.load(std::memory_order_acquire) < 8)
            std::this_thread::yield();

        // Destroy mgr while the master thread is concurrently calling begin/end: the destructor's grace period
        // lets the in-flight period finish before the bridge is freed.
    }

    run.store(false, std::memory_order_release);
    masterThread.join();

    CHECK(sys.stops == 1);
    CHECK(sys.alive == 0);
}

TEST_CASE("devices: poll drains retired routes after hot route change and 2 master periods", "[audio][devices]")
{
    Rig r;
    r.boot();
    r.mgr.setWanted({kFuse}, kFuse);
    r.mgr.setUsbInputMask(0b01);
    r.plugSettled();
    REQUIRE(r.state() == DeviceState::Running);

    // Hot route change via setUsbInputMask().
    r.mgr.setUsbInputMask(0b11);
    r.mgr.poll();

    // Two master periods elapse, then poll drains retired routes.
    r.masterPeriods(2);
    r.mgr.poll();

    // Bridge remains running and healthy after the retired route is drained.
    r.masterPeriods(2);
    r.mgr.poll();
    CHECK(r.state() == DeviceState::Running);
    CHECK(r.sys.alive == 1);
    CHECK(r.sys.stops == 0);
}

TEST_CASE("bridge: collectRetired drains a retired route after 2 master periods", "[audio][devices]")
{
    audio::bridge::SecondaryBridge bridge;
    audio::bridge::BridgeConfig cfg;
    cfg.masterRate = 44100.0;
    cfg.masterPeriod = 256;
    cfg.deviceRate = 44100.0;
    cfg.devicePeriod = 128;
    cfg.deviceInputs = 2;
    cfg.deviceOutputs = 2;
    bridge.prepare(cfg);

    audio::bridge::BridgeRoute a;
    a.addInput(0, 4);
    a.setOutput(0, 0);
    bridge.setRoute(a);

    std::vector<float> outL(256, 0.0f);
    std::vector<float> outR(256, 0.0f);
    const float* outs[12] = {};
    outs[0] = outL.data();
    outs[1] = outR.data();
    const float* ins[36] = {};

    bridge.beginPeriod(256, 0, 0);
    bridge.collectInputs(ins, 36);
    bridge.endPeriod(outs, 12, 256);

    audio::bridge::BridgeRoute b;
    b.addInput(1, 5);
    b.setOutput(1, 1);
    bridge.setRoute(b);

    // Period 1 takes the new route and retires the old one.
    bridge.beginPeriod(256, 1, 5804988);
    bridge.collectInputs(ins, 36);
    bridge.endPeriod(outs, 12, 256);

    // Before 2 master periods have elapsed since retirement, do not drain yet.
    bridge.collectRetired(2);

    // Two master periods elapse after retirement.
    bridge.beginPeriod(256, 2, 11609976);
    bridge.collectInputs(ins, 36);
    bridge.endPeriod(outs, 12, 256);
    bridge.beginPeriod(256, 3, 17414964);
    bridge.collectInputs(ins, 36);
    bridge.endPeriod(outs, 12, 256);

    // After 2 master periods, collectRetired drains the retired route.
    bridge.collectRetired(3);

    // Bridge remains functional after drain.
    bridge.beginPeriod(256, 4, 23219952);
    bridge.collectInputs(ins, 36);
    bridge.endPeriod(outs, 12, 256);
    CHECK(bridge.ratio() > 0.0);
}

TEST_CASE("devices: DD-P0-02 teardown with the master stopped is instant; an in-flight period is waited out before the bridge is freed",
          "[audio][devices][teardown][dd-p0-02]")
{
    SECTION("the master is stopped: the destructor completes at once, no grace wait, no deadlock")
    {
        FakeSystem sys;
        audio::bridge::BridgeSet master;
        std::int64_t now = 1'000'000'000;
        auto mgr = std::make_unique<DeviceManager>(sys, master, [&now] { return now; });
        mgr->setWanted({kFuse}, kFuse);
        sys.plug();
        now += DeviceManager::kStartupNs;
        mgr->poll();
        REQUIRE(sys.alive == 1);
        REQUIRE(mgr->status().front().state == DeviceState::Running);

        // Three completed master periods, then the master stays stopped for good.
        for (std::uint64_t p = 0; p < 3u; ++p)
        {
            master.beginPeriod(256, p, now);
            const float* in[36] = {};
            master.collectInputs(in, 36);
            const float* out[12] = {};
            master.endPeriod(out, 12, 256);
        }
        REQUIRE(master.masterPeriods() == 3);
        REQUIRE_FALSE(master.isMasterActive());

        const auto t0 = std::chrono::steady_clock::now();
        mgr.reset();
        const auto elapsed = std::chrono::steady_clock::now() - t0;
        CHECK(elapsed < std::chrono::milliseconds(100)); // master inactive: no wait at all
        CHECK(sys.stops == 1);
        CHECK(sys.alive == 0);
    }

    SECTION("the master holds an active period: no timeout escape, the bridge is freed only once the period ended")
    {
        FakeSystem sys;
        audio::bridge::BridgeSet master;
        std::int64_t now = 1'000'000'000;
        auto mgr = std::make_unique<DeviceManager>(sys, master, [&now] { return now; });
        mgr->setWanted({kFuse}, kFuse);
        sys.plug();
        now += DeviceManager::kStartupNs;
        mgr->poll();
        REQUIRE(sys.alive == 1);
        REQUIRE(mgr->status().front().state == DeviceState::Running);
        const std::int64_t nowAtPeriod = now; // final: the threads below only read this value

        std::atomic<bool> inPeriod {false};
        std::atomic<bool> releasePeriod {false};
        std::atomic<bool> destroyed {false};
        std::atomic<bool> destroyedBeforeRelease {true};
        std::thread masterThread;
        std::thread releaser;
        struct ThreadGuard
        {
            std::atomic<bool>& release;
            std::thread& master;
            std::thread& releaser;
            ~ThreadGuard()
            {
                release.store(true, std::memory_order_release);
                if (releaser.joinable())
                    releaser.join();
                if (master.joinable())
                    master.join();
            }
        } guard {releasePeriod, masterThread, releaser};

        // The master's audio thread is inside beginPeriod()..endPeriod() and holds the period open.
        masterThread = std::thread([&master, &inPeriod, &releasePeriod, nowAtPeriod] {
            master.beginPeriod(256, 0, nowAtPeriod);
            inPeriod.store(true, std::memory_order_release);
            while (! releasePeriod.load(std::memory_order_acquire))
                std::this_thread::yield();
            const float* in[36] = {};
            master.collectInputs(in, 36);
            const float* out[12] = {};
            master.endPeriod(out, 12, 256);
        });
        while (! inPeriod.load(std::memory_order_acquire))
            std::this_thread::yield();

        // Keep mgr.reset() on the same message thread that called mgr->poll() so SecondaryBridge::routes_
        // obeys SpscQueue's single-consumer contract under APP_RT_CHECKS. The releaser waits past the removed
        // 500 ms timeout, snapshots `destroyed`, and then lets endPeriod() finish.
        const auto t0 = std::chrono::steady_clock::now();
        releaser = std::thread([&destroyed, &destroyedBeforeRelease, &releasePeriod] {
            std::this_thread::sleep_for(std::chrono::milliseconds(650));
            destroyedBeforeRelease.store(destroyed.load(std::memory_order_acquire), std::memory_order_release);
            releasePeriod.store(true, std::memory_order_release);
        });

        // ~DeviceManager() runs while the period is active: it must wait activePeriods_ out before freeing.
        mgr.reset();
        const auto elapsed = std::chrono::steady_clock::now() - t0;
        destroyed.store(true, std::memory_order_release);

        releaser.join();
        masterThread.join();
        CHECK_FALSE(destroyedBeforeRelease.load(std::memory_order_acquire));
        CHECK(elapsed >= std::chrono::milliseconds(600));
        CHECK(destroyed.load(std::memory_order_acquire));
        CHECK_FALSE(master.isMasterActive());
        CHECK(master.masterPeriods() == 1);
        CHECK(sys.stops == 1);
        CHECK(sys.alive == 0);
    }
}
