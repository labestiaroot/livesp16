// StatusRow (components/frame.md "StatusRow", "Breadcrumb", "StatusIndicators"; UID-300, UI-200/201): y 0–40 on `bg`.
// Breadcrumb at x 16 in the label style, ancestors text-2, current text-1, `›` separators in text-3 with 8 lpx gaps,
// middle segments collapse to `…` beyond 560 lpx. Indicators right-aligned to x 1264, 40 apart: PLAY ▶, REC ●, OUT,
// IN (+ the SYNC badge when not internal, then "DSP 37%" while UTILITY › DSP USAGE is ON: the audio callback's
// average share of the real time over the last second). The notification slot (x 320–880) belongs to Toast / caution
// chips. Left of the indicators, while the pads are in MUTE mode, a MUTE badge (accent, the MIXER's MUTE colour)
// followed by the tracks' MUTE MODE ("STOP SOUND", "STOP STEPS" or the split "SOUND 12 · STEPS 4"); while the MUTE key
// is held, a SOLO badge (warn, the MIXER's SOLO colour).
#pragma once

#include "gui/core/UiState.h"
#include "gui/core/Widget.h"

#include <array>
#include <cstdint>
#include <span>
#include <string_view>

namespace gui
{
struct StatusRowModel
{
    std::span<const std::string_view> breadcrumb{}; // titles from HOME to the current screen
    bool playing = false, recArmed = false;
    double midiInAtMs = -1e9, midiOutAtMs = -1e9;
    std::string_view syncBadge{};
    bool syncLost = false;
    std::string_view dsp{}; // DSP USAGE ON: "37%" (or "--"); empty = hidden
    bool dspHigh = false;   // drawn in `warn` (a high load, or an xrun in the last second)
    UiState::PadMuteView padMute = UiState::PadMuteView::None;
    std::string_view muteMode{}; // the MUTE badge's detail (the tracks' MUTE MODE), empty = none
    bool idleSleep = false;      // passive DSP idle-sleep badge (hidden when false)
    bool hasSurfaceState = false;
    std::uint8_t padMode = 0;     // 0=Play, 1=Track, 2=Mute, 3=Slice, 4=Scale
    std::uint8_t heldPadMode = 0; // 0..4 when modeHoldActive == true
    bool modeHoldActive = false;
    float modeHoldProgress = 0.0f; // [0.0f..1.0f]
    std::uint8_t stripMode = 0;    // 0=Pitch, 1=Repeat, 2=User1, 3=User2, 4=Scratch
    bool stripTouched = false;
    float stripPosition = -1.0f; // -1.0f idle or [0.0f..127.0f]
    bool padsCaptured = false;
    bool globalRackPads = false;
};

class StatusRow final : public Widget
{
public:
    static constexpr std::size_t kMaxSegments = 8;
    struct CrumbSegment
    {
        int index = -1; // index into model_.breadcrumb / Navigator::path(), -1 = ellipsis
        float x0 = 0.0f;
        float x1 = 0.0f;
    };

    void set(const StatusRowModel& m) noexcept { model_ = m; }
    void setBreadcrumb(std::span<const std::string_view> crumbs) noexcept { model_.breadcrumb = crumbs; }
    RectF bounds() const noexcept override;
    void build(DrawList&, const UiContext&) const override;
    bool dirty(double nowMs) const override; // REC pulse, MIDI activity

    // Which segments are drawn (index into the breadcrumb, -1 = the `…` placeholder) within 560 lpx (UID-300).
    static int layout(std::span<const std::string_view> crumbs, const TextMeasure&, std::array<int, kMaxSegments>& out);

    // Hit-testing & dynamic notification slot bounds (PR-B4A).
    int hitBreadcrumb(float x, float y, const TextMeasure&) const;
    RectF dspRect(const TextMeasure&) const;
    bool hitDsp(float x, float y, const TextMeasure&) const;
    float breadcrumbEndX(const TextMeasure&) const;
    float rightIndicatorsLeftX(const TextMeasure&) const;

private:
    StatusRowModel model_;
};
} // namespace gui
