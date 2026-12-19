// Meter (components/visuals.md "Meter"; home.md, mixer.md; UI-216, UID-503): the stereo level column of HOME, TRACK
// SETTING and MIXER — two 8 lpx bars on a dB-linear scale (+3 dB at the top, −50 dB 12 lpx above the bottom, −∞ at
// the bottom), meter-low / -mid / -high zones, a 2 lpx peak line held 500 ms (motion.peak-hold), a 2 s clip latch and
// the left-pointing fader marker. The same scale draws the small ChannelStrip meters (ChannelStrip.h).
//
// The engine feeds (levels with UI-side decay, peak hold, clip latch, play positions) are the Shell's EngineFeeds
// (gui/core/Feeds.h), polled once per frame and reached through WidgetArgs::feeds / ShellApi::feeds().
#pragma once

#include "gui/core/Feeds.h"
#include "gui/core/Layout.h"
#include "gui/core/Widget.h"
#include "params/Ids.h"

#include <array>
#include <cstdint>
#include <string_view>

namespace gui
{
struct UiState;

// dB ↔ y on a meter column whose bars span [top, bottom]: topDb (+3 dB by default) at top, −50 dB at bottom − 12, −∞
// at bottom.
constexpr float kMeterTopDb = 3.0f;
float meterY(float db, float top, float bottom, float topDb = kMeterTopDb) noexcept;
// Inverse of meterY with strict [top, bottom] clamping for direct-over-VU touch drag (PR-D2 D-07, Threat Model §1.2).
float meterDbFromY(float y, float top, float bottom, float topDb = kMeterTopDb) noexcept;
// Format numeric Peak dB clamped to [-96.0, +6.0] dB or "-INF" (INV-D2-07; zero allocs).
void formatPeakDb(float db, char* buf, std::size_t size) noexcept;

struct MeterModel
{
    std::string_view caption = "MASTER";
    float db[2] = {-120.0f, -120.0f}, peakDb[2] = {-120.0f, -120.0f};
    bool clip[2] = {false, false};
    float faderDb = 0.0f; // fader marker position; < −119 = no marker
    bool scale = true;    // dB labels right of the bars
    bool dim = false;     // 40 % (muted strip, non-soloed strip while a solo is on)
    bool markerOver = false; // fader marker as a cap across the bars instead of a triangle right of them
    float topDb = kMeterTopDb; // the dB at the top of the bars (meterY)
};

class Meter final : public Widget
{
public:
    Meter(RectF column, params::MeterBusId bus, const UiState* state, const EngineFeeds* feeds) noexcept
        : column_(column), bus_(bus), state_(state), feeds_(feeds)
    {
    }
    Meter(RectF column, std::string_view binds, const UiState* state, const EngineFeeds* feeds) noexcept
        : Meter(column, params::meterBusIdFromString(binds).value_or(params::MeterBusId::Master), state, feeds)
    {
    }
    RectF bounds() const noexcept override { return column_; }
    void build(DrawList&, const UiContext&) const override;
    bool dirty(double nowMs) const override;

    // A full 88-wide meter column at x, y 152–632 (the content box): caption and bars centred at x + centre (two 8 lpx bars on a
    // 10 lpx pitch, the fader marker a cap across them), the dB scale right-aligned at x + kColScaleR — the same
    // look as the MIXER's bus meters (drawBusPair). The template's meter column (HOME, TRACK SETTING, ARRANGER)
    // centres them in the column (kColMid: the caption clears the content's tiles on its left).
    static constexpr float kColCentre = 28, kColMid = 44, kColScaleR = 86;
    static void drawColumn(DrawList&, const UiContext&, float x, const MeterModel&, float centre = kColCentre);
    // Two bars of width 8 at x and x + pitch over [top, bottom] (+ peak lines, clip caps); the fader marker right of
    // the last bar.
    static void drawBars(DrawList&, const UiContext&, float x, float top, float bottom, float pitch, const MeterModel&);
    // The compact bus pair right of the MIXER / OUTPUT SETTING strips (template rail+content+meters2, its meter and
    // meter2 columns): two 48-wide columns at kBusX and kBusX + kBusPitch, captions at y 160 (156 / 174 when too wide
    // for one line) and the bars centred under them over y 184–624 (8 above the content bottom) with the fader marker across the bars — bars only,
    // no dB scale (hardware feedback: the room goes to the strips).
    static constexpr float kBusX = 1168, kBusPitch = 48, kBusW = 48;
    static constexpr float kBusTop = layout::contentTop + 32, kBusBottom = layout::contentBottom - 8;
    static void drawBusPair(DrawList&, const UiContext&, std::string_view leftCaption, const MeterModel& left,
                            std::string_view rightCaption, const MeterModel& right);
    // PR-D2 D-07 widened 48 lpx bus return strip (SND A, SND B, MST): numeric Peak dB, stereo VU with superimposed
    // draggable fader cap (markerOver = true), pure square rigid footer label (zero FX chips), frame-only selection.
    static constexpr RectF busStripMeterRect(RectF stripRect) noexcept
    {
        return {stripRect.x, stripRect.y + 24.0f, stripRect.w,
                stripRect.h > 64.0f ? stripRect.h - 64.0f : 0.0f};
    }
    static void drawBusStrip(DrawList&, const UiContext&, RectF stripRect, std::string_view footerLabel,
                             const MeterModel&, bool selected = false);
    // The model of a bus meter at nowMs (feeds null = silent): typed primary + string-boundary wrapper.
    static MeterModel bus(params::MeterBusId id, const EngineFeeds* feeds, const UiState* state,
                          double nowMs) noexcept;
    static MeterModel bus(std::string_view binds, const EngineFeeds* feeds, const UiState* state,
                          double nowMs) noexcept;

private:
    RectF column_;
    params::MeterBusId bus_ = params::MeterBusId::Master;
    const UiState* state_;
    const EngineFeeds* feeds_;
};
} // namespace gui
