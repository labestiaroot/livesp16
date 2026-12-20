#include "engine/midi_rt/OutScheduler.h"

#include <bit>

namespace engine::midi_rt
{
namespace
{
std::uint8_t u8(int v) noexcept { return static_cast<std::uint8_t>(v); }
} // namespace

void OutScheduler::reset() noexcept
{
    numEvents_ = numOffs_ = 0;
    for (auto& s : sounding_)
        s = {};
    burstTruncations_ = 0;
}

void OutScheduler::push(const MidiOutEvent& e) noexcept
{
    if (numEvents_ == kMaxBlockEvents)
    {
        ++dropped_;
        ++burstTruncations_; // the burst did not fit this block: observable, not silent
        return;
    }
    events_[static_cast<std::size_t>(numEvents_++)] = e;
}

void OutScheduler::message(int port, std::uint8_t b0, std::uint8_t b1, std::uint8_t b2, int size, std::int64_t frame,
                           std::int16_t frac) noexcept
{
    if (port < 0 || port >= kMaxPorts || size < 1 || size > 3)
        return;
    // midi.outLatency: send every message early by the configured lead, so it reaches the device on time. Clamp
    // to the block start (never into the past); the fraction drops only where the frame is clamped. No allocation.
    std::int64_t at = frame < blockStart_ ? blockStart_ : frame;
    std::int16_t fr = frame < blockStart_ ? std::int16_t {0} : frac;
    if (latencyFrames_ > 0)
    {
        const std::int64_t shifted = at - static_cast<std::int64_t>(latencyFrames_);
        if (shifted < blockStart_)
        {
            at = blockStart_;
            fr = 0;
        }
        else
            at = shifted;
    }
    MidiOutEvent e;
    e.port = u8(port);
    e.size = u8(size);
    e.bytes = {b0, b1, b2};
    e.frame = at;
    e.frac = fr;
    push(e);
}

void OutScheduler::setSounding(int port, int ch, int note, bool on) noexcept
{
    auto& w = sounding_[idx(port, ch)][static_cast<std::size_t>((note >> 5) & 3)];
    const auto bit = 1u << (note & 31);
    w = on ? (w | bit) : (w & ~bit);
}

void OutScheduler::removePendingOff(int port, int ch, int note) noexcept
{
    // Remove ALL matching pending offs for (port, ch, note), not just the first: overlapping notes coming from
    // different owners (or retriggered notes) each carry their own pending off, and stopping at the first match
    // leaks the rest.
    for (int i = 0; i < numOffs_;)
    {
        const auto& o = offs_[static_cast<std::size_t>(i)];
        if (o.port == port && o.ch == ch && o.note == note)
            offs_[static_cast<std::size_t>(i)] = offs_[static_cast<std::size_t>(--numOffs_)];
        else
            ++i;
    }
}

void OutScheduler::note(int port, int ch, int note, int vel, std::int64_t t, std::int64_t length, int owner,
                        int rack) noexcept
{
    if (port < 0 || port >= kMaxPorts || note < 0 || note > 127)
        return;
    ch &= kChannels - 1;
    vel = vel < 1 ? 1 : (vel > 127 ? 127 : vel);
    if (sounding(port, ch, note))
    {
        removePendingOff(port, ch, note);
        message(port, u8(0x80 | ch), u8(note), 0, 3, t);
    }
    message(port, u8(0x90 | ch), u8(note), u8(vel), 3, t);
    setSounding(port, ch, note, true);
    if (numOffs_ == kMaxPendingOffs)
    {
        // No room for the off: end the note at once rather than leave it hanging.
        message(port, u8(0x80 | ch), u8(note), 0, 3, t);
        setSounding(port, ch, note, false);
        ++dropped_;
        ++burstTruncations_;
        return;
    }
    offs_[static_cast<std::size_t>(numOffs_++)] = {t + (length < 1 ? 1 : length), u8(port), u8(ch), u8(note),
                                                   static_cast<std::int8_t>(owner), static_cast<std::int8_t>(rack)};
}

void OutScheduler::noteOff(int port, int ch, int note, std::int64_t t) noexcept
{
    ch &= kChannels - 1;
    if (port < 0 || port >= kMaxPorts || note < 0 || note > 127 || ! sounding(port, ch, note))
        return;
    removePendingOff(port, ch, note);
    message(port, u8(0x80 | ch), u8(note), 0, 3, t);
    setSounding(port, ch, note, false);
}

void OutScheduler::cc(int port, int ch, int cc, int value, std::int64_t t) noexcept
{
    message(port, u8(0xB0 | (ch & (kChannels - 1))), u8(cc & 127), u8(value < 0 ? 0 : (value > 127 ? 127 : value)), 3, t);
}

void OutScheduler::allNotesOff(int port) noexcept
{
    if (port < 0 || port >= kMaxPorts)
        return;
    for (int i = 0; i < numOffs_;)
        if (offs_[static_cast<std::size_t>(i)].port == port)
            offs_[static_cast<std::size_t>(i)] = offs_[static_cast<std::size_t>(--numOffs_)];
        else
            ++i;
    for (int ch = 0; ch < kChannels; ++ch)
    {
        auto& words = sounding_[idx(port, ch)];
        for (int w = 0; w < 4; ++w)
            for (std::uint32_t m = words[static_cast<std::size_t>(w)], b = 0; m != 0; ++b, m >>= 1)
                if (m & 1u)
                    message(port, u8(0x80 | ch), u8(w * 32 + static_cast<int>(b)), 0, 3, blockStart_);
        words = {};
    }
}

void OutScheduler::allNotesOff() noexcept
{
    for (int p = 0; p < kMaxPorts; ++p)
        allNotesOff(p);
}

void OutScheduler::trackNotesOff(int track) noexcept
{
    for (int i = 0; i < numOffs_;)
    {
        const PendingOff o = offs_[static_cast<std::size_t>(i)];
        if (o.owner == track)
        {
            offs_[static_cast<std::size_t>(i)] = offs_[static_cast<std::size_t>(--numOffs_)];
            message(o.port, u8(0x80 | o.ch), o.note, 0, 3, blockStart_);
            setSounding(o.port, o.ch, o.note, false);
        }
        else
            ++i;
    }
}

void OutScheduler::rackNotesOff(int rack) noexcept
{
    if (rack < 0)
        return; // never touch global/unassigned notes (o.rack < 0)
    for (int i = 0; i < numOffs_;)
    {
        const PendingOff o = offs_[static_cast<std::size_t>(i)];
        // End pending offs on rack r even when they are ownerless (o.owner == -1): otherwise ownerless notes
        // on that rack are left stuck/orphaned. Global/unassigned notes (o.rack < 0) never match r >= 0.
        if (o.rack == rack)
        {
            offs_[static_cast<std::size_t>(i)] = offs_[static_cast<std::size_t>(--numOffs_)];
            message(o.port, u8(0x80 | o.ch), o.note, 0, 3, blockStart_);
            setSounding(o.port, o.ch, o.note, false);
        }
        else
            ++i;
    }
}

void OutScheduler::rackTrackNotesOff(int rack, int track) noexcept
{
    for (int i = 0; i < numOffs_;)
    {
        const PendingOff o = offs_[static_cast<std::size_t>(i)];
        if (o.owner == track && o.rack == rack)
        {
            offs_[static_cast<std::size_t>(i)] = offs_[static_cast<std::size_t>(--numOffs_)];
            message(o.port, u8(0x80 | o.ch), o.note, 0, 3, blockStart_);
            setSounding(o.port, o.ch, o.note, false);
        }
        else
            ++i;
    }
}

int OutScheduler::soundingCount() const noexcept
{
    int n = 0;
    for (const auto& words : sounding_)
        for (auto w : words)
            n += std::popcount(w);
    return n;
}

void OutScheduler::endBlock() noexcept
{
    const std::int64_t end = blockStart_ + kBlockFrames;
    for (int i = 0; i < numOffs_;)
    {
        const PendingOff o = offs_[static_cast<std::size_t>(i)];
        // Half-open block window [blockStart_, blockStart_ + kBlockFrames): emit only offs strictly before `end`.
        // Overdue offs (o.at < blockStart_) clamp to frame 0; never emit frame == kBlockFrames out of bounds.
        if (o.at < end)
        {
            offs_[static_cast<std::size_t>(i)] = offs_[static_cast<std::size_t>(--numOffs_)];
            std::int64_t at = o.at < blockStart_ ? blockStart_ : o.at;
            if (at >= end)
                at = end - 1;
            message(o.port, u8(0x80 | o.ch), o.note, 0, 3, at);
            setSounding(o.port, o.ch, o.note, false);
        }
        else
            ++i;
    }
    // Stable insertion sort by (frame, frac, order): a block holds few messages, already ordered input costs n
    // compares. Transport and clock go before channel messages at the same time (§9.2; orderOf in MidiWire).
    const auto later = [](const MidiOutEvent& a, const MidiOutEvent& b) noexcept
    {
        if (a.frame != b.frame)
            return a.frame > b.frame;
        if (a.frac != b.frac)
            return a.frac > b.frac;
        return a.order() > b.order();
    };
    for (int i = 1; i < numEvents_; ++i)
    {
        const auto e = events_[static_cast<std::size_t>(i)];
        int j = i;
        while (j > 0 && later(events_[static_cast<std::size_t>(j - 1)], e))
        {
            events_[static_cast<std::size_t>(j)] = events_[static_cast<std::size_t>(j - 1)];
            --j;
        }
        events_[static_cast<std::size_t>(j)] = e;
    }
    std::uint32_t touched = 0;
    for (int i = 0; i < numEvents_; ++i)
    {
        const auto& e = events_[static_cast<std::size_t>(i)];
        touched |= 1u << e.port;
        if (hub_ != nullptr && hub_->pushOut(e))
            ++sent_;
        else
            ++dropped_;
    }
    numEvents_ = 0;
    if (hub_ != nullptr)
        for (std::uint32_t m = touched, p = 0; m != 0; ++p, m >>= 1)
            if (m & 1u)
                hub_->signalOut(static_cast<int>(p));
}
} // namespace engine::midi_rt
