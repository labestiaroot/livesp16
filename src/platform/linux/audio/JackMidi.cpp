#include "platform/linux/audio/JackMidi.h"

#include "base/os/Time.h"

#include <algorithm>

namespace platform::linux_desktop
{
namespace
{
int dataBytes(std::uint8_t status) noexcept
{
    switch (status & 0xF0)
    {
    case 0xC0:
    case 0xD0: return 1;
    case 0xF0: return status == 0xF2 ? 2 : (status == 0xF1 || status == 0xF3 ? 1 : 0);
    default: return 2;
    }
}

class JackMidiPort final : public hal::MidiPort
{
public:
    explicit JackMidiPort(std::shared_ptr<JackMidiPorts> ports) : ports_(std::move(ports)), info_(JackMidiPorts::portInfo()) {}
    const hal::MidiPortInfo& info() const noexcept override { return info_; }
    int inputHandle() const noexcept override { return ports_->inputHandle(); }
    int read(std::span<std::uint8_t> buffer, std::int64_t& timeNs) noexcept override { return ports_->read(buffer, timeNs); }
    int write(std::span<const std::uint8_t> bytes) noexcept override { return ports_->write(bytes); }
    bool lost() const noexcept override { return ports_->gone(); }

private:
    std::shared_ptr<JackMidiPorts> ports_;
    hal::MidiPortInfo info_;
};
} // namespace

int MidiAssembler::feed(std::uint8_t b) noexcept
{
    realtime_ = false;
    if (b >= 0xF8)
    {
        realtime_ = true;
        rt_ = b;
        return 1;
    }
    if (b >= 0x80)
    {
        if (sysex_)
        {
            sysex_ = false;
            if (b == 0xF7 && length_ < kMaxSysex)
            {
                buffer_[static_cast<std::size_t>(length_++)] = b;
                const int n = length_;
                length_ = 0;
                return n;
            }
            length_ = 0; // a SysEx cut short by another status (or too long): dropped
        }
        if (b == 0xF7)
            return 0;
        if (b == 0xF0)
        {
            sysex_ = true;
            running_ = 0;
            buffer_[0] = b;
            length_ = 1;
            return 0;
        }
        running_ = b < 0xF0 ? b : 0;
        need_ = dataBytes(b);
        buffer_[0] = b;
        length_ = 1;
        if (need_ == 0)
        {
            length_ = 0;
            return b == 0xF6 ? 1 : 0; // tune request; F4 / F5 are undefined
        }
        return 0;
    }
    if (sysex_)
    {
        if (length_ < kMaxSysex)
            buffer_[static_cast<std::size_t>(length_++)] = b;
        return 0;
    }
    if (length_ == 0)
    {
        if (running_ == 0)
            return 0; // a data byte without a status: ignored
        buffer_[0] = running_;
        need_ = dataBytes(running_);
        length_ = 1;
    }
    buffer_[static_cast<std::size_t>(length_++)] = b;
    if (length_ < 1 + need_)
        return 0;
    const int n = length_;
    length_ = 0;
    return n;
}

hal::MidiPortInfo JackMidiPorts::portInfo()
{
    hal::MidiPortInfo p;
    p.id = kJackMidiId;
    p.name = "JACK MIDI (livesp16:midi_in / midi_out)";
    p.kind = hal::MidiPortKind::Jack;
    p.input = p.output = true;
    return p;
}

std::unique_ptr<hal::MidiPort> JackMidiPorts::openPort(std::shared_ptr<JackMidiPorts> ports)
{
    return std::make_unique<JackMidiPort>(std::move(ports));
}

void JackMidiPorts::restart() noexcept
{
    fromJack_.releaseOwnership();
    toJack_.releaseOwnership();
    fromJackChunks_.releaseOwnership();
    toJackChunks_.releaseOwnership();
    lastWakeNs_ = 0;
}

void JackMidiPorts::process(jack::nframes_t frames, std::int64_t wakeNs, double rate) noexcept
{
    const double nsPerFrame = rate > 0 ? 1e9 / rate : 0.0;
    if (in_ != nullptr)
    {
        void* buffer = api_.port_get_buffer(in_, frames);
        const std::uint32_t count = buffer != nullptr ? api_.midi_get_event_count(buffer) : 0;
        // The period's events arrived during the period before this wake-up.
        const auto periodStart = wakeNs - static_cast<std::int64_t>(static_cast<double>(frames) * nsPerFrame);
        bool any = false;
        for (std::uint32_t i = 0; i < count; ++i)
        {
            jack::midi_event_t ev {};
            if (api_.midi_event_get(&ev, buffer, i) != 0 || ev.buffer == nullptr || ev.size == 0)
                continue;
            if (kQueueBytes - fromJack_.sizeApprox() < ev.size || fromJackChunks_.sizeApprox() >= kChunks)
            {
                dropped_.fetch_add(1, std::memory_order_relaxed);
                continue;
            }
            for (std::size_t k = 0; k < ev.size; ++k)
                fromJack_.push(ev.buffer[k]);
            const auto at = periodStart + static_cast<std::int64_t>(static_cast<double>(ev.time) * nsPerFrame);
            fromJackChunks_.push({std::min(at, wakeNs), static_cast<std::uint32_t>(ev.size)});
            any = true;
        }
        if (any)
            wake_.signal();
    }
    const std::int64_t previous = lastWakeNs_;
    lastWakeNs_ = wakeNs;
    if (out_ == nullptr)
        return;
    void* buffer = api_.port_get_buffer(out_, frames);
    if (buffer == nullptr || frames == 0)
        return;
    api_.midi_clear_buffer(buffer);
    jack::nframes_t last = 0; // JACK wants the period's events in time order
    if (pendingWrite_)
    {
        if (api_.midi_event_write(buffer, 0, assembler_.message(), static_cast<std::size_t>(pendingLength_)) != 0)
            return;
        pendingWrite_ = false;
    }
    std::uint8_t b = 0;
    while (toJack_.pop(b))
    {
        if (outLeft_ == 0)
        {
            Chunk c;
            if (toJackChunks_.pop(c))
            {
                outLeft_ = c.bytes;
                outTimeNs_ = c.timeNs;
            }
        }
        if (outLeft_ > 0)
            --outLeft_;
        const int n = assembler_.feed(b);
        if (n == 0)
            continue;
        // The write's place in the previous period, one period later (frame 0 for an older write, the first period
        // or a late one).
        jack::nframes_t at = last;
        if (previous > 0 && outTimeNs_ > previous && nsPerFrame > 0)
        {
            const double offset = static_cast<double>(outTimeNs_ - previous) / nsPerFrame;
            at = offset >= static_cast<double>(frames - 1) ? frames - 1 : static_cast<jack::nframes_t>(offset);
            at = std::max(at, last);
        }
        if (api_.midi_event_write(buffer, at, assembler_.message(), static_cast<std::size_t>(n)) != 0)
        {
            pendingWrite_ = true; // the period's buffer is full: the rest waits for the next one
            pendingLength_ = n;
            break;
        }
        last = at;
    }
}

int JackMidiPorts::read(std::span<std::uint8_t> buffer, std::int64_t& timeNs) noexcept
{
    wake_.consume();
    if (inLeft_ == 0)
    {
        Chunk c;
        if (! fromJackChunks_.pop(c))
            return gone() ? -1 : 0;
        inLeft_ = c.bytes;
        inTimeNs_ = c.timeNs;
    }
    std::size_t n = 0;
    while (n < buffer.size() && n < inLeft_ && fromJack_.pop(buffer[n]))
        ++n;
    inLeft_ -= static_cast<std::uint32_t>(n);
    timeNs = inTimeNs_;
    if (inLeft_ > 0 || fromJackChunks_.sizeApprox() > 0)
        wake_.signal(); // more is waiting
    return static_cast<int>(n);
}

int JackMidiPorts::write(std::span<const std::uint8_t> bytes) noexcept { return write(bytes, base::os::monotonicNs()); }

int JackMidiPorts::write(std::span<const std::uint8_t> bytes, std::int64_t timeNs) noexcept
{
    if (gone())
        return -1;
    if (bytes.empty() || toJackChunks_.sizeApprox() >= kChunks)
        return 0;
    // The chunk goes first: the process thread may then wait for its bytes, never take bytes without their time.
    const auto n = std::min(bytes.size(), kQueueBytes - toJack_.sizeApprox());
    if (n == 0)
        return 0;
    toJackChunks_.push({timeNs, static_cast<std::uint32_t>(n)});
    for (std::size_t k = 0; k < n; ++k)
        toJack_.push(bytes[k]);
    return static_cast<int>(n);
}
} // namespace platform::linux_desktop
