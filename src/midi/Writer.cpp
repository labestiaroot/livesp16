#include "midi/Writer.h"

namespace midi
{
using engine::midi_rt::OutClass;

void Writer::configure(const Config& c) noexcept
{
    config_ = c;
    budget_.setRate(c.bytesPerSecond);
    running_ = 0;
}

void Writer::clear() noexcept
{
    size_ = 0;
    sysexHead_ = sysexLen_ = sysexEnd_ = 0;
    sysexOpen_ = false;
    sysexForceClose_ = false;
    partialLen_ = 0;
    running_ = 0;
}

bool Writer::insert(const Entry& e) noexcept
{
    if (size_ == kCapacity)
    {
        ++dropped_;
        return false;
    }
    int i = size_++;
    while (i > 0)
    {
        const int parent = (i - 1) / 2;
        if (! before(e, heap_[static_cast<std::size_t>(parent)]))
            break;
        heap_[static_cast<std::size_t>(i)] = heap_[static_cast<std::size_t>(parent)];
        i = parent;
    }
    heap_[static_cast<std::size_t>(i)] = e;
    return true;
}

void Writer::popTop() noexcept
{
    const Entry last = heap_[static_cast<std::size_t>(--size_)];
    int i = 0;
    for (;;)
    {
        const int l = 2 * i + 1, r = l + 1;
        int m = i;
        const Entry* best = &last;
        if (l < size_ && before(heap_[static_cast<std::size_t>(l)], *best))
        {
            m = l;
            best = &heap_[static_cast<std::size_t>(l)];
        }
        if (r < size_ && before(heap_[static_cast<std::size_t>(r)], *best))
            m = r;
        if (m == i)
            break;
        heap_[static_cast<std::size_t>(i)] = heap_[static_cast<std::size_t>(m)];
        i = m;
    }
    if (size_ > 0)
        heap_[static_cast<std::size_t>(i)] = last;
}

bool Writer::push(const engine::midi_rt::MidiOutEvent& e, const engine::midi_rt::TimeAnchor& a) noexcept
{
    if (e.size < 1 || e.size > 3)
        return false;
    return insert({a.deadlineNs(e) + config_.offsetNs, seq_++, static_cast<std::uint8_t>(e.cls()), e.order(), e.size,
                   e.bytes});
}

bool Writer::pushAt(std::int64_t deadlineNs, std::span<const std::uint8_t> bytes) noexcept
{
    if (bytes.empty() || bytes.size() > 3)
        return false;
    Entry en {deadlineNs, seq_++, static_cast<std::uint8_t>(engine::midi_rt::classOf(bytes[0])),
              engine::midi_rt::orderOf(bytes[0]), static_cast<std::uint8_t>(bytes.size()), {}};
    for (std::size_t i = 0; i < bytes.size(); ++i)
        en.bytes[i] = bytes[i];
    return insert(en);
}

bool Writer::pushMerged(std::int64_t arrivalNs, std::span<const std::uint8_t> bytes) noexcept
{
    if (bytes.empty() || bytes.size() > 3)
        return false;
    Entry en {arrivalNs, seq_++, static_cast<std::uint8_t>(engine::midi_rt::classOf(bytes[0])), kMergedOrder,
              static_cast<std::uint8_t>(bytes.size()), {}};
    for (std::size_t i = 0; i < bytes.size(); ++i)
        en.bytes[i] = bytes[i];
    return insert(en);
}

bool Writer::pushSysex(std::span<const std::uint8_t> chunk, bool last, bool aborted) noexcept
{
    const std::size_t extra = aborted && (chunk.empty() || chunk.back() != 0xF7) ? 1 : 0;
    // Reserve 1 byte in kSysexBytes for a closing 0xF7 so normal payload pushes cannot exhaust the terminator slot.
    const bool closesStream = extra != 0 || (last && ! chunk.empty() && chunk.back() == 0xF7);
    const std::size_t limit = closesStream ? kSysexBytes : (kSysexBytes - 1);
    const std::size_t avail = sysexLen_ <= limit ? limit - sysexLen_ : 0;
    if (chunk.size() > avail || extra > avail - chunk.size())
    {
        ++dropped_;
        if (sysexOpen_)
        {
            sysexLen_ = sysexEnd_;
            sysexForceClose_ = true;
        }
        return false;
    }
    for (const std::uint8_t b : chunk)
        sysex_[(sysexHead_ + sysexLen_++) % kSysexBytes] = b;
    if (extra != 0)
        sysex_[(sysexHead_ + sysexLen_++) % kSysexBytes] = 0xF7; // close an aborted SysEx on the wire
    // Atomic forwarding: a SysEx is written once it is complete, or streamed when it is too long to hold.
    if (last || sysexLen_ > kSysexBytes / 2)
        sysexEnd_ = sysexLen_;
    return true;
}

bool Writer::writeBytes(std::span<const std::uint8_t> b, std::int64_t now, hal::MidiPort& port) noexcept
{
    const int n = port.write(b);
    if (n < 0)
    {
        ++lostPortDrops_; // port lost: drop the message
        partialLen_ = 0;
        return false;
    }
    if (n == 0)
    {
        ++backpressure_; // port full: keep bytes for retry (POLLOUT)
        for (std::size_t i = 0; i < b.size() && i < partial_.size(); ++i)
            partial_[i] = b[i];
        partialLen_ = std::min(b.size(), partial_.size());
        return false;
    }
    budget_.wrote(now, n);
    bytes_ += static_cast<std::uint64_t>(n);
    if (static_cast<std::size_t>(n) < b.size())
    {
        // Channel and system messages are at most 3 bytes; the clamp keeps a longer write from overrunning.
        partialLen_ = std::min(b.size() - static_cast<std::size_t>(n), partial_.size());
        for (std::size_t i = 0; i < partialLen_; ++i)
            partial_[i] = b[static_cast<std::size_t>(n) + i];
        return false;
    }
    return true;
}

bool Writer::writeSysex(std::int64_t now, hal::MidiPort& port) noexcept
{
    while (sysexEnd_ > 0)
    {
        // The contiguous part of the ring up to the ready end.
        const std::size_t run = sysexHead_ + sysexEnd_ <= kSysexBytes ? sysexEnd_ : kSysexBytes - sysexHead_;
        const std::span<const std::uint8_t> bytes {sysex_.data() + sysexHead_, run};
        const int n = port.write(bytes);
        if (n < 0)
        {
            ++lostPortDrops_;
            return false;
        }
        if (n == 0)
        {
            ++backpressure_;
            return false;
        }
        for (int i = 0; i < n; ++i)
        {
            const std::uint8_t b = bytes[static_cast<std::size_t>(i)];
            if (b == 0xF0)
                sysexOpen_ = true;
            else if (b == 0xF7)
            {
                sysexOpen_ = false;
                sysexForceClose_ = false;
            }
        }
        budget_.wrote(now, n);
        bytes_ += static_cast<std::uint64_t>(n);
        sysexHead_ = (sysexHead_ + static_cast<std::size_t>(n)) % kSysexBytes;
        sysexLen_ -= static_cast<std::size_t>(n);
        sysexEnd_ -= static_cast<std::size_t>(n);
        running_ = 0;
        if (static_cast<std::size_t>(n) < run)
            return false;
    }
    if (sysexForceClose_)
    {
        const std::uint8_t f7 = 0xF7;
        const int n = port.write({&f7, 1});
        if (n < 0)
        {
            ++lostPortDrops_;
            return false;
        }
        if (n == 0)
        {
            ++backpressure_;
            return false;
        }
        budget_.wrote(now, 1);
        ++bytes_;
        running_ = 0;
        sysexOpen_ = false;
        sysexForceClose_ = false;
    }
    return true;
}

std::int64_t Writer::service(std::int64_t now, hal::MidiPort& port) noexcept
{
    if (partialLen_ > 0)
    {
        std::array<std::uint8_t, 4> rest = partial_;
        const std::size_t len = partialLen_;
        partialLen_ = 0;
        if (! writeBytes({rest.data(), len}, now, port))
            return now; // still full: POLLOUT
    }
    for (;;)
    {
        // Merged SysEx first (it arrived "now"). MIDI 1.0 allows single-byte realtime to interleave anywhere inside
        // SysEx, so a stalled/backpressured SysEx drain must not block due realtime messages.
        const bool sysexBlocked = ((sysexEnd_ > 0 || sysexForceClose_) && ! writeSysex(now, port));
        if (size_ == 0)
            return sysexBlocked ? now : kNever;
        const Entry& top = heap_[static_cast<std::size_t>(0)];
        const bool realtime = top.cls == static_cast<std::uint8_t>(OutClass::Realtime);
        if (sysexBlocked)
        {
            if (! realtime)
                return now; // only realtime may cut in while SysEx is stalled
            if (top.deadline - now > budget_.prerollNs(top.size))
                return now; // realtime not due yet: retry the stalled SysEx drain
            // due realtime: fall through to emit it (cuts in)
        }
        else if (sysexOpen_ && ! realtime)
            return now + budget_.byteNs() + 1'000'000; // waits for the rest of the SysEx
        if (top.deadline - now > budget_.prerollNs(top.size))
            return budget_.writeAt(top.deadline, top.size); // not due yet
        if (budget_.limited() && ! realtime && budget_.backlogNs(now) > config_.maxBacklogNs)
            return now + (budget_.backlogNs(now) - config_.maxBacklogNs);
        const Entry e = top;
        popTop();
        if (e.bytes[0] == 0xF8 && now - e.deadline > config_.staleClockNs)
        {
            ++stale_;
            continue;
        }
        const std::int64_t lateness = budget_.doneAt(now, e.size) - e.deadline;
        if (lateness > config_.lateNs)
            ++late_;
        worstLate_ = lateness > worstLate_ ? lateness : worstLate_;
        ++written_;
        if (realtime && e.size == 1 && config_.realtimeQueue)
        {
            if (port.writeRealtime(e.bytes[0]))
            {
                budget_.wrote(now, 1);
                ++bytes_;
            }
            continue;
        }
        // Running status: a channel message with the status just sent omits it (realtime keeps it, system clears).
        std::size_t from = 0;
        if (e.bytes[0] < 0xF0)
        {
            if (config_.runningStatus && e.bytes[0] == running_)
                from = 1;
            running_ = e.bytes[0];
        }
        else if (e.bytes[0] < 0xF8)
            running_ = 0;
        if (! writeBytes({e.bytes.data() + from, e.size - from}, now, port))
            return now;
    }
}
} // namespace midi
