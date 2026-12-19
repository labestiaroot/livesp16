// The unit's MIDI ports (see Imx6MidiSystem.h).
#include "platform/imx6/midi/Imx6MidiSystem.h"

#include "base/Log.h"
#include "platform/imx6/io/UnitMidi.h"
#include "platform/imx6/io/UsbGadget.h"
#include "platform/shared/linux/midi/RawMidi.h"

#include <fcntl.h>
#include <unistd.h>

#include <atomic>

namespace platform::imx6
{
namespace
{
namespace alsa = shared::linux_alsa;

// The USB-B gadget switch is a short script, not a render: a bound well under the old 30 s stall keeps the message
// thread responsive, and a timeout kills the script's whole process group (io::runCommand).
constexpr int kUsbSwitchTimeoutMs = 5000;

std::string cardIdOf(const std::string& device) // "hw:CARD=<id>,DEV=…"
{
    const auto at = device.find("CARD=");
    if (at == std::string::npos)
        return {};
    const auto end = device.find(',', at);
    return device.substr(at + 5, end == std::string::npos ? std::string::npos : end - at - 5);
}

struct Port
{
    hal::MidiPortInfo info;
    std::string device;
};

std::vector<Port> ports()
{
    std::vector<Port> out;
    for (auto& e : alsa::listRawMidi())
    {
        Port p {e.info, e.device};
        switch (io::classifyMidiCard(cardIdOf(e.device), e.info.name))
        {
        case io::UnitPort::Din:
            p.info.id = std::string(io::kDinPortId);
            p.info.name = std::string(io::kDinPortName);
            p.info.kind = hal::MidiPortKind::DinUart;
            p.info.fixedSlot = io::unitFixedSlot(io::UnitPort::Din);
            p.info.hardwareThru = true;
            p.info.realtimeQueue = true;
            p.info.bytesPerSecond = io::kDinBytesPerSecond;
            break;
        case io::UnitPort::Usb:
            p.info.id = std::string(io::kUsbPortId);
            p.info.name = std::string(io::kUsbPortName);
            p.info.kind = hal::MidiPortKind::UsbGadget;
            p.info.fixedSlot = io::unitFixedSlot(io::UnitPort::Usb);
            break;
        case io::UnitPort::None: break;
        }
        out.push_back(std::move(p));
    }
    return out;
}

// The DIN port: the raw MIDI port plus the realtime queue and the hardware THRU switch.
class DinPort final : public hal::MidiPort
{
public:
    explicit DinPort(std::unique_ptr<hal::MidiPort> raw) : raw_(std::move(raw))
    {
        // After the raw output is open (else the queue answers ESRCH).
        queue_ = ::open(io::kDinMidiDevice, O_WRONLY | O_CLOEXEC);
        if (queue_ >= 0 && ! io::verifyDinMidiFd(queue_))
        {
            APP_LOG_ERROR("midi", "%s is not char device %u:%u — closing to prevent 0x%lx ioctl collision",
                          io::kDinMidiDevice, io::kDinMidiMajor, io::kDinMidiMinor, io::kDinRealtimeIoctl);
            ::close(queue_);
            queue_ = -1;
        }
    }
    ~DinPort() override
    {
        if (queue_ >= 0)
            ::close(queue_);
    }
    const hal::MidiPortInfo& info() const noexcept override { return raw_->info(); }
    int inputHandle() const noexcept override { return raw_->inputHandle(); }
    int read(std::span<std::uint8_t> b, std::int64_t& t) noexcept override { return raw_->read(b, t); }
    int write(std::span<const std::uint8_t> b) noexcept override { return raw_->write(b); }
    int outputHandle() const noexcept override { return raw_->outputHandle(); }
    bool writeRealtime(std::uint8_t byte) noexcept override
    {
        const int code = io::dinRealtimeCode(byte);
        if (code >= 0 && queue_ >= 0 && queueOn_.load(std::memory_order_relaxed))
            switch (io::queueDinRealtimeVerified(queue_, code))
            {
            case io::QueueResult::Queued: return true;
            case io::QueueResult::RawThisTime: break;
            case io::QueueResult::Disable: queueOn_.store(false, std::memory_order_relaxed); break;
            }
        return raw_->write({&byte, 1}) == 1;
    }
    bool setHardwareThru(bool on) override { return io::setDinHardwareThru(on); }
    bool lost() const noexcept override { return raw_->lost(); }

private:
    std::unique_ptr<hal::MidiPort> raw_;
    int queue_ = -1;
    std::atomic<bool> queueOn_ {true};
};
} // namespace

Imx6MidiSystem::~Imx6MidiSystem() { cancelUsbDeviceModeSwitch(); }

std::vector<hal::MidiPortInfo> Imx6MidiSystem::list()
{
    std::vector<hal::MidiPortInfo> out;
    for (auto& p : ports())
        out.push_back(std::move(p.info));
    return out;
}

base::Result<std::unique_ptr<hal::MidiPort>> Imx6MidiSystem::open(const std::string& id)
{
    for (auto& p : ports())
    {
        if (p.info.id != id)
            continue;
        auto port = alsa::openRawMidi(p.info, p.device);
        if (! port || p.info.kind != hal::MidiPortKind::DinUart)
            return port;
        return std::unique_ptr<hal::MidiPort>(std::make_unique<DinPort>(std::move(port.value())));
    }
    return base::Result<std::unique_ptr<hal::MidiPort>>::failure("MIDI port not found", id);
}

hal::UsbDeviceMode Imx6MidiSystem::usbDeviceMode() const { return io::probeUsbGadget(); }

base::Result<void> Imx6MidiSystem::setUsbDeviceMode(hal::UsbDeviceMode mode)
{
    using R = base::Result<void>;
    const auto now = io::probeUsbGadget();
    if (now == mode)
        return {};
    if (now == hal::UsbDeviceMode::MassStorage && io::usbHostConfigured())
        return R::failure("Eject the SP-16 on the computer first", "a USB host has the storage gadget configured");
    const auto argv = io::usbGadgetCommand(mode, now, ::access(io::kUsbGadgetScript, X_OK) == 0);
    if (argv.empty())
        return R::failure("The USB port cannot be switched", std::string(io::kUsbGadgetScript) + " missing");
    usbSwitchCancel_.store(false, std::memory_order_release);
    const int status = io::runCommand(argv, "/root/pdj", kUsbSwitchTimeoutMs, &usbSwitchCancel_);
    const auto after = io::probeUsbGadget();
    APP_LOG_INFO("midi", "usb-b: %s %s → status %d", argv[0].c_str(), argv.size() > 1 ? argv[1].c_str() : "", status);
    if (status == io::kAbandoned)
        return R::failure("The USB port switch was cancelled", "shutdown");
    if (after != mode)
        return R::failure("The USB port did not switch",
                          status == -1 ? "timed out after " + std::to_string(kUsbSwitchTimeoutMs) + " ms"
                                       : "status " + std::to_string(status));
    return {};
}
} // namespace platform::imx6
