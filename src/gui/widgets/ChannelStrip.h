// ChannelStrip (PR-D2 D-07 / D-18, ADR-TWL-06): rigid Pioneer industrial channel strip for MIXER (16 channels x 68
// lpx pitch = 1088 lpx + 12 lpx divider + 3 x 48 lpx bus returns = 1244 lpx). Features numeric Peak dB hold readout,
// passive micro-badges M/S (zero 32 touch MUTE/SOLO buttons), direct-over-VU draggable fader cap (markerOver = true),
// pure square rigid footer, and frame-only 2 lpx accent selection (neutral interior identical across all strips).
#pragma once

#include "gui/core/Layout.h"
#include "gui/core/Widget.h"

#include <cstdint>
#include <string_view>

namespace gui
{
struct ChannelStripModel
{
    enum class Variant : std::uint8_t
    {
        Mixer,
        Output
    };
    int track = 1;
    float levelDb[2] = {-120.0f, -120.0f}, peakDb[2] = {-120.0f, -120.0f};
    float peakHoldDb = -120.0f; // numeric Peak dB readout (falls back to max(peakDb[0], peakDb[1]) if <= -119)
    float grDb = 0.0f;          // optional mini gain-reduction indicator (<= 0 dB)
    float faderDb = 0;          // track/rack volume in dB (fader marker directly over VU)
    float pan = 0;              // −1 … +1
    float send01 = 0;           // 0 … 1
    bool mute = false, solo = false, selected = false;
    bool hasContent = true, otherSolo = false, midi = false;
    std::uint32_t colour = 0; // pad colour (0xAARRGGBB)
    std::uint32_t colourDim = 0;
    std::string_view outAssign = "--";
    std::string_view name{};        // optional short track/rack name
    std::string_view footerLabel{}; // optional footer override (defaults to channel number)
    Variant variant = Variant::Mixer;
    bool hasLevelMod = false;
    float levelMod01 = 0.0f;
    bool hasPanMod = false;
    float panMod01 = 0.5f;
    bool hasSendAMod = false;
    float sendAMod01 = 0.0f;
    bool hasSendBMod = false;
    float sendBMod01 = 0.0f;
};

class ChannelStrip
{
public:
    // Legacy geometry constants kept for compile compatibility until MixerScreen migrates in Wave 1C.
    static constexpr float kX0 = 168, kPitch = 62, kW = 58;
    static constexpr float kBarsW = 18; // two 8 lpx bars on a 10 lpx pitch, centred in the strip
    static constexpr float kMeterTop = layout::contentTop + 100, kMeterBottom = layout::contentBottom - 44;
    static constexpr float kMeterTopDb = 6.0206f;

    // PR-D2 D-07 exact 4 lpx geometry: 16 x 68 = 1088 + 12 divider + 3 x 48 = 144 -> 1244 lpx inside 1248 lpx.
    static constexpr float kD2X0 = 16.0f, kD2Pitch = 68.0f, kD2W = 64.0f;
    static constexpr float kD2DividerX = 1104.0f, kD2BusX0 = 1116.0f, kD2BusPitch = 48.0f, kD2BusW = 44.0f;
    static constexpr RectF d2Rect(int ch1Based, float top, float h) noexcept
    {
        return {kD2X0 + kD2Pitch * static_cast<float>(ch1Based - 1), top, kD2W, h};
    }
    static constexpr RectF d2BusRect(int bus0, float top, float h) noexcept
    {
        return {kD2BusX0 + kD2BusPitch * static_cast<float>(bus0), top, kD2BusW, h};
    }
    static constexpr RectF d2MeterRect(RectF stripRect) noexcept
    {
        return {stripRect.x, stripRect.y + 92.0f, stripRect.w, stripRect.h > 136.0f ? stripRect.h - 136.0f : 0.0f};
    }

    static constexpr RectF rect(int track1Based) noexcept
    {
        return {kX0 + kPitch * static_cast<float>(track1Based - 1), layout::contentTop, kW, layout::contentH};
    }
    static constexpr RectF muteRect(int t) noexcept { return {rect(t).x, layout::contentTop + 72, kW / 2, 20}; }
    static constexpr RectF soloRect(int t) noexcept
    {
        return {rect(t).x + kW / 2, layout::contentTop + 72, kW / 2, 20};
    }
    static constexpr RectF meterRect(int t) noexcept { return d2MeterRect(rect(t)); }

    static void draw(DrawList&, const UiContext&, const ChannelStripModel&);
    static void drawInRect(DrawList&, const UiContext&, RectF stripRect, const ChannelStripModel&);
    // Read-only position ring (MiniRing): 24 lpx surface-3 disc, 3 lpx arc from 135° over 270° (bipolar: from 12
    // o'clock), a caption letter in the centre.
    static void miniRing(DrawList&, const UiContext&, float cx, float cy, float value01, bool bipolar,
                         std::uint32_t colour, std::string_view letter, bool dim);
    // A circular arc stroke from angle a0 to a1 (radians, SVG orientation: 0 = +x, clockwise), as overlapping dots.
    static void arc(DrawList&, float cx, float cy, float r, float a0, float a1, float width, std::uint32_t argb);
};
} // namespace gui
