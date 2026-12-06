// The touch strip's frames (AD7147 CDC on /dev/cdc_spi2.0), device-independent (ported from v1 platform/imx6/strip/
// StripCodec). Layout (sp16-emulator panel_map.py E5, not firmware code): 4-byte frames sent on change,
// value = (0x7f − b0) | b1 << 8; position = value & 0x7f (0 bottom … 127 top), contact = bit 15 (b1 bit 7).
// Events: contact + position when the finger lands, the new position while it moves, contact false with the last
// position when it leaves (hal::StripEvent).
#pragma once

#include "hal/Input.h"

#include <algorithm>
#include <cstdint>
#include <cstdlib>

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

struct StripConfig
{
    int releaseFrames = 1;    // /dev/cdc_spi2.0 AD7147 driver is event-driven and emits a single contact=false frame on lift
    int edgeGlitchDelta = 24; // single-frame jump to 0 or 127 of >= delta is held 1 frame to reject lift spikes
};

class StripDecoder
{
public:
    explicit StripDecoder(StripConfig config = {}) noexcept : config_(config) {}

    // True when decode() on `frame` would emit an event (lets callers skip monotonicNs() on idle frames).
    bool wouldEmit(const std::uint8_t* frame) const noexcept
    {
        const auto s = decodeStripFrame(frame);
        if (s.contact)
        {
            if (! contact_)
                return true;
            if (s.position == position_)
                return false;
            if (isEdgeGlitchCandidate(s.position))
                return pendingEdge_ && std::abs(s.position - pendingEdgePos_) < config_.edgeGlitchDelta;
            return true;
        }
        return contact_ && releaseCount_ + 1 >= std::max(1, config_.releaseFrames);
    }

    // At most one event per frame. False = no change.
    bool decode(const std::uint8_t* frame, std::int64_t timeNs, hal::StripEvent& out) noexcept
    {
        const auto s = decodeStripFrame(frame);
        if (s.contact)
        {
            releaseCount_ = 0;
            if (! contact_)
            {
                contact_ = true;
                position_ = s.position;
                pendingEdge_ = false;
                out = {true, static_cast<std::uint8_t>(s.position), timeNs};
                return true;
            }
            if (s.position == position_)
            {
                pendingEdge_ = false;
                return false;
            }
            if (isEdgeGlitchCandidate(s.position))
            {
                if (pendingEdge_ && std::abs(s.position - pendingEdgePos_) < config_.edgeGlitchDelta)
                {
                    pendingEdge_ = false;
                    position_ = s.position;
                    out = {true, static_cast<std::uint8_t>(s.position), timeNs};
                    return true;
                }
                pendingEdge_ = true;
                pendingEdgePos_ = s.position;
                return false;
            }
            pendingEdge_ = false;
            position_ = s.position;
            out = {true, static_cast<std::uint8_t>(s.position), timeNs};
            return true;
        }
        pendingEdge_ = false;
        if (! contact_)
            return false;
        if (++releaseCount_ < std::max(1, config_.releaseFrames))
            return false;
        contact_ = false;
        releaseCount_ = 0;
        out = {false, static_cast<std::uint8_t>(position_ < 0 ? 0 : position_), timeNs};
        return true;
    }

    void reset() noexcept
    {
        contact_ = false;
        position_ = -1;
        releaseCount_ = 0;
        pendingEdge_ = false;
        pendingEdgePos_ = 0;
    }

private:
    static constexpr bool isEdgeExtreme(int p) noexcept { return p == 0 || p == 127; }
    bool isEdgeGlitchCandidate(int p) const noexcept
    {
        return config_.edgeGlitchDelta > 0 && isEdgeExtreme(p) && position_ >= 0 &&
               std::abs(p - position_) >= config_.edgeGlitchDelta;
    }

    StripConfig config_ {};
    bool contact_ = false;
    int position_ = -1;
    int releaseCount_ = 0;
    bool pendingEdge_ = false;
    int pendingEdgePos_ = 0;
};
} // namespace platform::imx6::io
