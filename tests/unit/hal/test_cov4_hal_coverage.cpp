// PR-COV-4 Pass 2 QA: hal/ coverage.
#include "base/Types.h"
#include "base/os/Time.h"
#include "base/threads/ThreadMap.h"
#include "hal/Audio.h"
#include "hal/Board.h"
#include "hal/Clock.h"
#include "hal/Controls.h"
#include "hal/Display.h"
#include "hal/Input.h"
#include "hal/Midi.h"
#include "hal/Platform.h"
#include "hal/System.h"

#include <catch_amalgamated.hpp>

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace
{
struct FakeAudioCallback final : hal::AudioCallback
{
    void prepare(const hal::AudioFormat&) override {}
    void process(const hal::AudioIO&) noexcept override {}
};

struct FakeAudioDevice final : hal::AudioDevice
{
    hal::AudioDeviceInfo info_{};
    hal::AudioFormat format_{};
    std::vector<hal::ChannelInfo> in_, out_;
    hal::AudioStats stats_{};
    bool lost_ = false;
    const hal::AudioDeviceInfo& info() const noexcept override { return info_; }
    const hal::AudioFormat& format() const noexcept override { return format_; }
    std::span<const hal::ChannelInfo> inputs() const noexcept override { return in_; }
    std::span<const hal::ChannelInfo> outputs() const noexcept override { return out_; }
    base::Result<void> start(hal::AudioCallback&) override { return {}; }
    void stop() override {}
    hal::AudioStats stats() const noexcept override { return stats_; }
    bool lost() const noexcept override { return lost_; }
    float takeLoad() noexcept override { return hal::AudioDevice::takeLoad(); }
    hal::AnalogLoop* analogLoop() noexcept override { return hal::AudioDevice::analogLoop(); }
};

struct FakeAudioSystem final : hal::AudioSystem
{
    std::vector<hal::AudioDeviceInfo> list() override { return {}; }
    base::Result<std::unique_ptr<hal::AudioDevice>> open(const hal::AudioRequest&) override
    {
        return base::Result<std::unique_ptr<hal::AudioDevice>>::failure("no");
    }
    int changeHandle() const noexcept override { return hal::AudioSystem::changeHandle(); }
    std::uint64_t changeCount() noexcept override { return hal::AudioSystem::changeCount(); }
};

struct FakeAnalogLoop final : hal::AnalogLoop
{
    void selectLoop() override {}
    void setLimiter(bool) override {}
    void setHighpassCv(std::uint16_t) override {}
};

struct FakeClock final : hal::Clock
{
    std::int64_t monotonicNs() const noexcept override { return 1; }
    std::int64_t wallNs() const noexcept override { return 2; }
    bool wallTrusted() const noexcept override { return hal::Clock::wallTrusted(); }
    void sleepUntilNs(std::int64_t) noexcept override {}
};

struct FakeTouchInput final : hal::TouchInput
{
    bool pop(hal::TouchEvent&) noexcept override { return false; }
    void setCalibration(const hal::TouchCalibration&) override { hal::TouchInput::setCalibration({}); }
    std::optional<hal::TouchCalibration> calibration() const override { return hal::TouchInput::calibration(); }
};

struct FakeTriggerSink final : hal::TriggerSink
{
    void padHit(base::PadIndex, int, std::int64_t) noexcept override {}
    void padRelease(base::PadIndex, std::int64_t) noexcept override {}
};

struct FakePanel final : hal::Panel
{
    hal::PanelCaps caps() const noexcept override { return {}; }
    base::Result<void> start(hal::TriggerSink*) override { return {}; }
    void stop() override {}
    bool pop(hal::ControlEvent&) noexcept override { return false; }
    void setLamp(hal::Control, hal::Rgb, std::uint8_t) noexcept override { hal::Panel::setLamp({}, {}, 0); }
    void commitLamps() noexcept override { hal::Panel::commitLamps(); }
    void hardMute(bool) noexcept override { hal::Panel::hardMute(false); }
    void setFixedVelocity(bool) noexcept override { hal::Panel::setFixedVelocity(false); }
};

struct FakeStrip final : hal::Strip
{
    base::Result<void> start() override { return {}; }
    void stop() override {}
    bool pop(hal::StripEvent&) noexcept override { return false; }
    void setLeds(std::uint8_t) noexcept override { hal::Strip::setLeds(0); }
};

struct FakeKeyBindings final : hal::KeyBindings
{
    std::vector<hal::KeyBindings::Row> rows() const override { return {}; }
    bool capture(hal::Control) override { return false; }
    void cancelCapture() override {}
    hal::Control capturing() const override { return hal::Control::Count; }
    void reset(hal::Control) override {}
    std::string save() const override { return {}; }
    void restore(std::string_view) override {}
    std::uint64_t revision() const noexcept override { return 0; }
};

struct FakeMidiPort final : hal::MidiPort
{
    const hal::MidiPortInfo& info() const noexcept override
    {
        static hal::MidiPortInfo i;
        return i;
    }
    int inputHandle() const noexcept override { return -1; }
    int read(std::span<std::uint8_t>, std::int64_t&) noexcept override { return 0; }
    std::uint8_t lastByte = 0;
    int write(std::span<const std::uint8_t> bytes) noexcept override
    {
        if (! bytes.empty())
            lastByte = bytes.back();
        return static_cast<int>(bytes.size());
    }
    int outputHandle() const noexcept override { return hal::MidiPort::outputHandle(); }
    bool writeRealtime(std::uint8_t b) noexcept override { return hal::MidiPort::writeRealtime(b); }
    bool setHardwareThru(bool) override { return hal::MidiPort::setHardwareThru(false); }
    bool lost() const noexcept override { return false; }
};

struct FakeMidiSystem final : hal::MidiSystem
{
    std::vector<hal::MidiPortInfo> list() override { return {}; }
    base::Result<std::unique_ptr<hal::MidiPort>> open(const std::string&) override
    {
        return base::Result<std::unique_ptr<hal::MidiPort>>::failure("no");
    }
    int changeHandle() const noexcept override { return hal::MidiSystem::changeHandle(); }
    std::uint64_t changeCount() noexcept override { return hal::MidiSystem::changeCount(); }
    hal::UsbDeviceMode usbDeviceMode() const override { return hal::MidiSystem::usbDeviceMode(); }
    base::Result<void> setUsbDeviceMode(hal::UsbDeviceMode) override { return hal::MidiSystem::setUsbDeviceMode({}); }
};

struct FakeStorage final : hal::Storage
{
    hal::StoragePaths paths() const override { return {}; }
    std::vector<hal::Volume> volumes() override { return {}; }
    int changeHandle() const noexcept override { return hal::Storage::changeHandle(); }
    base::Result<void> eject(const std::string&) override { return hal::Storage::eject({}); }
    void syncAll() noexcept override { hal::Storage::syncAll(); }
};

struct FakePower final : hal::Power
{
    void muteOutputs(bool) noexcept override { hal::Power::muteOutputs(false); }
    void setScreenDimmed(bool) override { hal::Power::setScreenDimmed(false); }
    void inhibitIdle(bool) override { hal::Power::inhibitIdle(false); }
    void setAudioDrain(std::function<void()>) override { hal::Power::setAudioDrain({}); }
    base::Result<void> enterStandbyStandalone() override { return hal::Power::enterStandbyStandalone(); }
};

struct FakeSensors final : hal::Sensors
{
    std::optional<float> socTemperatureC() override { return hal::Sensors::socTemperatureC(); }
    std::optional<float> cpuFrequencyMHz(int) override { return hal::Sensors::cpuFrequencyMHz(0); }
    bool usbOvercurrent() override { return hal::Sensors::usbOvercurrent(); }
};

struct FakeNetwork final : hal::Network
{
    std::vector<base::os::NetInterface> interfaces() override { return {}; }
};

struct FakeSystemTuning final : hal::SystemTuning
{
    base::threads::ThreadMap threadMap() const override
    {
        base::threads::ThreadMap m;
        return m;
    }
    hal::TuningReport apply(base::threads::ThreadMap&) override { return {}; }
    void restore() noexcept override { hal::SystemTuning::restore(); }
};

struct FakePlatform final : hal::Platform
{
    std::string_view id() const noexcept override { return "fake"; }
    std::string describe() const override { return "fake"; }
    hal::Capabilities caps() const noexcept override { return {}; }
    const hal::BoardProfile& board() const noexcept override
    {
        static hal::BoardProfile bp;
        return bp;
    }
    hal::Clock& clock() noexcept override
    {
        static FakeClock c;
        return c;
    }
    hal::AudioSystem& audio() noexcept override
    {
        static FakeAudioSystem a;
        return a;
    }
    hal::MidiSystem& midi() noexcept override
    {
        static FakeMidiSystem m;
        return m;
    }
    hal::Storage& storage() noexcept override
    {
        static FakeStorage s;
        return s;
    }
    hal::Power& power() noexcept override
    {
        static FakePower p;
        return p;
    }
    hal::Sensors& sensors() noexcept override
    {
        static FakeSensors s;
        return s;
    }
    hal::SystemTuning& tuning() noexcept override
    {
        static FakeSystemTuning t;
        return t;
    }
    base::threads::ThreadMap& threadMap() noexcept override
    {
        static base::threads::ThreadMap m;
        return m;
    }
    hal::Display* display() noexcept override { return hal::Platform::display(); }
    hal::TouchInput* touch() noexcept override { return hal::Platform::touch(); }
    hal::Panel* panel() noexcept override { return hal::Platform::panel(); }
    hal::Strip* strip() noexcept override { return hal::Platform::strip(); }
    hal::Network* network() noexcept override { return hal::Platform::network(); }
    hal::KeyBindings* keyBindings() noexcept override { return hal::Platform::keyBindings(); }
    bool pumpEvents() override { return hal::Platform::pumpEvents(); }
};

struct FakeRenderSurface final : hal::RenderSurface
{
    hal::RenderBackend backend() const noexcept override { return hal::RenderBackend::Soft; }
    hal::Size size() const noexcept override { return {}; }
    hal::FrameBuffer* backBuffer() noexcept override { return hal::RenderSurface::backBuffer(); }
    bool makeCurrent() noexcept override { return hal::RenderSurface::makeCurrent(); }
    const hal::Gles2Api* gles() const noexcept override { return hal::RenderSurface::gles(); }
    void present(std::span<const hal::Rect>) override {}
};

struct FakeDisplay final : hal::Display
{
    hal::DisplayMode mode() const noexcept override { return {}; }
    base::Result<std::unique_ptr<hal::RenderSurface>> createSurface(hal::RenderBackend) override
    {
        return base::Result<std::unique_ptr<hal::RenderSurface>>::failure("no");
    }
    void setBacklight(float) override { hal::Display::setBacklight(0); }
    void restore() noexcept override { hal::Display::restore(); }
};
} // namespace

TEST_CASE("cov4 hal: defaults structs helpers", "[cov4][hal]")
{
    hal::BoardProfile bp{};
    bp.outputs = hal::bit(hal::OutputPort::Main);
    bp.inputs = hal::bit(hal::InputPort::LineIn);
    CHECK(bp.has(hal::OutputPort::Main));
    CHECK_FALSE(bp.has(hal::OutputPort::Out34));
    CHECK(hal::kOutputPortNames[0] == "MAIN");
    CHECK(hal::info(hal::Control::Pad1).name == "pad.1");
    CHECK(hal::nameOf(hal::Control::Pad1) == "pad.1");
    auto c = hal::controlFromName("pad.1");
    REQUIRE(c.has_value());
    CHECK(hal::pad(1) == hal::Control::Pad1);
    CHECK(hal::step(1) == hal::Control::Step1);
    CHECK(hal::knob(1) == hal::Control::Knob1);
    CHECK(hal::isPad(hal::Control::Pad1));
    CHECK(hal::isStep(hal::Control::Step1));
    CHECK(hal::isKnob(hal::Control::Knob1));
    CHECK(hal::indexOf(hal::Control::Pad1) == 1);
    CHECK(hal::kindName(hal::ControlEvent::Kind::Press) == "press");

    hal::Size a{1, 2}, b{1, 2};
    CHECK(a == b);
    CHECK_FALSE(hal::Rect{0, 0, 1, 1}.empty());

    hal::Rgb r1{1, 2, 3}, r2{1, 2, 3};
    CHECK(r1 == r2);

    hal::TouchCalibration tc{};
    CHECK(static_cast<double>(tc.a) == Catch::Approx(1.0).margin(0.0));

    hal::LoadMeter lm;
    lm.record(100, 200);
    CHECK(lm.last() >= 0.0f);
    CHECK(lm.take() >= 0.0f);

    FakeClock clk;
    clk.sleepUntilNs(100000);
    CHECK(clk.wallTrusted());

    hal::SystemClock sc;
    sc.sleepUntilNs(base::os::monotonicNs() + 100000);
    (void)sc.monotonicNs();
    (void)sc.wallNs();
    (void)sc.wallTrusted();

    FakeAudioDevice ad;
    CHECK(static_cast<double>(ad.takeLoad()) == Catch::Approx(-1.0).margin(0.0));
    CHECK(ad.analogLoop() == nullptr);
    FakeAudioCallback cb;
    (void)ad.start(cb);
    ad.stop();

    FakeAnalogLoop al;
    al.selectLoop();
    al.setLimiter(true);
    al.setHighpassCv(1);

    FakeDisplay disp;
    disp.setBacklight(0.5f);
    disp.restore();
    auto surf = disp.createSurface(hal::RenderBackend::Soft);
    CHECK_FALSE(surf.ok());

    FakeRenderSurface rs;
    CHECK(rs.backBuffer() == nullptr);
    CHECK_FALSE(rs.makeCurrent());
    CHECK(rs.gles() == nullptr);

    FakeTouchInput ti;
    hal::TouchCalibration tc2{};
    ti.setCalibration(tc2);
    CHECK_FALSE(ti.calibration().has_value());

    FakePanel panel;
    panel.setLamp(hal::Control::Pad1, hal::Rgb{}, 0);
    panel.commitLamps();
    panel.hardMute(true);
    panel.setFixedVelocity(true);

    FakeStrip strip;
    strip.setLeds(0);

    FakeMidiPort mp;
    CHECK(mp.outputHandle() == -1);
    CHECK(mp.writeRealtime(0xF8));
    CHECK(mp.lastByte == 0xF8);
    CHECK_FALSE(mp.setHardwareThru(true));

    FakeMidiSystem ms;
    CHECK(ms.usbDeviceMode() == hal::UsbDeviceMode::Unavailable);
    CHECK_FALSE(ms.setUsbDeviceMode(hal::UsbDeviceMode::Midi).ok());

    FakeStorage st;
    st.syncAll();
    CHECK_FALSE(st.eject("x").ok());
    CHECK(st.changeHandle() == -1);

    FakePower pw;
    pw.muteOutputs(true);
    pw.setScreenDimmed(true);
    pw.inhibitIdle(true);
    pw.setAudioDrain([] {});
    CHECK_FALSE(pw.enterStandbyStandalone().ok());

    FakeSensors sn;
    CHECK_FALSE(sn.socTemperatureC().has_value());
    CHECK_FALSE(sn.cpuFrequencyMHz(0).has_value());
    CHECK_FALSE(sn.usbOvercurrent());

    FakeNetwork net;
    CHECK(net.interfaces().empty());

    FakeSystemTuning tune;
    tune.restore();

    FakePlatform plat;
    CHECK(plat.display() == nullptr);
    CHECK(plat.touch() == nullptr);
    CHECK(plat.panel() == nullptr);
    CHECK(plat.strip() == nullptr);
    CHECK(plat.network() == nullptr);
    CHECK(plat.keyBindings() == nullptr);
    CHECK(plat.pumpEvents());
}
