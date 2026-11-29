#include "platform/shared/linux/midi/RawMidi.h"

#include "base/os/Time.h"

#include <alsa/asoundlib.h>
#include <poll.h>

#include <atomic>
#include <cerrno>
#include <map>
#include <utility>

namespace platform::shared::linux_alsa
{
namespace
{
int pollHandle(snd_rawmidi_t* h) noexcept
{
    if (h == nullptr)
        return -1;
    pollfd fd {};
    return snd_rawmidi_poll_descriptors(h, &fd, 1) == 1 ? fd.fd : -1;
}

class RawMidiPort final : public hal::MidiPort
{
public:
    RawMidiPort(hal::MidiPortInfo info, snd_rawmidi_t* in, snd_rawmidi_t* out) noexcept
        : info_(std::move(info)), in_(in), out_(out), inHandle_(pollHandle(in)), outHandle_(pollHandle(out))
    {
    }
    ~RawMidiPort() override
    {
        if (in_ != nullptr)
            snd_rawmidi_close(in_);
        if (out_ != nullptr)
        {
            snd_rawmidi_drop(out_); // do not wait for a gone or stalled device
            snd_rawmidi_close(out_);
        }
    }
    RawMidiPort(const RawMidiPort&) = delete;
    RawMidiPort& operator= (const RawMidiPort&) = delete;

    const hal::MidiPortInfo& info() const noexcept override { return info_; }
    int inputHandle() const noexcept override { return inHandle_; }
    int outputHandle() const noexcept override { return outHandle_; }

    int read(std::span<std::uint8_t> buffer, std::int64_t& timeNs) noexcept override
    {
        if (in_ == nullptr || lost_.load(std::memory_order_relaxed))
            return -1;
        const ssize_t got = snd_rawmidi_read(in_, buffer.data(), buffer.size());
        if (got == -EAGAIN || got == 0)
            return 0;
        if (got < 0)
            return fail(got);
        timeNs = base::os::monotonicNs();
        return static_cast<int>(got);
    }

    int write(std::span<const std::uint8_t> bytes) noexcept override
    {
        if (out_ == nullptr || lost_.load(std::memory_order_relaxed))
            return -1;
        if (bytes.empty())
            return 0;
        const ssize_t r = snd_rawmidi_write(out_, bytes.data(), bytes.size());
        if (r == -EAGAIN)
            return 0;
        return r < 0 ? fail(r) : static_cast<int>(r);
    }

    bool lost() const noexcept override { return lost_.load(std::memory_order_relaxed); }

private:
    int fail(ssize_t error) noexcept
    {
        if (error != -EINTR)
            lost_.store(true, std::memory_order_relaxed); // ENODEV (unplugged), EIO, EBADFD
        return error == -EINTR ? 0 : -1;
    }

    hal::MidiPortInfo info_;
    snd_rawmidi_t* in_;
    snd_rawmidi_t* out_;
    int inHandle_, outHandle_;
    std::atomic<bool> lost_ {false};
};

struct Found
{
    int device = 0, subdevice = 0;
    std::string subName;
    bool input = false, output = false;
};

void listStream(snd_ctl_t* ctl, int device, snd_rawmidi_stream_t stream, std::map<std::pair<int, int>, Found>& out)
{
    snd_rawmidi_info_t* info = nullptr;
    snd_rawmidi_info_alloca(&info);
    snd_rawmidi_info_set_device(info, static_cast<unsigned>(device));
    snd_rawmidi_info_set_stream(info, stream);
    snd_rawmidi_info_set_subdevice(info, 0);
    if (snd_ctl_rawmidi_info(ctl, info) < 0)
        return;
    const unsigned count = snd_rawmidi_info_get_subdevices_count(info);
    for (unsigned s = 0; s < count; ++s)
    {
        snd_rawmidi_info_set_subdevice(info, s);
        if (snd_ctl_rawmidi_info(ctl, info) < 0)
            continue;
        auto& f = out[{device, static_cast<int>(s)}];
        f.device = device;
        f.subdevice = static_cast<int>(s);
        if (const char* n = snd_rawmidi_info_get_subdevice_name(info); n != nullptr && f.subName.empty())
            f.subName = n;
        (stream == SND_RAWMIDI_STREAM_INPUT ? f.input : f.output) = true;
    }
}
} // namespace

std::string rawMidiDevice(std::string_view cardId, int device, int subdevice)
{
    return "hw:CARD=" + std::string(cardId) + ",DEV=" + std::to_string(device) + ",SUBDEV=" + std::to_string(subdevice);
}

std::string rawMidiName(std::string_view cardName, int portsOnCard, int device, int subdevice,
                        std::string_view subdeviceName)
{
    if (portsOnCard <= 1)
        return std::string(cardName);
    while (! subdeviceName.empty() && subdeviceName.back() == ' ')
        subdeviceName.remove_suffix(1);
    if (! subdeviceName.empty())
        return std::string(subdeviceName);
    return std::string(cardName) + " " + std::to_string(device + 1) + "-" + std::to_string(subdevice + 1);
}

hal::MidiPortKind rawMidiKind(std::string_view driver)
{
    if (driver == "USB-Audio")
        return hal::MidiPortKind::UsbHost;
    if (driver == "VirMIDI")
        return hal::MidiPortKind::Virtual;
    return hal::MidiPortKind::Card;
}

std::vector<RawMidiEndpoint> listRawMidi()
{
    std::vector<RawMidiEndpoint> out;
    snd_ctl_card_info_t* card = nullptr;
    snd_ctl_card_info_alloca(&card);
    for (int n = -1; snd_card_next(&n) == 0 && n >= 0;)
    {
        const std::string hw = "hw:" + std::to_string(n);
        snd_ctl_t* ctl = nullptr;
        if (snd_ctl_open(&ctl, hw.c_str(), SND_CTL_NONBLOCK) < 0)
            continue;
        if (snd_ctl_card_info(ctl, card) < 0)
        {
            snd_ctl_close(ctl);
            continue;
        }
        const std::string id = snd_ctl_card_info_get_id(card);
        const std::string driver = snd_ctl_card_info_get_driver(card);
        std::string name = snd_ctl_card_info_get_name(card);
        if (name.empty())
            name = id;
        std::map<std::pair<int, int>, Found> found;
        for (int device = -1; snd_ctl_rawmidi_next_device(ctl, &device) == 0 && device >= 0;)
        {
            listStream(ctl, device, SND_RAWMIDI_STREAM_INPUT, found);
            listStream(ctl, device, SND_RAWMIDI_STREAM_OUTPUT, found);
        }
        snd_ctl_close(ctl);
        for (const auto& [key, f] : found)
        {
            RawMidiEndpoint e;
            e.device = rawMidiDevice(id, f.device, f.subdevice);
            e.info.id = "raw:" + e.device;
            e.info.name = rawMidiName(name, static_cast<int>(found.size()), f.device, f.subdevice, f.subName);
            e.info.kind = rawMidiKind(driver);
            e.info.input = f.input;
            e.info.output = f.output;
            out.push_back(std::move(e));
        }
    }
    return out;
}

base::Result<std::unique_ptr<hal::MidiPort>> openRawMidi(const hal::MidiPortInfo& info, const std::string& alsaName)
{
    using R = base::Result<std::unique_ptr<hal::MidiPort>>;
    if (! info.input && ! info.output)
        return R::failure("MIDI port has neither input nor output", info.id);
    snd_rawmidi_t* in = nullptr;
    snd_rawmidi_t* out = nullptr;
    // Non-blocking open too: a blocking one waits for as long as another program holds the port.
    const int r = snd_rawmidi_open(info.input ? &in : nullptr, info.output ? &out : nullptr, alsaName.c_str(),
                                   SND_RAWMIDI_NONBLOCK);
    if (r < 0)
        return R::failure(snd_strerror(r), info.id);
    return R(std::unique_ptr<hal::MidiPort>(std::make_unique<RawMidiPort>(info, in, out)));
}
} // namespace platform::shared::linux_alsa
