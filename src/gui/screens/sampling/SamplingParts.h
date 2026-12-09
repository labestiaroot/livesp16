// The parts SAMPLING/EDIT and LIVE SAMPLING share (v1 ui/screens/sampling/SamplingParts.h; sampling.md "Local
// components"): the Rec Toggle (a rail Toggle whose LED is `rec` — off `border-strong`, standby blinking 1 Hz,
// recording solid — with a leading ● glyph), the left INPUT meter column (x 224, between the rail and the content)
// with the REC THRESHOLD line and the OVER caption, the input level the capture hub publishes (post-limiter peaks,
// UI-side fall-off and clip latch), the SOURCE chip (the side, the device by name and the channel; a tap opens
// SAMPLING SOURCE, gui/popups/SourcePopup.cpp), and the sampling.* / live.* session values with their strip columns.
// v1 kept those values as catalogue rows (session state); v2 has none, so they are screen-local columns: read through
// the ParamSource when it knows the key, else from the "sampling" view, else kept here with v1's defaults; a change
// is also sent as `sampling.set` (sampling/Commands.md). Header-only, message thread, no allocation.
#pragma once

#include "gui/screens/sampling/SamplingView.h"

#include "gui/core/ColumnSpec.h"
#include "gui/core/ScreenHost.h"
#include "gui/core/UiState.h"
#include "gui/popups/InputSourcesView.h"
#include "gui/theme/Draw.h"
#include "gui/theme/Glyphs.h"
#include "gui/widgets/Meter.h"
#include "gui/widgets/TrackTile.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string_view>

namespace gui::screens::sampling
{
using base::capture::LiveState;
using base::capture::RecState;

enum class RecLed : std::uint8_t
{
    Off,
    Standby,
    Recording
};

// The Rec Toggle at a rail slot (PR-D2 D-09/D-18): 160 lpx rail width, rigid corners <= 2 lpx, crisp outline.
inline void drawRecItem(DrawList& dl, const UiContext& ctx, RectF r, RecLed led, bool focused, double nowMs)
{
    namespace tk = ::gui::tokens;
    const auto& p = ctx.palette;
    const float rad = std::min(ctx.style.cornerRadius, 2.0f);
    dl.fill(r, p.surface2, rad);
    dl.stroke(r, led == RecLed::Recording ? p.rec : p.borderStrong, ctx.style.outlineWidth, rad);
    const bool blinkOn = std::fmod(nowMs, 1000.0) < 500.0;
    const auto ledInk = led == RecLed::Recording            ? p.rec
                        : led == RecLed::Standby && blinkOn ? theme::withOpacity(p.rec, 0.5f)
                                                            : p.borderStrong;
    dl.fill({r.x + 12, r.y + 8, r.w - 24, 4}, ledInk, 2);
    const float cx = r.x + r.w / 2, cy = r.y + r.h / 2 + 4;
    dl.fill({cx - 30, cy - 6, 12, 12}, led == RecLed::Off ? p.text3 : p.rec, 6);
    dl.text(cx + 8, cy, Align::Centre, TextStyleId::Label, p.text1, "REC");
    if (focused)
        draw::focusRing(dl, p, r, rad);
}

// The input level of the capture hub with a UI-side fall-off (20 dB/s) and a 2 s clip latch.
struct InputLevel
{
    float db[2] = {-120.0f, -120.0f};
    double clipAtMs = -1e12, lastMs = 0;
    std::uint32_t clips = 0;
    void update(const base::capture::CaptureHub* hub, double nowMs) noexcept
    {
        const double dt = std::clamp(nowMs - lastMs, 0.0, 200.0);
        lastMs = nowMs;
        const float peak[2] = {hub != nullptr ? hub->status.peakL.load(std::memory_order_relaxed) : 0.0f,
                               hub != nullptr ? hub->status.peakR.load(std::memory_order_relaxed) : 0.0f};
        for (int ch = 0; ch < 2; ++ch)
        {
            const float now = peak[ch] > 1e-6f ? 20.0f * std::log10(peak[ch]) : -120.0f;
            db[ch] = std::max(now, db[ch] - static_cast<float>(dt) * 0.02f);
            if (db[ch] < -119.0f)
                db[ch] = -120.0f;
        }
        if (hub != nullptr)
        {
            const auto c = hub->status.clips.load(std::memory_order_relaxed);
            if (c != clips)
                clipAtMs = nowMs;
            clips = c;
        }
    }
    bool clipped(double nowMs) const noexcept { return nowMs - clipAtMs < 2000.0; }
};

// The INPUT meter column at RailMeterContent::meter.x (192 lpx, PR-D2 D-09 railW=160), REC THRESHOLD line and OVER.
inline void drawInputMeter(DrawList& dl, const UiContext& ctx, const InputLevel& in, float thresholdDb)
{
    constexpr float kMeterX = layout::bodyRects(BodyTemplate::RailMeterContent).meter.x; // 192 lpx
    MeterModel m;
    m.caption = "INPUT";
    m.db[0] = in.db[0];
    m.db[1] = in.db[1];
    m.peakDb[0] = m.peakDb[1] = -120.0f;
    const bool clip = in.clipped(ctx.nowMs);
    m.clip[0] = m.clip[1] = clip;
    m.faderDb = -120.0f;
    Meter::drawColumn(dl, ctx, kMeterX, m);
    if (thresholdDb > -120.0f)
    {
        const float y = meterY(std::max(thresholdDb, -50.0f), Meter::kBusTop, Meter::kBusBottom);
        dl.fill({kMeterX + Meter::kColCentre - 12, y - 0.5f, 24, 1}, ctx.palette.warn);
    }
    if (clip)
        dl.text(kMeterX + Meter::kColCentre, layout::contentTop + 20.0f, Align::Centre, TextStyleId::Caption,
                ctx.palette.warn, "OVER");
}

// REC THRESHOLD (0 OFF, 1…41 = −60…−20 dB, 42 PLAY) as a level, −120 = no line.
inline float thresholdDb(float value) noexcept
{
    const int i = static_cast<int>(std::lround(value));
    return i >= 1 && i <= 41 ? static_cast<float>(i - 61) : -120.0f;
}

// ---- the session values and their columns -------------------------------------------------------------------------

inline constexpr std::array<std::string_view, kSamplingSettings> kSettingKeys = {
    {"sampling.source", "sampling.threshold", "sampling.length", "sampling.quantize", "live.track", "live.length",
     "live.loopAfterRec", "live.nudge", "live.saveTo"}};

// SOURCE (SMP-001; v1 core/audio/InputChannels.h): LINE IN stereo, L, R, RESAMPLE, then a USB interface's pairs and
// channels — code 4 + 3j = USB a/b, 5 + 3j = USB a, 6 + 3j = USB b (a = 2j + 1, b = 2j + 2), j = 0 … 15
// (gui/popups/InputSourcesView.h decodes them).
inline constexpr int kSourceMax = popups::kSourceCodeMax;
inline int formatSource(const void*, float v, char* buf, int n) noexcept
{
    return popups::sourceShort(static_cast<int>(std::lround(v)), buf, n, popups::SourceUse::Sampling);
}
inline const popups::InputSourcesView* inputSources(const ScreenHost& host)
{
    return host.viewAs<popups::InputSourcesView>(popups::kInputSourcesView);
}
// Whether the running devices deliver a SOURCE (RESAMPLE always; no "audio.inputs" view: unknown, so yes).
inline bool sourcePresent(const ScreenHost& host, int code) noexcept
{
    return popups::sourcePresent(inputSources(host), code, popups::SourceUse::Sampling);
}
// The device a SOURCE is on, for the strip's sub-readout: "INTERNAL", the USB interface's name, "USB INTERFACE".
inline std::string_view sourceDeviceName(const ScreenHost& host, int code) noexcept
{
    if (popups::sourceDevice(code) == popups::SourceDevice::Internal)
        return "INTERNAL";
    const auto* v = inputSources(host);
    return v != nullptr && ! v->interfaceName.empty() ? std::string_view(v->interfaceName) : "USB INTERFACE";
}

// The SOURCE chip, right-aligned at `right`, 32 tall from `y`: "SOURCE", the INT / USB tag, "LINE IN · L/R STEREO" /
// "RESAMPLE · MASTER OUT" / "<interface> · IN 3/4 STEREO" and a ⌄ (it opens SAMPLING SOURCE). A source the running
// devices lack: ⚠ and the text in warn. Disabled (a take records, SMP-001): dimmed. Returns the chip (the tap target).
inline RectF drawSourceChip(DrawList& dl, const UiContext& ctx, const ScreenHost& host, float right, float y, int code,
                            bool enabled)
{
    namespace tk = ::gui::tokens;
    const auto& p = ctx.palette;
    const auto measure = [&](TextStyleId s, std::string_view t)
    { return ctx.measure ? ctx.measure(s, t) : 8.0f * static_cast<float>(t.size()); };
    const bool usb = popups::sourceDevice(code) == popups::SourceDevice::External;
    const bool present = sourcePresent(host, code);
    const bool resample = popups::clampSource(code) == popups::kSourceLineSum;
    std::string_view device = resample ? "RESAMPLE" : "LINE IN";
    if (usb)
        device = sourceDeviceName(host, code);
    char channel[24], name[48], text[96];
    popups::sourceChannel(code, channel, sizeof channel, popups::SourceUse::Sampling);
    const auto shown = TrackTile::middleTruncate(device, 240, TextStyleId::BodyStrong, ctx.measure, name, sizeof name);
    std::snprintf(text, sizeof text, "%.*s \xC2\xB7 %s", static_cast<int>(shown.size()), shown.data(), channel);
    const std::string_view tag = usb ? "USB" : "INT";
    const float captionW = measure(TextStyleId::Caption, "SOURCE"), tagW = measure(TextStyleId::Caption, tag) + 12;
    const float textW = measure(TextStyleId::BodyStrong, text), warnW = present ? 0.0f : 22.0f;
    const float w = 12 + captionW + 10 + tagW + 10 + warnW + textW + 8 + 16 + 10;
    const RectF r {right - w, y, w, 32};
    const float cy = y + 16;
    const float rad = std::min(ctx.style.cornerRadius, 2.0f);
    dl.fill(r, p.surface2, rad);
    dl.stroke(r, present ? p.borderStrong : p.warn, ctx.style.outlineWidth, rad);
    const auto dim = [&](std::uint32_t c) { return enabled ? c : theme::withOpacity(c, 0.45f); };
    float x = r.x + 12;
    dl.text(x, cy, Align::Left, TextStyleId::Caption, dim(p.text3), "SOURCE");
    x += captionW + 10;
    dl.fill({x, cy - 8, tagW, 16}, usb ? p.accentWeak : p.surface3, tk::radiusXs);
    dl.text(x + tagW / 2, cy, Align::Centre, TextStyleId::Caption, dim(usb ? p.accent : p.text2), tag);
    x += tagW + 10;
    if (! present)
    {
        glyph::draw(dl, glyph::Kind::Caution, x, cy - 8, tk::sizeIconS, dim(p.warn));
        x += warnW;
    }
    dl.text(x, cy, Align::Left, TextStyleId::BodyStrong, dim(present ? p.text1 : p.warn), text);
    glyph::draw(dl, glyph::Kind::ChevronDown, r.right() - 26, cy - 8, tk::sizeIconS, dim(p.text2));
    return r;
}

template <std::size_t N> int formatLabel(const std::string_view (&labels)[N], float v, char* buf, int n) noexcept
{
    const auto i = static_cast<std::size_t>(std::clamp(static_cast<int>(std::lround(v)), 0, static_cast<int>(N) - 1));
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%.*s", static_cast<int>(labels[i].size()),
                         labels[i].data());
}
// REC THRESHOLD (SMP-002): 0 = OFF, 1…41 = −60…−20 dB in 1 dB steps, 42 = PLAY.
inline int formatThreshold(const void*, float v, char* buf, int n) noexcept
{
    const auto size = static_cast<std::size_t>(n > 0 ? n : 0);
    const int i = static_cast<int>(v + 0.5f);
    if (i <= 0)
        return std::snprintf(buf, size, "OFF");
    if (i >= 42)
        return std::snprintf(buf, size, "PLAY");
    return std::snprintf(buf, size, "%ddB", i - 61);
}
inline int formatRecLength(const void*, float v, char* buf, int n) noexcept // SMP-005
{
    static constexpr std::string_view kLabels[] = {"OFF", "1 BAR", "2 BAR", "3 BAR", "4 BAR"};
    return formatLabel(kLabels, v, buf, n);
}
inline int formatQuantize(const void*, float v, char* buf, int n) noexcept // ours: the take waits for the boundary
{
    static constexpr std::string_view kLabels[] = {"OFF", "1 BEAT", "2 BEATS", "4 BEATS", "8 BEATS", "16 BEATS"};
    return formatLabel(kLabels, v, buf, n);
}
inline int formatTrack(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%d", static_cast<int>(v + 0.5f) + 1);
}
inline int formatLiveLength(const void*, float v, char* buf, int n) noexcept // SMP-021 (LIVE SAMPLING's strip text)
{
    static constexpr std::string_view kLabels[] = {"1/4 BAR", "1/2 BAR", "1 BAR", "2 BARS", "4 BARS", "8 BARS"};
    return formatLabel(kLabels, v, buf, n);
}
inline int formatOffOn(const void*, float v, char* buf, int n) noexcept
{
    static constexpr std::string_view kLabels[] = {"OFF", "ON"};
    return formatLabel(kLabels, v, buf, n);
}
inline int formatSaveTo(const void*, float v, char* buf, int n) noexcept // LIBRARY = <library>/Recordings (SMP-025)
{
    static constexpr std::string_view kLabels[] = {"LIBRARY"};
    return formatLabel(kLabels, v, buf, n);
}
inline int formatFrames(const void*, float v, char* buf, int n) noexcept
{
    return std::snprintf(buf, static_cast<std::size_t>(n > 0 ? n : 0), "%ld", std::lround(v));
}

inline ColumnSpec makeColumn(std::string_view label, ColumnSpec::Kind kind, float minValue, float maxValue,
                             int (*format)(const void*, float, char*, int) noexcept, float coarse = 1,
                             bool bipolar = false)
{
    ColumnSpec c;
    c.label = label;
    c.kind = kind;
    c.minValue = minValue;
    c.maxValue = maxValue;
    c.format = format;
    c.coarseStep = coarse;
    c.bipolar = bipolar;
    return c;
}
// The settings' columns (v1 sampling.cpp / samplingui.cpp), indexed by SamplingSetting.
inline const std::array<ColumnSpec, kSamplingSettings>& settingColumns()
{
    using K = ColumnSpec::Kind;
    static const std::array<ColumnSpec, kSamplingSettings> columns = {{ // rt-ok: message thread, built once
        makeColumn("SOURCE", K::Enum, 0, kSourceMax, &formatSource),
        makeColumn("REC THRESHOLD", K::Integer, 0, 42, &formatThreshold),
        makeColumn("REC LENGTH", K::Enum, 0, 4, &formatRecLength),
        makeColumn("REC QUANTIZE", K::Enum, 0, 5, &formatQuantize),
        makeColumn("TRACK", K::Integer, 0, base::kTracks - 1, &formatTrack),
        makeColumn("REC LENGTH", K::Enum, 0, 5, &formatLiveLength),
        makeColumn("LOOP AFTER REC", K::Bool, 0, 1, &formatOffOn),
        makeColumn("NUDGE", K::Integer, -200000, 200000, &formatFrames, 64, true),
        makeColumn("SAVE TO", K::Enum, 0, 0, &formatSaveTo),
    }};
    return columns;
}
// SELECTION START / END (frames of the track's take; v1 samplingui.cpp sampling.selStart / selEnd).
inline const ColumnSpec& selectionColumn(bool start)
{
    static const ColumnSpec s = makeColumn("SELECTION START", ColumnSpec::Kind::Integer, 0, 16777215, &formatFrames, // rt-ok: message thread
                                           441);
    static const ColumnSpec e = makeColumn("SELECTION END", ColumnSpec::Kind::Integer, 0, 16777215, &formatFrames, // rt-ok: message thread
                                           441);
    return start ? s : e;
}

// The session values as the screens see them.
class Settings
{
public:
    explicit Settings(ScreenHost* host) noexcept : host_(host) {}

    const SamplingView* view() const noexcept { return host_ != nullptr ? host_->viewAs<SamplingView>("sampling") : nullptr; }
    float get(int k) const
    {
        const auto key = kSettingKeys[static_cast<std::size_t>(k)];
        if (host_ != nullptr && host_->values().spec(key) != nullptr)
            return host_->values().get(key, 0);
        if (const auto* v = view())
            return v->settings[static_cast<std::size_t>(k)];
        return local_[static_cast<std::size_t>(k)];
    }
    void set(int k, float value)
    {
        local_[static_cast<std::size_t>(k)] = value;
        if (host_ == nullptr)
            return;
        const auto key = kSettingKeys[static_cast<std::size_t>(k)];
        if (host_->values().spec(key) != nullptr)
            host_->values().set(key, 0, value);
        host_->command({"sampling.set", k, static_cast<int>(std::lround(value)), 0});
    }
    // The column of a screen-local key (null = not one of these).
    static const ColumnSpec* columnOf(std::string_view key) noexcept
    {
        for (int k = 0; k < kSamplingSettings; ++k)
            if (key == kSettingKeys[static_cast<std::size_t>(k)])
                return &settingColumns()[static_cast<std::size_t>(k)];
        return nullptr;
    }
    static int indexOf(const ColumnSpec* spec) noexcept
    {
        for (int k = 0; k < kSamplingSettings; ++k)
            if (spec == &settingColumns()[static_cast<std::size_t>(k)])
                return k;
        return -1;
    }

private:
    ScreenHost* host_;
    std::array<float, kSamplingSettings> local_ = kSamplingDefaults;
};
} // namespace gui::screens::sampling
