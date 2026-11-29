// Loopback MIDI ports: whatever is written to a port's output comes back on its input, with the time it was written.
// The headless platform offers them as "loop:1" … "loop:4" for MIDI tests (clock out → clock in, SysEx round trips).
#pragma once

#include "base/os/Event.h"
#include "base/os/Time.h"
#include "base/rt/SpscQueue.h"
#include "hal/Midi.h"

#include <memory>
#include <string>
#include <vector>

namespace platform::shared
{
class LoopbackMidiPort final : public hal::MidiPort
{
public:
    explicit LoopbackMidiPort(hal::MidiPortInfo info) : info_(std::move(info)) {}

    const hal::MidiPortInfo& info() const noexcept override { return info_; }
    int inputHandle() const noexcept override { return ready_.nativeHandle(); }
    int read(std::span<std::uint8_t> buffer, std::int64_t& timeNs) noexcept override
    {
        ready_.consume();
        int n = 0;
        Byte b;
        while (static_cast<std::size_t>(n) < buffer.size() && queue_.pop(b))
        {
            if (n == 0)
                timeNs = b.timeNs;
            buffer[static_cast<std::size_t>(n++)] = b.value;
        }
        if (queue_.sizeApprox() > 0)
            ready_.signal(); // more waiting: stay readable
        return n;
    }
    int write(std::span<const std::uint8_t> bytes) noexcept override
    {
        const auto now = base::os::monotonicNs();
        int n = 0;
        for (auto v : bytes)
        {
            if (! queue_.push({v, now}))
                break;
            ++n;
        }
        if (n > 0)
            ready_.signal();
        return n;
    }
    bool lost() const noexcept override { return false; }

private:
    struct Byte
    {
        std::uint8_t value;
        std::int64_t timeNs;
    };
    hal::MidiPortInfo info_;
    base::os::Event ready_;
    base::rt::SpscQueue<Byte, 8192> queue_;
};

class LoopbackMidiSystem final : public hal::MidiSystem
{
public:
    explicit LoopbackMidiSystem(int ports = 4)
    {
        for (int i = 1; i <= ports; ++i)
        {
            hal::MidiPortInfo p;
            p.id = "loop:" + std::to_string(i);
            p.name = "Loopback " + std::to_string(i);
            p.kind = hal::MidiPortKind::Virtual;
            p.input = p.output = true;
            infos_.push_back(p);
        }
    }
    std::vector<hal::MidiPortInfo> list() override { return infos_; }
    base::Result<std::unique_ptr<hal::MidiPort>> open(const std::string& id) override
    {
        for (const auto& p : infos_)
            if (p.id == id)
                return std::unique_ptr<hal::MidiPort>(std::make_unique<LoopbackMidiPort>(p));
        return base::Result<std::unique_ptr<hal::MidiPort>>::failure("MIDI port not found", id);
    }

private:
    std::vector<hal::MidiPortInfo> infos_;
};
} // namespace platform::shared
