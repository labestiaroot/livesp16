// The touch strip's frames (AD7147 CDC on /dev/cdc_spi2.0), device-independent (ported from v1 platform/imx6/strip/
// StripCodec). Layout (sp16-emulator panel_map.py E5, not firmware code): 4-byte frames sent on change,
// value = (0x7f − b0) | b1 << 8; position = value & 0x7f (0 bottom … 127 top), contact = bit 15 (b1 bit 7).
// Events: contact + position when the finger lands, the new position while it moves, contact false with the last
// position when it leaves (hal::StripEvent).
#pragma once

#include "hal/Input.h"

#include <cstdint>

namespace platform::imx6::io
{
constexpr int kStripFrameBytes = 4;

struct StripSample
{
    int position = 0; // 0…127
    bool contact = false;
};
constexpr StripSample decodeStripFrame(const std::uint8_t* f) noexcept
{
    const unsigned word = (static_cast<unsigned>(0x7f - f[0]) & 0xffu) | static_cast<unsigned>(f[1]) << 8;
    return {static_cast<int>(word & 0x7f), ((word >> 15) & 1u) != 0};
}

class StripDecoder
{
public:
    // True when decode() on `frame` would emit an event (lets callers skip monotonicNs() on idle frames).
    bool wouldEmit(const std::uint8_t* frame) const noexcept
    {
        const auto s = decodeStripFrame(frame);
        return (s.contact && (! contact_ || s.position != position_)) || (! s.contact && contact_);
    }
    // At most one event per frame. False = no change.
    bool decode(const std::uint8_t* frame, std::int64_t timeNs, hal::StripEvent& out) noexcept
    {
        const auto s = decodeStripFrame(frame);
        if (s.contact && (! contact_ || s.position != position_))
        {
            contact_ = true;
            position_ = s.position;
            out = {true, static_cast<std::uint8_t>(s.position), timeNs};
            return true;
        }
        if (! s.contact && contact_)
        {
            contact_ = false;
            out = {false, static_cast<std::uint8_t>(position_ < 0 ? 0 : position_), timeNs};
            return true;
        }
        return false;
    }
    void reset() noexcept
    {
        contact_ = false;
        position_ = -1;
    }

private:
    bool contact_ = false;
    int position_ = -1;
};
} // namespace platform::imx6::io
