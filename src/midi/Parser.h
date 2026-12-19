// The MIDI byte-stream parser of the reader threads (plan §9.2): bytes in, whole messages out. No allocation, no
// locks; one parser per input port.
//
//   channel messages   running status kept (also across interleaved realtime bytes); a data byte with no status
//                      is dropped (counted)
//   realtime F8–FF     emitted at once, wherever they arrive (inside a message or a SysEx; they never cancel running
//                      status); FD is undefined and dropped
//   system common      F1 / F3 (1 data byte), F2 (2), F6 (none); F4 / F5 undefined and dropped; system common cancels
//                      running status
//   SysEx F0 … F7      collected in a fixed buffer and emitted whole when it fits (≤ kSysexChunk bytes); a longer one
//                      is emitted in chunks, first / last flagged, so the merge can keep it together on an output
//                      (atomic forwarding, A.2). A status byte other than realtime ends a SysEx early: its last chunk is
//                      flagged `aborted` (receivers drop it), and the new status starts its message.
//
// Every message carries the arrival time of its first byte (the reader stamps each read; a message that spans two
// reads keeps the first read's time).
#pragma once

#include <array>
#include <cstdint>
#include <span>

namespace midi
{
struct Message
{
    enum class Kind : std::uint8_t { Short, Sysex } kind = Kind::Short;
    std::span<const std::uint8_t> bytes {}; // Short: 1–3 bytes; Sysex: this chunk (F0 … F7 included where present)
    std::int64_t timeNs = 0;
    bool first = true, last = true, aborted = false; // Sysex chunks
};

class Parser
{
public:
    static constexpr std::size_t kSysexChunk = 256;

    void reset() noexcept;
    // Feeds `bytes` that arrived at `timeNs`; calls sink(const Message&) for each complete message (or chunk).
    template <class Sink> void feed(std::span<const std::uint8_t> bytes, std::int64_t timeNs, Sink&& sink) noexcept
    {
        for (const std::uint8_t b : bytes)
            byte(b, timeNs, sink);
    }

    // Every malformed / unexpected byte that was discarded (stray data, undefined status, a message cut short):
    // PortManager publishes this as PortStats::parseDropped.
    std::uint64_t dropped() const noexcept { return dropped_; }
    std::uint64_t parseDropped() const noexcept { return dropped_; } // the PortStats name
    std::uint64_t sysexAborted() const noexcept { return aborted_; }

private:
    static int dataBytes(std::uint8_t status) noexcept;
    template <class Sink> void byte(std::uint8_t b, std::int64_t t, Sink& sink) noexcept;
    template <class Sink> void flushSysex(std::int64_t t, bool last, bool aborted, Sink& sink) noexcept;

    std::array<std::uint8_t, 3> msg_ {};
    int have_ = 0, need_ = 0;
    std::uint8_t running_ = 0;
    std::int64_t msgTime_ = 0;
    bool inSysex_ = false, sysexFirst_ = true;
    std::array<std::uint8_t, kSysexChunk> sysex_ {};
    std::size_t sysexLen_ = 0;
    std::int64_t sysexTime_ = 0;
    std::uint64_t dropped_ = 0, aborted_ = 0;
};

inline void Parser::reset() noexcept
{
    have_ = need_ = 0;
    running_ = 0;
    inSysex_ = false;
    sysexLen_ = 0;
}

inline int Parser::dataBytes(std::uint8_t s) noexcept
{
    switch (s & 0xF0)
    {
        case 0x80:
        case 0x90:
        case 0xA0:
        case 0xB0:
        case 0xE0: return 2;
        case 0xC0:
        case 0xD0: return 1;
        default: break;
    }
    switch (s)
    {
        case 0xF1:
        case 0xF3: return 1;
        case 0xF2: return 2;
        case 0xF6: return 0;
        default: return -1; // F0 / F7 (SysEx), F4 / F5 undefined
    }
}

template <class Sink> void Parser::flushSysex(std::int64_t t, bool last, bool aborted, Sink& sink) noexcept
{
    if (sysexLen_ > 0)
    {
        Message m;
        m.kind = Message::Kind::Sysex;
        m.bytes = {sysex_.data(), sysexLen_};
        m.timeNs = sysexFirst_ ? sysexTime_ : t;
        m.first = sysexFirst_;
        m.last = last;
        m.aborted = aborted;
        sink(static_cast<const Message&>(m));
    }
    sysexFirst_ = false;
    sysexLen_ = 0;
}

template <class Sink> void Parser::byte(std::uint8_t b, std::int64_t t, Sink& sink) noexcept
{
    if (b >= 0xF8) // realtime: at once, anywhere
    {
        if (b == 0xF9 || b == 0xFD)
        {
            ++dropped_;
            return;
        }
        Message m; // a local copy: the partial message in msg_ stays as it is
        const std::array<std::uint8_t, 1> one {b};
        m.bytes = {one.data(), 1};
        m.timeNs = t;
        sink(static_cast<const Message&>(m));
        return;
    }
    if (inSysex_)
    {
        if (b < 0x80)
        {
            if (sysexLen_ == kSysexChunk)
                flushSysex(t, false, false, sink);
            sysex_[sysexLen_++] = b;
            return;
        }
        if (b == 0xF7)
        {
            if (sysexLen_ == kSysexChunk)
                flushSysex(t, false, false, sink);
            sysex_[sysexLen_++] = b;
            inSysex_ = false;
            flushSysex(t, true, false, sink);
            return;
        }
        // Another status ends the SysEx early.
        ++aborted_;
        inSysex_ = false;
        flushSysex(t, true, true, sink);
    }
    if (b >= 0x80)
    {
        if (b == 0xF0)
        {
            inSysex_ = true;
            sysexFirst_ = true;
            sysexTime_ = t;
            sysexLen_ = 0;
            sysex_[sysexLen_++] = b;
            running_ = 0;
            have_ = 0;
            return;
        }
        const int n = dataBytes(b);
        if (n < 0) // F7 without a SysEx, F4 / F5
        {
            ++dropped_;
            if (b >= 0xF0)
                running_ = 0;
            have_ = 0;
            return;
        }
        if (have_ > 0) // a message cut short by a new status: dropped
            ++dropped_;
        running_ = b < 0xF0 ? b : 0;
        msg_[0] = b;
        have_ = 1;
        need_ = n + 1;
        msgTime_ = t;
    }
    else
    {
        if (have_ == 0)
        {
            if (running_ == 0)
            {
                ++dropped_;
                return;
            }
            msg_[0] = running_; // running status
            have_ = 1;
            need_ = dataBytes(running_) + 1;
            msgTime_ = t;
        }
        msg_[static_cast<std::size_t>(have_++)] = b;
    }
    if (have_ == need_)
    {
        Message m;
        m.bytes = {msg_.data(), static_cast<std::size_t>(have_)};
        m.timeNs = msgTime_;
        have_ = 0;
        sink(static_cast<const Message&>(m));
    }
}
} // namespace midi
